// Stage 2B: the ownership half of the process-wide quarantine budget. The manager adopts a
// poisoned lane's ring, bounce and lease into fixed-capacity storage, never frees them, and
// refuses a bundle that holds nothing (so one bundle can never be adopted twice). No kernel I/O
// here: a fake ring stands in for the real one.
#include "quarantine_manager.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// A ring that counts its own destruction: the whole point of quarantine is that this stays 0.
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

static constexpr uint64_t kBounce = 1u << 20;
static constexpr uint64_t kRingBytes = 8192;

// Reserve one lease, activate and quarantine it, and fill a bundle around a fresh fake ring.
template <std::size_t Capacity>
static QuarantineBundle make_bundle(QuarantineBudget<Capacity> & budget, FakeRing *& raw, void * bounce,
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
    bundle.ring.reset(new FakeRing(kRingBytes));
    raw = static_cast<FakeRing *>(bundle.ring.get());
    bundle.bounce = bounce;
    bundle.bounce_bytes = bytes;
    bundle.lease = std::move(lease);
    bundle.lease.quarantine();
    return bundle;
}

int main() {
    // Move-only by construction: no copy, no move assignment (a move assignment would destroy
    // the target's ring through unique_ptr's operator=).
    static_assert(!std::is_copy_constructible<QuarantineBundle>::value, "no copy");
    static_assert(!std::is_copy_assignable<QuarantineBundle>::value, "no copy assign");
    static_assert(std::is_move_constructible<QuarantineBundle>::value, "move construct");
    static_assert(!std::is_move_assignable<QuarantineBundle>::value, "no move assign");
    check(true, "1: QuarantineBundle is move-only");

    // 2-6: one adoption keeps the ring, the bounce and the accounting.
    {
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        QuarantineManager<4> manager;
        FakeRing * raw = nullptr;
        int bounce = 0;
        QuarantineBundle bundle = make_bundle(budget, raw, &bounce, kBounce);
        const uint64_t lease_id = bundle.lease.id();
        check(manager.adopt(bundle), "2: a full bundle is adopted");
        check(!bundle.ring && !bundle.bounce && !bundle.lease.valid(), "2: the bundle is emptied by the move");
        check(manager.size() == 1, "3: one entry is stored");
        const auto e = manager.entry(0);
        check(e.used && e.ring == raw && e.bounce == &bounce && e.bounce_bytes == kBounce,
              "4: the ring, the bounce and its size are stored");
        check(e.lease_id == lease_id && e.lease_state == State::Quarantined, "5: the lease stays quarantined");
        const Stats s = budget.stats();
        check(s.quarantined == 1 && s.total_bytes == kBounce + kRingBytes && budget.check_invariants(),
              "6: the budget still accounts for the adopted resources");
        check(FakeRing::destroyed.load() == 0, "7: adoption does not destroy the ring");
        check(!manager.adopt(bundle), "8: an emptied bundle is refused (no double adopt)");
        check(manager.size() == 1, "8: no second entry appeared");
        manager.adopt(bundle);
    }

    // 9: a full manager refuses without freeing anything.
    {
        const int before = FakeRing::destroyed.load();
        QuarantineBudget<2> budget(Limits{2 * (kBounce + kRingBytes), 2, 2, 2});
        QuarantineManager<2> manager;
        FakeRing * r1 = nullptr;
        FakeRing * r2 = nullptr;
        FakeRing * r3 = nullptr;
        int b = 0;
        QuarantineBundle one = make_bundle(budget, r1, &b, kBounce);
        QuarantineBundle two = make_bundle(budget, r2, &b, kBounce);
        QuarantineBundle three = make_bundle(budget, r3, &b, kBounce);
        check(manager.adopt(one) && manager.adopt(two), "9: two entries fill a capacity-2 manager");
        check(!manager.adopt(three), "9: the third adoption is refused");
        check(three.ring.get() == r3 && three.bounce == &b, "9: the refused bundle keeps its resources");
        check(FakeRing::destroyed.load() == before, "9: nothing was destroyed by the refusal");
        three.ring.reset(); // the test knows no kernel owns it; production never does this
        check(FakeRing::destroyed.load() == before + 1, "9: the test cleanup destroyed exactly one");
    }

    // 10: the manager's destructor releases its rings instead of destroying them.
    {
        const int before = FakeRing::destroyed.load();
        {
            QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
            QuarantineManager<4> manager;
            FakeRing * raw = nullptr;
            int b = 0;
            QuarantineBundle bundle = make_bundle(budget, raw, &b, kBounce);
            manager.adopt(bundle);
        }
        check(FakeRing::destroyed.load() == before, "10: the manager destructor leaks instead of freeing");
    }

    // 11: an un-adopted bundle leaks its ring instead of destroying it.
    {
        const int before = FakeRing::destroyed.load();
        {
            QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
            FakeRing * raw = nullptr;
            int b = 0;
            QuarantineBundle bundle = make_bundle(budget, raw, &b, kBounce);
            check(raw != nullptr, "11: the bundle owns a ring");
        }
        check(FakeRing::destroyed.load() == before, "11: the bundle destructor does not destroy the ring");
    }

    // 12-13: concurrent adoption never exceeds the capacity and the accounting stays exact.
    {
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        QuarantineManager<4> manager;
        std::atomic<int> adopted{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t) {
            ts.emplace_back([&, t] {
                Request req;
                req.bounce_bytes = kBounce;
                req.ring_mapping_bytes = kRingBytes;
                req.rings = 1;
                req.fds = 1;
                Lease lease;
                if (!budget.reserve(&req, 1, &lease)) return;
                lease.activate();
                QuarantineBundle bundle;
                bundle.ring.reset(new FakeRing(kRingBytes));
                bundle.bounce = (void *) (uintptr_t) (t + 1);
                bundle.bounce_bytes = kBounce;
                bundle.lease = std::move(lease);
                bundle.lease.quarantine();
                if (manager.adopt(bundle)) ++adopted;
                else bundle.ring.reset();
            });
        }
        for (auto & t : ts) t.join();
        const Stats s = budget.stats();
        check(adopted.load() == 4 && manager.size() == 4 && s.quarantined == 4 && budget.check_invariants(),
              "12-13: exactly the capacity is adopted under contention, accounting exact");
    }

    // 14: a bundle whose ledger names another lease is refused by adopt (fail-closed) and is
    // retained in the emergency store instead of losing its ring, bounce and ledger.
    {
        QuarantineBudget<4> budget(Limits{4 * (kBounce + kRingBytes), 4, 4, 4});
        QuarantineManager<4> manager;
        FakeRing * raw = nullptr;
        int b = 0;
        QuarantineBundle bundle = make_bundle(budget, raw, &b, kBounce);
        bundle.ledger.lease_id = 12345; // does not match the bundle's own lease
        check(!manager.adopt(bundle), "14: the inconsistent bundle is refused by adopt");
        check(manager.retain_emergency(bundle), "14: it is retained instead of lost");
        check(manager.emergency_size() == 1, "14: one emergency record exists");
        const auto e = manager.emergency_entry(0);
        check(e.used && e.ring == raw && e.bounce == &b && e.lease_id != 0,
              "14: the emergency record keeps the ring, the bounce and the lease");
        TrackerResult tr;
        check(!manager.track_once(0, tr), "14: the registry slot is still unused");
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
