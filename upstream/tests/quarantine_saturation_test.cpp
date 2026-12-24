// Stage 2Q: saturation and exhaustion of the process-wide quarantine.
//
// Aggregate accounting across several FileReaders, atomic multi-lane reservation, every budget
// limit at and over its bound, manager capacity, concurrent admission/poisoning, fail-closed
// behaviour, retained-resource integrity, and an allocation counter armed around the poisoning
// transfer, the aggregate close, the tracker-enabled close and the manual tracker passes. The
// counter replaces the C++ operator-new family only (ordinary, array, aligned and nothrow); the C
// heap (malloc and posix_memalign) is deliberately not interposed and stays unmeasured. Rings are
// real (make_ring_for_test) with an INJECTED wait failure; that is not kernel evidence and is
// labelled as such.
//
// Safety: buffers and rings stay alive until process end; nothing is freed, reused or reclaimed.
#include "async_io.h"
#include "bmoe/quarantine_budget.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }
// Ring-dependent cases only exist where the build has an io_uring backend.
static bool can_lease() { return async_io_ring_mapping_bound() > 0; }

// ── allocation counter (test-only instrumentation) ──────────────────────────────────
// Process-wide replacements of the C++ allocation functions; they count only while armed.
// Covered families: ordinary, array, aligned and nothrow operator new (scalar and array), i.e.
// every overload of the replaceable operator-new family. NOT covered: the C heap
// (malloc/calloc/realloc/free and posix_memalign, which pio::alloc_aligned uses) - interposing it
// would change the ABI of the whole binary, so it stays unmeasured and no check may claim more
// than "the replaced operator-new family allocated nothing". Nothing in production changes.
static std::atomic<long long> g_allocs{0};
static std::atomic<bool> g_armed{false};

static void note_alloc() {
    if (g_armed.load(std::memory_order_relaxed)) g_allocs.fetch_add(1, std::memory_order_relaxed);
}

// The aligned forms over-allocate by one alignment plus one pointer, so std::free can release
// them and every aligned pointer handed out carries its original block in front of it.
static void * counted_aligned_alloc(std::size_t n, std::size_t a) {
    if (a < sizeof(void *)) a = sizeof(void *);
    if (n == 0) n = 1;
    if (n > (std::size_t) -1 - a - sizeof(void *)) return nullptr;
    void * raw = std::malloc(n + a + sizeof(void *));
    if (!raw) return nullptr;
    const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(raw) + sizeof(void *);
    const std::uintptr_t aligned = (start + a - 1) & ~(std::uintptr_t)(a - 1);
    reinterpret_cast<void **>(aligned)[-1] = raw;
    return reinterpret_cast<void *>(aligned);
}
static void counted_aligned_free(void * p) {
    if (p) std::free(reinterpret_cast<void **>(p)[-1]);
}

void * operator new(std::size_t n) {
    note_alloc();
    void * p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void * operator new[](std::size_t n) {
    note_alloc();
    void * p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void * operator new(std::size_t n, const std::nothrow_t &) noexcept {
    note_alloc();
    return std::malloc(n ? n : 1);
}
void * operator new[](std::size_t n, const std::nothrow_t &) noexcept {
    note_alloc();
    return std::malloc(n ? n : 1);
}
void * operator new(std::size_t n, std::align_val_t a) {
    note_alloc();
    void * p = counted_aligned_alloc(n, static_cast<std::size_t>(a));
    if (!p) throw std::bad_alloc();
    return p;
}
void * operator new[](std::size_t n, std::align_val_t a) {
    note_alloc();
    void * p = counted_aligned_alloc(n, static_cast<std::size_t>(a));
    if (!p) throw std::bad_alloc();
    return p;
}
void * operator new(std::size_t n, std::align_val_t a, const std::nothrow_t &) noexcept {
    note_alloc();
    return counted_aligned_alloc(n, static_cast<std::size_t>(a));
}
void * operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t &) noexcept {
    note_alloc();
    return counted_aligned_alloc(n, static_cast<std::size_t>(a));
}

void operator delete(void * p) noexcept { std::free(p); }
void operator delete[](void * p) noexcept { std::free(p); }
void operator delete(void * p, std::size_t) noexcept { std::free(p); }
void operator delete[](void * p, std::size_t) noexcept { std::free(p); }
void operator delete(void * p, const std::nothrow_t &) noexcept { std::free(p); }
void operator delete[](void * p, const std::nothrow_t &) noexcept { std::free(p); }
void operator delete(void * p, std::align_val_t) noexcept { counted_aligned_free(p); }
void operator delete[](void * p, std::align_val_t) noexcept { counted_aligned_free(p); }
void operator delete(void * p, std::align_val_t, const std::nothrow_t &) noexcept { counted_aligned_free(p); }
void operator delete[](void * p, std::align_val_t, const std::nothrow_t &) noexcept { counted_aligned_free(p); }
void operator delete(void * p, std::size_t, std::align_val_t) noexcept { counted_aligned_free(p); }
void operator delete[](void * p, std::size_t, std::align_val_t) noexcept { counted_aligned_free(p); }

static long long count_allocs(const std::function<void()> & fn) {
    g_allocs.store(0, std::memory_order_relaxed);
    g_armed.store(true, std::memory_order_relaxed);
    fn();
    g_armed.store(false, std::memory_order_relaxed);
    return g_allocs.load(std::memory_order_relaxed);
}

// ── a real ring whose wait fails after N calls (peek stays real) ─────────────────────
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
        if (waits_ >= fail_after_) return -5; // injected -EIO
        ++waits_;
        return real_->wait(id, res);
    }
    // A test-injected CQ on top of the real ring: the tracker cases push completions here. With
    // scripted_only the real CQ is never consulted, so a pass sees exactly what the test pushed.
    int peek(uint64_t & id, int & res) override {
        if (!completions.empty()) {
            id = completions.front().first;
            res = completions.front().second;
            return 0;
        }
        if (scripted_only) return -EAGAIN;
        return real_->peek(id, res);
    }
    void seen() override {
        if (!completions.empty()) {
            completions.pop_front();
            return;
        }
        if (!scripted_only) real_->seen();
    }
    size_t mapping_bytes() const override { return real_->mapping_bytes(); }

    static std::atomic<int> destroyed;
    int waits_ = 0;
    bool scripted_only = false;
    std::deque<std::pair<uint64_t, int>> completions;

private:
    std::unique_ptr<Ring> real_;
    int fail_after_;
};
std::atomic<int> FailingWaitRing::destroyed{0};

static int g_fail_after = 1;
static bool g_fail_all = true;
static int g_factory_calls = 0;
static std::vector<FailingWaitRing *> g_wrappers;

static std::unique_ptr<AsyncIOReader> make_failing_reader() {
    const int call = g_factory_calls++;
    std::unique_ptr<Ring> real = make_ring_for_test();
    if (!real) return nullptr;
    if (g_fail_all || call == 0) {
        std::unique_ptr<FailingWaitRing> w(new FailingWaitRing(std::move(real), g_fail_after));
        g_wrappers.push_back(w.get());
        return make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(w)));
    }
    return make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(real)));
}
static void reset_factory(int fail_after, bool fail_all = true) {
    g_fail_after = fail_after;
    g_fail_all = fail_all;
    g_factory_calls = 0;
    g_wrappers.clear();
    FileReader::set_async_io_factory_for_test(&make_failing_reader);
}

static bool track_until_settled(QuarantineRuntime & rt, TrackerTotals & total, int attempts = 2000) {
    for (int a = 0; a < attempts; ++a) {
        const TrackerTotals t = rt.track_all_once();
        total.originals += t.originals;
        total.cancels += t.cancels;
        total.unknown += t.unknown;
        total.errors += t.errors;
        bool all = true;
        for (std::size_t slot = 0; slot < kQuarantineCapacity; ++slot)
            if (rt.entry(slot).used && !rt.entry(slot).ledger_settled) all = false;
        if (all) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// 1: aggregate accounting over four independently poisoned readers on one runtime.
static void case_aggregate(const std::string & path) {
    std::printf("\n== 1: aggregate budget accounting ==\n");
    if (!can_lease()) {
        skip("1: no ring backend in this build");
        return;
    }
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 8, 8, 4});
    reset_factory(1);
    const size_t kMaxRead = 1u << 20;
    std::vector<std::unique_ptr<FileReader>> readers;
    std::vector<size_t> aligns;
    for (int i = 0; i < 4; ++i) {
        std::unique_ptr<FileReader> r(new FileReader());
        r->set_quarantine_runtime(rt);
        check(r->open(path, 1, true, kMaxRead), "1: reader opens");
        aligns.push_back(r->align());
        readers.push_back(std::move(r));
    }
    if (!readers[0]->direct()) {
        skip("1: O_DIRECT not in effect");
        for (auto & r : readers) r->close();
        QuarantineRuntime::reset_process_for_test();
        return;
    }
    const QuarantineStats during = rt->stats();
    check(during.budget.active == 4, "1: four active leases");
    check(during.budget.rings == 4 && during.budget.fds == 4, "1: four rings and four fds accounted");
    check(during.budget.reserved == 0, "1: no lease is left merely reserved");
    std::vector<unsigned char> buf(kMaxRead);
    for (auto & r : readers) check(r->read(0, buf.data(), 0, buf.size()) < 0, "1: the reader poisons");
    const long long close_allocs = count_allocs([&] {
        for (auto & r : readers) r->close();
    });
    check(close_allocs == 0,
          "1: the four aggregate closes allocated nothing through the replaced operator-new family (" +
              std::to_string(close_allocs) + ")");

    const QuarantineStats s = rt->stats();
    uint64_t expect_bounce = 0;
    for (size_t a : aligns) expect_bounce += (uint64_t) kMaxRead + 2 * a;
    const uint64_t expect_mapped = 4ull * async_io_ring_mapping_bound();
    check(s.stored == 4, "1: four bundles are stored");
    check(s.budget.bounce_bytes == expect_bounce, "1: the summed bounce bytes are exact");
    check(s.budget.mapped_bytes == expect_mapped, "1: the summed ring-mapping bytes are exact");
    check(s.budget.total_bytes == expect_bounce + expect_mapped, "1: total = bounce + mapped");
    check(s.budget.quarantined == 4 && s.budget.rings == 4 && s.budget.fds == 4,
          "1: four quarantined entries, rings and fds");
    check(rt->check_invariants(), "1: no overflow or double counting");

    std::set<uint64_t> ids, ring_ids;
    int used = 0;
    for (std::size_t slot = 0; slot < 16; ++slot) {
        const auto e = rt->entry(slot);
        if (!e.used) continue;
        ++used;
        ids.insert(e.lease_id);
        ring_ids.insert(e.ledger_ring_id);
        check(e.lease_state == State::Quarantined, "1: the lease is Quarantined");
        check(e.bounce != nullptr && e.ring != nullptr, "1: the bounce and ring are still owned");
        check(e.ledger_outstanding >= 1, "1: the ledger keeps the unproven requests");
    }
    check(used == 4 && ids.size() == 4 && ring_ids.size() == 4,
          "1: every bundle has a distinct lease id and ring identity");

    TrackerTotals total;
    check(track_until_settled(*rt, total), "1: the tracker settles all four bundles");
    // One original per ring was reaped by the reader before the injected wait failure; the
    // tracker harvested the three remaining per ring.
    check(total.originals == 12, "1: the twelve remaining originals were harvested");
    int completed = 0;
    for (std::size_t slot = 0; slot < 16; ++slot)
        if (rt->entry(slot).used) completed += (int) rt->entry(slot).ledger_completed_total;
    check(completed == 16, "1: all sixteen originals are recorded once");
    const TrackerTotals again = rt->track_all_once();
    check(again.originals == 0, "1: no double harvest");
    QuarantineRuntime::reset_process_for_test();
}

// 2: every limit refuses exactly at its bound, leaving existing reservations untouched.
static void case_exhaustion_matrix() {
    std::printf("\n== 2: exhaustion matrix ==\n");
    Request req;
    req.bounce_bytes = 1u << 20;
    req.ring_mapping_bytes = 8192;
    req.rings = 1;
    req.fds = 1;
    struct LimitCase {
        const char * name;
        Limits lim;
    };
    const LimitCase cases[] = {
        {"bytes", Limits{2 * ((1u << 20) + 8192), 8, 8, 8}},
        {"rings", Limits{64u << 20, 2, 8, 8}},
        {"fds", Limits{64u << 20, 8, 2, 8}},
        {"entries", Limits{64u << 20, 8, 8, 2}},
    };
    for (const LimitCase & lc : cases) {
        const std::string n = std::string("2: limit ") + lc.name;
        QuarantineBudget<8> b(lc.lim);
        Lease a, c;
        check(b.reserve(&req, 1, &a) && b.reserve(&req, 1, &c), n + " - two reservations fit exactly");
        const Stats before = b.stats();
        Lease extra;
        check(!b.reserve(&req, 1, &extra) && !extra.valid(), n + " - the third is refused");
        const Stats after = b.stats();
        check(before.total_bytes == after.total_bytes && before.rings == after.rings && before.fds == after.fds,
              n + " - the refused batch moved no counter");
        check(a.valid() && c.valid() && a.state() == State::Reserved,
              n + " - the existing reservations are untouched");
        check(b.check_invariants(), n + " - invariants hold");
    }
    // Registry capacity itself (Capacity is the compile-time bound).
    {
        QuarantineBudget<2> b(Limits{64u << 20, 8, 8, 2});
        Lease a, c, extra;
        check(b.reserve(&req, 1, &a) && b.reserve(&req, 1, &c), "2: registry capacity - two entries fit");
        check(!b.reserve(&req, 1, &extra), "2: registry capacity - the third is refused");
    }
}

// 3: manager capacity - a full manager refuses without touching the stored bundles.
static void case_manager_capacity() {
    std::printf("\n== 3: manager capacity ==\n");
    QuarantineBudget<2> budget(Limits{64u << 20, 8, 8, 2}); // max_entries must fit Capacity
    QuarantineManager<2> manager;
    std::vector<void *> bounces = {(void *) 1, (void *) 2, (void *) 3};
    auto make = [&](int i) {
        Request req;
        req.bounce_bytes = 4096;
        req.ring_mapping_bytes = 4096;
        req.rings = 1;
        req.fds = 1;
        Lease lease;
        budget.reserve(&req, 1, &lease);
        lease.activate();
        lease.quarantine();
        QuarantineBundle bundle;
        bundle.ring = make_ring_for_test();
        bundle.bounce = bounces[(size_t) i];
        bundle.lease = std::move(lease);
        return bundle;
    };
    QuarantineBundle one = make(0);
    QuarantineBundle two = make(1);
    QuarantineBundle three = make(2);
    check(manager.adopt(one) && manager.adopt(two), "3: two bundles fill the manager");
    const auto e0 = manager.entry(0);
    const auto e1 = manager.entry(1);
    Ring * r3 = three.ring.get();
    check(!manager.adopt(three), "3: the third adoption is refused");
    check(three.ring.get() == r3 && three.bounce == bounces[2], "3: the refused bundle keeps its resources");
    check(manager.entry(0).lease_id == e0.lease_id && manager.entry(1).lease_id == e1.lease_id,
          "3: no stored bundle was overwritten");
}

// 4: concurrent admission and poisoning - exactly the budget is poisoned, never more.
static void case_concurrent(const std::string & path) {
    std::printf("\n== 4: concurrent admission and poisoning ==\n");
    if (!can_lease()) {
        skip("4: no ring backend in this build");
        return;
    }
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 8, 8, 4});
    reset_factory(1);
    const int kThreads = 8;
    std::atomic<int> poisoned{0}, served_sync{0}, bad{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t) {
        ts.emplace_back([&] {
            FileReader r;
            r.set_quarantine_runtime(rt);
            if (!r.open(path, 1, true, 1u << 20)) {
                ++bad;
                return;
            }
            std::vector<unsigned char> buf(1u << 20);
            if (r.read(0, buf.data(), 0, buf.size()) < 0) ++poisoned;
            else ++served_sync;
            r.close();
        });
    }
    for (auto & t : ts) t.join();
    check(bad.load() == 0, "4: every reader opened");
    check(poisoned.load() == 4, "4: exactly the four-entry budget was poisoned");
    check(served_sync.load() == kThreads - 4, "4: the other readers were served synchronously");
    const QuarantineStats s = rt->stats();
    check(s.stored == 4 && s.budget.quarantined == 4, "4: four bundles, four quarantined leases");
    check(s.budget.rings == 4 && s.budget.fds == 4, "4: no capacity overrun");
    std::set<uint64_t> ids;
    for (std::size_t slot = 0; slot < 16; ++slot) {
        const auto e = rt->entry(slot);
        if (e.used) ids.insert(e.lease_id);
    }
    check(ids.size() == 4, "4: no lease id was reused");
    check(rt->check_invariants(), "4: the accounting is consistent after the contention");
    TrackerTotals total;
    check(track_until_settled(*rt, total), "4: every bundle settles");
    QuarantineRuntime::reset_process_for_test();
}

// 5: fail-closed - a refused reservation creates no ring and switches no backend, and a
// poisoned lane does not stop the other lanes of the same reader.
static void case_fail_closed(const std::string & path) {
    std::printf("\n== 5: fail-closed ==\n");
    if (!can_lease()) {
        skip("5: no ring backend in this build");
        return;
    }
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 8, 8, 2});
    reset_factory(1, /*fail_all=*/false); // lane 0's wait fails, lane 1's ring stays real
    {
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 2, true, 1u << 20), "5: opens with two lanes");
        if (!r.direct()) {
            skip("5: O_DIRECT not in effect");
        } else {
            std::vector<unsigned char> buf(1u << 20);
            check(r.read(0, buf.data(), 0, buf.size()) < 0, "5: lane 0 poisons");
            check(r.read(1, buf.data(), 4096, buf.size()) >= (long long) buf.size(),
                  "5: lane 1 keeps reading - no process-wide backend switch");
        }
        r.close();
    }
    check(rt->stats().stored == 1, "5: only the poisoned lane was stored");
    QuarantineRuntime::reset_process_for_test();
}

// 6: the poisoning transfer allocates nothing through the replaced operator-new family.
static void case_no_allocation(const std::string & path) {
    std::printf("\n== 6: no allocation in the poisoning transfer ==\n");
    if (!can_lease()) {
        skip("6: no ring backend in this build");
        return;
    }
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 8, 8, 8});
    reset_factory(1);
    FileReader r;
    r.set_quarantine_runtime(rt);
    check(r.open(path, 1, true, 1u << 20), "6: opens");
    if (!r.direct()) {
        skip("6: O_DIRECT not in effect");
        r.close();
        QuarantineRuntime::reset_process_for_test();
        return;
    }
    std::vector<unsigned char> buf(1u << 20);
    check(r.read(0, buf.data(), 0, buf.size()) < 0, "6: poisons");
    const long long allocs = count_allocs([&] { r.close(); });
    check(allocs == 0,
          "6: close (transfer, adopt) allocated nothing through the replaced operator-new family (" +
              std::to_string(allocs) + ")");
    check(rt->entry(0).used, "6: the bundle is stored");
    QuarantineRuntime::reset_process_for_test();
}

// 7: the counter over the tracker paths: a tracker-enabled close (the feature gate on, as in the
// transfer test's case K) and the manual tracker passes over a retained bundle (its case B).
// Same instrumentation as case 6: only the replaced operator-new family is measured.
static void case_tracker_allocation(const std::string & path) {
    std::printf("\n== 7: allocation coverage of the tracker paths ==\n");
    if (!can_lease()) {
        skip("7: no ring backend in this build");
        return;
    }
    // Positive control: the counter must see every replaced family, or the zero checks below
    // would be vacuous.
    const long long probe = count_allocs([] {
        void * volatile p = ::operator new(16);
        ::operator delete(p);
        p = ::operator new[](16);
        ::operator delete[](p);
        p = ::operator new(16, std::align_val_t(16));
        ::operator delete(p, std::align_val_t(16));
        p = ::operator new(16, std::nothrow);
        ::operator delete(p, std::nothrow);
    });
    check(probe == 4, "7: the counter sees scalar, array, aligned and nothrow new (" + std::to_string(probe) + ")");

    std::vector<unsigned char> buf(1u << 20);

    // The tracker-enabled close: the originals are already in the CQ when close() adopts and runs
    // its one tracking pass.
    {
        QuarantineRuntime::reset_process_for_test();
        auto rt = QuarantineRuntime::create(Limits{64u << 20, 8, 8, 8});
        reset_factory(1);
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 1, true, 1u << 20), "7: opens");
        if (!r.direct()) {
            skip("7: O_DIRECT not in effect");
            r.close();
            QuarantineRuntime::reset_process_for_test();
            return;
        }
        check(r.read(0, buf.data(), 0, buf.size()) < 0, "7: poisons");
        g_wrappers.back()->scripted_only = true;
        // Every slot id: the ledger completes the ones it still owes and counts the rest unknown.
        for (uint64_t id = 0; id < PendingLedger::capacity; ++id)
            g_wrappers.back()->completions.push_back({id, 4096});
        rt->set_tracker_enabled_for_test(true);
        const long long allocs = count_allocs([&] { r.close(); });
        rt->set_tracker_enabled_for_test(false);
        check(allocs == 0,
              "7: the tracker-enabled close allocated nothing through the replaced operator-new family (" +
                  std::to_string(allocs) + ")");
        check(rt->entry(0).used && rt->entry(0).ledger_settled,
              "7: the tracker settled the stored ledger inside close");
        QuarantineRuntime::reset_process_for_test();
    }

    // The manual tracker passes: the gate stays off at close, then a cancel, the originals and an
    // unknown CQE are tracked explicitly, each pass armed.
    {
        auto rt = QuarantineRuntime::create(Limits{64u << 20, 8, 8, 8});
        reset_factory(1);
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 1, true, 1u << 20), "7: the manual-track reader opens");
        if (!r.direct()) {
            skip("7: O_DIRECT not in effect");
            r.close();
            return;
        }
        check(r.read(0, buf.data(), 0, buf.size()) < 0, "7: the manual-track reader poisons");
        r.close(); // the gate is off: close() tracks nothing
        g_wrappers.back()->scripted_only = true;
        const auto owed = rt->entry(0).ledger_outstanding;
        check(owed >= 1, "7: the retained ledger still owes the originals");

        TrackerTotals t;
        g_wrappers.back()->completions.push_back({PendingLedger::cancel_tag | 0, -114}); // -EALREADY
        long long allocs = count_allocs([&] { t = rt->track_all_once(); });
        check(allocs == 0,
              "7: the cancel pass allocated nothing through the replaced operator-new family (" +
                  std::to_string(allocs) + ")");
        check(t.cancels == 1 && rt->entry(0).ledger_outstanding == owed,
              "7: the cancel is tracked and completes no original");

        for (uint64_t id = 0; id < PendingLedger::capacity; ++id)
            g_wrappers.back()->completions.push_back({id, 4096});
        allocs = count_allocs([&] { t = rt->track_all_once(); });
        check(allocs == 0,
              "7: the originals pass allocated nothing through the replaced operator-new family (" +
                  std::to_string(allocs) + ")");
        check(t.originals == (int) owed && rt->entry(0).ledger_settled,
              "7: the original CQEs settle the retained ledger");

        g_wrappers.back()->completions.push_back({99, 0});
        allocs = count_allocs([&] { t = rt->track_all_once(); });
        check(allocs == 0,
              "7: the unknown pass allocated nothing through the replaced operator-new family (" +
                  std::to_string(allocs) + ")");
        check(t.unknown == 1, "7: an unknown CQE is counted, never dropped silently");
    }
}

int main() {
    const std::string path = "quarantine_saturation_scratch.bin";
    {
        const uint64_t size = 8ull << 20;
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = (unsigned char) ((i * 131u + 7u) & 0xffu);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 2;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }
    case_aggregate(path);
    case_exhaustion_matrix();
    case_manager_capacity();
    case_concurrent(path);
    case_fail_closed(path);
    case_no_allocation(path);
    case_tracker_allocation(path);
    FileReader::set_async_io_factory_for_test(nullptr);
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
