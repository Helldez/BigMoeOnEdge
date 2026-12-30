#include "bmoe/config.h"

#include "bmoe/params.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace bmoe {

namespace {

struct PrefixCacheModeName {
    PrefixCacheMode mode;
    const char * name;
};
// The one place the spellings live: both directions read this table.
constexpr PrefixCacheModeName kPrefixCacheModes[] = {
    {PrefixCacheMode::Auto, "auto"},
    {PrefixCacheMode::On, "on"},
    {PrefixCacheMode::Off, "off"},
};

struct DenseWeightsModeName {
    DenseWeightsMode mode;
    const char * name;
};
constexpr DenseWeightsModeName kDenseWeightsModes[] = {
    {DenseWeightsMode::Mmap, "mmap"},
    {DenseWeightsMode::Warmed, "warm"},
    {DenseWeightsMode::Anonymous, "anon"},
    {DenseWeightsMode::Pinned, "pinned"},
};

} // namespace

const char * dense_weights_mode_name(DenseWeightsMode m) {
    for (const auto & e : kDenseWeightsModes)
        if (e.mode == m) return e.name;
    return kDenseWeightsModes[0].name;
}

const char * prefix_cache_mode_name(PrefixCacheMode m) {
    for (const auto & e : kPrefixCacheModes)
        if (e.mode == m) return e.name;
    return kPrefixCacheModes[0].name;
}

bool parse_prefix_cache_mode(const std::string & s, PrefixCacheMode & out) {
    for (const auto & e : kPrefixCacheModes)
        if (s == e.name) {
            out = e.mode;
            return true;
        }
    return false;
}

const char * kv_cache_type_name(KvCacheType t) {
    switch (t) {
    case KvCacheType::F16:
        return "f16";
    case KvCacheType::BF16:
        return "bf16";
    case KvCacheType::F32:
        return "f32";
    case KvCacheType::Q8_0:
        return "q8_0";
    case KvCacheType::Q5_1:
        return "q5_1";
    case KvCacheType::Q5_0:
        return "q5_0";
    case KvCacheType::Q4_1:
        return "q4_1";
    case KvCacheType::Q4_0:
        return "q4_0";
    case KvCacheType::IQ4_NL:
        return "iq4_nl";
    }
    return "f16";
}

bool reasoning_effort_off(const std::string & effort) {
    return effort == "none" || effort == "off";
}

bool think_with_effort(bool think, const std::string & effort) {
    if (effort.empty()) return think;
    return !reasoning_effort_off(effort);
}

const std::vector<StreamingOnlyKnob> & streaming_only_knobs() {
    static const std::vector<StreamingOnlyKnob> knobs = {
        {"overlap", "", [](const RunConfig & c) { return c.moe.overlap; },
         [](RunConfig & c) { c.moe.overlap = false; }},
        {"io-two-wave", "", [](const RunConfig & c) { return c.moe.io_two_wave; },
         [](RunConfig & c) { c.moe.io_two_wave = false; }},
        {"predict-log", "", [](const RunConfig & c) { return c.moe.predict_log; },
         [](RunConfig & c) { c.moe.predict_log = false; }},
        {"predict-prefetch", "", [](const RunConfig & c) { return c.moe.predict_prefetch; },
         [](RunConfig & c) { c.moe.predict_prefetch = false; }},
        {"route-ahead",
         ": it works on the expert choices the streamer reads, and without streaming there is nothing to commit to",
         [](const RunConfig & c) { return c.moe.route_ahead > 0; }, [](RunConfig & c) { c.moe.route_ahead = 0; }},
        {"row-stream", ": the tables it serves are found and fed by the streamer, which does not run without streaming",
         [](const RunConfig & c) { return c.moe.row_stream; }, [](RunConfig & c) { c.moe.row_stream = false; }},
        {"trial-overlap", ": {overlap} is about the streamer's own reads",
         [](const RunConfig & c) { return c.trial.overlap; }, [](RunConfig & c) { c.trial.overlap = false; }},
    };
    return knobs;
}

void disable_streaming_only(RunConfig & cfg) {
    for (const StreamingOnlyKnob & k : streaming_only_knobs())
        k.clear(cfg);
}

void settle_prompt_device(RunConfig & cfg) {
    // dt:cfg.prompt-device
    if (cfg.prefill.enabled() && cfg.n_gpu_layers != 0 && cfg.device_split.size() == 1 &&
        cfg.device_split.front().first == cfg.prefill.device)
        cfg.prefill = PrefillDeviceConfig();
}

namespace {

// ── plain ranges ─────────────────────────────────────────────────────────────────────
// A value against the bounds its row in the parameter table declares, so the table a form is drawn
// from and the check a run passes cannot drift apart. `sides` names the bounds that limit a run: some
// upper bounds are only what a form offers (RunConfig::tokens_max, threads_max and the like), and a
// run may go past them. A check that is not a plain range of one row (an exclusive bound, a limit set
// by another knob) is written out below with the rules that relate knobs.
enum class Sides { Both, Lower, Upper };

struct RangeRule {
    const char * key;
    Sides sides;
    double (*value)(const RunConfig &);
    bool (*applies)(const RunConfig &); // when the knob acts at all; nullptr: always
    std::string note;                   // what the range means, after its bounds
};

bool always(const RunConfig &) {
    return true;
}
bool sampling_on(const RunConfig & c) {
    // With temp <= 0 the engine takes the argmax path and the sampling stages are inert, so a
    // caller that leaves them at any value still describes a valid greedy run.
    return c.sampling.temp > 0.0f;
}
bool streaming(const RunConfig & c) {
    return c.moe.enabled;
}
bool prefill_device(const RunConfig & c) {
    return c.prefill.enabled();
}
bool drafting(const RunConfig & c) {
    return c.spec.enabled();
}
bool drafting_from_weights(const RunConfig & c) {
    return c.spec.uses_driver();
}
bool drafting_ngrams(const RunConfig & c) {
    return c.spec.is_ngram();
}

const std::vector<RangeRule> & range_rules() {
    static const std::vector<RangeRule> rules = {
        {"n-predict", Sides::Lower, [](const RunConfig & c) { return (double) c.n_predict; }, always,
         " (0 is as far as the context goes)"},
        {"reasoning-budget", Sides::Lower, [](const RunConfig & c) { return (double) c.reasoning_budget; }, always,
         ": -1 is no limit, 0 no reasoning, anything else a number of tokens"},
        {"agent-rounds", Sides::Lower, [](const RunConfig & c) { return (double) c.agent_rounds; }, always,
         " (0 never asks)"},
        {"threads", Sides::Lower, [](const RunConfig & c) { return (double) c.n_threads; }, always, ""},
        {"ctx-size", Sides::Lower, [](const RunConfig & c) { return (double) c.n_ctx; }, always, " token"},
        {"ctx-checkpoints", Sides::Lower, [](const RunConfig & c) { return (double) c.ctx_checkpoints; }, always,
         " (0 keeps none)"},
        {"checkpoint-min-step", Sides::Lower, [](const RunConfig & c) { return (double) c.checkpoint_min_step; },
         always, " (0 sets no minimum spacing)"},
        {"ubatch", Sides::Lower, [](const RunConfig & c) { return (double) c.n_ubatch; }, always,
         " (0 makes it as wide as the context, up to " + std::to_string(RunConfig::ubatch_auto_max) + ")"},
        {"n-expert-used", Sides::Lower, [](const RunConfig & c) { return (double) c.n_expert_used; }, always,
         " (0 keeps the model's own)"},
        {"trial-width", Sides::Both, [](const RunConfig & c) { return (double) c.trial.width_side; }, always,
         ": the graph width's side a load measures, -1 for none"},
        {"trial-device-cache", Sides::Both, [](const RunConfig & c) { return (double) c.trial.device_tier; }, always,
         ": the device tier's side a load measures, -1 for none"},
        {"trial-shared-device", Sides::Both, [](const RunConfig & c) { return (double) c.trial.shared_device_side; },
         always, ": the shared-memory device's side a load measures, -1 for none"},
        {"trial-spec", Sides::Both, [](const RunConfig & c) { return (double) c.trial.spec_side; }, always,
         ": the draft's side a load measures, -1 (none), 0 (no draft), 1 (the model's head) or 2 (a draft model)"},
        {"trial-expert-host-buffer", Sides::Both, [](const RunConfig & c) { return (double) c.trial.staging_side; },
         always, ": the experts' copy's side a load measures, -1 for none"},
        // Below -1 is off like -1 itself: only the top is a limit.
        {"trial-answer-mix", Sides::Upper, [](const RunConfig & c) { return (double) c.trial.answer_prompt_per_token; },
         always, ": the prompt tokens a request brings per decoded token"},
        {"trial-window", Sides::Both, [](const RunConfig & c) { return (double) c.trial.window_tokens; }, always, ""},
        {"device-cache-cpu-share", Sides::Both,
         [](const RunConfig & c) { return (double) c.moe.device_cache_cpu_share; }, always,
         ": a share of the device cache's misses"},
        // The penalties act on greedy decoding too, so their ranges hold whatever the temperature.
        {"repeat-penalty", Sides::Both, [](const RunConfig & c) { return (double) c.sampling.repeat_penalty; }, always,
         " (1 is off)"},
        {"presence-penalty", Sides::Both, [](const RunConfig & c) { return (double) c.sampling.presence_penalty; },
         always, " (0 is off)"},
        {"frequency-penalty", Sides::Both, [](const RunConfig & c) { return (double) c.sampling.frequency_penalty; },
         always, " (0 is off)"},
        {"repeat-last-n", Sides::Lower, [](const RunConfig & c) { return (double) c.sampling.penalty_last_n; }, always,
         ": -1 is the whole context, 0 turns the penalties off"},
        {"top-k", Sides::Lower, [](const RunConfig & c) { return (double) c.sampling.top_k; }, sampling_on,
         " (0 turns the stage off)"},
        {"row-stream-mb", Sides::Lower, [](const RunConfig & c) { return (double) c.moe.row_stream_mb; }, always,
         " (0 uses the built-in window)"},
        {"prefill-min-tokens", Sides::Lower, [](const RunConfig & c) { return (double) c.prefill.min_tokens; },
         prefill_device,
         ": a narrower device batch would have the same shape as a CPU decode step, and the engine would run one "
         "in place of the other."},
        {"prefill-loaders", Sides::Both, [](const RunConfig & c) { return (double) c.prefill.load_threads; },
         prefill_device, ""},
        {"prefill-slots", Sides::Both, [](const RunConfig & c) { return (double) c.prefill.slots; }, prefill_device,
         ""},
        {"io-threads", Sides::Both, [](const RunConfig & c) { return (double) c.moe.io_threads; }, streaming, ""},
        {"cache-mb", Sides::Lower, [](const RunConfig & c) { return (double) c.moe.cache_mb; }, streaming,
         " (0 turns the cache off)"},
        {"prefetch", Sides::Both, [](const RunConfig & c) { return (double) c.moe.prefetch_layers; }, streaming, ""},
        {"cache-half-life", Sides::Both, [](const RunConfig & c) { return (double) c.moe.cache_freq_half_life; },
         streaming, ""},
        {"routing-record", Sides::Both, [](const RunConfig & c) { return (double) c.moe.routing_record_tokens; },
         streaming, ""},
        {"cache-floor-mb", Sides::Lower, [](const RunConfig & c) { return (double) c.moe.cache_floor_mb; }, streaming,
         ""},
        {"cache-ceil-mb", Sides::Lower, [](const RunConfig & c) { return (double) c.moe.cache_ceil_mb; }, streaming,
         " (0 sets no ceiling)"},
        {"predict-spec-max", Sides::Both, [](const RunConfig & c) { return (double) c.moe.predict_spec_max; },
         streaming, " (0 keeps predicted experts without reading any early)"},
        {"route-ahead", Sides::Both, [](const RunConfig & c) { return (double) c.moe.route_ahead; }, streaming,
         " (0 is off)"},
        {"drop-cold-experts", Sides::Both, [](const RunConfig & c) { return (double) c.moe.drop_cold_frac; }, streaming,
         " (0 is off). Above 1 it could drop every expert of a layer; 1 is an equal share among the active experts "
         "and the useful maximum."},
        {"expert-substitute", Sides::Both, [](const RunConfig & c) { return (double) c.moe.substitute_lambda; },
         streaming,
         " (0 is off). At 1 an expert in memory outranks every other whatever their scores, the strongest preference "
         "it can express."},
        // The floor is 1 (draft one token, verify two positions): at 0 there is nothing to verify. The
        // ceiling is an evidence boundary, not a physical one (SpecConfig::draft_max).
        {"draft", Sides::Both, [](const RunConfig & c) { return (double) c.spec.draft_max; }, drafting, ""},
        // A probability. 1 drafts only what the head is certain of, extreme but legitimate; above it
        // nothing would ever be drafted.
        {"mtp-p-min", Sides::Both, [](const RunConfig & c) { return (double) c.spec.draft_p_min; },
         drafting_from_weights, ""},
        {"ngram-max-match", Sides::Both, [](const RunConfig & c) { return (double) c.spec.ngram_max_match; },
         drafting_ngrams, ""},
    };
    return rules;
}

std::string bound_text(const ParamDesc & d, double v) {
    if (d.type == ParamType::Int) return std::to_string((long long) v);
    char b[32];
    std::snprintf(b, sizeof(b), "%.15g", v);
    return b;
}

// Written as negated inclusive comparisons, so NaN (false against every bound) is refused too.
std::string range_error(const RangeRule & rule, const ParamDesc & d, double v) {
    const std::string key = std::string("{") + rule.key + "}";
    const bool lower = rule.sides != Sides::Upper, upper = rule.sides != Sides::Lower;
    if (lower && !(v >= d.min)) {
        if (upper) return key + " must be between " + bound_text(d, d.min) + " and " + bound_text(d, d.max) + rule.note;
        if (d.min == 0.0) return key + " cannot be negative" + rule.note;
        return key + " must be at least " + bound_text(d, d.min) + rule.note;
    }
    if (upper && !(v <= d.max)) {
        if (lower) return key + " must be between " + bound_text(d, d.min) + " and " + bound_text(d, d.max) + rule.note;
        return key + " must be at most " + bound_text(d, d.max) + rule.note;
    }
    return "";
}

std::string validate_ranges(const RunConfig & cfg) {
    for (const RangeRule & rule : range_rules()) {
        // Looked up before the rule's condition, so a renamed row fails every validation, not only a
        // configuration that happens to use the knob.
        const ParamDesc * d = find_param(rule.key);
        if (!d || !(rule.sides == Sides::Lower ? d->bounded || d->bounded_below : d->bounded))
            return std::string("{") + rule.key + "} has no range in the parameter table";
        if (rule.applies && !rule.applies(cfg)) continue;
        std::string err = range_error(rule, *d, rule.value(cfg));
        if (!err.empty()) return err;
    }
    return "";
}

// ── rules that relate knobs ──────────────────────────────────────────────────────────
// Each returns the first refusal, or empty. validate() runs them in turn.

std::string validate_run(const RunConfig & cfg) {
    // 0 means "as wide as the context", up to RunConfig::ubatch_auto_max; anything larger than the
    // context would be reserved for a batch that can never arrive, which is the opposite of what this
    // knob is for.
    if (cfg.n_ubatch > cfg.n_ctx)
        return "{ubatch} (" + std::to_string(cfg.n_ubatch) + ") is wider than {ctx-size} (" +
               std::to_string(cfg.n_ctx) +
               "): memory would be reserved for a batch that can never arrive. Lower it, or use 0 for as wide as "
               "the context.";
    if (!cfg.device_split.empty()) {
        long placed = 0;
        for (const auto & d : cfg.device_split)
            placed += d.second;
        if (placed != cfg.n_gpu_layers)
            return "{device-split} places " + std::to_string(placed) + " layers but {gpu-layers} is " +
                   std::to_string(cfg.n_gpu_layers) + ": the two describe one placement and must agree.";
    }
    return "";
}

// The load trials: each times one side of one choice, so two at once would time neither.
std::string validate_trial(const RunConfig & cfg) {
    const KnobTrialConfig & t = cfg.trial;
    if (t.width_side >= 0 && t.width_narrow < 1)
        return "{trial-width} compares a narrower graph: it needs {trial-width-narrow}";
    if (t.width_side >= 0 && t.device_tier >= 0)
        return "{trial-width} and {trial-device-cache} each time a load's decode: one at a time";
    if (t.shared_device_side >= 0 && (t.device_tier >= 0 || t.width_side >= 0))
        return "{trial-shared-device} and {trial-device-cache} or {trial-width} each time a load's decode: one at a "
               "time";
    if (t.spec_side >= 0 && (t.device_tier >= 0 || t.width_side >= 0 || t.shared_device_side >= 0))
        return "{trial-spec} and {trial-device-cache}, {trial-width} or {trial-shared-device} each time a load's "
               "decode: one at a time";
    if (t.spec_side == KnobTrialConfig::spec_side_head && !cfg.spec.is_mtp())
        return "{trial-spec} 1 times the decode with the model's head drafting: it needs {spec=mtp}";
    if (t.spec_side == KnobTrialConfig::spec_side_drafter && !cfg.spec.is_drafter())
        return "{trial-spec} 2 times the decode with a draft model drafting: it needs {spec=drafter}";
    if (t.spec_side == 0 && cfg.spec.enabled())
        return "{trial-spec} 0 times the decode without a draft: it needs {spec} off";
    if (t.shared_device_side == 1 && cfg.n_gpu_layers == 0)
        return "{trial-shared-device} 1 times the model on a device: it needs {gpu-layers} above 0";
    if (t.staging_side >= 0 &&
        (t.device_tier >= 0 || t.width_side >= 0 || t.shared_device_side >= 0 || t.spec_side >= 0))
        return "{trial-expert-host-buffer} and {trial-device-cache}, {trial-width}, {trial-shared-device} or "
               "{trial-spec} each time a load's decode: one at a time";
    if (t.staging_side >= 0 && cfg.moe.device_cache_mb <= 0)
        return "{trial-expert-host-buffer} times where the device expert cache's misses upload from: it needs "
               "{device-cache-mb}";
    if (t.staging_side >= 0 && t.staging_side != (cfg.moe.expert_host_buffer.empty() ? 0 : 1))
        return "{trial-expert-host-buffer} names the side this load serves: 1 with {expert-host-buffer}, 0 without";

    return "";
}

// The knob trial: each candidate is a knob value this run could equally have started with.
std::string validate_knob_trial(const RunConfig & cfg) {
    const KnobTrialConfig & t = cfg.trial;
    if ((int) t.threads.size() > KnobTrialConfig::threads_max_candidates)
        return "{trial-threads} takes at most " + std::to_string(KnobTrialConfig::threads_max_candidates) +
               " counts: every one costs part of the first answer's time";
    for (size_t i = 0; i < t.threads.size(); ++i) {
        const int n = t.threads[i];
        if (n <= 0 || n > RunConfig::threads_max)
            return "{trial-threads}: " + std::to_string(n) + " is not a thread count";
        if (n == cfg.n_threads)
            return "{trial-threads}: " + std::to_string(n) + " is already {threads} and measures nothing";
        for (size_t j = 0; j < i; ++j)
            if (t.threads[j] == n) return "{trial-threads}: " + std::to_string(n) + " is listed twice";
    }
    if (t.overlap) {
        if (cfg.moe.io_two_wave)
            return "{trial-overlap} does not combine with {io-two-wave}, which needs {overlap} on throughout";
        if (cfg.moe.prefetch_sync)
            return "{trial-overlap} does not combine with {prefetch-sync}, a test mode that reads one step at a time";
        if (cfg.n_gpu_layers != 0)
            return "{trial-overlap} needs {gpu-layers} at 0: with a layer on a device, {overlap} changes how the "
                   "model is placed, which is fixed when it loads";
    }
    return "";
}

// The answer check compares a model held whole in memory on a device with the same file on the cores,
// and reopens on the cores where they differ: there has to be a device placement to compare, and
// nothing in the load that only a device placement can carry.
std::string validate_answer_check(const RunConfig & cfg) {
    if (cfg.trial.answer_prompt_per_token >= 0.0f && cfg.trial.answer_device.empty())
        return "{trial-answer-mix} weighs the two sides {trial-device-answer} decodes: it needs a device named there";
    if (cfg.trial.answer_device.empty()) return "";
    if (cfg.n_gpu_layers == 0)
        return "{trial-device-answer} compares the model on a device with the cores: it needs {gpu-layers} above 0";
    if (cfg.moe.enabled)
        return "{trial-device-answer} compares a model held in memory: it does not combine with {moe-stream}";
    // A device cache is compared as the device computes with it: every layer there and its experts from
    // the cache (the check runs once the cache is armed). The staged host copy and the prefill device
    // change what the cores' instance would be compared against.
    if (!cfg.moe.expert_host_buffer.empty() || cfg.prefill.enabled())
        return "{trial-device-answer} reopens the model on the cores where the device's answers differ: it does not "
               "combine with {expert-host-buffer} or {prefill-device}";
    return "";
}

std::string validate_device_cache(const RunConfig & cfg) {
    const MoeStreamConfig & m = cfg.moe;
    if (!m.expert_host_buffer.empty() && (m.device_cache_mb <= 0 || m.enabled))
        return "{expert-host-buffer} is where a device cache uploads resident experts from: it needs "
               "{device-cache-mb} and {moe-stream} off";
    if (m.device_cache_cpu_share > 0.0f && m.device_cache_mb <= 0)
        return "{device-cache-cpu-share} splits the misses of a device expert cache: it needs {device-cache-mb}";
    if (m.device_cache_lend && m.device_cache_cpu_share > 0.0f)
        return "{device-cache-lend} lends the cache's memory to a prompt, which writes over the zero slots "
               "{device-cache-cpu-share} needs: set one of them";
    // The host half reads the experts' host copy as the layer runs; over streamed experts that copy is
    // the streamer's slots, and no gate covers the pair yet (tests/moe_gates.cpp, G25d is resident).
    if (m.device_cache_cpu_share > 0.0f && m.enabled)
        return "{device-cache-cpu-share} computes misses from the experts' resident copy: it needs {moe-stream} off";
    return "";
}

std::string validate_sampling(const RunConfig & cfg) {
    // Above 0, not from it: the row's 0 is a form's end, and a mass of 0 keeps no token. Enforced only
    // when sampling is on, like every sampling stage (sampling_on).
    if (sampling_on(cfg) && !(cfg.sampling.top_p > 0.0f && cfg.sampling.top_p <= SamplingConfig::top_p_max))
        return "{top-p} must be above 0 and at most 1";
    return "";
}

std::string validate_spec(const RunConfig & cfg) {
    const SpecConfig & s = cfg.spec;
    if (!s.mtp_head.empty() && !s.is_mtp()) return "{mtp-head} is the head MTP drafts use: it needs {spec=mtp}";
    if (!s.drafter_file.empty() && !s.is_drafter())
        return "{drafter-file} is the draft model {spec=drafter} drafts with: it needs {spec=drafter}";
    if (s.is_drafter() && s.drafter_file.empty())
        return "{spec=drafter} needs the draft model's file in {drafter-file}: a drafter is trained for one model "
               "and comes in a file of its own.";
    if (s.drafter_on_devices && !s.is_drafter())
        return "{drafter-on-devices} places the draft model of {spec=drafter}: it needs {spec=drafter}";
    if (!s.draft_device.empty() && !s.draft_file_on_devices())
        return "{draft-device} names the device a draft file is loaded on: it needs {drafter-on-devices} or "
               "{mtp-head-on-devices}";
    // Speculation runs under any {temp} and penalty: a draft is checked against the token the
    // unspeculated run would emit at that position, the argmax greedily, otherwise a draw from the same
    // chain, drawn once per emitted token (Session's accept()), so the distribution is the caller's
    // either way.
    //
    // A source-specific knob accepted against the other source would silently do nothing, which is
    // exactly the class of "the flag was ignored" bug this validation exists to prevent.
    if (s.is_ngram() && s.draft_p_min != 0.0f)
        return "{mtp-p-min} is for drafts made by weights (the head's or the drafter's own confidence in its "
               "proposal) and means nothing to n-gram drafts, which have no probabilities: their confidence gate "
               "is {ngram-min-match}.";
    if (s.is_ngram() && (s.ngram_min_match < 1 || s.ngram_min_match > s.ngram_max_match))
        return "{ngram-min-match} must be between 1 and {ngram-max-match} (" + std::to_string(s.ngram_max_match) +
               "): a floor above the longest run considered would never draft anything.";
    // The verify pass is 1 + draft_max positions and its whole point is that they are computed
    // TOGETHER. A narrower graph splits it back into single-token passes, which spends the draft and
    // keeps none of the amortisation. Rejected rather than silently degraded: nothing in the output
    // would show that it happened. 0 means "as wide as the context" and is always wide enough.
    if (s.enabled() && cfg.n_ubatch > 0 && cfg.n_ubatch < s.draft_max + 1)
        return "{ubatch} (" + std::to_string(cfg.n_ubatch) + ") is narrower than one verify batch (" +
               std::to_string(s.draft_max + 1) +
               " tokens): it would be split back into single-token passes and drafting would cost time for "
               "nothing. Raise {ubatch} or lower {draft}.";
    return "";
}

std::string validate_prefill_device(const RunConfig & cfg) {
    if (!cfg.prefill.enabled()) return "";
    const PrefillDeviceConfig & p = cfg.prefill;
    // The prefill device loads as the model's only device, with no layer on it; placed layers would all
    // land on that one device instead of where they were placed.
    if (cfg.n_gpu_layers != 0)
        return "{prefill-device} does not combine with {gpu-layers} (" + std::to_string(cfg.n_gpu_layers) +
               "): the prefill device loads as the model's only device. Set one of them to off.";
    if (p.min_tokens > cfg.n_ctx)
        return "{prefill-min-tokens} (" + std::to_string(p.min_tokens) + ") is larger than {ctx-size} (" +
               std::to_string(cfg.n_ctx) + "): no prefill could ever reach the device.";
    // A prompt is fed in ubatch-wide pieces (the session prefills in n_ctx-wide batches, so the ubatch
    // is the width whenever it is set), and a piece narrower than min_tokens stays on the CPU: without
    // this the only sign would be prefill_dev_tokens=0.
    if (cfg.n_ubatch > 0 && cfg.n_ubatch < p.min_tokens)
        return "{ubatch} (" + std::to_string(cfg.n_ubatch) + ") is narrower than {prefill-min-tokens} (" +
               std::to_string(p.min_tokens) + "): no prefill could ever reach the device.";
    // The row policy serves dense tables from the eval callback at each gather, and a device graph
    // bypasses the host streaming path in that callback entirely.
    if (cfg.moe.row_stream)
        return "{prefill-device} does not combine with {row-stream}: the tables it serves are gathered on the "
               "host, inside a batch that would run on the device";
    // A verify batch is a host graph a few positions wide. llama.cpp reuses a graph of the same shape
    // without scheduling it again, so it must never be as wide as a graph the device runs: narrower
    // than the narrowest piece the device is handed, it can only reuse host graphs.
    if (cfg.spec.enabled() && cfg.spec.draft_max + 1 >= p.min_tokens)
        return "{draft} (" + std::to_string(cfg.spec.draft_max) + ") verifies " +
               std::to_string(cfg.spec.draft_max + 1) + " tokens at once, as wide as {prefill-min-tokens} (" +
               std::to_string(p.min_tokens) +
               "): a verify step would be mistaken for a device batch. Lower {draft}, or raise "
               "{prefill-min-tokens}.";
    // Above 0, not from it: 0 would read every layer whole (PrefillDeviceConfig::routed_full_frac_min).
    if (!(p.routed_full_frac > PrefillDeviceConfig::routed_full_frac_min &&
          p.routed_full_frac <= PrefillDeviceConfig::routed_full_frac_max))
        return "{prefill-routed-full} must be above 0 and at most 1";
    // llama.cpp saves and restores a sequence through views of the KV cache it made once, over the
    // buffer the state was allocated in; the move rebinds the cache tensors, not those views, so a
    // saved or restored state would be read from and written to memory the model no longer uses.
    if (cfg.decide.enabled && cfg.decide.prefix_cache == PrefixCacheMode::On)
        return "{decide-prefix-cache=on} does not combine with {prefill-device}: the kept state would be saved "
               "from where the model state was before it moved. Use auto (off with a device) or off.";
    return "";
}

// The decide probe reads graph nodes from the eval callback, which only streaming or a prefill device
// installs; without either it would write empty lines.
std::string validate_decide(const RunConfig & cfg) {
    if (cfg.decide.probe_path.empty()) return "";
    if (!cfg.decide.enabled) return "{decide-probe} needs {decide}";
    if (!cfg.moe.enabled && !cfg.prefill.enabled())
        return "{decide-probe} needs {moe-stream} or {prefill-device}: it reads the model's steps through them";
    return "";
}

std::string validate_moe(const RunConfig & cfg) {
    // Each of these acts on the streamer's own reads (overlap gates them, the probe and route-ahead ride
    // on the routing nodes it isolates, the row policy is found during its capture decode): without
    // streaming there is nothing for them to act on. The hook-availability check is deferred to run():
    // validate() stays pure (no native).
    if (!cfg.moe.enabled) {
        for (const StreamingOnlyKnob & k : streaming_only_knobs())
            if (k.is_set(cfg)) return std::string("{") + k.key + "} needs {moe-stream}" + k.why;
        return "";
    }
    const MoeStreamConfig & m = cfg.moe;
    if (m.cache_mb > 0 && m.cache_mb < MoeStreamConfig::cache_min_mb && !m.force_cache)
        return "{cache-mb} at " + std::to_string(m.cache_mb) + " MiB is below " +
               std::to_string(MoeStreamConfig::cache_min_mb) +
               " MiB: a cache smaller than one token's experts thrashes and is slower than no cache. Use 0 to turn "
               "the cache off, at least " +
               std::to_string(MoeStreamConfig::cache_min_mb) + " MiB, or {force-cache} to keep it.";
    if (m.cache_auto && m.cache_mb > 0)
        return "{cache-mb} is either auto or a fixed size, not both: choose {cache-mb=auto} or a size in MiB.";
    // "The LRU cache is on" means a fixed budget OR auto-sizing (which sizes a real LRU cache).
    const bool cache_on = m.cache_mb > 0 || m.cache_auto;
    if (m.prefetch_layers > 0 && !cache_on)
        return "{prefetch} needs the expert cache ({cache-mb} above 0 or auto): early reads land in the cache, which "
               "does not exist with it off.";
    if (m.predict_prefetch && !cache_on)
        return "{predict-prefetch} needs the expert cache ({cache-mb} above 0 or auto): early reads land in the "
               "cache, which does not exist with it off.";
    if (m.io_two_wave && !m.overlap)
        return "{io-two-wave} needs {overlap}: without it the reads are waited for all at once, and there is no idle "
               "reader to start early.";
    if (m.io_two_wave && !cache_on)
        return "{io-two-wave} needs the expert cache ({cache-mb} above 0 or auto): the second wave moves work the "
               "cache does, which there is none of with it off.";
    if (m.predict_prefetch && m.prefetch_layers > 0)
        return "{predict-prefetch} and {prefetch} do not combine: they are two predictors for the same early reads, "
               "and running both reads twice for the same future. Choose one.";
    if (m.route_ahead > 0 && (m.predict_log || m.predict_prefetch || m.prefetch_layers > 0))
        return "{route-ahead} does not combine with {predict-log}, {predict-prefetch} or {prefetch}: the probe would "
               "grade a prediction against choices made from that same prediction, and an early read would bet on a "
               "future {route-ahead} has already fixed.";
    // With a draft source on, a verify decode is several positions wide and route-ahead declines every
    // one of them, while its prediction and early reads still run, now as ordinary speculation that can
    // miss. Cost with no commitment is worse than either feature alone, so the pair is refused rather
    // than silently charged for; see docs/route-ahead.md.
    if (m.route_ahead > 0 && cfg.spec.enabled())
        return "{route-ahead} does not combine with {spec}: a verify step is several tokens wide, so {route-ahead} "
               "declines to commit on every one of them while still paying for its prediction and its early reads. "
               "Turn one of them off.";
    if (m.drop_cold_frac > 0.0f && !cache_on)
        return "{drop-cold-experts} needs the expert cache ({cache-mb} above 0 or auto): with the cache off every "
               "expert is a miss, so it would drop experts regardless of the cache, which is what {n-expert-used} "
               "already does.";
    if (m.substitute_lambda > 0.0f && !cache_on)
        return "{expert-substitute} needs the expert cache ({cache-mb} above 0 or auto): with the cache off no expert "
               "is kept in memory, so there is nothing to prefer.";
    return "";
}

} // namespace

ValidationResult validate(const RunConfig & cfg) {
    ValidationResult r;
    auto fail = [&](std::string msg) {
        r.ok = false;
        r.error = std::move(msg);
        return r;
    };
    // The other part of the plan is a configuration like any, and the one the session may end on: it
    // is the same model, it names no part of its own, and it holds up by itself.
    // dt:cfg.validate
    if (cfg.fallback) {
        if (cfg.n_gpu_layers == 0 || cfg.device_split.empty())
            return fail("a fallback configuration is what a load opens where the model cannot serve from the device "
                        "it was placed on: it needs layers placed on a named device ({gpu-layers}, {device-split})");
        if (cfg.fallback->fallback) return fail("a fallback configuration has no fallback of its own");
        if (cfg.fallback->model_path != cfg.model_path) return fail("a fallback configuration is the same model's");
        const ValidationResult other = validate(*cfg.fallback);
        if (!other.ok) return fail("the fallback configuration is not valid: " + other.error);
    }
    if (cfg.model_path.empty()) return fail("{model} is required: choose the model file to load");
    for (std::string (*check)(const RunConfig &) :
         {validate_ranges, validate_run, validate_trial, validate_answer_check, validate_device_cache,
          validate_sampling, validate_spec, validate_prefill_device, validate_decide, validate_moe,
          validate_knob_trial}) {
        std::string err = check(cfg);
        if (!err.empty()) return fail(std::move(err));
    }
    return r;
}

bool offloads_wide_matmuls(const MoeStreamConfig & moe, int n_gpu_layers, bool prefill_device) {
    // Placement is decided by moving weights: a prefill device takes the layers for the prompt itself.
    // dt:cfg.wide-matmuls
    if (prefill_device) return false;
    // Under overlap a streamed expert is waited for inside the CPU's expert matmul, as it is read.
    // With layers on a device, a wide graph's host-weight matmuls are offered to that device, which
    // copies the expert tensor before the reads land: a Metal run with 12 layers placed and a
    // 548-token prompt printed blank lines where the serial run printed the resident text. Serial
    // streaming has every routed expert in place before the matmul's split starts, so only overlap
    // gives the offload up; the decode's one-token graphs are never offloaded either way.
    if (moe.enabled && moe.overlap && n_gpu_layers != 0) return false;
    // With no layer placed at all, a device is registered only because the caller asked for every
    // one (`devices=all`); the streamer still rebinds the expert tensors at compute time, on the
    // CPU, and a backend that takes those ops copies whatever the tensors pointed at before.
    // Measured on a phone with its GPU backends registered and nothing placed: a 15-token prompt
    // that answers in 22 s on the CPU alone had not produced a token after eight minutes.
    if (moe.enabled && n_gpu_layers == 0) return false;
    return true;
}

} // namespace bmoe
