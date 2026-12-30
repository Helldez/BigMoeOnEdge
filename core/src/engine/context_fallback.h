#pragma once

// What a context is asked for again when llama.cpp refuses to make it.
//
// Three things can stop a context from opening, and none can be told from the others before
// asking: a device expert cache that leaves the context's own buffers no room, a quantized V cache
// on a backend without flash attention, and a graph too wide for the memory left. Each has its own
// remedy, and a remedy is paid for: a smaller cache holds fewer experts for the whole session.
//
// So each remedy is first tried ALONE, with the cache as planned. They used to be tried in order
// with everything kept from the one before: where the V cache was the reason, the cache had already
// been cut to one token cycle by the time the V cache was asked about, the context opened like
// that, and the session went on reporting the size it had planned. A planned 15 GB cache could end
// at a few hundred MiB for a reason that had nothing to do with memory.
//
// Pure policy: the session supplies the attempt (a context creation) and reads back what opened.

#include <cstddef>
#include <cstdint>
#include <functional>

namespace bmoe::detail {

struct ContextAsk {
    size_t cache_bytes = 0;   // the device expert cache, 0 where none is armed
    bool v_quantized = false; // the V cache's type is a quantized one
    uint32_t width = 0;       // tokens per pass (n_ubatch)

    bool operator==(const ContextAsk & o) const {
        return cache_bytes == o.cache_bytes && v_quantized == o.v_quantized && width == o.width;
    }
};

struct ContextFloors {
    size_t cache_bytes = 0; // one token cycle: under it a cache returns no hits (0: no floor known)
    uint32_t width = 0;     // llama.cpp's own physical batch, or the most tokens one image takes
};

// Why an ask differs from the one before it, for the session's log.
enum class ContextRetry { SmallerCache, UnquantizedV, NarrowerGraph, FreedHost };

// Which memory refused an ask, as far as the session can tell: llama.cpp says only that the context
// did not open. Device is the answer wherever the session cannot tell, and it is the one the order
// below was built for: a host refusal is only ever said where the system refuses an allocation it
// cannot back (a commit limit) and the device had the room the ask needed.
enum class ContextRefusal { Device, Host };

struct ContextOpened {
    bool ok = false;
    ContextAsk ask; // what the context opened with, where ok
    int attempts = 0;
};

// Asks `open` for a context with `first`, then with each remedy until one opens. `retry` is told
// of every ask after the first, before it is made. `open` may be asked again after it has
// succeeded (the climb below), so it lets go of the context it made before making another; the ask
// returned is always the last one it opened.
//   1. the cache alone, a quarter less at a time down to its floor;
//   2. the V cache alone, unquantized;
//   3. the graph, half as wide at a time down to its floor, each width with the V cache as planned
//      and then unquantized.
// Steps 2 and 3 ask with the cache as planned first. Where that is refused they ask once with the
// smallest cache of step 1, and where that opens the cache was in the way as well: it climbs back
// to the largest size that opens beside the remedy.
//
// Where `refused_by` says the HOST refused the first ask, a smaller device cache frees nothing the
// ask was short of, and on a machine out of host memory it was 40 asks down to a 1 MiB cache that
// opened at the edge and crashed on the first request (#759). So before those steps:
//   0. `free_host` lets go of what the session holds on the host and can serve without (the
//      experts' host copy), and the ask is made again as planned;
//   0'. the graph, half as wide at a time, with the cache as planned (a graph's host buffers grow
//      with its width), for as long as the host is what refuses.
// What still does not open goes on to steps 1-3 as before: a guess that the host refused costs
// asks, never a context that would otherwise have opened.
ContextOpened open_with_fallbacks(
    const ContextAsk & first,
    const ContextFloors & floors,
    const std::function<bool(const ContextAsk &)> & open,
    const std::function<void(const ContextAsk & from, const ContextAsk & to, ContextRetry why)> & retry = nullptr,
    const std::function<ContextRefusal()> & refused_by = nullptr,
    const std::function<bool()> & free_host = nullptr);

} // namespace bmoe::detail
