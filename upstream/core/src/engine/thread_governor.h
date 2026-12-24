// Hardware-aware thread governor: a PID policy over CPU occupancy with a cache-miss brake
// and a thermal cap. Pure policy (no platform, no llama.cpp), so it is unit-testable against
// synthetic samples; the session feeds it real ones and applies the verdict.
#pragma once

namespace bmoe {

class ThreadGovernor {
public:
    struct Policy {
        int min_threads = 1;
        int max_threads = 1;
        // Occupancy the controller aims at: high enough to use the machine, below 1 so a
        // window that is already oversubscribed does not ask for more threads.
        double target_occupancy = 0.9;
        // PID gains on the composite error below. Small on purpose: one thread per window.
        double kp = 1.0;
        double ki = 0.1;
        double kd = 0.3;
        // Weight of the cache-miss term. misses per 1000 instructions above `mpki_ref`
        // pushes the error negative (fewer threads), below it positive.
        double w_miss = 0.5;
        double mpki_ref = 10.0;
        // Catastrophic cache pressure: the only non-thermal reason the controller may take
        // threads back. Four times the reference is thrash, not noise.
        double mpki_panic = 40.0;
        // Thermal caps, degrees Celsius.
        double temp_hot_c = 75.0;
        double temp_crit_c = 85.0;
        int max_step = 1; // threads changed per window at most
    };

    explicit ThreadGovernor(Policy p) : p_(p), threads_(p.max_threads) {}

    // One control window. `occupancy` is cpu-time / (wall * threads) in [0, ~1];
    // `mpki` is cache misses per 1000 instructions (0 when unmeasured);
    // `temp_c` < 0 means unknown. Returns the thread count for the next window.
    int observe(int current, double occupancy, double mpki, double temp_c);

    int threads() const { return threads_; }
    const Policy & policy() const { return p_; }

private:
    Policy p_;
    int threads_;
    double integral_ = 0.0;
    double prev_err_ = 0.0;
    bool primed_ = false;
};

} // namespace bmoe
