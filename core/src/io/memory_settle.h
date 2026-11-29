// Available memory read once it has stopped coming back.
//
// A reading of available memory is an instant, and the plan sizes everything from one: whether the
// model is held whole, how large the expert cache is. Taken while memory is still being given back,
// that instant is too low by whatever is still on its way. A process that just ended returns its
// pages as its exit runs, and a driver may free a device's buffers from a worker of its own after
// the call that released them returned, so the next process can start, and plan, while gigabytes are
// still in flight. In a published run on a laptop with integrated graphics, two loads of eight
// streamed a 21 GB model, holding 1 to 2.5 GiB the system could not take back, where the other six
// held it whole on the GPU: same machine, same model, same flags, and the plan's reading of
// available memory is the input that can move that far between two loads.
//
// So the reading is repeated until it stops rising: every interval while it still gains more than a
// small step, and never past a ceiling, so a machine where memory keeps growing for other reasons
// costs that bounded wait and nothing more. A reading that falls is taken as it is: memory being
// taken is not a transient to wait out. On a settled machine this costs one interval.
//
// Pure: the reading and the wait are given, so a test drives it with a scripted sequence and no clock.
#pragma once

#include <cstdint>
#include <functional>

namespace bmoe {

struct MemorySettle {
    // Between two readings: long enough that memory being given back moves the figure past the step,
    // short enough that a settled machine pays little for the second reading.
    static constexpr int interval_ms_default = 150;
    // The longest the readings go on. Past it the latest reading is the answer, rising or not.
    static constexpr int max_wait_ms_default = 4000;
    // A rise smaller than this between two readings is the machine's own noise, not memory coming
    // back: the larger of an absolute step and a share of the machine's memory.
    static constexpr uint64_t rise_bytes_min_default = 64ull << 20;
    static constexpr double rise_share_default = 0.005;

    int interval_ms = interval_ms_default;
    int max_wait_ms = max_wait_ms_default;
    uint64_t rise_bytes_min = rise_bytes_min_default;
    double rise_share = rise_share_default;
};

struct SettledReading {
    uint64_t first = 0;   // the first reading
    uint64_t settled = 0; // the one the caller should use; 0 where nothing could be read
    int waited_ms = 0;    // how long the readings took past the first
    bool capped = false;  // the ceiling ended the readings while the figure was still rising
};

// `read` returns the available bytes now (0: unknown), `wait_ms` waits that long, `total` is the
// machine's memory (0: unknown, and then only the absolute step counts as noise).
SettledReading settle_available(const std::function<uint64_t()> & read,
                                const std::function<void(int)> & wait_ms,
                                uint64_t total,
                                const MemorySettle & rule = {});

} // namespace bmoe
