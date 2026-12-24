#include "quarantine_runtime.h"

#include <mutex>

namespace bmoe {
namespace {

std::mutex g_process_mu;
std::shared_ptr<QuarantineRuntime> g_process;

bool all_zero(const quarantine::Limits & l) {
    return l.max_bytes == 0 && l.max_rings == 0 && l.max_fds == 0 && l.max_entries == 0;
}

bool same(const quarantine::Limits & a, const quarantine::Limits & b) {
    return a.max_bytes == b.max_bytes && a.max_rings == b.max_rings && a.max_fds == b.max_fds &&
           a.max_entries == b.max_entries;
}

// Whether the runtime holds anything that must never be freed (a reservation of any state, or
// an owned bundle). Read without holding g_process_mu's neighbours: each query takes its own lock.
bool holds_anything(const QuarantineRuntime & rt) {
    const QuarantineStats s = rt.stats();
    return s.stored > 0 || s.emergency > 0 || s.budget.reserved > 0 || s.budget.active > 0 ||
           s.budget.quarantined > 0 || s.budget.retained > 0;
}

} // namespace

std::shared_ptr<QuarantineRuntime> QuarantineRuntime::process() {
    std::lock_guard<std::mutex> lk(g_process_mu);
    return g_process;
}

bool QuarantineRuntime::configure(const quarantine::Limits & limits, std::string & err) {
    std::lock_guard<std::mutex> lk(g_process_mu);
    if (all_zero(limits)) {
        if (g_process && g_process->pinned()) {
            err = "quarantine is in use by an open reader; it cannot be disabled in this process";
            return false;
        }
        if (g_process && holds_anything(*g_process)) {
            err = "quarantine holds resources; it cannot be disabled in this process";
            return false;
        }
        g_process.reset();
        return true;
    }
    auto rt = std::shared_ptr<QuarantineRuntime>(new QuarantineRuntime(limits));
    if (!rt->limits_valid()) {
        err = "{quarantine-max-entries} cannot exceed the registry capacity (" +
              std::to_string(kQuarantineCapacity) + ")";
        return false;
    }
    if (!g_process) {
        g_process = std::move(rt);
        return true;
    }
    if (same(g_process->limits(), limits)) return true;
    if (g_process->pinned()) {
        err = "quarantine is in use by an open reader; restart the process to change it";
        return false;
    }
    if (holds_anything(*g_process)) {
        err = "quarantine is already configured with different limits and holds resources; "
              "restart the process to change them";
        return false;
    }
    g_process = std::move(rt);
    return true;
}

std::shared_ptr<QuarantineRuntime> QuarantineRuntime::process_pinned() {
    std::lock_guard<std::mutex> lk(g_process_mu);
    if (!g_process) return nullptr;
    g_process->pins_.fetch_add(1, std::memory_order_relaxed);
    return g_process;
}

void QuarantineRuntime::pin(const std::shared_ptr<QuarantineRuntime> & rt) {
    std::lock_guard<std::mutex> lk(g_process_mu);
    if (rt) rt->pins_.fetch_add(1, std::memory_order_relaxed);
}

void QuarantineRuntime::unpin() { pins_.fetch_sub(1, std::memory_order_acq_rel); }

std::shared_ptr<QuarantineRuntime> QuarantineRuntime::create(const quarantine::Limits & limits) {
    return std::shared_ptr<QuarantineRuntime>(new QuarantineRuntime(limits));
}

#ifdef BMOE_TEST_SEAMS
void QuarantineRuntime::reset_process_for_test() {
    std::lock_guard<std::mutex> lk(g_process_mu);
    g_process.reset();
}
#endif

QuarantineStats QuarantineRuntime::stats() const {
    QuarantineStats s;
    s.enabled = true;
    s.budget = budget_.stats();
    s.stored = manager_.size();
    s.emergency = manager_.emergency_size();
    s.actual_mapping_bytes = actual_mapping_bytes_.load(std::memory_order_relaxed);
    s.rejections = rejections_.load(std::memory_order_relaxed);
    s.poisoned_lanes = poisoned_lanes_.load(std::memory_order_relaxed);
    return s;
}

TrackerTotals QuarantineRuntime::track_all_once() {
    TrackerTotals t;
    for (std::size_t slot = 0; slot < kQuarantineCapacity; ++slot) {
        TrackerResult r;
        if (!manager_.track_once(slot, r)) continue;
        ++t.rings;
        t.cqes += r.cqes;
        t.originals += r.originals;
        t.cancels += r.cancels;
        t.unknown += r.unknown;
        t.errors += r.errors;
    }
    return t;
}

} // namespace bmoe
