// Which runtime path a model should take, and how much expert cache it may keep.
//
// Pure policy: no OS header, no llama.cpp - the plan layer feeds it numbers a memory
// provider measured, so every rule below is testable against a synthetic machine.
#pragma once

#include <cstdint>
#include <string>

namespace bmoe {

// One candidate run, in bytes.
struct PlacementFacts {
    // What the mmap path needs resident: the whole gguf plus the context, the compute
    // buffers and the checkpoints. With dense weights left mapped they are inside the
    // file and are not added twice.
    uint64_t mmap_bytes = 0;
    // What the streaming path keeps resident whatever the cache holds: dense weights
    // converted (or mapped), context, compute buffers, checkpoints.
    uint64_t stream_resident = 0;
    uint64_t expert_bytes = 0;   // the routed expert set
    uint64_t token_cycle = 0;    // one token's routed working set
    uint64_t mem_available = 0;  // the kernel's MemAvailable (or a measured holdable figure)
    uint64_t mem_total = 0;      // physical memory
    // True when mem_available came from the headroom probe (it held memory until the kernel
    // took it back) rather than from MemAvailable. A measurement is trusted over the cap.
    bool avail_measured = false;
    bool moe = false;           // the file declares routed experts
};

enum class RuntimePath { Mmap, Stream, StreamWithCache };

struct PlacementDecision {
    RuntimePath path = RuntimePath::Mmap;
    uint64_t cache_bytes = 0;
    // MemAvailable capped by a share of physical memory: the number the decision is made
    // against, reported so a reader can recompute it.
    uint64_t effective_bytes = 0;
    uint64_t headroom_bytes = 0;
    std::string reason;
};

// The decision. Order of the rules matters and is the policy:
//   1. nothing to route -> mmap;
//   2. mmap when the whole resident set (weights, context, compute, checkpoints) fits in
//      effective memory -> cheapest path. No extra headroom is added for the file-backed
//      weights: clean mapped pages are reclaimable and are their own reserve;
//   3. otherwise stream, with every byte left over the resident set as cache, down to one
//      token's cycle (below it the cache thrashes and no cache is better). Here the headroom
//      is subtracted, because the cache is anonymous memory that reclaim cannot just drop.
PlacementDecision choose_runtime_path(const PlacementFacts & f);

} // namespace bmoe
