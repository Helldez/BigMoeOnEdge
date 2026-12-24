#include "thread_governor.h"

#include <algorithm>
#include <cmath>

namespace bmoe {

int ThreadGovernor::observe(int current, double occupancy, double mpki, double temp_c) {
    // Thermal emergency is the one unconditional reason to give threads back. Above the
    // critical temperature half of them go; the floor is never crossed.
    if (temp_c >= 0.0 && temp_c >= p_.temp_crit_c) {
        threads_ = std::max(p_.min_threads, current / 2);
        return threads_;
    }

    // Composite error: the occupancy gap plus a cache-pressure term. Both are normalized so a
    // miss rate of mpki_ref cancels a fully idle core's worth of demand - the two signals are
    // commensurate without a per-workload calibration.
    occupancy = std::clamp(occupancy, 0.0, 1.5);
    const double miss_term = (p_.mpki_ref - std::max(0.0, mpki)) / std::max(1e-9, p_.mpki_ref);
    const double err = (p_.target_occupancy - occupancy) + p_.w_miss * miss_term;

    // PID. The integral is clamped (anti-windup): a long stall must not accumulate a demand
    // that later slams the thread count to its bounds in one window.
    integral_ = std::clamp(integral_ + err, -4.0, 4.0);
    const double deriv = primed_ ? err - prev_err_ : 0.0;
    prev_err_ = err;
    primed_ = true;
    const double u = p_.kp * err + p_.ki * integral_ + p_.kd * deriv;

    int delta = 0;
    if (u >= 0.5) delta = 1;
    else if (u <= -0.5) delta = -1;
    delta = std::clamp(delta, -p_.max_step, p_.max_step);

    // The controller may only ADD threads. It takes them back only under catastrophic cache
    // pressure: a short generation or a noisy window must never cost parallelism.
    if (delta < 0 && mpki <= p_.mpki_panic) delta = 0;

    int next = std::clamp(current + delta, p_.min_threads, p_.max_threads);
    // Hot but not critical: hold the count, never add.
    if (temp_c >= 0.0 && temp_c >= p_.temp_hot_c) next = std::min(next, current);

    threads_ = next;
    return next;
}

} // namespace bmoe
