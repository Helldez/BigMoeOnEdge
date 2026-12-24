// Perf counters are process-wide (platform_io.cpp PerfState). Concurrent sampling from several
// threads must not interleave the read-and-delta or advance `last_*` between a read and its
// subtraction: that race produced garbage deltas and could underflow the unsigned counters.
// This drives the production path directly - no mock - with four sampling threads.
// It cannot prove the absence of every race (no ThreadSanitizer in this environment); it proves
// the observable symptom - nonsensical deltas - is gone.
#include "platform_io.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

int main() {
    using namespace bmoe::pio;
    if (!perf_counters_available()) {
        std::printf("[SKIP] hardware counters unavailable on this kernel\n");
        return 0;
    }
    std::atomic<int> bad{0};
    std::atomic<uint64_t> samples{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t) {
        ts.emplace_back([&] {
            volatile uint64_t sink = 0;
            for (int i = 0; i < 20000; ++i) {
                uint64_t miss = 0, insn = 0;
                if (!perf_counters_read(miss, insn)) continue;
                // No 20k-iteration stretch can retire or miss this many: a bigger delta is an
                // unsigned underflow from an interleaved read, not a measurement.
                if (miss > (1ull << 40) || insn > (1ull << 40)) ++bad;
                sink += miss + insn;
                ++samples;
            }
        });
    }
    for (auto & th : ts) th.join();
    if (bad.load() != 0) {
        std::printf("[FAIL] %d nonsensical deltas under concurrent sampling\n", bad.load());
        return 1;
    }
    std::printf("[PASS] %llu concurrent samples, every delta sane (no underflow)\n",
                (unsigned long long) samples.load());
    return 0;
}
