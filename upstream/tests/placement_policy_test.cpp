// choose_runtime_path (core/src/plan/placement_policy.h): the runtime-path and cache-budget
// rules against synthetic machines. Pure policy, no model, no OS.
#include "placement_policy.h"

#include <cstdio>
#include <limits>
#include <string>

using namespace bmoe;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

static constexpr uint64_t GiB = 1ull << 30;
static constexpr uint64_t MiB = 1ull << 20;

int main() {
    // 1. A small model on a big machine: mmap.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 2 * GiB;
        f.stream_resident = 1 * GiB;
        f.expert_bytes = 1 * GiB;
        f.token_cycle = 100 * MiB;
        f.mem_available = 32 * GiB;
        f.mem_total = 64 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Mmap, "small model, big machine -> mmap");
    }
    // 2. The model nearly fills memory: the headroom decides against mmap.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 14 * GiB;
        f.stream_resident = 3 * GiB;
        f.expert_bytes = 11 * GiB;
        f.token_cycle = 600 * MiB;
        f.mem_available = 15 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::StreamWithCache, "model at the memory edge -> stream+cache");
        check(d.cache_bytes <= 15 * GiB - 3 * GiB - d.headroom_bytes, "cache never eats the headroom");
    }
    // 3. The model is far larger than memory: stream, cache down to what is left.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 80 * GiB;
        f.stream_resident = 4 * GiB;
        f.expert_bytes = 76 * GiB;
        f.token_cycle = 800 * MiB;
        f.mem_available = 12 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::StreamWithCache, "huge model -> stream+cache");
        check(d.cache_bytes == 12 * GiB - 4 * GiB - d.headroom_bytes, "cache is exactly the leftover");
    }
    // 4. Another process holds the memory.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 9 * GiB;
        f.stream_resident = 2 * GiB;
        f.expert_bytes = 7 * GiB;
        f.token_cycle = 800 * MiB;
        f.mem_available = 4 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Stream, "no room for a cache -> stream without one");
    }
    // 5. Room below one token cycle: still no cache (it would thrash).
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 9 * GiB;
        f.stream_resident = 2 * GiB;
        f.expert_bytes = 7 * GiB;
        f.token_cycle = 2 * GiB;
        f.mem_available = 5 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Stream, "room under the token cycle -> no cache");
    }
    // 6. MemAvailable above four fifths of RAM is capped.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 13 * GiB;
        f.stream_resident = 2 * GiB;
        f.expert_bytes = 11 * GiB;
        f.token_cycle = 500 * MiB;
        f.mem_available = 15 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.effective_bytes == 16 * GiB / 5 * 4, "effective memory capped at four fifths");
        check(d.path != RuntimePath::Mmap, "13 GiB at 12.8 GiB effective: no mmap");
    }
    // 7. Memory readings unavailable: nothing is invented, mmap needs headroom only.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 1 * GiB;
        f.stream_resident = 512 * MiB;
        f.expert_bytes = 512 * MiB;
        f.token_cycle = 64 * MiB;
        f.mem_available = 0;
        f.mem_total = 0;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Stream, "no memory reading -> not mmap");
        check(d.effective_bytes == 0, "no reading is reported as 0, not guessed");
    }
    // 8. Dense model: mmap, whatever the memory.
    {
        PlacementFacts f;
        f.moe = false;
        f.mmap_bytes = 50 * GiB;
        f.mem_available = 1 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Mmap, "dense model -> mmap");
    }
    // 9. Exactly at the boundary: mmap is kept (<=).
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 10 * GiB;
        f.stream_resident = 3 * GiB;
        f.expert_bytes = 7 * GiB;
        f.token_cycle = 300 * MiB;
        f.mem_total = 16 * GiB;
        f.mem_available = 12 * GiB;
        // headroom = 1.6 GiB -> 10 + 1.6 = 11.6 <= 12.8 -> mmap
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Mmap, "boundary fits -> mmap");
    }
    // 10. A pinning refusal changes nothing here: the policy never assumes mlock.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 13 * GiB;
        f.stream_resident = 2 * GiB;
        f.expert_bytes = 11 * GiB;
        f.token_cycle = 400 * MiB;
        f.mem_available = 12 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::StreamWithCache && d.cache_bytes > 0,
              "cache decided without any assumption about pinning");
    }
    // 11. A MEASURED headroom is trusted over the four-fifths anchor.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 13 * GiB;
        f.stream_resident = 3 * GiB;
        f.expert_bytes = 10 * GiB;
        f.token_cycle = 500 * MiB;
        f.mem_available = 15 * GiB;
        f.mem_total = 16 * GiB;
        f.avail_measured = true;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.effective_bytes == 15 * GiB, "a measured figure is not capped");
        check(d.path == RuntimePath::Mmap, "13 GiB + headroom fits in a measured 15 GiB");
    }

    // 12. Small model with KV/context/compute inside mmap_bytes: still mmap.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 3 * GiB; // weights + KV + compute (placement_policy.h:14-17)
        f.stream_resident = 2 * GiB;
        f.expert_bytes = 1 * GiB;
        f.token_cycle = 64 * MiB;
        f.mem_available = 16 * GiB;
        f.mem_total = 16 * GiB;
        check(choose_runtime_path(f).path == RuntimePath::Mmap, "small model + KV fits -> mmap");
    }
    // 13. Resident set and headroom leave no room: plain stream, no cache.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 80 * GiB;
        f.stream_resident = 12 * GiB; // 12 + 1.6 > 12.8 effective
        f.expert_bytes = 76 * GiB;
        f.token_cycle = 64 * MiB;
        f.mem_available = 16 * GiB;
        f.mem_total = 16 * GiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Stream && d.cache_bytes == 0, "resident set alone fills the budget -> stream");
    }
    // 14. The weights alone fit, but weights + KV + overhead (all inside mmap_bytes) do not.
    {
        PlacementFacts f;
        f.moe = true;
        f.stream_resident = 4 * GiB;
        f.expert_bytes = 8 * GiB;
        f.token_cycle = 500 * MiB;
        f.mem_available = 13 * GiB; // effective 12.8
        f.mem_total = 16 * GiB;
        f.mmap_bytes = 10 * GiB;
        check(choose_runtime_path(f).path == RuntimePath::Mmap, "weights alone fit");
        f.mmap_bytes = 13 * GiB; // + KV/overhead pushes it over 12.8
        check(choose_runtime_path(f).path != RuntimePath::Mmap, "weights + KV + overhead -> stream");
    }
    // 15. Boundary: exactly at effective memory keeps mmap, one byte over does not.
    {
        PlacementFacts f;
        f.moe = true;
        f.stream_resident = 3 * GiB;
        f.expert_bytes = 7 * GiB;
        f.token_cycle = 300 * MiB;
        f.mem_available = 12 * GiB;
        f.mem_total = 16 * GiB;
        f.mmap_bytes = 12 * GiB; // effective is 12 GiB (under the 4/5 cap of 12.8)
        check(choose_runtime_path(f).path == RuntimePath::Mmap, "exactly at the boundary -> mmap");
        f.mmap_bytes = 12 * GiB + 1;
        check(choose_runtime_path(f).path != RuntimePath::Mmap, "one byte over -> stream");
    }
    // 16. Missing readings stay conservative; nothing is invented.
    {
        PlacementFacts f;
        f.moe = true;
        f.mmap_bytes = 1 * GiB;
        f.stream_resident = 512 * MiB;
        f.expert_bytes = 512 * MiB;
        f.token_cycle = 64 * MiB;
        f.mem_available = 0;
        f.mem_total = 16 * GiB; // total known, available missing
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Stream && d.effective_bytes == 0, "missing available -> stream, effective 0");
    }
    // 17. Size arithmetic cannot wrap: a huge model never becomes mmap, a huge resident set
    //     never becomes a cache.
    {
        PlacementFacts f;
        f.moe = true;
        f.expert_bytes = 1 * GiB;
        f.stream_resident = 1 * GiB;
        f.token_cycle = 64 * MiB;
        f.mem_available = 12 * GiB;
        f.mem_total = 16 * GiB;
        f.mmap_bytes = std::numeric_limits<uint64_t>::max() - 512 * MiB;
        check(choose_runtime_path(f).path != RuntimePath::Mmap, "a huge model never wraps into mmap");
        f = {};
        f.moe = true;
        f.mmap_bytes = 80 * GiB;
        f.expert_bytes = 76 * GiB;
        f.token_cycle = 64 * MiB;
        f.mem_available = 12 * GiB;
        f.mem_total = 16 * GiB;
        f.stream_resident = std::numeric_limits<uint64_t>::max() - 512 * MiB;
        const PlacementDecision d = choose_runtime_path(f);
        check(d.path == RuntimePath::Stream && d.cache_bytes == 0, "a huge resident set never wraps into a cache");
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
