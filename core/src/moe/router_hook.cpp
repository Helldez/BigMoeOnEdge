// The router hook: the eval callback's dispatch (on_eval, on_topk), what the capture records, the
// device arena's serving of rows, and the deferred host-side work. The policies it runs live beside
// it: router_drop, router_predict, router_route_ahead, router_trace.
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
#include <stdexcept>
#include <string>

namespace bmoe {

using router_detail::gather_weights;

// Whether the CPU can read a node where it lies (tensor_place.h): a node the scheduler ran on a
// device with memory of its own lives in that memory, and `data` is the device's address. That is
// the routing node of a layer placed on a discrete GPU whose experts still stream from the host
// (#321). Unified memory reads as host, which is why a run with layers on an integrated GPU never
// showed it.
using tensor_place::host_readable;
using tensor_place::in_device_memory;

namespace tn = tensor_names;
using router_detail::gather_weights;

RouterHook::RouterHook(const ExpertLayout & layout, int n_layer) : layout_(layout), n_layer_(n_layer) {
    const int n = n_layer_ > 0 ? n_layer_ : 0;
    captured_.assign(n, LayerExperts{});
    prev_ids_.assign(n, std::vector<int32_t>{});
}
namespace {

// Is `t` readable the moment the node that consumes it is offered to the callback? A graph input is
// (llama.cpp fills it before the graph runs), and so is a pure view of one — a view shares its
// source's memory, so no computation stands between the two. Anything else is produced by a node
// that may not have run yet, and reading it would be reading uninitialized memory.
bool index_materialized(const ggml_tensor * t) {
    for (int guard = 0; t && guard < 8; ++guard) {
        switch (t->op) {
        case GGML_OP_NONE:
            return t->type == GGML_TYPE_I32; // an index we can actually read as row numbers
        case GGML_OP_VIEW:
        case GGML_OP_RESHAPE:
        case GGML_OP_PERMUTE:
        case GGML_OP_TRANSPOSE:
            t = t->src[0];
            break;
        default:
            return false;
        }
    }
    return false;
}
} // namespace

std::unordered_set<std::string> RouterHook::row_gathered_weights() const {
    std::unordered_set<std::string> out;
    for (const std::string & n : row_gathered_)
        if (!row_disqualified_.count(n)) out.insert(n);
    return out;
}

void RouterHook::begin_capture() {
    capturing_ = true;
    block_of_.assign((size_t) n_layer_, -1);
    layer_order_.clear();
    for (auto & L : captured_)
        L = LayerExperts{};
    captured_weight_objects_.clear();
    captured_weight_seen_.clear();
    captured_state_objects_.clear();
    captured_state_seen_.clear();
    last_node_.assign((size_t) n_layer_, std::string());
    row_gathered_.clear();
    row_disqualified_.clear();
    non_matrix_weights_.clear();
}
void RouterHook::end_capture() {
    capturing_ = false;
}

RouterHook::~RouterHook() {
    predict_worker_stop();
}

// Turn the pending layer's (ids, weights, residency) into one row per routed expert.
void RouterHook::flush_pending() {
    PendingLayer & P = pending_;
    if (P.layer < 0 || P.nu <= 0 || P.nt <= 0) return;

    // Which context position is this layer's token j? Normally the batch's j-th. But before the
    // LAST layer's FFN, llama.cpp gathers only the tokens whose logits were asked for
    // (inp_out_ids; see e.g. models/qwen3moe.cpp "il == n_layer - 1"), so that layer routes
    // fewer tokens than the batch — during prefill, one. Our decode loops ask for logits on the
    // final token only, so a single-token row set is that final token, not the batch's first.
    // Attributing it to base_pos would silently misplace the last layer's whole prefill.
    // Anything else (n_outputs > 1) we cannot map, and say so with a negative step rather than
    // guess; the CLI's greedy loops never produce it.
    const int base = trace_base_pos_, span = trace_batch_n_, nt = P.nt;
    auto position_of = [base, span, nt](int j) -> int {
        if (nt == span) return base + j;
        if (nt == 1) return base + span - 1;
        return -1;
    };

    // A layer with no weight node seen (fused graph, unknown gating) reports NaN rather than 0 —
    // see route_trace.h. Anything else means the gather and the ids disagree, so distrust both.
    const bool have_w = P.weights.size() == (size_t) P.nu * P.nt;
    const uint64_t ebytes = source_ ? source_->expert_bytes(P.layer) : 0;

    // A missing expert is read ONCE per decode however many of the batch's tokens route it
    // (load_layer dedups), so only its first row carries the byte cost. Residency stays per-row:
    // every one of those routings did face a cold cache.
    charged_.clear();
    for (int j = 0; j < P.nt; ++j) {
        for (int k = 0; k < P.nu; ++k) {
            const size_t idx = (size_t) j * P.nu + k;
            RouteTraceRow r;
            r.turn = trace_turn_;
            r.phase = trace_phase_;
            r.step = position_of(j);
            r.layer = P.layer;
            r.slot = k;
            r.expert = P.ids[idx];
            r.weight = have_w ? P.weights[idx] : std::numeric_limits<float>::quiet_NaN();
            r.residency = idx < P.residency.size() ? P.residency[idx] : (uint8_t) 0;
            r.dropped = idx < P.dropped.size() ? P.dropped[idx] : (uint8_t) 0;
            // A dropped routing is never read, so it is neither charged nor allowed to claim the
            // charge for its expert: if another token of the batch routes the same expert and keeps
            // it, that routing pays the read.
            if (!r.dropped && r.residency == route_miss && charged_.insert(r.expert).second) r.expert_bytes = ebytes;
            trace_rows_.push_back(r);
        }
    }
    P.layer = -1;
    P.nu = P.nt = 0;
}

bool RouterHook::c_eval(ggml_tensor * t, bool ask, void * user_data) {
    return static_cast<RouterHook *>(user_data)->on_eval(t, ask);
}

// ── capture: harvest expert weight tensors from every node's sources ──
void RouterHook::capture_sources(ggml_tensor * t) {
    // Every node passes through here in graph order, so the last one carrying a layer's
    // index is that layer's end.
    const int nl = tn::any_node_layer(t->name);
    if (nl >= 0 && nl < (int) last_node_.size()) last_node_[(size_t) nl] = t->name;
    // A layer moves to the back each time one of its nodes comes, so the order is that of the layers'
    // last nodes. Capture walks the graph once, so the linear search is paid once per node.
    if (nl >= 0 && nl < n_layer_) {
        const auto at = std::find(layer_order_.begin(), layer_order_.end(), nl);
        if (at == layer_order_.end() || at + 1 != layer_order_.end()) {
            if (at != layer_order_.end()) layer_order_.erase(at);
            layer_order_.push_back(nl);
        }
    }
    for (int s = 0; s < GGML_MAX_SRC; ++s) {
        ggml_tensor * src = t->src[s];
        if (!src || src->name[0] == '\0') continue;
        // Whose weights this graph layer computes from: the block its weights are named after. A
        // model may run one block at several depths of its graph (a looped core: each later pass is
        // a layer of the graph over the first pass's tensors), and such a layer's routing has to ask
        // for that block's experts. Read off the graph, with or without a streamer: the first block
        // weight a layer reads says it, and the matrix of its indexed matmul, which is the expert
        // tensor itself, has the last word.
        if (nl >= 0 && nl < n_layer_) {
            const int block = tn::block_layer(src->name);
            const bool experts = t->op == GGML_OP_MUL_MAT_ID && s == 0;
            if (block >= 0 && block < n_layer_ && (experts || block_of_[(size_t) nl] < 0))
                block_of_[(size_t) nl] = block;
        }
        // Memory-module state, reached through a view. Not a weight: recorded apart.
        ggml_tensor * base = src->view_src ? src->view_src : src;
        if (tn::is_state_tensor(base->name)) {
            if (captured_state_seen_.insert(base).second) captured_state_objects_.push_back(base);
            continue;
        }
        // Any read of a weight but as a matmul's matrix, through however many views: the leaf
        // is what a prefill device places, so the verdict belongs to the leaf.
        {
            ggml_tensor * leaf = src;
            while (leaf->view_src)
                leaf = leaf->view_src;
            const bool as_matrix = s == 0 && src == leaf && (t->op == GGML_OP_MUL_MAT || t->op == GGML_OP_MUL_MAT_ID);
            if (leaf->op == GGML_OP_NONE && !as_matrix) non_matrix_weights_.insert(leaf);
        }
        int il = -1;
        const int p = layout_.slot_of(src->name, il);
        if (p >= 0) {
            // An expert-named tensor: streamed, never a dense-rebind candidate - and only if
            // it is somewhere we can serve. The streamer works by pointing `data` at bytes it
            // read itself, so a tensor a device owns is not ours to bind: writing through that
            // pointer is a fault, and it is the fault a run with the dense weights on a device hit three times.
            // A layer whose experts the placement put on a device is simply not the
            // streamer's, and this is where that becomes true rather than assumed. A null
            // buffer keeps the historical answer, since that is what a CPU-only run has
            // always presented here.
            // dt:open.stream.servable
            const bool servable = !in_device_memory(src);
            if (!servable && il >= 0 && il < n_layer_) captured_[il].on_device = true;
            if (servable && il >= 0 && il < n_layer_ && src->ne[2] > 0) { // expert dim is dim-2
                LayerExperts & L = captured_[il];
                L.bound = true;
                L.proj[p].tensor = src;
                L.proj[p].nb2 = (uint64_t) src->nb[2];
            }
            continue;
        }
        // A weight LEAF (op NONE, named) that is not an expert: the persistent dense weights
        // --dense-weights anon may rebind. Graph inputs and KV tensors share this shape but are
        // filtered out downstream by the gguf tensor set, so recording them here is harmless.
        if (src->op != GGML_OP_NONE) continue;
        if (captured_weight_seen_.insert(src).second) captured_weight_objects_.push_back(src);
        // …and HOW this node used it, which is what decides whether its residency can be
        // reduced to the rows the graph asks for. Only the table position of a row gather
        // counts, and only when the index is already in memory when the node runs.
        if (t->op == GGML_OP_GET_ROWS && s == 0 && index_materialized(t->src[1]))
            row_gathered_.insert(src->name);
        else
            row_disqualified_.insert(src->name);
    }
}

// ── device prefill: pace the expert arena at each layer's routing node ──
// Everything after this in on_eval is the host streaming path, and none of it applies to a graph
// on the device: the routing ids live in device memory, the streamer does not feed this graph, and
// validation keeps the row policy (the one host job a device graph would still need) off this path.
bool RouterHook::arena_eval(ggml_tensor * t, bool ask, bool probe_ask) {
    const int dl = tn::is_moe_node(t->name) ? tn::node_layer(t->name, tn::k_topk_node) : -1;
    const int nl = tn::any_node_layer(t->name);
    const bool layer_end = nl >= 0 && nl < (int) last_node_.size() && last_node_[(size_t) nl] == t->name;
    if (ask) return dl >= 0 || layer_end || probe_ask;
    if (dl >= 0) device_arena_->barrier(dl, t);
    if (layer_end) device_arena_->dense_barrier(nl);
    return true;
}

// ── row-gathered dense tables: put the rows in place before the node reads them ──
//
// No barrier and no isolation: unlike the routing nodes, nothing here needs the node's OUTPUT —
// only to act before it runs, which the ask pass already offers for free. The op test rejects
// every node but the handful of gathers a graph contains; the scan in the other arm is the
// safety net for a graph shape the capture pass never saw, and it costs a few pointer compares
// against the one or two tables a policy actually serves.
void RouterHook::serve_rows(ggml_tensor * t) {
    if (t->op == GGML_OP_GET_ROWS) {
        ggml_tensor * table = t->src[0];
        ggml_tensor * ids = t->src[1];
        // dt:tok.rows
        if (table && row_source_->serves(table)) {
            const bool ok = ids && ids->data && ids->type == GGML_TYPE_I32
                                ? row_source_->gather(table, (const int32_t *) ids->data, (int) ggml_nelements(ids))
                                : row_source_->materialize(table); // an index we cannot read: the whole table
            if (!ok) rows_failed();
        }
        return;
    }
    for (int s = 0; s < GGML_MAX_SRC; ++s) {
        ggml_tensor * src = t->src[s];
        if (src && row_source_->serves(src) && !row_source_->materialize(src)) rows_failed();
    }
}

// A row read that failed leaves the gather reading whatever the address space holds (IRowSource):
// the run ends through the expert source's flag, which the session's abort callback already reads.
void RouterHook::rows_failed() {
    if (source_) source_->mark_fatal();
}

// A device lost in the middle of a graph can leave its last reads undone without the scheduler hearing of
// it: a backend's synchronize returns nothing, and the ids copied here are then whatever the staging
// memory held. The same bytes are the input of the experts' matmul, which ends the process on an id no
// expert has when the CPU computes it. Thrown, as backends report a lost device, it is a turn that failed
// (Session::generate). Only a device's copy is checked: in host memory the ids are the router's own.
void RouterHook::check_device_routing(const ggml_tensor * t, int il) const {
    // Without a source (nothing streams, the routing is only recorded) the count is the full ranking's the
    // selected ids are a view of.
    const int n = source_ ? source_->n_experts() : t->view_src ? (int) t->view_src->ne[0] : 0;
    if (n <= 0) return;
    // dt:tok.device-ids.lost
    for (const int32_t e : gathered_)
        if (e < 0 || e >= n)
            throw std::runtime_error("layer " + std::to_string(il) +
                                     "'s routing came back from the device naming expert " + std::to_string(e) +
                                     " of " + std::to_string(n) + ": the device failed");
}

// A routing node, observed with its selected ids materialized: rewrite them if a policy asks,
// gather them, and drive every consumer — the trace, the drop policy, load_layer, the predictors
// and the prefetch — in the order their comments explain.
void RouterHook::on_topk(ggml_tensor * t, int il) {
    // selected_experts is [n_expert_used, n_tokens] but a VIEW of the full argsort
    // [n_expert, n_tokens]: its row stride is nb[1] (= n_expert*4), not
    // n_expert_used*4. Gather respecting the strides — a flat read would grab token
    // 0's sorted tail as token 1's experts, corrupting the KV cache.
    // The previous layer's weight chain has been fully offered by now.
    close_drop_layer();

    const int nu = (int) t->ne[0], nt = (int) t->ne[1];
    // The ids are read where they lie, or from a host copy when the routing ran on a device. The
    // scheduler synchronizes a split's backend before the observing callback, so the copy holds this
    // graph's routing. The policies below that rewrite the routing or read the router's inputs act
    // only on a node in host memory: on a device copy they would edit bytes the graph never reads
    // back, so those layers keep the router's own choice, which is the lossless default anyway.
    const bool on_host = host_readable(t);
    const char * ids = (const char *) t->data;
    // dt:tok.device-ids
    if (!on_host) {
        staged_ids_.resize(ggml_nbytes(t));
        ggml_backend_tensor_get(t, staged_ids_.data(), 0, staged_ids_.size());
        ids = staged_ids_.data();
    }
    // Route-ahead, in submission order: first the watchdog sample and the ranking job for
    // layer il+N (both need the ROUTER's ids, still untouched here), then the commit — BEFORE
    // the ids are gathered, so everything downstream — the trace, the drop policy, load_layer,
    // the weight chain the graph is about to run — sees the committed routing, not the
    // router's, and nothing disagrees about which experts this layer used.
    //
    // Substitution runs FIRST, before route-ahead and before the gather, for the same reason:
    // everything downstream — the trace, the drop policy, load_layer, the weight chain — must
    // see the routing that will actually run, and this is the last point where the ids are
    // still ours to change.
    // dt:tok.substitute
    if (on_host && substitute_armed()) apply_substitute(t, il, nu, nt);

    // dt:tok.route-ahead
    if (on_host && route_ahead_ > 0 && batch_phase_ == 1) {
        // Collect FIRST: the ranking racing this topk is keyed to the seq of the job the
        // PREVIOUS topk submitted, and the submit below bumps that seq — collecting after it
        // would stale-fail nearly every legitimate result (measured: half the layers fell to
        // passthrough exactly that way, surviving only when a slow load let an earlier
        // collect site catch them).
        route_ahead_collect(il);
        route_ahead_submit(t, il, nu, nt);
        apply_route_ahead(t, il, nu, nt);
    }

    gathered_.clear();
    for (int j = 0; j < nt; ++j)
        for (int k = 0; k < nu; ++k)
            gathered_.push_back(*(const int32_t *) (ids + (size_t) j * t->nb[1] + (size_t) k * t->nb[0]));
    if (!on_host) check_device_routing(t, il);

    if (trace_on_) {
        flush_pending(); // the previous layer's whole weight chain has been offered by now
        pending_.layer = il;
        pending_.nu = nu;
        pending_.nt = nt;
        pending_.ids = gathered_;
        pending_.weights.clear();
        pending_.dropped.clear();
        // Classify against the cache BEFORE load_layer makes these experts resident —
        // afterwards everything reads as a hit. Settle landed prefetches first, or an expert
        // a prefetch correctly guessed would be recorded as a miss.
        source_->settle_spec();
        pending_.residency.assign(gathered_.size(), (uint8_t) 0);
        source_->query_residency(il, gathered_.data(), (int) gathered_.size(), pending_.residency.data());
    }

    // The routing record keeps what this layer is about to ask the cache for, in the cache's own unit.
    if (rec_on_ && il >= 0) rec_.batches.push_back({(uint32_t) il, rec_decode_, gathered_});

    // Count what the ROUTER selected, here rather than inside apply_drop: a layer that is not
    // deferred yet (the first graph, or a phase the policy is not armed for) still routed these
    // experts, and a denominator that skipped them would report the drop rate as a fraction of
    // the wrong thing.
    if (drop_frac_ > 0.0f) experts_routed_ += (long long) gathered_.size();

    // Watchdog sample + submit the il+2 prediction job. Before the load flow on purpose: the
    // snapshot must precede load_layer, whose staging would otherwise count this layer's own
    // reads into the residency picture the job carries.
    if (on_host) predict_at_topk(t, il, nu, nt);

    // Open the layer for the drop policy. Deferring the load is only safe once this layer's
    // terminal weight node is known — otherwise there is no callback left to decide in, and the
    // expert matmul would run against slots nothing loaded. First graph of a run: load here.
    const bool defer = on_host && drop_armed() && il >= 0 && il < (int) term_variant_.size() && term_variant_[il] >= 0;
    drop_.layer = il;
    drop_.nu = nu;
    drop_.nt = nt;
    drop_.ids = t;
    drop_.deferred = defer;
    chain_last_ = -1;
    // dt:tok.drop.defer
    if (defer) {
        drop_ids_ = gathered_;
    } else {
        source_->load_layer(il, gathered_.data(), (int) gathered_.size());
        // Deferred layers speculate from apply_drop instead — after THEIR load, for the same
        // reason this call sits after the one above: the load's quiesce would cancel it.
        predict_after_load(il);
        route_ahead_collect(il);
    }

    // Score the predictors against the routing the router just produced — before the record
    // below moves on, or the previous-token predictor would be graded on the answer itself.
    // The ids gathered above are still the router's own choice: the drop policy edits them at
    // a later node, so a probed run measures routing, not what the cache left of it.
    if (predict_log_ && batch_phase_ == 1 && il >= 0 && il < n_layer_ && nt > 0)
        score_layer(il, gathered_.data() + (size_t) (nt - 1) * nu, nu);

    // Temporal prefetch: hint the next K layers with what the PREVIOUS token routed there,
    // to be read on idle lanes while this layer computes.
    // dt:tok.prefetch.temporal
    if (prefetch_layers_ > 0 && il >= 0 && il < n_layer_) {
        for (int k = 1; k <= prefetch_layers_; ++k) {
            const int tl = il + k;
            if (tl < n_layer_ && !prev_ids_[tl].empty())
                source_->prefetch(tl, prev_ids_[tl].data(), (int) prev_ids_[tl].size());
        }
    }

    // Record this layer's routing (the last token's row during prefill) for the next token to
    // predict from. Both consumers read it: the prefetch above, and the probe's previous-token
    // predictor — which is that same bet, scored instead of acted on.
    if ((prefetch_layers_ > 0 || predict_log_) && il >= 0 && il < n_layer_) {
        std::vector<int32_t> & rec = prev_ids_[il];
        rec.clear();
        // The gathered ids ARE this node's (nothing has edited them since), and unlike `t->data` they
        // are readable whichever memory the routing ran in.
        rec.assign(gathered_.begin() + (ptrdiff_t) (nt - 1) * nu, gathered_.begin() + (ptrdiff_t) nt * nu);
    }
}

bool RouterHook::on_eval(ggml_tensor * t, bool ask) {
    // The scheduler asks about every node of every split, whichever backend runs it.
    if (ask && count_device_nodes_ && in_device_memory(t)) ++device_nodes_;

    // Ordering matters: the compute trace runs before every other job below, so the timestamp is as
    // close to the boundary as possible and the streamer's own work (load_layer, the residency
    // query) lands inside the routing node's interval where it belongs — that IS what routing costs
    // here.
    if (ctrace_on_ && !ask) ctrace_observe(t);

    // dt:tok.capture
    if (capturing_) {
        if (ask) capture_sources(t);
        return false; // capture never isolates a node
    }

    const bool probe_on = probe_ && probe_->armed();
    const bool probe_ask = probe_on && ask && probe_->wants(t);
    if (probe_on && !ask) probe_->observe(t);

    // dt:tok.arena
    if (device_arena_) return arena_eval(t, ask, probe_ask);

    if (row_source_ && ask) serve_rows(t);

    // ── stream: the routing nodes get the single-node barrier so we see the selected ids ──
    // One prefix test decides whether any of the three matchers below can possibly fire. The vast
    // majority of a graph's nodes fail it and leave having done nothing else.
    const bool moe_node = tn::is_moe_node(t->name);
    // Every routing node below is filed under the BLOCK its layer computes from, the index the
    // streamer loads by: the routed ids, the weights applied to them and the gate's inputs of one
    // layer have to meet under one number, and on a graph that runs a block at several depths the
    // layer's own index is another (block_of). The device arena alone is told the graph's layer,
    // since what it follows is the graph's order (arena_eval).
    const int il = moe_node ? block_of(tn::node_layer(t->name, tn::k_topk_node)) : -1;
    const bool is_topk = il >= 0;
    // The weight nodes are asked for by a traced run, and by the drop policy, which decides on the
    // weights the matmul will actually apply. Each extra ask is another barrier — a handful per MoE
    // layer, on tensors of a few floats — so neither is on by default.
    int wl = -1;
    const bool want_weights = trace_on_ || drop_armed();
    const int weight_variant = (moe_node && want_weights) ? tn::weight_node(t->name, wl) : -1;
    const bool is_weights = weight_variant >= 0;
    if (is_weights) wl = block_of(wl);
    // Which of them is worth a BARRIER is a narrower question than which of them we recognise. The
    // chain's earlier nodes exist only so the terminal one can be identified; once a layer's
    // terminal is known, both consumers — the drop policy's decision point and the trace's
    // last-wins gather — read that node and no other. Isolating the rest costs a graph split and a
    // full compute-thread synchronization each, per layer, per token, on tensors of a few floats.
    //
    // Ask for the whole chain only while the layer is still learning its shape (term_variant_ < 0),
    // which is the first graph of a run and any graph after close_drop_layer forgets a terminal
    // that stopped appearing. That re-widening is what keeps this self-correcting: a graph that
    // moves is detected exactly as before, because the deferral still fails to be honoured.
    const bool weights_iso = is_weights && (wl < 0 || wl >= (int) term_variant_.size() || term_variant_[wl] < 0 ||
                                            term_variant_[wl] == weight_variant);
    // The gate matmul. The probe ISOLATES it (a barrier per layer — a probed run is not a
    // benchmark run); the prefetch only wants its source pointers, which the ask pass hands over
    // for free, so it asks for nothing and validates its barrier-less read with the watchdog
    // instead. Decode-only either way. The "-" in the pattern is what keeps
    // "ffn_moe_logits_biased-<il>" — a different node — from matching.
    // A layer's selection bias is learned in any phase: the prompt's graph carries the same node, so
    // the first decoded token is already ranked the way the router ranks it.
    if (ask && moe_node && (predict_on() || route_ahead_ > 0)) {
        if (const int bl = tn::node_layer(t->name, tn::k_logits_biased_node); bl >= 0)
            learn_selection(t, block_of(bl), /*before_gate=*/true);
        else
            learn_selection(t, block_of(tn::node_layer(t->name, tn::k_probs_biased_node)), /*before_gate=*/false);
    }
    const int gl = (moe_node && (predict_on() || route_ahead_ > 0) && source_ && batch_phase_ == 1)
                       ? block_of(tn::node_layer(t->name, tn::k_logits_node))
                       : -1;
    const bool is_logits = gl >= 0;
    // The predictors read both on the host, barrier-less; a layer whose router runs on a device
    // stashes neither and passes through.
    if (ask && is_logits && gl < n_layer_ && !in_device_memory(t->src[1])) {
        ggml_tensor * w = t->src[0];
        if (w && w->op == GGML_OP_NONE && w->data && !in_device_memory(w) && ggml_is_contiguous(w)) gate_w_[gl] = w;
        h_t_[gl] = t->src[1];
    }
    // The compute trace wants every node isolated — or, at layer granularity, only the first
    // node of each layer: the cursor advances on the ask stream (every node passes through
    // here), so one isolation request per layer transition. Layerless names (embeddings, the
    // head, mid-layer reshapes) never move the cursor, so they cannot fake a boundary. The
    // streamer only wants the routing ones.
    if (ask) {
        bool ctrace_iso = false;
        if (ctrace_on_) {
            if (!ctrace_layers_) {
                ctrace_iso = true;
            } else {
                const int nl = tn::any_node_layer(t->name);
                if (nl >= 0 && nl != ctrace_ask_layer_) {
                    ctrace_iso = true;
                    ctrace_ask_layer_ = nl;
                }
            }
        }
        // Route-ahead deliberately does NOT isolate the gate matmul: it wants the node's source
        // pointers (free, from this ask pass) and reads the row barrier-less at the topk, exactly
        // as the prefetch does — the isolated variant measured ~+0.04 s/token of pure barrier and
        // GEMV tax on the host. What makes that safe for a COMMITTED consumer is the watchdog in
        // route_ahead_submit plus the passthrough default, not a barrier.
        // Without a streamer the routing nodes are wanted only while the routing record is still
        // open: each is a barrier, and once the record is full a run that does not stream pays none.
        const bool want_topk = is_topk && (source_ || recording());
        // dt:tok.ask
        return ctrace_iso || want_topk || weights_iso || (is_logits && predict_log_) || probe_ask;
    }

    // The probe attaches to the gate matmul rather than to the topk node because this is where the
    // router's own two inputs are reachable: a graph intermediate cannot be found by name later, and
    // its pointer does not survive to the next graph. It writes nothing the graph will read.
    if (is_logits && predict_on()) predict_at_logits(t, gl);

    // Weights follow their layer's topk, so the pending record is already open; keep the last
    // one offered (tensor_names.h explains why) and let the flush read it. This runs BEFORE the drop
    // policy edits the same tensor, so the trace records the routing the router produced, not the
    // one the policy left behind — `dropped` is what says which is which.
    if (is_weights && host_readable(t) && t->type == GGML_TYPE_F32 && pending_.layer == wl && pending_.nu > 0)
        gather_weights(t, pending_.nu, pending_.nt, pending_.weights);

    // Learn which node ends this layer's weight chain, and — once known — use it as the point where
    // the routing is decided: everything the drop policy needs is final here, and nothing has
    // consumed it yet. The learning pass and the deferral are the same walk, so a layer whose chain
    // shape the hook has not seen yet simply keeps the undropped behaviour.
    if (is_weights && host_readable(t) && t->type == GGML_TYPE_F32 && drop_.layer == wl) {
        chain_last_ = (int8_t) weight_variant;
        if (drop_.deferred && wl >= 0 && wl < (int) term_variant_.size() && term_variant_[wl] == weight_variant)
            apply_drop(t);
    }

    // dt:tok.topk
    if (is_topk && t->data && t->type == GGML_TYPE_I32) {
        if (source_)
            on_topk(t, il);
        else if (rec_on_)
            record_topk(t, il);
    }
    return true;
}

} // namespace bmoe
