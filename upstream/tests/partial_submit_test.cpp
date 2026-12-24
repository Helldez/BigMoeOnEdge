// Partial submit / uncertain accepted count: the io_uring lane's pending-request contract
// (Stage 2R risk R1, audit A1-2 and A1-3; also R3 for a negative submit return).
//
// EVERYTHING here is FakeRing evidence. The ring is a deterministic kernel model, so a check says
// what the reader did with the answers it was given - never what a real kernel does or guarantees.
// The contracts this file pins down are the reader's:
//
//   - a request the ledger does not represent as Submitted must never be published to the kernel:
//     its CQE could only be classified Unknown and discarded, so the kernel would own a buffer
//     the bookkeeping believes is free;
//   - a partial submit (or an -EINTR retry) leaves SQEs in the SQ ring. A later submit - the
//     cancel path's - would publish them, so the only safe outcome is to poison the lane and stop
//     submitting;
//   - once poisoned: the lane refuses reads, nothing falls back to the synchronous path into the
//     bounce, and at close the ring, the bounce, the ledger and the lease move to quarantine and
//     are never destroyed;
//   - a settled ledger is never evidence that the kernel is done.
//
// The test is written against that contract, not against one implementation of the fix: it
// asserts the observable state (published SQEs, poison latch, quarantine contents, destructor
// counters), never a particular code path.

#include "async_io.h"
#include "bmoe/quarantine_budget.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
// Every check in this file comes from the deterministic FakeRing below, never from a real
// kernel: the label is part of the check, not something each message has to remember.
static void check(bool ok, const std::string & what) {
    std::printf("[%s] FakeRing evidence - %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }

static unsigned char pattern(uint64_t i) {
    return (unsigned char) ((i * 131u + 7u) & 0xffu);
}

// What a fake ring observed about its own destruction. External, because a destroyed ring can no
// longer be asked: the test must still be able to tell whether it went down with SQEs or CQEs
// the kernel may still act on.
struct RingFate {
    std::atomic<int> destroyed{0};
    std::atomic<int> destroyed_with_queued_sqes{0};
    std::atomic<int> destroyed_with_kernel_ops{0};
};

// A deterministic kernel model with a scriptable submit/wait. It models exactly the parts the
// reader depends on:
//   - SQEs queue in `prepared` and submit() consumes them from the head;
//   - submit() may accept only a prefix (partial), return an errno without consuming anything,
//     or return -EINTR after the interrupted enter already consumed some SQEs (audit A1-3 - a
//     scripted premise, not a kernel fact);
//   - a published read executes into its buffer and its original CQE becomes ready;
//   - a published cancel converts a pending original to -ECANCELED, is refused with -EALREADY,
//     or answers -ENOENT, and always has its own CQE;
//   - wait() can be scripted to fail; peek()/seen() follow the real non-blocking contract.
class FakeRing final : public Ring {
public:
    struct Op {
        bool cancel = false;
        pio::fd_t fd = 0;
        void * buf = nullptr;
        size_t len = 0;
        uint64_t off = 0; // read offset, or the cancel target
        uint64_t id = 0;  // SQE user_data (a cancel id carries the tag)
    };
    struct SubmitStep {
        int result = INT_MAX;    // INT_MAX: all queued; >= 0: at most this many; < 0: that errno
        int consume_on_eintr = 0; // -EINTR only: SQEs the interrupted enter already consumed
    };
    struct SubmitRecord {
        int scripted = 0;
        int returned = 0;
        std::vector<Op> taken; // SQEs this call handed to the kernel
        std::vector<Op> left;  // SQEs still queued afterwards
    };

    explicit FakeRing(RingFate * fate) : fate_(fate) {}
    ~FakeRing() override {
        if (!fate_) return;
        ++fate_->destroyed;
        if (!prepared.empty()) ++fate_->destroyed_with_queued_sqes;
        if (!in_kernel.empty()) ++fate_->destroyed_with_kernel_ops;
    }

    bool ready() const override { return true; }
    bool has_sqe() override { return prepared.size() < PendingLedger::capacity; }
    void prep_read(pio::fd_t fd, void * buf, size_t len, uint64_t off, uint64_t id) override {
        prepared.push_back({false, fd, buf, len, off, id});
    }
    void prep_cancel(uint64_t target, uint64_t tag) override { prepared.push_back({true, 0, nullptr, 0, target, tag}); }

    int submit() override {
        ++submits;
        SubmitStep step;
        if (!submit_script.empty()) {
            step = submit_script.front();
            submit_script.pop_front();
        }
        SubmitRecord rec;
        rec.scripted = step.result;
        if (step.result < 0) {
            if (step.result == -EINTR && step.consume_on_eintr > 0) publish((size_t) step.consume_on_eintr, rec);
            rec.returned = step.result;
            rec.left = prepared;
            submits_log.push_back(std::move(rec));
            return step.result;
        }
        const size_t take = step.result == INT_MAX ? prepared.size() : std::min((size_t) step.result, prepared.size());
        publish(take, rec);
        rec.returned = (int) take;
        rec.left = prepared;
        submits_log.push_back(std::move(rec));
        return (int) take;
    }

    int wait(uint64_t & id, int & res) override {
        ++waits;
        if (permanent_fail_after >= 0 && waits_ok >= permanent_fail_after) return -5; // -EIO
        if (fail_wait_after >= 0 && waits_ok >= fail_wait_after) {
            fail_wait_after = -1; // one hard error, then the ring answers again
            return -5;
        }
        if (completions.empty()) return -5; // cannot answer: a hard error, never a silent block
        ++waits_ok;
        id = completions.front().first;
        res = completions.front().second;
        pending_ = true;
        return 0;
    }

    int peek(uint64_t & id, int & res) override {
        if (peek_error != 0) return peek_error;
        if (completions.empty()) return -EAGAIN;
        id = completions.front().first;
        res = completions.front().second;
        pending_ = true;
        return 0;
    }

    void seen() override {
        if (!pending_) return; // nothing was handed out: consume nothing
        const std::pair<uint64_t, int> c = completions.front();
        completions.pop_front();
        if ((c.first & PendingLedger::cancel_tag) == 0) {
            for (size_t i = 0; i < in_kernel.size(); ++i) {
                if (in_kernel[i].id == c.first) {
                    in_kernel.erase(in_kernel.begin() + (std::ptrdiff_t) i);
                    break;
                }
            }
        }
        pending_ = false;
    }

    std::vector<Op> prepared; // SQEs queued in the SQ ring
    std::vector<Op> published; // every SQE submit() handed to the kernel
    std::vector<Op> in_kernel; // published reads whose original CQE is not consumed
    std::deque<std::pair<uint64_t, int>> completions;
    std::vector<SubmitRecord> submits_log;
    std::deque<SubmitStep> submit_script;
    int submits = 0;
    int waits = 0;
    int waits_ok = 0;
    int fail_wait_after = -1;      // fail exactly one wait once this many waits succeeded
    int permanent_fail_after = -1; // fail every wait once this many waits succeeded
    bool cancel_first = true;      // the cancel CQE before the original's -ECANCELED
    bool cancel_denied = false;    // answer the cancel with -EALREADY, keep the original
    int peek_error = 0;

private:
    void publish(size_t n, SubmitRecord & rec) {
        for (size_t k = 0; k < n && !prepared.empty(); ++k) {
            Op o = prepared.front();
            prepared.erase(prepared.begin());
            rec.taken.push_back(o);
            published.push_back(o);
            if (!o.cancel) {
                const long long got = pio::pread_at(o.fd, o.buf, o.len, o.off);
                in_kernel.push_back(o);
                completions.push_back({o.id, (int) got});
                continue;
            }
            const uint64_t target = o.off;
            if (cancel_denied) {
                completions.push_back({o.id, -114}); // -EALREADY: the original keeps running
                continue;
            }
            auto it = std::find_if(completions.begin(), completions.end(),
                                   [&](const std::pair<uint64_t, int> & c) { return c.first == target; });
            if (it == completions.end()) {
                completions.push_back({o.id, -2}); // -ENOENT: nothing left to cancel
            } else {
                completions.erase(it);
                if (cancel_first) {
                    completions.push_back({o.id, 0});
                    completions.push_back({target, -125}); // -ECANCELED
                } else {
                    completions.push_back({target, -125});
                    completions.push_back({o.id, 0});
                }
            }
        }
    }

    RingFate * fate_ = nullptr;
    bool pending_ = false;
};

// Every read SQE the fake handed to the kernel after the first submit.
static std::vector<FakeRing::Op> reads_taken_after(const FakeRing & ring, size_t first_submit) {
    std::vector<FakeRing::Op> out;
    for (size_t i = first_submit; i < ring.submits_log.size(); ++i)
        for (const FakeRing::Op & o : ring.submits_log[i].taken)
            if (!o.cancel) out.push_back(o);
    return out;
}

// Every read SQE the fake ever published.
static size_t published_reads(const FakeRing & ring) {
    size_t n = 0;
    for (const FakeRing::Op & o : ring.published)
        if (!o.cancel) ++n;
    return n;
}

// Route one lane's asynchronous reads through a fresh fake ring.
static FakeRing * inject_fake(FileReader & r, int lane, RingFate & fate) {
    std::unique_ptr<FakeRing> ring(new FakeRing(&fate));
    FakeRing * raw = ring.get();
    r.set_async_io_for_test(lane, make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(ring))));
    return raw;
}

static bool async_lane(FileReader & r) { return r.direct() && async_io_ring_mapping_bound() > 0; }

// Bounded tracking passes. The fake's CQ is fully populated at submit time, so a pass that does
// not settle means the evidence is missing - never success.
static bool track_until_settled(QuarantineRuntime & rt, size_t slot, TrackerTotals & total, int attempts = 64) {
    for (int a = 0; a < attempts; ++a) {
        const TrackerTotals t = rt.track_all_once();
        total.originals += t.originals;
        total.cancels += t.cancels;
        total.unknown += t.unknown;
        total.errors += t.errors;
        if (rt.entry(slot).ledger_settled) return true;
    }
    return false;
}

// 1 (required): partial submit, then a wait failure. The cancel path runs with two read SQEs
// still queued. Contract: those reads are never published; the lane poisons; close quarantines
// ring + bounce + ledger + lease; the ring and the bounce stay alive; the next read is refused.
static void case_partial_submit_then_wait_failure(const std::string & path) {
    std::printf("\n== 1: partial submit, then a wait failure (required) ==\n");
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 64, 64, 64});
    RingFate fate;
    FileReader r;
    r.set_quarantine_runtime(rt);
    if (!r.open(path, 1, true, 1u << 20)) {
        check(false, "1: opens");
        return;
    }
    if (!async_lane(r)) {
        skip("1: no ring-backed asynchronous path on this host");
        r.close();
        return;
    }
    FakeRing * ring = inject_fake(r, 0, fate);
    ring->submit_script = {FakeRing::SubmitStep{2, 0}, FakeRing::SubmitStep{}}; // 2 of 4, then all
    ring->fail_wait_after = 0; // the first wait fails once; the drain after it answers

    std::vector<unsigned char> buf(1u << 20, 0xA5);
    const long long first = r.read(0, buf.data(), 0, buf.size());

    check(!ring->submits_log.empty() && ring->submits_log[0].returned == 2,
          "1: the first submit accepted 2 of the 4 SQEs");
    check(!ring->submits_log.empty() && ring->submits_log[0].left.size() == 2,
          "1: 2 SQEs stayed queued after the partial submit");
    const std::vector<FakeRing::Op> later_reads = reads_taken_after(*ring, 1);
    check(later_reads.empty(), "1: no read SQE is published after the failure (an abandoned SQE never reaches the kernel)");
    std::printf("[INFO] 1: FakeRing evidence - %zu later submit(s), %zu read SQE(s) in them\n",
                ring->submits_log.size() - 1, later_reads.size());

    check(first < 0, "1: the read fails once the drain cannot be proven");
    const int submits_at_poison = ring->submits;
    std::vector<unsigned char> next(1u << 20, 0x5A);
    const long long second = r.read(0, next.data(), 0, next.size());
    check(second < 0, "1: the poisoned lane refuses the next read");
    check(ring->submits == submits_at_poison, "1: the refused read never touches the ring again");
    bool untouched = true;
    for (unsigned char c : next)
        if (c != 0x5A) untouched = false;
    check(untouched, "1: no switch to the synchronous backend after I/O started (destination untouched)");

    void * bounce = nullptr;
    if (!ring->submits_log.empty() && !ring->submits_log[0].taken.empty()) bounce = ring->submits_log[0].taken[0].buf;
    check(bounce != nullptr, "1: the bounce is known from the accepted SQE");
    r.close();
    r.close(); // no double adoption

    const auto e = rt->entry(0);
    const size_t kernel_reads = published_reads(*ring);
    check(rt->stats().stored == 1 && e.used, "1: one bundle is adopted at close");
    check(e.ring == ring && e.bounce == bounce, "1: the ring and the bounce are the lane's own");
    check(e.lease_state == State::Quarantined, "1: the lease moved to quarantine");
    check(e.ledger_ring_id != 0 && e.ledger_epoch >= 1, "1: the ledger moved with the bundle");
    check(e.ledger_outstanding + e.ledger_completed_total == kernel_reads,
          "1: every read the kernel accepted is accounted in the retained ledger");
    check(fate.destroyed.load() == 0, "1: the ring is still alive (destructor counter)");
    check(rt->stats().poisoned_lanes == 1, "1: the poisoned lane is counted");
    std::memset(e.bounce, 0xEE, 64);
    check(((unsigned char *) e.bounce)[0] == 0xEE, "1: a late write lands in the still-alive quarantined bounce");
    check(rt->check_invariants(), "1: the quarantine accounting is consistent");

    if (e.ledger_settled)
        check(ring->in_kernel.empty(), "1: a settled ledger is never claimed while the kernel owns reads");
    TrackerTotals total;
    check(track_until_settled(*rt, 0, total), "1: the retained ring settles through the tracker");
    check(total.unknown == 0, "1: every CQE the retained ring held is attributable in the ledger");
    check(ring->in_kernel.empty(), "1: after tracking no kernel-owned read is left unaccounted");
    check(rt->entry(0).ledger_completed_total == 2, "1: exactly the two accepted originals are recorded");
    const TrackerTotals again = rt->track_all_once();
    check(again.originals == 0 && again.unknown == 0, "1: no double harvest");
}

// 2: the per-SQE ledger state after a partial submit. The observable contract is the identity
// between what the fake accepted and what the ledger registered - not a particular state name.
static void case_ledger_of_a_partial_submit(const std::string & path) {
    std::printf("\n== 2: per-SQE ledger state after a partial submit ==\n");
    RingFate fate;
    std::unique_ptr<FakeRing> owned(new FakeRing(&fate));
    FakeRing * ring = owned.get();
    ring->submit_script = {FakeRing::SubmitStep{2, 0}, FakeRing::SubmitStep{}};
    ring->fail_wait_after = 0;
    auto aio = make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(owned)));
    pio::fd_t fd = pio::open_read(path.c_str(), false);
    if (!aio || !pio::fd_ok(fd)) {
        skip("2: no io_uring backend in this build");
        if (pio::fd_ok(fd)) pio::close_fd(fd);
        return;
    }
    std::vector<unsigned char> buf(4 * 4096);
    AsyncReadOp ops[4];
    for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
    const bool ok = aio->submit(fd, ops, 4, [](int, long long) {});
    PendingLedger l;
    const bool snap = aio->pending_snapshot(l);
    const size_t published = published_reads(*ring);

    check(!ok && snap, "2: the submit fails and the ledger is observable");
    check(l.submitted_total == published,
          "2: every read the kernel accepted is registered (submitted_total == FakeRing-published reads)");
    check(l.outstanding() + l.completed_total == l.submitted_total,
          "2: every registered read is either outstanding or completed");
    bool published_registered = true;
    for (const FakeRing::Op & o : ring->published)
        if (!o.cancel && l.entries[o.id].state == PendingState::Abandoned) published_registered = false;
    check(published_registered, "2: no published SQE is classified Abandoned");
    bool owned_registered = true;
    for (const FakeRing::Op & o : ring->in_kernel)
        if (l.entries[o.id].state != PendingState::Submitted && l.entries[o.id].state != PendingState::Completed)
            owned_registered = false;
    check(owned_registered, "2: no kernel-owned SQE is classified Abandoned");
    check(!(l.settled() && !ring->in_kernel.empty()), "2: a settled ledger never coexists with kernel-owned reads");
    check(aio->poisoned(), "2: the poison outcome is latched");
    const int submits = ring->submits;
    const bool again = aio->submit(fd, ops, 4, [](int, long long) {});
    check(!again && ring->submits == submits, "2: a submit after poisoning is refused without touching the ring");
    pio::close_fd(fd);
}

// 3: a negative submit return with SQEs queued. The reader cannot prove the kernel consumed
// nothing (R3), so it must not reuse the bounce nor destroy the ring under the queued SQEs.
static void case_negative_submit(const std::string & path) {
    std::printf("\n== 3: a negative submit return with SQEs queued ==\n");
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 64, 64, 64});
    RingFate fate;
    FileReader r;
    r.set_quarantine_runtime(rt);
    if (!r.open(path, 1, true, 1u << 20)) {
        check(false, "3: opens");
        return;
    }
    if (!async_lane(r)) {
        skip("3: no ring-backed asynchronous path on this host");
        r.close();
        return;
    }
    FakeRing * ring = inject_fake(r, 0, fate);
    ring->submit_script = {FakeRing::SubmitStep{-5, 0}}; // -EIO, nothing consumed by this fake
    std::vector<unsigned char> buf(1u << 20, 0xA5);
    const long long got = r.read(0, buf.data(), 0, buf.size());
    check(got < 0, "3: a negative submit return refuses the read instead of reusing the bounce");
    check(ring->published.empty(), "3: nothing was published");
    check(ring->submits_log.size() == 1, "3: no submit is attempted after the negative return");
    r.close();
    if (rt->stats().stored == 1) {
        check(rt->entry(0).lease_state == State::Quarantined, "3: the lease is quarantined");
        check(fate.destroyed.load() == 0, "3: the ring is retained with its queued SQEs");
    } else {
        check(fate.destroyed_with_queued_sqes.load() == 0,
              "3: a destroyed ring must not hold SQEs the kernel may still execute");
        check(fate.destroyed_with_kernel_ops.load() == 0, "3: a destroyed ring must not be kernel-owned");
    }
}

// 4: -EINTR with SQEs in an unknown state. The interrupted enter consumed two SQEs; the retry
// consumed the other two and returned 2. The final count is NOT the total accepted, so a reader
// that trusts it abandons two kernel-owned reads. Contract: every published read is registered.
static void case_eintr_uncertain_count(const std::string & path) {
    std::printf("\n== 4: -EINTR retry with an uncertain accepted count ==\n");
    RingFate fate;
    std::unique_ptr<FakeRing> owned(new FakeRing(&fate));
    FakeRing * ring = owned.get();
    ring->submit_script = {FakeRing::SubmitStep{-EINTR, 2}, FakeRing::SubmitStep{}};
    auto aio = make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(owned)));
    pio::fd_t fd = pio::open_read(path.c_str(), false);
    if (!aio || !pio::fd_ok(fd)) {
        skip("4: no io_uring backend in this build");
        if (pio::fd_ok(fd)) pio::close_fd(fd);
        return;
    }
    std::vector<unsigned char> buf(4 * 4096);
    AsyncReadOp ops[4];
    for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
    int delivered = 0;
    const bool ok = aio->submit(fd, ops, 4, [&](int, long long) { ++delivered; });
    PendingLedger l;
    const bool snap = aio->pending_snapshot(l);
    const size_t published = published_reads(*ring);

    check(snap && published >= 2, "4: the interrupted enter published its prefix (no retry is issued)");
    check(l.submitted_total >= published,
          "4: every published read is registered (an -EINTR count is never trusted as the total)");
    bool published_registered = true;
    for (const FakeRing::Op & o : ring->published)
        if (!o.cancel && l.entries[o.id].state == PendingState::Abandoned) published_registered = false;
    check(published_registered, "4: no published SQE is classified Abandoned");
    bool owned_registered = true;
    for (const FakeRing::Op & o : ring->in_kernel)
        if (l.entries[o.id].state != PendingState::Submitted && l.entries[o.id].state != PendingState::Completed)
            owned_registered = false;
    check(owned_registered, "4: no kernel-owned SQE is classified Abandoned");
    check(!(l.settled() && !ring->in_kernel.empty()), "4: a settled ledger never coexists with kernel-owned reads");
    if (ok) {
        check(delivered == 4 && l.completed_total == 4 && l.outstanding() == 0,
              "4: a successful submit drained all four originals");
    } else {
        check(aio->poisoned(), "4: a refused submit after -EINTR is poisoned, never merely broken");
    }
    pio::close_fd(fd);
}

// 5: cancel CQE orderings. Neither a cancel CQE arriving before the original nor one that
// cancelled nothing (-EALREADY, the original still running) may complete a request.
static void case_cancel_orderings(const std::string & path) {
    std::printf("\n== 5: cancel CQE before / without the original CQE ==\n");
    const char * names[2] = {"5a: cancel CQE before the original CQE",
                            "5b: cancel CQE with no original yet (-EALREADY)"};
    for (int mode = 0; mode < 2; ++mode) {
        RingFate fate;
        std::unique_ptr<FakeRing> owned(new FakeRing(&fate));
        FakeRing * ring = owned.get();
        ring->fail_wait_after = 1; // one original arrives, then the wait fails once
        ring->cancel_first = (mode == 0);
        ring->cancel_denied = (mode == 1);
        auto aio = make_async_io_reader_for_test(std::unique_ptr<Ring>(std::move(owned)));
        pio::fd_t fd = pio::open_read(path.c_str(), false);
        if (!aio || !pio::fd_ok(fd)) {
            skip(std::string(names[mode]) + ": no io_uring backend in this build");
            if (pio::fd_ok(fd)) pio::close_fd(fd);
            continue;
        }
        std::vector<unsigned char> buf(4 * 4096);
        AsyncReadOp ops[4];
        for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
        std::vector<int> delivered;
        const bool ok = aio->submit(fd, ops, 4, [&](int i, long long) { delivered.push_back(i); });
        std::sort(delivered.begin(), delivered.end());
        const std::vector<int> all = {0, 1, 2, 3};
        PendingLedger l;
        const bool snap = aio->pending_snapshot(l);
        check(!ok && delivered == all, std::string(names[mode]) + ": every original is delivered exactly once");
        check(snap && l.settled() && l.outstanding() == 0 && l.completed_total == 4,
              std::string(names[mode]) + ": the ledger is settled by the four originals");
        check(!aio->poisoned(), std::string(names[mode]) + ": a fully drained wait failure does not poison");
        if (mode == 0)
            check(l.cancel_seen_total >= 1,
                  std::string(names[mode]) + ": the cancel CQE was recorded as a cancel fact");
        else
            check(l.completed_total == 4 && l.outstanding() == 0,
                  std::string(names[mode]) +
                      ": a cancel for an already-completed request changes no completion");
        pio::close_fd(fd);
    }
}

// 6: two lanes, one failing. Quarantine is per lane: the failing ring is retained, the healthy
// one is destroyed and its lease released.
static void case_two_lanes_one_failing(const std::string & path) {
    std::printf("\n== 6: two lanes, one failing ==\n");
    QuarantineRuntime::reset_process_for_test();
    auto rt = QuarantineRuntime::create(Limits{64u << 20, 64, 64, 64});
    RingFate fate_bad, fate_ok;
    FileReader r;
    r.set_quarantine_runtime(rt);
    if (!r.open(path, 2, true, 1u << 20)) {
        check(false, "6: opens two lanes");
        return;
    }
    if (!async_lane(r)) {
        skip("6: no ring-backed asynchronous path on this host");
        r.close();
        return;
    }
    FakeRing * bad = inject_fake(r, 0, fate_bad);
    inject_fake(r, 1, fate_ok);
    bad->submit_script = {FakeRing::SubmitStep{2, 0}, FakeRing::SubmitStep{}};
    bad->fail_wait_after = 0;
    std::vector<unsigned char> buf(1u << 20, 0);
    check(r.read(0, buf.data(), 0, buf.size()) < 0, "6: lane 0 poisons");
    check(r.read(1, buf.data(), 0, buf.size()) >= (long long) buf.size(), "6: lane 1 still reads");
    bool bytes_ok = true;
    for (size_t i = 0; i < buf.size() && bytes_ok; ++i) bytes_ok = buf[i] == pattern(i);
    check(bytes_ok, "6: lane 1's bytes are exact");
    const int bad_submits = bad->submits;
    check(r.read(0, buf.data(), 0, buf.size()) < 0 && bad->submits == bad_submits,
          "6: the poisoned lane is refused without touching its ring");
    void * bounce = nullptr;
    if (!bad->submits_log.empty() && !bad->submits_log[0].taken.empty()) bounce = bad->submits_log[0].taken[0].buf;
    check(bounce != nullptr, "6: the failing lane's bounce is known");
    r.close();
    check(rt->stats().stored == 1, "6: only the failing lane is quarantined");
    const auto e = rt->entry(0);
    check(e.ring == bad && e.bounce == bounce && e.lease_state == State::Quarantined,
          "6: the failing lane's ring, bounce and lease are the quarantined ones");
    check(fate_bad.destroyed.load() == 0, "6: the failing ring is retained");
    check(fate_ok.destroyed.load() == 1, "6: the healthy ring is destroyed");
    check(rt->stats().poisoned_lanes == 1, "6: exactly one poisoned lane is counted");
    check(rt->check_invariants(), "6: the budget invariants hold");
}

int main() {
    const std::string path = "partial_submit_scratch.bin";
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
    case_partial_submit_then_wait_failure(path);
    case_ledger_of_a_partial_submit(path);
    case_negative_submit(path);
    case_eintr_uncertain_count(path);
    case_cancel_orderings(path);
    case_two_lanes_one_failing(path);
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
