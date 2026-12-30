#pragma once

// Session's internals, shared by the files that implement it (session*.cpp, turn_*.cpp): the pimpl
// (Session::Impl), what open()'s steps hand one another (Opening), what a load's answer check came
// to, and the few helpers more than one of those files uses. Internal to core/src/engine.

#include "bmoe/session.h"
#include "bmoe/expert_layout.h"
#include "bmoe/route_trace.h"
#include "bmoe/decode_trace.h"
#include "bmoe/version.h"
#include "bmoe/probe.h"
#include "bmoe/ngram_draft.h"
#include "bmoe/log.h"
#include "bmoe/planner.h"
#include "backend_sampler.h"
#include "chat_messages.h"
#include "chat_parse.h"
#include "decide/decider.h"
#include "decide/llama_backend.h"
#include "logits.h"
#include "prefill_support.h"
#include "stop_text.h"
#include "thinking_control.h"
#include "prefill_path.h"
#include "llama_log.h"
#include "../moe/router_hook.h"
#include "../moe/decide_probe.h"
#include "../moe/gate_gemv.h"
#include "../moe/expert_stream_source.h"
#include "../moe/gguf_offsets.h"
#include "../moe/cache_fill.h"
#include "../moe/tensor_names.h"
#include "../moe/tensor_place.h"
#include "cache_brake.h"
#include "context_checkpoints.h"
#include "context_close.h"
#include "context_fallback.h"
#include "draft_driver.h"
#include "opening_stop.h"
#include "kv_cache_type.h"
#include "lora_adapter.h"
#include "media_input.h"
#include "prompt_stream.h"
#include "knob_trial.h"
#include "device_answer.h"
#include "logit_agreement.h"
#include "../io/platform_io.h"
#include "../io/mapping_release.h"
#include "../io/parallel_copy.h"
#include "../metrics/memory_snapshot.h"
#include "../util/clock.h"
#include "../util/stats.h"
#include "../util/units.h"

#include "ggml-backend.h"
#include "llama.h"
#include "ggml.h"

// llama.cpp's `common` layer (NOT the stable public API): chat-template rendering and
// reasoning parsing. See the note in the root CMakeLists / docs/seam.md.
#include "chat.h"
#include "common.h"
#include "speculative.h"

#include <algorithm>
#include <limits>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bmoe {

namespace session_detail {

using detail::batch_fill;
using detail::opening_stopped;
using detail::PrefillTally;

using clock_t_ = std::chrono::steady_clock;

inline double secs(clock_t_::time_point a, clock_t_::time_point b) {
    return std::chrono::duration<double>(b - a).count();
}

// The speculative driver reads llama.cpp's own mirror of a batch's entries (common_batch), not the
// llama_batch the engine decodes. It only reads entries (token, position, sequence, output), so a
// mirror without a context is enough: nothing here asks it to render a batch for a decode.
inline common_batch to_common_batch(const llama_batch & b) {
    common_batch out;
    out.tokens.reserve((size_t) b.n_tokens);
    for (int i = 0; i < b.n_tokens; ++i) {
        const int idx = out.add(b.token[i], b.pos[i], b.seq_id[i][0], b.logits[i] != 0);
        for (int s = 1; s < b.n_seq_id[i]; ++s)
            out.add_seq(idx, b.seq_id[i][s]);
    }
    return out;
}

// The chosen token's log-probability at a position and the `n` most likely tokens there, most likely
// first, from the raw logits: the distribution before any sampling stage, as llama.cpp's server
// reports it.
struct PositionLogprobs {
    float chosen = 0.0f;
    std::vector<TokenLogprob> top;
};
// Defined in session_eval.cpp.
PositionLogprobs
position_logprobs(const float * logits, int n_vocab, const llama_vocab * vocab, llama_token chosen, int n);

inline llama_token argmax(const float * logits, int n_vocab) {
    return detail::argmax(logits, n_vocab);
}

// Width of one prefill piece under a prefill device: one ubatch, so a decode call is one graph.
inline int prefill_piece(const SessionConfig & cfg) {
    return cfg.n_ubatch > 0 ? std::min(cfg.n_ubatch, cfg.n_batch) : cfg.n_batch;
}

// A run that does not stream keeps its routing only where it was asked to, and only for a MoE model.
inline bool records_unstreamed(const SessionConfig & cfg) {
    return !cfg.moe.enabled && cfg.moe.record_unstreamed && cfg.moe.routing_record_tokens > 0;
}

} // namespace session_detail

using namespace session_detail;

// All native state lives here, behind the pimpl. Built once by Session::open(); every
// generate() reuses the loaded model, the live context and the warm expert cache.
struct Session::Impl {
    SessionConfig cfg;
    std::string arch;
    double load_seconds = 0.0;

    // Ownership order matters at teardown: the source's I/O pool holds fds into the mmap'd
    // file and its buffers back the rebound expert tensors, so it must be shut down before
    // the context and model are freed. The destructor does that explicitly.
    std::unique_ptr<llama_model, void (*)(llama_model *)> model{nullptr, llama_model_free};
    llama_adapter_lora * lora = nullptr; // the adapter of cfg.lora, owned by `model`; null without one
    std::unique_ptr<llama_context, void (*)(llama_context *)> ctx{nullptr, llama_free};
    // Fills ctx's device expert cache in place; reset before ctx, its lanes may be writing the slots.
    std::unique_ptr<CacheFill> cache_fill;
    std::unique_ptr<RouterHook> hook; // heap: its address is baked into cparams.cb_eval_user_data
    // The experts' copy in a device backend's host memory (MoeStreamConfig::expert_host_buffer):
    // the expert tensors point into it, so it outlives the contexts and the model.
    std::unique_ptr<ggml_backend_buffer, void (*)(ggml_backend_buffer_t)> expert_host_buf{nullptr,
                                                                                          ggml_backend_buffer_free};
    // The same copy where the device's backend pinned memory this session allocated (a registered
    // host buffer, stage_experts_in_host_buffer) instead of allocating its own: unpinned and freed
    // with it, after the model.
    struct RegisteredHostMemory {
        void * p = nullptr;
        size_t size = 0;
        void (*unregister)(void *) = nullptr;
        RegisteredHostMemory() = default;
        RegisteredHostMemory(const RegisteredHostMemory &) = delete;
        RegisteredHostMemory & operator=(const RegisteredHostMemory &) = delete;
        ~RegisteredHostMemory() {
            if (!p) return;
            if (unregister) unregister(p);
            pio::vm_release(p, size);
        }
    };
    std::unique_ptr<RegisteredHostMemory> expert_host_registered;
    // Where each expert tensor pointed before the copy (the file's mapping), so the copy can be let
    // go of while the session opens: release_expert_host_copy.
    std::vector<std::pair<ggml_tensor *, void *>> expert_host_mapped;
    bool release_expert_host_copy(const char * why);
    // What the device holds for a context without the cache (the first context: its KV and its
    // graph's buffers), as the drop in its free memory when that context was made; 0 unmeasured.
    uint64_t context_device_bytes = 0;
    // The share of a device allocation the system's commit limit also pays for (0..1), measured once
    // on the device the cache is on; negative until measured. 0 wherever there is no commit limit.
    double device_commit_charge = -1.0;
    double commit_charge_of(ggml_backend_dev_t dev);
    detail::ContextRefusal refusal_after(ggml_backend_dev_t dev, size_t device_free_before, size_t cache_bytes);
    ExpertStreamSource source;
    // Kept per session, not per turn: the reference it measures stalls against is this machine's,
    // and a later turn of a chat is compared with what the earlier ones settled to.
    CacheBrake brake;

    // The knob trial (SessionConfig::trial): the lossless knobs measured on the first decodes once
    // the cache has settled, one knob after the other, each winner kept for the rest of the session
    // and returned (Session::measured_knobs). The stages run in this order; after the knobs,
    // the decode without a draft on a load that times a draft (stage_draft_off), then the decode rate of
    // the side of a decision across loads this load runs (KnobTrialConfig::device_tier and the others),
    // timed with every knob at its winner so no switch is in its windows.
    static constexpr int stage_threads = 0, stage_overlap = 1, stage_draft_off = 2, stage_rate = 3, stage_done = 4;
    struct Trials {
        std::vector<int> threads; // arms: the incumbent, then the candidates; empty: not measured
        std::vector<int> overlap; // arms as 0/1, the incumbent first; empty: not measured
        bool rate = false;        // the device tier's or the graph width's side is timed
        // A load that times a draft (KnobTrialConfig::spec_side above 0) also times the decode without it,
        // in windows of the same answer that skip the draft (stage_draft_off): the draft context still
        // catches up on every step, so nothing reopens, and the plan after needs no load of its own without
        // a draft. Its verdict is how fast those windows decoded against the drafting ones around them
        // (draft_off_ratio, 0 until measured); the steps it ran without drafting are left out of the
        // drafting side's rate (undrafted_*), and what the draft's own walk of each prompt took out of the
        // prompt is the prompt's rate without a draft (undrafted_prompt_*).
        bool draft_off = false;
        double draft_off_ratio = 0.0;
        double undrafted_tokens = 0.0, undrafted_seconds = 0.0;
        double undrafted_prompt_tokens = 0.0, undrafted_prompt_seconds = 0.0, undrafted_prompt_sq = 0.0;
        // A width trial's usage, over this load's turns: requests, tokens decoded, and the prompts longer
        // than the narrow width (tokens prefilled after reuse, and their seconds).
        int width_requests = 0;
        double width_gen = 0.0, width_long_tokens = 0.0, width_long_seconds = 0.0;
        // The request mix (MeasuredKnobs::mix_*), over every turn of this load whether a trial runs or
        // not: requests, tokens decoded, tokens of the prompts a device would take, and of those the
        // ones the host prefilled, with their seconds.
        int mix_requests = 0;
        double mix_gen = 0.0, mix_wide = 0.0, host_wide_tokens = 0.0, host_wide_seconds = 0.0;
        double served_wide_tokens = 0.0, served_wide_seconds = 0.0; // every wide prompt this load computed
        double served_wide_sq =
            0.0; // the sum of each such prompt's length times itself (its length, weighted by its tokens)
        // The draft model's drafting over this load's turns: seconds, and the verify steps they drafted for.
        double draft_pass_seconds = 0.0, draft_pass_steps = 0.0;
        // The device's free memory before the session's first context, and what a freed context left
        // missing from it (MeasuredKnobs::device_pool_residue_mb); negative where not read.
        int64_t pool_base_free = -1, pool_residue = -1;
        // What this load decoded over every turn, and the seconds it took: the rate of the side it
        // serves, once the probe has timed its windows (note_request_mix).
        double served_tokens = 0.0, served_seconds = 0.0;
        // Of those, what the probe waited through for the cache to settle: left out of the side's rate, so
        // a side is compared warm against warm (a cold device cache's first touches against a fitter's
        // placement that has none measured the cache 8-15% under what it decoded warm).
        double settle_tokens = 0.0, settle_seconds = 0.0;
        bool rate_timed = false; // the probe has timed its windows on this load
        bool served_rate_said = false;
        int stage = stage_done;
        std::unique_ptr<KnobTrial> cur;
        std::unique_ptr<RateProbe> rate_probe;
        // The decode's own cost (MeasuredKnobs::decode_compute_s), timed on every load once the trial
        // is done: its windows run with every knob at its winner, and it switches nothing.
        std::unique_ptr<RateProbe> cost_probe;
        // The flash of the cost probe's timed steps: the seconds the lanes read and the bytes, and what a
        // major fault cost a step (the reads no lane makes).
        double cost_io_s = 0.0;
        uint64_t cost_read_bytes = 0;
        FaultCost cost_faults;
        MeasuredKnobs result;
        uint64_t lookups_seen = 0, hits_seen = 0; // the cache's counters at the last step
    } trials;
    int threads_now = 0; // the decode thread count the contexts run with
    void arm_trials();
    void fit_cache_to_free(const MoeStreamConfig & moe);
    void start_trial_stage(bool settle);
    void next_trial_stage(bool settled);
    void rate_step(double seconds, int tokens, uint64_t lookups, uint64_t hits);
    void note_width_turn(int n_prompt, double prefill_seconds, int n_generated);
    void note_request_mix(const RunSummary & sum);
    KnobTrialConfig served_sides() const;
    void finish_trial_stage();
    bool apply_trial_arm(int arm);
    void set_decode_threads(int n);
    void trial_step(double seconds, int tokens);
    // Whether the next decode step skips the draft: a window of stage_draft_off timing the decode without it.
    bool draft_paused() const {
        return trials.stage == stage_draft_off && trials.cur && !trials.cur->done() && trials.cur->arm() == 1;
    }
    void finish_draft_off_stage();
    void cost_step(double compute_seconds, int tokens, double io_seconds, uint64_t read_bytes, uint64_t faults);
    void pause_trial();
    void resume_trial();
    void snapshot_trial_counters();

    // Prefill on an accelerator (SessionConfig::prefill); null when off. Created before the model
    // load, whose device list it holds, and opened after it.
    std::unique_ptr<detail::PrefillPath> prefill;
    bool prefill_check_refused = false; // its check on this model refused it (confirm_prefill_device)

    // Where the next graph actually goes: a device with no room right now leaves it on the host.
    bool place_prefill(bool on_device, bool hold_slots = false) {
        return prefill ? prefill->place(on_device, hold_slots) : false;
    }
    // What llama_decode returns where a backend failed under the graph (GGML_STATUS_FAILED), apart from
    // an abort, an allocation refused and a batch with no slot. llama.h names it only as below -1.
    static constexpr int decode_backend_failed = -3;
    // The width of the prompt pass computing now, left set by a throw from inside it and 0 otherwise:
    // what tells a backend that failed under a prompt's graph (a lost device) from anything else a turn can
    // throw, so only the first reaches the model's record (keep_failed_width). A pass of a batch the API
    // does not size is the context's width, the most it can be.
    int prompt_pass_width = 0;
    // The widest pass of this turn's prompt, the one a failure is laid to. A device's graph is queued, so a
    // loss can show only on the graph after the one that caused it, and a prompt ends in a pass of a few
    // tokens (ContextCheckpoints::next_stop): the pass that reports it says little about the width.
    int prompt_widest_pass = 0;
    template <class F> int prompt_pass(llama_context * c, int n_tokens, F && compute) {
        const int width = (int) llama_n_ubatch(c);
        prompt_pass_width = n_tokens > 0 ? std::min(n_tokens, width) : width;
        prompt_widest_pass = std::max(prompt_widest_pass, prompt_pass_width);
        const int rc = compute();
        prompt_pass_width = 0;
        return rc;
    }
    // Keep the width a device failed at under this turn's prompt, for the next plan, which halves it.
    void keep_failed_width();
    // The same where a decode returned `rc` and nothing was thrown, which alone is no lost device: Metal
    // answers so where another program holds the memory for a moment, and the record is never forgotten.
    // The width is kept only where a device of this run no longer computes at all.
    void keep_failed_width_if_lost(int rc);
    bool device_lost() const;
    int decode_placed(llama_context * c, const llama_batch & b) {
        return prompt_pass(c, b.n_tokens, [&] { return prefill ? prefill->decode(c, b) : llama_decode(c, b); });
    }
    int decode_placed_ext(llama_context * c, llama_batch_ext * b) {
        return prompt_pass(
            c, 0, [&] { return prefill ? prefill->decode_ext(c, b) : llama_process(c, LLAMA_PROCESS_TYPE_DECODE, b); });
    }
    // Every exit from a prefill (errors and cancellation included) leaves the weights on the host:
    // the next graph may be a decode, and the CPU cannot read a device buffer.
    struct PlacementGuard {
        Impl & im;
        ~PlacementGuard() { im.place_prefill(false); }
    };
    // Every drop of the target context's memory goes through here (a new chat whose prefix nothing
    // stands in for, a rollback with no boundary to rewind to, perplexity, a discarded capture or
    // warm-up). It forgets the cells and leaves the buffers as they are. A data clear memsets the
    // whole KV, and the positions a conversation never reached are zero pages from llama.cpp's own
    // clear at allocation, which a kernel with compressed swap parks there at almost no cost: the
    // memset faults all of them back in as real memory at once, on a phone right when a new chat
    // arrives. The buffers do not need it: a free cell is masked out of attention, and the graph
    // zeroes the recurrent state of a cell that has no source before reading it (rs_z). A partial
    // seq_rm and a checkpoint restore leave the same stale-but-free cells behind on every turn. A
    // state a prefill device moved needs it no more: the mask and rs_z are read from the cells, which
    // stay llama.cpp's wherever the bytes live. Zeroing cost twice there, the moved copy and the
    // buffers llama.cpp first allocated, whose pages the memset faulted back in after they had been
    // handed back (PrefillDevice::init_state).
    void clear_memory(llama_context * c) { llama_memory_clear(llama_get_memory(c), /*data=*/false); }

    // A draft made by weights (SpecConfig::uses_driver) needs a SECOND context beside the target,
    // and llama.cpp's speculative driver over the pair (engine/draft_driver.h). For the model's own
    // head it is a context over the SAME model, of the type llama.cpp builds the nextn graph in, and
    // it carries the same eval callback as the target — the hook is per-context, not per-model — so
    // the head's expert layer is captured and streamed by the one source both contexts share. For a
    // draft file it is a context over that file's model, with no callback: nothing of it is streamed.
    //
    // The n-gram source has no equivalent state: it drafts from the token history alone, which is
    // why it costs no context, no memory and no expert read. Everything below this group is shared
    // by every source, because the verify half of the loop does not care who drafted.
    // The draft weights when they come in a file of their own (SpecConfig::draft_file): the head's
    // file or a drafter. Null when the head is the model's own nextn block. Declared before the draft
    // context so it outlives it. draft_kind is what drafts, as llama.cpp's driver names it.
    detail::DraftKind draft_kind;
    std::unique_ptr<llama_model, void (*)(llama_model *)> model_dft{nullptr, llama_model_free};
    std::unique_ptr<llama_context, void (*)(llama_context *)> ctx_dft{nullptr, llama_free};
    common_speculative_ptr draft_driver;
    // Serves both roles on the speculative path, never both at once: a prefill chunk (up to
    // n_batch tokens, logits on the last) and a verify pass (1 + draft_max tokens, logits on all).
    llama_batch mtp_batch{};
    bool mtp_batch_owned = false; // whether mtp_batch holds a llama_batch_init allocation to free
    std::vector<llama_token> draft_buf;
    long long mtp_drafted = 0;
    long long mtp_accepted = 0;
    long long mtp_decodes = 0;
    // Steps that drafted anything at all. Against mtp_decodes this is the n-gram source's match
    // rate — the fraction of the run where it had evidence and widened the verify batch. For the
    // head it is all of them, since it drafts unconditionally unless p_min stops it.
    long long drafted_steps = 0;
    // Time spent drafting and catching the draft context up, i.e. everything speculation adds
    // OUTSIDE the target decode. It used to land in loop_overhead_ms together with sampling and
    // rendering, where it could only be inferred by differencing against an unspeculated run.
    double mtp_draft_seconds = 0.0;
    // Flash bytes those passes streamed. The MTP block is a MoE layer of its own, so drafting has
    // an I/O cost as well as a compute one — and it is invisible to the route trace, whose framing
    // brackets the target decode only. Without this the growth in bytes/token under speculation
    // cannot be split between the widened verify union on the trunk and the head's own routing,
    // which are attacked in completely different ways.
    uint64_t mtp_draft_read_bytes = 0;

    const llama_vocab * vocab = nullptr;
    int n_vocab = 0;
    int n_expert_used = 0; // effective routing width, after any override (0 = not MoE)
    int n_layer = 0;
    // Trained MTP heads in this gguf (0 = no nextn block). The MTP block occupies layer indices
    // [n_layer, n_layer + n_layer_nextn), contiguous with the trunk and using the same tensor
    // naming, so widening the streamer's layer bound by it is all the streamer needs to reach it.
    int n_layer_nextn = 0;
    bool chat_on = false;
    common_chat_templates_ptr chat_tmpls;
    // How a think=false request can be honoured on this model; probed once at open(). Template
    // (the fail-open default) means the flag alone does the job and generate() adds nothing.
    ThinkControl think_ctl = ThinkControl::Template;
    // Whether the template takes several tool calls in one turn: what a request that does not say
    // gets (GenerateRequest::parallel_tool_calls). Read once at open(), like think_ctl.
    bool parallel_tool_calls = false;
    // The reasoning-effort levels the template renders and the ones it raises on, read once at open()
    // like think_ctl: what a request's GenerateRequest::reasoning_effort is checked against.
    detail::EffortLevels effort_levels;
    bool backend_inited = false;
    // What release_file_mappings left behind on purpose; released only after `model` is gone
    // (its teardown still unmaps/closes what it believes is its mapping; see mapping_release.h).
    pio::MappingPlaceholders mapping_placeholders;

    // Sampling chain, built once at open() only when sampling is requested (temp > 0); null on the
    // greedy default, where the decode loop stays on the argmax fast path. See open()/generate().
    llama_sampler * smpl = nullptr;
    // On-device greedy sampler attached to ctx seq 0 when the turn is eligible.
    detail::BackendSampler backend_sampler;

    // Multi-turn chat state (chat mode only). chat_history is the running conversation the
    // template is re-rendered over each turn; kv mirrors the tokens currently decoded
    // into the context's KV (seq 0), in order, so the next turn can reuse the common prefix
    // and prefill only the diverging suffix instead of re-running the whole conversation.
    std::vector<common_chat_msg> chat_history;
    // The stream, not a plain token list: an image in it is a span of placeholders over fewer
    // positions than tokens, and kv.pos_at() is where the context is cut (prompt_stream.h).
    detail::PromptStream kv;
    // The projector, when the session was opened with one: the prompt's images go through it.
    std::unique_ptr<detail::MediaInput> media;
    // A batch of the session's own for a prompt with images in it: its text runs are placed by
    // explicit positions, since the image before them took fewer than its tokens.
    llama_batch media_batch{};
    bool media_batch_owned = false;
    // Speculation drafts from the token list, and an image's tokens are not in the vocabulary: a
    // conversation that has held an image runs without a draft until it is cleared (said once).
    bool media_in_conversation = false;
    bool media_spec_logged = false;
    // What a refused cut of the KV rolls back to (context_checkpoints.h). They describe a prefix of
    // kv, so they go wherever it goes.
    detail::ContextCheckpoints checkpoints;
    bool checkpoint_size_logged = false; // the size is the model's, so said once per session
    int checkpoint_turn = 0;             // which request took a checkpoint (ContextCheckpoints::create)
    detail::CheckpointContexts checkpoint_contexts() { return {ctx.get(), ctx_dft.get(), draft_driver.get()}; }
    void forget_kv_tokens() {
        kv.clear();
        checkpoints.clear();
        media_in_conversation = false;
    }
    // Target and draft positions, the token/media record and every checkpoint share a prefix.
    void clear_chat_memory() {
        clear_memory(ctx.get());
        if (ctx_dft) llama_memory_clear(llama_get_memory(ctx_dft.get()), true);
        forget_kv_tokens();
    }
    // Keep the first n tokens of the KV and drop the rest. Where the memory refuses the cut, or a
    // sliding window has already let go of what the cut would read (memory_covers), the
    // newest checkpoint at or before n stands in for it; returns how many tokens are still held,
    // 0 with the context cleared when no checkpoint helps. A cut inside an image moves to its
    // start: an image is held whole or not at all.
    size_t keep_kv_prefix(size_t n) {
        n = std::min(n, kv.size());
        if (const detail::MediaSpan * m = kv.media_at(n); m && m->begin < n) n = m->begin;
        size_t kept = n;
        // dt:req.reuse.cut
        if (!checkpoints.memory_covers(checkpoint_contexts(), (int64_t) n) ||
            !llama_memory_seq_rm(llama_get_memory(ctx.get()), 0, kv.pos_at(n), -1)) {
            kept = (size_t) checkpoints.restore(checkpoint_contexts(), (int64_t) n);
            if (kept == 0) clear_memory(ctx.get());
        }
        kv.truncate(kept);
        checkpoints.drop_after((int64_t) kept);
        return kept;
    }

    // decide()'s kept prefix state. Chosen at the first decide() (the policy needs the backend's
    // answer on prefill cost), null when the policy keeps none.
    std::unique_ptr<detail::IPrefixCache> decide_cache;
    bool decide_cache_chosen = false;
    // The experimental decide() probe, and how many decisions it has written.
    std::unique_ptr<DecideProbe> decide_probe;
    int decide_seq = 0;

    // Route trace (diagnostics): null unless requested AND streaming is on — there is no routing
    // to trace otherwise.
    IRouteTraceSink * route_trace = nullptr;

    // Which generate() this is, 0-based. It labels a trace's rows, and it labels every token's
    // metrics — a multi-turn CSV is unreadable without it, and the two-turn A/B (a fast turn, an
    // idle, then the turn that pays for it) is exactly what this engine is measured by.
    int turn = 0;

    // Decode traces (diagnostics): null unless requested. The compute trace needs no streaming —
    // it measures the graph, which a dense mmap run has too; the I/O trace needs the streamer,
    // since there are no engine-issued reads without it. See bmoe/decode_trace.h.
    IComputeTraceSink * compute_trace = nullptr;
    IIoTraceSink * io_trace = nullptr;
    std::vector<IoTraceRow> io_rows_scratch;

    // Stated once to a metrics sink, before the first token: the model and configuration every row
    // it writes was produced under. info_sent guards a session's many generate() calls from
    // interleaving preambles between turns.
    RunInfo info;
    bool info_sent = false;

    std::atomic<bool> cancel_requested{false};
    const std::atomic<bool> * caller_stop = nullptr; // borrowed only by the current generate()
    bool cancelled() const {
        return cancel_requested.load(std::memory_order_relaxed) ||
               (caller_stop && caller_stop->load(std::memory_order_relaxed));
    }
    // Set while a cancel's abort is in flight, so llama.cpp's report of the aborted decode is not
    // shown as an error (engine/llama_log.h). The abort callback sets it; end_cancel_quiet() clears.
    std::atomic<bool> cancel_quieted{false};
    // Close the window the abort callback opened, if it did, and say in the engine's own words
    // what llama.cpp's demoted lines would have reported as a failure.
    void end_cancel_quiet() {
        if (!cancel_quieted.exchange(false, std::memory_order_relaxed)) return;
        detail::llama_log_cancel_end();
        log_printf(LogLevel::Info, "cancelled: the decode in progress was stopped on request");
    }

    // ── open(), one named step at a time, in the order open() calls them (see Opening) ──
    struct Opening;
    bool load_model(Opening & o, llama_model ** reference = nullptr);
    detail::DeviceAnswer compare_device_answer(Opening & o);
    detail::AnswerWeighing weigh_device_answer(const detail::DeviceAnswer & a) const;
    bool read_model(Opening & o);
    bool build_hook(Opening & o);
    bool resolve_gate_mirror(GateMirror m, Opening & o);
    bool create_contexts(Opening & o);
    // What create_contexts' asks came to: the contexts that opened (null where none did).
    struct AskedContexts {
        llama_context * target = nullptr;
        llama_context * draft = nullptr;
        bool draft_refused = false; // the last ask opened the target and not its draft
    };
    AskedContexts ask_contexts(Opening & o, llama_context_params & cparams);
    void build_sampler(const SessionConfig & c);
    void install_abort_callback();
    bool init_speculation(Opening & o);
    bool init_draft_driver(Opening & o);
    llama_context * open_draft_context(llama_context * target, const llama_context_params & cparams);
    uint64_t draft_driver_device_bytes(Opening & o, uint32_t n_batch);
    static ggml_backend_dev_t draft_rows_device(const SessionConfig & c);
    bool stage_experts_in_host_buffer(Opening & o);
    bool bind_streaming(Opening & o);
    bool capture_warmup(Opening & o);
    bool arm_device_cache(Opening & o);
    bool device_cache_armed = false;
    // The devices this load may put a layer on, and so a layer's KV cache (load_model): asked by
    // create_contexts whether they can write the cache's rows in its types.
    std::vector<ggml_backend_dev_t> layer_devices;
    bool kv_host_logged = false; // said once, though a context may be created several times
    bool bind_expert_offsets(Opening & o, const GgufOffsets & offs, std::vector<LayerExperts> & layers, int & n_expert);
    void hand_over_dense_weights(const SessionConfig & cfg,
                                 const GgufOffsets & offs,
                                 const std::vector<LayerExperts> & layers,
                                 std::vector<std::string> & unaccounted);
    void
    release_mapping(const SessionConfig & cfg, const GgufOffsets & offs, const std::vector<std::string> & unaccounted);
    void arm_route_trace(Opening & o, int n_expert, std::vector<uint64_t> dense_bytes);
    void arm_routing_record(Opening & o, int n_expert);
    bool arm_unstreamed_record(Opening & o);
    bool open_prefill_device(Opening & o);
    void hand_back_prefill(const std::string & why);
    bool confirm_prefill_device(Opening & o);
    void arm_decode_traces(Opening & o);
    void describe_run(Opening & o);
    void warn_about_load(const SessionConfig & cfg);

    // ── generate(): the steps before a turn, and the turn itself (see Turn) ──
    void begin_generate(const GenerateRequest & req, IMetricsSink * sink);
    struct Turn;

    // Before the contexts are freed: where a backend lost its device they are left instead, both of them
    // (engine/context_close.h). True where they were.
    bool leave_lost_contexts() {
        std::string why;
        if (detail::contexts_can_close({ctx_dft.get(), ctx.get()}, &why)) return false;
        detail::note_contexts_left(why);
        backend_sampler.release_lost();
        (void) ctx_dft.release();
        (void) ctx.release();
        return true;
    }

    ~Impl() {
        end_cancel_quiet(); // a window still open would demote every later llama.cpp error
        // Deterministic teardown order: stop the I/O pool (it holds fds into the mmap and its
        // buffers back the rebound expert tensors), then the context (its eval callback points
        // at the hook), then the hook, then unmap the model, then release the backend. The hook's
        // prediction worker goes first of all: it reads gate weights the source frees.
        if (hook) hook->predict_worker_stop();
        source.shutdown();
        // Hands every weight back to its mapping, then frees the device copy: before the model goes.
        prefill.reset();
        if (smpl) llama_sampler_free(smpl); // independent of ctx/model; free before them
        // The speculative driver holds both contexts and detaches the backend samplers it
        // installed on the draft one, so it goes before either context is freed.
        draft_driver.reset();
        if (mtp_batch_owned) llama_batch_free(mtp_batch);
        if (media_batch_owned) llama_batch_free(media_batch);
        leave_lost_contexts();
        backend_sampler.detach();
        ctx_dft.reset();
        cache_fill.reset();
        ctx.reset();
        hook.reset();
        model.reset();
        expert_host_buf.reset();
        expert_host_registered.reset();
        mapping_placeholders.release();
        if (backend_inited) llama_backend_free();
    }
};

// What open()'s steps hand one another: the request, the facts settled so far, and the caller's
// error out-parameter. A step that fails sets the error through fail() and returns false, and
// open() stops there, so a step never runs after one that failed — the same early returns the
// single function had, now one per step.
struct Session::Impl::Opening {
    const SessionConfig & cfg; // the caller's: im.cfg is a copy a step may correct (a device dropped)
    std::string & error;
    IRouteTraceSink * route_trace;
    IComputeTraceSink * compute_trace;
    IIoTraceSink * io_trace;

    // The gguf header answers several separate questions below — the arch-prefixed key for a
    // top-k override, the route trace's effective top-k, the run info's top-k/expert count, and
    // the streamer's per-tensor file offsets — and each used to reopen and reparse the file for
    // its own answer. Parse it at most once, lazily: the callers are conditional (a run with no
    // override, no trace and no streaming asks nothing), so an eager read would be work the
    // common path never needs. One parse serves both the model info and the offsets.
    GgufMeta gguf_meta{};
    bool gguf_meta_read = false;
    const GgufMeta & meta() {
        if (!gguf_meta_read) {
            gguf_meta = read_gguf_meta(cfg.model_path.c_str());
            gguf_meta_read = true;
        }
        return gguf_meta;
    }
    const GgufModelInfo & gguf() { return meta().info; }

    ExpertLayout layout{};    // set by read_model when streaming; left !ok otherwise, and then no tensor matches it
    int n_layer_streamed = 0; // set by build_hook

    bool fail(std::string msg) {
        error = std::move(msg);
        return false;
    }
    bool stopped() { return opening_stopped(cfg, error); }
};

// What a load's answer check came to, for open() to act on once the placement it judged is gone.
struct Session::AnswerCheck {
    bool ran = false;
    detail::DeviceAnswer result;
    // The device computes the model and the cores serve a request sooner (weigh_answer_sides).
    bool cores_faster = false;
};

} // namespace bmoe
