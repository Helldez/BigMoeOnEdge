// The order a refused context is asked for again (context_fallback.h), against machines that refuse
// for one reason or for two. What is checked is what the context opens WITH: a remedy for one
// reason must not cost the session the device cache that another reason never touched.

#include "../core/src/engine/context_fallback.h"

#include <cstdio>
#include <functional>
#include <string>

using namespace bmoe::detail;

namespace {

int failures = 0;

void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

constexpr size_t MiB = size_t(1) << 20;

// A machine: the most device memory a cache and a graph may take together, and whether its backend
// opens a quantized V cache at all.
struct Machine {
    size_t device_bytes = 0;
    size_t bytes_per_width = 0; // the graph's buffers, per token of width
    bool quantized_v = true;
    bool opens(const ContextAsk & a) const {
        if (a.v_quantized && !quantized_v) return false;
        return a.cache_bytes + (size_t) a.width * bytes_per_width <= device_bytes;
    }
};

ContextOpened run(const Machine & m, const ContextAsk & first, const ContextFloors & floors) {
    return open_with_fallbacks(first, floors, [&](const ContextAsk & a) { return m.opens(a); });
}

} // namespace

int main() {
    const ContextAsk planned{15000 * MiB, true, 2048};
    const ContextFloors floors{600 * MiB, 512};
    const size_t per_width = MiB; // 2048 wide: 2 GiB of buffers

    // Nothing in the way: one ask, nothing changed.
    {
        const ContextOpened o = run({20000 * MiB, per_width, true}, planned, floors);
        check(o.ok && o.attempts == 1 && o.ask == planned, "a context that opens is asked for once, as planned");
    }
    // The cache alone: it shrinks until it fits, and nothing else moves.
    {
        const ContextOpened o = run({12000 * MiB, per_width, true}, planned, floors);
        check(o.ok && o.ask.v_quantized && o.ask.width == 2048 && o.ask.cache_bytes < planned.cache_bytes &&
                  o.ask.cache_bytes + 2048 * per_width <= 12000 * MiB && o.ask.cache_bytes >= 7000 * MiB,
              "cache too large: it gives up quarters until it fits, and V and the width stand (" +
                  std::to_string(o.ask.cache_bytes / MiB) + " MiB)");
        check(o.ask.cache_bytes % MiB == 0, "cache too large: what opens is whole MiB, as the session records it");
    }
    // The V cache alone, on a backend without flash attention. This is the case that used to end
    // with the cache at its floor: the cache was shrunk first and never given back.
    {
        const ContextOpened o = run({20000 * MiB, per_width, false}, planned, floors);
        check(o.ok && !o.ask.v_quantized && o.ask.cache_bytes == planned.cache_bytes && o.ask.width == 2048,
              "V refused: V goes to f16 and the device cache stays as planned (" +
                  std::to_string(o.ask.cache_bytes / MiB) + " MiB)");
    }
    // The graph alone, with no cache armed: it halves to the first width that fits, V as planned.
    {
        const ContextAsk no_cache{0, true, 4096};
        const ContextOpened o = run({1500 * MiB, per_width, true}, no_cache, floors);
        check(o.ok && o.ask.width == 1024 && o.ask.v_quantized && o.ask.cache_bytes == 0,
              "graph too wide, no cache: the first width that fits, and V stays as planned (" +
                  std::to_string(o.ask.width) + ")");
    }
    // Two reasons at once: V refused and the cache too large. The cache ends where it would have
    // with V never in the way, not at its floor, and the context that is open is the last one asked.
    {
        const Machine both{12000 * MiB, per_width, false};
        const ContextOpened alone = run({12000 * MiB, per_width, true}, planned, floors);
        ContextAsk last_opened;
        int open_now = 0;
        const ContextOpened o = open_with_fallbacks(planned, floors, [&](const ContextAsk & a) {
            open_now = 0; // the session frees the one before
            if (!both.opens(a)) return false;
            last_opened = a;
            open_now = 1;
            return true;
        });
        check(o.ok && !o.ask.v_quantized && o.ask.width == 2048 && o.ask.cache_bytes == alone.ask.cache_bytes,
              "V refused and cache too large: V at f16 and the largest cache that fits (" +
                  std::to_string(o.ask.cache_bytes / MiB) + " MiB)");
        check(open_now == 1 && last_opened == o.ask, "V refused and cache too large: what is returned is what is open");
    }
    // The graph and the cache: the first width a cache fits beside, and the largest cache there.
    {
        const ContextOpened o = run({1200 * MiB, per_width, true}, planned, floors);
        check(o.ok && o.ask.v_quantized && o.ask.width == 512 && o.ask.cache_bytes >= floors.cache_bytes &&
                  o.ask.cache_bytes + 512 * per_width <= 1200 * MiB,
              "graph too wide and cache too large: the first width a cache fits beside (" +
                  std::to_string(o.ask.width) + " wide, " + std::to_string(o.ask.cache_bytes / MiB) + " MiB)");
    }
    // The cache is never asked for under its floor, and a machine nothing fits on is a failure.
    {
        size_t least = planned.cache_bytes;
        uint32_t narrowest = planned.width;
        const ContextOpened o = open_with_fallbacks(planned, floors, [&](const ContextAsk & a) {
            least = a.cache_bytes < least ? a.cache_bytes : least;
            narrowest = a.width < narrowest ? a.width : narrowest;
            return false;
        });
        check(!o.ok, "nothing opens: reported as a failure");
        check(least >= floors.cache_bytes && narrowest >= floors.width,
              "nothing opens: never asked under one token cycle (" + std::to_string(least / MiB) +
                  " MiB) or under the narrowest graph (" + std::to_string(narrowest) + ")");
        check(o.attempts < 40, "nothing opens: a bounded number of asks (" + std::to_string(o.attempts) + ")");
    }
    // Every ask after the first is announced, with what it changes.
    {
        int said = 0, cache = 0, v = 0, graph = 0;
        const ContextOpened o = open_with_fallbacks(
            planned, floors, [](const ContextAsk &) { return false; },
            [&](const ContextAsk &, const ContextAsk &, ContextRetry why) {
                ++said;
                cache += why == ContextRetry::SmallerCache;
                v += why == ContextRetry::UnquantizedV;
                graph += why == ContextRetry::NarrowerGraph;
            });
        check(said == o.attempts - 1 && cache > 0 && v == 2 && graph == 8,
              "every retry is announced: " + std::to_string(cache) + " cache, " + std::to_string(v) + " V, " +
                  std::to_string(graph) + " graph");
    }

    // A machine short of HOST memory (#759): the device has the room, the host does not, and a copy
    // of the experts the session can let go of stands in the way. The device cache must not pay.
    struct HostMachine {
        size_t device_bytes = 0;
        size_t host_bytes = 0;         // what the host can still back
        size_t host_per_width = 0;     // the graph's host buffers, per token of width
        size_t copy_bytes = 0;         // the session's copy, while it holds it
        size_t device_per_width = MiB; // the graph's device buffers, per token of width
        bool host_short = false;       // the last refusal was the host's
        bool opens(const ContextAsk & a) {
            const bool device_ok = a.cache_bytes + (size_t) a.width * device_per_width <= device_bytes;
            const bool host_ok = copy_bytes + (size_t) a.width * host_per_width <= host_bytes;
            host_short = device_ok && !host_ok;
            return device_ok && host_ok;
        }
    };
    const auto run_host = [&](HostMachine & m, bool can_free, int * freed = nullptr) {
        return open_with_fallbacks(
            planned, floors, [&](const ContextAsk & a) { return m.opens(a); }, nullptr,
            [&] { return m.host_short ? ContextRefusal::Host : ContextRefusal::Device; },
            can_free ? std::function<bool()>([&] {
                if (freed) ++*freed;
                const bool had = m.copy_bytes > 0;
                m.copy_bytes = 0;
                return had;
            })
                     : std::function<bool()>());
    };
    // The copy is what is in the way: it goes, and the context opens as planned.
    {
        HostMachine m{20000 * MiB, 4000 * MiB, MiB, 9000 * MiB};
        int freed = 0;
        const ContextOpened o = run_host(m, true, &freed);
        check(o.ok && o.ask == planned && o.attempts == 2 && freed == 1,
              "host short of the copy: the copy goes and the context opens as planned (" + std::to_string(o.attempts) +
                  " asks)");
    }
    // Nothing to let go of: the graph narrows with the cache as planned.
    {
        HostMachine m{20000 * MiB, 1200 * MiB, MiB, 0};
        const ContextOpened o = run_host(m, false);
        check(o.ok && o.ask.cache_bytes == planned.cache_bytes && o.ask.width == 1024 && o.ask.v_quantized,
              "host short of graph buffers: the graph narrows and the cache stays as planned (" +
                  std::to_string(o.ask.width) + " wide, " + std::to_string(o.ask.cache_bytes / MiB) + " MiB)");
    }
    // A refusal said to be the host's that nothing on the host fixes goes on as before: the device
    // remedies still find what opens.
    {
        size_t asks = 0;
        bool first_ask = true;
        const ContextOpened o = open_with_fallbacks(
            planned, floors,
            [&](const ContextAsk & a) {
                ++asks;
                return a.cache_bytes + (size_t) a.width * per_width <= 12000 * MiB;
            },
            nullptr,
            [&] {
                const bool h = first_ask;
                first_ask = false;
                return h ? ContextRefusal::Host : ContextRefusal::Device;
            },
            [] { return false; });
        check(o.ok && o.ask.width == 2048 && o.ask.cache_bytes + 2048 * per_width <= 12000 * MiB &&
                  o.ask.cache_bytes >= 7000 * MiB,
              "a host guess that was wrong: the cache ladder still finds the size that opens (" +
                  std::to_string(o.ask.cache_bytes / MiB) + " MiB, " + std::to_string(asks) + " asks)");
    }
    // Without a host answer the order is exactly the one before: same asks, same result.
    {
        const Machine m{1200 * MiB, per_width, true};
        int a1 = 0, a2 = 0;
        const ContextOpened o1 = open_with_fallbacks(planned, floors, [&](const ContextAsk & a) {
            ++a1;
            return m.opens(a);
        });
        const ContextOpened o2 = open_with_fallbacks(
            planned, floors,
            [&](const ContextAsk & a) {
                ++a2;
                return m.opens(a);
            },
            nullptr, [] { return ContextRefusal::Device; }, [] { return true; });
        check(o1.ok && o2.ok && o1.ask == o2.ask && a1 == a2,
              "device refusals: the same asks as without a refusal answer (" + std::to_string(a1) + ")");
    }
    return failures ? 1 : 0;
}
