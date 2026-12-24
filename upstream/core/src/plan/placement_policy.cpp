#include "placement_policy.h"

#include <algorithm>

namespace bmoe {
namespace {

// Memory that is never handed out: a tenth of the machine, at least 1 GiB. The kernel needs
// room for page cache, the rest of the system and a reclaim that does not have to start the
// moment we finish loading. This is the term the old air ratio lacked: it was a fraction of
// the MODEL, while pressure comes from everything else on the machine.
constexpr uint64_t kHeadroomMin = 1024ull << 20;

} // namespace

PlacementDecision choose_runtime_path(const PlacementFacts & f) {
    PlacementDecision d;
    // Never plan against more than four fifths of the machine: MemAvailable counts reclaimable
    // page cache (our own model's pages among it) as free, so it overstates what a new
    // allocation may keep. A figure the headroom probe MEASURED (it held memory until the kernel
    // took some back) is a fact, not an estimate, and is taken as it is.
    const uint64_t by_total = f.mem_total ? f.mem_total / 5 * 4 : 0;
    d.effective_bytes = (by_total && !f.avail_measured) ? std::min(f.mem_available, by_total) : f.mem_available;
    d.headroom_bytes = std::max(kHeadroomMin, f.mem_total / 10);

    if (!f.moe || f.expert_bytes == 0) {
        d.path = RuntimePath::Mmap;
        d.reason = "the file declares no routed experts: plain mmap, nothing to stream";
        return d;
    }

    // Rule 2: the cheapest path when it is safe. mmap reads the experts from the page cache,
    // so it needs the whole resident set (weights + context + compute + checkpoints) to fit in
    // effective memory. The headroom is NOT added here: mmap's weight pages are clean and
    // file-backed, so the kernel can always take them back and refault them from the same file -
    // they are the reserve themselves. The headroom still protects the anonymous set below.
    // Measured (16 GB laptop, Qwen1.5-MoE Q4_K_M): 9.11 GiB peak RSS at 10.1-10.4 GiB available,
    // 22 major faults in the whole run, 3.852 tok/s against 1.681 streamed.
    if (f.mmap_bytes <= d.effective_bytes) {
        d.path = RuntimePath::Mmap;
        d.reason = "the model, its context and its compute buffers fit in effective memory: mmap is the "
                   "cheapest path, and its clean file pages are their own reserve";
        return d;
    }

    // Rule 3: stream. Everything but the experts stays resident; the cache takes the rest.
    // The comparison is written as a subtraction so a hostile stream_resident cannot wrap
    // past the budget into a bogus cache.
    if (f.stream_resident >= d.effective_bytes ||
        d.headroom_bytes >= d.effective_bytes - f.stream_resident) {
        d.path = RuntimePath::Stream;
        d.reason = "the resident set and the headroom leave no room for an expert cache";
        return d;
    }
    const uint64_t base = f.stream_resident + d.headroom_bytes; // no overflow: checked above
    const uint64_t room = d.effective_bytes - base;
    if (room < f.token_cycle) {
        d.path = RuntimePath::Stream;
        d.reason = "the room left is under one token's working set: a cache would thrash, so none";
        return d;
    }
    d.path = RuntimePath::StreamWithCache;
    d.cache_bytes = std::min(room, f.expert_bytes);
    d.reason = "the model does not fit: stream the experts, keep what the rest of memory can hold";
    return d;
}

} // namespace bmoe
