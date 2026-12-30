#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

// Medians, in the two definitions the engine relies on. Which one a caller uses is part of its
// policy, so each is named rather than one silently standing in for the other.
namespace bmoe::stats {

// The element at size/2 after a partial sort: for an even count the upper of the two middles, and
// always a value that was measured. 0 for an empty input.
inline double upper_median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    const auto mid = v.begin() + (std::ptrdiff_t)(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

// The textbook median: for an even count the mean of the two middles. 0 for an empty input.
inline double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

} // namespace bmoe::stats
