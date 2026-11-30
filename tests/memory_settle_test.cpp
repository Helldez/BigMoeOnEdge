// The plan's reading of available memory, taken once it has stopped rising (io/memory_settle.h):
// driven with scripted readings, so no clock and no machine are involved.
#include "memory_settle.h"

#include <cstdio>
#include <vector>

namespace {
int failures = 0;

void check(bool ok, const char * what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

constexpr uint64_t MiB = 1ull << 20;
constexpr uint64_t GiB = 1ull << 30;

// Readings in order; past the end the last one repeats. Counts the waits it was asked for.
struct Script {
    std::vector<uint64_t> values;
    size_t next = 0;
    int waits = 0;
    int waited_ms = 0;
    bmoe::SettledReading run(uint64_t total, const bmoe::MemorySettle & rule = {}) {
        return bmoe::settle_available([this] { return values[next < values.size() ? next++ : values.size() - 1]; },
                                      [this](int ms) {
                                          ++waits;
                                          waited_ms += ms;
                                      },
                                      total, rule);
    }
};
} // namespace

int main() {
    const bmoe::MemorySettle rule;
    {
        Script s{{20 * GiB, 20 * GiB + 10 * MiB}};
        const bmoe::SettledReading r = s.run(31 * GiB);
        check(r.settled == 20 * GiB + 10 * MiB && s.waits == 1 && !r.capped,
              "a settled machine: one more reading, and the latest is the answer");
    }
    {
        // Memory coming back over a second: 6, 12, 18, 24, then flat at 26 GiB.
        Script s{{6 * GiB, 12 * GiB, 18 * GiB, 24 * GiB, 26 * GiB, 26 * GiB}};
        const bmoe::SettledReading r = s.run(31 * GiB);
        check(r.first == 6 * GiB && r.settled == 26 * GiB && !r.capped,
              "memory being given back: read until it stops rising, then the settled figure");
        check(r.waited_ms == 5 * rule.interval_ms, "memory being given back: one interval per reading after the first");
    }
    {
        Script s{{20 * GiB, 19 * GiB}};
        const bmoe::SettledReading r = s.run(31 * GiB);
        check(r.settled == 19 * GiB && s.waits == 1, "a falling reading is taken as it is, at once");
    }
    {
        // A rise under the step (0.5% of 31 GiB is ~159 MiB) is noise: it ends the readings.
        Script s{{20 * GiB, 20 * GiB + 120 * MiB, 21 * GiB}};
        const bmoe::SettledReading r = s.run(31 * GiB);
        check(r.settled == 20 * GiB + 120 * MiB && s.waits == 1,
              "a rise smaller than the machine's noise step ends the readings");
        Script t{{20 * GiB, 20 * GiB + 120 * MiB, 21 * GiB}};
        const bmoe::SettledReading u = t.run(0);
        check(u.settled == 21 * GiB && t.waits == 3,
              "with the machine's size unknown, only the absolute step is noise");
    }
    {
        // Rising for ever: the ceiling ends it, and the latest reading stands.
        std::vector<uint64_t> up;
        for (int i = 0; i < 100; ++i)
            up.push_back((uint64_t) (4 + 2 * i) * GiB); // 2 GiB a reading: past the 0.5% step of 256 GiB
        Script s{up};
        const bmoe::SettledReading r = s.run(256 * GiB);
        check(r.capped && r.waited_ms <= rule.max_wait_ms && r.waited_ms + rule.interval_ms > rule.max_wait_ms,
              "a machine still rising at the ceiling: the wait is bounded and says so");
        check(r.settled == up[(size_t) (r.waited_ms / rule.interval_ms)], "at the ceiling the latest reading stands");
    }
    {
        Script s{{0}};
        const bmoe::SettledReading r = s.run(31 * GiB);
        check(r.settled == 0 && s.waits == 0, "nothing readable: no wait, and 0 as before");
        Script t{{20 * GiB, 0}};
        const bmoe::SettledReading u = t.run(31 * GiB);
        check(u.settled == 20 * GiB, "a reading that goes away keeps the last one it gave");
    }
    {
        bmoe::MemorySettle off;
        off.max_wait_ms = 0;
        Script s{{20 * GiB, 30 * GiB}};
        const bmoe::SettledReading r = s.run(31 * GiB, off);
        check(r.settled == 20 * GiB && s.waits == 0, "a rule with no wait reads once");
    }
    std::printf("%s\n", failures ? "memory_settle: FAILED" : "memory_settle: all passed");
    return failures ? 1 : 0;
}
