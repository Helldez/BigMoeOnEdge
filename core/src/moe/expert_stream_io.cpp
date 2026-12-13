// The expert streamer's reads: the lanes, one slice read, and the two load paths (serial and
// overlap) that stage a layer's routed experts and publish their reads.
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

// Pause beats a waiter spins on a slice's ready flag before it sleeps: a slice usually lands within
// microseconds, and a sleep costs a syscall on both sides.
constexpr int k_ready_spin = 256;

using clock_t_ = std::chrono::steady_clock;

bool ExpertStreamSource::reopen_readers() {
    std::lock_guard<std::mutex> lk(io_mtx_);
    if (!jobs_.empty() || !spec_jobs_.empty()) {
        log_printf(LogLevel::Error, "reopen_readers refused: reads are queued");
        return false;
    }
    bool ok = true;
    for (auto & r : readers_)
        ok = r->reopen() && ok;
    return dense_.reopen_readers() && ok;
}

// ── one aligned slice read on a lane ────────────────────────────────────────────────
// The bytes come from the reader; this wraps it with the domain the reader must not know about — the
// per-read I/O trace that attributes a read to its (layer, expert, projection). Latency is timed here
// so the row carries this read's own cost, not the reader's running total.
bool ExpertStreamSource::read_slice(int lane, const IoJob & j) {
    if (j.nbytes == 0) return true;
    const auto t0 = clock_t_::now();
    const long long window = readers_[(size_t) j.file]->read(lane, j.dst, j.off, j.nbytes);
    if (window < 0) return false;

    if (io_trace_on_) {
        const uint64_t lat_ns = (uint64_t) clock::ns_since(t0);
        IoTraceRow r;
        r.layer = j.layer;
        r.expert = j.expert;
        r.proj = (int8_t) j.proj;
        r.lane = (int8_t) lane;
        r.spec = j.spec;
        r.offset = j.off;
        r.req_bytes = j.nbytes;
        r.read_bytes = (uint64_t) window; // the aligned window pulled — what bandwidth is judged against
        r.latency_ns = lat_ns;
        std::lock_guard<std::mutex> lk(io_trace_mtx_);
        io_trace_rows_.push_back(r);
    }
    return true;
}

void ExpertStreamSource::set_io_trace(bool on) {
    std::lock_guard<std::mutex> lk(io_trace_mtx_);
    io_trace_on_ = on;
    io_trace_rows_.clear();
}

void ExpertStreamSource::take_io_trace_rows(std::vector<IoTraceRow> & out) {
    std::lock_guard<std::mutex> lk(io_trace_mtx_);
    out.swap(io_trace_rows_);
    io_trace_rows_.clear();
}

void ExpertStreamSource::io_drain(int lane, uint64_t my_gen) {
    for (;;) {
        IoJob j;
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            if (batch_gen_ != my_gen || next_idx_ >= batch_njobs_) return;
            // Copy under the lock: a two-wave publish appends to jobs_ mid-batch, and a vector
            // that reallocates would leave a reference taken here dangling.
            j = jobs_[next_idx_++];
        }
        if (!read_slice(lane, j)) {
            io_err_.store(true);
            if (overlap_) fatal_.store(true, std::memory_order_release);
        }
        // Overlap: publish this expert's readiness (batch_flag_gen_ is the async_gen_ of the
        // in-flight batch, fixed until it fully drains) and wake any compute thread blocked on
        // it. Notify even on failure so a straggler wakes and observes fatal_ instead of hanging.
        if (j.flag >= 0) {
            // Publish first, then look for waiters. on_expert_ready registers itself before its own
            // last look at the flag, and both operations are seq_cst, so the two cannot miss each
            // other: either the compute thread sees the flag and never sleeps, or it is counted here
            // and gets woken. With nobody waiting — the common case, since a slice usually lands
            // inside the spin — this costs one atomic load instead of a mutex plus a notify_all that
            // woke EVERY compute thread blocked on ANY expert to re-check its own predicate.
            ready_[(size_t) j.flag].gen.store(batch_flag_gen_, std::memory_order_seq_cst);
            if (ready_waiters_.load(std::memory_order_seq_cst) != 0) {
                std::lock_guard<std::mutex> lk(ready_mtx_);
                ready_cv_.notify_all();
            }
        }
        std::lock_guard<std::mutex> lk(io_mtx_);
        if (++done_cnt_ == batch_njobs_) io_cv_done_.notify_all();
    }
}

void ExpertStreamSource::io_worker(int lane) {
    uint64_t seen = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(io_mtx_);
            // `next_idx_ < batch_njobs_` admits a batch that GREW in the same generation (a
            // two-wave publish): a worker that drained wave one and left has seen == batch_gen_,
            // so the gen comparison alone would never bring it back for wave two.
            io_cv_.wait(lk, [&] {
                return io_stop_ || (lane == 0 && lane0_stop_) || batch_gen_ > seen || next_idx_ < batch_njobs_ ||
                       spec_next_ < spec_jobs_.size();
            });
            if (io_stop_ || (lane == 0 && lane0_stop_)) return;
        }
        uint64_t g;
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            g = batch_gen_;
        }
        if (g > seen) seen = g;
        // Real batch first — it is latency-critical. With nothing (left) to drain this returns
        // on its first lock, so calling it on a spec-only wake costs one mutex round.
        io_drain(lane, seen);
        // Then use spare capacity on queued speculative reads, yielding the moment a real batch
        // arrives (drain_spec bails when batch_gen_ advances past this worker's `seen`).
        drain_spec(lane, seen);
    }
}

ExpertStreamSource::IoJob
ExpertStreamSource::slice_job(void * base, int il, int e, int p, int32_t flag, uint8_t spec) const {
    const ExpertTensorRef & r = layers_[il].proj[p];
    const uint64_t slice = r.nb2;
    return {(char *) base + (uint64_t) e * slice,
            r.file_off + (uint64_t) e * slice,
            slice,
            flag,
            (int16_t) r.file_idx,
            e,
            (int16_t) il,
            (int8_t) p,
            spec};
}

void ExpertStreamSource::collect_unique(const int32_t * ids, int n_ids) {
    std::fill(seen_.begin(), seen_.end(), (uint8_t) 0);
    staged_.clear();
    for (int i = 0; i < n_ids; ++i) {
        const int e = routed_expert(ids, i);
        if (e < 0 || e >= n_expert_ || seen_[e]) continue;
        seen_[e] = 1;
        staged_.push_back(e);
    }
    if (load_all_) {
        for (int e = 0; e < n_expert_; ++e) {
            if (seen_[e]) continue;
            seen_[e] = 1;
            staged_.push_back(e);
        }
    }
    std::sort(staged_.begin(), staged_.end());
}

uint64_t ExpertStreamSource::publish_batch(size_t njobs, std::optional<uint32_t> flag_gen) {
    uint64_t g;
    {
        std::lock_guard<std::mutex> lk(io_mtx_);
        batch_njobs_ = njobs;
        next_idx_ = 0;
        done_cnt_ = 0;
        io_err_.store(false);
        if (flag_gen) batch_flag_gen_ = *flag_gen;
        g = ++batch_gen_;
    }
    io_cv_.notify_all();
    return g;
}

// ── load: stage routed experts, read the batch, evict cold entries to budget ────────
bool ExpertStreamSource::load_layer(int il, const int32_t * ids, int n_ids) {
    // dt:tok.load
    if (!active_ || il < 0 || il >= n_layer_ || !layers_[il].bound || !ids || n_ids <= 0) return false;
    freq_pass_check(il);
    if (overlap_) return load_layer_async(il, ids, n_ids);
    // A load that failed is the end of the run, as on the overlap path: the entries it staged are
    // already counted resident (touch_entry) and their slices were never read, so a later token
    // would be served them as hits. The session's abort callback reads the flag and stops the graph
    // this layer's matmul belongs to; nothing downstream reads a slot nobody filled.
    if (fatal_.load(std::memory_order_acquire)) return false;
    const auto failed = [&] {
        fatal_.store(true, std::memory_order_release);
        return false;
    };
    LayerExperts & L = layers_[il];
    cgen_++;
    // A wide graph is a prefill; a decode or a speculative verify window is far narrower.
    // dt:tok.load.cold
    cold_batch_ = prefill_cold_ && cache_max_ && top_k_ > 0 && n_ids >= top_k_ * cold_min_tokens_;
    jobs_.clear();

    // Cache-management work (vm commit + LRU bookkeeping, then eviction below) is timed into
    // mgmt_ns_ so the metrics can split it out of the compute residual instead of hiding it there.
    const auto tm0 = clock_t_::now();

    settle_offers();

    // Integrate / discard any speculative prefetch before this layer's real staging touches the
    // cache. After this returns no spec read is in flight and completed ones are resident hits. The
    // budget is fixed for the run (auto sizes it once at init), so there is nothing to resize here.
    if (cache_max_) quiesce_spec(spec_adopt_ ? il : -1);

    auto stage = [&](int e) -> bool {
        // dt:tok.load.stage
        if (cache_max_ == 0) {
            for (int p = 0; p < ExpertLayout::max_slots; ++p) {
                const uint64_t slice = L.proj[p].nb2;
                if (slice == 0) continue; // absent slot in a fused layout
                jobs_.push_back(slice_job(slot_[p], il, e, p, -1, 0));
            }
            return true;
        }
        bool hit = false;
        if (!touch_entry(il, e, hit)) return false;
        if (hit) return true;
        // A miss: emit this expert's reads, expert-major. The drain below waits on them all, so the
        // order only has to be complete, not clever — unlike the overlap path, where it feeds a
        // kernel that is already blocking.
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            const uint64_t slice = L.proj[p].nb2;
            if (slice == 0) continue; // absent slot in a fused layout
            jobs_.push_back(slice_job(lbuf_[p][il], il, e, p, -1, 0));
        }
        return true;
    };

    std::fill(seen_.begin(), seen_.end(), (uint8_t) 0);
    int n_unique = 0;
    for (int i = 0; i < n_ids; ++i) {
        const int e = routed_expert(ids, i);
        if (e < 0 || e >= n_expert_) continue;
        if (seen_[e]) {
            // Already staged in this batch: still promote so the LRU order reflects the LAST
            // token that used this expert (ids arrive token-major), not its first touch — this
            // keeps the prompt tail's experts hot across prefill. Reads are scheduled only once
            // (the seen_ guard below), so this is bookkeeping only. The router's own top-k ids are
            // distinct, so in decode (n=1) this used to be unreachable — but cache-aware dropping
            // repoints a dropped slot's id at the routing's top expert, which makes duplicates the
            // normal case there. Promoting the same entry twice is idempotent, so it stays correct.
            if (cache_max_) {
                const int32_t id = il * n_expert_ + e;
                if (cold_gen_[id] != cgen_) {
                    lru_unlink(id);
                    lru_push_front(id);
                }
            }
            continue;
        }
        seen_[e] = 1;
        ++n_unique;
        if (!stage(e)) return failed();
    }
    if (load_all_) {
        for (int e = 0; e < n_expert_; ++e) {
            if (seen_[e]) continue;
            seen_[e] = 1;
            ++n_unique;
            if (!stage(e)) return failed();
        }
    }
    account_demand(il, n_unique);
    maybe_sample_dense();

    const size_t njobs = jobs_.size();
    mgmt_ns_.fetch_add((long long) clock::ns_since(tm0));
    const auto t0 = clock_t_::now();
    // dt:tok.load.read
    if (io_threads_ <= 1 || njobs <= 1) {
        for (size_t i = 0; i < njobs; ++i) {
            const IoJob & j = jobs_[i];
            if (!read_slice(0, j)) return failed();
        }
    } else {
        const uint64_t my_gen = publish_batch(njobs);
        io_drain(0, my_gen);
        {
            std::unique_lock<std::mutex> lk(io_mtx_);
            io_cv_done_.wait(lk, [&] { return done_cnt_ == njobs || io_stop_; });
        }
        if (io_err_.load()) return failed();
    }
    read_ns_.fetch_add((long long) clock::ns_since(t0));

    if (cache_max_) {
        const auto te0 = clock_t_::now();
        regrow_for_load();
        evict_to_budget(/*spare_current=*/true);
        mgmt_ns_.fetch_add((long long) clock::ns_since(te0));
    }
    return true;
}

// ── overlap load: publish the routed reads, mark readiness, return without waiting ──────
//
// The bookkeeping is identical to the serial path but split in two: cache/LRU accounting is
// per-EXPERT (a hit resolves all of an expert's projections at once), while the jobs are
// emitted PROJECTION-MAJOR (all gate slices, then all up, then all down). mul_mat_id consumes
// the projections in that order, so projection-major reads feed the kernel roughly in the
// order it blocks on them, minimising stalls. Correctness does not depend on the order — the
// readiness flags gate each expert regardless — only latency does.
bool ExpertStreamSource::load_layer_async(int il, const int32_t * ids, int n_ids) {
    LayerExperts & L = layers_[il];

    // 1. Drain the previous batch fully before reusing jobs_/the flags. This is the eviction
    //    safety guarantee (no worker still reading an about-to-be-evicted page) and it covers
    //    load_all, whose surplus jobs no hook ever waits on. Serial's epilogue waited here too.
    {
        const auto tw0 = clock_t_::now();
        std::unique_lock<std::mutex> lk(io_mtx_);
        io_cv_done_.wait(lk, [&] { return done_cnt_ == batch_njobs_ || io_stop_; });
        drain_wait_ns_ += (long long) clock::ns_since(tw0);
    }
    if (fatal_.load(std::memory_order_acquire)) return false;

    // Cache-management work below (dedup/sort, vm commit, LRU bookkeeping and the eviction at
    // the end) runs on the eval thread and would otherwise hide inside the compute residual. Time
    // it into mgmt_ns_ so the metrics can surface it. The drain wait above is I/O, not mgmt.
    const auto tm0 = clock_t_::now();

    // Integrate / discard speculative prefetch before this layer's real staging (the previous
    // batch is already drained above, so this only waits on in-flight spec reads). The budget is
    // fixed for the run, so there is nothing to resize here.
    if (cache_max_) quiesce_spec(spec_adopt_ ? il : -1);

    // 2. New generation for this layer. A flag counts as ready only once its gen matches.
    const uint32_t gen = async_gen_.fetch_add(1, std::memory_order_relaxed) + 1;
    cur_il_.store(il, std::memory_order_relaxed);
    cgen_++;
    // A wide graph is a prefill; a decode or a speculative verify window is far narrower.
    cold_batch_ = prefill_cold_ && cache_max_ && top_k_ > 0 && n_ids >= top_k_ * cold_min_tokens_;
    jobs_.clear();
    settle_offers();

    auto mark_ready = [&](int p, int e) {
        ready_[(size_t) p * (size_t) n_expert_ + (size_t) e].gen.store(gen, std::memory_order_release);
    };

    // 3a. Dedup + sort ascending (matches the hook's ascending expert visitation order).
    collect_unique(ids, n_ids);
    account_demand(il, (int) staged_.size());
    maybe_sample_dense();

    bool published = false; // a two-wave batch publishes inside the staging branch

    if (cache_max_ == 0) {
        // Cache off: every (projection, expert) is a fresh read into the shared full-size slot
        // at its canonical offset e*slice. Emit projection-major.
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            const uint64_t slice = L.proj[p].nb2;
            if (slice == 0) continue; // absent slot in a fused layout
            for (int e : staged_) {
                const int32_t flag = (int32_t) ((size_t) p * (size_t) n_expert_ + (size_t) e);
                jobs_.push_back(slice_job(slot_[p], il, e, p, flag, 0));
            }
        }
    } else {
        // Cache on: per-expert LRU bookkeeping (hit → mark all projections ready now; miss →
        // commit the pages and remember it). Then emit the misses' jobs projection-major.
        //
        // Two-wave publish (#118): normally no lane can start reading until every miss took up
        // to three page-commit syscalls — bookkeeping sitting in front of the first byte of I/O,
        // on the latency-to-first-slice path. With two_wave_, only the FIRST present projection
        // (the one mul_mat_id blocks on first) is committed up front; its jobs publish
        // immediately, and the remaining projections are committed and appended while the lanes
        // already read. io_drain copies jobs under the lock and the worker wait predicate admits
        // a grown batch, so appending mid-generation is safe.
        const int p0 = [&] {
            for (int p = 0; p < ExpertLayout::max_slots; ++p)
                if (L.proj[p].nb2) return p;
            return -1;
        }();
        // dt:tok.load.async
        const bool two_wave = two_wave_ && !load_all_ && p0 >= 0;
        seen_.assign(seen_.size(), 0); // reuse as a per-staged miss marker keyed by expert
        for (int e : staged_) {
            bool hit = false;
            // promote=false: the token-major loop below re-orders every touched id anyway, so a
            // hit-path LRU move here was k wasted pointer operations per layer per token.
            if (!touch_entry(il, e, hit, /*promote=*/false, two_wave ? p0 : -1)) {
                // Nothing waits on a flag we will never publish: abort the graph instead.
                fatal_.store(true, std::memory_order_release);
                return false;
            }
            if (hit) { // resolved without a read — release every projection's waiter now
                for (int p = 0; p < ExpertLayout::max_slots; ++p)
                    if (L.proj[p].nb2) mark_ready(p, e);
                continue;
            }
            seen_[e] = 1; // this expert missed → its projections need reads
        }
        auto emit_proj = [&](int p) {
            const uint64_t slice = L.proj[p].nb2;
            if (slice == 0) return;
            for (int e : staged_) {
                if (!seen_[e]) continue; // cache hit, already marked ready
                const int32_t flag = (int32_t) ((size_t) p * (size_t) n_expert_ + (size_t) e);
                jobs_.push_back(slice_job(lbuf_[p][il], il, e, p, flag, 0));
            }
        };
        if (!two_wave) {
            for (int p = 0; p < ExpertLayout::max_slots; ++p)
                emit_proj(p);
        } else {
            // Wave one: the first projection's jobs, published before anything else is committed.
            emit_proj(p0);
            publish_batch(jobs_.size(), gen);
            published = true;
            // Wave two: commit the remaining projections' pages, then append their jobs. A commit
            // failure here is after wave one published, so waiters may already be blocked on
            // flags this batch will now never flip — go fatal and wake them to observe it.
            for (int e : staged_) {
                if (!seen_[e]) continue;
                for (int p = 0; p < ExpertLayout::max_slots; ++p) {
                    if (p == p0) continue;
                    if (!commit_proj_pages(il, e, p)) {
                        fatal_.store(true, std::memory_order_release);
                        {
                            std::lock_guard<std::mutex> lk(ready_mtx_);
                            ready_cv_.notify_all();
                        }
                        return false;
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lk(io_mtx_);
                for (int p = 0; p < ExpertLayout::max_slots; ++p)
                    if (p != p0) emit_proj(p);
                batch_njobs_ = jobs_.size();
            }
            io_cv_.notify_all();
        }

        // Promote every touched expert in raw id order (token-major) so the LRU order reflects
        // the LAST token that used it, not the sorted/first-touch order staged_ imposes — this
        // keeps the prompt tail's experts hot across prefill. This loop is the ONLY promotion on
        // this path (touch_entry above runs with promote=false).
        // Skipped in load_all (everything is resident, so LRU order is meaningless).
        //
        // The cvalid guard is load-bearing, not defensive: an ADOPTED-PENDING expert (route-ahead)
        // was deliberately never staged, so it is not in the LRU — and lru_unlink on a node whose
        // prev/next are both -1 rewrites chead_/ctail_ to -1, orphaning every linked entry in one
        // call. That was this feature's second segfault: the next push_front made the pending
        // entry the LIST, eviction took it (decommitting pages its reads were still filling), and
        // the orphaned entries could never be evicted again. A pending expert needs no promotion:
        // it enters the LRU at integration, and its first real hit promotes it then.
        if (!load_all_) {
            for (int i = 0; i < n_ids; ++i) {
                const int e = ids[i];
                if (e < 0 || e >= n_expert_) continue;
                const int32_t id = il * n_expert_ + e;
                if (!cvalid_[id]) continue;
                if (cold_gen_[id] == cgen_) continue; // entered cold by this prefill batch
                lru_unlink(id);
                lru_push_front(id);
            }
        }
    }

    // 4. Publish the batch and return immediately — no drain. Workers fill the slices and
    //    flip the flags as they go; the compute threads block on those flags via the hook.
    //    (A two-wave batch already published both waves inside the staging branch.)
    if (!published) publish_batch(jobs_.size(), gen);

    // 5. Evict cold entries to budget. Safe to run concurrently with this batch's reads: step 1
    //    guaranteed no stale in-flight jobs, and current-gen entries (cstamp_ == cgen_) — the
    //    ones just staged — are never chosen, so eviction only releases pages nobody is reading.
    if (cache_max_) {
        regrow_for_load();
        evict_to_budget(/*spare_current=*/true);
    }
    mgmt_ns_.fetch_add((long long) clock::ns_since(tm0));
    return true;
}

// Static trampoline for the process-global fork hook → member.
void ExpertStreamSource::c_expert_ready(const ggml_tensor * src0, int expert, void * user_data) {
    static_cast<ExpertStreamSource *>(user_data)->on_expert_ready(src0, expert);
}

// Called from EVERY compute thread, for each routed expert, before it reads that expert's rows.
// Blocks until the expert's slice for the layer in flight is resident (or the run goes fatal).
void ExpertStreamSource::on_expert_ready(const ggml_tensor * src0, int expert) {
    const void * key = (const void *) src0;
    auto it = std::lower_bound(texp_.begin(), texp_.end(), key,
                               [](const std::pair<const void *, uint32_t> & a, const void * k) { return a.first < k; });
    if (it == texp_.end() || it->first != key) return; // not one of our streamed expert tensors
    const uint32_t packed = it->second;
    const int il = (int) (packed >> 8);
    const int p = (int) (packed & 0xff);
    // Graph order guarantees exactly one layer's experts are staged at a time. A mismatch means
    // the kernel is asking for a layer we did not stage — fail fast rather than wait forever.
    if (il != cur_il_.load(std::memory_order_relaxed) || expert < 0 || expert >= n_expert_) {
        fatal_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(ready_mtx_);
            ready_cv_.notify_all();
        }
        return;
    }
    const size_t idx = (size_t) p * (size_t) n_expert_ + (size_t) expert;
    const uint32_t want = async_gen_.load(std::memory_order_relaxed);
    if (ready_[idx].gen.load(std::memory_order_acquire) == want) return; // already resident

    // The stall interval opens the moment the need is unmet — before the spin, since the spin is
    // already waiting — and closes on whichever exit this thread takes. Union accounting, not a
    // per-thread sum: see StallUnion.
    stall_union_.enter();
    // Short spin first: a slice usually lands within microseconds, cheaper than a syscall. The
    // beat is a pause instruction, not yield() — 2048 yields burnt up to a millisecond of
    // sched_yield churn per genuinely slow slice, stealing CPU from the I/O lanes and the
    // sibling compute threads that would have finished the slice sooner.
    for (int s = 0; s < k_ready_spin; ++s) {
        if (ready_[idx].gen.load(std::memory_order_acquire) == want || fatal_.load(std::memory_order_acquire)) {
            stall_union_.exit();
            return;
        }
        pio::cpu_relax(); // a pause instruction, not the scheduler: see the loop's comment
    }
    // Register as a waiter BEFORE the last look at the flag. The publisher sets the flag before it
    // reads this count, and both sides are seq_cst, so one of the two must observe the other: either
    // the flag is already set here and this thread never sleeps, or the publisher sees a non-zero
    // count and notifies. That is what lets io_drain skip the mutex and the notify_all when no
    // compute thread is blocked, which is the usual case.
    ready_waiters_.fetch_add(1, std::memory_order_seq_cst);
    if (ready_[idx].gen.load(std::memory_order_seq_cst) != want && !fatal_.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lk(ready_mtx_);
        ready_cv_.wait(lk, [&] {
            return ready_[idx].gen.load(std::memory_order_acquire) == want || fatal_.load(std::memory_order_acquire);
        });
    }
    ready_waiters_.fetch_sub(1, std::memory_order_seq_cst);
    stall_union_.exit();
}

} // namespace bmoe
