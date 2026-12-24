// QuarantineBudget and Lease (bmoe/quarantine_budget.h): the fixed-capacity reservation
// registry, the all-or-nothing batch, the lease state machine and its concurrency.
// No ring and no kernel I/O here.
#include "bmoe/quarantine_budget.h"

#include <atomic>
#include <cstdio>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

int main() {
    // Stage 0 measured: one ring = 8192 mapped bytes and 1 fd; the bounce is the model's.
    constexpr uint64_t kRingBytes = 8192;
    constexpr uint64_t kBounce = 2u << 20;
    Request one;
    one.bounce_bytes = kBounce;
    one.ring_mapping_bytes = kRingBytes;
    one.rings = 1;
    one.fds = 1;

    const Limits lim{8 * (kBounce + kRingBytes), 8, 8, 8};
    QuarantineBudget<8> b(lim);

    // 1 + 2: one lane, then a batch of three.
    {
        Lease a;
        check(b.reserve(&one, 1, &a) && a.valid() && a.state() == State::Reserved, "1: one lane reserved");
        Lease three[3] = {};
        Request reqs[3] = {one, one, one};
        check(b.reserve(reqs, 3, three), "2: a batch of three reserved");
        const Stats s = b.stats();
        check(s.reserved == 4 && s.rings == 4 && s.fds == 4 && s.total_bytes == 4 * (kBounce + kRingBytes),
              "2: counters match the four reservations");
        check(b.check_invariants(), "2: invariants hold");
    }

    // 3-5: each limit refuses on its own, with no counter change.
    {
        QuarantineBudget<8> t(Limits{1 * (kBounce + kRingBytes), 8, 8, 8});
        Lease a;
        check(t.reserve(&one, 1, &a), "3: the single lane fits");
        Lease z;
        check(!t.reserve(&one, 1, &z) && !z.valid(), "3: byte budget refuses the second");
        QuarantineBudget<8> r(Limits{8 * (kBounce + kRingBytes), 1, 8, 8});
        Lease b1;
        check(r.reserve(&one, 1, &b1), "4: the first ring fits");
        Lease b2;
        check(!r.reserve(&one, 1, &b2), "4: ring budget refuses the second");
        QuarantineBudget<8> f(Limits{8 * (kBounce + kRingBytes), 8, 1, 8});
        Lease f1;
        check(f.reserve(&one, 1, &f1), "5: the first fd fits");
        Lease f2;
        check(!f.reserve(&one, 1, &f2), "5: fd budget refuses the second");
        check(t.check_invariants() && r.check_invariants() && f.check_invariants(), "3-5: invariants hold");
    }

    // 6: registry capacity and the runtime entry limit.
    {
        QuarantineBudget<2> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 2});
        Lease two[2];
        Request pair[2] = {one, one};
        check(c.reserve(pair, 2, two), "6: the registry fills");
        Lease extra;
        check(!c.reserve(&one, 1, &extra), "6: a full registry refuses");
    }
    // 6b: max_entries bounds the entries in use, not one batch.
    {
        QuarantineBudget<8> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 2});
        Lease a, b, d;
        check(c.reserve(&one, 1, &a) && c.reserve(&one, 1, &b), "6b: two entries under a 2-entry limit");
        check(!c.reserve(&one, 1, &d) && !d.valid(), "6b: the third is refused across batches");
    }
    // 6c: the cumulative limit follows releases: an entry given back can be reserved again.
    {
        QuarantineBudget<8> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 2});
        Lease a, b, d;
        check(c.reserve(&one, 1, &a) && c.reserve(&one, 1, &b), "6c: two entries held");
        a = Lease(); // release one
        const Stats after = c.stats();
        check(after.reserved == 1 && after.total_bytes == kBounce + kRingBytes, "6c: one is still held");
        check(c.reserve(&one, 1, &d), "6c: the released entry is available again");
    }
    // 6d: the cumulative limit holds under concurrent, independent reserve calls.
    {
        QuarantineBudget<8> c(Limits{8 * (kBounce + kRingBytes), 8, 8, 4});
        std::mutex held_mu;
        std::vector<Lease> held;
        std::vector<std::thread> ts;
        for (int t = 0; t < 8; ++t)
            ts.emplace_back([&] {
                for (int i = 0; i < 25; ++i) {
                    Lease l;
                    if (c.reserve(&one, 1, &l)) {
                        std::lock_guard<std::mutex> lk(held_mu);
                        held.push_back(std::move(l));
                    }
                }
            });
        for (auto & t : ts) t.join();
        const Stats s = c.stats();
        check(held.size() == 4 && s.reserved == 4, "6d: exactly max_entries are granted across threads");
        check(c.check_invariants(), "6d: the registry still matches the counters");
    }

    // 7: a refused batch is atomic.
    {
        QuarantineBudget<4> a(Limits{2 * (kBounce + kRingBytes), 4, 4, 4});
        Lease first;
        check(a.reserve(&one, 1, &first), "7: one reserved");
        const Stats before = a.stats();
        Lease batch[2];
        Request pair[2] = {one, one};
        check(!a.reserve(pair, 2, batch), "7: the batch is refused (bytes)");
        const Stats after = a.stats();
        check(before.total_bytes == after.total_bytes && before.rings == after.rings && before.fds == after.fds &&
                  !batch[0].valid() && !batch[1].valid(),
              "7: no counter moved and no lease was handed out");
    }

    // 8-12: the lease state machine.
    {
        QuarantineBudget<8> s(lim);
        {
            Lease a;
            s.reserve(&one, 1, &a);
            check(a.activate() && a.state() == State::Active, "9: Reserved -> Active");
            check(a.quarantine() && a.state() == State::Quarantined, "10: Active -> Quarantined");
            const Stats q = s.stats();
            check(q.quarantined == 1 && q.total_bytes == kBounce + kRingBytes, "11: quarantined keeps its counters");
            check(a.retain() && a.state() == State::Retained, "11: Quarantined -> Retained");
        } // the lease's destructor runs: a Retained entry must not be freed
        const Stats end = s.stats();
        check(end.retained == 1 && end.total_bytes == kBounce + kRingBytes, "12: the destructor does not free it");
        check(s.check_invariants(), "12: invariants hold with a retained entry");
    }
    {
        QuarantineBudget<8> s(lim);
        Lease a;
        s.reserve(&one, 1, &a);
        check(a.activate(), "9: activate");
        a = Lease(); // release an Active lease
        check(s.stats().active == 0 && s.stats().total_bytes == 0, "9: an Active lease releases once");
    }
    {
        QuarantineBudget<8> s(lim);
        Lease a;
        s.reserve(&one, 1, &a);
        a = Lease();
        check(s.stats().reserved == 0 && s.stats().total_bytes == 0, "8: a Reserved lease releases");
    }

    // 13-16: move semantics, double release, stale handle.
    {
        QuarantineBudget<8> s(lim);
        Lease a;
        s.reserve(&one, 1, &a);
        const uint64_t id = a.id();
        Lease b(std::move(a));
        check(!a.valid() && b.valid() && b.id() == id, "13: move construction moves the ownership");
        Lease c;
        c = std::move(b);
        check(!b.valid() && c.valid() && c.id() == id, "14: move assignment moves the ownership");
        c = Lease();
        const Stats after = s.stats();
        c = Lease(); // second release of an empty handle
        check(after.total_bytes == 0 && s.stats().total_bytes == 0, "15: no double release");
        // ABA: the slot is reused, an old id must not match the new entry.
        Lease d;
        s.reserve(&one, 1, &d);
        check(d.id() != id, "16: a reused slot gets a fresh id (no ABA)");
        check(s.check_invariants(), "16: invariants hold");
    }

    // 17: overflow is refused, not wrapped.
    {
        QuarantineBudget<8> s(Limits{std::numeric_limits<uint64_t>::max(), 100, 100, 8});
        Request big;
        big.bounce_bytes = std::numeric_limits<uint64_t>::max();
        big.ring_mapping_bytes = 1;
        Lease a;
        check(!s.reserve(&big, 1, &a), "17: bounce + mapping overflow is refused");
        Request pair[2];
        pair[0].bounce_bytes = std::numeric_limits<uint64_t>::max() - 10;
        pair[1].bounce_bytes = 20;
        Lease two[2];
        check(!s.reserve(pair, 2, two), "17: a batch that overflows the running sum is refused");
        check(s.stats().total_bytes == 0, "17: nothing was charged");
    }

    // 18-19: concurrent reservations never overshoot.
    {
        const Limits small{4 * (kBounce + kRingBytes), 4, 4, 8};
        QuarantineBudget<8> s(small);
        std::mutex held_mu;
        std::vector<Lease> held;
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&] {
                for (int i = 0; i < 50; ++i) {
                    Lease l;
                    if (s.reserve(&one, 1, &l)) {
                        l.activate();
                        std::lock_guard<std::mutex> lk(held_mu);
                        held.push_back(std::move(l)); // keep it: the budget must fill and refuse
                    }
                }
            });
        for (auto & t : ts) t.join();
        const Stats st = s.stats();
        check(held.size() == 4 && st.active == 4 && st.total_bytes == 4 * (kBounce + kRingBytes),
              "18-19: exactly the budget is granted under contention");
        check(s.check_invariants(), "20: counters equal the registry after contention");
    }

    // 21: the entry bound is an invariant, not only a reserve() check. reserve() cannot
    // overshoot, so the test fills the limit first, then lowers the configured limit to prove
    // check_invariants() itself catches an over-limit registry.
    {
        QuarantineBudget<8> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 2});
        Lease held, live;
        check(c.reserve(&one, 1, &held) && c.reserve(&one, 1, &live), "21: two entries reserved (the limit)");
        check(held.activate() && held.quarantine() && held.retain(), "21: one entry is retained");
        held = Lease(); // a Retained entry stays accounted after its handle is gone
        check(c.check_invariants(), "21: exactly max_entries occupied is valid");
        // limits() is a reference into this non-const budget: the cast only drops its read-only
        // view. This simulates a configuration lowered under live entries, which reserve()
        // alone can never produce.
        const_cast<Limits &>(c.limits()).max_entries = 1;
        check(c.limits_valid(), "21: the lowered limit is still structurally valid");
        const Stats before = c.stats();
        check(!c.check_invariants(), "21: occupied entries above max_entries are caught");
        const Stats after = c.stats();
        check(before.retained == after.retained && before.reserved == after.reserved &&
                  before.quarantined == after.quarantined && before.total_bytes == after.total_bytes &&
                  before.rings == after.rings && before.fds == after.fds,
              "21: a failed invariant changes no retained-resource state");
        check(live.state() == State::Reserved, "21: the live lease still owns its entry");
        const_cast<Limits &>(c.limits()).max_entries = 2;
        check(c.check_invariants(), "21: restoring the limit restores the invariant");
        Lease extra;
        check(!c.reserve(&one, 1, &extra), "21: retained plus live entries still fill the limit");
    }

    // 22: max_entries above Capacity is invalid: it admits nothing (never clamped, never
    // wrapped) and the invariant check rejects it.
    {
        QuarantineBudget<8> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 9});
        check(!c.limits_valid(), "22: max_entries > Capacity is invalid");
        Lease l;
        check(!c.reserve(&one, 1, &l) && !l.valid(), "22: invalid limits admit nothing");
        check(!c.check_invariants(), "22: the invariant check rejects invalid limits");
        const Stats s = c.stats();
        check(s.total_bytes == 0 && s.rings == 0 && s.fds == 0 && s.reserved == 0, "22: nothing was charged");
        QuarantineBudget<8> w(Limits{1000 * (kBounce + kRingBytes), 100, 100,
                                    std::numeric_limits<uint32_t>::max()});
        check(!w.limits_valid() && !w.check_invariants(), "22: UINT32_MAX entries is invalid, not wrapped");
    }

    // 23: max_entries = 0 is structurally valid but admits no entry; the empty registry
    // satisfies occupied (0) <= max_entries (0).
    {
        QuarantineBudget<8> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 0});
        check(c.limits_valid(), "23: zero max_entries is structurally valid");
        Lease l;
        check(!c.reserve(&one, 1, &l) && !l.valid(), "23: zero max_entries admits nothing");
        check(c.check_invariants(), "23: occupied (0) <= max_entries (0) holds");
    }

    // 24: max_entries may equal Capacity exactly; the boundary is valid when the registry is full.
    {
        QuarantineBudget<2> c(Limits{1000 * (kBounce + kRingBytes), 100, 100, 2});
        check(c.limits_valid(), "24: max_entries == Capacity is valid");
        Lease two[2];
        Request pair[2] = {one, one};
        check(c.reserve(pair, 2, two), "24: max_entries == Capacity fills the registry");
        check(c.check_invariants(), "24: occupied == max_entries == Capacity is valid");
        Lease extra;
        check(!c.reserve(&one, 1, &extra), "24: one more entry is refused");
        check(c.check_invariants(), "24: the refusal left the registry valid");
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
