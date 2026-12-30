// The expert cache's bookkeeping: its budget (set, lent, braked), the LRU and decayed-frequency
// orders, eviction, page commits and pins, the discardable offers, and the residency queries.
#include "expert_stream_source.h"
#include "bmoe/log.h"

#include "row_stream.h"
#include "../util/clock.h"
#include "../util/units.h"

#include "ggml-backend.h"
#include "ggml.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace bmoe {

// The least a refused pin shrinks the cache by, as a fraction of the cache (1/64): under that the
// next load's commits run straight into the same refusal.
constexpr size_t k_pin_slack_divisor = 64;

namespace {
// The pages a resident slice is committed over: its own, rounded out, and through the slack after
// it, because a kernel may read past its last block, and where the platform faults on a reserved
// page that was never committed (Windows) that read must land on one that was.
void slice_pages(const char * dst, uint64_t slice, size_t page, uintptr_t & a0, uintptr_t & a1) {
    a0 = (uintptr_t) dst & ~(uintptr_t) (page - 1);
    a1 = ((uintptr_t) dst + slice + pio::tensor_tail_slack() + page - 1) & ~(uintptr_t) (page - 1);
}
} // namespace

// Explicit budget change from outside a decode (an app's memory-pressure callback, or the shrink
// gate): the owner's new budget. The brake and a prefill's loan move the live budget below it
// (brake_cache_budget, lend_cache) without replacing it.
void ExpertStreamSource::set_cache_budget(size_t bytes) {
    if (cache_max_ == 0) return; // initialised off (shared-slot mode); the LRU buffers do not exist
    if (bytes > cache_max_) {
        // Growing evicts nothing, so it needs no quiesce — and must not do one: cancelling the
        // speculative reads in flight on every grow would quietly defeat --prefetch.
        cache_max_ = std::min(bytes, total_expert_bytes_);
        follow_.reset(cache_max_, pin_floor_, offer_window_);
        ++cache_resizes_;
        return;
    }
    if (bytes == cache_max_) return;
    quiesce_spec(); // cancel/drain spec reads so no worker is mid-write to an evicted page
    // Keep the budget strictly positive. The shared-slot buffers were never allocated (LRU mode was
    // chosen at init), and load_layer branches on cache_max_ == 0 to pick shared-slot vs LRU — so a
    // runtime zero would route into buffers that do not exist. This shrinks toward, never to, zero.
    cache_max_ = std::max<size_t>(1, bytes);
    follow_.reset(cache_max_, pin_floor_, offer_window_); // an owner's explicit resize is the new ceiling
    ++cache_resizes_;
    // No cstamp guard: with no decode in flight, nothing is staged for the current generation, so
    // every resident entry (coldest first) is a valid eviction target.
    evict_to_budget(/*spare_current=*/false);
}

// The live budget to `bytes`, the ceiling untouched: what brake_cache_budget and a loan move.
void ExpertStreamSource::move_budget(size_t bytes) {
    bytes = std::max<size_t>(1, std::min(bytes, total_expert_bytes_));
    if (bytes == cache_max_) return;
    const bool shrink = bytes < cache_max_;
    if (shrink) quiesce_spec(); // as set_cache_budget: no worker mid-write to an evicted page
    cache_max_ = bytes;
    ++cache_resizes_;
    if (shrink) evict_to_budget(/*spare_current=*/false);
}

void ExpertStreamSource::brake_cache_budget(size_t bytes) {
    if (cache_max_ == 0) return;
    // dt:tok.budget
    if (!disc_.enabled()) return set_cache_budget(bytes);
    disc_.pressure();
    follow_.braked(bytes, cgen_);
    move_budget(follow_.current());
}

void ExpertStreamSource::lend_cache(size_t bytes) {
    if (cache_max_ == 0 || bytes == 0) return;
    if (!disc_.enabled()) {
        if (lent_from_ == 0) lent_from_ = cache_max_;
        return set_cache_budget(cache_max_ > bytes ? cache_max_ - bytes : 1);
    }
    follow_.lend(bytes);
    move_budget(follow_.current());
}

void ExpertStreamSource::return_cache() {
    if (cache_max_ == 0) return;
    if (!disc_.enabled()) {
        if (lent_from_ > 0) set_cache_budget(lent_from_);
        lent_from_ = 0;
        return;
    }
    follow_.end_loan();
    move_budget(follow_.current());
}

double ExpertStreamSource::cache_lost_frac(int n) {
    if (cache_max_ == 0 || chead_ == -1 || n <= 0) return -1.0;
    // Spread over the whole list, hot to cold: what a system takes first is the cold end, and a
    // sample of only the hot end would answer "nothing yet" until the damage reached the head.
    size_t entries = 0;
    for (int32_t id = chead_; id != -1; id = cnext_[id])
        ++entries;
    const size_t stride = std::max<size_t>(1, entries / (size_t) n);
    size_t sampled = 0, resident = 0, i = 0;
    for (int32_t id = chead_; id != -1; id = cnext_[id], ++i) {
        // An offered entry the kernel dropped is the discardable cache doing its job - a later miss
        // reads it again, nothing was written - not the reclaim this sensor watches for, which is
        // the system taking pages the cache still counts on (and paying a write for them).
        if (i % stride != 0 || !cvalid_[id] || disc_.offered(id)) continue;
        const int il = id / n_expert_, e = id % n_expert_;
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            const uint64_t slice = layers_[il].proj[p].nb2;
            if (slice < 2 * page_) continue; // no page of its own to ask about
            // A page wholly inside the slice: the boundary pages are shared with the neighbours.
            const uintptr_t s = (uintptr_t) lbuf_[p][il] + (uint64_t) e * slice;
            const uintptr_t pg = (s + page_ - 1) & ~(uintptr_t) (page_ - 1);
            pio::vm_resident_sample((void *) pg, page_, &sampled, &resident);
            break; // one page per entry: the entry was written whole, so it is lost whole or not at all
        }
    }
    if (sampled == 0) return -1.0;
    return 1.0 - (double) resident / (double) sampled;
}

size_t ExpertStreamSource::worst_cycle_bytes(int top_k) const {
    // entry_bytes prices a layer's experts uniformly (one entry = every projection of one expert
    // of that layer), so the worst token demands top_k entries from every bound layer. Clamped
    // at n_expert_: a top_k wider than the bank asks for entries that do not exist.
    if (top_k <= 0) return 0;
    size_t cycle = 0;
    for (int il = 0; il < (int) layers_.size(); ++il)
        if (layers_[il].bound) cycle += entry_bytes(il) * (size_t) std::min(top_k, n_expert_);
    return cycle;
}

// ── LRU plumbing ────────────────────────────────────────────────────────────────────
void ExpertStreamSource::lru_unlink(int32_t id) {
    int32_t pv = cprev_[id], nx = cnext_[id];
    if (pv != -1)
        cnext_[pv] = nx;
    else
        chead_ = nx;
    if (nx != -1)
        cprev_[nx] = pv;
    else
        ctail_ = pv;
    cprev_[id] = cnext_[id] = -1;
}
void ExpertStreamSource::lru_push_front(int32_t id) {
    cprev_[id] = -1;
    cnext_[id] = chead_;
    if (chead_ != -1)
        cprev_[chead_] = id;
    else
        ctail_ = id;
    chead_ = id;
}
// Insert at the LRU (cold) end. Speculative entries enter here so a wrong prediction is the first
// thing evicted and can never displace a demanded expert; a real lookup promotes it to the front.
void ExpertStreamSource::lru_push_back(int32_t id) {
    cnext_[id] = -1;
    cprev_[id] = ctail_;
    if (ctail_ != -1)
        cnext_[ctail_] = id;
    else
        chead_ = id;
    ctail_ = id;
}
size_t ExpertStreamSource::entry_bytes(int il) const {
    const LayerExperts & L = layers_[il];
    size_t bytes = 0;
    for (int p = 0; p < ExpertLayout::max_slots; ++p)
        bytes += (size_t) L.proj[p].nb2; // absent slots contribute 0
    return bytes;
}
// Release the physical pages of an entry's slices that no other entry still needs. A slice is
// committed over its own pages and through the slack after it (slice_pages), so the pages at a
// slice boundary belong to two entries: the one that ends there, whose kernels may read past the
// end into them, and the one that starts there. They are released with the last of the two to go.
// Releasing only the pages between the two boundaries, as this once did, left the head page of
// every slice whose left neighbour had ever been resident committed until the buffer was freed:
// one page per expert and projection, outside the ledger `cresident_` keeps. Shared by eviction
// and by discarding an incomplete spec entry; eval thread only, like every LRU mutation.
void ExpertStreamSource::release_entry_pages(int32_t id) {
    disc_.forget(id); // the spans are remapped below; whatever was offered there is gone
    const int il = id / n_expert_, e = id % n_expert_;
    // A neighbour's pages must stay while it is resident or while a speculative read of it is in
    // flight; the workers that finish those reads write the counters under io_mtx_, and only this
    // thread ever raises one, so a value read here can only fall afterwards, which is safe.
    bool left = false, right = false;
    {
        std::lock_guard<std::mutex> lk(io_mtx_);
        const auto live = [&](int x) {
            if (x < 0 || x >= n_expert_) return false;
            const int32_t xid = il * n_expert_ + x;
            return cvalid_[xid] != 0 || spec_remaining_[xid] != 0;
        };
        left = live(e - 1);
        right = live(e + 1);
    }
    for (int p = 0; p < ExpertLayout::max_slots; ++p) {
        const uint64_t slice = layers_[il].proj[p].nb2;
        if (slice == 0) continue; // absent slot in a fused layout
        char * s = (char *) lbuf_[p][il] + (uint64_t) e * slice;
        // head: the pages the left neighbour's slack reaches into; body: ours alone; tail: the
        // pages our slack reaches into, which are the right neighbour's head.
        const uintptr_t head0 = (uintptr_t) s & ~(uintptr_t) (page_ - 1);
        const uintptr_t body0 = ((uintptr_t) s + pio::tensor_tail_slack() + page_ - 1) & ~(uintptr_t) (page_ - 1);
        const uintptr_t body1 = ((uintptr_t) s + slice) & ~(uintptr_t) (page_ - 1);
        const uintptr_t tail1 =
            ((uintptr_t) s + slice + pio::tensor_tail_slack() + page_ - 1) & ~(uintptr_t) (page_ - 1);
        const uintptr_t a0 = left ? body0 : head0;
        const uintptr_t a1 = right ? body1 : tail1;
        if (a1 > a0) pio::vm_evict((void *) a0, (size_t) (a1 - a0));
    }
}
const void * ExpertStreamSource::resident_slice(int il, int e, int p, uint64_t & bytes) const {
    bytes = 0;
    if (cache_max_ == 0 || il < 0 || il >= n_layer_ || e < 0 || e >= n_expert_ || p < 0 ||
        p >= ExpertLayout::max_slots || !layers_[il].bound)
        return nullptr;
    const int32_t id = il * n_expert_ + e;
    if ((size_t) id >= cvalid_.size() || !cvalid_[id] || !lbuf_[p][il]) return nullptr;
    // An entry offered to the kernel (cache_discard) may already be gone, and only the eval thread
    // may take one back: for a reader on another thread it is not resident, and a flash read serves.
    if (disc_.offered(id)) return nullptr;
    bytes = layers_[il].proj[p].nb2;
    if (bytes == 0) return nullptr;
    return (const char *) lbuf_[p][il] + (uint64_t) e * bytes;
}

void ExpertStreamSource::evict_tail() {
    evict_entry(ctail_);
}

void ExpertStreamSource::freq_touch(int32_t id) {
    if (freq_half_life_ > 0) cfreq_[id] += freq_weight_;
}

void ExpertStreamSource::freq_pass_check(int il) {
    if (freq_half_life_ <= 0) return;
    if (il <= freq_last_il_) {
        freq_weight_ *= freq_growth_;
        // Rescale long before a double could overflow: every score and the weight by one factor,
        // which leaves the order (all eviction reads) unchanged.
        if (freq_weight_ > 1e200) {
            const double s = 1.0 / freq_weight_;
            for (double & f : cfreq_)
                f *= s;
            freq_weight_ = 1.0;
        }
    }
    freq_last_il_ = il;
}

void ExpertStreamSource::evict_to_budget(bool spare_current) {
    if (cresident_ <= cache_max_) return;
    // dt:tok.evict
    if (freq_half_life_ <= 0) {
        // LRU: the staged entries sit at the hot end, so the first spared tail ends the sweep.
        if (!(spare_current && cold_batch_)) {
            while (cresident_ > cache_max_ && ctail_ != -1 && !(spare_current && cstamp_[ctail_] == cgen_))
                evict_tail();
            return;
        }
        // A cold batch put its own misses at the tail: step over them (its matmul needs them) to
        // the older entries behind, and stop at the batch's hot block like the plain sweep does.
        for (int32_t id = ctail_; id != -1 && cresident_ > cache_max_;) {
            const int32_t prev = cprev_[id];
            if (cstamp_[id] != cgen_)
                evict_entry(id);
            else if (cold_gen_[id] != cgen_)
                break;
            id = prev;
        }
        return;
    }
    // Decayed frequency: the lowest scores go first. A tie (entries not used since a rescale took
    // their scores to zero, a prefetched entry not yet hit) falls back to LRU order through the
    // rank. Only as many as the overshoot can need are ordered.
    std::vector<EvictCand> & cand = evict_cand_;
    cand.clear();
    int32_t rank = 0;
    for (int32_t id = ctail_; id != -1; id = cprev_[id], ++rank)
        if (!(spare_current && cstamp_[id] == cgen_)) cand.push_back({cfreq_[id], rank, id});
    if (cand.empty()) return;
    const auto colder = [](const EvictCand & a, const EvictCand & b) {
        return a.score < b.score || (a.score == b.score && a.rank < b.rank);
    };
    const size_t over = cresident_ - cache_max_;
    const size_t need = std::min(cand.size(), over / std::max<size_t>(1, min_entry_bytes_) + 1);
    std::partial_sort(cand.begin(), cand.begin() + (ptrdiff_t) need, cand.end(), colder);
    for (size_t i = 0; i < cand.size() && cresident_ > cache_max_; ++i) {
        if (i == need) // the estimate fell short (entries of unequal size): order the rest too
            std::sort(cand.begin() + (ptrdiff_t) i, cand.end(), colder);
        evict_entry(cand[i].id);
    }
}

void ExpertStreamSource::evict_entry(int32_t id) {
    ++evictions_;
    ever_evicted_[id] = 1; // the next read of this entry is the cache paying twice
    release_entry_pages(id);
    cvalid_[id] = 0;
    cspec_[id] = 0;
    cresident_ -= entry_bytes(id / n_expert_);
    lru_unlink(id);
}

// ── route-trace support: describe what a routing costs, without changing it ─────────
// Move already-resident predicted entries to the MRU end so eviction takes something else first.
// Deliberately NOT a cache hit: chits_ counts lookups the routing actually served, and a
// prediction is not a routing — inflating the hit rate from here would corrupt the one metric
// every cache decision in this project is argued from. Eval-thread only (LRU mutation).
void ExpertStreamSource::retain(int il, const int32_t * ids, int n_ids) {
    if (!active_ || cache_max_ == 0 || il < 0 || il >= n_layer_ || !layers_[il].bound || !ids) return;
    for (int i = 0; i < n_ids; ++i) {
        const int e = ids[i];
        if (e < 0 || e >= n_expert_) continue;
        const int32_t id = il * n_expert_ + e;
        if (!cvalid_[id]) continue; // absent: keeping it is prefetch's job, not retention's
        lru_unlink(id);
        lru_push_front(id);
        freq_touch(id);
    }
}

void ExpertStreamSource::query_residency(int il, const int32_t * ids, int n_ids, uint8_t * out) const {
    for (int i = 0; i < n_ids; ++i)
        out[i] = 0;
    if (!active_ || il < 0 || il >= n_layer_ || !layers_[il].bound || !ids) return;
    if (cache_max_ == 0) return; // shared-slot mode: nothing is kept, so every routing re-reads
    for (int i = 0; i < n_ids; ++i) {
        const int e = ids[i];
        if (e < 0 || e >= n_expert_) continue;
        const int32_t id = il * n_expert_ + e;
        if (!cvalid_[id]) continue;  // miss: this routing pays a read
        out[i] = cspec_[id] ? 2 : 1; // resident; 2 = a speculative prefetch guessed it right
    }
}

uint64_t ExpertStreamSource::expert_bytes(int il) const {
    if (!active_ || il < 0 || il >= n_layer_ || !layers_[il].bound) return 0;
    return (uint64_t) entry_bytes(il);
}

// The cache accounting both load paths share. See the header for why this is the part that is shared
// and the job emission is not. Eval-thread only, like every other LRU mutation.
bool ExpertStreamSource::commit_proj_pages(int il, int e, int p) {
    if (!commit_slice(il, e, p)) {
        log_printf(LogLevel::Error, "commit failed");
        return false;
    }
    return true;
}

// Commit one projection slice of an entry so reads can fill it: its pages and the slack after it,
// then, with a discardable cache, the span only this entry owns made into something vm_offer can
// hand over later. The span shared with a neighbour stays ordinary memory: dropping it would take
// the neighbour's bytes too.
bool ExpertStreamSource::commit_slice(int il, int e, int p) {
    const uint64_t slice = layers_[il].proj[p].nb2;
    if (slice == 0) return true; // absent slot in a fused layout
    char * dst = (char *) lbuf_[p][il] + (uint64_t) e * slice;
    uintptr_t a0 = 0, a1 = 0;
    slice_pages(dst, slice, page_, a0, a1);
    if (!pio::vm_commit((void *) a0, (size_t) (a1 - a0))) return false;
    uintptr_t b0 = 0, b1 = 0;
    if (disc_.enabled() && entry_body(il * n_expert_ + e, p, b0, b1) && !disc_.prepare(Span{(void *) b0, b1 - b0}))
        return false;
    pin_pages((void *) a0, (size_t) (a1 - a0));
    return true;
}

// The pages of one projection slice that hold this entry's bytes and nobody else's: past the
// slack the left neighbour may read into, and short of the page the right neighbour starts in
// (release_entry_pages draws the same lines). Empty for a slice that does not fill a page of its own.
bool ExpertStreamSource::entry_body(int32_t id, int p, uintptr_t & b0, uintptr_t & b1) const {
    const int il = id / n_expert_, e = id % n_expert_;
    const uint64_t slice = layers_[il].proj[p].nb2;
    if (slice == 0) return false;
    const uintptr_t s = (uintptr_t) lbuf_[p][il] + (uint64_t) e * slice;
    b0 = (s + pio::tensor_tail_slack() + page_ - 1) & ~(uintptr_t) (page_ - 1);
    b1 = (s + slice) & ~(uintptr_t) (page_ - 1);
    return b1 > b0;
}

// Retire every dropped offer at the LRU tail, up to the first one still held. A dropped offer that
// nothing looks up again would otherwise stay in the accounting - resident bytes holding no RAM, and
// budget kept from entries that would - until the LRU reached it. Kernels reclaim offers oldest
// first, so a drop shows at the tail; the walk stops at the first held entry, so its cost is the
// drops it finds plus one sample. Correctness never rests on it: a lookup takes an entry back first.
void ExpertStreamSource::retire_dropped_tail() {
    while (cache_max_ != 0 && ctail_ != -1 && disc_.dropped(ctail_)) {
        const int32_t id = ctail_;
        const size_t bytes = entry_bytes(id / n_expert_);
        ++swept_;
        shrink_for_drop(bytes);
        ever_evicted_[id] = 1; // a later read of it is the cache paying twice
        release_entry_pages(id);
        cvalid_[id] = 0;
        cspec_[id] = 0;
        cresident_ -= bytes;
        lru_unlink(id);
    }
}

// The budget follows what the kernel lets the cache keep (DropFollowingBudget): down by each drop,
// never under one token's cycle, and back up to the budget last set once the kernel stops taking.
void ExpertStreamSource::shrink_for_drop(size_t bytes) {
    follow_.dropped(bytes, cgen_);
    cache_max_ = follow_.current();
}

// Before a load evicts to budget: room for what it staged, where the kernel has stopped dropping.
void ExpertStreamSource::regrow_for_load() {
    if (disc_.enabled() && cresident_ > cache_max_) cache_max_ = follow_.make_room(cresident_ - cache_max_, cgen_);
}

// One load's discard bookkeeping: offer what left the window, retire what the kernel took.
void ExpertStreamSource::settle_offers() {
    if (!disc_.enabled() || cache_max_ == 0) return;
    disc_.offer_cold(
        cgen_, [this](int32_t id) { return cvalid_[id] != 0; }, ctail_ != -1 ? disc_.last_use(ctail_) : cgen_);
    retire_dropped_tail();
}

// Whether a platform grants this is only learnt by asking, and there are two different refusals.
// One refused from the very first slice grants no lock at all: the attempts end and the cache is
// ordinary memory, as all of it was before pinning existed.
//
// One refused part way, with at least a token cycle already granted, has a total worth having, and
// it has run out. Giving up there is what was measured to
// collapse a run: every slice committed afterwards is ordinary memory, the cache keeps turning
// over, and within a few hundred tokens the locked slices have all been replaced by ones the
// machine is free to compress - 0.27 tok/s where the same cache, never over-asked, runs at 3.0. So
// the BUDGET comes down to what was granted and the pinning goes on: evictions release locked
// pages, and the next commit finds room again. Never under one token cycle, where a cache returns
// no hits; a refusal that arrives with the budget already at that floor ends the attempts like the
// first kind. Only the budget moves here - the eviction is the per-layer one that skips what the current
// token staged. Eval-thread only, like the commits it follows.
void ExpertStreamSource::pin_pages(void * p, size_t sz) {
    // dt:tok.pin
    if (!pin_ || cache_max_ == 0) return; // no cache: a slice lives one token
    if (pio::vm_pin(p, sz)) {
        if (!pin_said_) log_printf(LogLevel::Info, "expert cache pinned in RAM");
        pin_said_ = true;
        return;
    }
    if (!pin_said_) {
        pin_ = false;
        log_printf(LogLevel::Warn, "cache pinning refused by the platform; the cache is ordinary memory");
        return;
    }
    const bool first = pin_refused_at_ == 0;
    // A total too small to hold one token cycle is the first kind of refusal arriving late: a
    // per-process limit of a few MiB grants the first slices and then nothing. Shrinking to it
    // would trade a working cache for a locked one that returns no hits, so the cache keeps its
    // budget and is ordinary memory, as it is where nothing is granted at all.
    if (first && (pin_floor_ == 0 || cresident_ < pin_floor_)) {
        pin_ = false;
        log_printf(LogLevel::Warn,
                   "cache pinning refused after %zu MiB, less than one token cycle; the cache is ordinary "
                   "memory",
                   cresident_ >> 20);
        return;
    }
    // Stepping the budget down is a trade the engine cannot price: it is right where what is not
    // locked gets compressed, and a plain loss where it would only have been left alone. So it is
    // done when asked (MoeStreamConfig::cache_pin_fit) and otherwise the budget is the caller's.
    if (!pin_fit_) {
        pin_ = false;
        pin_refused_at_ = std::max<size_t>(1, cresident_);
        log_printf(LogLevel::Warn,
                   "cache pinning refused after %zu MiB; the rest of the cache is ordinary memory "
                   "(--cache-pin-fit shrinks it to what was pinned instead)",
                   cresident_ >> 20);
        return;
    }
    if (first) pin_refused_at_ = std::max<size_t>(1, cresident_);
    // One step per load: the eviction that makes room runs after the reads, so several commits of
    // the same load can be refused before any of it is released, and they are one event.
    if (pin_shrunk_gen_ == cgen_ && !first) return;
    pin_shrunk_gen_ = cgen_;
    // Below what is resident, by the room a load needs: a layer's slices are committed before the
    // previous ones are evicted, so a budget equal to what was granted is over it by that much on
    // every load, and the refusal would simply repeat.
    const size_t slack = std::max({layer_demand_, sz, cache_max_ / k_pin_slack_divisor});
    // From the smaller of the budget and what is resident: a load can run past the budget before
    // its eviction, and a refusal there says the budget is still too high, not that it was reached.
    const size_t from = std::min(cresident_, cache_max_);
    const size_t keep = std::max(from > slack ? from - slack : 0, std::max<size_t>(1, pin_floor_));
    if (keep < cache_max_) {
        if (first)
            log_printf(LogLevel::Warn,
                       "cache pinning refused after %zu MiB; the cache budget shrinks from %zu to %zu MiB",
                       cresident_ >> 20, cache_max_ >> 20, keep >> 20);
        cache_max_ = keep;
        ++cache_resizes_;
        return;
    }
    pin_ = false;
    log_printf(LogLevel::Warn, "cache pinning refused with the cache at %zu MiB; the rest of it is ordinary memory",
               cresident_ >> 20);
}

// Where a miss enters the LRU: a cold batch (a prompt) admits at the cold end, so one long prompt
// cannot flush what decode keeps reusing; everything else at the hot end. Either way it was just
// used, so it is not offered to the kernel before it has sat out the offer window.
void ExpertStreamSource::admit_entry(int32_t id) {
    if (cold_batch_) {
        lru_push_back(id);
        cold_gen_[id] = cgen_;
        ++cold_admits_;
    } else {
        lru_push_front(id);
    }
    disc_.used(id, cgen_);
}

bool ExpertStreamSource::touch_entry(int il, int e, bool & hit, bool promote, int commit_only_proj) {
    const int32_t id = il * n_expert_ + e;
    clookups_++;
    cstamp_[id] = cgen_;
    // An offer the kernel dropped under pressure is still an entry of the cache, resident in the
    // accounting, but its bytes are gone: a miss the caller reads whole again, so it is scored and
    // placed like one (a cold batch admits it at the cold end, as any other miss of that batch).
    // dt:tok.cache.touch
    const bool lost = cvalid_[id] && !disc_.take_back(id);
    if ((cvalid_[id] && !lost) || !cold_batch_) freq_touch(id);
    if (lost) {
        shrink_for_drop(entry_bytes(il));
        cspec_[id] = 0;
        if (promote) {
            lru_unlink(id);
            admit_entry(id);
        } else {
            disc_.used(id, cgen_);
        }
        hit = false;
        return true;
    }
    if (cvalid_[id]) {
        chits_++;
        if (cspec_[id]) { // this hit was served by a speculative prefetch — count it useful once
            spec_useful_.fetch_add(1);
            cspec_[id] = 0;
        }
        if (promote) {
            lru_unlink(id);
            lru_push_front(id);
        }
        disc_.used(id, cgen_);
        hit = true;
        return true;
    }
    // Miss: commit the pages the caller's reads will fill, then enter the expert as resident. The
    // entry is valid from here on because the caller is contracted to schedule those reads before
    // anything can consume the slices — the barrier that makes this safe is the eval-callback's.
    // (With commit_only_proj, the caller also contracts to commit the other projections before it
    // emits their jobs; the residency accounting below still covers the whole entry, because the
    // entry lives and is evicted as a unit either way.)
    for (int p = 0; p < ExpertLayout::max_slots; ++p) {
        if (commit_only_proj >= 0 && p != commit_only_proj) continue;
        if (!commit_proj_pages(il, e, p)) return false;
    }
    if (ever_evicted_[id]) ++rereads_; // this entry was resident once; the cache is buying it again
    cvalid_[id] = 1;
    cspec_[id] = 0; // a real read, not speculative
    cresident_ += entry_bytes(il);
    admit_entry(id);
    hit = false;
    return true;
}

} // namespace bmoe
