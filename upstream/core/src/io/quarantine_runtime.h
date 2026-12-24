#pragma once
// Stage 2D: the process's one quarantine owner.
//
// It owns the three objects that must agree with each other for the whole process - the
// QuarantineBudget (accounting), the QuarantineManager (ownership) and the QuarantineHooks
// (the adapter FileReader talks to) - plus the counters a front-end observes. FileReader holds
// it through a shared_ptr, so a reader that outlives the component that created the runtime
// keeps it alive instead of dangling; there is no raw hook pointer anywhere.
//
// The process instance is created once by QuarantineRuntime::configure(), which the composition
// root calls with the run's limits. It is never created implicitly from a default: no limits
// configured means quarantine is disabled and FileReader behaves exactly as before.
#include "bmoe/quarantine_budget.h"
#include "quarantine_manager.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace bmoe {

// The registry's storage ceiling: a compile-time array bound, NOT a budget. The runtime Limits
// (from the front-end) decide how many entries may actually be used and must not exceed it.
// 256 entries of a few dozen bytes each is tens of KiB; a front-end that needs more raises this
// constant in a build, it never gets more silently at runtime.
constexpr std::size_t kQuarantineCapacity = 256;

// What a front-end can observe about the process-wide quarantine. Cumulative counters are since
// process start; the budget fields are the current accounting.
struct QuarantineStats {
    bool enabled = false;              // a runtime exists and is wired
    quarantine::Stats budget;          // reserved/active/quarantined/retained, rings, fds, bytes
    std::size_t stored = 0;             // bundles the manager holds (resources kept for the process)
    std::size_t emergency = 0;         // bundles kept by the emergency store after a failed adoption
    uint64_t actual_mapping_bytes = 0;  // ring VA actually mapped by live ring-backed readers
    uint64_t rejections = 0;            // reservations refused since start (any limit)
    uint64_t poisoned_lanes = 0;        // lanes that latched a terminal drain failure
};

// Aggregate of one tracking pass over every stored bundle (Stage 2N prototype).
struct TrackerTotals {
    int rings = 0;
    int cqes = 0;
    int originals = 0;
    int cancels = 0;
    int unknown = 0;
    int errors = 0;
};

class QuarantineRuntime final {
public:
    using Budget = quarantine::QuarantineBudget<kQuarantineCapacity>;
    using Manager = QuarantineManager<kQuarantineCapacity>;

    // The process instance, or null when quarantine is disabled. Never creates one.
    static std::shared_ptr<QuarantineRuntime> process();
    // Configure the process instance from the run's limits. All-zero disables it (only while it
    // holds nothing). Different limits replace it only while it holds no resources; otherwise
    // this fails with a reason, because quarantined memory is permanent for the process.
    static bool configure(const quarantine::Limits & limits, std::string & err);
    // An independent runtime for tests and embedded users; it is not the process instance.
    static std::shared_ptr<QuarantineRuntime> create(const quarantine::Limits & limits);
    // The process instance pinned for a reader: the snapshot and the pin happen under the
    // process mutex in one step, so configure() cannot replace or disable it before the reader
    // has reserved into it (Stage 2U, F-01). Null when quarantine is disabled.
    static std::shared_ptr<QuarantineRuntime> process_pinned();
    // Pin / unpin an already-held runtime (one wired explicitly). configure() refuses to
    // replace or disable a pinned runtime. unpin() takes no mutex on purpose: close() calls it
    // after the budget and manager locks.
    static void pin(const std::shared_ptr<QuarantineRuntime> & rt);
    void unpin();
    bool pinned() const { return pins_.load(std::memory_order_relaxed) != 0; }
#ifdef BMOE_TEST_SEAMS
    // Test only: forget the process instance (it stays alive for readers still holding it).
    static void reset_process_for_test();
#endif

    QuarantineHooks * hooks() { return &hooks_; }
    const quarantine::Limits & limits() const { return budget_.limits(); }
    bool limits_valid() const { return budget_.limits_valid(); }
    QuarantineStats stats() const;
    // Inspection of one stored bundle, by slot (see QuarantineManager::EntryView).
    Manager::EntryView entry(std::size_t slot) const { return manager_.entry(slot); }
    // The budget's own invariant check (counters equal the registry, limits honourable).
    bool check_invariants() const { return budget_.check_invariants(); }

    // Counters FileReader feeds while it runs.
    void note_rejection() { ++rejections_; }
    void note_poisoned() { ++poisoned_lanes_; }
    void note_ring_admitted(std::size_t bytes) { actual_mapping_bytes_ += bytes; }
    void note_ring_gone(std::size_t bytes) { actual_mapping_bytes_ -= bytes; }

    // Feature gate for the completion tracker prototype: OFF by default. Off, nothing calls the
    // tracker and the production behaviour is exactly the pre-2N one. Only the test seam can set it.
    bool tracker_enabled() const { return tracker_enabled_.load(std::memory_order_relaxed); }
#ifdef BMOE_TEST_SEAMS
    void set_tracker_enabled_for_test(bool on) { tracker_enabled_.store(on, std::memory_order_relaxed); }
#endif
    // One bounded pass over every stored bundle: records completions into their ledgers (never
    // frees, reuses or reclaims). The rings must have no other CQ consumer.
    TrackerTotals track_all_once();

private:
    explicit QuarantineRuntime(const quarantine::Limits & limits) : budget_(limits), hooks_(budget_, manager_) {}

    Budget budget_;
    Manager manager_;
    QuarantineHooksImpl<kQuarantineCapacity> hooks_;
    std::atomic<uint64_t> actual_mapping_bytes_{0};
    std::atomic<uint64_t> rejections_{0};
    std::atomic<uint64_t> poisoned_lanes_{0};
    std::atomic<bool> tracker_enabled_{false};
    // Readers currently using this runtime. Incremented under g_process_mu by pin(), released
    // atomically by unpin(). configure() refuses to replace or disable a pinned runtime.
    std::atomic<uint32_t> pins_{0};
};

} // namespace bmoe
