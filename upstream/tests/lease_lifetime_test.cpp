// Stage 2V: the Lease lifetime contract (F-06).
//
// A Lease is a move-only handle to one QuarantineBudget entry. Before the fix it held a raw
// Owner*: every operation dereferenced it, so a Lease that outlived its budget was a
// use-after-free and validity depended only on declaration order at each call site. This file
// tests the lifetime contract through the public API - no attach(), no private state:
//
//   1  a Lease moved through several QuarantineBundles keeps exactly one owner;
//   2  destroying the move source after a successful move leaves the target owning the entry;
//   3  a move that does not happen (empty source, self assignment, refused adopt) moves nothing,
//      and destroying the source bundle keeps the refused resources retained, never released;
//   4  destroying a FileReader while its lease is quarantined keeps the accounting and the ring;
//   5  destroying the QuarantineRuntime while resources are quarantined releases the ring and
//      leaves the accounting alone; at component level (budget outliving the manager) the
//      accounting is inspected after the entry lease's destructor has run;
//   6  move construction and move assignment transfer the entry exactly once, and move assignment
//      over a live target releases the old entry exactly once;
//   7  destroying several Leases in different orders releases only Reserved/Active entries;
//   8  NEGATIVE owner lifetime: after the Owner is destroyed every handle is detached - state()
//      is Empty and activate/quarantine/retain refuse - including handles that a std::vector
//      moved (the registration must follow the handle). It runs in a forked child, so a design
//      that still dereferences the dead owner can only crash the child;
//   9  concurrent reserve/activate/quarantine and a single-threaded move/destroy phase, the case
//      a TSan run can check.
//
// Evidence classes: CountingRing is a fake Ring and PoisonableFakeAsync a fake async reader
// (BMOE_TEST_SEAMS). Everything here is C++ ownership evidence - no kernel claim is made about a
// real ring or bounce, and no real io_uring completion is involved.
//
// What this file does NOT prove:
//   - what the kernel does with a quarantined ring or bounce (fake-ring evidence only);
//   - process-exit destruction order: tests/process_exit_test.cpp covers that and is not touched;
//   - that the owner-token design is race-free: case 9 is the concurrency evidence the Main
//     Agent's TSan run can check, and TSan sees C++ accesses only;
//   - Windows/Android lifetime behaviour: the fork case is POSIX-only.
//
// ASan/UBSan (run by the Main Agent): quarantine leaks its resources by design, so LeakSanitizer
// must be disabled (ASAN_OPTIONS=detect_leaks=0), exactly as the other quarantine tests document.
#include "bmoe/quarantine_budget.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"

#include "async_io.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "uring_ring.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const char * what) { std::printf("[SKIP] %s\n", what); }

static constexpr uint64_t kBounce = 1u << 20;
static constexpr uint64_t kRingBytes = 8192;

static Request one_request() {
    Request r;
    r.bounce_bytes = kBounce;
    r.ring_mapping_bytes = kRingBytes;
    r.rings = 1;
    r.fds = 1;
    return r;
}

// A ring that counts its own destruction: quarantine must keep this at zero for anything it owns.
struct CountingRing final : Ring {
    explicit CountingRing(size_t mapping) : mapping_(mapping) {}
    ~CountingRing() override { ++destroyed; }
    bool ready() const override { return true; }
    bool has_sqe() override { return false; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    int peek(uint64_t &, int &) override { return -EAGAIN; }
    void seen() override {}
    size_t mapping_bytes() const override { return mapping_; }

    static std::atomic<int> destroyed;
    size_t mapping_;
};
std::atomic<int> CountingRing::destroyed{0};

// Reserve one lease, activate and quarantine it, and wrap it with a fresh fake ring and a bounce.
// Callers use limits wide enough for the reservation; the lease state is checked by the callers
// that depend on it.
template <std::size_t Capacity>
static QuarantineBundle make_bundle(QuarantineBudget<Capacity> & budget, CountingRing *& raw, void * bounce,
                                    size_t bytes) {
    Request req;
    req.bounce_bytes = bytes;
    req.ring_mapping_bytes = kRingBytes;
    req.rings = 1;
    req.fds = 1;
    Lease lease;
    budget.reserve(&req, 1, &lease);
    lease.activate();
    QuarantineBundle bundle;
    bundle.ring.reset(new CountingRing(kRingBytes));
    raw = static_cast<CountingRing *>(bundle.ring.get());
    bundle.bounce = bounce;
    bundle.bounce_bytes = bytes;
    bundle.lease = std::move(lease);
    bundle.lease.quarantine();
    return bundle;
}

// ---- 7: six leases with fixed states destroyed in a caller-chosen order -------------------
// States: 0 Quarantined, 1 Active, 2 Retained, 3 Quarantined, 4 Reserved, 5 Reserved.
// Only Reserved/Active may be released by a destructor; Quarantined/Retained must stay accounted.
static void destroy_in_order(const int (&order)[6], const char * label) {
    QuarantineBudget<8> budget(Limits{8 * (kBounce + kRingBytes), 8, 8, 8});
    Request req = one_request();
    Request reqs[6] = {req, req, req, req, req, req};
    Lease leases[6];
    check(budget.reserve(reqs, 6, leases), std::string(label) + ": six leases reserved");
    check(leases[0].activate() && leases[0].quarantine(), std::string(label) + ": lease 0 quarantined");
    check(leases[1].activate(), std::string(label) + ": lease 1 active");
    check(leases[2].activate() && leases[2].quarantine() && leases[2].retain(),
          std::string(label) + ": lease 2 retained");
    check(leases[3].activate() && leases[3].quarantine(), std::string(label) + ": lease 3 quarantined");
    for (int idx : order) {
        leases[idx] = Lease();
        check(budget.check_invariants(),
              std::string(label) + ": invariants hold after destroying lease " + std::to_string(idx));
    }
    const Stats end = budget.stats();
    check(end.quarantined == 2 && end.retained == 1 && end.reserved == 0 && end.active == 0,
          std::string(label) + ": only the quarantined/retained entries remain");
    check(end.total_bytes == 3 * (kBounce + kRingBytes),
          std::string(label) + ": three entries are still accounted");
}

#if !defined(_WIN32)
// ---- 8: the negative owner-lifetime case, isolated in a forked child ---------------------
// The child reserves four leases, lets a std::vector grow them (every reallocation moves the
// handles, so the entry registration must follow), destroys the budget explicitly, then zeroes
// its storage. The documented contract afterwards: every handle is empty, state() is Empty and
// activate/quarantine/retain refuse; the handle destructors are no-ops. A design that kept a raw
// Owner* would either report a non-empty handle or dereference the zeroed storage; the parent
// classifies a non-zero child as a failure. The child cannot corrupt the parent's state, the
// rest of this test, or the exit status of the suite.
static int child_fail(int code, const char * what) {
    std::fprintf(stderr, "[child] FAIL code %d: %s\n", code, what);
    return code;
}

static int owner_lifetime_child() {
    using Budget4 = QuarantineBudget<4>;
    alignas(Budget4) unsigned char storage[sizeof(Budget4)];
    std::vector<Lease> leases;
    {
        auto * budget = new (storage) Budget4(Limits{4 * (1024 + kRingBytes), 4, 4, 4});
        Request req;
        req.bounce_bytes = 1024;
        req.ring_mapping_bytes = kRingBytes;
        req.rings = 1;
        req.fds = 1;
        for (int i = 0; i < 4; ++i) {
            Lease l;
            if (!budget->reserve(&req, 1, &l)) return child_fail(10, "the reservation failed");
            if (!l.activate()) return child_fail(11, "activate failed");
            if (!l.quarantine()) return child_fail(12, "quarantine failed");
            leases.push_back(std::move(l)); // vector growth moves every registered handle
        }
        budget->~Budget4();
    }
    // The owner is gone. Zero its storage: a surviving raw Owner* would fail the first virtual
    // call (null vtable), and an "owner alive" flag would read as false.
    std::memset(storage, 0x00, sizeof storage);
    for (Lease & l : leases) {
        if (l.valid()) return child_fail(14, "a handle stayed valid after the owner was destroyed");
        if (l.state() != State::Empty) return child_fail(15, "state() was not a no-op on a dead owner");
        if (l.activate() || l.quarantine() || l.retain())
            return child_fail(16, "a transition succeeded on a dead owner");
        if (l.state() != State::Empty) return child_fail(17, "state() changed after a refused transition");
    }
    leases.clear(); // every destructor runs with a dead owner: no-op, no use-after-free
    return 0;
}
#endif

// ---- 4: a fake async reader that can latch the terminal-drain outcome ---------------------
// It serves reads synchronously from the real fd; with `poison` it records the submitted
// requests in its ledger and returns false with the poison latch set, exactly the outcome the
// real reader reports without claiming a kernel fault.
class PoisonableFakeAsync final : public AsyncIOReader {
public:
    explicit PoisonableFakeAsync(std::unique_ptr<CountingRing> ring)
        : ring_(std::move(ring)), ledger{next_ring_identity()} {}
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

private:
    std::unique_ptr<CountingRing> ring_;
    PendingLedger ledger;
};

static PoisonableFakeAsync * g_fake = nullptr;
static CountingRing * g_ring = nullptr;

static std::unique_ptr<AsyncIOReader> make_fake_reader() {
    std::unique_ptr<CountingRing> ring(new CountingRing(4096));
    g_ring = ring.get();
    g_fake = new PoisonableFakeAsync(std::move(ring));
    return std::unique_ptr<AsyncIOReader>(g_fake);
}

static bool write_scratch(const std::string & path, uint64_t size) {
    std::vector<unsigned char> all((size_t) size);
    for (uint64_t i = 0; i < size; ++i) all[(size_t) i] = (unsigned char) ((i * 131u + 7u) & 0xffu);
    FILE * f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const size_t wrote = std::fwrite(all.data(), 1, (size_t) size, f);
    std::fclose(f);
    return wrote == (size_t) size;
}

int main() {
    // ---- 0: the handle stays move-only and nothrow-movable --------------------------------
    // Every move below (and QuarantineManager::adopt, which is noexcept) relies on this.
    static_assert(!std::is_copy_constructible<Lease>::value, "Lease: no copy construction");
    static_assert(!std::is_copy_assignable<Lease>::value, "Lease: no copy assignment");
    static_assert(std::is_move_constructible<Lease>::value, "Lease: move construction");
    static_assert(std::is_move_assignable<Lease>::value, "Lease: move assignment");
    static_assert(std::is_nothrow_move_constructible<Lease>::value, "Lease: nothrow move construction");
    static_assert(std::is_nothrow_move_assignable<Lease>::value, "Lease: nothrow move assignment");
    check(true, "0: Lease is move-only and nothrow-movable");

    // ---- 1: one lease, moved through three bundles, then destroyed with them ---------------
    {
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        Request req = one_request();
        Lease source;
        check(budget.reserve(&req, 1, &source), "1: one lease is reserved");
        const uint64_t id = source.id();
        const uint32_t generation = source.generation();
        check(source.activate(), "1: the lease is active");
        {
            QuarantineBundle first;
            QuarantineBundle second;
            QuarantineBundle third;
            first.lease = std::move(source);
            check(!source.valid() && first.lease.valid() && first.lease.id() == id &&
                      first.lease.generation() == generation,
                  "1: moved into the first bundle");
            second.lease = std::move(first.lease);
            check(!first.lease.valid() && second.lease.valid() && second.lease.id() == id,
                  "1: moved into the second bundle");
            third.lease = std::move(second.lease);
            check(!second.lease.valid() && third.lease.valid() && third.lease.id() == id,
                  "1: moved into the third bundle");
            check(third.lease.quarantine(), "1: the lease is quarantined in the third bundle");
            // A container move: reserve(4) reallocates the vector, moving the registered handle.
            // The owning entry must follow it, or the budget would later detach a dead address.
            std::vector<Lease> escaped;
            escaped.reserve(1);
            escaped.push_back(std::move(third.lease));
            escaped.reserve(4);
            check(!third.lease.valid() && escaped[0].valid() && escaped[0].id() == id,
                  "1: a container move keeps the handle registered");
            const Stats s = budget.stats();
            check(s.quarantined == 1 && s.total_bytes == kBounce + kRingBytes,
                  "1: exactly one entry is accounted while the lease moves");
            check(budget.check_invariants(), "1: invariants hold");
        } // the three bundles are destroyed in reverse order: the quarantined lease is refused
        const Stats after = budget.stats();
        check(after.quarantined == 1 && after.total_bytes == kBounce + kRingBytes,
              "1: destroying the bundles did not release the quarantined entry");
        check(budget.check_invariants(), "1: invariants hold after the bundle destruction");
    }

    // ---- 2: destroy the source after a successful move ------------------------------------
    {
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        Request req = one_request();
        Lease target;
        uint64_t id = 0;
        {
            Lease source;
            check(budget.reserve(&req, 1, &source), "2: one lease is reserved");
            id = source.id();
            target = std::move(source);
            check(!source.valid(), "2: the source is empty after the move");
        } // the source is destroyed here, after the successful move
        check(target.valid() && target.id() == id, "2: the target still owns the entry after the source is gone");
        check(target.state() == State::Reserved, "2: the moved entry is still Reserved");
        check(target.activate() && target.quarantine(), "2: the target can still drive the entry");
        check(budget.stats().quarantined == 1, "2: the entry is accounted once");
        check(budget.check_invariants(), "2: invariants hold");
    }

    // ---- 3: destroy the source after a move that did not happen ---------------------------
    {
        // 3a: an empty source moves nothing; self move assignment is a no-op.
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        Request req = one_request();
        Lease held;
        check(budget.reserve(&req, 1, &held), "3a: one lease is reserved");
        const uint64_t id = held.id();
        Lease empty;
        Lease constructed(std::move(empty));
        check(!constructed.valid() && !empty.valid(), "3a: moving an empty lease yields an empty lease");
        held = std::move(held); // the self-assignment guard: no reset(), no move
        check(held.valid() && held.id() == id, "3a: self move assignment leaves the entry owned");
        check(budget.stats().reserved == 1, "3a: the entry is accounted exactly once");
        check(budget.check_invariants(), "3a: invariants hold");
    }
    {
        // 3b: a refused adoption moves nothing. Destroying the source bundle afterwards must
        // leak the ring, keep the bounce and keep the quarantined accounting.
        QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
        QuarantineManager<1> manager;
        CountingRing * first_ring = nullptr;
        int first_bounce = 0;
        QuarantineBundle first = make_bundle(budget, first_ring, &first_bounce, kBounce);
        check(first.lease.state() == State::Quarantined, "3b: the first bundle's lease is quarantined");
        check(manager.adopt(first), "3b: the manager accepts the first bundle");
        CountingRing * refused_ring = nullptr;
        int refused_bounce = 0;
        const int destroyed_before = CountingRing::destroyed.load();
        {
            QuarantineBundle refused = make_bundle(budget, refused_ring, &refused_bounce, kBounce);
            check(refused.lease.state() == State::Quarantined, "3b: the second bundle's lease is quarantined");
            check(!manager.adopt(refused), "3b: a full manager refuses the move");
            check(refused.ring.get() == refused_ring && refused.bounce == &refused_bounce && refused.lease.valid(),
                  "3b: the refused bundle still owns the ring, the bounce and the lease");
        } // the source bundle is destroyed: no free, no double release
        check(CountingRing::destroyed.load() == destroyed_before,
              "3b: the source bundle's destructor leaked the ring, never destroyed it");
        const Stats s = budget.stats();
        check(s.quarantined == 2 && s.total_bytes == 2 * (kBounce + kRingBytes),
              "3b: both quarantined entries are still accounted");
        check(budget.check_invariants(), "3b: invariants hold after the refused move");
    }

    // ---- 4 + 5: destroy a FileReader and then the Runtime while a lease is quarantined -----
    {
        const std::string path = "lease_lifetime_scratch.bin";
        const bool scratch = write_scratch(path, 2ull << 20);
        check(scratch, "4: the scratch file exists");
        if (scratch) {
            const bool can_lease = async_io_ring_mapping_bound() > 0;
            FileReader::set_async_io_factory_for_test(&make_fake_reader);
            auto rt = QuarantineRuntime::create(Limits{8 * (2u << 20), 8, 8, 8});
            const int destroyed_before = CountingRing::destroyed.load();
            void * bounce = nullptr;
            {
                FileReader r;
                r.set_quarantine_runtime(rt);
                check(r.open(path, 1, true, 1u << 20), "4: the reader opens");
                if (!r.direct() || !can_lease) {
                    skip("4: no O_DIRECT asynchronous path in this build or filesystem");
                    r.close();
                } else if (g_fake == nullptr || g_ring == nullptr) {
                    skip("4: the injected factory was not used");
                    r.close();
                } else {
                    std::vector<unsigned char> buf(1u << 20);
                    check(r.read(0, buf.data(), 0, buf.size()) >= (long long) buf.size(),
                          "4: a healthy read completes");
                    g_fake->poison = true;
                    check(r.read(0, buf.data(), 0, buf.size()) < 0, "4: the poisoning read fails");
                    bounce = g_fake->last_buf;
                    check(bounce != nullptr, "4: the bounce is known from the submitted op");
                    r.close();
                    check(rt->stats().stored == 1, "4: the bundle is adopted at close");
                    const auto e = rt->entry(0);
                    check(e.lease_state == State::Quarantined, "4: the lease is quarantined, not released");
                    check(rt->stats().budget.quarantined == 1, "4: the accounting is kept");
                }
            } // the FileReader is destroyed while the lease is quarantined in the runtime
            if (bounce) {
                check(rt->stats().stored == 1 && rt->stats().budget.quarantined == 1,
                      "4: destroying the reader neither released nor duplicated the quarantined lease");
                check(CountingRing::destroyed.load() == destroyed_before,
                      "4: the quarantined ring was not destroyed");
            }
            rt.reset(); // 5: the runtime dies with the bundle still stored
            if (bounce) {
                check(CountingRing::destroyed.load() == destroyed_before,
                      "5: destroying the runtime released the ring, never destroyed it");
                check(true, "5: destroying the runtime with a quarantined bundle did not crash");
            } else {
                skip("5: no bundle was stored in this build, nothing to retain");
            }
            FileReader::set_async_io_factory_for_test(nullptr);
            g_fake = nullptr;
            g_ring = nullptr;
            std::remove(path.c_str());
        }
    }
    {
        // 5a: the runtime owns one quarantined bundle. Its destruction destroys hooks_, manager_
        // and budget_ in that order; the entry lease's destructor reaches the live budget and its
        // release is refused. This case needs no file and runs everywhere.
        auto rt = QuarantineRuntime::create(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        Request req = one_request();
        Lease lease;
        check(rt->hooks()->reserve(&req, 1, &lease), "5a: the runtime reserves one lease");
        check(lease.activate() && lease.quarantine(), "5a: the lease is quarantined");
        QuarantineBundle bundle;
        int bounce = 0;
        bundle.ring.reset(new CountingRing(kRingBytes));
        bundle.bounce = &bounce;
        bundle.bounce_bytes = kBounce;
        bundle.lease = std::move(lease);
        check(bundle.ring != nullptr, "5a: the bundle owns a ring");
        check(rt->hooks()->adopt(bundle), "5a: the bundle is adopted");
        check(rt->stats().stored == 1 && rt->stats().budget.quarantined == 1,
              "5a: one bundle and one quarantined entry are stored");
        check(rt->check_invariants(), "5a: invariants hold before destruction");
        const int destroyed_before = CountingRing::destroyed.load();
        rt.reset();
        check(CountingRing::destroyed.load() == destroyed_before,
              "5a: destroying the runtime released the ring, never destroyed it");
        check(true, "5a: destroying the runtime with a quarantined bundle did not crash");
    }
    {
        // 5b: the same member order at component level, where the budget survives the manager so
        // the accounting can be inspected after the entry lease's destructor has run.
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        CountingRing * raw = nullptr;
        int bounce = 0;
        {
            QuarantineManager<4> manager;
            QuarantineBundle bundle = make_bundle(budget, raw, &bounce, kBounce);
            check(raw != nullptr && bundle.bounce == &bounce, "5b: the bundle owns its ring and bounce");
            check(bundle.lease.state() == State::Quarantined, "5b: the bundle's lease is quarantined");
            check(manager.adopt(bundle), "5b: the bundle is adopted");
        } // the manager and its entry lease are destroyed before the budget
        const Stats s = budget.stats();
        check(s.quarantined == 1 && s.total_bytes == kBounce + kRingBytes,
              "5b: the entry lease's destructor did not touch the quarantined accounting");
        check(budget.check_invariants(), "5b: invariants hold after the manager is gone");
    }

    // ---- 6: move construction and move assignment -----------------------------------------
    {
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        Request req = one_request();
        Lease a;
        check(budget.reserve(&req, 1, &a), "6: one lease is reserved");
        const uint64_t id = a.id();
        Lease b(std::move(a));
        check(!a.valid() && b.valid() && b.id() == id, "6: move construction transfers the entry");
        Lease c;
        c = std::move(b);
        check(!b.valid() && c.valid() && c.id() == id, "6: move assignment transfers the entry");
        Lease d;
        check(budget.reserve(&req, 1, &d), "6: a second lease is reserved");
        const uint64_t second_id = d.id();
        c = std::move(d); // releases c's old entry first, then takes d's
        check(!d.valid() && c.valid() && c.id() == second_id,
              "6: move assignment releases the old target and takes the source");
        const Stats s = budget.stats();
        check(s.reserved == 1 && s.total_bytes == kBounce + kRingBytes, "6: exactly one entry remains");
        check(budget.check_invariants(), "6: invariants hold");
    }

    // ---- 7: several leases destroyed in different orders ----------------------------------
    {
        const int forward[6] = {0, 1, 2, 3, 4, 5};
        const int shuffled[6] = {3, 0, 5, 2, 4, 1};
        destroy_in_order(forward, "7a");
        destroy_in_order(shuffled, "7b");
    }

    // ---- 8: negative owner lifetime, in a forked child ------------------------------------
#if defined(_WIN32)
    skip("8: the negative owner-lifetime case needs POSIX fork");
#else
    {
        std::fflush(nullptr);
        const pid_t pid = fork();
        if (pid == 0) {
            const int rc = owner_lifetime_child();
            std::fflush(nullptr);
            _exit(rc); // no static destructors: the child's only job is the lifetime probe
        }
        if (pid < 0) {
            check(false, "8: fork");
        } else {
            int status = 0;
            pid_t waited = 0;
            do {
                waited = waitpid(pid, &status, 0);
            } while (waited < 0 && errno == EINTR);
            if (waited < 0) {
                check(false, "8: waitpid");
            } else if (WIFSIGNALED(status)) {
                check(false, "8: the child died on a signal after the owner was destroyed (use-after-free)");
            } else if (!WIFEXITED(status)) {
                check(false, "8: the child did not exit normally");
            } else {
                const int code = WEXITSTATUS(status);
                if (code == 0)
                    check(true, "8: every Lease operation after owner destruction was safe");
                else
                    check(false, "8: the child reported code " + std::to_string(code));
            }
        }
    }
#endif

    // ---- 9: concurrent reserve/quarantine, then a single-threaded move/destroy phase ------
    // TSan evidence: the budget counters are under the budget mutex, the vector under the test's.
    {
        QuarantineBudget<8> budget(Limits{8 * (kBounce + kRingBytes), 8, 8, 8});
        Request req = one_request();
        std::mutex held_mu;
        std::vector<Lease> held;
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                for (int i = 0; i < 20; ++i) {
                    Lease l;
                    if (!budget.reserve(&req, 1, &l)) continue;
                    l.activate();
                    l.quarantine();
                    std::lock_guard<std::mutex> lk(held_mu);
                    held.push_back(std::move(l));
                }
            });
        }
        for (auto & t : threads) t.join();
        check(held.size() == 8 && budget.stats().quarantined == 8,
              "9: exactly the budget is quarantined across threads");
        check(budget.check_invariants(), "9: invariants hold after the contention");
        std::vector<QuarantineBundle> bundles;
        bundles.reserve(held.size());
        for (Lease & l : held) {
            QuarantineBundle b;
            b.lease = std::move(l);
            bundles.push_back(std::move(b));
        }
        bundles.clear(); // every bundle's destructor refuses to release a quarantined entry
        check(budget.stats().quarantined == 8, "9: destroying every quarantined lease kept the accounting");
        check(budget.check_invariants(), "9: invariants hold at the end");
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
