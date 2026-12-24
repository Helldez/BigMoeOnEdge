// The arithmetic of one expert tensor's slices, checked before any read depends on it.
//
// An expert weight is one tensor holding every routed expert along its third extent: expert e
// lives at [e*nb2, (e+1)*nb2) of the tensor's data, and that data lives at [file_off, file_off +
// tensor_bytes) of its shard. Every number here comes from a file, so every bound is written as
// subtraction after an upper-bound test - never `offset + size <= total`, which wraps for a
// hostile offset. Pure: no llama.cpp, no ggml, no allocation.
#pragma once

#include <cstdint>
#include <string>

namespace bmoe {

struct ExpertSpanLimits {
    uint64_t tensor_bytes = 0; // ggml_nbytes of the 3-D expert weight
    uint64_t file_off = 0;     // the tensor's data offset within its shard
    uint64_t shard_bytes = 0;  // the shard file's size; 0 when it is not known at this check
    uint64_t nb2 = 0;         // bytes per expert: tensor->nb[2]
    int n_expert = 0;         // the routed expert count the file declares
};

// Empty when the layout is sound; otherwise the reason, with every number in it. A tensor of
// `tensor_bytes` must split evenly over `n_expert` experts (the streamer reads each expert as one
// slice of nb2 bytes, so a remainder would truncate every slice), and the whole set of slices must
// lie inside both the tensor and - when known - the shard.
inline std::string expert_span_problem(const ExpertSpanLimits & l) {
    if (l.n_expert <= 0)
        return "expert count is " + std::to_string(l.n_expert) + ", so no expert slice can be computed";
    if (l.nb2 == 0) return "expert stride is 0 bytes";
    if (l.tensor_bytes == 0) return "tensor has no data";
    const uint64_t n = (uint64_t) l.n_expert;
    if (l.tensor_bytes % n != 0)
        return "tensor of " + std::to_string(l.tensor_bytes) + " bytes does not split over " +
               std::to_string(l.n_expert) + " experts (remainder " + std::to_string(l.tensor_bytes % n) + ")";
    if (l.nb2 > l.tensor_bytes / n)
        return "expert stride " + std::to_string(l.nb2) + " x " + std::to_string(l.n_expert) +
               " experts exceeds the tensor's " + std::to_string(l.tensor_bytes) + " bytes";
    if (l.shard_bytes != 0) {
        if (l.file_off > l.shard_bytes)
            return "tensor offset " + std::to_string(l.file_off) + " is past the shard's " +
                   std::to_string(l.shard_bytes) + " bytes";
        if (l.nb2 > (l.shard_bytes - l.file_off) / n)
            return "expert span of " + std::to_string(l.nb2) + " x " + std::to_string(l.n_expert) +
                   " bytes from offset " + std::to_string(l.file_off) + " exceeds the shard's " +
                   std::to_string(l.shard_bytes) + " bytes";
    }
    return {};
}

// The routed expert id a tensor slice is asked for, as the router produced it. Out-of-range ids
// are filtered at every load site; this spells the range once for the sites and the tests.
inline bool expert_id_in_range(int e, int n_expert) { return e >= 0 && e < n_expert; }

} // namespace bmoe
