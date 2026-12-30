// The router hook's expert prediction: the worker, the gate scores (float and int8 mirror), the
// ranking and selection rules, the prefetch lists, and the scoring of guesses against the router.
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

using tensor_place::host_readable;
namespace tn = tensor_names;
using router_detail::gate_scores;
using router_detail::row_to_float;

// ── expert-prediction accuracy probe ────────────────────────────────────────────────────
//
// Observes only: it reads the gate matrix and the gate input, ranks experts from them, and
// compares the ranking with what the router went on to select. Nothing it computes reaches
// load_layer, the cache, or the graph, so a probed run routes and reads exactly as an unprobed
// one — it is only slower.

void RouterHook::set_predict_log(bool on) {
    predict_log_ = on;
    predict_reset();
}

void RouterHook::set_predict_prefetch(bool on, int spec_max) {
    pred_spec_max_ = spec_max >= 0 ? spec_max : 0;
    predict_prefetch_ = on;
    predict_reset();
    if (on && !pred_worker_.joinable()) pred_worker_ = std::thread([this] { predict_worker_main(); });
    if (!on) predict_worker_stop();
}

void RouterHook::predict_worker_stop() {
    if (!pred_worker_.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(pred_mtx_);
        pred_stop_ = true;
    }
    pred_cv_.notify_all();
    pred_worker_.join();
    pred_stop_ = false;
}

void RouterHook::predict_reset() {
    const int n = n_layer_ > 0 ? n_layer_ : 0;
    gate_w_.assign(n, nullptr);
    h_t_.assign(n, nullptr);
    sel_.assign(n, RouterSelection{});
    pred_stale_.assign(n, std::vector<int32_t>{});
    pred_stale2_.assign(n, std::vector<int32_t>{});
    pred_self_.assign(n, std::vector<int32_t>{});
    ps_stale_.assign(n, PredictorStats{});
    ps_prev_.assign(n, PredictorStats{});
    ps_self_.assign(n, PredictorStats{});
    agg_stale_ = agg_stale2_ = agg_prev_ = agg_self_ = PredictorStats{};
    predict_unscored_ = 0;
    wd_slots_ = wd_hits_ = wd_rout_ = 0;
    wd_tripped_ = false;
    std::lock_guard<std::mutex> lk(pred_mtx_);
    pred_job_pending_ = false;
    pred_result_ = PredictResult{};
}

// The prediction worker: everything it touches is either job-local or a read-only weight leaf, so
// it needs no coordination with the graph, the source, or the LRU — the eval thread snapshots its
// inputs and consumes its outputs, and this thread only computes.
void RouterHook::predict_worker_main() {
    for (;;) {
        PredictJob job;
        {
            std::unique_lock<std::mutex> lk(pred_mtx_);
            pred_cv_.wait(lk, [&] { return pred_stop_ || pred_job_pending_; });
            if (pred_stop_) return;
            job = std::move(pred_job_);
            pred_job_pending_ = false;
        }
        std::vector<float> scores;
        // Time the GEMV itself (the ranking that follows is O(k*n_expert) and rides along): this
        // is the feature's own CPU bill, invisible in wall time wherever a spare core exists.
        const auto tg0 = std::chrono::steady_clock::now();
        // Commit jobs read the int8 mirror — a quarter of the bytes, which on a phone IS the cost:
        // the float GEMV there is bound by pulling ~4 MB of gate matrix per layer across a memory
        // bus the decode is already saturating. The probe's jobs always keep the exact weights,
        // because its whole purpose is to be a control. The mirror is built here, on this worker,
        // the first time a layer is predicted for.
        //
        // Only where the bytes are scarce, and that is measured rather than assumed: on an x86 host
        // with bandwidth to spare the float path won (0.38 vs 0.26 ms per GEMV, same config), so
        // whether the mirror is used is the session's resolved gate_mirror, read off a timing of
        // both kernels on this machine (gate_gemv::measure), never off the compiler's target.
        bool scored = false;
        if (gate_mirror_ && job.commit && job.nl >= 0 && quantize_gate(job.nl, job.gate))
            scored = gate_scores_q(job.nl, job.gate, job.row, scores);
        if (!scored) scored = job.gate && gate_scores(job.gate, job.row, scores);
        if (scored) job.sel.apply(scores);
        if (job.commit) {
            ra_gemv_ns_.fetch_add((long long) clock::ns_since(tg0));
            ra_gemv_jobs_.fetch_add(1);
        }
        if (!scored) continue;
        PredictResult r;
        r.seq = job.seq;
        r.nl = job.nl;
        r.commit = job.commit;
        if (job.commit) {
            // Rank exactly the routing's width, not the probe's max: rank_top_k is a partial
            // selection whose cost grows with the square of the width, so ranking 32 to use 8
            // was four times the work for entries nothing reads — measurable on a phone, where
            // this runs 40 times a token beside a decode competing for the same cores.
            rank_top_k(scores, job.nu, r.ids);
            // The issue list rides in r.spec: of the top-nu the commit will route, only the
            // experts the drop policy would actually READ. Same arithmetic as build_spec_lists
            // (softmax over the top-nu as a proxy for the routing weights, threshold at
            // drop_frac/nu, the top expert always kept) — an expert predicted below the drop
            // threshold is left cold ON PURPOSE, so the commit-time drop discards it unread
            // exactly as it does the router's own cold tail. Measured on device before this
            // filter existed: uncapped early reads made every committed expert resident, the
            // residency-gated drop stopped biting at all, and a run paid 3x the flash and half
            // the tok/s for a perfect prefetch of bytes the baseline never read (78 -> 244
            // MB/token at depth 4, drop 0.75). With drop off the threshold is 0 and the list
            // is simply the committed top-nu.
            const int nu = job.nu < (int) r.ids.size() ? job.nu : (int) r.ids.size();
            if (nu > 0) {
                float w[predict_max_k];
                float mx = scores[(size_t) r.ids[0]];
                for (int k = 1; k < nu; ++k)
                    if (scores[(size_t) r.ids[k]] > mx) mx = scores[(size_t) r.ids[k]];
                float sum = 0.0f;
                for (int k = 0; k < nu; ++k) {
                    w[k] = std::exp(scores[(size_t) r.ids[k]] - mx);
                    sum += w[k];
                }
                const float thr = job.drop_frac > 0.0f ? job.drop_frac / (float) nu : 0.0f;
                for (int k = 0; k < nu; ++k)
                    if (k == 0 || job.drop_frac <= 0.0f || (sum > 0.0f && w[k] / sum >= thr))
                        r.spec.push_back(r.ids[(size_t) k]);
            }
        } else {
            build_spec_lists(scores, job.nu, job.drop_frac, job.spec_max, job.resident, r.spec, r.keep);
        }
        r.ready = true;
        std::lock_guard<std::mutex> lk(pred_mtx_);
        pred_result_ = std::move(r);
    }
}

// Copy one token's row out of a 2-D activation as float, honouring the strides (the row may be a
// view). Returns false for a dtype the probe does not read, which is how an unsupported model
// declines the measurement instead of reporting a wrong one.
bool router_detail::row_to_float(const ggml_tensor * t, int j, std::vector<float> & out) {
    const int64_t n = t->ne[0];
    if (n <= 0) return false;
    const char * row = (const char *) t->data + (size_t) j * t->nb[1];
    out.assign((size_t) n, 0.0f);
    if (t->type == GGML_TYPE_F32) {
        for (int64_t d = 0; d < n; ++d)
            out[(size_t) d] = *(const float *) (row + (size_t) d * t->nb[0]);
        return true;
    }
    if (t->type == GGML_TYPE_F16) {
        for (int64_t d = 0; d < n; ++d)
            out[(size_t) d] = ggml_fp16_to_fp32(*(const ggml_fp16_t *) (row + (size_t) d * t->nb[0]));
        return true;
    }
    return false;
}

// The router's own arithmetic: one score per expert, from a gate matrix [n_embd, n_expert] and a
// gate input row. This is the whole prediction — the same GEMV the graph will do a layer later,
// done early on an input that has not finished changing.
// The kernels and why they are shaped as they are: gate_gemv.cpp.
bool router_detail::gate_scores(const ggml_tensor * w, const std::vector<float> & h, std::vector<float> & out) {
    const int64_t nd = w->ne[0], ne = w->ne[1];
    if (nd != (int64_t) h.size() || ne <= 0) return false;
    if (w->type != GGML_TYPE_F32 && w->type != GGML_TYPE_F16) return false;
    out.assign((size_t) ne, 0.0f);
    const float * hp = h.data();
    if (w->type == GGML_TYPE_F32) {
        // The same kernel gate_gemv::measure times against the int8 mirror (gate_gemv.h).
        gate_gemv::scores_f32((const float *) w->data, w->nb[1], nd, ne, hp, out.data());
        return true;
    }
    // The same kernel over half-precision rows.
    gate_gemv::scores_f16(w->data, w->nb[1], nd, ne, hp, out.data());
    return true;
}

// Ranking on RAW scores is exact wherever the gating function is monotonic — softmax, sigmoid and
// sqrt-softplus all are, so the order of the logits is the order of the probabilities the router
// sorts. It is NOT exact where the architecture adds a per-expert selection bias or masks whole
// expert groups before the argsort; there the ranking here is an approximation, and the fresh-gate
// control is what reveals it (it will sit below 100%) instead of the loss being blamed on staleness.
void RouterHook::rank_top_k(const std::vector<float> & scores, int k, std::vector<int32_t> & out) {
    const int n = (int) scores.size();
    const int want = k < n ? k : n;
    out.clear();
    if (want <= 0) return;
    out.reserve((size_t) want);
    // Partial selection rather than a sort: `want` is at most predict_max_k and n at most a few
    // hundred, so this is cheaper than ordering the tail nobody reads, and it needs no scratch.
    for (int i = 0; i < want; ++i) {
        int best = -1;
        for (int e = 0; e < n; ++e) {
            bool used = false;
            for (int32_t taken : out)
                if (taken == e) {
                    used = true;
                    break;
                }
            if (used) continue;
            if (best < 0 || scores[(size_t) e] > scores[(size_t) best]) best = e; // ties to the lower index
        }
        if (best < 0) break;
        out.push_back((int32_t) best);
    }
}

// The node that adds a bias reads two sources: what it is added to and the bias leaf. Added to the
// logits matmul, it comes before the gating function. Added to anything else, it comes after the
// function that made it from the logits. All of it is read off the graph, so a gating function or a
// bias this does not recognise leaves the layer as it was (raw ranking, approximate) rather than
// guessed.
void RouterHook::learn_selection(const ggml_tensor * t, int il, bool before_gate) {
    if (il < 0 || il >= (int) sel_.size() || t->op != GGML_OP_ADD) return;
    const ggml_tensor * probs = t->src[0];
    const ggml_tensor * bias = t->src[1];
    if (!probs || !bias || bias->op != GGML_OP_NONE || bias->type != GGML_TYPE_F32 || !host_readable(bias) ||
        !ggml_is_contiguous(bias) || bias->ne[0] != probs->ne[0])
        return;
    const bool on_logits = tn::node_layer(probs->name, tn::k_logits_node) >= 0;
    RouterSelection & r = sel_[(size_t) il];
    // The router's own bias, on the logits before any function of them. A model that routes on its
    // own may name its selection add the same way: the bias is then the last thing before the
    // argsort, which is what an identity gate followed by the bias says.
    if (before_gate) {
        if (on_logits) r.pre = bias;
        return;
    }
    const bool on_biased_logits = tn::node_layer(probs->name, tn::k_logits_biased_node) >= 0;
    if (probs->op == GGML_OP_SOFT_MAX) {
        r.gate = RouterSelection::Gate::Softmax;
    } else if (probs->op == GGML_OP_UNARY && ggml_get_unary_op(probs) == GGML_UNARY_OP_SIGMOID) {
        r.gate = RouterSelection::Gate::Sigmoid;
    } else if (probs->op == GGML_OP_SQRT && probs->src[0] && probs->src[0]->op == GGML_OP_UNARY &&
               ggml_get_unary_op(probs->src[0]) == GGML_UNARY_OP_SOFTPLUS) {
        r.gate = RouterSelection::Gate::SqrtSoftplus;
    } else if (on_logits || on_biased_logits) {
        r.gate = RouterSelection::Gate::Identity; // the logits are the probabilities (softmax_weight)
    } else {
        return;
    }
    r.bias = bias;
}

void RouterHook::RouterSelection::apply(std::vector<float> & s) const {
    if (s.empty()) return;
    if (pre && (size_t) pre->ne[0] == s.size()) {
        const float * b = (const float *) pre->data;
        for (size_t e = 0; e < s.size(); ++e)
            s[e] += b[e];
    }
    // Without a bias after it, the gating function cannot change the order: rank what is there.
    if (!bias || (size_t) bias->ne[0] != s.size()) return;
    switch (gate) {
    case Gate::Identity:
        break;
    case Gate::Softmax: {
        const float mx = *std::max_element(s.begin(), s.end());
        float sum = 0.0f;
        for (float & v : s) {
            v = std::exp(v - mx);
            sum += v;
        }
        for (float & v : s)
            v /= sum;
        break;
    }
    case Gate::Sigmoid:
        for (float & v : s)
            v = 1.0f / (1.0f + std::exp(-v));
        break;
    case Gate::SqrtSoftplus:
        // ggml's softplus is the identity past 20, where log1p(exp(x)) equals x in float anyway
        for (float & v : s)
            v = std::sqrt(v > 20.0f ? v : std::log1p(std::exp(v)));
        break;
    }
    const float * b = (const float *) bias->data;
    for (size_t e = 0; e < s.size(); ++e)
        s[e] += b[e];
}

// Build the int8 mirror of layer il's gate matrix (see the header for why). One symmetric scale
// per expert ROW keeps each row's dynamic range: the rows are what get compared against one
// another, and a single matrix-wide scale would flatten a quiet row into noise. Runs once per
// layer, on the prediction worker, reading a weight leaf nothing mutates. The leaf is the job's
// snapshot, never gate_w_: the eval thread writes that table on every decode step.
bool RouterHook::quantize_gate(int il, const ggml_tensor * w) {
    if (il < 0 || il >= (int) ra_gate_q_.size()) return false;
    if (!ra_gate_q_[il].empty()) return true; // already mirrored
    if (!w || !w->data) return false;
    if (w->type != GGML_TYPE_F32 && w->type != GGML_TYPE_F16) return false;
    const int64_t nd = w->ne[0], ne = w->ne[1];
    if (nd <= 0 || ne <= 0) return false;

    std::vector<int8_t> q((size_t) nd * (size_t) ne);
    std::vector<float> s((size_t) ne, 0.0f);
    std::vector<float> row((size_t) nd);
    for (int64_t e = 0; e < ne; ++e) {
        const char * src = (const char *) w->data + (size_t) e * w->nb[1];
        if (w->type == GGML_TYPE_F32)
            std::copy((const float *) src, (const float *) src + nd, row.begin());
        else
            gate_gemv::f16_row_to_f32(src, nd, row.data());
        s[(size_t) e] = gate_gemv::quantize_row(row.data(), nd, q.data() + (size_t) e * (size_t) nd);
    }
    ra_gate_q_[il] = std::move(q);
    ra_gate_s_[il] = std::move(s);
    return true;
}

// The prediction's GEMV against the int8 mirror. The ACTIVATION is quantized too, once per call,
// so the inner loop is int8 x int8 accumulated in int32 — the shape integer dot-product
// instructions exist for, and the shape a compiler will vectorize without needing permission to
// reorder a float reduction. Both effects point the same way on a phone: a quarter of the bytes off
// the memory bus, and integer MACs instead of float ones. Ranking only needs the ORDER of the
// scores, and both scales are positive, so the per-expert scale is applied at the end where it
// costs one multiply per expert instead of one per element.
bool RouterHook::gate_scores_q(int il, const ggml_tensor * w, const std::vector<float> & h, std::vector<float> & out) {
    if (il < 0 || il >= (int) ra_gate_q_.size() || ra_gate_q_[il].empty()) return false;
    if (!w) return false;
    const int64_t nd = w->ne[0], ne = w->ne[1];
    if (nd != (int64_t) h.size() || (size_t) nd * (size_t) ne != ra_gate_q_[il].size()) return false;

    // Quantize the activation row: one pass over n_embd, amortised across all n_expert rows.
    std::vector<int8_t> & qh = ra_qh_;
    qh.resize((size_t) nd);
    const float hs = gate_gemv::quantize_row(h.data(), nd, qh.data());
    if (!(hs > 0.0f)) return false; // a zero row says nothing; let the caller fall back
    out.assign((size_t) ne, 0.0f);
    gate_gemv::scores_q8(ra_gate_q_[il].data(), ra_gate_s_[il].data(), nd, ne, qh.data(), hs, out.data());
    return true;
}

// Score one prediction against one routing. Only the prediction's first k entries count: a
// prefetch would fetch k experts, so crediting a hit found deeper in the ranking would measure a
// predictor nobody could build.
void RouterHook::score_prediction(
    const std::vector<int32_t> & pred, const int32_t * actual, int k, PredictorStats & layer, PredictorStats & agg) {
    const int np = (int) pred.size() < k ? (int) pred.size() : k;
    int hits = 0;
    for (int i = 0; i < k; ++i)
        for (int p = 0; p < np; ++p)
            if (pred[(size_t) p] == actual[i]) {
                ++hits;
                break;
            }
    const long long exact = hits == k ? 1 : 0;
    layer.rows += 1;
    layer.slots += k;
    layer.hits += hits;
    layer.exact += exact;
    agg.rows += 1;
    agg.slots += k;
    agg.hits += hits;
    agg.exact += exact;
}

// At the gate matmul of layer il: learn its router matrix, rank its own logits (the control), and
// predict layer il+1 from the input this layer is about to consume.
void RouterHook::predict_at_logits(ggml_tensor * t, int il) {
    if (il < 0 || il >= n_layer_) return;

    // The gate matmul's sources are the router matrix and the gate input. Taking the matrix from
    // the graph instead of looking it up by tensor name is what keeps the probe architecture-neutral
    // — and it is a weight LEAF, so unlike a graph intermediate the pointer stays valid into the
    // layers this token has not reached yet, which is exactly what predicting forward needs.
    ggml_tensor * w = t->src[0];
    ggml_tensor * h = t->src[1];
    if (w && w->op == GGML_OP_NONE && w->data && ggml_is_contiguous(w)) gate_w_[il] = w;

    const int nt = (int) t->ne[1];
    if (nt <= 0) return;
    const int j = nt - 1; // the batch's last token, the one prev_ids_ also records
    const int nl = il + 1;

    pred_self_[il].clear();
    if (nl < n_layer_) pred_stale_[nl].clear();

    // Both rankings below run the same code over the same gate input; only the matrix differs. That
    // is what makes the control a control — it shares the row read, the GEMV and the ranking with
    // the prediction under test, so a bug in any of them surfaces as a control below 100% instead
    // of quietly depressing the number the experiment is about.
    if (!h || !h->data || !row_to_float(h, j, pred_row_)) return;

    // Fresh-gate control: this layer's own matrix on its own input, with no staleness at all. It has
    // to reproduce the routing the graph is about to compute from those very two tensors, so it is
    // also the check that this GEMV agrees with llama.cpp's. Probe-only — the prefetch has no use
    // for a prediction of the layer it is already standing in, and skipping it halves the tax.
    if (predict_log_ && gate_w_[il] && gate_scores(gate_w_[il], pred_row_, pred_scores_)) {
        select_scores(il, pred_scores_);
        rank_top_k(pred_scores_, predict_max_k, pred_self_[il]);
    }

    // Stale-gate: the NEXT layer's matrix on this layer's input — the prediction under test. Silent
    // on the first token of a run, whose next layer has not been seen yet; score_layer counts those.
    if (nl < n_layer_ && gate_w_[nl] && gate_scores(gate_w_[nl], pred_row_, pred_scores_)) {
        select_scores(nl, pred_scores_);
        rank_top_k(pred_scores_, predict_max_k, pred_stale_[nl]);
    }

    // Stale-2: the matrix two layers ahead on the same input — the accuracy the ASYNC prefetch
    // actually runs at (see predict_at_topk for why its horizon is two). Probe-only bookkeeping;
    // the aggregate is what prices the extra layer of staleness on a given model.
    const int n2 = il + 2;
    if (predict_log_ && n2 < n_layer_) {
        pred_stale2_[n2].clear();
        if (gate_w_[n2] && gate_scores(gate_w_[n2], pred_row_, pred_scores_)) {
            select_scores(n2, pred_scores_);
            rank_top_k(pred_scores_, predict_max_k, pred_stale2_[n2]);
        }
    }
}

// From one full score vector to the two lists the prefetch acts on. The softmax over the top-nu
// predicted scores approximates the routing weights the real gate will produce (exact for
// softmax-gated models, a fair proxy elsewhere); a candidate below the drop threshold is only ever
// read on demand — if it misses, the policy drops it unread, so speculating it would spend the
// exact I/O the policy exists to save. The top prediction is always kept, mirroring the policy's
// own pin of the top-weighted expert.
//
// The split by residency is the cost model in one line: an absent predicted expert is worth AT
// MOST spec_max flash reads (head-of-line stall is all a prefetch can remove — the tail is
// already hidden behind the expert matmul, and speculating a full top-8 was measured to read 33%
// more flash per token and to triple major faults against a full cache); a RESIDENT predicted
// expert costs nothing to keep and is merely retained, protecting it from an eviction that would
// turn a predicted hit back into a read.
void RouterHook::build_spec_lists(const std::vector<float> & scores,
                                  int nu,
                                  float drop_frac,
                                  int spec_max,
                                  const std::vector<uint8_t> & resident,
                                  std::vector<int32_t> & spec,
                                  std::vector<int32_t> & keep) {
    spec.clear();
    keep.clear();
    std::vector<int32_t> pred;
    rank_top_k(scores, nu, pred);
    if ((int) pred.size() < nu) return;

    float w[predict_max_k];
    float mx = scores[(size_t) pred[0]];
    for (int k = 1; k < nu; ++k)
        if (scores[(size_t) pred[k]] > mx) mx = scores[(size_t) pred[k]];
    float sum = 0.0f;
    for (int k = 0; k < nu; ++k) {
        w[k] = std::exp(scores[(size_t) pred[k]] - mx);
        sum += w[k];
    }
    const float thr = drop_frac > 0.0f ? drop_frac / (float) nu : 0.0f;
    for (int k = 0; k < nu; ++k) {
        if (k != 0 && drop_frac > 0.0f && !(sum > 0.0f && w[k] / sum >= thr)) continue;
        const int32_t e = pred[k];
        if (e >= 0 && (size_t) e < resident.size() && resident[(size_t) e] != route_miss)
            keep.push_back(e);
        else if ((int) spec.size() < spec_max)
            spec.push_back(e);
    }
}

// At the topk of layer il, with the routing ids in hand: sample the watchdog, then submit the
// prediction job for layer il+2 built from THIS layer's gate input.
void RouterHook::predict_at_topk(ggml_tensor * /*t*/, int il, int nu, int nt) {
    // dt:tok.predict-prefetch
    if (!predict_prefetch_ || wd_tripped_ || batch_phase_ != 1 || !source_) return;
    if (il < 0 || il >= n_layer_ || nu <= 0 || nu > predict_max_k || nt <= 0) return;
    ggml_tensor * h = h_t_[il];
    if (!h || !h->data || h->ne[1] <= 0) return;
    const int j = (int) h->ne[1] - 1; // the batch's last token

    // Watchdog sample: the layer's OWN gate on the row just read must reproduce the ids the router
    // just chose. This is the barrier-less read validating itself — if ggml's planner reused the
    // buffer between the gate matmul and here, or the architecture does not select by raw-logit
    // ranking, the control collapses and the prefetch disarms instead of speculating on noise.
    if (++wd_rout_ % wd_interval == 0 && gate_w_[il] && row_to_float(h, j, pred_row_) &&
        gate_scores(gate_w_[il], pred_row_, pred_scores_)) {
        select_scores(il, pred_scores_);
        std::vector<int32_t> ctrl;
        rank_top_k(pred_scores_, nu, ctrl);
        const int32_t * actual = gathered_.data() + (size_t) (nt - 1) * nu;
        int hits = 0;
        for (int k = 0; k < nu; ++k)
            for (int32_t p : ctrl)
                if (p == actual[k]) {
                    ++hits;
                    break;
                }
        wd_slots_ += nu;
        wd_hits_ += hits;
        if (wd_slots_ >= wd_min_slots && (double) wd_hits_ < wd_min_frac * (double) wd_slots_) {
            wd_tripped_ = true;
            log_printf(LogLevel::Warn,
                       "predict-prefetch disarmed — control at %.1f%% over %lld slots says the "
                       "barrier-less gate-input read is not trustworthy on this graph",
                       100.0 * wd_hits_ / wd_slots_, wd_slots_);
            return;
        }
    }

    // Submit il+2: copy the row and snapshot residency on this thread (both are cheap and neither
    // is safe to read from the worker), and let the worker do the arithmetic.
    const int nl = il + 2;
    if (nl >= n_layer_) return;
    const ggml_tensor * wn = gate_w_[nl];
    if (!wn || !wn->data) return;
    const int ne = (int) wn->ne[1];
    if (ne <= 0 || !row_to_float(h, j, pred_row_)) return;

    spec_ids_.resize((size_t) ne); // scratch: the identity id list for the residency snapshot
    for (int e = 0; e < ne; ++e)
        spec_ids_[(size_t) e] = e;
    pred_res_.assign((size_t) ne, (uint8_t) 0);
    source_->query_residency(nl, spec_ids_.data(), ne, pred_res_.data());

    {
        std::lock_guard<std::mutex> lk(pred_mtx_);
        pred_job_.seq = ++pred_seq_;
        pred_job_.nl = nl;
        pred_job_.nu = nu;
        pred_job_.drop_frac = drop_frac_;
        pred_job_.spec_max = pred_spec_max_;
        pred_job_.gate = wn;
        pred_job_.sel = sel_[(size_t) nl];
        pred_job_.row = pred_row_;
        pred_job_.resident = pred_res_;
        pred_job_pending_ = true;
    }
    pred_cv_.notify_one();
}

// Collect and act on a finished prediction, right after layer il's experts were handed to the
// source — the one moment a queued read has a whole layer's worth of idle-lane time before the
// next quiesce, whichever load path (plain topk, deferred drop, or the drop fallback) just ran.
// The result present here targets il+1 (it was submitted one layer back, so the worker had a full
// layer to make the deadline); one that is not ready is skipped, never waited for.
void RouterHook::predict_after_load(int il) {
    if (!predict_prefetch_ || wd_tripped_ || batch_phase_ != 1 || !source_) return;
    const int nl = il + 1;
    if (nl <= 0 || nl >= n_layer_) return;
    PredictResult r;
    {
        std::lock_guard<std::mutex> lk(pred_mtx_);
        if (!pred_result_.ready || pred_result_.nl != nl) return;
        r = std::move(pred_result_);
        pred_result_.ready = false;
    }
    // Retention first: it is free, and an entry protected before the eviction that a subsequent
    // prefetch commit might force is protected in time.
    if (!r.keep.empty()) source_->retain(nl, r.keep.data(), (int) r.keep.size());
    if (!r.spec.empty()) source_->prefetch(nl, r.spec.data(), (int) r.spec.size());
}

// At the topk of layer il: compare every predictor with what the router actually chose. Must run
// before prev_ids_[il] is overwritten, or the previous-token predictor would be handed the answer.
void RouterHook::score_layer(int il, const int32_t * actual, int nu) {
    if (nu <= 0 || nu > predict_max_k) { // a routing wider than the probe ranks; declined, not missed
        ++predict_unscored_;
        return;
    }
    if (pred_stale_[il].empty())
        ++predict_unscored_;
    else
        score_prediction(pred_stale_[il], actual, nu, ps_stale_[il], agg_stale_);
    if (!pred_self_[il].empty()) score_prediction(pred_self_[il], actual, nu, ps_self_[il], agg_self_);
    if (!prev_ids_[il].empty()) score_prediction(prev_ids_[il], actual, nu, ps_prev_[il], agg_prev_);
    if (!pred_stale2_[il].empty()) {
        // Aggregate only: the two-layer horizon exists to price the async prefetch's staleness,
        // and one number does that; a per-layer table of it would double the report for no call
        // anyone makes differently.
        PredictorStats discard;
        score_prediction(pred_stale2_[il], actual, nu, discard, agg_stale2_);
        pred_stale2_[il].clear();
    }
    pred_stale_[il].clear();
    pred_self_[il].clear();
}

} // namespace bmoe
