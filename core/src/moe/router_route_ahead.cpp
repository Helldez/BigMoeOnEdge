// Route-ahead: a later layer's routing computed early from this layer's gate input, its reads
// issued before that layer's compute, and the commit the graph's own topk then keeps.
#include "router_hook.h"
#include "bmoe/log.h"

#include "ggml-backend.h"
#include "ggml.h"
#include "decide_probe.h"
#include "gate_gemv.h"
#include "device_arena.h"
#include "tensor_names.h"
#include "tensor_place.h"
#include "router_hook_internal.h"
#include "../io/platform_io.h"
#include "../util/clock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace bmoe {

using router_detail::gate_scores;
using router_detail::id_at;
using router_detail::row_to_float;

void RouterHook::set_route_ahead(int n) {
    route_ahead_ = n > 0 ? n : 0;
    const int nl = n_layer_ > 0 ? n_layer_ : 0;
    ra_pred_.assign((size_t) nl, std::vector<int32_t>{});
    ra_gate_q_.assign((size_t) nl, std::vector<int8_t>{});
    ra_gate_s_.assign((size_t) nl, std::vector<float>{});
    ra_overridden_ = ra_passthrough_ = ra_slots_ = ra_hits_ = 0;
    ra_tripped_ = false;
    ra_gemv_ns_.store(0);
    ra_gemv_jobs_.store(0);
    ra_issue_ns_ = 0;
    // The pointer stashes are normally sized by predict_reset(); route-ahead can be armed with
    // both probe and prefetch off, so make sure they exist rather than assume who ran first.
    if (gate_w_.size() != (size_t) nl) gate_w_.assign((size_t) nl, nullptr);
    if (h_t_.size() != (size_t) nl) h_t_.assign((size_t) nl, nullptr);
    if (sel_.size() != (size_t) nl) sel_.assign((size_t) nl, RouterSelection{});
    // The GEMV runs on the shared prediction worker (predict_prefetch is mutually exclusive, so
    // the job slot is never contended); own the thread's lifecycle the same way it does.
    if (route_ahead_ > 0 && !pred_worker_.joinable()) pred_worker_ = std::thread([this] { predict_worker_main(); });
    if (route_ahead_ == 0 && !predict_prefetch_) predict_worker_stop();
}

// At the topk of layer il, BEFORE the commit overwrites the ids: sample the watchdog against the
// router's own choice, copy the gate-input row, and submit the ranking job for layer il+N to the
// worker. This is the prefetch's barrier-less read (the row was stashed in the ask pass and is
// only PROBABLY still intact by now — ggml's planner may reuse the buffer), made safe for a
// committed consumer by two things: the sampled fresh-gate control below, which disarms the whole
// policy out loud if the read stops reproducing the router; and the passthrough default, which
// keeps any unproven layer on the router's own routing.
void RouterHook::route_ahead_submit(ggml_tensor * ids, int il, int nu, int nt) {
    if (ra_tripped_ || il < 0 || il >= n_layer_ || nu <= 0 || nu > predict_max_k || nt <= 0) return;
    // Invalidate this token's slot for the target layer FIRST, before any early return below can
    // skip it: what sits there is the PREVIOUS token's ranking for that layer, and a submit that
    // declines (an unstashed gate, an unreadable row) would otherwise leave it in place for
    // apply_route_ahead to commit — routing a token by a prediction made from another token's
    // hidden state. Passthrough is the correct behaviour for a layer this token cannot predict.
    const int target = il + route_ahead_;
    if (target < n_layer_) ra_pred_[target].clear();
    ggml_tensor * h = h_t_[il];
    if (!h || !h->data || h->ne[1] <= 0) return;
    const int j = (int) h->ne[1] - 1; // the batch's last token, the row every predictor here uses

    // Watchdog: the layer's OWN gate on the just-copied row must reproduce the ids the router just
    // chose — read from the tensor now, before apply_route_ahead rewrites them. Same cadence and
    // thresholds as the prefetch's; the difference is what a trip protects against.
    if (++wd_rout_ % wd_interval == 0) {
        // The sampled control is an exact float GEMV on the EVAL thread — cheap because it is
        // sampled, but it lives in the compute residual, so it carries its own meter.
        const auto tw0 = std::chrono::steady_clock::now();
        if (gate_w_[il] && row_to_float(h, j, pred_row_) && gate_scores(gate_w_[il], pred_row_, pred_scores_)) {
            select_scores(il, pred_scores_);
            std::vector<int32_t> ctrl;
            rank_top_k(pred_scores_, nu, ctrl);
            int hits = 0;
            for (int k = 0; k < nu; ++k) {
                const int32_t actual = *id_at(ids, nt - 1, k);
                for (int32_t p : ctrl)
                    if (p == actual) {
                        ++hits;
                        break;
                    }
            }
            wd_slots_ += nu;
            wd_hits_ += hits;
            // dt:tok.route-ahead.watchdog
            if (wd_slots_ >= wd_min_slots && (double) wd_hits_ < wd_min_frac * (double) wd_slots_) {
                ra_tripped_ = true;
                log_printf(LogLevel::Warn,
                           "route-ahead disarmed — control at %.1f%% over %lld slots says the "
                           "barrier-less gate-input read is not trustworthy on this graph; routing "
                           "stays the router's own from here",
                           100.0 * wd_hits_ / wd_slots_, wd_slots_);
            }
        }
        ra_wd_ns_ += (long long) clock::ns_since(tw0);
        if (ra_tripped_) return;
    }

    const int nl = target;
    if (nl >= n_layer_) return;
    const ggml_tensor * wn = gate_w_[nl];
    if (!wn || !wn->data) return; // target matrix not stashed yet (first decode token): passthrough
    if (!row_to_float(h, j, pred_row_)) return;
    {
        std::lock_guard<std::mutex> lk(pred_mtx_);
        pred_job_.seq = ++pred_seq_;
        pred_job_.nl = nl;
        pred_job_.nu = nu;
        pred_job_.commit = true;
        pred_job_.drop_frac = drop_frac_; // the issue list is drop-aware; the commit is not
        pred_job_.gate = wn;
        pred_job_.sel = sel_[(size_t) nl];
        pred_job_.row = pred_row_;
        pred_job_pending_ = true;
    }
    pred_cv_.notify_one();
}

// Pop a finished commit ranking, right after layer il's load was handed to the source — the same
// post-load window every speculation issues in. A result for a layer still ahead of il gets its
// reads started HERE: that is the route-ahead window paying out, N-1 layers of compute before the
// committing topk even runs. Only the latest submission is accepted; a ranking the previous token
// never collected fails the seq check and dies here rather than routing anything.
void RouterHook::route_ahead_collect(int il) {
    if (route_ahead_ <= 0 || ra_tripped_ || batch_phase_ != 1 || !source_) return;
    PredictResult r;
    {
        // Never waited for, only popped — measured, not a stylistic choice: a bounded cv wait here
        // (to force every committed layer's reads to start at the predicting layer) bought I/O
        // 0.060→0.040 s/token on the host and paid +0.045 s/token of eval-thread wall for it,
        // because a cv wakeup costs on the order of a millisecond, i.e. the demand read it was
        // trying to save. The depth knob is the honest lever instead: at N>=2 the ranking is
        // simply ready a whole layer before its topk, and the next callback issues it with no one
        // waiting on anyone.
        std::lock_guard<std::mutex> lk(pred_mtx_);
        if (!pred_result_.ready || !pred_result_.commit || pred_result_.seq != pred_seq_) return;
        r = std::move(pred_result_);
        pred_result_.ready = false;
    }
    if (r.nl <= 0 || r.nl >= n_layer_ || r.ids.empty()) return;
    ra_pred_[r.nl] = std::move(r.ids);
    // r.spec is the drop-aware issue list the worker built alongside the ranking: the committed
    // experts the drop policy would actually read. Issue only those; the rest stay cold and die
    // at the commit's drop exactly as the router's own cold tail does.
    if (r.nl > il) route_ahead_issue_for(r.nl, r.spec);
}

// At the topk of layer il, before anything reads the ids: replace the router's selection with the
// ranking made N layers back. This runs BEFORE the weight chain's get_rows consumes the ids, so
// the graph itself computes the substituted experts' weights from this layer's true logits — the
// committed routing carries real, renormalized probabilities, not copies of the prediction's.
// Rewriting here also means the gather below, the trace, the drop policy and load_layer all see
// the committed ids: the whole pipeline treats them as THE routing, which is the experiment.
void RouterHook::apply_route_ahead(ggml_tensor * ids, int il, int nu, int nt) {
    if (ra_tripped_ || il < 0 || il >= n_layer_ || nu <= 0 || nu > predict_max_k) return;
    if (il < route_ahead_) return; // structurally no prediction reaches these layers; not a miss
    std::vector<int32_t> & pred = ra_pred_[il];
    // One-token decode rows only: the prediction was made from a single hidden-state row. A wider
    // decode batch has no per-token prediction to substitute, so it keeps the router's choice.
    if (nt != 1 || (int) pred.size() < nu) {
        ++ra_passthrough_;
        pred.clear();
        return;
    }
    // The agreement between the committed selection and the router's own choice IS the measured
    // perturbation this flag trades on; score it before the overwrite destroys the evidence.
    int hits = 0;
    for (int k = 0; k < nu; ++k) {
        const int32_t actual = *id_at(ids, 0, k);
        for (int p = 0; p < nu; ++p)
            if (pred[(size_t) p] == actual) {
                ++hits;
                break;
            }
    }
    ra_slots_ += nu;
    ra_hits_ += hits;
    ++ra_overridden_;
    for (int k = 0; k < nu; ++k)
        *id_at(ids, 0, k) = pred[(size_t) k];
    pred.clear();
}

// Start reading layer nl's experts ahead of its topk. `cand` is the worker's drop-aware issue
// list: committed experts the drop policy would actually read, confidence-ordered. Within that
// list no spec_max cap applies — these are not guesses, and a miss not issued here is the same
// read paid on demand later, minus the window. Residents are retained instead (protecting a
// slice that is certainly about to be routed costs zero bytes). Runs on the eval thread, from a
// collect point that sits after some layer's own load was handed to the source — the same
// post-load issue window every other speculation uses, so the demand reads in flight keep their
// head-of-line position.
void RouterHook::route_ahead_issue_for(int nl, const std::vector<int32_t> & cand) {
    if (route_ahead_ <= 0 || batch_phase_ != 1 || !source_) return;
    if (nl <= 0 || nl >= n_layer_ || cand.empty()) return;
    const auto t0 = std::chrono::steady_clock::now();
    ra_ids_.assign(cand.begin(), cand.end());
    // Settle landed speculation first, or a slice already read for an earlier token would classify
    // as a miss and be read again — the exact double-spend settle_spec exists to prevent.
    source_->settle_spec();
    ra_res_.assign(ra_ids_.size(), (uint8_t) 0);
    source_->query_residency(nl, ra_ids_.data(), (int) ra_ids_.size(), ra_res_.data());
    ra_keep_.clear();
    ra_spec_.clear();
    for (size_t i = 0; i < ra_ids_.size(); ++i)
        (ra_res_[i] != route_miss ? ra_keep_ : ra_spec_).push_back(ra_ids_[i]);
    if (!ra_keep_.empty()) source_->retain(nl, ra_keep_.data(), (int) ra_keep_.size());
    if (!ra_spec_.empty()) source_->prefetch(nl, ra_spec_.data(), (int) ra_spec_.size());
    ra_issue_ns_ += (long long) clock::ns_since(t0);
}

} // namespace bmoe
