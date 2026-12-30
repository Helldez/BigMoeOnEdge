// The router hook's recorders: the route trace, the routing record and the compute trace.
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

void RouterHook::set_trace(bool on) {
    trace_on_ = on;
    pending_ = PendingLayer{};
    trace_rows_.clear();
}

void RouterHook::begin_trace_batch(int base_pos, int n_tokens, int phase, int turn) {
    trace_base_pos_ = base_pos;
    trace_batch_n_ = n_tokens > 0 ? n_tokens : 1;
    trace_phase_ = phase;
    trace_turn_ = turn;
    pending_ = PendingLayer{};
    trace_rows_.clear();
}

void RouterHook::end_trace_batch() {
    flush_pending();
}

void RouterHook::set_routing_record(int max_tokens, RoutingTrace shape) {
    rec_max_ = max_tokens > 0 ? max_tokens : 0;
    rec_on_ = rec_decode_ = rec_in_prompt_ = false;
    rec_chunks_.clear();
    rec_ = std::move(shape);
    rec_.batches.clear();
    rec_.prefill_tokens = rec_.decode_tokens = 0;
}

void RouterHook::begin_record_batch(int phase, int n_tokens) {
    rec_on_ = false;
    if (rec_max_ <= 0 || n_tokens <= 0 || rec_.decode_tokens >= (uint32_t) rec_max_) return;
    rec_on_ = true;
    if (phase == 1) {
        rec_decode_ = true;
        rec_in_prompt_ = false;
        rec_.decode_tokens += (uint32_t) n_tokens;
        return;
    }
    rec_decode_ = false;
    if (!rec_in_prompt_) {
        rec_in_prompt_ = true;
        rec_chunks_.clear();
    }
    rec_chunks_.emplace_back(rec_.batches.size(), n_tokens);
    rec_.prefill_tokens += (uint32_t) n_tokens;
    // Over the bound, this prompt's oldest chunks go: the cache a decode starts from holds the
    // prompt's tail, so the tail is the part a replay needs. The chunk starting now always stays.
    while (rec_.prefill_tokens > (uint32_t) rec_max_ && rec_chunks_.size() > 1) {
        const size_t from = rec_chunks_[0].first, to = rec_chunks_[1].first;
        rec_.batches.erase(rec_.batches.begin() + (ptrdiff_t) from, rec_.batches.begin() + (ptrdiff_t) to);
        rec_.prefill_tokens -= (uint32_t) rec_chunks_[0].second;
        rec_chunks_.erase(rec_chunks_.begin());
        for (auto & c : rec_chunks_)
            c.first -= to - from;
    }
}

void RouterHook::set_compute_trace(bool on, bool per_layer) {
    ctrace_on_ = on;
    ctrace_layers_ = per_layer;
    compute_rows_.clear();
}

void RouterHook::begin_compute_batch(int step, int phase, int turn) {
    ctrace_step_ = step;
    ctrace_phase_ = phase;
    ctrace_turn_ = turn;
    ctrace_seq_ = 0;
    ctrace_ask_layer_ = -1;
    ctrace_obs_layer_ = -1;
    // The first node of the graph is charged from here, so the mark must be taken as close to
    // llama_decode as the caller can manage — anything between them lands on node 0.
    ctrace_mark_ = std::chrono::steady_clock::now();
    ctrace_faults_ = pio::major_faults();
}

// Layer granularity: emit the closing row for the segment `interval_layer`, charged the wall
// and faults since the previous boundary. Shared by the observe path and end_compute_batch.
void RouterHook::ctrace_close_segment(int interval_layer, const char * tail_name) {
    const auto now = std::chrono::steady_clock::now();
    const uint64_t faults = pio::major_faults();
    ComputeTraceRow r;
    r.turn = ctrace_turn_;
    r.phase = ctrace_phase_;
    r.step = ctrace_step_;
    r.seq = ctrace_seq_++;
    r.layer = interval_layer;
    r.op = "LAYER";
    r.name = tail_name ? tail_name : (interval_layer < 0 ? "pre" : tn::block_label(interval_layer));
    r.wall_ns = (uint64_t) std::chrono::duration_cast<std::chrono::nanoseconds>(now - ctrace_mark_).count();
    r.majflt = faults - ctrace_faults_;
    compute_rows_.push_back(std::move(r));
    ctrace_mark_ = now;
    ctrace_faults_ = faults;
}

void RouterHook::end_compute_batch() {
    // Node granularity has no dangling interval: the last node was itself isolated and observed.
    // The tail row absorbs whatever ran between the last boundary and this call — keep the call
    // adjacent to llama_decode's return or the decode epilogue is billed to the LM head.
    if (!ctrace_on_ || !ctrace_layers_) return;
    ctrace_close_segment(-1, "post");
}

// ── compute trace: close the previous node's interval, open the next ──
void RouterHook::ctrace_observe(const ggml_tensor * t) {
    if (ctrace_layers_) {
        // Only isolated nodes reach this branch: layer boundaries, plus the routing nodes the
        // streamer isolates anyway (a barrier that exists untraced too, so it is free to use).
        // The interval since the previous boundary belongs to the segment we are LEAVING —
        // attributing it to this node's layer would misfile nearly a whole layer, since a
        // boundary node is the first node of the next one.
        ctrace_close_segment(ctrace_obs_layer_, nullptr);
        const int nl = tn::any_node_layer(t->name);
        if (nl >= 0) ctrace_obs_layer_ = nl; // layerless nodes (reshapes, views) don't move the cursor
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const uint64_t faults = pio::major_faults();
    ComputeTraceRow r;
    r.turn = ctrace_turn_;
    r.phase = ctrace_phase_;
    r.step = ctrace_step_;
    r.seq = ctrace_seq_++;
    r.layer = tn::any_node_layer(t->name);
    r.op = ggml_op_name(t->op);
    r.name = t->name;
    r.wall_ns = (uint64_t) std::chrono::duration_cast<std::chrono::nanoseconds>(now - ctrace_mark_).count();
    r.majflt = faults - ctrace_faults_;
    compute_rows_.push_back(std::move(r));
    ctrace_mark_ = now;
    ctrace_faults_ = faults;
}

// A run with no streamer still records its routing when asked to (the plan does, to price a cache
// it cannot price yet): the ids are read where they lie, or from a host copy when the routing ran
// on a device, and nothing else the streamer's path does happens here.
void RouterHook::record_topk(ggml_tensor * t, int il) {
    if (il < 0) return;
    const int nu = (int) t->ne[0], nt = (int) t->ne[1];
    const char * ids = (const char *) t->data;
    const bool on_host = host_readable(t);
    if (!on_host) {
        staged_ids_.resize(ggml_nbytes(t));
        ggml_backend_tensor_get(t, staged_ids_.data(), 0, staged_ids_.size());
        ids = staged_ids_.data();
    }
    gathered_.clear();
    for (int j = 0; j < nt; ++j)
        for (int k = 0; k < nu; ++k)
            gathered_.push_back(*(const int32_t *) (ids + (size_t) j * t->nb[1] + (size_t) k * t->nb[0]));
    if (!on_host) check_device_routing(t, il);
    rec_.batches.push_back({(uint32_t) il, rec_decode_, gathered_});
}

} // namespace bmoe
