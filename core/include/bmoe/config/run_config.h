// A full run: every sub-config, the run-wide knobs, and the checks over them (bmoe/config.h is the
// umbrella).
#pragma once

#include "bmoe/config/lora.h"
#include "bmoe/config/moe_stream.h"
#include "bmoe/config/prefill_device.h"
#include "bmoe/config/sampling.h"
#include "bmoe/config/spec.h"
#include "bmoe/config/trial.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bmoe {

// Whether Session::decide() keeps the model state after a request's prefix and restores it when the
// next request's prefix extends it (bmoe/decide.h).
enum class PrefixCacheMode {
    // On where splitting a prompt at the prefix costs only the tokens on each side — the CPU, where
    // prefill time scales with the tokens fed. Off where every prefill graph costs about the same at
    // any width, because there a second graph for the few tokens after the prefix costs as much as
    // prefilling the whole prompt again.
    Auto,
    On,
    Off,
};

// Stable lowercase spelling ("auto", "on", "off"), shared by the CLI flag and the telemetry.
const char * prefix_cache_mode_name(PrefixCacheMode m);
// The inverse of prefix_cache_mode_name. False, and `out` untouched, on any other spelling.
bool parse_prefix_cache_mode(const std::string & s, PrefixCacheMode & out);

// Session::decide() policy. Fixed for the session.
struct DecideConfig {
    // Off by default: decide() then refuses every request and nothing is allocated for it, so a
    // session that does not use decisions is exactly what it was before the feature existed.
    bool enabled = false;
    PrefixCacheMode prefix_cache = PrefixCacheMode::Auto;
    // Experimental diagnostic: append one JSONL line per decision to this file, with the experts each
    // layer routed and the answer read at every layer's exit (see core/src/moe/decide_probe.h).
    // Empty = off. Needs the eval callback, i.e. --moe-stream or a prefill device.
    std::string probe_path;
};

// Which compute devices llama.cpp is handed at load.
enum class DeviceUse {
    Auto,    // every device when a layer is placed on one, the CPU alone otherwise
    All,     // every device llama.cpp finds, placed on or not
    CpuOnly, // the CPU and nothing else
};

// The element type of the K and V caches, by llama.cpp's own names (its --cache-type-k and
// --cache-type-v). F16 is llama.cpp's default. Every other type changes the output, the quantized
// ones by storing the cache in fewer bits (llama.cpp rotates a quantized cache's heads first, which
// is most of what keeps 4 bits usable). The planner never picks one; the default below is the one
// lossy choice the engine makes for its caller.
enum class KvCacheType { F16, BF16, F32, Q8_0, Q5_1, Q5_0, Q4_1, Q4_0, IQ4_NL };

// Q8_0 by default, where llama.cpp keeps F16: on this engine the KV is memory the expert cache does
// not get, and a long agent chat (18 turns to 60k on a 35B model, 16 GB) decoded in 281-303 s at Q8_0
// against 442-490 s at F16. F16 is the lossless choice, one flag away.
inline constexpr KvCacheType k_default_kv_cache_type = KvCacheType::Q8_0;
// Every value, in declaration order, and its llama.cpp name: the one list both the parameter table
// and the telemetry read.
inline constexpr KvCacheType k_kv_cache_types[] = {KvCacheType::F16,  KvCacheType::BF16, KvCacheType::F32,
                                                   KvCacheType::Q8_0, KvCacheType::Q5_1, KvCacheType::Q5_0,
                                                   KvCacheType::Q4_1, KvCacheType::Q4_0, KvCacheType::IQ4_NL};
const char * kv_cache_type_name(KvCacheType t);

// A full run: model, prompt, decoding, streaming, telemetry.
struct RunConfig {
    std::string model_path;
    // The multimodal projector (an `mmproj` GGUF) that gives the model image input, loaded beside it.
    // Empty: text only. Any model llama.cpp's projector library knows, any quantization of either
    // file: the projector is read by its own header, nothing here names a family.
    std::string mmproj;
    // The most tokens one image may take, for a projector whose token count follows the image's
    // size (0 = the projector's own cap, thousands for a photo). Each is prefilled as a prompt token,
    // so the cap is what an image costs: a host that prefills image tokens slowly wants few.
    int image_max_tokens = 0;
    LoraConfig lora; // an adapter applied to the model; none by default
    std::string prompt = "The capital of Japan is";
    // Image files the prompt places with image_marker() (bmoe/chat.h), in order: the one-shot run's
    // input beside `prompt`, read by the front-end and handed to the session as bytes.
    std::vector<std::string> images;
    int n_predict = 128;
    int n_threads = 4;
    // Threads for prefill, which is a different question from threads for decode: prefill is
    // compute-bound and scales with cores, while a streamed decode spends most of its time waiting
    // on flash and gains nothing from more of them. 0 means "same as n_threads", the historical
    // behaviour and what every caller that never heard of this gets.
    int n_threads_batch = 0;
    int n_ctx = 2048;

    // Largest batch computed in one graph, i.e. the prefill chunk size. 0 (the default) means
    // "follow n_ctx", which prefills any fitting prompt in a single pass.
    //
    // It is worth exposing because it does not only cost time, it costs RESIDENT MEMORY: the
    // scheduler reserves compute buffers for the worst-case graph, which is a full-width prefill,
    // and on this engine every MiB reserved is a MiB the expert cache and the dense weights do not
    // get. The reservation scales with the context (docs/benchmark-method.md), which is exactly the
    // coupling this knob breaks.
    //
    // Decode is unaffected: a decode graph is one token wide whatever this says. The cost is
    // prefill throughput, which processes a long prompt in more, smaller passes.
    int n_ubatch = 0;

    // The widest graph a run computes at once when n_ubatch is 0: as wide as the context up to here.
    // Past it the buffers stop following the context alone. The attention mask is a row of the
    // whole context per token of width, so at width = context the host buffer grows with its square,
    // and a long enough context aborts the process inside llama.cpp before the reservation can report
    // it (#566, docs/hardware-planning.md). At this width a 32768 context reserves about 1.7 GB, and a
    // prompt longer than it takes more passes; under it nothing changes, so the single pass that is
    // the cheapest prefill for flash reads stays for every prompt that fits in one. This is the width of a run nothing
    // planned, and the width --auto's probe measures at: a plan prices any other width from that measurement and may
    // choose a wider graph where the memory takes it (choose_graph_width). The same figure the planner bounds a device
    // at (PlannerPolicy::ubatch_max_device), for a different reason.
    static constexpr int ubatch_auto_max = 8192;
    // The narrowest graph an image allows: 0 without a projector or without a cap on an image's
    // tokens. Some projectors' image tokens attend to each other both ways, and llama.cpp then takes
    // the whole image in one pass of the graph, so an image wider than the graph cannot be decoded.
    // The cap (image_max_tokens) is the most one image takes; neither the default width nor the
    // planner goes under it. A width set by hand is the caller's, and the session says so when an
    // image does not fit it.
    int graph_width_floor() const {
        if (mmproj.empty() || image_max_tokens <= 0) return 0;
        return image_max_tokens < n_ctx ? image_max_tokens : n_ctx;
    }
    // The width this run's graphs are reserved for: n_ubatch when set, otherwise as wide as the
    // context up to ubatch_auto_max (or up to graph_width_floor where an image needs more). The one
    // place that turns 0 into a width: the session opens with it and the planner's probe measures
    // at it.
    int graph_width() const {
        // dt:cfg.graph-width
        int w = n_ubatch > 0 ? n_ubatch : ubatch_auto_max;
        if (n_ubatch <= 0 && w < graph_width_floor()) w = graph_width_floor();
        return w < n_ctx ? w : n_ctx;
    }

    // Context checkpoints, as llama.cpp's server keeps them (--ctx-checkpoints and
    // --checkpoint-min-step): copies of the part of the context's state that
    // cannot be cut at an arbitrary position, so a chat turn whose prompt diverges from the cached
    // one inside a recurrent state or a sliding window rolls back to the newest one before the
    // divergence instead of prefilling the whole conversation again. One is taken at the end of
    // every prompt, and inside a prompt prefilled in pieces every min_step tokens. A memory that can
    // be cut anywhere has no such state, and keeps none. Lossless: a restored state is the state the
    // same tokens computed.
    //
    // Fewer than the server's 32 by default: here every MiB they hold is a MiB the expert cache does
    // not get, and a 35B hybrid model's state is 62.8 MiB. An agent's request diverges at the end of the
    // last prompt nearly always, which the newest checkpoint covers.
    int ctx_checkpoints = 8;
    int checkpoint_min_step = 8192;

    // The K and V caches' element type (llama.cpp's --cache-type-k / --cache-type-v). A quantized
    // cache holds a long context in a half or a quarter of the memory, which on this engine goes to
    // the expert cache, at a cost in output quality: see KvCacheType. A quantized V cache needs flash
    // attention, which llama.cpp turns on where the backend has it; where it has not, a quantized V
    // falls back to F16 rather than failing the run.
    KvCacheType cache_type_k = k_default_kv_cache_type;
    KvCacheType cache_type_v = k_default_kv_cache_type;
    // Wrap the prompt in chat turns, rendered with the chat template the gguf carries (llama.cpp's
    // common_chat_templates_init): the model's own template, not one picked by architecture. A file
    // whose template cannot be read falls back to the raw prompt, with a warning.
    bool chatml = false;

    // Render the chat template with reasoning enabled. Passed to the template as the
    // `enable_thinking` kwarg, so a reasoning model only emits
    // its thinking channel when true. Off suppresses reasoning at the source rather than
    // relying on the display-time parser, which cannot strip a format it does not know.
    // Only meaningful with chatml; the raw-prompt path ignores it. Off by default: on device a
    // reasoning model can spend a whole turn's budget thinking before it answers (#331).
    bool think = false;

    // How hard a reasoning model thinks, passed to the chat template as its `reasoning_effort`
    // variable: a template that reads it renders the level it names, one that does not ignores it.
    // Empty (the default) passes nothing, so the template's own default holds. The engine keeps no
    // list of levels: a level is the template's word. A value that means off (reasoning_effort_off)
    // turns thinking off, any other turns it on (think_with_effort), whatever `think` says.
    std::string reasoning_effort;

    // Most tokens a reasoning span may take before the engine closes it and the model answers
    // (llama.cpp's --reasoning-budget, its reasoning-budget sampler). The span's open and close are
    // the ones the model's chat template declares. -1 (the default): no limit; 0: the span is closed
    // as soon as it opens. A model whose template declares no span is unaffected.
    static constexpr int reasoning_budget_unlimited = -1;
    int reasoning_budget = reasoning_budget_unlimited;

    // Rounds of tool calls bmoe-server's agent runs on one message before it pauses and asks the
    // person whether to go on (#947). The engine never reads it: it lives here so the server's
    // settings and every UI's form get it from the parameter table like any other setting. Asking
    // keeps the run, so going on reuses the context the run built; a scheduled task, with nobody
    // to ask, stops there instead. 0: never asks.
    static constexpr int agent_rounds_never_ask = 0;
    int agent_rounds = 30;

    // Override the number of active MoE experts per token (top-k routing). 0 = use the
    // model's own <arch>.expert_used_count from the gguf. A lower value cuts per-token
    // compute (and, with moe.enabled, flash I/O) proportionally, at a quality cost — it
    // changes the output. Applied at load via a llama.cpp kv_override on the arch-prefixed
    // expert_used_count metadata key; must stay in [1, n_expert]. Independent of streaming.
    int n_expert_used = 0;

    // ── what the first stage (llama.cpp's capacity fitter) decided ─────────────────
    // Layers stored on devices, counted from the top the way llama.cpp fills them, and the
    // per-tensor buffer-type override patterns the fitter wrote. 0 and empty — the defaults — mean
    // everything on the host, which is what the engine did before any planner existed. The
    // patterns are llama.cpp's own regexes over tensor names; the session maps each to the CPU
    // buffer type, since the streamer can only serve experts that live in host memory.
    int n_gpu_layers = 0;
    std::vector<std::string> buft_overrides;
    // How many of those layers each device takes, by name, in the fitter's device order (see
    // Placement::device_split). Empty leaves the split to llama.cpp, which divides by free memory.
    std::vector<std::pair<std::string, int>> device_split;
    // The devices llama.cpp may use, by name, where the planner chose among backends that drive the
    // same card (bmoe/backend_choice.h). Empty leaves the choice to llama.cpp, which keeps the first
    // backend registered for a card.
    std::vector<std::string> device_list;

    // Hand llama.cpp the CPU and nothing else. Set when this plan has decided no weight goes on a
    // device: leaving one registered is not free, because the scheduler gives it every node it can
    // execute - norms, softmax, the weightless ones - purely because it is there, and each of those
    // is a boundary the graph crosses twice. Measured with nothing placed on the device at all:
    // 61 graph splits per token, and a build with the backend compiled in losing to one without it.
    // A device we are not using should not be in the room.
    //
    // So the default decides by what was placed: with a layer on a device, llama.cpp gets every
    // device it finds; with none, the CPU alone. A build that merely carries a GPU backend then runs
    // like one that does not, to the bit. The prefill device is asked for by name and is outside
    // this choice: it joins the graph whatever this says.
    DeviceUse device_use = DeviceUse::Auto;

    SamplingConfig sampling; // greedy by default (temp <= 0); opt-in stochastic decoding
    MoeStreamConfig moe;
    SpecConfig spec;             // self-speculative decoding (MTP head or n-gram lookup); off by default
    PrefillDeviceConfig prefill; // prefill graphs on an accelerator; off by default
    DecideConfig decide;         // decide()'s prefix-state policy; off by default
    KnobTrialConfig trial;       // lossless knobs measured on the first real request; off by default

    // The configuration the session opens instead where this one cannot serve: it could not be opened
    // at all, or it names a device whose answers the load compares with the cores'
    // (trial.answer_device) and the device does not keep the model (its answers differed, could not be
    // compared, or the cores were faster). Empty with a device to compare, that is this same
    // configuration on the cores (held_on_cores). A plan sets it on every move of a whole model onto a
    // device that reads the host's memory, whether or not the load compares answers: such a device can
    // still refuse to allocate the model (a driver's own ceiling below the memory the host has), and
    // the load then serves from the cores instead of failing. A model it would stream, tried whole on
    // such a device, falls back to the streaming plan rather than to the same model held whole on the
    // cores. Not a tunable: one plan in two parts, which no flag spells, so it is not in the parameter
    // table.
    std::shared_ptr<const RunConfig> fallback;

    // Let llama.cpp's and ggml's DEBUG log lines through to stderr. Off, they are dropped: about
    // 1200 lines of graph bookkeeping per model load, which buried the engine's own output. For
    // debugging llama.cpp itself, not the engine. Process-wide, as llama.cpp's log is.
    bool llama_debug_log = false;

    // The upper ends of the ranges a settings form offers. They keep a slider finite and a typo
    // out; validate() does not enforce them, and none is a property of any model or machine.
    static constexpr int tokens_max = 1 << 20; // n_predict, n_ctx and n_ubatch alike
    static constexpr int threads_max = 256;    // n_threads and n_threads_batch
    static constexpr int n_expert_used_max = 256;
    static constexpr int n_gpu_layers_max = 1024;
    static constexpr int ctx_checkpoints_max = 256;
    static constexpr int agent_rounds_max = 1000;

    // The context a client of a server needs, below which a front-end warns before the first
    // request fails rather than after. Measured: opencode's first request, its system prompt and
    // tool schemas alone, is 9911 tokens, so a coding agent is refused with context_full at any
    // context under ~10k before it has done anything. This is the next power of two above that,
    // which leaves room for the first answer and a few steps; a long agent session wants more.
    // Advice, not a limit: validate() accepts any context, and a short one is right for a plain chat
    // on a machine whose expert cache needs the RAM.
    static constexpr int ctx_for_clients = 16384;
};

// `cfg` with no layer on any device and no device in the room: the cores hold the model as `cfg`
// holds it. One definition for the plan, which sets it as a configuration's other part
// (RunConfig::fallback), and for the session, which opens it where a device did not keep the model,
// so the two cannot drift. Not "auto" devices: a caller who asked for every device in the room would
// keep them there with no layer on them, and the scheduler hands such a device whatever nodes it can
// run. A load that timed the device's side of the shared-device decision times the cores' instead.
// A template over the configuration types that carry these fields (RunConfig, SessionConfig).
template <class Config> Config held_on_cores(Config cfg) {
    cfg.n_gpu_layers = 0;
    cfg.device_split.clear();
    cfg.device_list.clear();
    cfg.device_use = DeviceUse::CpuOnly;
    cfg.spec.mtp_head_on_devices = false;
    // A device's expert cache and how it is filled belong to the device placement: the cores compute
    // every expert from the file's mapping.
    cfg.moe.device_cache_mb = 0;
    cfg.moe.device_cache_cpu_share = 0.0f;
    cfg.moe.device_cache_fill_lanes = 0;
    cfg.moe.device_cache_fill_delay_us = 0;
    cfg.moe.device_cache_read_ahead = 0;
    cfg.buft_overrides.clear();
    cfg.trial.answer_device.clear();
    cfg.trial.answer_prompt_per_token = -1.0f; // the check's weighing, with no device left to compare
    if (cfg.trial.shared_device_side == 1) cfg.trial.shared_device_side = 0;
    cfg.moe.expert_host_buffer.clear(); // no device cache left to upload misses into
    cfg.trial.staging_side = -1;
    return cfg;
}

// Validation result: ok plus a human-readable reason when not.
struct ValidationResult {
    bool ok = true;
    std::string error;
    explicit operator bool() const { return ok; }
};

// Check a RunConfig for internal consistency. Enforces, among others: MoE streaming
// requires a model path; cache_mb is 0 or >= cache_min_mb (unless force_cache);
// io_threads in range; n_predict/n_threads positive. Pure function — no I/O.
ValidationResult validate(const RunConfig & cfg);

// A knob that acts only on the expert streamer's own reads, so it means nothing on a run that does not
// stream. One list for validate(), the planner and every front-end: a new one added here is refused,
// declined and dropped alike, where three hand-kept lists had already drifted apart.
struct StreamingOnlyKnob {
    const char * key; // its params-table key
    const char * why; // what validate() adds after "{key} needs {moe-stream}"; may be empty
    bool (*is_set)(const RunConfig &);
    void (*clear)(RunConfig &);
};
const std::vector<StreamingOnlyKnob> & streaming_only_knobs();

// Turns every streaming-only knob off, for a config that does not (or no longer) streams.
void disable_streaming_only(RunConfig & cfg);

// A prompt device that already holds every placed layer is no second device: the layers read the prompt
// where they are. Named for both phases, the one device is the answer's, and the prompt's is cleared, so
// the same choice made twice is the placement it asks for and not two that exclude each other.
void settle_prompt_device(RunConfig & cfg);

// Whether a reasoning-effort value asks for no reasoning at all: "none" (OpenAI's word for it) or
// "off". The only two values the engine reads; every other one is the chat template's to interpret.
bool reasoning_effort_off(const std::string & effort);

// The thinking switch a reasoning-effort value implies over `think`: empty keeps `think`, a value
// that means off turns it off, any other value turns it on. One rule for every front-end, so a
// session default and a request's own field resolve alike.
bool think_with_effort(bool think, const std::string & effort);

// Whether a run lets its GPU backends take a wide graph's matmuls over host-resident weights (llama.cpp's
// op offload: a prompt's expert matmuls computed on the device the layers are on, the weights copied
// over for the pass). The one rule the session loads by and a front-end says where a prompt runs by,
// so the two cannot disagree. Pure. The facts it reads: the expert streamer's config, the layers placed,
// and whether a prefill device takes the prompt.
bool offloads_wide_matmuls(const MoeStreamConfig & moe, int n_gpu_layers, bool prefill_device);
inline bool offloads_wide_matmuls(const RunConfig & cfg) {
    return offloads_wide_matmuls(cfg.moe, cfg.n_gpu_layers, cfg.prefill.enabled());
}

} // namespace bmoe
