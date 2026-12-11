#pragma once

#include <cstdint>

// Byte units, named once. Byte counts stay integers; rates and seconds are doubles, so each unit
// comes in both forms rather than every caller spelling out 1024 * 1024 its own way.
namespace bmoe::units {

constexpr uint64_t kKiB = 1024ull;
constexpr uint64_t kMiB = 1024ull * kKiB;
constexpr uint64_t kGiB = 1024ull * kMiB;
constexpr double kMiBf = (double) kMiB;
constexpr double kGiBf = (double) kGiB;

constexpr uint64_t mib_to_bytes(uint64_t mib) {
    return mib * kMiB;
}
constexpr uint64_t bytes_to_mib(uint64_t bytes) {
    return bytes / kMiB;
}
constexpr double to_mib(double bytes) {
    return bytes / kMiBf;
}
constexpr double to_gib(double bytes) {
    return bytes / kGiBf;
}

} // namespace bmoe::units
