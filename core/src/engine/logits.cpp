#include "logits.h"

#include <cmath>

namespace bmoe::detail {

LogNorm log_norm(const float * x, int n) {
    LogNorm z;
    z.max = x[0];
    for (int v = 1; v < n; ++v)
        if (x[v] > z.max) z.max = x[v];
    double sum = 0.0;
    for (int v = 0; v < n; ++v)
        sum += std::exp((double) (x[v] - z.max));
    z.log_sum = std::log(sum);
    return z;
}

// The value first, in independent lanes the compiler keeps in vector registers, then the first position
// that holds it: the same pick as a scan that tracks the index, which no compiler vectorises. A row is a
// whole vocabulary and a verify reads one per drafted token while the device waits.
int argmax(const float * x, int n) {
    constexpr int lanes = 32;
    float top[lanes];
    int v = 0;
    float best = x[0];
    if (n >= lanes) {
        for (int k = 0; k < lanes; ++k)
            top[k] = x[k];
        for (v = lanes; v + lanes <= n; v += lanes)
            for (int k = 0; k < lanes; ++k)
                top[k] = x[v + k] > top[k] ? x[v + k] : top[k];
        best = top[0];
        for (int k = 1; k < lanes; ++k)
            best = top[k] > best ? top[k] : best;
    }
    for (; v < n; ++v)
        best = x[v] > best ? x[v] : best;
    for (int i = 0; i < n; ++i)
        if (x[i] == best) return i;
    return 0;
}

} // namespace bmoe::detail
