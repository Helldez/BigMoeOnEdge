#pragma once
// Stage 1 of the process-wide quarantine budget: a fixed-capacity reservation registry with
// move-only RAII leases. It owns no ring and no buffer yet - it only accounts for them, so the
// budget can be proven before anything is wired into the I/O paths.
//
// Units are kept separate on purpose: bounce bytes, ring-mapping bytes, ring count and fd count.
// A ring is one fd today, but nothing here assumes it.
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace bmoe {
namespace quarantine {

// Resource cost of one reservation.
struct Request {
    uint64_t bounce_bytes = 0;
    uint64_t ring_mapping_bytes = 0;
    uint32_t rings = 0;
    uint32_t fds = 0;
};

// A limit of zero means "this resource may not be granted at all": any request that needs it is
// refused. All-zero is therefore a valid, fully refusing budget - a front-end uses it to mean
// "quarantine disabled" rather than passing it in. max_entries may not exceed the registry's
// compile-time Capacity (see QuarantineBudget::limits_valid).
struct Limits {
    uint64_t max_bytes = 0;
    uint32_t max_rings = 0;
    uint32_t max_fds = 0;
    uint32_t max_entries = 0;
};

enum class State : uint8_t { Empty, Reserved, Active, Quarantined, Retained };

struct Stats {
    uint64_t bounce_bytes = 0;
    uint64_t mapped_bytes = 0;
    uint64_t total_bytes = 0;
    uint32_t rings = 0;
    uint32_t fds = 0;
    uint32_t reserved = 0;
    uint32_t active = 0;
    uint32_t quarantined = 0;
    uint32_t retained = 0;
    uint32_t free_entries = 0;
};

// Overflow-checked addition.
inline bool add_overflow(uint64_t a, uint64_t b, uint64_t & out) {
    if (b > UINT64_MAX - a) return false;
    out = a + b;
    return true;
}

class Owner; // implemented by QuarantineBudget

// Move-only handle to one registry entry. It never frees a Quarantined or Retained entry.
//
// It does not keep its Owner alive, but it never dereferences a destroyed one either: every
// valid handle is registered in the entry it owns (a move updates that registration), and the
// budget detaches every handle still registered before it is destroyed. Afterwards the handle
// is empty and reset()/state()/... are no-ops. What is NOT covered is concurrent destruction:
// as for every object here, the Owner must not be destroyed while another thread still uses it
// or one of its leases.
class Lease {
public:
    Lease() = default;
    ~Lease() { reset(); }
    Lease(const Lease &) = delete;
    Lease & operator=(const Lease &) = delete;
    Lease(Lease && o) noexcept { move_from(o); }
    Lease & operator=(Lease && o) noexcept {
        if (this != &o) {
            reset();
            move_from(o);
        }
        return *this;
    }

    // Reserved -> Active. True only when this handle still owns that entry.
    bool activate();
    // Active -> Quarantined. The accounting is kept, and the destructor will not free it.
    bool quarantine();
    // Quarantined -> Retained (kept for the process lifetime).
    bool retain();
    State state() const;
    uint64_t id() const { return id_; }
    // The entry's generation: with the id it identifies this lease across slot reuse (ABA).
    uint32_t generation() const { return generation_; }
    bool valid() const { return owner_ != nullptr; }

    // Called by the budget that reserved the slot; never by a user.
    void attach(Owner * o, uint32_t slot, uint64_t id, uint32_t generation) {
        owner_ = o;
        slot_ = slot;
        id_ = id;
        generation_ = generation;
    }
    // Called by the owner at its destruction, never by a user: the handle becomes empty so its
    // destructor cannot touch the dead owner. Public only because Owner is an interface.
    void detach_owner() { owner_ = nullptr; }

private:
    void move_from(Lease & o) noexcept;
    void reset();
    Owner * owner_ = nullptr;
    uint32_t slot_ = 0;
    uint64_t id_ = 0;
    uint32_t generation_ = 0;
};

// The operations a lease needs from its budget. Implemented by QuarantineBudget below; kept as
// an interface so Lease is not a template.
class Owner {
public:
    virtual ~Owner() = default;
    virtual bool activate(uint32_t slot, uint64_t id, uint32_t gen) = 0;
    virtual bool quarantine(uint32_t slot, uint64_t id, uint32_t gen) = 0;
    virtual bool retain(uint32_t slot, uint64_t id, uint32_t gen) = 0;
    // Frees the entry only from Reserved or Active. A Quarantined/Retained entry is refused.
    virtual bool release(uint32_t slot, uint64_t id, uint32_t gen) = 0;
    virtual State state(uint32_t slot, uint64_t id, uint32_t gen) const = 0;
    // The handle registered in `slot` moved from `from` to `to`: follow it, so a later owner
    // destruction still finds a live handle. False when the slot does not register `from`.
    virtual bool rebind(uint32_t slot, Lease * from, Lease * to) noexcept = 0;
};

inline bool Lease::activate() { return owner_ && owner_->activate(slot_, id_, generation_); }
inline bool Lease::quarantine() { return owner_ && owner_->quarantine(slot_, id_, generation_); }
inline bool Lease::retain() { return owner_ && owner_->retain(slot_, id_, generation_); }
inline State Lease::state() const { return owner_ ? owner_->state(slot_, id_, generation_) : State::Empty; }
inline void Lease::move_from(Lease & o) noexcept {
    owner_ = o.owner_;
    slot_ = o.slot_;
    id_ = o.id_;
    generation_ = o.generation_;
    o.owner_ = nullptr;
    // The owning entry tracks this handle's address. Follow the move so the budget can still
    // detach the handle at its destruction; a stale registration is dropped instead.
    if (owner_ && !owner_->rebind(slot_, &o, this)) owner_ = nullptr;
}
inline void Lease::reset() {
    if (!owner_) return;
    // A refused release (Quarantined/Retained) leaves the entry accounted in the registry.
    owner_->release(slot_, id_, generation_);
    owner_ = nullptr;
}

// A fixed-capacity registry. Capacity is a compile-time parameter; the runtime Limits can only
// restrict it (limits.max_entries <= Capacity).
template <std::size_t Capacity>
class QuarantineBudget final : public Owner {
public:
    explicit QuarantineBudget(const Limits & limits) : limits_(limits) {}
    ~QuarantineBudget() override {
        // A handle must never dereference a destroyed owner: detach every lease still registered.
        // Its destructor then does nothing instead of a use-after-free. Destruction still requires
        // that no other thread uses the budget or its leases - the same contract as the manager.
        for (Entry & e : entries_)
            if (e.lease) e.lease->detach_owner();
    }

    // All-or-nothing batch reservation of n requests into n empty output leases.
    // No allocation, and no counter changes when the batch is refused.
    bool reserve(const Request * reqs, std::size_t n, Lease * out) {
        if (!reqs || !out || n == 0 || n > Capacity) return false;
        if (!limits_valid()) return false; // invalid configuration: admit nothing
        for (std::size_t i = 0; i < n; ++i)
            if (out[i].valid()) return false; // never overwrite a live lease
        std::lock_guard<std::mutex> lk(mu_);
        if (n > limits_.max_entries) return false;
        uint64_t add_bounce = 0, add_mapped = 0, add_bytes = 0, add_rings = 0, add_fds = 0;
        for (std::size_t i = 0; i < n; ++i) {
            uint64_t total = 0;
            if (!add_overflow(reqs[i].bounce_bytes, reqs[i].ring_mapping_bytes, total)) return false;
            if (!add_overflow(add_bounce, reqs[i].bounce_bytes, add_bounce)) return false;
            if (!add_overflow(add_mapped, reqs[i].ring_mapping_bytes, add_mapped)) return false;
            if (!add_overflow(add_bytes, total, add_bytes)) return false;
            if (!add_overflow(add_rings, reqs[i].rings, add_rings)) return false;
            if (!add_overflow(add_fds, reqs[i].fds, add_fds)) return false;
        }
        std::size_t free_slots = 0;
        for (const Entry & e : entries_)
            if (e.state == State::Empty) ++free_slots;
        if (n > free_slots) return false;
        // max_entries bounds the entries in use, not one batch: entries stay accounted while
        // Quarantined or Retained, so a sequence of small batches must not pass the limit.
        if (uint64_t{ n } + (Capacity - free_slots) > limits_.max_entries) return false;
        if (bytes_ > limits_.max_bytes || add_bytes > limits_.max_bytes - bytes_) return false;
        if (rings_ > limits_.max_rings || add_rings > uint64_t{limits_.max_rings} - rings_) return false;
        if (fds_ > limits_.max_fds || add_fds > uint64_t{limits_.max_fds} - fds_) return false;
        // Commit only after every check passed.
        std::size_t slot = 0;
        for (std::size_t i = 0; i < n; ++i) {
            while (entries_[slot].state != State::Empty) ++slot;
            Entry & e = entries_[slot];
            e.state = State::Reserved;
            e.id = next_id_++;
            ++e.generation;
            e.req = reqs[i];
            out[i].attach(this, (uint32_t) slot, e.id, e.generation);
            e.lease = &out[i];
            ++slot;
        }
        bounce_ += add_bounce;
        mapped_ += add_mapped;
        bytes_ += add_bytes;
        rings_ += (uint32_t) add_rings;
        fds_ += (uint32_t) add_fds;
        return true;
    }

    Stats stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        Stats s;
        s.bounce_bytes = bounce_;
        s.mapped_bytes = mapped_;
        s.total_bytes = bytes_;
        s.rings = rings_;
        s.fds = fds_;
        for (const Entry & e : entries_) {
            switch (e.state) {
            case State::Empty: ++s.free_entries; break;
            case State::Reserved: ++s.reserved; break;
            case State::Active: ++s.active; break;
            case State::Quarantined: ++s.quarantined; break;
            case State::Retained: ++s.retained; break;
            }
        }
        return s;
    }

    // Every counter equals the sum over the entries, nothing exceeds a resource limit, and the
    // entry bound holds end to end: occupied <= max_entries <= Capacity. The first relation is
    // checked here against the registry; the second is limits_valid().
    bool check_invariants() const {
        if (!limits_valid()) return false; // max_entries <= Capacity
        std::lock_guard<std::mutex> lk(mu_);
        uint64_t bounce = 0, mapped = 0, rings = 0, fds = 0;
        std::size_t occupied = 0;
        for (const Entry & e : entries_) {
            if (e.state == State::Empty) continue;
            ++occupied;
            if (!add_overflow(bounce, e.req.bounce_bytes, bounce)) return false;
            if (!add_overflow(mapped, e.req.ring_mapping_bytes, mapped)) return false;
            if (!add_overflow(rings, e.req.rings, rings)) return false;
            if (!add_overflow(fds, e.req.fds, fds)) return false;
        }
        uint64_t total = 0;
        return bounce == bounce_ && mapped == mapped_ && add_overflow(bounce, mapped, total) && total == bytes_ &&
               rings == rings_ && fds == fds_ && bytes_ <= limits_.max_bytes && rings_ <= limits_.max_rings &&
               fds_ <= limits_.max_fds && occupied <= limits_.max_entries;
    }

    bool activate(uint32_t slot, uint64_t id, uint32_t gen) override {
        std::lock_guard<std::mutex> lk(mu_);
        Entry * e = match(slot, id, gen);
        if (!e || e->state != State::Reserved) return false;
        e->state = State::Active;
        return true;
    }
    bool quarantine(uint32_t slot, uint64_t id, uint32_t gen) override {
        std::lock_guard<std::mutex> lk(mu_);
        Entry * e = match(slot, id, gen);
        if (!e || e->state != State::Active) return false;
        e->state = State::Quarantined; // all counters stay
        return true;
    }
    bool retain(uint32_t slot, uint64_t id, uint32_t gen) override {
        std::lock_guard<std::mutex> lk(mu_);
        Entry * e = match(slot, id, gen);
        if (!e || e->state != State::Quarantined) return false;
        e->state = State::Retained;
        return true;
    }
    bool release(uint32_t slot, uint64_t id, uint32_t gen) override {
        std::lock_guard<std::mutex> lk(mu_);
        Entry * e = match(slot, id, gen);
        if (!e) return false;
        // The handle gives the entry up whether or not the state allows a release: a refused
        // release keeps the accounting but must not leave the entry pointing at a dying handle.
        e->lease = nullptr;
        if (e->state != State::Reserved && e->state != State::Active) return false; // keep quarantine
        bounce_ -= e->req.bounce_bytes;
        mapped_ -= e->req.ring_mapping_bytes;
        bytes_ -= e->req.bounce_bytes + e->req.ring_mapping_bytes;
        rings_ -= e->req.rings;
        fds_ -= e->req.fds;
        e->state = State::Empty;
        e->req = Request{};
        ++e->generation; // a reused slot never matches an old handle
        return true;
    }
    State state(uint32_t slot, uint64_t id, uint32_t gen) const override {
        std::lock_guard<std::mutex> lk(mu_);
        const Entry * e = match(slot, id, gen);
        return e ? e->state : State::Empty;
    }
    bool rebind(uint32_t slot, Lease * from, Lease * to) noexcept override {
        // No lock: only the one handle registered to this entry can move, on its own thread, and
        // this touches only that entry's registration pointer.
        if (slot >= Capacity) return false;
        Entry & e = entries_[slot];
        if (e.lease != from) return false;
        e.lease = to;
        return true;
    }

    const Limits & limits() const { return limits_; }
    // The limits this Capacity can honor: max_entries must fit the registry. An invalid set is
    // refused by reserve() and check_invariants() rather than silently clamped.
    bool limits_valid() const { return limits_.max_entries <= Capacity; }

private:
    struct Entry {
        State state = State::Empty;
        uint64_t id = 0;
        uint32_t generation = 0;
        Request req;
        // The one handle that owns this entry, or null. A handle move updates it and a release
        // clears it, so ~QuarantineBudget only ever detaches a live handle.
        Lease * lease = nullptr;
    };
    Entry * match(uint32_t slot, uint64_t id, uint32_t gen) {
        if (slot >= Capacity) return nullptr;
        Entry & e = entries_[slot];
        if (e.state == State::Empty || e.id != id || e.generation != gen) return nullptr;
        return &e;
    }
    const Entry * match(uint32_t slot, uint64_t id, uint32_t gen) const {
        if (slot >= Capacity) return nullptr;
        const Entry & e = entries_[slot];
        if (e.state == State::Empty || e.id != id || e.generation != gen) return nullptr;
        return &e;
    }

    mutable std::mutex mu_;
    Limits limits_;
    std::array<Entry, Capacity> entries_{};
    uint64_t next_id_ = 1;
    uint64_t bounce_ = 0, mapped_ = 0, bytes_ = 0;
    uint32_t rings_ = 0, fds_ = 0;
};

} // namespace quarantine
} // namespace bmoe
