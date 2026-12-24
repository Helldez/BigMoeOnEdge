#pragma once
// Stage 2B: the ownership half of the process-wide quarantine budget.
//
// The budget (bmoe/quarantine_budget.h) is pure accounting: it reserves capacity and tracks a
// lease per quarantined unit, but owns no ring and no buffer. This file adds the storage: a
// fixed-capacity manager that adopts the ring, the bounce and the lease of a poisoned lane and
// keeps them for the process lifetime. The two objects are linked by the lease id: the lease is
// reserved before any I/O and adopted here only when the kernel may still own the resources.
//
// Nothing in here frees a quarantined resource. A destructor that ran io_uring_queue_exit or
// pio::aligned_free under a pending kernel operation is exactly the use-after-free this stage
// exists to prevent, so the manager's destructor releases its rings instead of destroying them.
#include "bmoe/quarantine_budget.h"
#include "bmoe/log.h"
#include "pending_ledger.h"
#include "uring_ring.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <system_error>
#include <utility>

namespace bmoe {

// One poisoned lane's resources in transit from FileReader to the manager.
//
// Move-only, and its destructor never frees: an un-adopted bundle that could not be moved into
// an emergency slot keeps the ring and the bounce memory alive for the process lifetime (the
// ring is released, the bounce is never freed) but loses the record. The lease inside is
// already Quarantined, so its own destructor refuses to give the accounting back either.
class QuarantineBundle {
public:
    QuarantineBundle() = default;
    ~QuarantineBundle() {
        // Deliberate leak by design: the kernel may still write into the ring and the bounce.
        if (ring) (void) ring.release();
    }
    QuarantineBundle(const QuarantineBundle &) = delete;
    QuarantineBundle & operator=(const QuarantineBundle &) = delete;
    QuarantineBundle(QuarantineBundle && o) noexcept
        : ring(std::move(o.ring)), bounce(o.bounce), bounce_bytes(o.bounce_bytes), lease(std::move(o.lease)),
          ledger(o.ledger) {
        o.bounce = nullptr;
        o.bounce_bytes = 0;
    }
    QuarantineBundle & operator=(QuarantineBundle &&) = delete;

    std::unique_ptr<Ring> ring;
    void * bounce = nullptr;
    size_t bounce_bytes = 0;
    quarantine::Lease lease;
    // What the ring still owed when it was quarantined. Kept as evidence only: nothing in this
    // stage turns it into a release permission.
    PendingLedger ledger;
};

// What one bounded tracking pass over a stored bundle did. Evidence only: nothing here may be
// read as permission to release the bundle.
struct TrackerResult {
    int cqes = 0;
    int originals = 0;
    int cancels = 0;
    int unknown = 0;
    int empty = 0;  // the ring had nothing ready
    int errors = 0; // the ring reported a real error
    bool settled = false;
};

// Fixed-capacity storage for quarantined resources. Capacity is a compile-time array bound; the
// runtime budget limits decide how much may actually be quarantined (both are instantiated over
// the same Capacity so a reserved lease always has an entry to land in).
template <std::size_t Capacity>
class QuarantineManager {
public:
    // The last-resort store for bundles that cannot be adopted. It is a compile-time bound like
    // the main registry: the store never allocates and never grows. Only a failed adoption uses
    // it, so a handful of slots covers every failure the process can produce; a full store falls
    // back to the loud release-and-leak path instead of dropping the record silently.
    static constexpr std::size_t kEmergencyCapacity = 8;

    QuarantineManager() = default;
    ~QuarantineManager() {
        // Process lifetime by design: hand the rings to the process instead of destroying them.
        // The leases stay Quarantined and their destructors refuse to release the accounting.
        for (Entry & e : entries_)
            if (e.used) (void) e.ring.release();
    }
    QuarantineManager(const QuarantineManager &) = delete;
    QuarantineManager & operator=(const QuarantineManager &) = delete;

    // Writes the bundle into a free entry. On false nothing was moved out of the bundle, so the
    // caller still owns (and must keep) the resources. No allocation happens here.
    //
    // Adoption is fail-closed on an unproven bundle: the manager only becomes the recorded owner
    // of a lease that is already Quarantined, because only that state proves the lease destructor
    // will refuse to release the accounting. A Reserved or Active lease could still give its
    // entry back while the ring and the bounce stay retained; Retained is already a permanent
    // keep owned by another path; an absent lease would store resources with no accounting
    // handle at all. A stamped ledger must name this very lease (id and generation), the same
    // identity the tracker checks before it completes anything.
    bool adopt(QuarantineBundle & bundle) noexcept {
        if (!bundle.ring && !bundle.bounce && !bundle.lease.valid()) return false; // nothing to adopt, twice
        try {
            if (!bundle.lease.valid()) return false; // resources without a lease: no accounting handle
            const bool stamped = bundle.ledger.lease_id != 0 || bundle.ledger.lease_generation != 0;
            if (stamped && (bundle.ledger.lease_id != bundle.lease.id() ||
                            bundle.ledger.lease_generation != bundle.lease.generation()))
                return false; // a stamped ledger must name this lease
            if (bundle.lease.state() != quarantine::State::Quarantined)
                return false; // only Quarantined proves the accounting cannot be released
            std::lock_guard<std::mutex> lk(mu_);
            Entry * slot = nullptr;
            for (Entry & e : entries_) {
                if (!e.used) {
                    slot = &e;
                    break;
                }
            }
            if (!slot) return false;
            slot->used = true;
            slot->ring = std::move(bundle.ring);
            slot->bounce = bundle.bounce;
            slot->bounce_bytes = bundle.bounce_bytes;
            slot->lease = std::move(bundle.lease);
            slot->ledger = bundle.ledger;
            bundle.bounce = nullptr;
            bundle.bounce_bytes = 0;
            ++size_;
            return true;
        } catch (const std::system_error &) {
            return false; // the lock (or a lease query) failed: nothing was modified
        }
    }

    // Moves a bundle that could not be adopted into the emergency store. This is the difference
    // between "retained" and "lost": the ring, the bounce, the ledger and the lease stay reachable
    // through emergency_entry() for the rest of the process instead of being dropped by the
    // bundle destructor. It never frees anything and never allocates: the slots are a fixed
    // array, and the move constructor only transfers pointers and the lease handle.
    //
    // A separate mutex: a failure of mu_ is one of the reasons adopt() fails, so retaining the
    // record must not depend on that same lock. False means the store is full or its own lock
    // failed; the bundle then keeps its resources and the caller decides the last resort.
    bool retain_emergency(QuarantineBundle & bundle) noexcept {
        if (!bundle.ring && !bundle.bounce && !bundle.lease.valid()) return false;
        try {
            std::lock_guard<std::mutex> lk(emergency_mu_);
            for (std::size_t i = 0; i < kEmergencyCapacity; ++i) {
                if (emergency_used_[i]) continue;
                // Slots are never erased or reused: one explicit destroy-and-move-in is enough.
                emergency_[i].~QuarantineBundle();
                new (&emergency_[i]) QuarantineBundle(std::move(bundle));
                emergency_used_[i] = true;
                ++emergency_size_;
                return true;
            }
            return false;
        } catch (const std::system_error &) {
            return false;
        }
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lk(mu_);
        return size_;
    }
    bool empty() const { return size() == 0; }

    std::size_t emergency_size() const {
        std::lock_guard<std::mutex> lk(emergency_mu_);
        return emergency_size_;
    }

    // Test and telemetry inspection, by slot. `ring` is the stored ring (null when unused) and
    // stays valid for the process lifetime; `lease_state` shows the accounting kept for it.
    struct EntryView {
        bool used = false;
        const Ring * ring = nullptr;
        void * bounce = nullptr;
        size_t bounce_bytes = 0;
        uint64_t lease_id = 0;
        uint32_t lease_generation = 0;
        quarantine::State lease_state = quarantine::State::Empty;
        // The pending-request ledger at quarantine time: identity, epoch and what is still owed.
        uint64_t ledger_ring_id = 0;
        uint64_t ledger_epoch = 0;
        uint64_t ledger_outstanding = 0;
        bool ledger_settled = false;
        uint64_t ledger_completed_total = 0;
    };
    EntryView entry(std::size_t slot) const {
        std::lock_guard<std::mutex> lk(mu_);
        EntryView v;
        if (slot >= Capacity) return v;
        const Entry & e = entries_[slot];
        v.used = e.used;
        if (e.used) {
            v.ring = e.ring.get();
            v.bounce = e.bounce;
            v.bounce_bytes = e.bounce_bytes;
            v.lease_id = e.lease.id();
            v.lease_generation = e.lease.generation();
            v.lease_state = e.lease.state();
            v.ledger_ring_id = e.ledger.ring_id;
            v.ledger_epoch = e.ledger.epoch;
            v.ledger_outstanding = e.ledger.outstanding();
            v.ledger_settled = e.ledger.settled();
            v.ledger_completed_total = e.ledger.completed_total;
        }
        return v;
    }

    // The same view of one emergency slot: the whole record of a bundle that could not be
    // adopted. Slots are never erased or reused, so an index stays meaningful for the process.
    EntryView emergency_entry(std::size_t slot) const {
        std::lock_guard<std::mutex> lk(emergency_mu_);
        EntryView v;
        if (slot >= kEmergencyCapacity || !emergency_used_[slot]) return v;
        const QuarantineBundle & b = emergency_[slot];
        v.used = true;
        v.ring = b.ring.get();
        v.bounce = b.bounce;
        v.bounce_bytes = b.bounce_bytes;
        v.lease_id = b.lease.id();
        v.lease_generation = b.lease.generation();
        v.lease_state = b.lease.state();
        v.ledger_ring_id = b.ledger.ring_id;
        v.ledger_epoch = b.ledger.epoch;
        v.ledger_outstanding = b.ledger.outstanding();
        v.ledger_settled = b.ledger.settled();
        v.ledger_completed_total = b.ledger.completed_total;
        return v;
    }

    // One bounded, non-blocking tracking pass over a stored bundle (Stage 2N prototype).
    //
    // The bundle must own its ring exclusively - after the FileReader transferred it - so this is
    // the only CQ consumer while it runs. The manager mutex is held for the pass because peek is
    // non-blocking by contract; a Ring that blocks in peek would violate that contract. It only
    // records completions into the stored ledger: it never frees, reuses or reclaims anything.
    // Unknown CQEs are logged and counted, never dropped silently, and never complete a request.
    bool track_once(std::size_t slot, TrackerResult & out) {
        std::lock_guard<std::mutex> lk(mu_);
        if (slot >= Capacity) return false;
        Entry & e = entries_[slot];
        if (!e.used || !e.ring) return false;
        // Fail closed on an inconsistent bundle: a stamped ledger must name this very lease.
        if (e.ledger.lease_id != 0 &&
            (!e.lease.valid() || e.lease.id() != e.ledger.lease_id ||
             e.lease.generation() != e.ledger.lease_generation)) {
            log_printf(LogLevel::Error, "quarantine tracker: ledger/lease mismatch, not tracking");
            return false;
        }
        constexpr int kMaxPerPass = (int) PendingLedger::capacity * 2;
        for (int i = 0; i < kMaxPerPass; ++i) {
            uint64_t id = 0;
            int res = 0;
            const int rc = e.ring->peek(id, res);
            if (rc == -EAGAIN) {
                ++out.empty;
                break;
            }
            if (rc < 0) {
                ++out.errors;
                log_printf(LogLevel::Error, "quarantine tracker: ring error %d", rc);
                break;
            }
            const PendingLedger::Cqe cls = e.ledger.on_cqe(id, res);
            if (cls == PendingLedger::Cqe::Cancel) {
                ++out.cancels;
            } else if (cls == PendingLedger::Cqe::Original) {
                ++out.originals;
            } else {
                ++out.unknown;
                log_printf(LogLevel::Error, "quarantine tracker: unknown CQE id=%llu res=%d",
                           (unsigned long long) id, res);
            }
            e.ring->seen(); // explicit consumption, exactly once
            ++out.cqes;
        }
        out.settled = e.ledger.settled();
        return true;
    }

private:
    struct Entry {
        bool used = false;
        std::unique_ptr<Ring> ring;
        void * bounce = nullptr;
        size_t bounce_bytes = 0;
        quarantine::Lease lease;
        PendingLedger ledger;
    };
    mutable std::mutex mu_;
    std::array<Entry, Capacity> entries_{};
    std::size_t size_ = 0;

    // Last-resort storage. Its own mutex and its own fixed array; a bundle is moved here only
    // after adoption failed, and a slot is never erased or reused. The bundles' destructors keep
    // the deliberate leak at process exit: they release the rings instead of destroying them.
    mutable std::mutex emergency_mu_;
    std::array<QuarantineBundle, kEmergencyCapacity> emergency_{};
    std::array<bool, kEmergencyCapacity> emergency_used_{};
    std::size_t emergency_size_ = 0;
};

// What FileReader needs from the process-wide quarantine. Non-template so FileReader stays a
// concrete class; a front-end wires one implementation over its budget/manager pair (there is
// deliberately no process-wide default and no production limit in this tree yet).
class QuarantineHooks {
public:
    virtual ~QuarantineHooks() = default;
    // All-or-nothing batch reservation, exactly QuarantineBudget::reserve.
    virtual bool reserve(const quarantine::Request * reqs, std::size_t n, quarantine::Lease * out) = 0;
    // Moves a bundle into storage; on false the bundle keeps its resources.
    virtual bool adopt(QuarantineBundle & bundle) = 0;
    // Keeps a bundle that could not be adopted in the last-resort store; on false the bundle
    // keeps its resources (the caller then falls back to the loud release-and-leak path).
    virtual bool retain_emergency(QuarantineBundle & bundle) = 0;
};

// The adapter that links one budget (accounting) to one manager (ownership) under the same
// Capacity. Both must outlive every FileReader wired to this object.
template <std::size_t Capacity>
class QuarantineHooksImpl final : public QuarantineHooks {
public:
    QuarantineHooksImpl(quarantine::QuarantineBudget<Capacity> & budget, QuarantineManager<Capacity> & manager)
        : budget_(budget), manager_(manager) {}
    bool reserve(const quarantine::Request * reqs, std::size_t n, quarantine::Lease * out) override {
        return budget_.reserve(reqs, n, out);
    }
    bool adopt(QuarantineBundle & bundle) override { return manager_.adopt(bundle); }
    bool retain_emergency(QuarantineBundle & bundle) override { return manager_.retain_emergency(bundle); }

private:
    quarantine::QuarantineBudget<Capacity> & budget_;
    QuarantineManager<Capacity> & manager_;
};

} // namespace bmoe
