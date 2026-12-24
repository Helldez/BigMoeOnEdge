#pragma once
// Stage 2L: the pending-request ledger.
//
// Every read a ring sends to the kernel is recorded here BEFORE its SQE exists, so a
// kernel-visible request can never be untracked. One ledger per ring (one ring per lane). It is
// fixed-capacity and allocation-free: it lives with the ring and travels with it into the
// quarantine bundle, where it records what is still owed.
//
// Identity is (ring_id, epoch, id): the SQE id is reused on every submit call, the epoch makes the
// reuse unambiguous in the bookkeeping, and the ring id makes it unique across rings. The kernel
// itself guarantees exactly one CQE per request, so a stale CQE from an old epoch cannot arrive;
// a CQE that does not match a Submitted entry is discarded without changing any count.
//
// A cancel is not a new original: it is tracked as a flag on the request it targets. Only the
// ORIGINAL CQE completes a request (Stage 2J proved a cancel CQE can arrive first, with
// -EALREADY, while the original is still running).
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace bmoe {

// The request's state. Reserved/Prepared, Submitted/Accepted, Completed and the two cancel facts
// are kept apart on purpose.
enum class PendingState : uint8_t {
    Free,      // no request in the slot
    Prepared,  // slot reserved, SQE not accepted by the kernel yet
    Submitted, // the kernel accepted the SQE
    Abandoned, // never submitted (prep or submit failed): the kernel owns nothing
    Completed, // the ORIGINAL CQE arrived
};

struct PendingEntry {
    uint64_t epoch = 0;            // the submit call this request belongs to
    PendingState state = PendingState::Free;
    bool cancel_requested = false; // a cancel SQE was submitted for this request
    bool cancel_seen = false;      // the cancel's own CQE arrived: NOT a completion
    int32_t result = 0;            // the original CQE's result (bytes or -errno)
};

// Trivially copyable and fixed-capacity: a snapshot is an assignment, never an allocation.
struct PendingLedger {
    static constexpr std::size_t capacity = 4; // == io_uring kDepth; asserted in io_uring_reader.cpp
    static constexpr uint64_t cancel_tag = 1ull << 32; // ids are < capacity, so the spaces cannot collide

    uint64_t ring_id = 0;        // unique per ring instance, from next_ring_identity()
    uint64_t epoch = 0;         // increments once per submit call
    uint64_t lease_id = 0;      // the lease accounting for this ring's bounce (0 = none)
    uint32_t lease_generation = 0;
    // Cumulative history: slots are recycled, so the counts keep what the array cannot.
    uint64_t prepared_total = 0;
    uint64_t submitted_total = 0;
    uint64_t completed_total = 0;
    uint64_t cancel_seen_total = 0;
    std::array<PendingEntry, capacity> entries{};

    // Start one submit call: a new epoch, and every resolved slot is free again. An unresolved
    // (Submitted) slot is never freed, so an unprovable request blocks its ring forever - the
    // fail-closed behaviour admission control relies on.
    void begin_epoch() {
        ++epoch;
        for (PendingEntry & e : entries)
            if (e.state == PendingState::Completed || e.state == PendingState::Abandoned) e = PendingEntry{};
    }

    // Reserve the slot for `id` before preparing its SQE. False when an earlier request on this
    // ring is still unresolved: never submit an untracked request.
    bool prepare(uint8_t id) {
        if (id >= capacity) return false;
        PendingEntry & e = entries[id];
        if (e.state != PendingState::Free) return false;
        e = PendingEntry{};
        e.epoch = epoch;
        e.state = PendingState::Prepared;
        ++prepared_total;
        return true;
    }

    // The kernel accepted the SQE (exactly the ids io_uring_submit counted).
    void accepted(uint8_t id) {
        if (id >= capacity) return;
        PendingEntry & e = entries[id];
        if (e.state != PendingState::Prepared || e.epoch != epoch) return;
        e.state = PendingState::Submitted;
        ++submitted_total;
    }

    // The SQE was prepared but never submitted: no kernel ownership, safe to forget.
    void abandon(uint8_t id) {
        if (id >= capacity) return;
        PendingEntry & e = entries[id];
        if (e.state == PendingState::Prepared) e.state = PendingState::Abandoned;
    }

    // A cancel SQE was submitted for this request.
    void request_cancel(uint8_t id) {
        if (id >= capacity) return;
        PendingEntry & e = entries[id];
        if (e.state == PendingState::Submitted) e.cancel_requested = true;
    }

    enum class Cqe : uint8_t { Original, Cancel, Unknown };

    // Classify one CQE by its user_data. A cancel CQE only marks the target's cancel fact; it
    // never completes an original and never changes the outstanding count.
    Cqe on_cqe(uint64_t user_data, int32_t res) {
        if ((user_data & cancel_tag) != 0) {
            const uint64_t target = user_data & ~cancel_tag;
            if (target < capacity) {
                PendingEntry & e = entries[target];
                if (e.state == PendingState::Submitted && !e.cancel_seen) {
                    e.cancel_seen = true;
                    ++cancel_seen_total;
                }
                return Cqe::Cancel;
            }
            return Cqe::Unknown;
        }
        if (user_data >= capacity) return Cqe::Unknown;
        PendingEntry & e = entries[user_data];
        if (e.state != PendingState::Submitted) return Cqe::Unknown; // duplicate or not ours: no count moves
        e.state = PendingState::Completed;
        e.result = res;
        ++completed_total;
        return Cqe::Original;
    }

    // Requests the kernel accepted and never completed, across every epoch (unresolved slots are
    // never recycled).
    std::size_t outstanding() const {
        std::size_t n = 0;
        for (const PendingEntry & e : entries)
            if (e.state == PendingState::Submitted) ++n;
        return n;
    }

    // Every submitted request has its original CQE. True only for a ledger that actually submitted
    // something - an empty ledger is not "settled".
    bool settled() const { return submitted_total > 0 && outstanding() == 0; }

    std::size_t entries_in_use() const {
        std::size_t n = 0;
        for (const PendingEntry & e : entries)
            if (e.state != PendingState::Free) ++n;
        return n;
    }
};

// A process-wide monotonic ring identity: two rings can never be confused in a ledger.
inline uint64_t next_ring_identity() {
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

} // namespace bmoe
