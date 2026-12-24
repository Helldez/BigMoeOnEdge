// The quarantine runtime setter's guard (F-02): a runtime is chosen before open and cannot be
// changed once the reader is open - the reservation was made against it, so replacing it would
// leave the accounting and the ownership on two different objects.
//
// EVERY check here is FakeRing evidence: the asynchronous reader and its ring are deterministic
// fakes behind BMOE_TEST_SEAMS, so a check says what FileReader did with the answers it was given -
// never what a real kernel does or guarantees. Ordering between threads is established with a
// latch pair (the fake signals when it is entered and waits until the test releases it), never
// with sleep() alone.
//
// The contract this file pins down:
//   - set_quarantine_runtime() succeeds before open, and repeated calls all succeed (the last
//     one wins);
//   - once the reader is open - including during open, and after the first I/O - it returns
//     false and keeps the runtime the reservation was made against;
//   - the refused runtime stays untouched, and the kept one receives the quarantine at close;
//   - the runtime's configuration snapshot matches what open reserved.

#include "async_io.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
// Every check in this file comes from the deterministic fakes below, never from a real kernel.
static void check(bool ok, const std::string & what) {
    std::printf("[%s] FakeRing evidence - %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }

static unsigned char pattern(uint64_t i) { return (unsigned char) ((i * 131u + 7u) & 0xffu); }

static constexpr size_t kMaxRead = 1u << 20;

// A latch pair: a thread signals it entered a region, then waits until the test releases it.
struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    int entered = 0;
    bool released = false;

    void enter() {
        std::lock_guard<std::mutex> lk(mu);
        ++entered;
        cv.notify_all();
    }
    bool wait_entered(int n, std::chrono::milliseconds limit = std::chrono::seconds(10)) {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, limit, [&] { return entered >= n; });
    }
    void wait_release() {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return released; });
    }
    void release() {
        std::lock_guard<std::mutex> lk(mu);
        released = true;
        cv.notify_all();
    }
};

struct RingFate {
    std::atomic<int> destroyed{0};
};

class FakeRing final : public Ring {
public:
    FakeRing(RingFate * fate, size_t mapping) : fate_(fate), mapping_(mapping) {}
    ~FakeRing() override {
        if (fate_) ++fate_->destroyed;
    }
    bool ready() const override { return true; }
    bool has_sqe() override { return true; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    void seen() override {}
    size_t mapping_bytes() const override { return mapping_; }

private:
    RingFate * fate_;
    size_t mapping_;
};

class GuardAsync;

struct GuardConfig {
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    std::shared_ptr<RingFate> fate = std::make_shared<RingFate>();
    size_t mapping = 4096;
    std::atomic<bool> block_factory_once{false}; // hold open() inside the per-lane reader creation
    std::vector<GuardAsync *> created;
};

// The asynchronous reader FileReader sees: synchronous reads from the real fd, an optional hold
// inside open(), and a poison latch that models a terminal drain failure.
class GuardAsync final : public AsyncIOReader {
public:
    explicit GuardAsync(GuardConfig * cfg)
        : cfg_(cfg), ring_(new FakeRing(cfg->fate.get(), cfg->mapping)), ledger{next_ring_identity()} {}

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

    GuardConfig * cfg_;
    std::unique_ptr<FakeRing> ring_;
    PendingLedger ledger;
    bool poison = false;
    bool poisoned_ = false;
};

static GuardConfig * g_cfg = nullptr;

static std::unique_ptr<AsyncIOReader> guard_factory() {
    if (g_cfg->block_factory_once.exchange(false)) {
        g_cfg->gate->enter();
        g_cfg->gate->wait_release();
    }
    std::unique_ptr<GuardAsync> fake(new GuardAsync(g_cfg));
    g_cfg->created.push_back(fake.get());
    return std::unique_ptr<AsyncIOReader>(std::move(fake));
}

struct FactoryScope {
    GuardConfig cfg;
    FactoryScope() {
        g_cfg = &cfg;
        FileReader::set_async_io_factory_for_test(&guard_factory);
    }
    ~FactoryScope() {
        FileReader::set_async_io_factory_for_test(nullptr);
        g_cfg = nullptr;
    }
};

// The asynchronous path exists only where the platform's direct mode rejects unaligned reads -
// the same condition FileReader::open uses for aligned_reads_.
static bool async_lane(FileReader & r) { return r.direct() && pio::direct_needs_alignment(); }

int main() {
    QuarantineRuntime::reset_process_for_test();

    const std::string path = "runtime_config_guard_scratch.bin";
    const uint64_t size = 8ull << 20;
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = pattern(i);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::printf("[FAIL] cannot create the scratch file\n");
            return 2;
        }
        const size_t w = std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
        if (w != size) {
            std::printf("[FAIL] short scratch write\n");
            return 2;
        }
    }
    // Whether this storage supports the direct mode at all, decided once by a real probe reader
    // (no fake installed yet) so every case can skip cleanly instead of timing out on a latch.
    bool async_supported = false;
    {
        FileReader probe;
        if (probe.open(path, 1, true, kMaxRead)) async_supported = async_lane(probe);
        probe.close();
    }
    // Synthetic test limits, not production defaults.
    const Limits lim{64u << 20, 64, 64, 64};

    // Before open: the setter succeeds, and the reservation is made against that runtime.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt), "a runtime set before open is accepted");
        check(r.open(path, 2, true, kMaxRead), "opens two lanes");
        if (!async_supported) {
            skip("before open: O_DIRECT is not in effect on this storage");
        } else {
            const bool can_lease = async_io_ring_mapping_bound() > 0;
            if (can_lease) {
                const QuarantineStats s = rt->stats();
                const size_t bounce = kMaxRead + 2 * r.align();
                const size_t bound = async_io_ring_mapping_bound();
                check(s.budget.active == 2, "both lanes hold an active lease on it");
                check(s.budget.rings == 2 && s.budget.fds == 2, "two rings and two fds are accounted");
                check(s.actual_mapping_bytes == 2 * fs.cfg.mapping, "the admitted mapping matches the two rings");
                check(s.budget.total_bytes == 2 * (bounce + bound),
                      "the reserved bytes match bounce + ring bound per lane");
                check(s.budget.free_entries == kQuarantineCapacity - 2,
                      "the registry records exactly the two reservations");
                check(rt->limits().max_bytes == lim.max_bytes && rt->limits().max_rings == lim.max_rings &&
                          rt->limits().max_fds == lim.max_fds && rt->limits().max_entries == lim.max_entries,
                      "the runtime keeps the configuration it was created with");
                check(rt->check_invariants(), "the runtime's invariants hold");
            } else {
                skip("before open: no ring backend in this build, the reservation is not consulted");
            }
        }
        const bool was_async = async_supported;
        r.close();
        if (was_async && async_io_ring_mapping_bound() > 0) {
            check(rt->stats().budget.total_bytes == 0 && rt->stats().budget.active == 0,
                  "the reservation is released at close");
            check(rt->stats().actual_mapping_bytes == 0, "the admitted mapping is withdrawn at close");
        }
    }

    // After open, and again after the first I/O: refused, the original runtime keeps everything,
    // and at close it - not the refused one - receives the quarantine.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        auto rt1 = QuarantineRuntime::create(lim);
        auto rt2 = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt1), "the pre-open runtime is set");
        check(r.open(path, 1, true, kMaxRead), "opens one lane");
        const bool can_lease = async_supported && async_io_ring_mapping_bound() > 0;
        std::vector<unsigned char> buf(kMaxRead, 0);
        if (async_supported) {
            check(!r.set_quarantine_runtime(rt2), "changing the runtime after open is refused");
            check(rt2->stats().budget.active == 0 && rt2->stats().budget.total_bytes == 0,
                  "the refused runtime is left untouched");
            if (can_lease) check(rt1->stats().budget.active == 1, "the original runtime keeps the lane's lease");
            check(r.read(0, buf.data(), 0, kMaxRead) >= (long long) kMaxRead, "the first read works");
            check(!r.set_quarantine_runtime(rt2), "changing the runtime after the first I/O is refused");
            if (can_lease) check(rt1->stats().budget.active == 1, "the lease is still on the original runtime");
            fs.cfg.created.at(0)->poison = true;
            check(r.read(0, buf.data(), 0, kMaxRead) < 0, "the lane poisons");
        } else {
            skip("after open: O_DIRECT is not in effect on this storage");
        }
        r.close();
        if (async_supported) {
            if (can_lease) check(rt1->stats().stored == 1, "the original runtime receives the quarantine");
            else check(rt1->stats().emergency == 1, "without a ring the bundle is retained in the original runtime");
            check(rt2->stats().stored == 0, "the refused runtime receives nothing");
            if (can_lease) check(rt1->stats().budget.quarantined == 1, "the lease is quarantined on the original runtime");
        }
    }

    // Repeated before open: every call succeeds and the last runtime is the one open uses.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        auto rt1 = QuarantineRuntime::create(lim);
        auto rt2 = QuarantineRuntime::create(lim);
        auto rt3 = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt1), "the first pre-open set is accepted");
        check(r.set_quarantine_runtime(rt2), "a repeated pre-open set is accepted");
        check(r.set_quarantine_runtime(rt3), "the last pre-open set is accepted");
        check(r.open(path, 1, true, kMaxRead), "opens after the repeated sets");
        const bool can_lease = async_supported && async_io_ring_mapping_bound() > 0;
        if (can_lease) {
            check(rt3->stats().budget.active == 1, "the last runtime set before open is the one used");
            check(rt1->stats().budget.active == 0 && rt2->stats().budget.active == 0,
                  "the replaced runtimes hold nothing");
        } else {
            skip("repeated before open: no ring-backed reservation in this build");
        }
        r.close();
        if (can_lease) check(rt3->stats().budget.active == 0, "its reservation is released at close");
    }

    // Concurrent with open: open is held inside its per-lane setup (a latch, not a sleep), then a
    // second runtime is offered. The reader is already open, so the change must be refused and
    // the lease must stay on the first runtime.
    if (!async_supported) {
        skip("concurrent with open: O_DIRECT is not in effect on this storage");
    } else {
        FactoryScope fs;
        auto rt1 = QuarantineRuntime::create(lim);
        auto rt2 = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt1), "concurrent: the pre-open runtime is set");
        fs.cfg.block_factory_once = true;
        std::atomic<bool> opened{false};
        std::thread opener([&] { opened = r.open(path, 1, true, kMaxRead); });
        check(fs.cfg.gate->wait_entered(1), "open reached the per-lane reader creation");
        std::atomic<bool> set_started{false};
        std::atomic<bool> set_result{true};
        std::thread setter([&] {
            set_started = true;
            set_result = r.set_quarantine_runtime(rt2);
        });
        while (!set_started.load()) std::this_thread::yield();
        fs.cfg.gate->release();
        opener.join();
        setter.join();
        check(opened.load(), "the open completes");
        check(!set_result.load(), "a runtime change racing an open is refused");
        const bool can_lease = async_io_ring_mapping_bound() > 0;
        if (can_lease) {
            check(rt1->stats().budget.active == 1, "the racing change did not move the lease");
            check(rt2->stats().budget.active == 0 && rt2->stats().stored == 0, "the second runtime is untouched");
        } else {
            skip("concurrent with open: no ring backend in this build");
        }
        r.close();
    }

    // An open reader's runtime cannot be detached either: the reservation belongs to it.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt), "detach: the runtime is set before open");
        check(r.open(path, 1, true, kMaxRead), "detach: opens");
        check(!r.set_quarantine_runtime(nullptr), "an open reader's runtime cannot be detached");
        const bool can_lease = async_supported && async_io_ring_mapping_bound() > 0;
        if (can_lease) check(rt->stats().budget.active == 1, "the kept runtime still holds the lease");
        r.close();
    }

    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
