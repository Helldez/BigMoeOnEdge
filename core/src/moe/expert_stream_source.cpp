// The expert streamer's lifecycle: init (buffers, rebind, readers, workers), the overlap hook, the
// stats it reports and shutdown. The reads are in expert_stream_io.cpp, speculation in
// expert_stream_spec.cpp, the cache's bookkeeping in expert_cache.cpp.
#include "expert_stream_source.h"
#include "bmoe/log.h"

#include "row_stream.h"
#include "tensor_place.h"
#include "../util/clock.h"
#include "../util/units.h"

#include "ggml-backend.h"
#include "ggml.h"
#include "../util/backend_procs.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace bmoe {

// A projection slot index is packed into the low byte of a tensor's key beside its layer.
static_assert(ExpertLayout::max_slots < 256, "the slot index is packed into one byte");

using clock_t_ = std::chrono::steady_clock;

ExpertStreamSource::~ExpertStreamSource() {
    shutdown();
}

// ── init: allocate buffers, rebind expert tensors, start the read pool ──────────────
bool ExpertStreamSource::init(const std::vector<std::string> & shard_paths,
                              int n_expert,
                              std::vector<LayerExperts> layers,
                              const MoeStreamConfig & cfg) {
    if (active_) return false;
    if (n_expert <= 0) {
        log_printf(LogLevel::Error, "expert streaming needs a MoE model (n_expert=%d)", n_expert);
        return false;
    }
    if (shard_paths.empty()) {
        log_printf(LogLevel::Error, "expert streaming got no model file");
        return false;
    }

    n_expert_ = n_expert;
    layers_ = std::move(layers);
    n_layer_ = (int) layers_.size();
    const std::vector<MappedExperts> mapped = mapped_experts();
    apply_config(cfg);

    size_t max_full[ExpertLayout::max_slots] = {0, 0, 0};
    const size_t max_full_any = measure_expert_set(max_full);
    if (max_full_any == 0) {
        log_printf(LogLevel::Error, "no MoE layers were bound");
        return false;
    }
    if (!open_readers(shard_paths, cfg.o_direct, max_full_any / (size_t) n_expert_)) return false;

    // dt:open.stream.cache-auto
    if (cfg.cache_auto) size_auto_budget(cfg);

    if (!allocate_cache(max_full)) return false;
    if (!check_readers()) return false;
    return start_workers(shard_paths, cfg, mapped);
}

// Where each bound expert tensor's bytes are before the rebind takes them: the mapping the loader
// left, handed back once the streamer holds its own copy (hand_back_mapped).
std::vector<ExpertStreamSource::MappedExperts> ExpertStreamSource::mapped_experts() const {
    std::vector<MappedExperts> mapped;
    for (const LayerExperts & L : layers_) {
        if (!L.bound) continue;
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            const ExpertTensorRef & r = L.proj[p];
            if (!tensor_place::in_host_buffer(r.tensor)) continue;
            mapped.push_back(
                {(const char *) r.tensor->data, (size_t) r.nb2 * (size_t) n_expert_, r.file_idx, r.file_off});
        }
    }
    return mapped;
}

// The run's settings from the config, before anything is sized or allocated.
void ExpertStreamSource::apply_config(const MoeStreamConfig & cfg) {
    load_all_ = cfg.load_all;
    pin_ = cfg.cache_pin;
    pin_fit_ = cfg.cache_pin_fit;
    // Offered entries are dropped, never written; a locked page cannot be dropped, and locking is
    // what made the kernel swap everyone else, so a cache that can be offered is never pinned.
    // discard_after_ is the layers route-ahead stages before their compute (see offer_window_).
    discard_wanted_ = cfg.cache_discard;
    discard_drop_ = cfg.cache_discard_drop;
    discard_after_ = (uint32_t) std::max(0, cfg.route_ahead);
    // dt:open.stream.pin-or-discard
    if (discard_wanted_ && platform_span_ops().supported()) pin_ = false;
    overlap_ = cfg.overlap;
    two_wave_ = cfg.io_two_wave;
    prefetch_sync_ = cfg.prefetch_sync && !cfg.overlap; // serial only: overlap lane 0 is a worker
    // Under route-ahead the speculated ids of a layer ARE the ids its topk will commit, so the
    // demand load adopts that layer's in-flight speculation instead of discarding and re-reading
    // it. Off for every guessing predictor: adopting a wrong guess would make the load wait on
    // reads it does not need.
    spec_adopt_ = cfg.route_ahead > 0;
    freq_half_life_ = std::max(0, cfg.cache_freq_half_life);
    prefill_cold_ = cfg.cache_prefill_cold;
    cold_min_tokens_ = cfg.test_prefill_cold_min_tokens > 0 ? cfg.test_prefill_cold_min_tokens
                                                            : MoeStreamConfig::prefill_cold_min_tokens;
    freq_growth_ = freq_half_life_ > 0 ? std::exp2(1.0 / freq_half_life_) : 1.0;
    cache_max_ = (size_t) units::mib_to_bytes((uint64_t) std::max(0, cfg.cache_mb));
    io_threads_ = std::max(1, std::min(MoeStreamConfig::io_threads_max, cfg.io_threads));
    page_ = pio::vm_page(); // the real OS page size, for the dense-residency probe in any cache mode
}

// Largest full-tensor byte size per projection, over all bound layers → shared-slot
// and bounce sizing. Absent projection slots (a fused layout uses fewer than max_exps
// expert tensors) keep nb2 == 0, so their max_full stays 0 and they are skipped below.
// Returns the largest of them; total_expert_bytes_ is the full set.
size_t ExpertStreamSource::measure_expert_set(size_t (&max_full)[ExpertLayout::max_slots]) {
    for (const LayerExperts & L : layers_) {
        if (!L.bound) continue;
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            const size_t full = (size_t) L.proj[p].nb2 * (size_t) n_expert_;
            max_full[p] = std::max(max_full[p], full);
            total_expert_bytes_ += full; // every expert of every bound layer resident = the full set
        }
    }
    size_t max_full_any = 0;
    for (int p = 0; p < ExpertLayout::max_slots; ++p)
        max_full_any = std::max(max_full_any, max_full[p]);
    return max_full_any;
}

// Read pool: one reader per shard file, each owning a private fd + bounce per lane so concurrent
// preads never contend, and the O_DIRECT request + its verify/fallback (per file — a shard set
// could in principle straddle storage with different O_DIRECT behaviour). The dense-weights
// loader opens its own readers, so its cache-bypass choice is independent of this one. Opened
// before any expert buffer is allocated, because the buffers are aligned to what the readers
// learn about the files: the coarsest granule over the shards, and never less than a page.
bool ExpertStreamSource::open_readers(const std::vector<std::string> & shard_paths, bool o_direct, size_t max_slice) {
    buf_align_ = page_;
    for (const std::string & sp : shard_paths) {
        readers_.push_back(std::unique_ptr<FileReader>(new FileReader()));
        if (!readers_.back()->open(sp, io_threads_, o_direct, max_slice)) return false;
        buf_align_ = std::max(buf_align_, readers_.back()->buffer_align());
    }
    return true;
}

// Auto budget: size the cache to the device once, now that the full expert-set size is known.
// (validate() guarantees cache_mb == 0 here, so this is the sole source of cache_max_ when auto.)
// One shot — the floor and the cap decide the budget here and are not kept: nothing re-sizes it
// afterwards except an explicit set_cache_budget().
void ExpertStreamSource::size_auto_budget(const MoeStreamConfig & cfg) {
    const size_t floor = (size_t) units::mib_to_bytes((uint64_t) std::max(0, cfg.cache_floor_mb)); // RAM to leave free
    // Hard cap: the whole expert set, further capped by the user's ceiling when set.
    const size_t ceil = (size_t) units::mib_to_bytes((uint64_t) std::max(0, cfg.cache_ceil_mb));
    const size_t hard_cap = ceil > 0 ? std::min(ceil, total_expert_bytes_) : total_expert_bytes_;
    const size_t min_budget =
        std::min<size_t>((size_t) units::mib_to_bytes((uint64_t) MoeStreamConfig::cache_min_mb), hard_cap);
    uint64_t avail = pio::mem_available_bytes();
    // Under anon/pinned the dense weights are ABOUT to move from reclaimable page cache into
    // buffers the kernel cannot take back (dense_.init runs later, in start_workers). At this moment the kernel
    // still counts those pages as available, so a budget sized from the raw number plans the
    // dense set twice and overcommits by its whole size — enough to take the device down on a
    // model whose dense set runs to several GiB. Budget as if the conversion had already happened.
    if (cfg.dense_weights == DenseWeightsMode::Anonymous || cfg.dense_weights == DenseWeightsMode::Pinned) {
        uint64_t dense_pending = 0;
        // The same rule dense_.init applies in start_workers: a tensor larger than what is available is
        // never converted, it stays mmap'd (a lookup table tens of GB wide). Counting it here
        // would reserve the whole of RAM for a conversion that will not happen and size the
        // cache to nothing.
        for (const DenseTensorRef & d : dense_tensors_) {
            if (!d.tensor || d.size > avail) continue;
            // Nor is a table the plan left mapped (dense_mapped): it is never converted.
            if (std::find(cfg.dense_mapped.begin(), cfg.dense_mapped.end(), d.tensor->name) != cfg.dense_mapped.end())
                continue;
            // Nor is a row-gathered table converted: it costs its window, not its size, and
            // reserving the difference would hand the cache back exactly what this policy freed.
            bool row = false;
            for (const DenseTensorRef & r : row_tensors_)
                if (r.tensor == d.tensor) {
                    row = true;
                    break;
                }
            dense_pending += row ? 0 : d.size;
        }
        if (!row_tensors_.empty()) dense_pending += row_budget_ ? row_budget_ : RowStream::default_budget_bytes;
        const uint64_t deduct = std::min(avail, dense_pending);
        if (deduct > 0) {
            avail -= deduct;
            log_printf(LogLevel::Info, "cache auto — reserving %llu MiB for the dense-weight conversion",
                       (unsigned long long) units::bytes_to_mib(deduct));
        }
    }
    if (avail == 0) {
        cache_max_ = min_budget;
        log_printf(LogLevel::Warn, "cache auto — available memory unknown, using the %zu MiB floor",
                   min_budget / (1024 * 1024));
    } else {
        size_t budget = avail > floor ? (size_t) (avail - floor) : 0;
        budget = std::max(budget, min_budget);
        budget = std::min(budget, hard_cap);
        cache_max_ = budget;
        log_printf(LogLevel::Info,
                   "cache auto — %llu MiB available, leaving %zu MiB free → %zu MiB budget"
                   " (cap %zu MiB)",
                   (unsigned long long) units::bytes_to_mib(avail), floor / (1024 * 1024), cache_max_ / (1024 * 1024),
                   hard_cap / (1024 * 1024));
    }
}

// The expert buffers, and every bound expert tensor rebound onto them: shared slots without a cache,
// a reserved buffer per (layer, projection) with one.
bool ExpertStreamSource::allocate_cache(const size_t (&max_full)[ExpertLayout::max_slots]) {
    // dt:open.stream.cache-mode
    if (cache_max_ == 0) {
        // One shared slot per present projection, reused across layers (one layer computes
        // at a time). Rebind every bound layer's expert tensors onto them; only routed
        // slices are ever valid. Absent slots (max_full[p] == 0) get no buffer.
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            if (max_full[p] == 0) continue;
            slot_[p] = pio::alloc_aligned(buf_align_, max_full[p] + pio::tensor_tail_slack());
            if (!slot_[p]) {
                log_printf(LogLevel::Error, "slot alloc %zu failed", max_full[p]);
                return false;
            }
        }
        for (LayerExperts & L : layers_) {
            if (!L.bound) continue;
            for (int p = 0; p < ExpertLayout::max_slots; ++p)
                if (L.proj[p].tensor) L.proj[p].tensor->data = slot_[p];
        }
    } else {
        // LRU cache: one reserved (address-only) buffer per (layer, projection). Physical
        // pages appear on the first miss and are released on eviction. mul_mat_id needs
        // each expert at its canonical offset e*nb2 inside tensor->data, so the buffers
        // live at fixed per-layer addresses; lazy commit keeps that affordable. (page_ is already
        // set above: the dense-residency probe needs it in every cache mode, not just this one.)
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            lbuf_[p].assign(n_layer_, nullptr);
            lbuf_sz_[p].assign(n_layer_, 0);
        }
        for (int il = 0; il < n_layer_; ++il) {
            LayerExperts & L = layers_[il];
            if (!L.bound) continue;
            for (int p = 0; p < ExpertLayout::max_slots; ++p) {
                if (!L.proj[p].tensor) continue; // absent slot in a fused layout
                // The last expert's slice is followed by the slack a kernel may read past it.
                const size_t full = (size_t) L.proj[p].nb2 * (size_t) n_expert_ + pio::tensor_tail_slack();
                lbuf_[p][il] = pio::vm_reserve(full);
                if (!lbuf_[p][il]) {
                    log_printf(LogLevel::Error, "vm_reserve %zu failed (layer %d)", full, il);
                    return false;
                }
                lbuf_sz_[p][il] = full;
                L.proj[p].tensor->data = lbuf_[p][il];
            }
        }
        const size_t n_entry = (size_t) n_layer_ * n_expert_;
        cvalid_.assign(n_entry, 0);
        cstamp_.assign(n_entry, 0);
        // One pass of the stack, plus the layers route-ahead stages before their compute, is the
        // newest an entry can be and still be in a kernel's or an I/O lane's hands.
        offer_window_ = (uint32_t) n_layer_ + discard_after_ + 1;
        follow_.reset(cache_max_, pin_floor_, offer_window_);
        disc_.init(n_entry, offer_window_, discard_drop_, discard_wanted_ ? &platform_span_ops() : nullptr,
                   [this](int32_t id, const std::function<void(Span)> & fn) {
                       for (int p = 0; p < ExpertLayout::max_slots; ++p) {
                           uintptr_t b0 = 0, b1 = 0;
                           if (entry_body(id, p, b0, b1)) fn(Span{(void *) b0, (size_t) (b1 - b0)});
                       }
                   });
        cprev_.assign(n_entry, -1);
        cnext_.assign(n_entry, -1);
        cspec_.assign(n_entry, 0);
        spec_remaining_.assign(n_entry, 0);
        ever_evicted_.assign(n_entry, 0);
        cold_gen_.assign(n_entry, 0);
        // dt:open.stream.eviction
        if (freq_half_life_ > 0) {
            cfreq_.assign(n_entry, 0.0);
            freq_weight_ = 1.0;
            freq_last_il_ = -1;
            min_entry_bytes_ = 0;
            for (int il = 0; il < n_layer_; ++il) {
                if (!layers_[il].bound) continue;
                const size_t b = entry_bytes(il);
                if (b && (min_entry_bytes_ == 0 || b < min_entry_bytes_)) min_entry_bytes_ = b;
            }
            log_printf(LogLevel::Info, "expert cache evicts by decayed frequency (half-life %d tokens)",
                       freq_half_life_);
        }
        chead_ = ctail_ = -1;
        cresident_ = 0;
        cgen_ = 0;
        chits_ = 0;
        clookups_ = 0;
    }
    return true;
}

bool ExpertStreamSource::check_readers() {
    // Each shard resolved direct for itself at open — the platform's answer plus the open-time
    // verify — so the run-level fact is the weakest shard: a mixed run must not be advertised as
    // fully direct, and a metadata-only first shard that never carried an expert read must not
    // flatter the shards that do. Settled here, before any worker thread exists; stats() reads it
    // cross-thread for the rest of the run.
    effective_direct_ = true;
    for (const auto & r : readers_)
        effective_direct_ = effective_direct_ && r->direct();
    for (const LayerExperts & L : layers_) {
        if (!L.bound) continue;
        for (int p = 0; p < ExpertLayout::max_slots; ++p)
            if (L.proj[p].nb2 && (L.proj[p].file_idx < 0 || L.proj[p].file_idx >= (int) readers_.size())) {
                log_printf(LogLevel::Error, "expert tensor points at shard %d of %zu", L.proj[p].file_idx,
                           readers_.size());
                return false;
            }
    }
    return true;
}

// Hand the dense weights to their module, give the loader's mapping back, and start the lanes.
bool ExpertStreamSource::start_workers(const std::vector<std::string> & shard_paths,
                                       const MoeStreamConfig & cfg,
                                       const std::vector<MappedExperts> & mapped) {
    seen_.assign(n_expert_, 0);
    jobs_.reserve((size_t) n_expert_ * ExpertLayout::max_slots);
    batch_gen_ = 0;
    next_idx_ = 0;
    done_cnt_ = 0;
    io_stop_ = false;
    io_err_.store(false);

    // dt:open.stream.overlap-map
    if (overlap_) build_ready_map();

    // Hand the dense (non-expert) weights to their policy module: it warms them into the page cache,
    // or reads them into anon buffers and rebinds, and owns the residency sensor — all on the caller's
    // thread before the workers start (the Anonymous mode rebinds tensor->data). The dense byte ranges
    // are the complement of the expert ranges in the file, computed once here and shared by the warm
    // sweep and the sensor.
    {
        std::vector<std::vector<std::pair<uint64_t, uint64_t>>> exp(readers_.size());
        for (const LayerExperts & L : layers_) {
            if (!L.bound) continue;
            for (int p = 0; p < ExpertLayout::max_slots; ++p) {
                const uint64_t sz = (uint64_t) L.proj[p].nb2 * (uint64_t) n_expert_;
                if (sz) exp[L.proj[p].file_idx].push_back({L.proj[p].file_off, L.proj[p].file_off + sz});
            }
        }
        std::vector<std::vector<std::pair<uint64_t, uint64_t>>> ranges(readers_.size());
        for (size_t s = 0; s < readers_.size(); ++s)
            ranges[s] = DenseWeights::byte_ranges(std::move(exp[s]), readers_[s]->file_size());
        dense_.set_row_gathered(std::move(row_tensors_), row_budget_);
        dense_.set_mapped(cfg.dense_mapped);
        if (!dense_.init(cfg.dense_weights, shard_paths, std::move(ranges), std::move(dense_tensors_))) {
            log_printf(LogLevel::Error, "dense-weights init failed");
            return false;
        }
    }

    hand_back_mapped(mapped, shard_paths);

    active_ = true;
    // Serial: lane 0 is the calling thread (it drains inline), workers own lanes 1..N-1.
    // Overlap: the caller never drains — every lane 0..N-1 gets a worker so reads proceed
    // while the compute threads run the FFN and block per expert on the readiness flags.
    // Lane 0's worker is kept apart from the others, since a switch of mode starts or stops it alone.
    for (int lane = 1; lane < io_threads_; ++lane)
        io_pool_.emplace_back(&ExpertStreamSource::io_worker, this, lane);
    if (overlap_) lane0_worker_ = std::thread(&ExpertStreamSource::io_worker, this, 0);

    // effective_direct_ (set where the readers opened) is the run's o_direct fact — see above.
    log_printf(LogLevel::Info, "expert streaming ON  n_expert=%d o_direct=%d io_threads=%d cache=%zu MiB shards=%zu",
               n_expert_, (int) effective_direct_, io_threads_, cache_max_ >> 20, readers_.size());
    return true;
}

// One copy of the experts in memory: the streamer's. Where the loader read the model ahead at load
// (a whole-file prefetch, which on Linux maps every page into this process), the bound experts'
// pages stayed resident beside the cache, and while the mapping lives no page-cache advice can drop
// them. Under pressure the kernel then took the cache, which it may drop, instead: a 48 GB box held
// 33.8 GB of mapping and kept 7 GB of a 19.5 GB cache, re-reading ~24 GB per answer (#837). Once
// rebound, nothing reads these ranges through the mapping (the streamer reads the file, and a device
// cache uploads from the rebound tensors), so their pages are handed back. A clean read-only mapping
// refaults from the file, so this costs no correctness. Aligned inward to whole pages, so a page
// shared with a tensor still read through the mapping is never touched. The system's cache of the
// file is dropped too only where the reads bypass it; buffered reads are served from it.
void ExpertStreamSource::hand_back_mapped(const std::vector<MappedExperts> & spans,
                                          const std::vector<std::string> & shard_paths) {
    const uintptr_t page = (uintptr_t) page_;
    uint64_t handed = 0;
    for (const MappedExperts & s : spans) {
        const uintptr_t a0 = ((uintptr_t) s.addr + page - 1) & ~(page - 1);
        const uintptr_t a1 = ((uintptr_t) s.addr + s.size) & ~(page - 1);
        if (a1 <= a0) continue;
        pio::vm_drop_file_pages((void *) a0, (size_t) (a1 - a0));
        // dt:open.stream.hand-back-experts
        if (effective_direct_ && s.file_idx >= 0 && (size_t) s.file_idx < shard_paths.size())
            pio::drop_file_cache_range(shard_paths[(size_t) s.file_idx].c_str(),
                                       s.file_off + (uint64_t) (a0 - (uintptr_t) s.addr), (uint64_t) (a1 - a0));
        handed += a1 - a0;
    }
    if (handed)
        log_printf(LogLevel::Info, "expert pages: %llu MiB of the model's mapping handed back",
                   (unsigned long long) (handed >> 20));
}

// One readiness cell per (projection, expert), and a map from each bound expert tensor (the
// persistent model weight, stable across decodes) back to its (layer, projection) so the hook can
// find the cell to wait on. Built after the rebind, at init under overlap or at the first switch to
// it (set_overlap), and never again: the tensors it maps do not move.
void ExpertStreamSource::build_ready_map() {
    ready_ = std::vector<ReadyFlag>((size_t) ExpertLayout::max_slots * (size_t) n_expert_);
    async_gen_.store(0);
    cur_il_.store(-1);
    fatal_.store(false);
    stall_union_.reset();
    batch_flag_gen_ = 0;
    staged_.reserve(n_expert_);
    texp_.clear();
    texp_.reserve((size_t) n_layer_ * ExpertLayout::max_slots);
    for (int il = 0; il < n_layer_; ++il) {
        const LayerExperts & L = layers_[il];
        if (!L.bound) continue;
        for (int p = 0; p < ExpertLayout::max_slots; ++p)
            if (L.proj[p].tensor)
                texp_.emplace_back((const void *) L.proj[p].tensor, ((uint32_t) il << 8) | (uint32_t) p);
    }
    std::sort(texp_.begin(), texp_.end());
}

// Serial and overlap differ in one thread. Serially the eval thread is lane 0 and reads its share
// of a batch itself; under overlap it never reads, so lane 0 gets a worker of its own like the
// others. Everything else - the readers, the cache, the jobs - is the same in both, so switching is
// giving lane 0 its worker or taking it back, plus the hook the overlapped matmul waits through.
// Between two decodes only: no layer is in flight, so the last batch is the only thing to wait for.
bool ExpertStreamSource::set_overlap(bool on) {
    if (!active_) return false;
    if (on == overlap_) return true;
    if (on) {
        if (!hook_registered_ && !enable_overlap_hook()) return false;
        if (ready_.empty()) build_ready_map();
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            lane0_stop_ = false;
        }
        overlap_ = true;
        prefetch_sync_ = false;
        lane0_worker_ = std::thread(&ExpertStreamSource::io_worker, this, 0);
        return true;
    }
    {
        // The last overlapped batch: its reads may outlast the token whose last layer issued them
        // only for load_all, whose surplus no matmul waits on. They are waited for, as the next
        // overlapped load would have.
        std::unique_lock<std::mutex> lk(io_mtx_);
        io_cv_done_.wait(lk, [&] { return done_cnt_ == batch_njobs_ || io_stop_; });
        lane0_stop_ = true;
    }
    io_cv_.notify_all();
    if (lane0_worker_.joinable()) lane0_worker_.join();
    if (hook_registered_ && set_hook_) {
        set_hook_(nullptr, nullptr);
        hook_registered_ = false;
    }
    overlap_ = false;
    return true;
}

// A token's pass over the layer stack is monotonic in il, so a non-increasing layer index means the
// previous token's pass just ended and the bytes it demanded are known. Prefill measures the
// batch's union (larger); the first decode token overwrites it with the decode value.
void ExpertStreamSource::account_demand(int il, int n_unique) {
    if (il <= last_il_) {
        token_demand_ = demand_accum_;
        layer_demand_ = layer_demand_accum_;
        demand_accum_ = 0;
        layer_demand_accum_ = 0;
    }
    last_il_ = il;
    const size_t bytes = (size_t) n_unique * entry_bytes(il);
    demand_accum_ += bytes;
    layer_demand_accum_ = std::max(layer_demand_accum_, bytes); // the widest layer of this pass
}

// Diagnostic telemetry (dense_resident_frac): how much of the dense set the kernel still has in RAM —
// the anon buffers under --dense-weights anon, the mmap ranges otherwise. This is the direct signal
// for whether a reclaim is dropping the model's own weights (and, under anon, whether zram is holding
// them). It feeds nothing (the governor is gone); it is measured only to be read. Throttled and timed
// into mgmt_ns_ so its cost is visible, not hidden in the compute residual. Eval-thread only.
void ExpertStreamSource::maybe_sample_dense() {
    if (++dense_probe_tick_ % dense_probe_every != 0) return;
    const auto t0 = clock_t_::now();
    dense_.sample_residency(page_);
    mgmt_ns_.fetch_add((long long) clock::ns_since(t0));
}

// The fork's `ggml_cpu_set_expert_ready_hook`, asked of the CPU backend's registry the way ggml
// exposes every other backend-specific function (threads, NUMA, the abort callback). Linking the
// symbol would bind the engine to a CPU backend linked in; through the registry it is reached in
// a build where that backend is a module loaded at start-up, and a build on stock upstream, whose
// CPU backend has no such entry, answers null here instead of failing to link.
namespace {
using set_expert_ready_hook_t = void (*)(void (*)(const ggml_tensor *, int, void *), void *);

set_expert_ready_hook_t resolve_expert_ready_hook() {
    ggml_backend_dev_t cpu = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_CPU);
    if (!cpu) return nullptr;
    ggml_backend_reg_t reg = ggml_backend_dev_backend_reg(cpu);
    if (!reg) return nullptr;
    return (set_expert_ready_hook_t) ggml_backend_reg_get_proc_address(reg, bmoe::procs::k_expert_ready_hook);
}
} // namespace

bool expert_ready_hook_available() {
    return resolve_expert_ready_hook() != nullptr;
}

bool ExpertStreamSource::enable_overlap_hook() {
    set_hook_ = resolve_expert_ready_hook();
    if (!set_hook_) return false;
    set_hook_(&ExpertStreamSource::c_expert_ready, this);
    hook_registered_ = true;
    return true;
}

IExpertSource::Stats ExpertStreamSource::stats() const {
    Stats s;
    long long rd_bytes = 0, rd_syscall_ns = 0;
    for (const auto & r : readers_) {
        rd_bytes += r->read_bytes();
        rd_syscall_ns += r->syscall_ns();
    }
    s.read_bytes = (uint64_t) rd_bytes;
    // Serial: read_ns_ is the wall time the caller was blocked in the read phase. Overlap: the
    // caller never blocks, so "I/O time" is instead the summed lane-busy time (the readers' syscall
    // ns), which the runtime reports as lane-busy per token rather than as a slice of wall time.
    s.read_seconds = (overlap_ ? rd_syscall_ns : read_ns_.load()) / 1e9;
    s.mgmt_seconds = mgmt_ns_.load() / 1e9;
    s.spec_read_bytes = (uint64_t) spec_read_bytes_.load();
    s.spec_experts = spec_experts_.load();
    s.spec_useful = spec_useful_.load();
    s.cache_hits = chits_;
    s.cache_lookups = clookups_;
    s.cache_resident_bytes = (uint64_t) cresident_;
    s.stall_seconds = stall_union_.total_ns() / 1e9;
    s.cache_budget_bytes = (uint64_t) cache_max_;
    s.cache_resizes = cache_resizes_;
    s.discarded = disc_.lost_on_lookup() + swept_;
    s.discarded_on_hit = disc_.lost_on_lookup();
    s.o_direct = effective_direct_;
    s.evictions = evictions_;
    s.rereads = rereads_;
    s.cold_admits = cold_admits_;
    s.drain_wait_seconds = drain_wait_ns_ / 1e9;
    s.adopt_wait_seconds = adopt_wait_ns_ / 1e9;
    s.dense_resident_frac = dense_.resident_frac();
    s.token_demand_bytes = (uint64_t) token_demand_;
    s.layer_demand_bytes = (uint64_t) layer_demand_;
    return s;
}

void ExpertStreamSource::shutdown() {
    if (!active_) return;
    // Unregister the process-global hook FIRST: after this no compute thread can enter
    // on_expert_ready and touch members we are about to tear down.
    if (hook_registered_ && set_hook_) {
        set_hook_(nullptr, nullptr);
        hook_registered_ = false;
    }
    // Wake any straggler blocked on a readiness flag so it observes fatal_ and unwinds.
    fatal_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(ready_mtx_);
        ready_cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lk(io_mtx_);
        io_stop_ = true;
        ++spec_gen_; // disown any in-flight speculative reads
        spec_jobs_.clear();
        spec_next_ = 0;
    }
    io_cv_.notify_all();
    io_cv_done_.notify_all();
    for (auto & t : io_pool_)
        if (t.joinable()) t.join();
    io_pool_.clear();
    if (lane0_worker_.joinable()) lane0_worker_.join();
    spec_done_.clear();
    spec_done_pending_.store(0, std::memory_order_relaxed);
    spec_touched_.clear();

    for (int p = 0; p < ExpertLayout::max_slots; ++p)
        if (slot_[p]) {
            pio::aligned_free(slot_[p]);
            slot_[p] = nullptr;
        }
    for (int p = 0; p < ExpertLayout::max_slots; ++p) {
        for (int il = 0; il < (int) lbuf_[p].size(); ++il)
            if (lbuf_[p][il]) pio::vm_release(lbuf_[p][il], lbuf_sz_[p][il]);
        lbuf_[p].clear();
        lbuf_sz_[p].clear();
    }
    // The dense-weights module frees its own anon buffers here. Safe: the context (whose rebound
    // dense tensors point at them) is torn down after the source, and no decode is in flight — same
    // contract as the slot and LRU buffers freed above.
    dense_.shutdown();
    dense_tensors_.clear();
    row_tensors_.clear();
    readers_.clear(); // closes every shard's lane fds and frees the bounces
    jobs_.clear();
    layers_.clear();
    active_ = false;
}

} // namespace bmoe
