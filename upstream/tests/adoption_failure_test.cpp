// Stage 2V: adoption failure and ownership retention (F-04).
//
// The contract under test:
//   - adopt() is all-or-nothing for the bundle: on false nothing was moved, and the caller
//     still owns every resource.
//   - Every resource keeps a reachable owner: a registry entry, the emergency retention store,
//     or (last resort) a documented retained leak that is logged.
//   - A stamped ledger must name the bundle's own lease (id and generation); a mismatch is
//     refused without moving anything.
//   - Only a Quarantined lease may be adopted: any other state could release its accounting
//     while the ring and the bounce stay retained.
//   - No double adoption, no double destruction, no early free.
//
// Evidence class: FakeRing. Every ring is a deterministic fake and every failure is injected
// by a test-controlled condition (a full registry, a mismatched ledger stamp, a non-Quarantined
// lease). The manager cases do no I/O at all; the FileReader case uses the BMOE_TEST_SEAMS
// async fake, exactly like quarantine_transfer_test.cpp. No kernel behaviour is claimed.
//
// Safety: every ring and every bounce stays alive until process end; nothing here frees, reuses
// or reclaims a quarantined resource.
#include "async_io.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const char * what) { std::printf("[SKIP] %s\n", what); }

// A ring that counts its own destruction: the whole point of quarantine is that this stays 0
// for every ring that was ever handed to the manager or the emergency store.
struct FakeRing final : Ring {
    explicit FakeRing(size_t mapping) : mapping_(mapping) {}
    ~FakeRing() override { ++destroyed; }
    bool ready() const override { return true; }
    bool has_sqe() override { return false; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    void seen() override {}
    size_t mapping_bytes() const override { return mapping_; }

    static std::atomic<int> destroyed;
    size_t mapping_;
};
std::atomic<int> FakeRing::destroyed{0};

static constexpr size_t kBounce = 4096;
static constexpr size_t kRingBytes = 8192;

// Reserve one lease, activate it and (optionally) quarantine it, then fill a bundle around a
// fresh fake ring. `stamp` writes the ledger's lease identity the way FileReader does at close.
template <std::size_t Capacity>
static QuarantineBundle make_bundle(QuarantineBudget<Capacity> & budget, FakeRing *& raw, void * bounce,
                                    size_t bytes, bool stamp = true, bool quarantine_lease = true) {
    Request req;
    req.bounce_bytes = bytes;
    req.ring_mapping_bytes = kRingBytes;
    req.rings = 1;
    req.fds = 1;
    Lease lease;
    if (budget.reserve(&req, 1, &lease)) {
        lease.activate();
    }
    QuarantineBundle bundle;
    bundle.ring.reset(new FakeRing(kRingBytes));
    raw = static_cast<FakeRing *>(bundle.ring.get());
    bundle.bounce = bounce;
    bundle.bounce_bytes = bytes;
    bundle.lease = std::move(lease);
    if (quarantine_lease) bundle.lease.quarantine();
    if (stamp) {
        bundle.ledger.lease_id = bundle.lease.id();
        bundle.ledger.lease_generation = bundle.lease.generation();
    }
    return bundle;
}

// ── allocation counter (test-only instrumentation, the technique of quarantine_saturation_test) ──
// Process-wide replacements of the C++ allocation functions; they count only while armed.
// Covered families: ordinary, array, aligned and nothrow operator new (scalar and array), i.e.
// every overload of the replaceable operator-new family. NOT covered: the C heap (malloc and
// posix_memalign, which pio::alloc_aligned uses). No check below claims more than "the replaced
// operator-new family allocated nothing". Nothing in production changes.
static std::atomic<long long> g_allocs{0};
static std::atomic<bool> g_armed{false};

static void note_alloc() {
    if (g_armed.load(std::memory_order_relaxed)) g_allocs.fetch_add(1, std::memory_order_relaxed);
}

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

// ── 1: adoption fails before any resource transfer (empty bundle) ─────────────────────────────
static void case_1_empty_bundle() {
    QuarantineManager<2> manager;
    const int before = FakeRing::destroyed.load();
    QuarantineBundle empty;
    check(!manager.adopt(empty), "1: an empty bundle is refused");
    check(manager.size() == 0 && !manager.entry(0).used, "1: no registry entry was used");
    check(!empty.ring && !empty.bounce && !empty.lease.valid(), "1: the empty bundle is unchanged");
    check(!manager.adopt(empty), "1: a second attempt is refused too");
    check(!manager.retain_emergency(empty), "1: an empty bundle is not retained");
    check(manager.emergency_size() == 0, "1: no emergency slot was used");
    check(FakeRing::destroyed.load() == before, "1: nothing was destroyed");
}

// ── 2: failure after the ring is in the bundle ────────────────────────────────────────────────
static void case_2_ring_in_bundle() {
    const int before = FakeRing::destroyed.load();
    FakeRing * raw = nullptr;
    {
        QuarantineManager<2> manager;
        QuarantineBundle bundle;
        bundle.ring.reset(new FakeRing(kRingBytes));
        raw = static_cast<FakeRing *>(bundle.ring.get());
        bundle.ledger.lease_id = 424242; // stamped, but the bundle carries no lease to match it
        check(!manager.adopt(bundle), "2: a stamped ledger without its lease is refused");
        check(bundle.ring.get() == raw, "2: the ring stays in the bundle on refusal");
        check(manager.size() == 0 && !manager.entry(0).used, "2: the registry was not touched");
        check(FakeRing::destroyed.load() == before, "2: the ring was not destroyed");
        check(manager.retain_emergency(bundle), "2: the refused bundle is kept in emergency retention");
        check(!bundle.ring, "2: the emergency store took ownership of the ring");
        const auto e = manager.emergency_entry(0);
        check(e.used && e.ring == raw, "2: the ring is reachable through emergency_entry");
        check(manager.emergency_size() == 1, "2: one emergency slot is recorded");
        check(FakeRing::destroyed.load() == before, "2: retention destroyed nothing");
    }
    check(FakeRing::destroyed.load() == before, "2: the manager destructor leaks rather than frees");
}

// ── 3: failure after the bounce is in the bundle ─────────────────────────────────────────────
static void case_3_bounce_in_bundle() {
    const int before = FakeRing::destroyed.load();
    unsigned char bounce[64];
    for (size_t i = 0; i < sizeof bounce; ++i) bounce[i] = (unsigned char) (0xA0 + i);
    FakeRing * raw = nullptr;
    {
        QuarantineManager<2> manager;
        QuarantineBundle bundle;
        bundle.ring.reset(new FakeRing(kRingBytes));
        raw = static_cast<FakeRing *>(bundle.ring.get());
        bundle.bounce = bounce;
        bundle.bounce_bytes = sizeof bounce;
        bundle.ledger.lease_id = 424242;
        check(!manager.adopt(bundle), "3: the stamped bundle without its lease is refused");
        check(bundle.ring.get() == raw && bundle.bounce == bounce && bundle.bounce_bytes == sizeof bounce,
              "3: the ring and the bounce stay in the bundle");
        check(FakeRing::destroyed.load() == before, "3: nothing was destroyed");
        check(manager.retain_emergency(bundle), "3: the refused bundle is retained");
        const auto e = manager.emergency_entry(0);
        check(e.used && e.ring == raw && e.bounce == bounce && e.bounce_bytes == sizeof bounce,
              "3: the ring, the bounce and its size are reachable");
        bool intact = true;
        for (size_t i = 0; i < sizeof bounce; ++i) intact = intact && bounce[i] == (unsigned char) (0xA0 + i);
        check(intact, "3: the retained bounce was not freed or reused");
    }
    check(FakeRing::destroyed.load() == before, "3: the manager destructor frees nothing");
}

// ── 4: lease identity validation failure ─────────────────────────────────────────────────────
static void case_4_lease_identity() {
    QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    FakeRing * raw = nullptr;
    int bounce = 0;
    QuarantineBundle bundle = make_bundle(budget, raw, &bounce, kBounce);
    const uint64_t lease_id = bundle.lease.id();
    bundle.ledger.lease_id = lease_id + 1000;
    bundle.ledger.lease_generation = bundle.lease.generation();
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        check(bundle.lease.valid() && bundle.lease.state() == State::Quarantined,
              "4: the bundle itself is complete");
        check(!manager.adopt(bundle), "4: a ledger naming another lease is refused");
        check(bundle.ring.get() == raw && bundle.bounce == &bounce && bundle.lease.valid() &&
                  bundle.lease.id() == lease_id,
              "4: the refusal moved nothing");
        check(manager.size() == 0 && !manager.entry(0).used, "4: no entry was stored");
        check(budget.stats().quarantined == 1, "4: the lease is still accounted");
        check(budget.check_invariants(), "4: the budget invariants hold");
        check(FakeRing::destroyed.load() == before, "4: nothing was destroyed");
        check(manager.retain_emergency(bundle), "4: the refused bundle is retained");
        check(manager.emergency_entry(0).lease_id == lease_id,
              "4: the emergency record keeps the lease identity");
    }
    check(FakeRing::destroyed.load() == before, "4: the manager destructor frees nothing");
}

// ── 5: generation mismatch ───────────────────────────────────────────────────────────────────
static void case_5_generation_mismatch() {
    QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    FakeRing * raw = nullptr;
    int bounce = 0;
    QuarantineBundle bundle = make_bundle(budget, raw, &bounce, kBounce);
    const uint64_t lease_id = bundle.lease.id();
    const uint32_t generation = bundle.lease.generation();
    bundle.ledger.lease_id = lease_id;
    bundle.ledger.lease_generation = generation + 1;
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        check(!manager.adopt(bundle), "5: a ledger with the wrong generation is refused");
        check(bundle.ring.get() == raw && bundle.lease.valid() && bundle.lease.id() == lease_id &&
                  bundle.lease.generation() == generation,
              "5: the refusal moved nothing");
        check(manager.size() == 0 && !manager.entry(0).used, "5: no entry was stored");
        check(budget.stats().quarantined == 1 && budget.check_invariants(),
              "5: the lease is still accounted and the invariants hold");
        check(FakeRing::destroyed.load() == before, "5: nothing was destroyed");
        check(manager.retain_emergency(bundle), "5: the refused bundle is retained");
        const auto e = manager.emergency_entry(0);
        check(e.lease_id == lease_id && e.lease_generation == generation,
              "5: the emergency record keeps the real lease identity");
    }
    check(FakeRing::destroyed.load() == before, "5: the manager destructor frees nothing");
}

// ── 6: manager full -> emergency retention ───────────────────────────────────────────────────
static void case_6_manager_full() {
    QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
    int bounce1 = 0, bounce2 = 0, bounce3 = 0;
    FakeRing *r1 = nullptr, *r2 = nullptr, *r3 = nullptr;
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        QuarantineBundle one = make_bundle(budget, r1, &bounce1, kBounce);
        QuarantineBundle two = make_bundle(budget, r2, &bounce2, kBounce);
        QuarantineBundle three = make_bundle(budget, r3, &bounce3, kBounce);
        check(manager.adopt(one) && manager.adopt(two), "6: two bundles fill a capacity-2 manager");
        check(manager.size() == 2, "6: the registry is full");
        check(!manager.adopt(three), "6: the third adoption is refused");
        check(three.ring.get() == r3 && three.bounce == &bounce3 && three.lease.valid(),
              "6: the refused bundle keeps every resource");
        check(manager.emergency_size() == 0, "6: a refused adopt alone does not touch the emergency store");
        check(manager.retain_emergency(three), "6: the refused bundle is moved to emergency retention");
        check(!three.ring && !three.bounce && !three.lease.valid(),
              "6: the emergency store took the whole bundle");
        const auto e = manager.emergency_entry(0);
        check(e.used && e.ring == r3 && e.bounce == &bounce3 && e.bounce_bytes == kBounce,
              "6: ring, bounce and size are reachable");
        check(e.lease_state == State::Quarantined, "6: the lease is recorded as Quarantined");
        check(manager.emergency_size() == 1 && manager.size() == 2, "6: both stores are consistent");
        const Stats s = budget.stats();
        check(s.quarantined == 3 && budget.check_invariants(), "6: all three leases stay accounted");
        check(FakeRing::destroyed.load() == before, "6: nothing was destroyed");
    }
    check(FakeRing::destroyed.load() == before,
          "6/15: the manager destructor leaks every stored ring instead of destroying it");
}

// ── 7: registry full (Capacity) while the budget still has entries ──────────────────────────
static void case_7_registry_full_budget_entries() {
    QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    QuarantineBudget<2> other(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    int b1 = 0, b2 = 0, b3 = 0;
    FakeRing *r1 = nullptr, *r2 = nullptr, *r3 = nullptr;
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        QuarantineBundle one = make_bundle(budget, r1, &b1, kBounce);
        QuarantineBundle two = make_bundle(budget, r2, &b2, kBounce);
        check(manager.adopt(one) && manager.adopt(two), "7: two entries fill the registry");
        const auto e0 = manager.entry(0);
        const auto e1 = manager.entry(1);
        const Stats before_stats = budget.stats();
        check(before_stats.quarantined == 2 && before_stats.total_bytes > 0,
              "7: the budget still accounts for two quarantined entries");
        QuarantineBundle three = make_bundle(other, r3, &b3, kBounce);
        check(!manager.adopt(three), "7: the full registry refuses the third bundle");
        const Stats after_stats = budget.stats();
        check(after_stats.quarantined == before_stats.quarantined &&
                  after_stats.total_bytes == before_stats.total_bytes,
              "7: the refusal moved no budget counter");
        check(manager.entry(0).lease_id == e0.lease_id && manager.entry(1).lease_id == e1.lease_id,
              "7: no stored entry was overwritten");
        check(manager.entry(0).ring == r1 && manager.entry(1).ring == r2, "7: the stored rings are unchanged");
        check(other.stats().quarantined == 1, "7: the refused bundle's lease is still accounted");
        check(three.ring.get() == r3 && three.bounce == &b3, "7: the refused bundle keeps its resources");
        check(manager.retain_emergency(three), "7: the refused bundle is retained");
        check(manager.emergency_entry(0).ring == r3, "7: its ring is reachable");
        check(FakeRing::destroyed.load() == before, "7: nothing was destroyed");
    }
    check(FakeRing::destroyed.load() == before, "7: the manager destructor frees nothing");
}

// ── 8: incomplete bundle (resources without a lease) ────────────────────────────────────────
static void case_8_incomplete_bundle() {
    const int before = FakeRing::destroyed.load();
    unsigned char bounce[16] = {1, 2, 3};
    FakeRing * raw = nullptr;
    {
        QuarantineManager<2> manager;
        QuarantineBundle bundle;
        bundle.ring.reset(new FakeRing(kRingBytes));
        raw = static_cast<FakeRing *>(bundle.ring.get());
        bundle.bounce = bounce;
        bundle.bounce_bytes = sizeof bounce;
        check(!bundle.lease.valid() && bundle.ledger.lease_id == 0,
              "8: the bundle has resources but no lease and no stamp");
        check(!manager.adopt(bundle), "8: a bundle without a lease is refused (no accounting handle)");
        check(bundle.ring.get() == raw && bundle.bounce == bounce, "8: the refusal moved nothing");
        check(manager.size() == 0 && !manager.entry(0).used, "8: no entry was stored");
        check(manager.retain_emergency(bundle), "8: the incomplete bundle is retained, not dropped");
        const auto e = manager.emergency_entry(0);
        check(e.used && e.ring == raw && e.bounce == bounce, "8: the resources are reachable");
        check(e.lease_id == 0 && e.lease_state == State::Empty, "8: the record shows there was no lease");
        check(FakeRing::destroyed.load() == before, "8: nothing was destroyed");
    }
    check(FakeRing::destroyed.load() == before, "8: the manager destructor frees nothing");
}

// ── 9: inconsistent ledger (stamped lease is not Quarantined) ───────────────────────────────
static void case_9_inconsistent_ledger() {
    QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    FakeRing * raw = nullptr;
    int bounce = 0;
    QuarantineBundle bundle = make_bundle(budget, raw, &bounce, kBounce, /*stamp=*/true, /*quarantine_lease=*/false);
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        check(bundle.lease.state() == State::Active, "9: the lease is only Active");
        check(bundle.ledger.lease_id == bundle.lease.id() &&
                  bundle.ledger.lease_generation == bundle.lease.generation(),
              "9: the ledger is stamped with this very lease");
        check(!manager.adopt(bundle),
              "9: a non-Quarantined lease is refused (its accounting could still be released)");
        check(bundle.ring.get() == raw && bundle.lease.valid() && bundle.lease.state() == State::Active,
              "9: the refusal moved nothing");
        check(manager.size() == 0 && !manager.entry(0).used, "9: no entry was stored");
        check(FakeRing::destroyed.load() == before, "9: nothing was destroyed");
        // The caller's recovery: quarantine the lease, then retain the whole record.
        check(bundle.lease.quarantine(), "9: the lease can still be quarantined");
        check(manager.retain_emergency(bundle), "9: the recovered bundle is retained");
        check(manager.emergency_entry(0).lease_state == State::Quarantined,
              "9: the emergency record now shows a Quarantined lease");
        check(budget.stats().quarantined == 1 && budget.check_invariants(),
              "9: the lease stays accounted");
    }
    check(FakeRing::destroyed.load() == before, "9: the manager destructor frees nothing");
}

// ── 10: repeated adoption attempt on the same bundle ────────────────────────────────────────
static void case_10_repeated_adoption() {
    QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    FakeRing * raw = nullptr;
    int bounce = 0;
    QuarantineBundle bundle = make_bundle(budget, raw, &bounce, kBounce);
    const uint64_t lease_id = bundle.lease.id();
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        check(manager.adopt(bundle), "10: the first adoption succeeds");
        check(!bundle.ring && !bundle.bounce && !bundle.lease.valid(), "10: the bundle is emptied");
        check(!manager.adopt(bundle), "10/14: the second adoption of the same bundle is refused");
        check(manager.size() == 1, "10/14: no second entry appeared");
        check(manager.entry(0).ring == raw && manager.entry(0).lease_id == lease_id,
              "10/14: the stored entry is unchanged");
        check(manager.emergency_size() == 0, "10: nothing was moved to the emergency store");
        check(FakeRing::destroyed.load() == before, "10/15: nothing was destroyed");
    }
    check(FakeRing::destroyed.load() == before, "10: the manager destructor frees nothing");
}

// ── 12: several bundles where one fails ─────────────────────────────────────────────────────
static void case_12_several_bundles_one_fails() {
    QuarantineBudget<3> budget(Limits{3 * (kBounce + kRingBytes), 3, 3, 3});
    int b1 = 0, b2 = 0, b3 = 0;
    FakeRing *r1 = nullptr, *r2 = nullptr, *r3 = nullptr;
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        QuarantineBundle one = make_bundle(budget, r1, &b1, kBounce);
        QuarantineBundle two = make_bundle(budget, r2, &b2, kBounce);
        QuarantineBundle three = make_bundle(budget, r3, &b3, kBounce);
        const uint64_t id1 = one.lease.id();
        const uint64_t id2 = two.lease.id();
        check(manager.adopt(one) && manager.adopt(two), "12: the first two bundles are adopted");
        check(!manager.adopt(three), "12: the third bundle fails");
        check(manager.size() == 2 && manager.entry(0).ring == r1 && manager.entry(1).ring == r2,
              "12: the successful adoptions are untouched");
        check(manager.entry(0).lease_id == id1 && manager.entry(1).lease_id == id2,
              "12: their lease identities are untouched");
        check(three.ring.get() == r3 && three.lease.valid(), "12: the failed bundle keeps its resources");
        check(manager.retain_emergency(three), "12: the failed bundle is retained");
        check(manager.emergency_entry(0).ring == r3, "12: it is reachable in the emergency store");
        check(FakeRing::destroyed.load() == before, "12: nothing was destroyed");
    }
    check(FakeRing::destroyed.load() == before, "12: the manager destructor frees nothing");
}

// ── 13: every resource has a trackable owner ────────────────────────────────────────────────
static void case_13_trackable_owner() {
    QuarantineBudget<3> budget(Limits{3 * (kBounce + kRingBytes), 3, 3, 3});
    int b1 = 0, b2 = 0, b3 = 0;
    FakeRing *r1 = nullptr, *r2 = nullptr, *r3 = nullptr;
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        QuarantineBundle one = make_bundle(budget, r1, &b1, kBounce);
        QuarantineBundle two = make_bundle(budget, r2, &b2, kBounce);
        QuarantineBundle three = make_bundle(budget, r3, &b3, kBounce);
        check(manager.adopt(one) && manager.adopt(two), "13: two bundles are adopted");
        check(!manager.adopt(three), "13: the third cannot be adopted");
        check(manager.retain_emergency(three), "13: and is retained instead");
        check(manager.entry(0).ring == r1 && manager.entry(1).ring == r2,
              "13: the adopted rings have registry entries");
        check(manager.emergency_entry(0).ring == r3,
              "13: the refused ring has an emergency entry");
        check(manager.entry(0).bounce == &b1 && manager.entry(1).bounce == &b2 &&
                  manager.emergency_entry(0).bounce == &b3,
              "13: every bounce has the same owner as its ring");
        check(FakeRing::destroyed.load() == before, "13: no resource was destroyed while owned");
    }
    check(FakeRing::destroyed.load() == before, "13: ownership ends in a documented leak, never a free");
}

// ── 14-16: no double adoption, no double destruction, no unproven free ─────────────────────
static void case_14_15_16_ownership() {
    QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
    int b1 = 0, b2 = 0;
    FakeRing *r1 = nullptr, *r2 = nullptr;
    const int before = FakeRing::destroyed.load();
    {
        QuarantineManager<2> manager;
        QuarantineBundle one = make_bundle(budget, r1, &b1, kBounce);
        QuarantineBundle two = make_bundle(budget, r2, &b2, kBounce);
        check(manager.adopt(one), "14: the first adoption succeeds");
        check(!manager.adopt(one), "14: the same bundle cannot be adopted twice");
        check(manager.adopt(two), "14: the second bundle is still adoptable");
        check(!manager.adopt(two), "14: and it cannot be adopted twice either");
        check(manager.size() == 2, "14: exactly two entries exist");
        check(manager.entry(0).ring == r1 && manager.entry(1).ring == r2,
              "14: each ring has exactly one registry entry");
        check(FakeRing::destroyed.load() == before, "15: no owned ring was destroyed");
        check(manager.entry(0).lease_state == State::Quarantined &&
                  manager.entry(1).lease_state == State::Quarantined,
              "16: no lease was released while its resources are retained");
    }
    check(FakeRing::destroyed.load() == before, "15/16: teardown leaks instead of destroying or freeing");
}

// ── 17: no new allocation inside the tested poisoning path ─────────────────────────────────
static void case_17_no_allocation() {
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
    check(probe == 4, "17: the counter sees scalar, array, aligned and nothrow new (" + std::to_string(probe) + ")");

    QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
    QuarantineManager<2> manager;
    FakeRing *r1 = nullptr, *r2 = nullptr, *r3 = nullptr;
    int b1 = 0, b2 = 0, b3 = 0;

    QuarantineBundle good = make_bundle(budget, r1, &b1, kBounce);
    bool adopted = false;
    long long allocs = count_allocs([&] { adopted = manager.adopt(good); });
    check(adopted && allocs == 0,
          "17: a successful adopt allocated nothing through the replaced operator-new family (" +
              std::to_string(allocs) + ")");

    QuarantineBundle second = make_bundle(budget, r2, &b2, kBounce);
    adopted = false;
    allocs = count_allocs([&] { adopted = manager.adopt(second); });
    check(adopted && allocs == 0,
          "17: the second adopt allocated nothing through the replaced operator-new family (" +
              std::to_string(allocs) + ")");

    QuarantineBundle bad = make_bundle(budget, r3, &b3, kBounce);
    bad.ledger.lease_id = bad.lease.id() + 1;
    bool refused = false;
    allocs = count_allocs([&] { refused = !manager.adopt(bad); });
    check(refused && allocs == 0,
          "17: a refused adopt allocated nothing through the replaced operator-new family (" +
              std::to_string(allocs) + ")");

    allocs = count_allocs([&] { manager.retain_emergency(bad); });
    check(allocs == 0,
          "17: emergency retention allocated nothing through the replaced operator-new family (" +
              std::to_string(allocs) + ")");
    check(manager.emergency_entry(0).ring == r3, "17: the retained ring is the one that was refused");
}

// ── the FileReader fake async backend (BMOE_TEST_SEAMS), as in quarantine_transfer_test ─────
class FakeAsync final : public AsyncIOReader {
public:
    FakeAsync() : ledger{next_ring_identity()} {}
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
    std::unique_ptr<FakeRing> ring_;
    PendingLedger ledger;
};

static std::vector<FakeRing *> g_rings;
static std::vector<FakeAsync *> g_fakes;

static std::unique_ptr<AsyncIOReader> test_factory() {
    std::unique_ptr<FakeRing> ring(new FakeRing(kRingBytes));
    g_rings.push_back(ring.get());
    FakeAsync * fake = new FakeAsync(std::move(ring));
    g_fakes.push_back(fake);
    return std::unique_ptr<AsyncIOReader>(fake);
}

static void reset_factory() {
    g_rings.clear();
    g_fakes.clear();
    FileReader::set_async_io_factory_for_test(&test_factory);
}

// ── 11: close() after a failed adoption; 17: the close allocates nothing ────────────────────
//
// The runtime manager is filled to Capacity with bundles whose leases live in an external
// budget (the manager does not know which budget a lease came from), and the emergency store is
// pre-filled either completely (last-resort path) or up to one free slot (emergency path). A
// poisoned lane then cannot be adopted, and close() must retain it instead of losing it.
static void case_11_close_after_failed_adoption(const std::string & path, bool emergency_full) {
    QuarantineBudget<kQuarantineCapacity> fill_budget(Limits{1ull << 30, kQuarantineCapacity, kQuarantineCapacity,
                                                              kQuarantineCapacity});
    int fill_bounce = 0;
    const int before = FakeRing::destroyed.load();
    {
        auto rt = QuarantineRuntime::create(Limits{8ull << 20, 8, 8, 4});
        const std::size_t emergency_capacity = QuarantineManager<kQuarantineCapacity>::kEmergencyCapacity;

        // Fill the registry: every adoption takes a valid quarantined lease.
        std::size_t filled = 0;
        for (; filled < kQuarantineCapacity; ++filled) {
            FakeRing * raw = nullptr;
            QuarantineBundle bundle = make_bundle(fill_budget, raw, &fill_bounce, 64);
            if (!rt->hooks()->adopt(bundle)) break;
        }
        check(filled == kQuarantineCapacity, "11: the runtime manager's registry is filled to Capacity");
        check(rt->stats().stored == kQuarantineCapacity, "11: the runtime reports the full registry");

        // Pre-fill the emergency store: all slots, or all but the last one.
        const std::size_t want = emergency_full ? emergency_capacity : emergency_capacity - 1;
        std::size_t retained = 0;
        for (; retained < want; ++retained) {
            QuarantineBundle probe;
            probe.bounce = &fill_bounce;
            probe.bounce_bytes = 8;
            if (!rt->hooks()->retain_emergency(probe)) break;
        }
        check(retained == want, "11: the emergency store was pre-filled as intended");

        if (async_io_ring_mapping_bound() == 0) {
            skip("11: no ring backend in this build, the lane cannot take the asynchronous path");
        } else {
            reset_factory();
            int bounce_seen = 0;
            unsigned char * bounce = nullptr;
            {
                FileReader reader;
                reader.set_quarantine_runtime(rt);
                if (!reader.open(path, 1, true, 1u << 20)) {
                    check(false, "11: the reader opens");
                } else if (!reader.direct()) {
                    skip("11: O_DIRECT not in effect, the asynchronous path does not exist here");
                    reader.close();
                } else {
                    FakeAsync * fake = g_fakes.at(0);
                    fake->poison = true;
                    std::vector<unsigned char> buf(1u << 20);
                    check(reader.read(0, buf.data(), 0, buf.size()) < 0, "11: the lane poisons");
                    bounce = static_cast<unsigned char *>(fake->last_buf);
                    check(bounce != nullptr, "11: the lane's bounce is known");
                    if (bounce) std::memset(bounce, 0xEE, 4096); // a late kernel write would land here
                    long long allocs = 0;
                    allocs = count_allocs([&] { reader.close(); });
                    check(allocs == 0,
                          "11/17: the failed-adoption close allocated nothing through the replaced operator-new "
                          "family (" +
                              std::to_string(allocs) + ")");

                    const QuarantineStats s = rt->stats();
                    check(s.stored == kQuarantineCapacity, "11: no entry was added to the registry");
                    check(s.budget.quarantined == 1, "11: the failed lane's lease stays Quarantined");
                    check(rt->check_invariants(), "11: the budget invariants hold after the failure");
                    check(FakeRing::destroyed.load() == before, "11: no ring was destroyed by the failed adoption");
                    if (bounce) check(bounce[0] == 0xEE, "11/16: the quarantined bounce was not freed or reused");

                    if (!emergency_full) {
                        QuarantineBundle probe;
                        probe.bounce = &bounce_seen;
                        probe.bounce_bytes = 8;
                        check(!rt->hooks()->retain_emergency(probe),
                              "11: the lane took the last emergency slot");
                    } else {
                        std::printf("[NOTE] 11: the emergency store was full - the documented last-resort "
                                    "release-and-leak path ran (the error log above is expected)\n");
                    }

                    reader.close(); // second close: nothing may be adopted, freed or charged twice
                    check(rt->stats().stored == kQuarantineCapacity, "11: a second close adds no entry");
                    check(rt->stats().budget.quarantined == 1, "11: a second close keeps the accounting");
                    check(FakeRing::destroyed.load() == before, "11: a second close destroys nothing");
                }
            }
            check(FakeRing::destroyed.load() == before, "11: the reader's destruction frees nothing");
            rt.reset();
            check(FakeRing::destroyed.load() == before,
                  "11/15: destroying the runtime leaks every retained ring instead of destroying it");
        }
    }
    check(FakeRing::destroyed.load() == before, "11: every ring is still alive at the end of the case");
}

int main() {
    const std::string path = "adoption_failure_scratch.bin";
    {
        const uint64_t size = 8ull << 20;
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = (unsigned char) ((i * 131u + 7u) & 0xffu);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 2;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }

    case_1_empty_bundle();
    case_2_ring_in_bundle();
    case_3_bounce_in_bundle();
    case_4_lease_identity();
    case_5_generation_mismatch();
    case_6_manager_full();
    case_7_registry_full_budget_entries();
    case_8_incomplete_bundle();
    case_9_inconsistent_ledger();
    case_10_repeated_adoption();
    case_11_close_after_failed_adoption(path, /*emergency_full=*/false);
    case_11_close_after_failed_adoption(path, /*emergency_full=*/true);
    case_12_several_bundles_one_fails();
    case_13_trackable_owner();
    case_14_15_16_ownership();
    case_17_no_allocation();

    FileReader::set_async_io_factory_for_test(nullptr);
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
