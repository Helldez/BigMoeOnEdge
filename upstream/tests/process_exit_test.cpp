// Process-exit verification for the quarantine lifetime.
//
// A poisoned lane hands its ring, bounce, ledger and lease to the process runtime. By design those
// resources are never freed: the kernel may still write into the ring and the bounce, and the lease
// accounting is permanent. The question this test answers is what happens when the process ends -
// the QuarantineRuntime and QuarantineManager destructors must release the ring and keep the
// bounce, never tear either down. Under ASan a wrong free here is a use-after-free (the next write
// would land in freed memory) and a double free is reported immediately.
//
// Each case runs in a forked child:
//   * the child configures the process runtime through the runtime API (valid test limits),
//   * opens a FileReader that attaches the process owner (no explicit runtime is set),
//   * injects a deterministic fake async reader through the existing test seam
//     (FileReader::set_async_io_factory_for_test, BMOE_TEST_SEAMS) that latches poisoning,
//   * reads once healthy (the fake serves real bytes), then reads to poison the lane,
//   * closes the reader so the ring + bounce + ledger + lease are adopted,
//   * verifies the stored bundle, then returns from main so static destructors run.
// The parent only inspects the child's exit status: 0 passes, 77 means the platform has no
// asynchronous path to poison (O_DIRECT not in effect), a signal or any other non-zero code is an
// ASan report, a crash or a failed check - and fails the test.
//
// Covered exit shapes:
//   1: normal process exit with the bundle still quarantined (static destruction).
//   2: explicit destruction of the runtime before exit (the same destructors, deterministic point).
//   3: a control child that exits 7 untouched - the parent must classify it as a failure, which
//      proves the harness rejects a non-zero child instead of passing it.
//
// Leaks: the retained ring and bounce are leaks by design. LSan runs after the static destructors
// and would report exactly the memory the design keeps, so a child built with ASan disables the
// leak check just before returning (__lsan_disable). Running with ASAN_OPTIONS=detect_leaks=0 is
// equivalent; without either, LSan's non-zero exit is the documented, expected report, not a bug.
//
// This is a FakeRing test: it proves the ownership and exit path, not what the kernel does with a
// real ring. Every buffer stays alive in the child; nothing quarantined is ever freed or reused,
// and nothing here claims the kernel is done with the bounce.

#if defined(_WIN32)

#include <cstdio>

int main() {
    std::printf("[SKIP] process exit quarantine test: POSIX fork/wait only\n");
    return 0;
}

#else

#include "async_io.h"
#include "bmoe/quarantine_budget.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define BMOE_TEST_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define BMOE_TEST_UNDER_ASAN 1
#endif
#endif
#ifdef BMOE_TEST_UNDER_ASAN
#include <sanitizer/lsan_interface.h>
#endif

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
}

static unsigned char pattern(uint64_t i) {
    return (unsigned char) ((i * 131u + 7u) & 0xffu);
}

// The ring the poisoned lane hands over. Its destructor counts destruction, and aborts while the
// quarantine still owns it: at process exit there is no later check that could read the counter,
// so the violation itself must terminate the child - the parent then sees the signal.
class FakeRing final : public Ring {
public:
    explicit FakeRing(size_t mapping) : mapping_(mapping) {}
    ~FakeRing() override {
        ++destroyed;
        if (must_survive.load(std::memory_order_relaxed)) {
            std::fprintf(stderr, "[FATAL] a quarantined ring was destroyed\n");
            std::abort();
        }
    }
    bool ready() const override { return true; }
    bool has_sqe() override { return true; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    int peek(uint64_t &, int &) override { return -EAGAIN; }
    void seen() override {}
    size_t mapping_bytes() const override { return mapping_; }

    static std::atomic<int> destroyed;
    static std::atomic<bool> must_survive;

private:
    size_t mapping_;
};
std::atomic<int> FakeRing::destroyed{0};
std::atomic<bool> FakeRing::must_survive{false};

// The asynchronous reader FileReader sees. It serves reads synchronously from the real fd, and on
// `poison` it records the submitted requests in its ledger and returns false with the poison latch
// set - exactly the terminal-drain outcome the real reader reports, without claiming a kernel fault.
class FakeAsync final : public AsyncIOReader {
public:
    explicit FakeAsync(std::unique_ptr<FakeRing> ring) : ring_(std::move(ring)), ledger{next_ring_identity()} {}
    bool available() const override { return true; }
    bool poisoned() const override { return poisoned_; }
    size_t ring_mapping_bytes() const override { return ring_ ? ring_->mapping_bytes() : 0; }
    std::unique_ptr<Ring> take_ring_for_quarantine() override {
        if (!poisoned_) return nullptr;
        return std::move(ring_);
    }
    bool pending_snapshot(PendingLedger & out) const override {
        out = ledger;
        return true;
    }
    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        last_buf = ops[0].buf;
        last_len = ops[0].len;
        // The same bookkeeping the real reader does: register before the SQE, accept after.
        ledger.begin_epoch();
        for (int i = 0; i < n; ++i) ledger.prepare((uint8_t) i);
        if (poison) {
            for (int i = 0; i < n; ++i) ledger.accepted((uint8_t) i); // the kernel took them, the drain failed
            poisoned_ = true;
            return false;
        }
        for (int i = 0; i < n; ++i) {
            ledger.accepted((uint8_t) i);
            const long long got = pio::pread_at(fd, ops[i].buf, ops[i].len, ops[i].off);
            ledger.on_cqe((uint64_t) i, (int32_t) got);
            done(i, got);
        }
        return true;
    }

    bool poison = false;
    bool poisoned_ = false;
    void * last_buf = nullptr;
    size_t last_len = 0;

private:
    std::unique_ptr<FakeRing> ring_;
    PendingLedger ledger;
};

// The one fake of the child's case. Forked children do not share these with the parent: every
// case starts from the parent's untouched copy.
static FakeAsync * g_fake = nullptr;
static FakeRing * g_ring = nullptr;
static std::deque<size_t> g_mappings; // the mapping each factory call reports

static std::unique_ptr<AsyncIOReader> make_fake_reader() {
    size_t mapping = 4096;
    if (!g_mappings.empty()) {
        mapping = g_mappings.front();
        g_mappings.pop_front();
    }
    std::unique_ptr<FakeRing> ring(new FakeRing(mapping));
    g_ring = ring.get();
    g_fake = new FakeAsync(std::move(ring));
    return std::unique_ptr<AsyncIOReader>(g_fake);
}

static constexpr size_t kMaxRead = 1u << 20;

// Runs in the forked child. 0 means every check passed, 1 a check failed, 77 that this platform
// has no asynchronous path (no O_DIRECT), so there is nothing to poison.
static int child_scenario(bool explicit_destroy, const std::string & path) {
    failures = 0; // this child's checks only; an earlier case's result is the parent's
    QuarantineRuntime::reset_process_for_test();
    std::string err;
    // Wide enough for one lane of bounce (1 MiB + two granules) plus a ring mapping bound.
    const Limits lim{8 * (2u << 20), 8, 8, 8};
    check(QuarantineRuntime::configure(lim, err), "child: the process runtime is configured from valid limits");
    std::shared_ptr<QuarantineRuntime> rt = QuarantineRuntime::process();
    check(rt != nullptr, "child: process() returns the configured runtime");
    if (!rt) return 1;
    check(rt->limits_valid() && rt->check_invariants(), "child: the configuration is valid and consistent");

    FileReader::set_async_io_factory_for_test(&make_fake_reader);
    std::vector<unsigned char> buf(kMaxRead);
    void * bounce = nullptr;
    {
        FileReader r; // no explicit runtime: open() attaches the process owner
        check(r.open(path, 1, true, kMaxRead), "child: the reader opens");
        if (!r.is_open()) return 1;
        if (!r.direct()) {
            std::printf("[SKIP] child: O_DIRECT is not in effect on this filesystem, no asynchronous path\n");
            r.close();
            return 77;
        }
        check(g_fake != nullptr && g_ring != nullptr, "child: the injected fake reader exists");
        // A healthy read first: the fake serves the real bytes through the real read logic.
        check(r.read(0, buf.data(), 0, buf.size()) >= (long long) buf.size(), "child: a healthy read completes");
        bool bytes_ok = true;
        for (size_t i = 0; i < buf.size() && bytes_ok; ++i) bytes_ok = buf[i] == pattern(i);
        check(bytes_ok, "child: the healthy read is byte-exact");
        // Now latch the poison: the fake reports the terminal drain outcome.
        g_fake->poison = true;
        check(r.read(0, buf.data(), 0, buf.size()) < 0, "child: the poisoning read fails");
        check(r.read(0, buf.data(), 0, buf.size()) < 0, "child: the poisoned lane refuses the next read");
        bounce = g_fake->last_buf;
        check(bounce != nullptr, "child: the bounce is known from the submitted op");
        if (!bounce) return 1;
        std::memset(bounce, 0xEE, 4096); // a late kernel write after the drain gave up
        FakeRing::must_survive.store(true);
        r.close();
        if (async_io_ring_mapping_bound() > 0)
            check(rt->stats().stored == 1, "child: the ring, bounce, ledger and lease are adopted at close");
        else
            check(rt->stats().emergency == 1, "child: without a ring the bundle is retained in the emergency store");
        check(FakeRing::destroyed.load() == 0, "child: close did not destroy the ring");
    } // the FileReader is destroyed before the runtime: explicit destruction before exit
    if (async_io_ring_mapping_bound() > 0) {
        check(rt->stats().stored == 1, "child: the bundle survives the reader that created it");
        const auto e = rt->entry(0);
        check(e.used && e.ring == g_ring && e.bounce == bounce, "child: the stored bundle is the lane's ring and bounce");
        check(((unsigned char *) bounce)[0] == 0xEE, "child: the late write is still in the quarantined bounce");
        check(e.ledger_ring_id != 0 && e.ledger_outstanding >= 1 && !e.ledger_settled,
              "child: the ledger keeps the unproven requests and is not settled");
        check(e.bounce_bytes >= kMaxRead, "child: the bounce size is recorded");
        check(rt->check_invariants(), "child: the budget invariants hold with the bundle stored");
        check(e.lease_id != 0 && e.lease_generation != 0 && e.lease_state == State::Quarantined,
              "child: the lease is quarantined, not released");
        check(rt->stats().budget.quarantined == 1 && rt->stats().poisoned_lanes == 1,
              "child: the accounting and the poisoned-lane counter are kept");
    } else {
        check(rt->stats().emergency == 1, "child: the emergency record survives the reader");
        check(((unsigned char *) bounce)[0] == 0xEE, "child: the late write is still in the retained bounce");
        check(rt->check_invariants(), "child: the budget invariants hold");
        std::printf("[NOTE] child: no ring backend in this build, so there is no lease to quarantine\n");
    }
    if (explicit_destroy) {
        // Drop the process owner and our reference: the runtime and manager destructors run here,
        // deterministically, instead of in static destruction at exit.
        QuarantineRuntime::reset_process_for_test();
        rt.reset();
        check(FakeRing::destroyed.load() == 0, "child: explicit destruction released the ring, never destroyed it");
        std::printf("[INFO] child: the runtime was destroyed explicitly; the bounce is retained\n");
    } else {
        std::printf("[INFO] child: returning from main with the runtime still owning the bundle\n");
    }
    std::fflush(stdout);
    return failures ? 1 : 0;
}

enum class ChildOutcome { kPass, kSkip, kFail };

static ChildOutcome classify(int status) {
    if (WIFSIGNALED(status)) return ChildOutcome::kFail;
    if (!WIFEXITED(status)) return ChildOutcome::kFail;
    const int code = WEXITSTATUS(status);
    if (code == 0) return ChildOutcome::kPass;
    if (code == 77) return ChildOutcome::kSkip;
    return ChildOutcome::kFail;
}

int main() {
    const std::string path = "process_exit_scratch.bin";
    const uint64_t size = 8ull << 20;
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = pattern(i);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::printf("[FAIL] cannot create the scratch file\n");
            return 1;
        }
        const size_t wrote = std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
        if (wrote != size) {
            std::printf("[FAIL] short scratch write\n");
            return 1;
        }
    }

    // 0 and 1 run the scenario; 2 is the control child that must be rejected.
    for (int c = 0; c < 3; ++c) {
        std::fflush(nullptr);
        const pid_t pid = fork();
        if (pid == 0) {
            const int rc = c < 2 ? child_scenario(c == 1, path) : 7;
#ifdef BMOE_TEST_UNDER_ASAN
            // The retained ring and bounce are process-lifetime by design. LSan runs after the
            // static destructors and would report exactly them; every use before this point is
            // still checked, so disable only the exit-time leak report.
            __lsan_disable();
#endif
            std::fflush(nullptr);
            return rc; // from main: static destructors run in the child
        }
        if (pid < 0) {
            check(false, "fork");
            break;
        }
        int status = 0;
        pid_t waited = 0;
        do {
            waited = waitpid(pid, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited < 0) {
            check(false, "waitpid");
            continue;
        }
        const ChildOutcome outcome = classify(status);
        if (c == 0) {
            if (outcome == ChildOutcome::kSkip)
                std::printf("[SKIP] 1: normal process exit with a quarantined bundle (no O_DIRECT here)\n");
            else
                check(outcome == ChildOutcome::kPass, "1: normal process exit with a quarantined bundle");
        } else if (c == 1) {
            if (outcome == ChildOutcome::kSkip)
                std::printf("[SKIP] 2: explicit destruction before exit (no O_DIRECT here)\n");
            else
                check(outcome == ChildOutcome::kPass, "2: explicit destruction before exit");
        } else {
            check(outcome == ChildOutcome::kFail, "3: the harness rejects a non-zero child");
        }
    }

    FileReader::set_async_io_factory_for_test(nullptr);
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}

#endif
