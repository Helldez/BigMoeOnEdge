// Stage 2L: the pending-request ledger as a value. Identity across epochs, the Original-vs-Cancel
// classification, partial submit, fail-closed capacity, and several independent rings under
// concurrent use. No ring and no kernel here.
#include "pending_ledger.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace bmoe;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

int main() {
    static_assert(std::is_trivially_copyable<PendingLedger>::value, "a snapshot is an assignment");

    // 1: empty is not settled.
    {
        PendingLedger l;
        check(l.outstanding() == 0 && !l.settled(), "1: an empty ledger is not settled");
    }

    // 2-3: prepare then accepted, and the original completes it.
    {
        PendingLedger l;
        l.ring_id = 7;
        l.begin_epoch();
        check(l.prepare(0) && l.outstanding() == 0, "2: prepared is not outstanding yet");
        l.accepted(0);
        check(l.outstanding() == 1 && l.submitted_total == 1, "2: accepted is outstanding");
        const auto c = l.on_cqe(0, 4096);
        check(c == PendingLedger::Cqe::Original && l.outstanding() == 0 && l.settled(),
              "3: the original CQE completes it");
        check(l.entries[0].result == 4096, "3: the result is kept");
    }

    // 4: a duplicate original never counts twice.
    {
        PendingLedger l;
        l.begin_epoch();
        l.prepare(0);
        l.accepted(0);
        l.on_cqe(0, 10);
        const auto dup = l.on_cqe(0, 10);
        check(dup == PendingLedger::Cqe::Unknown && l.completed_total == 1, "4: a duplicate CQE is discarded");
    }

    // 5: the cancel CQE arrives BEFORE the original: it never completes it.
    {
        PendingLedger l;
        l.begin_epoch();
        l.prepare(0);
        l.accepted(0);
        l.request_cancel(0);
        const auto c = l.on_cqe(PendingLedger::cancel_tag | 0, -114); // -EALREADY
        check(c == PendingLedger::Cqe::Cancel && l.entries[0].cancel_seen && l.outstanding() == 1 && !l.settled(),
              "5: EALREADY cancel CQE leaves the original outstanding");
        check(l.on_cqe(0, 4096) == PendingLedger::Cqe::Original && l.settled(),
              "5: the original that follows completes it");
    }

    // 6: the original arrives first, the cancel CQE later: no double completion.
    {
        PendingLedger l;
        l.begin_epoch();
        l.prepare(0);
        l.accepted(0);
        l.on_cqe(0, 4096);
        const auto c = l.on_cqe(PendingLedger::cancel_tag | 0, -2); // -ENOENT
        check(c == PendingLedger::Cqe::Cancel && l.completed_total == 1 && l.cancel_seen_total == 0,
              "6: a cancel CQE for a completed request changes no completion count");
    }

    // 7-8: ENOENT and a cancel of an unknown target.
    {
        PendingLedger l;
        l.begin_epoch();
        l.prepare(1);
        l.accepted(1);
        check(l.on_cqe(PendingLedger::cancel_tag | 1, -2) == PendingLedger::Cqe::Cancel && l.outstanding() == 1,
              "7: ENOENT is a cancel CQE, not a completion");
        check(l.on_cqe(PendingLedger::cancel_tag | 3, 0) == PendingLedger::Cqe::Cancel,
              "8: a cancel for an unprepared id is classified as a cancel");
    }

    // 9: a failed request still completes through its original CQE.
    {
        PendingLedger l;
        l.begin_epoch();
        l.prepare(0);
        l.accepted(0);
        check(l.on_cqe(0, -5) == PendingLedger::Cqe::Original && l.settled() && l.entries[0].result == -5,
              "9: a failed request is completed, with its error kept");
    }

    // 10: partial submit - only the accepted ids are outstanding; abandoned ones are not.
    {
        PendingLedger l;
        l.begin_epoch();
        for (uint8_t i = 0; i < 4; ++i) l.prepare(i);
        l.accepted(0);
        l.accepted(1);
        l.abandon(2);
        l.abandon(3);
        check(l.outstanding() == 2 && l.entries[2].state == PendingState::Abandoned,
              "10: a partial submit leaves exactly the accepted ids outstanding");
        l.on_cqe(0, 1);
        l.on_cqe(1, 1);
        check(l.settled(), "10: completing the accepted ids settles it");
    }

    // 11: fail-closed capacity - an unresolved request keeps its slot, so a later epoch can run out.
    {
        PendingLedger l;
        l.begin_epoch();
        for (uint8_t i = 0; i < 4; ++i) l.prepare(i);
        for (uint8_t i = 0; i < 4; ++i) l.accepted(i);
        l.begin_epoch(); // epoch 2, but every slot is still submitted
        check(!l.prepare(0) && l.outstanding() == 4, "11: no slot is reused while a request is unresolved");
    }

    // 12: id reuse across epochs is unambiguous in the bookkeeping.
    {
        PendingLedger l;
        l.begin_epoch();
        l.prepare(0);
        l.accepted(0);
        l.on_cqe(0, 1);
        const uint64_t e1 = l.entries[0].epoch;
        l.begin_epoch();
        check(l.prepare(0), "12: a completed slot is reused in a new epoch");
        check(l.entries[0].epoch != e1 && l.entries[0].state == PendingState::Prepared,
              "12: the entry carries the new epoch, not the old one");
        l.accepted(0);
        check(l.on_cqe(0, 2) == PendingLedger::Cqe::Original && l.completed_total == 2,
              "12: the CQE completes the current request; the history keeps both");
    }

    // 13: unknown ids never move a count.
    {
        PendingLedger l;
        l.begin_epoch();
        check(l.on_cqe(9, 1) == PendingLedger::Cqe::Unknown && l.completed_total == 0, "13: an unknown id is discarded");
    }

    // 14: a lease snapshot is plain data and survives a copy.
    {
        PendingLedger l;
        l.lease_id = 42;
        l.lease_generation = 7;
        PendingLedger copy = l;
        check(copy.lease_id == 42 && copy.lease_generation == 7, "14: the lease identity is copied with the ledger");
    }

    // 15: several rings in parallel, each with its own ledger - no cross-talk.
    {
        std::atomic<int> bad{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&] {
                PendingLedger l;
                l.ring_id = next_ring_identity();
                for (int round = 0; round < 1000; ++round) {
                    l.begin_epoch();
                    for (uint8_t i = 0; i < 4; ++i) l.prepare(i);
                    for (uint8_t i = 0; i < 4; ++i) l.accepted(i);
                    l.request_cancel(2);
                    l.on_cqe(PendingLedger::cancel_tag | 2, -114);
                    for (uint8_t i = 0; i < 4; ++i) l.on_cqe(i, i);
                    if (!l.settled() || l.outstanding() != 0) ++bad;
                }
            });
        for (auto & t : ts) t.join();
        check(bad.load() == 0, "15: four independent ring ledgers stay settled under concurrent use");
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
