#include "memory_settle.h"

#include <algorithm>

namespace bmoe {

SettledReading settle_available(const std::function<uint64_t()> & read,
                                const std::function<void(int)> & wait_ms,
                                uint64_t total,
                                const MemorySettle & rule) {
    SettledReading r;
    r.first = r.settled = read();
    if (r.first == 0 || rule.interval_ms <= 0 || rule.max_wait_ms < rule.interval_ms) return r;
    const uint64_t step =
        std::max(rule.rise_bytes_min, total > 0 ? (uint64_t) ((double) total * std::max(0.0, rule.rise_share)) : 0);
    while (r.waited_ms + rule.interval_ms <= rule.max_wait_ms) {
        wait_ms(rule.interval_ms);
        r.waited_ms += rule.interval_ms;
        const uint64_t now = read();
        if (now == 0) return r; // the reading went away: keep the last one it gave
        const bool rising = now > r.settled + step;
        r.settled = now;
        // dt:plan.facts.settle
        if (!rising) return r;
    }
    r.capped = true;
    return r;
}

} // namespace bmoe
