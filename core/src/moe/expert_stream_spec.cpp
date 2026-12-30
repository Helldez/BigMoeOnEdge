// The expert streamer's speculative reads: prefetch queues them, idle lanes drain them, and the
// next real load integrates, adopts or cancels them. See docs/prefetch.md.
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

using clock_t_ = std::chrono::steady_clock;

// Prefetch: on the eval thread, commit pages and enqueue speculative per-projection reads for the
// given experts of layer il. LRU-safe (same thread as load_layer); workers only read the bytes.
void ExpertStreamSource::prefetch(int il, const int32_t * ids, int n_ids) {
    if (!active_ || cache_max_ == 0 || il < 0 || il >= n_layer_ || !layers_[il].bound || !ids || n_ids <= 0) return;
    const LayerExperts & L = layers_[il];
    bool any = false;

    // Stage each expert's jobs locally and publish them only once ALL of its projections have been
    // committed. Pushing them as they were built meant a commit failure mid-expert could leave jobs
    // queued for an entry whose spec_remaining_ was never set: a worker would then decrement it from
    // zero, the entry could never reach zero to complete, the quiesce would never see it in
    // spec_touched_ to release, and the `!= 0` guard above would skip that expert's speculation for
    // the rest of the run. One failure, permanent damage — in exactly the low-memory situation this
    // path exists to degrade gracefully in.
    //
    // Committing before taking io_mtx_ matters for the same call: prefetch runs on the eval thread
    // right after a real batch was published, so holding the mutex across a syscall per projection
    // stalls the lanes trying to pull real read indices out of it. The pages are the eval thread's
    // to commit — no worker touches them until the jobs below exist.
    std::vector<IoJob> & staged = spec_stage_;
    std::vector<int32_t> & staged_ids = spec_stage_ids_;
    std::vector<int> & staged_counts = spec_stage_counts_;
    staged.clear();
    staged_ids.clear();
    staged_counts.clear();

    // Filter under ONE lock, not one per expert. This runs on the eval thread while every I/O lane
    // is taking the same mutex to pull its next read index, and a blocked eval thread is a
    // descheduled compute thread: measured on a phone, the per-expert acquisition was part of ~120
    // acquisitions per token that cost ~600 ms of wall (the same run with a single lane, hence no
    // contention, spent a quarter of the compute time on identical work).
    std::vector<int32_t> & cand = spec_cand_;
    cand.clear();
    {
        std::lock_guard<std::mutex> lk(io_mtx_);
        for (int i = 0; i < n_ids; ++i) {
            const int e = ids[i];
            if (e < 0 || e >= n_expert_) continue;
            const int32_t id = il * n_expert_ + e;
            // dt:tok.prefetch
            if (cvalid_[id] || spec_remaining_[id] != 0) continue; // already resident or already queued
            cand.push_back(e);
        }
    }
    for (int e : cand) {
        const int32_t id = il * n_expert_ + e;
        const size_t mark = staged.size();
        int njobs = 0;
        bool ok = true;
        for (int p = 0; p < ExpertLayout::max_slots; ++p) {
            const uint64_t slice = L.proj[p].nb2;
            if (slice == 0) continue;
            if (!commit_slice(il, e, p)) { // low on memory — stop quietly
                ok = false;
                break;
            }
            staged.push_back(slice_job(lbuf_[p][il], il, e, p, id, /*spec*/ 1));
            ++njobs;
        }
        if (!ok) {
            // Hand back what this expert already committed and drop its jobs: an entry is queued
            // whole or not at all.
            staged.resize(mark);
            release_entry_pages(id);
            break;
        }
        if (njobs == 0) continue;
        if (ever_evicted_[id]) ++rereads_; // same accounting on the speculative path
        staged_ids.push_back(id);
        staged_counts.push_back(njobs);
        any = true;
    }
    if (!any) return;

    std::lock_guard<std::mutex> lk(io_mtx_);
    for (size_t s = 0; s < staged_ids.size(); ++s) {
        spec_remaining_[staged_ids[s]] = staged_counts[s];
        spec_touched_.push_back(staged_ids[s]);
    }
    spec_jobs_.insert(spec_jobs_.end(), staged.begin(), staged.end());
    if (prefetch_sync_) {
        // Test path: read the queued slices now on lane 0 (free on the eval thread in serial mode),
        // so the next quiesce integrates them deterministically. Mirrors drain_spec's accounting.
        for (;;) {
            IoJob j;
            uint64_t g;
            if (spec_next_ >= spec_jobs_.size()) break;
            g = spec_gen_;
            j = spec_jobs_[spec_next_++];
            ++spec_inflight_;
            const bool ok = read_slice(0, j);
            if (ok && g == spec_gen_) {
                spec_read_bytes_.fetch_add((long long) j.nbytes);
                if (--spec_remaining_[j.flag] == 0) {
                    spec_done_.push_back(j.flag);
                    spec_done_pending_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            --spec_inflight_;
        }
        return;
    }
    io_cv_.notify_all();
}

// Drain queued speculative reads on an idle lane. Bails as soon as a real batch this worker has
// not served appears, so speculation never delays real work. A completed entry (all projections
// read under the current spec generation) is handed to the eval thread via spec_done_.
void ExpertStreamSource::drain_spec(int lane, uint64_t worker_seen) {
    for (;;) {
        IoJob j;
        uint64_t g;
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            // Shutting down, real work waiting, or lane 0 handed back to the eval thread.
            if (io_stop_ || batch_gen_ > worker_seen || (lane == 0 && lane0_stop_)) return;
            if (spec_next_ >= spec_jobs_.size()) return;
            g = spec_gen_;
            j = spec_jobs_[spec_next_++];
            ++spec_inflight_;
        }
        const bool ok = read_slice(lane, j);
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            if (ok && g == spec_gen_) { // ignore reads from a cancelled round
                spec_read_bytes_.fetch_add((long long) j.nbytes);
                if (spec_remaining_[j.flag] > 0 && --spec_remaining_[j.flag] == 0) {
                    spec_done_.push_back(j.flag);
                    spec_done_pending_.fetch_add(1, std::memory_order_relaxed);
                    // The adoption wait watches per-entry counters, not just the in-flight count.
                    io_cv_done_.notify_all();
                }
            } else if (!ok && spec_adopt_) {
                // Forget-on-failure: zeroing the counter keeps the adoption wait from parking
                // forever, and !cvalid means a later demand read re-buys the entry.
                spec_remaining_[j.flag] = 0;
                io_cv_done_.notify_all();
            }
            if (--spec_inflight_ == 0) io_cv_done_.notify_all();
        }
    }
}

// Quiesce speculation before real staging: cancel queued reads, wait out in-flight ones, then on
// this (eval) thread integrate every fully-read entry into the cache and release the rest. All LRU
// mutation happens here, single-threaded, so it never races the real staging that follows.
void ExpertStreamSource::quiesce_spec(int adopt_il) {
    // Adoption (route-ahead only): the layer about to stage COMMITTED to the ids its speculation
    // was issued for, so its queued spec reads are not bets to discard — they are the layer's own
    // demand reads, already staged and possibly partly done. Keep exactly those, drop the rest of
    // the queue, and FINISH them here (this thread drains alongside any idle lane) before the
    // normal quiesce below integrates them as resident entries — which the staging then sees as
    // hits, so no byte is read twice. Without this, a committed layer's in-flight speculation was
    // released at its own load and re-read on demand: measured on the host at depth 2, every
    // early read was wasted that way (0% useful, double flash per token). The generation is NOT
    // bumped before the drain — bumping is what disowns reads, and these are being adopted.
    // Adoption (route-ahead only): under a committed routing, EVERY job in the spec queue is a
    // read some layer will demand verbatim — the loading layer's own jobs are its demand reads
    // already staged, and the other layers' jobs are demand reads a few callbacks early. So
    // nothing is cancelled: the loading layer's jobs move to the front and are finished now,
    // completed entries integrate, and everything else stays queued for the idle lanes. The
    // destructive quiesce below (cancel, disown, release) remains the right treatment for the
    // guessing predictors, whose queue really is bets. Measured before this branch existed: at
    // depth 2 every early read was destroyed — by the intervening load's quiesce or by the
    // settle preceding each issue — for 0% useful and double flash per token.
    // dt:tok.spec.quiesce
    if (spec_adopt_ && adopt_il >= 0) {
        std::vector<int32_t> & adopt = spec_adopt_ids_;
        adopt.clear();
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            std::stable_partition(spec_jobs_.begin() + (ptrdiff_t) spec_next_, spec_jobs_.end(),
                                  [&](const IoJob & j) { return j.layer == (int16_t) adopt_il; });
            for (int32_t id : spec_touched_)
                if (id / n_expert_ == adopt_il && spec_remaining_[id] != 0) adopt.push_back(id);
            // Without the full quiesce ever running, spec_touched_ would grow for the whole
            // session; entries fully settled need no release sweep, so drop them here.
            spec_touched_.erase(std::remove_if(spec_touched_.begin(), spec_touched_.end(),
                                               [&](int32_t id) { return spec_remaining_[id] == 0; }),
                                spec_touched_.end());
        }
        if (!adopt.empty()) {
            io_cv_.notify_all(); // idle worker lanes take the queue
            // Serially, lane 0 belongs to this thread, so it reads its own layer's jobs alongside
            // the workers; under overlap every lane is a worker and the eval thread must not
            // touch a reader — doing so raced worker 0 on one reader and fed the matmul
            // corrupted slices (first symptom: the routing agreeing BETTER with its own
            // prediction, garbage states drifting toward whatever the perturbed layers produce).
            //
            // Then WAIT for the loading layer's own entries, in both modes — measured, not
            // assumed: a no-wait variant that skipped these entries at staging and published
            // per-expert readiness from the completing reads was built and benchmarked, and it
            // LOST (5.8 vs 6.6 tok/s on the host at depth 2). Late integration enters the
            // entries cold, the eviction churns them, and the per-expert stalls it trades this
            // wait for cost more than the wait — which is short by construction, because these
            // jobs started a layer or more ago.
            if (!overlap_) drain_adopted(adopt_il);
            const auto tw0 = clock_t_::now();
            {
                std::unique_lock<std::mutex> lk(io_mtx_);
                io_cv_done_.wait(lk, [&] {
                    if (io_stop_) return true;
                    for (int32_t id : adopt)
                        if (spec_remaining_[id] != 0) return false;
                    return true;
                });
            }
            adopt_wait_ns_ += (long long) clock::ns_since(tw0);
        }
        spec_integrate_done();
        return;
    }
    std::vector<int32_t> done, touched;
    {
        std::unique_lock<std::mutex> lk(io_mtx_);
        ++spec_gen_; // cancel queued-but-unstarted reads and disown in-flight ones on completion
        spec_jobs_.clear();
        spec_next_ = 0;
        io_cv_done_.wait(lk, [&] { return spec_inflight_ == 0 || io_stop_; });
        done.swap(spec_done_);
        spec_done_pending_.store(0, std::memory_order_relaxed);
        touched.swap(spec_touched_);
    }
    // Integrate completed entries (all projections resident) into the LRU cache.
    for (int32_t id : done) {
        if (spec_remaining_[id] != 0 || cvalid_[id]) { // incomplete, or a real read already took it
            spec_remaining_[id] = 0;
            continue;
        }
        cvalid_[id] = 1;
        cspec_[id] = 1;  // speculative until a real lookup hits it (then counted useful)
        cstamp_[id] = 0; // not used this generation → evictable if the budget is tight
        cresident_ += entry_bytes(id / n_expert_);
        disc_.used(id, cgen_);
        lru_push_back(id); // cold end: a mispredicted expert is reclaimed before any demanded one
        spec_experts_.fetch_add(1);
    }
    // Release pages of entries that never finished (a cancelled or failed read).
    for (int32_t id : touched) {
        if (spec_remaining_[id] == 0) continue; // completed above (or already integrated)
        release_entry_pages(id);
        spec_remaining_[id] = 0;
    }
}

void ExpertStreamSource::settle_spec() {
    // Only the LRU path speculates, so mirror load_layer's own guard. Running the quiesce here
    // makes the one inside the load_layer that follows a cheap no-op: nothing left queued, and
    // nothing in flight. The cost is that its time lands outside the mgmt_ns_ window — which is
    // why a traced run is not a benchmark run.
    //
    // Under route-ahead the destructive settle would be a saboteur, not a bookkeeper: the hook
    // settles right before every issue, so the full quiesce here cancelled the future layers'
    // committed reads one callback before their load could adopt them. Integrate-only instead.
    if (!active_ || cache_max_ == 0) return;
    if (spec_adopt_) {
        // Cheap exit without touching the lanes' mutex: this runs before every route-ahead issue
        // (40 times a token) and usually has nothing to integrate. spec_done_pending_ is the
        // publisher's own count, so a relaxed read either sees work — and we take the lock — or
        // races a completion we will pick up at the next issue microseconds later.
        if (spec_done_pending_.load(std::memory_order_relaxed) != 0) spec_integrate_done();
    } else {
        quiesce_spec();
    }
}

// Integrate every completed speculative entry into the LRU cache, cancelling nothing — the
// route-ahead settle. Eval-thread only (LRU mutation), like the quiesce that subsumes it.
void ExpertStreamSource::spec_integrate_done() {
    std::vector<int32_t> & done = spec_done_scratch_;
    done.clear();
    {
        // BOTH eligibility guards run under io_mtx_, exactly as the destructive integrate runs
        // its own, and the remaining check is load-bearing: a completion can land in spec_done_
        // concurrently with (and just before) an issue that re-stages the same entry, and
        // integrating that stale completion would push an entry with LIVE queued jobs into the
        // LRU — the eviction then decommits pages a lane is about to write, which was this
        // feature's one segfault. The stale id is simply dropped; the new round's own completion
        // re-pushes it. After this snapshot the check cannot rot: re-staging happens only on
        // this same (eval) thread.
        std::lock_guard<std::mutex> lk(io_mtx_);
        for (int32_t id : spec_done_)
            if (!cvalid_[id] && spec_remaining_[id] == 0) done.push_back(id);
        spec_done_.clear();
        spec_done_pending_.store(0, std::memory_order_relaxed);
    }
    for (int32_t id : done) {
        cvalid_[id] = 1;
        cspec_[id] = 1;  // speculative until a real lookup hits it (then counted useful)
        cstamp_[id] = 0; // not used this generation → evictable if the budget is tight
        cresident_ += entry_bytes(id / n_expert_);
        disc_.used(id, cgen_);
        // Cold end for a GUESS (a mispredicted expert should be the first thing reclaimed) — but
        // under route-ahead there are no guesses: every integrated entry is a read some layer
        // COMMITTED to, at most N layers from being routed. Entering it cold handed it to the
        // very evictions of the intervening layers' loads, and on a device whose cache runs at
        // capacity that destroyed the entries before use and re-bought them on demand — a
        // perfect prefetch paying its bytes twice (measured: +34% read/token, drop off). A
        // committed read enters HOT; its own routing arrives to promote it within N layers
        // anyway.
        if (spec_adopt_) {
            lru_push_front(id);
            freq_touch(id); // committed: as hot as the use it was read for
        } else {
            lru_push_back(id);
        }
        spec_experts_.fetch_add(1);
    }
}

// Serial-mode helper for adoption: this thread owns lane 0, so it reads the loading layer's own
// adopted jobs — which sit at the front after the partition — and stops at the first job that
// belongs to a future layer, which stays queued for the worker lanes' idle time.
void ExpertStreamSource::drain_adopted(int adopt_il) {
    for (;;) {
        IoJob j;
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            if (spec_next_ >= spec_jobs_.size() || spec_jobs_[spec_next_].layer != (int16_t) adopt_il) return;
            j = spec_jobs_[spec_next_++];
            ++spec_inflight_;
        }
        const bool ok = read_slice(0, j);
        {
            std::lock_guard<std::mutex> lk(io_mtx_);
            if (ok) {
                spec_read_bytes_.fetch_add((long long) j.nbytes);
                if (spec_remaining_[j.flag] > 0 && --spec_remaining_[j.flag] == 0) {
                    spec_done_.push_back(j.flag);
                    spec_done_pending_.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                // A failed read forgets the entry: zeroing its counter keeps the adoption wait
                // from hanging, and !cvalid means the demand path simply re-reads it.
                spec_remaining_[j.flag] = 0;
            }
            if (--spec_inflight_ == 0) io_cv_done_.notify_all();
        }
    }
}

} // namespace bmoe
