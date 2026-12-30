#pragma once

#include <chrono>
#include <cstdint>

// Elapsed time on the steady clock, in the two units the engine reports: seconds for logs and
// rates, nanoseconds for the per-step counters.
namespace bmoe::clock {

using Steady = std::chrono::steady_clock;

inline double seconds_since(Steady::time_point t0) {
    return std::chrono::duration<double>(Steady::now() - t0).count();
}

inline int64_t ns_since(Steady::time_point t0) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Steady::now() - t0).count();
}

} // namespace bmoe::clock
