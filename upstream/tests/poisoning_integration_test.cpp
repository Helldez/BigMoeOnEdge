// Stage 2P: poisoning integration with a REAL io_uring ring and an INJECTED wait failure.
//
// The ring underneath is the project's RealRing (make_ring_for_test); the only fake is the wait
// failure, injected by a Ring wrapper through the existing test seams. That is exactly the
// classification this stage demands: "RealRing + Injected Wait Failure", NOT an actual kernel
// wait failure and NOT production poisoning.
//
// Safety: buffers and rings stay alive until process end; nothing is freed, reclaimed or reused.
#include "async_io.h"
#include "bmoe/quarantine_budget.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }

// Delegates everything to a real ring, except wait: after `fail_after` successful waits it returns
// -EIO for every later call. peek stays real, which is what lets the tracker harvest afterwards.
class FailingWaitRing final : public Ring {
public:
    FailingWaitRing(std::unique_ptr<Ring> real, int fail_after) : real_(std::move(real)), fail_after_(fail_after) {}
    ~FailingWaitRing() override { ++destroyed; }
    bool ready() const override { return real_->ready(); }
    bool has_sqe() override { return real_->has_sqe(); }
    void prep_read(pio::fd_t fd, void * buf, size_t len, uint64_t off, uint64_t id) override {
        real_->prep_read(fd, buf, len, off, id);
    }
    void prep_cancel(uint64_t target, uint64_t tag) override { real_->prep_cancel(target, tag); }
    int submit() override { return real_->submit(); }
    int wait(uint64_t & id, int & res) override {
        if (waits_ >= fail_after_) return -5; // -EIO, injected from now on
        ++waits_;
        return real_->wait(id, res);
    }
    int peek(uint64_t & id, int & res) override { return real_->peek(id, res); }
    void seen() override { real_->seen(); }
    size_t mapping_bytes() const override { return real_->mapping_bytes(); }

    static std::atomic<int> destroyed;
    int waits_ = 0;

private:
    std::unique_ptr<Ring> real_;
    int fail_after_;
};
std::atomic<int> FailingWaitRing::destroyed{0};

// The open() factory: one real ring wrapped in a wait-failing Ring, inside the project's own
// UringReader. Globals are reset per case.
static int g_fail_after = 2;
static std::vector<FailingWaitRing *> g_wrappers;

static std::unique_ptr<AsyncIOReader> make_failing_reader() {
    std::unique_ptr<Ring> real = make_ring_for_test();
    if (!real) return nullptr;
    std::unique_ptr<FailingWaitRing> w(new FailingWaitRing(std::move(real), g_fail_after));
    g_wrappers.push_back(w.get());
    return make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(w)));
}

static void reset_factory(int fail_after) {
    g_fail_after = fail_after;
    g_wrappers.clear();
    FileReader::set_async_io_factory_for_test(&make_failing_reader);
}

// Bounded tracking passes (1 ms apart). Running out means "no evidence", never success.
static bool track_until_settled(QuarantineRuntime & rt, std::size_t slot, TrackerTotals & total,
                                int attempts = 1000) {
    for (int a = 0; a < attempts; ++a) {
        const TrackerTotals t = rt.track_all_once();
        total.originals += t.originals;
        total.cancels += t.cancels;
        total.unknown += t.unknown;
        total.errors += t.errors;
        if (rt.entry(slot).ledger_settled) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// 1: one real ring, an injected wait failure, the full FileReader -> bundle -> tracker path.
static void case_injected_wait_failure(const std::string & path) {
    std::printf("\n== 1: RealRing + injected wait failure ==\n");
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 64, 64, 64});
    reset_factory(2); // two waits succeed, then -EIO forever -> the drain gives up
    FileReader r;
    r.set_quarantine_runtime(rt);
    check(r.open(path, 1, true, 1u << 20), "1: opens");
    if (!r.direct()) {
        skip("1: O_DIRECT not in effect, the asynchronous path does not exist");
        r.close();
        return;
    }
    if (g_wrappers.empty() || !g_wrappers.back()) {
        skip("1: no io_uring backend in this build");
        r.close();
        return;
    }
    std::vector<unsigned char> buf(1u << 20);
    check(r.read(0, buf.data(), 0, buf.size()) < 0, "1: the read fails once the drain gives up");
    check(r.read(0, buf.data(), 0, buf.size()) < 0, "1: the poisoned lane refuses the next read");
    FailingWaitRing * w = g_wrappers.back();
    const int waits_at_poison = w->waits_;
    check(waits_at_poison >= 2, "1: the injected failure was reached");
    r.close();
    const auto e = rt->entry(0);
    check(e.used && e.lease_state == State::Quarantined, "1: the ring and lease are quarantined");
    check(e.ledger_outstanding >= 1, "1: the ledger keeps the unproven requests at close");
    TrackerTotals total;
    check(track_until_settled(*rt, 0, total), "1: the tracker settles the retained ring through real peek");
    check(total.originals >= 1, "1: the missing originals were harvested");
    check(rt->entry(0).ledger_completed_total == 4, "1: all four originals are recorded once");
    const TrackerTotals again = rt->track_all_once();
    check(again.originals == 0, "1: no double harvest");
    check(FailingWaitRing::destroyed.load() == 0, "1: the ring was not destroyed");
    check(w->waits_ == waits_at_poison, "1: the previous consumer did not keep waiting after the transfer");
    QuarantineRuntime::reset_process_for_test();
}

// 2: two independent real rings, each with its own injected wait failure.
static void case_two_rings(const std::string & path) {
    std::printf("\n== 2: two rings poisoned independently ==\n");
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 64, 64, 64});
    reset_factory(1);
    FileReader a, b;
    a.set_quarantine_runtime(rt);
    b.set_quarantine_runtime(rt);
    check(a.open(path, 1, true, 1u << 20) && b.open(path, 1, true, 1u << 20), "2: both open");
    if (!a.direct() || g_wrappers.size() < 2) {
        skip("2: no io_uring backend in this build");
        a.close();
        b.close();
        return;
    }
    std::vector<unsigned char> buf(1u << 20);
    check(a.read(0, buf.data(), 0, buf.size()) < 0, "2: ring A poisons");
    check(b.read(0, buf.data(), 0, buf.size()) < 0, "2: ring B poisons");
    a.close();
    b.close();
    check(rt->stats().stored == 2, "2: two bundles are stored");
    TrackerTotals ta, tb;
    check(track_until_settled(*rt, 0, ta), "2: bundle A settles");
    check(track_until_settled(*rt, 1, tb), "2: bundle B settles");
    check(rt->entry(0).ledger_completed_total == 4 && rt->entry(1).ledger_completed_total == 4,
          "2: each ring recorded its own four originals");
    QuarantineRuntime::reset_process_for_test();
}

// 3: a pending request with no original CQE yet - outstanding stays, then is harvested.
static void case_pending(const std::string & path, std::vector<void *> & keep) {
    std::printf("\n== 3: pending request with no original CQE ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("3: no io_uring backend");
        return;
    }
    int fds[2];
    if (pipe(fds) != 0) return;
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    void * b = pio::alloc_aligned(4096, 4096);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    ledger.prepare(0);
    ring->prep_read(fds[0], b, 4096, 0, 0);
    ring->submit();
    ledger.accepted(0);
    Request req;
    req.bounce_bytes = 4096;
    req.ring_mapping_bytes = ring->mapping_bytes();
    req.rings = 1;
    req.fds = 1;
    Lease lease;
    check(budget.reserve(&req, 1, &lease) && lease.activate() && lease.quarantine(), "3: the lease is quarantined");
    ledger.lease_id = lease.id();
    ledger.lease_generation = lease.generation();
    QuarantineBundle bundle;
    bundle.ring = std::move(ring);
    bundle.bounce = b;
    bundle.bounce_bytes = 4096;
    bundle.lease = std::move(lease);
    bundle.ledger = ledger;
    check(manager.adopt(bundle), "3: the ring is adopted");
    TrackerResult tr;
    manager.track_once(0, tr);
    check(tr.empty == 1 && manager.entry(0).ledger_outstanding == 1,
          "3: with no original CQE the request stays outstanding");
    const char byte = 'x';
    if (write(fds[1], &byte, 1) == 1) {
        bool settled = false;
        for (int a = 0; a < 1000 && !settled; ++a) {
            TrackerResult t2;
            manager.track_once(0, t2);
            settled = manager.entry(0).ledger_settled;
            if (!settled) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(settled, "3: after the data arrives the retained ring is settled");
        check(manager.entry(0).ledger_completed_total == 1, "3: exactly one original");
    }
    close(fds[0]);
    close(fds[1]);
}

int main() {
    const std::string path = "poisoning_integration_scratch.bin";
    {
        const uint64_t size = 8ull << 20;
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = (unsigned char) ((i * 131u + 7u) & 0xffu);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 2;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }
    std::vector<void *> keep;
    case_injected_wait_failure(path);
    case_two_rings(path);
    case_pending(path, keep);
    FileReader::set_async_io_factory_for_test(nullptr);
    std::remove(path.c_str());
    std::printf("\n%zu buffers kept alive (never freed)\n", keep.size());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
