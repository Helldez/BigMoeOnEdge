#include "bmoe/params.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

namespace bmoe {

namespace {

// ── value codecs ────────────────────────────────────────────────────────────────────
// Strict on purpose: the whole string must be the number. A form that sends "4x" must get an error
// back, not a silently truncated 4 — or, worse, the 0 that atoi() makes of "abc".

bool parse_int(const std::string & s, long long lo, long long hi, long long & out, std::string & err) {
    if (s.empty()) {
        err = "expects an integer, got an empty value";
        return false;
    }
    errno = 0;
    char * end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') {
        err = "expects an integer, got '" + s + "'";
        return false;
    }
    if (v < lo || v > hi) {
        err = "value " + s + " does not fit the field";
        return false;
    }
    out = v;
    return true;
}

bool parse_float(const std::string & s, float & out, std::string & err) {
    if (s.empty()) {
        err = "expects a number, got an empty value";
        return false;
    }
    errno = 0;
    char * end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (errno != 0 || end == s.c_str() || *end != '\0' || std::isnan(v)) {
        err = "expects a number, got '" + s + "'";
        return false;
    }
    out = (float) v;
    return true;
}

bool parse_bool(const std::string & s, bool & out, std::string & err) {
    if (s == "true" || s == "1" || s == "on") {
        out = true;
        return true;
    }
    if (s == "false" || s == "0" || s == "off") {
        out = false;
        return true;
    }
    err = "expects true|false, got '" + s + "'";
    return false;
}

// Shortest decimal that reads back as the same float, so get() -> set() is exact and a default of
// 0.95 renders as "0.95", not "0.949999988".
std::string format_float(float v) {
    char buf[32];
    for (int prec = 1; prec <= 9; ++prec) {
        std::snprintf(buf, sizeof(buf), "%.*g", prec, (double) v);
        if (std::strtof(buf, nullptr) == v) break;
    }
    return buf;
}

// Accessors: one lambda naming the field, from which both directions are built.
template <typename T> using Field = T & (*) (RunConfig &);

template <typename T> T & at(Field<T> f, const RunConfig & c) {
    return f(const_cast<RunConfig &>(c)); // read-only use: get() never writes through it
}

void bind_int(ParamDesc & d, Field<int> f) {
    d.get = [f](const RunConfig & c) { return std::to_string(at(f, c)); };
    d.set = [f](RunConfig & c, const std::string & s, std::string & err) {
        long long v = 0;
        if (!parse_int(s, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), v, err)) return false;
        f(c) = (int) v;
        return true;
    };
}

void bind_float(ParamDesc & d, Field<float> f) {
    d.get = [f](const RunConfig & c) { return format_float(at(f, c)); };
    d.set = [f](RunConfig & c, const std::string & s, std::string & err) {
        float v = 0.0f;
        if (!parse_float(s, v, err)) return false;
        f(c) = v;
        return true;
    };
}

void bind_bool(ParamDesc & d, Field<bool> f) {
    d.get = [f](const RunConfig & c) { return std::string(at(f, c) ? "true" : "false"); };
    d.set = [f](RunConfig & c, const std::string & s, std::string & err) {
        bool v = false;
        if (!parse_bool(s, v, err)) return false;
        f(c) = v;
        return true;
    };
}

void bind_string(ParamDesc & d, Field<std::string> f) {
    d.get = [f](const RunConfig & c) { return at(f, c); };
    d.set = [f](RunConfig & c, const std::string & s, std::string &) {
        f(c) = s;
        return true;
    };
}

// An enum field shown as its choices' values. `values` is in the enum's declaration order. `aliases`
// are former spellings: still parsed, so a saved setting or a script keeps working, but never listed
// or written back.
template <typename E>
void bind_choice(ParamDesc & d,
                 Field<E> f,
                 std::vector<std::pair<E, ParamChoice>> values,
                 std::vector<std::pair<std::string, E>> aliases = {}) {
    for (const auto & v : values)
        d.choices.push_back(v.second);
    d.get = [f, values](const RunConfig & c) {
        for (const auto & v : values)
            if (v.first == at(f, c)) return v.second.value;
        return std::string();
    };
    d.set = [f, values, aliases](RunConfig & c, const std::string & s, std::string & err) {
        for (const auto & v : values)
            if (v.second.value == s) {
                f(c) = v.first;
                return true;
            }
        for (const auto & a : aliases)
            if (a.first == s) {
                f(c) = a.second;
                return true;
            }
        std::string all;
        for (const auto & v : values)
            all += (all.empty() ? "" : "|") + v.second.value;
        err = "expects " + all + ", got '" + s + "'";
        return false;
    };
}

ParamDesc row(const char * key, const char * label, ParamGroup group, ParamLevel level, std::string help) {
    ParamDesc d;
    d.key = key;
    d.label = label;
    d.group = group;
    d.level = level;
    d.form = level == ParamLevel::Basic || (level == ParamLevel::Advanced && param_group_shapes_answer(group));
    d.help = std::move(help);
    d.flag = std::string("--") + key;
    return d;
}

// The trial rows time a choice for the plan, which arms them: said once here, not on every row.
std::string trial_help(const std::string & what) {
    return what + " Set by the plan. Output unchanged.";
}

ParamDesc & bounds(ParamDesc & d, double lo, double hi, const char * unit = "") {
    d.bounded = true;
    d.min = lo;
    d.max = hi;
    d.unit = unit;
    return d;
}

// A lower limit only: the upper one is the type's, which a form must not present as a range.
ParamDesc & at_least(ParamDesc & d, double lo, const char * unit = "") {
    d.bounded_below = true;
    d.min = lo;
    d.unit = unit;
    return d;
}

ParamDesc & typical(ParamDesc & d, double lo, double hi) {
    d.has_typical = true;
    d.typical_min = lo;
    d.typical_max = hi;
    return d;
}

ParamDesc & special(ParamDesc & d, std::string value, std::string label) {
    d.specials.push_back({std::move(value), std::move(label)});
    return d;
}

// What a form shows as the usual range of a row. Guidance, not limits: every default sits inside
// (or is one of the row's special values, which the tests check), and where a value was measured
// the range brackets it - read lanes (2 saturate a phone's flash, 4 a PC's), the batch width (512
// to 2048, what the planner picks), route-ahead (2 layers, all speculated experts useful). Rows
// whose right value depends on the model or the machine (the top of the cache ceiling, layers on
// a device, active experts) have none: the plan is their guide.
namespace usual {
constexpr int n_predict_lo = 128, n_predict_hi = 2048;
constexpr int ctx_lo = 2048, ctx_hi = 32768;
constexpr int threads_lo = 4, threads_hi = 8;
constexpr int threads_batch_lo = 4, threads_batch_hi = 16;
constexpr double temp_lo = 0.6, temp_hi = 1.0;
constexpr int top_k_lo = 20, top_k_hi = 100;
constexpr double top_p_lo = 0.8, top_p_hi = 0.95;
constexpr int io_threads_lo = 2, io_threads_hi = 8;
constexpr int cache_hi_mb = 8192;
constexpr int cache_floor_lo_mb = 1024, cache_floor_hi_mb = 3072;
constexpr int ubatch_lo = 512, ubatch_hi = 2048;
constexpr int ctx_checkpoints_lo = 4, ctx_checkpoints_hi = 32;
constexpr int checkpoint_step_lo = 2048, checkpoint_step_hi = 8192;
constexpr int row_stream_lo_mb = 32, row_stream_hi_mb = 256;
constexpr int prefill_min_tokens_hi = 128;
constexpr int prefill_loaders_lo = 4, prefill_loaders_hi = 8;
constexpr double routed_full_lo = 0.7, routed_full_hi = 0.9;
constexpr int prefetch_lo = 1, prefetch_hi = 2;
constexpr int predict_spec_lo = 1, predict_spec_hi = 4;
constexpr int draft_lo = 2, draft_hi = 4;
constexpr int ngram_min_lo = 2, ngram_min_hi = 4;
constexpr int ngram_max_lo = 8, ngram_max_hi = 16;
constexpr int route_ahead_lo = 1, route_ahead_hi = 2;
} // namespace usual

std::vector<ParamDesc> build() {
    using G = ParamGroup;
    using L = ParamLevel;
    std::vector<ParamDesc> t;

    // ── model ────────────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row("model", "Model file", G::Model, L::Basic,
                          "The GGUF file to load. For a model split into several files, the first one.");
        d.type = ParamType::Path;
        d.short_flag = "-m";
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.model_path; });
        d.details = "The Models screen sets this for you.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("mmproj", "Projector file", G::Model, L::Advanced,
                          "The projector file (an mmproj GGUF) that lets the model read images. Empty: text only.");
        d.type = ParamType::Path;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.mmproj; });
        d.details = "A vision model ships it beside its weights, usually with mmproj in its name. The server pairs the "
                    "two when they share a folder, so set it only to choose another.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("image-max-tokens", "Image tokens", G::Model, L::Advanced,
                          "Most tokens one image may take. 0 uses the projector's own limit.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        bind_int(d, [](RunConfig & c) -> int & { return c.image_max_tokens; });
        d.details = "Each image token costs as much as a prompt token, and a photo at the projector's limit can take "
                    "minutes on a phone. A few hundred tokens read a scene or a page.";
        t.push_back(d);
    }

    // ── generation ───────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row("n-predict", "Max tokens", G::Generation, L::Basic, "Most tokens in one answer.");
        d.short_flag = "-n";
        d.value_hint = "N";
        d.scope = ParamScope::Request;
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        typical(d, usual::n_predict_lo, usual::n_predict_hi);
        special(d, "0", "as far as the context goes");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_predict; });
        d.details =
            "0 lets an answer run until the context is full. A limit cuts long answers short, long reasoning included.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("think", "Thinking", G::Generation, L::Basic,
                          "Let a reasoning model think before it answers. Off by default.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--think", "true"}, {"--no-think", "false"}};
        d.scope = ParamScope::Request;
        bind_bool(d, [](RunConfig & c) -> bool & { return c.think; });
        d.details = "On is better on hard questions but slower. Models that do not reason ignore it.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("reasoning-effort", "Reasoning effort", G::Generation, L::Advanced,
                          "How hard a reasoning model thinks, such as low or high. Empty uses the model's default. "
                          "none or off turns thinking off.");
        d.type = ParamType::Text;
        d.value_hint = "LEVEL";
        d.scope = ParamScope::Request;
        bind_string(d, [](RunConfig & c) -> std::string & { return c.reasoning_effort; });
        d.details = "Any level other than none or off turns thinking on. A model whose template has no levels ignores "
                    "it, so use the reasoning budget there.";
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("reasoning-budget", "Reasoning budget", G::Generation, L::Advanced,
                "Most tokens a model may spend reasoning before it must answer. -1 is no limit, 0 no reasoning.");
        d.value_hint = "N";
        d.scope = ParamScope::Request;
        bounds(d, RunConfig::reasoning_budget_unlimited, RunConfig::tokens_max, "tokens");
        special(d, "-1", "no limit");
        special(d, "0", "no reasoning tokens");
        bind_int(d, [](RunConfig & c) -> int & { return c.reasoning_budget; });
        d.details = "A budget makes a thinking model answer sooner, sometimes less carefully. Models without a "
                    "reasoning section ignore it.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("ctx-size", "Context", G::Generation, L::Basic,
                          "How many tokens of the conversation the model keeps in view. A larger context takes RAM "
                          "from the expert cache.");
        d.short_flag = "-c";
        d.value_hint = "N";
        bounds(d, 1, RunConfig::tokens_max, "tokens");
        typical(d, usual::ctx_lo, usual::ctx_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.n_ctx; });
        d.details = "16384 suits chat. Long agent sessions want 32768 or more.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("threads", "Compute threads", G::Devices, L::Basic, "CPU threads that compute the answer.");
        d.short_flag = "-t";
        d.value_hint = "N";
        bounds(d, 1, RunConfig::threads_max, "threads");
        typical(d, usual::threads_lo, usual::threads_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.n_threads; });
        d.details = "The plan measures this machine and picks the count. Lower it to leave cores free for other apps.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("threads-batch", "Prefill threads", G::Devices, L::Advanced,
                          "CPU threads that read a prompt. 0 uses the same count as Compute threads.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::threads_max, "threads");
        typical(d, usual::threads_batch_lo, usual::threads_batch_hi);
        special(d, "0", "same as the compute threads");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_threads_batch; });
        d.details = "Reading a prompt is limited by compute, so more threads help here even when they do not speed up "
                    "the answer.";
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "trial-threads", "Thread counts to measure", G::Devices, L::Experimental,
            trial_help("One or two thread counts, as N or N,M, to time against Compute threads on the first answer."));
        d.type = ParamType::Text;
        d.value_hint = "N[,M]";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (size_t i = 0; i < c.trial.threads.size(); ++i)
                s += (i ? "," : "") + std::to_string(c.trial.threads[i]);
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            std::vector<int> v;
            size_t at = 0;
            while (at < s.size()) {
                const size_t comma = std::min(s.find(',', at), s.size());
                long long n = 0;
                if (!parse_int(s.substr(at, comma - at), 1, RunConfig::threads_max, n, err)) return false;
                v.push_back((int) n);
                at = comma + 1;
                if (comma + 1 == s.size()) {
                    err = "expects N or N,M, got '" + s + "'";
                    return false;
                }
            }
            c.trial.threads = std::move(v);
            return true;
        };
        d.details = "A count replaces Compute threads only if it decodes clearly faster.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-window", "Tokens per measured window", G::Diagnostics, L::Debug,
                          "Tokens in each timed window of a measurement. Small values are for tests.");
        d.value_hint = "N";
        bounds(d, 1, KnobTrialConfig::window_tokens_max, "tokens");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.window_tokens; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("chatml", "Wrap in chat turns", G::Generation, L::Advanced,
                "Wrap the prompt in the model's own chat format. Chat apps always turn it on. Off sends raw text.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--chatml", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.chatml; });
        t.push_back(d);
    }

    // ── sampling ─────────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row(
            "temp", "Temperature", G::Sampling, L::Basic,
            "How random the answer is. 0 always picks the likeliest token. Above 0 samples, after top-k and top-p.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, SamplingConfig::temp_max);
        typical(d, usual::temp_lo, usual::temp_hi);
        special(d, "0", "greedy");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.temp; });
        d.details = "0 gives the same answer every time, and speculative drafts gain most there. 0.6 to 1.0 reads more "
                    "naturally and helps a model stuck repeating itself.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("top-k", "Top-k", G::Sampling, L::Advanced,
                          "When sampling, choose only among this many likeliest tokens. 0 turns it off.");
        d.value_hint = "N";
        bounds(d, 0, SamplingConfig::top_k_max, "candidates");
        typical(d, usual::top_k_lo, usual::top_k_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.sampling.top_k; });
        d.details = "Applies only with Temperature above 0. 40 is common.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("top-p", "Top-p", G::Sampling, L::Advanced,
                          "When sampling, choose only among the likeliest tokens that cover this share of probability. "
                          "1 turns it off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, SamplingConfig::top_p_max);
        typical(d, usual::top_p_lo, usual::top_p_hi);
        special(d, "1", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.top_p; });
        d.details = "Applies only with Temperature above 0. 0.95 is common.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("seed", "Seed", G::Sampling, L::Advanced,
                          "Random seed for sampling. " + std::to_string(SamplingConfig::seed_random) +
                              " draws a new seed each run.");
        // Picks which answer of the same distribution comes out, not how good it is: a value to
        // replay a run with, typed on a command line, not a choice a form asks a person to make.
        d.form = false;
        d.value_hint = "N";
        at_least(d, 0);
        special(d, std::to_string(SamplingConfig::seed_random), "random per run");
        d.get = [](const RunConfig & c) { return std::to_string(c.sampling.seed); };
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            long long v = 0;
            if (!parse_int(s, 0, std::numeric_limits<uint32_t>::max(), v, err)) return false;
            c.sampling.seed = (uint32_t) v;
            return true;
        };
        d.details = "With Temperature above 0, the same seed gives the same answer again.";
        t.push_back(d);
    }
    // The penalties a request may set (RequestSampling), as the defaults for one that sets none. No
    // typical range: the right one is the model's, from its card.
    {
        ParamDesc d =
            row("presence-penalty", "Presence penalty", G::Sampling, L::Advanced,
                "Lowers the score of any token already in the penalty window, however often it appeared. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, -SamplingConfig::penalty_max, SamplingConfig::penalty_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.presence_penalty; });
        d.details = "Some model cards recommend it against repetition. It works at any Temperature, for requests that "
                    "send no penalty of their own.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("frequency-penalty", "Frequency penalty", G::Sampling, L::Advanced,
                          "Lowers a token's score more each time it appeared in the penalty window. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, -SamplingConfig::penalty_max, SamplingConfig::penalty_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.frequency_penalty; });
        d.details = "Like the presence penalty, but it grows with each repeat. It works at any Temperature, for "
                    "requests that send no penalty of their own.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("repeat-penalty", "Repeat penalty", G::Sampling, L::Advanced,
                          "Divides the score of each token in the penalty window by this. 1 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, SamplingConfig::repeat_penalty_min, SamplingConfig::repeat_penalty_max);
        special(d, "1", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.repeat_penalty; });
        d.details = "llama.cpp's older penalty, which some model cards give instead of the presence penalty. It works "
                    "at any Temperature, for requests that send no penalty of their own.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("repeat-last-n", "Penalty window", G::Sampling, L::Advanced,
                          "How many recent tokens, the prompt's included, the penalties look back over.");
        d.value_hint = "N";
        at_least(d, SamplingConfig::penalty_last_n_ctx, "tokens");
        special(d, std::to_string(SamplingConfig::penalty_last_n_ctx), "whole context");
        special(d, "0", "penalties off");
        bind_int(d, [](RunConfig & c) -> int & { return c.sampling.penalty_last_n; });
        d.details = std::to_string(SamplingConfig::penalty_last_n_default) +
                    " is llama.cpp's default. A loop of whole paragraphs needs the whole context, and requests that "
                    "send no window use this one.";
        t.push_back(d);
    }

    // ── streaming ────────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row(
            "moe-stream", "Expert streaming", G::Streaming, L::Basic,
            "Read only the experts each token needs from storage. Off runs plain llama.cpp on mmap, as a baseline.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--moe-stream", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.enabled; });
        d.details = "On, only the experts each token needs are read from storage, and recent ones stay in RAM. Turn it "
                    "off only for a model that fits in RAM with room to spare.";
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("device-cache-mb", "Device expert cache", G::Cache, L::Experimental,
                "Keep experts in a device's own memory, up to this many MiB, and compute them there. 0 is off.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_mb; });
        d.details = "Experimental. Needs the layers on that device and their experts kept on the host.";
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("device-cache-headroom-mb", "Device cache headroom", G::Cache, L::Experimental,
                "MiB a device expert cache leaves free on its device for the backend's own use. Set by the plan.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        special(d, "0", "nothing beyond the accounted buffers");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_headroom_mb; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("expert-host-buffer", "Experts in a device's host memory", G::Cache, L::Experimental,
                          "Keep a copy of the experts in this device's host memory so cache misses upload faster. "
                          "Takes their size in RAM again. Empty is off.");
        d.type = ParamType::Text;
        d.value_hint = "DEVICE";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.moe.expert_host_buffer; });
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "device-cache-cpu-share", "Device cache misses on the CPU", G::Cache, L::Experimental,
            "Share of a full device cache's misses the CPU computes instead of uploading them. 0 uploads every miss.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, MoeStreamConfig::device_cache_cpu_share_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.moe.device_cache_cpu_share; });
        d.details = "Experimental. Below 1 the cache keeps learning which experts are hot.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-fill-lanes", "Device cache fill lanes", G::Cache, L::Experimental,
                          "On shared memory, read device cache misses straight from the model file on this many lanes. "
                          "0 copies them.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::io_threads_max, "lanes");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_fill_lanes; });
        d.details = "Experimental. For a machine whose graphics share the main memory.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-fill-delay-us", "Device cache fill delay", G::Diagnostics, L::Debug,
                          "Tests only. Delays each background cache fill by this many microseconds to expose a read "
                          "before it lands. 0 is off.");
        d.value_hint = "US";
        bounds(d, 0, MoeStreamConfig::device_cache_fill_delay_us_max, "us");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_fill_delay_us; });
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "device-cache-lend", "Device cache lent to prompts", G::Cache, L::Experimental,
            "Lend the device expert cache's memory to long prompts. It empties before each prompt and refills after.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--device-cache-lend", "true"}, {"--no-device-cache-lend", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.device_cache_lend; });
        d.details = "Experimental. Needs a device cache and no misses computed on the CPU.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-warm", "Device cache warmed at load", G::Cache, L::Experimental,
                          "Fill the device expert cache at load with the experts this model used most before. Needs "
                          "the routing record.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--device-cache-warm", "true"}, {"--no-device-cache-warm", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.device_cache_warm; });
        d.details = "Experimental. The plan sets it where a short session would otherwise pay those first uploads.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-read-ahead", "Device cache read-ahead", G::Cache, L::Experimental,
                          "With a device expert cache, fetch this many predicted experts per token for the next layer "
                          "early. 0 is off.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::device_cache_read_ahead_max, "experts");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_read_ahead; });
        d.details = "Experimental. Works only where the host writes the cache in place.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("io-threads", "Read lanes", G::Streaming, L::Advanced,
                          "Parallel reads of experts from storage. 1 reads one at a time.");
        d.value_hint = "N";
        bounds(d, 1, MoeStreamConfig::io_threads_max, "lanes");
        typical(d, usual::io_threads_lo, usual::io_threads_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.io_threads; });
        d.details = "The plan measures the storage and picks the fastest count.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("o-direct", "Direct I/O", G::Streaming, L::Advanced,
                          "Read experts past the system's file cache, so the same bytes are not held twice.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-odirect", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.o_direct; });
        d.details = "The plan checks that it reads correctly on this storage.";
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "overlap", "Overlap I/O", G::Streaming, L::Advanced,
            "Read the next experts while the current ones compute. Same answer. Needs this build's llama.cpp hook.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--overlap", "true"}, {"--no-overlap", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.overlap; });
        d.details = "Often faster. The plan keeps it only where it measures faster, and turns it off where a device "
                    "holds layers without an expert cache.";
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("io-two-wave", "Start reads in two waves", G::Streaming, L::Experimental,
                "Start a layer's first reads before the rest, so reading begins sooner. Needs overlap and the cache.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--io-two-wave", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.io_two_wave; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-overlap", "Measure overlap", G::Streaming, L::Experimental,
                          trial_help("Time the other overlap setting on the first answer and keep the faster. Needs "
                                     "every layer on the host."));
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--trial-overlap", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.trial.overlap; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-device-cache", "Measure the device tier", G::Cache, L::Experimental,
                trial_help("Time decode with (1) or without (0) a device expert cache, to compare loads. -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.device_tier; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-shared-device", "Measure the shared-memory device", G::Memory, L::Experimental,
                trial_help(
                    "On shared memory, time decode on the device (1) or the cores (0), to compare loads. -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.shared_device_side; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-spec", "Measure the draft", G::Speculation, L::Experimental,
                trial_help("Time decode with the MTP head (1), a draft model (2) or no draft (0). -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, KnobTrialConfig::spec_side_drafter, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.spec_side; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-expert-host-buffer", "Measure the experts' copy", G::Cache, L::Experimental,
                trial_help("Time decode with (1) or without (0) the experts' host copy, to compare loads. -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.staging_side; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-device-answer", "Check the device's answers", G::Memory, L::Experimental,
                          "Before serving, compare device NAME's tokens with the cores' and reopen on the cores if "
                          "they differ. Set by the plan.");
        d.type = ParamType::Text;
        d.value_hint = "NAME";
        d.device_choices = DeviceChoices::One;
        d.device_none_label = "No check";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.trial.answer_device; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-answer-mix", "Keep the faster side of the check", G::Memory, L::Experimental,
                          "With the device check, time both sides and serve from the faster. F is prompt tokens per "
                          "answer token. Set by the plan.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, -1.0, KnobTrialConfig::answer_prompt_per_token_max);
        special(d, "-1", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.trial.answer_prompt_per_token; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-width", "Measure the graph width", G::Prefill, L::Experimental,
                trial_help(
                    "Time decode and long prompts at the plan's width (1) or at --trial-width-narrow (0). -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.width_side; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-width-narrow", "Narrow graph width compared", G::Prefill, L::Experimental,
                          "The narrower width, in tokens, that --trial-width compares. Set alone, it only records "
                          "requests. 0 is none. Set by the plan.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        special(d, "0", "none");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.width_narrow; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("release-mmap", "Unmap the file after load", G::Streaming, L::Advanced,
                          "Unmap the model file once nothing reads it after load. Needs dense weights anon or pinned.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--release-mmap", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.release_mmap; });
        d.details = "Turn it on for Windows, where the open mapping slows parallel reads.";
        t.push_back(d);
    }

    // ── cache ────────────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row("cache-mb", "Expert cache", G::Cache, L::Basic,
                          "RAM that keeps experts once read, in MiB. auto sizes it from free RAM at load. 0 is off.");
        d.value_hint = "N|auto";
        d.accepts_auto = true;
        at_least(d, 0, "MiB");
        typical(d, MoeStreamConfig::cache_min_mb, usual::cache_hi_mb);
        special(d, "0", "off");
        d.get = [](const RunConfig & c) {
            return c.moe.cache_auto ? std::string("auto") : std::to_string(c.moe.cache_mb);
        };
        // One value, two fields: a budget and auto-sizing are the two ways to say how big the cache
        // is, so setting either clears the other and the last one given wins.
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            if (s == "auto") {
                c.moe.cache_auto = true;
                c.moe.cache_mb = 0;
                return true;
            }
            long long v = 0;
            if (!parse_int(s, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), v, err)) {
                err = "expects a size in MiB or auto, got '" + s + "'";
                return false;
            }
            c.moe.cache_auto = false;
            c.moe.cache_mb = (int) v;
            return true;
        };
        d.details = "Larger means fewer reads and faster tokens, up to the size of all the experts. Below " +
                    std::to_string(MoeStreamConfig::cache_min_mb) +
                    " MiB it holds less than one token needs and only churns.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-floor-mb", "Cache: RAM to leave", G::Cache, L::Advanced,
                          "With the cache on auto, the RAM in MiB to leave free for the rest of the system.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        typical(d, usual::cache_floor_lo_mb, usual::cache_floor_hi_mb);
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.cache_floor_mb; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-ceil-mb", "Cache: ceiling", G::Cache, L::Advanced,
                          "Most MiB a cache sized by auto or by the plan may take. 0 is no cap.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        special(d, "0", "no cap");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.cache_ceil_mb; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("routing-record", "Routing recorded for planning", G::Cache, L::Advanced,
                          "Record which experts the first N tokens use, so the next --auto plan sizes the cache from "
                          "them. 0 is off.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::routing_record_tokens_max, "tokens");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.routing_record_tokens; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("record-unstreamed", "Record without streaming", G::Cache, L::Advanced,
                          "Record the routing even when not streaming, at a small cost per token until the record is "
                          "full. --auto sets it.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--record-unstreamed", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.record_unstreamed; });
        t.push_back(d);
    }

    // ── memory ───────────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row("dense-weights", "Dense weights", G::Memory, L::Advanced,
                          "How the non-expert weights stay in memory: mmap, warm (read ahead), anon (copied) or pinned "
                          "(locked). ahwb still means pinned.");
        d.type = ParamType::Choice;
        d.value_hint = "mmap|warm|anon|pinned";
        d.switches = {{"--no-warm-dense", "mmap", true}, {"--dense-odirect", "anon", true}};
        using M = DenseWeightsMode;
        bind_choice<M>(d, [](RunConfig & c) -> M & { return c.moe.dense_weights; },
                       {{M::Mmap, {dense_weights_mode_name(M::Mmap), "mapped from the file"}},
                        {M::Warmed, {dense_weights_mode_name(M::Warmed), "mapped and read ahead"}},
                        {M::Anonymous, {dense_weights_mode_name(M::Anonymous), "copied into memory"}},
                        {M::Pinned, {dense_weights_mode_name(M::Pinned), "pinned in memory"}}},
                       {{"ahwb", M::Pinned}});
        d.details = "Warm suits a model that fits in RAM. Copied or pinned avoids re-reading from storage under memory "
                    "pressure, and pinned memory is taken from other apps.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("ubatch", "Batch width", G::Memory, L::Advanced,
                          "Most tokens computed in one pass. 0 is the context size, up to " +
                              std::to_string(RunConfig::ubatch_auto_max) +
                              ". Smaller gives RAM to the expert cache but reads prompts slower.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        typical(d, usual::ubatch_lo, usual::ubatch_hi);
        special(d, "0", "as wide as the context, up to " + std::to_string(RunConfig::ubatch_auto_max));
        bind_int(d, [](RunConfig & c) -> int & { return c.n_ubatch; });
        d.details = "Wider reads long prompts faster but takes memory from the expert cache, and --auto picks it from "
                    "this machine's memory. It does not change how fast the answer is written.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("ctx-checkpoints", "Context checkpoints", G::Memory, L::Advanced,
                          "Saved copies of the model's state, so an edited follow-up restarts near the edit instead of "
                          "from the start. 0 is off.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::ctx_checkpoints_max, "checkpoints");
        typical(d, usual::ctx_checkpoints_lo, usual::ctx_checkpoints_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.ctx_checkpoints; });
        d.details = "Only for models whose state cannot be cut anywhere, such as recurrent or sliding-window ones. "
                    "Each copy takes memory.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("checkpoint-min-step", "Checkpoint spacing", G::Memory, L::Debug,
                          "Fewest tokens between two context checkpoints. The last user message and every prompt's end "
                          "always get one. 0 is no minimum.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        typical(d, usual::checkpoint_step_lo, usual::checkpoint_step_hi);
        special(d, "0", "no minimum");
        bind_int(d, [](RunConfig & c) -> int & { return c.checkpoint_min_step; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("row-stream", "Row-stream tables", G::Memory, L::Advanced,
                          "Read lookup tables such as the token embedding from flash instead of RAM.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--row-stream", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.row_stream; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("row-stream-mb", "Row-stream window", G::Memory, L::Advanced,
                          "RAM in MiB kept for tables read from flash.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        typical(d, usual::row_stream_lo_mb, usual::row_stream_hi_mb);
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.row_stream_mb; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("gpu-layers", "Layers on a device", G::Memory, L::Advanced,
                          "Layers held on a compute device such as a graphics card, counted from the top. 0 keeps them "
                          "all on the host.");
        d.form = true;
        d.value_hint = "N";
        bounds(d, 0, RunConfig::n_gpu_layers_max, "layers");
        special(d, "0", "all on the host");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_gpu_layers; });
        d.details = "Much faster than streaming, since their experts stay on the device. The plan fills the device as "
                    "far as it fits.";
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "dense-mapped", "Tables left mapped", G::Memory, L::Debug,
            "Dense tables left mapped from the file instead of copied, by name, separated by ';'. Set by the plan.");
        d.type = ParamType::Text;
        d.value_hint = "NAMES";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const std::string & n : c.moe.dense_mapped)
                s += (s.empty() ? "" : ";") + n;
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            c.moe.dense_mapped.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(';', a);
                c.moe.dense_mapped.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        d.details = "Tables read only a few rows per token stay mapped, which saves gigabytes.";
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "tensor-overrides", "Tensor placement", G::Memory, L::Debug,
            "Tensors kept on the host, as regex patterns separated by ';'. Set by the plan. Empty keeps none back.");
        d.type = ParamType::Text;
        d.value_hint = "PATTERNS";
        // One string for a list: ';' does not occur in the fitter's patterns, which are plain regexes.
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const std::string & p : c.buft_overrides)
                s += (s.empty() ? "" : ";") + p;
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            c.buft_overrides.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(';', a);
                c.buft_overrides.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-split", "Layers per device", G::Memory, L::Debug,
                          "Layers each device takes, as NAME:LAYERS pairs separated by ','. Set by the plan. Empty "
                          "splits by free memory.");
        d.type = ParamType::Text;
        d.value_hint = "NAME:N,...";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const auto & e : c.device_split)
                s += (s.empty() ? "" : ",") + e.first + ":" + std::to_string(e.second);
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            c.device_split.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(',', a);
                const std::string item = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
                const size_t colon = item.rfind(':');
                char * end = nullptr;
                const long n = colon == std::string::npos ? -1 : std::strtol(item.c_str() + colon + 1, &end, 10);
                if (colon == 0 || n < 1 || n > RunConfig::n_gpu_layers_max || !end || *end) {
                    err = "expected NAME:LAYERS with LAYERS in [1, " + std::to_string(RunConfig::n_gpu_layers_max) +
                          "], got '" + item + "'";
                    return false;
                }
                c.device_split.emplace_back(item.substr(0, colon), (int) n);
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-list", "Device backends", G::Devices, L::Advanced,
                          "Devices llama.cpp may use, by name (',' between names on the command line). Empty: every "
                          "device it finds.");
        d.type = ParamType::Text;
        d.value_hint = "NAMES";
        d.device_choices = DeviceChoices::Backends;
        d.device_none_label = "Every device it finds";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const std::string & n : c.device_list)
                s += (s.empty() ? "" : ",") + n;
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            c.device_list.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(',', a);
                c.device_list.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("devices", "Writing the answer", G::Devices, L::Advanced,
                "Devices that write the answer beside the CPU: auto, all, cpu, or device names separated by ','.");
        d.form = true;
        d.type = ParamType::Choice;
        d.value_hint = "auto|all|cpu|NAMES";
        d.device_choices = DeviceChoices::Answer;
        const std::vector<std::pair<DeviceUse, ParamChoice>> uses = {{DeviceUse::Auto, {"auto", "auto"}},
                                                                     {DeviceUse::All, {"all", "all"}},
                                                                     {DeviceUse::CpuOnly, {"cpu", "CPU only"}}};
        for (const auto & u : uses)
            d.choices.push_back(u.second);
        // Every device and some devices by name are one setting: a person picks "the processor and this
        // card" in one place, not "all" here and a list in another. The list stays its own row too
        // (device-list), which --auto sets where two backends drive one card.
        d.get = [uses](const RunConfig & c) {
            if (c.device_use == DeviceUse::All && !c.device_list.empty()) {
                std::string s;
                for (const std::string & n : c.device_list)
                    s += (s.empty() ? "" : ",") + n;
                return s;
            }
            for (const auto & u : uses)
                if (u.first == c.device_use) return u.second.value;
            return std::string();
        };
        d.set = [uses](RunConfig & c, const std::string & s, std::string & err) {
            for (const auto & u : uses)
                if (u.second.value == s) {
                    c.device_use = u.first;
                    return true;
                }
            std::vector<std::string> names;
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(',', a);
                names.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (names.back().empty()) break;
                if (b == std::string::npos) break;
                a = b + 1;
            }
            if (names.empty() || names.back().empty()) {
                err = "expects auto|all|cpu or device names separated by ',', got '" + s + "'";
                return false;
            }
            c.device_use = DeviceUse::All;
            c.device_list = std::move(names);
            return true;
        };
        d.details = "Automatic uses a device only when the plan places part of the model on it. Processor only leaves "
                    "other devices idle, and names keep the model to those devices.";
        t.push_back(d);
    }

    // ── prefill device ───────────────────────────────────────────────────────────────
    {
        ParamDesc d = row("prefill-device", "Reading your message", G::Devices, L::Advanced,
                          "Device that reads long prompts, such as HTP0 or MTL0, while the CPU writes the answer. "
                          "Empty or cpu is none.");
        d.form = true;
        d.type = ParamType::Text;
        d.value_hint = "D|cpu";
        d.device_choices = DeviceChoices::Prompt;
        // None reads as the CPU, so a form shows the choice that says so rather than a blank one.
        d.get = [](const RunConfig & c) { return c.prefill.device.empty() ? std::string("cpu") : c.prefill.device; };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            std::string lower = s;
            for (char & ch : lower)
                ch = (char) std::tolower((unsigned char) ch);
            // The CPU reads the prompt when no device does: naming it is naming none.
            c.prefill.device = lower == "cpu" ? std::string() : s;
            return true;
        };
        d.details = "An NPU or GPU can read long prompts much faster than the processor. Automatic arms one only where "
                    "it measured faster with the same results, and cpu stops the plan from arming one.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-best-effort", "Prefill device is optional", G::Prefill, L::Experimental,
                          "If the prefill device fails to start, read the prompt on the CPU instead of failing the "
                          "load. --auto sets it.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-best-effort", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.best_effort; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-verify", "Confirm the prefill device", G::Prefill, L::Experimental,
                          "Before using a prefill device, check it picks the CPU's tokens on a short text. Costs three "
                          "short prefills at load.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-verify", "true"}, {"--no-prefill-verify", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.verify; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("prefill-min-tokens", "Prefill device width", G::Prefill, L::Experimental,
                "Shortest prompt piece, in tokens, sent to the prefill device. A shorter tail runs on the CPU.");
        d.value_hint = "N";
        at_least(d, PrefillDeviceConfig::min_tokens_floor, "tokens");
        typical(d, PrefillDeviceConfig::min_tokens_floor, usual::prefill_min_tokens_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.prefill.min_tokens; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-slots", "Prefill expert slots", G::Prefill, L::Experimental,
                          "Layers of experts the prefill device holds at once. 2 reads ahead while it computes. 1 "
                          "saves a layer of memory.");
        d.value_hint = "N";
        bounds(d, PrefillDeviceConfig::slots_min, PrefillDeviceConfig::slots_max, "layers");
        bind_int(d, [](RunConfig & c) -> int & { return c.prefill.slots; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-slots-on-demand", "Prefill slots share the cache", G::Prefill, L::Experimental,
                          "Hold the prefill device's expert slots only while a prompt is read, and give their memory "
                          "to the expert cache otherwise.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-slots-on-demand", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.slots_on_demand; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-loaders", "Prefill loaders", G::Prefill, L::Experimental,
                          "Threads that load experts from flash for the prefill device. The answer uses Read lanes.");
        d.value_hint = "N";
        bounds(d, 1, PrefillDeviceConfig::load_threads_max, "threads");
        typical(d, usual::prefill_loaders_lo, usual::prefill_loaders_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.prefill.load_threads; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("prefill-routed", "Routed prefill reads", G::Prefill, L::Experimental,
                "With a prefill device, read only the experts each pass uses instead of all of them. Same output.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-routed", "true"}, {"--no-prefill-routed", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.routed; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-from-cache", "Prefill reads the cache", G::Prefill, L::Advanced,
                          "With a prefill device, copy experts the cache already holds from RAM instead of reading "
                          "flash again. Same output.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-from-cache", "true"}, {"--no-prefill-from-cache", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.from_cache; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("prefill-routed-full", "Read a busy layer whole", G::Prefill, L::Experimental,
                "Read the next layer whole once a layer uses more than this share of its experts, from 0 to 1.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, PrefillDeviceConfig::routed_full_frac_min, PrefillDeviceConfig::routed_full_frac_max);
        typical(d, usual::routed_full_lo, usual::routed_full_hi);
        bind_float(d, [](RunConfig & c) -> float & { return c.prefill.routed_full_frac; });
        t.push_back(d);
    }

    // ── decide ───────────────────────────────────────────────────────────────────────
    {
        ParamDesc d =
            row("decide", "Decide requests", G::Generation, L::Advanced,
                "With --session, accept decide requests, which pick one of several choices from a single prompt pass.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--decide", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.decide.enabled; });
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "decide-prefix-cache", "Decide prefix cache", G::Generation, L::Advanced,
            "With decide, reuse the state of a shared prompt start. auto turns it on where long prompts cost more.");
        d.type = ParamType::Choice;
        d.value_hint = "auto|on|off";
        bind_choice<PrefixCacheMode>(d, [](RunConfig & c) -> PrefixCacheMode & { return c.decide.prefix_cache; },
                                     {{PrefixCacheMode::Auto, {"auto", "auto"}},
                                      {PrefixCacheMode::On, {"on", "on"}},
                                      {PrefixCacheMode::Off, {"off", "off"}}});
        t.push_back(d);
    }
    {
        ParamDesc d = row("decide-probe", "Decide probe", G::Diagnostics, L::Experimental,
                          "With decide, append each decision's routing and per-layer answers to this JSONL file.");
        d.type = ParamType::Path;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.decide.probe_path; });
        t.push_back(d);
    }

    // ── prefetch ─────────────────────────────────────────────────────────────────────
    {
        ParamDesc d =
            row("prefetch", "Temporal prefetch", G::Prefetch, L::Advanced,
                "Read ahead, for the next K layers, the experts the previous token used. Needs the cache. 0 is off.");
        d.value_hint = "K";
        bounds(d, 0, MoeStreamConfig::prefetch_layers_max, "layers");
        typical(d, usual::prefetch_lo, usual::prefetch_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.prefetch_layers; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("predict-prefetch", "Predictive prefetch", G::Prefetch, L::Experimental,
                          "Read the experts the next layer is predicted to use, and keep them from eviction. Needs the "
                          "cache. Not with Temporal prefetch.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--predict-prefetch", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.predict_prefetch; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("predict-spec-max", "Predicted misses read", G::Prefetch, L::Experimental,
                "Most predicted experts per layer read ahead. 0 only protects predicted experts already cached.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::predict_spec_max_limit, "reads");
        typical(d, usual::predict_spec_lo, usual::predict_spec_hi);
        special(d, "0", "retention only");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.predict_spec_max; });
        t.push_back(d);
    }

    // ── speculation ──────────────────────────────────────────────────────────────────
    {
        ParamDesc d = row("spec", "Speculative drafts", G::Speculation, L::Advanced,
                          "Guess tokens ahead and verify them in one pass. mtp uses the model's own head, ngram the "
                          "text so far, drafter a draft model.");
        d.form = true;
        d.type = ParamType::Choice;
        d.flag.clear();
        d.value_hint = "mtp|ngram|drafter";
        d.switches = {{"--mtp", "mtp"}, {"--ngram", "ngram"}, {"--drafter", "drafter"}};
        d.exclusive_switches = true;
        bind_choice<DraftSource>(d, [](RunConfig & c) -> DraftSource & { return c.spec.source; },
                                 {{DraftSource::none, {"none", "off"}},
                                  {DraftSource::mtp, {"mtp", "MTP head"}},
                                  {DraftSource::ngram, {"ngram", "n-gram lookup"}},
                                  {DraftSource::drafter, {"drafter", "Draft model"}}});
        d.details = "A guess is kept only where it is the token the model would pick, so the answer is the same. Gains "
                    "depend on the model and shrink as Temperature rises.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("draft", "Draft width", G::Speculation, L::Advanced, "Tokens drafted before each verify.");
        d.value_hint = "N";
        bounds(d, 1, SpecConfig::draft_max_limit, "tokens");
        typical(d, usual::draft_lo, usual::draft_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.spec.draft_max; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("mtp-head", "MTP head file", G::Speculation, L::Advanced,
                          "A separate GGUF with the model's MTP head, for a model file without one. Empty uses the "
                          "head inside the model.");
        d.type = ParamType::Text;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.spec.mtp_head; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("mtp-head-on-devices", "MTP head on devices", G::Speculation, L::Advanced,
                          "Load the MTP head file on the devices instead of the host. Set by the plan.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--mtp-head-on-devices", "true"}, {"--no-mtp-head-on-devices", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.spec.mtp_head_on_devices; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("drafter-file", "Draft model file", G::Speculation, L::Advanced,
                          "A GGUF draft model trained for this model, such as a DFlash or DSpark drafter. Its header "
                          "names the kind.");
        d.type = ParamType::Text;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.spec.drafter_file; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("drafter-on-devices", "Draft model on devices", G::Speculation, L::Advanced,
                "Load the draft model on the devices instead of the host. Set by the plan where that is faster.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--drafter-on-devices", "true"}, {"--no-drafter-on-devices", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.spec.drafter_on_devices; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("draft-device", "Draft device", G::Devices, L::Advanced,
                          "The one device that computes the MTP head file or draft model. Empty spreads it over the "
                          "model's devices. Set by the plan.");
        d.type = ParamType::Text;
        d.value_hint = "DEVICE";
        d.device_choices = DeviceChoices::One;
        d.device_none_label = "Spread over the model's devices";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.spec.draft_device; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("mtp-p-min", "Draft confidence floor", G::Speculation, L::Advanced,
                "Stop drafting when the best guess's probability falls below this. 0 always drafts the full width.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, SpecConfig::draft_p_min_max);
        special(d, "0", "always the full width");
        bind_float(d, [](RunConfig & c) -> float & { return c.spec.draft_p_min; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("ngram-min-match", "N-gram min match", G::Speculation, L::Advanced,
                          "For ngram drafts, the fewest matching tokens needed to draft.");
        d.value_hint = "N";
        bounds(d, 1, SpecConfig::ngram_match_limit, "tokens");
        typical(d, usual::ngram_min_lo, usual::ngram_min_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.spec.ngram_min_match; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("ngram-max-match", "N-gram max match", G::Speculation, L::Advanced,
                          "For ngram drafts, the longest run of recent tokens looked up.");
        d.value_hint = "N";
        bounds(d, 1, SpecConfig::ngram_match_limit, "tokens");
        typical(d, usual::ngram_max_lo, usual::ngram_max_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.spec.ngram_max_match; });
        t.push_back(d);
    }

    // ── lossy ────────────────────────────────────────────────────────────────────────
    {
        // llama.cpp's names and flags, so a command line written for llama-server reads the same here.
        std::vector<std::pair<KvCacheType, ParamChoice>> kv_types;
        for (KvCacheType k : k_kv_cache_types)
            kv_types.push_back({k, {kv_cache_type_name(k), kv_cache_type_name(k)}});
        const auto kv_row = [&](const char * key, const char * short_flag, const char * label, const char * help,
                                const char * details, Field<KvCacheType> field) {
            ParamDesc d = row(key, label, G::Lossy, L::Advanced, help);
            d.type = ParamType::Choice;
            d.short_flag = short_flag;
            d.value_hint = "TYPE";
            d.lossy = true;
            d.details = details;
            bind_choice<KvCacheType>(d, field, kv_types);
            t.push_back(d);
        };
        kv_row("cache-type-k", "-ctk", "Key cache type",
               "Type of the stored attention keys, as in llama.cpp. q8_0, the default, takes half of f16's memory. "
               "f16 is lossless.",
               "q4_0 saves more memory but can show in long chats. The memory saved goes to the expert cache.",
               [](RunConfig & c) -> KvCacheType & { return c.cache_type_k; });
        kv_row("cache-type-v", "-ctv", "Value cache type",
               "Type of the stored attention values, as in llama.cpp. A quantized type needs flash attention, "
               "else f16 is used.",
               "The same trade as Key cache type, for the values.",
               [](RunConfig & c) -> KvCacheType & { return c.cache_type_v; });
    }
    {
        ParamDesc d =
            row("n-expert-used", "Active experts", G::Lossy, L::Advanced,
                "Experts used per token. Fewer is faster but changes the answers. 0 keeps the model's own number.");
        d.value_hint = "N";
        d.lossy = true;
        bounds(d, 0, RunConfig::n_expert_used_max, "experts");
        special(d, "0", "the model's own");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_expert_used; });
        d.details = "Fewer experts make the answers worse. Keep 0 unless speed matters more than quality.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("drop-cold-experts", "Drop cold experts", G::Lossy, L::Advanced,
                          "Skip an uncached expert whose weight is below F times its fair share. Changes the answers. "
                          "Needs the cache. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        d.lossy = true;
        bounds(d, 0.0, MoeStreamConfig::drop_cold_frac_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.moe.drop_cold_frac; });
        d.details = "Faster on a slow drive, but the answers change and a rerun may differ. 0 keeps every expert.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("drop-renorm", "Renormalise after drop", G::Lossy, L::Debug,
                          "After dropping experts, rescale the rest so their weights still add up.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--drop-no-renorm", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.drop_renorm; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("drop-in-prefill", "Drop in prefill", G::Lossy, L::Debug,
                "Drop experts while reading the prompt too. Off by default, since the cold cache makes it costly.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--drop-in-prefill", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.drop_prefill; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("expert-substitute", "Expert substitution", G::Lossy, L::Experimental,
                          "Nudge routing toward experts already in RAM by L times the score range. Changes the "
                          "answers. Needs the cache. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "L";
        d.lossy = true;
        bounds(d, 0.0, MoeStreamConfig::substitute_lambda_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.moe.substitute_lambda; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("route-ahead", "Route experts early", G::Lossy, L::Experimental,
                          "Use routing predicted N layers early, so reads never miss. Changes the answers. Not with "
                          "prefetch or drafts. 0 is off.");
        d.value_hint = "N";
        d.lossy = true;
        bounds(d, 0, MoeStreamConfig::route_ahead_max, "layers");
        typical(d, usual::route_ahead_lo, usual::route_ahead_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.route_ahead; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("gate-mirror", "Route-ahead int8 gates", G::Lossy, L::Experimental,
                          "With route-ahead, predict with int8 copies of the router weights. auto times both at load "
                          "and keeps the faster.");
        d.type = ParamType::Choice;
        d.value_hint = "auto|on|off";
        bind_choice<GateMirror>(d, [](RunConfig & c) -> GateMirror & { return c.moe.gate_mirror; },
                                {{GateMirror::Auto, {"auto", "auto"}},
                                 {GateMirror::On, {"on", "int8"}},
                                 {GateMirror::Off, {"off", "float"}}});
        t.push_back(d);
    }

    // ── diagnostics ──────────────────────────────────────────────────────────────────
    {
        ParamDesc d =
            row("predict-log", "Prediction probe", G::Diagnostics, L::Debug,
                "Measure how much routing could be known a layer early. It costs time, so it is not for benchmarks.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--predict-log", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.predict_log; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("llama-debug", "llama.cpp debug log", G::Diagnostics, L::Debug,
                          "Show llama.cpp's own debug log lines, about 1200 per load. For debugging llama.cpp.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--llama-debug", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.llama_debug_log; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("load-all", "Load all experts", G::Diagnostics, L::Debug,
                          "Read every expert for each token, as a baseline for comparisons.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--load-all", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.load_all; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-pin", "Pin the cache", G::Cache, L::Advanced,
                          "Lock cached experts in RAM so the system cannot swap or compress them.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-cache-pin", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_pin; });
        d.details = "Faster under memory pressure, but the locked memory is taken from other apps.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-discard", "Drop, never swap", G::Cache, L::Advanced,
                          "Let the system drop cached experts under memory pressure instead of swapping. A dropped "
                          "expert is read again from the file.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-cache-discard", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_discard; });
        d.details = "Avoids swap writes, which wear flash, and frees memory for other apps under pressure. It replaces "
                    "pinning where the platform supports it.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-discard-drop", "Drop at once", G::Diagnostics, L::Debug,
                          "Tests only. Drops an offered expert just before it is reused, so the re-read is exercised.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--cache-discard-drop", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_discard_drop; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-brake", "Brake under pressure", G::Cache, L::Advanced,
                          "Halve the expert cache when the system starts taking it back mid-run. It only shrinks, "
                          "never below one token's needs.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-cache-brake", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_brake; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-half-life", "Cache eviction half-life", G::Cache, L::Advanced,
                          "Which cached expert to drop. 0 drops the least recently used. Above 0, each use counts half "
                          "after this many tokens.");
        d.value_hint = "TOKENS";
        bounds(d, 0, MoeStreamConfig::cache_freq_half_life_max, "tokens");
        special(d, "0", "least recently used");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.cache_freq_half_life; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-prefill-cold", "Prefill admits cold", G::Cache, L::Advanced,
                          "Experts a long prompt reads on the CPU enter the cache first in line to drop. Same output.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--cache-prefill-cold", "true"}, {"--no-cache-prefill-cold", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_prefill_cold; });
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "cache-pin-fit", "Fit the cache to the lock", G::Cache, L::Advanced,
            "If the system stops pinning partway, shrink the cache to what it pinned. --auto sets it where that pays.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--cache-pin-fit", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_pin_fit; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("force-cache", "Force cache size", G::Diagnostics, L::Debug,
                          "Tests only. Allows a cache smaller than one token's working set.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--force-cache", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.force_cache; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefetch-sync", "Synchronous prefetch", G::Diagnostics, L::Debug,
                          "Tests only. Finishes each read-ahead before returning.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefetch-sync", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.prefetch_sync; });
        t.push_back(d);
    }
    return t;
}

void json_str(std::string & o, const std::string & s) {
    o += '"';
    for (char c : s) {
        switch (c) {
        case '"':
            o += "\\\"";
            break;
        case '\\':
            o += "\\\\";
            break;
        case '\n':
            o += "\\n";
            break;
        case '\r':
            o += "\\r";
            break;
        case '\t':
            o += "\\t";
            break;
        default:
            if ((unsigned char) c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof(b), "\\u%04x", c);
                o += b;
            } else
                o += c;
        }
    }
    o += '"';
}

// A value in its JSON type: numbers and booleans bare, everything else (paths, choices, "auto") as
// a string, so a form reads `default` without knowing the parameter.
void json_value(std::string & o, const ParamDesc & d, const std::string & v) {
    const bool numeric = (d.type == ParamType::Int || d.type == ParamType::Float) && v != "auto";
    if (d.type == ParamType::Bool || numeric)
        o += v;
    else
        json_str(o, v);
}

void json_num(std::string & o, double v) {
    char b[40];
    std::snprintf(b, sizeof(b), "%.17g", v);
    o += b;
}

} // namespace

bool parse_int_strict(const std::string & s, long long lo, long long hi, long long & out, std::string & err) {
    long long v = 0;
    if (!parse_int(s, std::numeric_limits<long long>::min(), std::numeric_limits<long long>::max(), v, err))
        return false;
    if (v < lo || v > hi) {
        err = "expects an integer in [" + std::to_string(lo) + ", " + std::to_string(hi) + "], got " + s;
        return false;
    }
    out = v;
    return true;
}

const std::vector<ParamDesc> & params() {
    static const std::vector<ParamDesc> table = build();
    return table;
}

const ParamDesc * find_param(const std::string & key) {
    for (const ParamDesc & d : params())
        if (d.key == key) return &d;
    return nullptr;
}

const char * param_type_name(ParamType t) {
    switch (t) {
    case ParamType::Bool:
        return "bool";
    case ParamType::Int:
        return "int";
    case ParamType::Float:
        return "float";
    case ParamType::Choice:
        return "choice";
    case ParamType::Path:
        return "path";
    case ParamType::Text:
        return "text";
    }
    return "?";
}

const char * param_group_name(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
        return "model";
    case ParamGroup::Generation:
        return "generation";
    case ParamGroup::Devices:
        return "devices";
    case ParamGroup::Sampling:
        return "sampling";
    case ParamGroup::Streaming:
        return "streaming";
    case ParamGroup::Prefill:
        return "prefill";
    case ParamGroup::Cache:
        return "cache";
    case ParamGroup::Memory:
        return "memory";
    case ParamGroup::Prefetch:
        return "prefetch";
    case ParamGroup::Speculation:
        return "speculation";
    case ParamGroup::Lossy:
        return "lossy";
    case ParamGroup::Diagnostics:
        return "diagnostics";
    }
    return "?";
}

const char * param_group_label(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
        return "Model";
    case ParamGroup::Generation:
        return "Generation";
    case ParamGroup::Devices:
        return "Where it runs";
    case ParamGroup::Sampling:
        return "Sampling";
    case ParamGroup::Streaming:
        return "Expert streaming";
    case ParamGroup::Prefill:
        return "Prefill";
    case ParamGroup::Cache:
        return "Expert cache";
    case ParamGroup::Memory:
        return "Memory and residency";
    case ParamGroup::Prefetch:
        return "Prefetch";
    case ParamGroup::Speculation:
        return "Speculative decoding";
    case ParamGroup::Lossy:
        return "Quality trades";
    case ParamGroup::Diagnostics:
        return "Diagnostics";
    }
    return "?";
}

const char * param_group_help(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
        return "The model file to run. Apps with a model list choose it there.";
    case ParamGroup::Generation:
        return "The answer's length, thinking and the context it reads.";
    case ParamGroup::Devices:
        return "Which parts of this machine read your message and write the answer, and with how many threads.";
    case ParamGroup::Sampling:
        return "Deterministic by default. A temperature above zero turns sampling on.";
    case ParamGroup::Streaming:
        return "How experts are read from storage while the answer is written.";
    case ParamGroup::Prefill:
        return "How a prompt is read: on which device, and how its experts are loaded.";
    case ParamGroup::Cache:
        return "RAM that keeps experts once read, so the next token need not read them again.";
    case ParamGroup::Memory:
        return "Where the non-expert weights live, and which devices hold layers.";
    case ParamGroup::Prefetch:
        return "Reading experts before a token asks for them.";
    case ParamGroup::Speculation:
        return "Guess tokens ahead and check them in one pass. The answer stays the same.";
    case ParamGroup::Lossy:
        return "Faster, but each of these changes the answers.";
    case ParamGroup::Diagnostics:
        return "Tests, probes and baselines. None of them makes it faster.";
    }
    return "";
}

bool param_group_shapes_answer(ParamGroup g) {
    return g == ParamGroup::Sampling || g == ParamGroup::Lossy;
}

bool param_group_read_only(ParamGroup g) {
    return g == ParamGroup::Model;
}

const char * param_group_part(ParamGroup g) {
    switch (g) {
    case ParamGroup::Devices:
    case ParamGroup::Prefill:
    case ParamGroup::Speculation:
        return "compute";
    case ParamGroup::Cache:
    case ParamGroup::Memory:
        return "memory";
    case ParamGroup::Streaming:
    case ParamGroup::Prefetch:
        return "storage";
    case ParamGroup::Model:
    case ParamGroup::Generation:
    case ParamGroup::Sampling:
    case ParamGroup::Lossy:
    case ParamGroup::Diagnostics:
        return "";
    }
    return "";
}

const char * param_group_place(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
    case ParamGroup::Generation:
    case ParamGroup::Sampling:
    case ParamGroup::Lossy:
        return "answer";
    case ParamGroup::Devices:
    case ParamGroup::Streaming:
    case ParamGroup::Prefill:
    case ParamGroup::Cache:
    case ParamGroup::Memory:
    case ParamGroup::Prefetch:
    case ParamGroup::Speculation:
    case ParamGroup::Diagnostics:
        return "machine";
    }
    return "answer";
}

const char * param_level_name(ParamLevel l) {
    switch (l) {
    case ParamLevel::Basic:
        return "basic";
    case ParamLevel::Advanced:
        return "advanced";
    case ParamLevel::Experimental:
        return "experimental";
    case ParamLevel::Debug:
        return "debug";
    }
    return "?";
}

const char * param_scope_name(ParamScope s) {
    return s == ParamScope::Request ? "request" : "session";
}

FlagResult apply_flag(RunConfig & cfg, const char * arg, const char * value) {
    FlagResult r;
    const std::string a = arg ? arg : "";
    for (const ParamDesc & d : params()) {
        if (!d.flag.empty() && (a == d.flag || (!d.short_flag.empty() && a == d.short_flag))) {
            r.matched = true;
            r.param = &d;
            if (!value) {
                r.error = "missing value for " + a;
                return r;
            }
            r.consumed_value = true;
            std::string err;
            if (!d.set(cfg, value, err)) r.error = a + " " + err;
            return r;
        }
        for (const ParamSwitch & s : d.switches) {
            if (a != s.flag) continue;
            r.matched = true;
            r.param = &d;
            r.via_switch = &s;
            std::string err;
            if (!d.set(cfg, s.value, err)) r.error = a + " " + err; // a table bug, caught by the tests
            return r;
        }
    }
    return r;
}

namespace {

// `d` at value `v` as command-line arguments, appended to `out`. A switch that says exactly this
// value is the shortest spelling, and for a switch-only parameter the only one. Appends nothing for
// a value no flag can express (spec=none after --mtp).
void spell(const ParamDesc & d, const std::string & v, std::vector<std::string> & out) {
    const ParamSwitch * sw = nullptr;
    for (const ParamSwitch & s : d.switches)
        if (!s.deprecated && s.value == v) sw = &s;
    if (sw) {
        out.push_back(sw->flag);
    } else if (!d.flag.empty()) {
        out.push_back(d.flag);
        out.push_back(v);
    }
}

} // namespace

std::vector<std::string> to_args(const RunConfig & cfg) {
    const RunConfig base;
    std::vector<std::string> out;
    for (const ParamDesc & d : params()) {
        const std::string v = d.get(cfg);
        if (v == d.get(base)) continue;
        // A value no flag can express is the default, so it cannot differ from base; the case is
        // unreachable and the tests would catch a new one.
        spell(d, v, out);
    }
    return out;
}

std::string flag_spelling(const std::string & key, const std::string & value) {
    const ParamDesc * d = find_param(key);
    if (!d) return "";
    if (value.empty()) return d->flag;
    std::vector<std::string> args;
    spell(*d, value, args);
    std::string out;
    for (const std::string & a : args)
        out += (out.empty() ? "" : " ") + a;
    return out;
}

namespace {

// One placeholder's text, or empty when `key` is not a parameter (the caller keeps the braces).
std::string name_param(const std::string & key, const std::string & value, bool has_value, ParamNames how) {
    const ParamDesc * d = find_param(key);
    if (!d) return "";
    if (how == ParamNames::Flags) {
        if (has_value) return flag_spelling(key, value);
        if (!d->flag.empty()) return d->flag;
        // A switch-only row (--overlap, --mtp): its first switch is how it is turned on.
        for (const ParamSwitch & s : d->switches)
            if (!s.deprecated) return s.flag;
        return "";
    }
    std::string out = "\"" + d->label + "\"";
    if (!has_value) return out;
    // The value as the form shows it: a choice's label, a special value's meaning, on/off.
    std::string shown = value;
    for (const ParamChoice & c : d->choices)
        if (c.value == value) shown = c.label;
    for (const ParamSpecial & sp : d->specials)
        if (sp.value == value) shown = sp.label;
    if (d->type == ParamType::Bool) shown = value == "true" ? "on" : "off";
    return out + " set to " + shown;
}

} // namespace

std::string name_params(const std::string & message, ParamNames how) {
    std::string out;
    out.reserve(message.size());
    size_t i = 0;
    while (i < message.size()) {
        const size_t open = message.find('{', i);
        if (open == std::string::npos) break;
        const size_t close = message.find('}', open + 1);
        if (close == std::string::npos) break;
        out.append(message, i, open - i);
        const std::string inner = message.substr(open + 1, close - open - 1);
        const size_t eq = inner.find('=');
        const std::string key = inner.substr(0, eq);
        const std::string value = eq == std::string::npos ? "" : inner.substr(eq + 1);
        const std::string named = name_param(key, value, eq != std::string::npos, how);
        if (named.empty()) {
            // Not a placeholder: keep the brace and look again from the next character, so text such
            // as "{{ctx-size}}" or a quoted object still finds a real placeholder inside it.
            out += '{';
            i = open + 1;
            continue;
        }
        out += named;
        i = close + 1;
    }
    out.append(message, i, std::string::npos);
    return out;
}

namespace {

// What a row among this machine's devices offers (ParamDesc::device_choices).
struct DeviceRow {
    std::vector<ParamChoice> choices;
    // Several may be ticked: the value is their names joined by ',', or `empty_value` with none.
    bool multiple = false;
    std::string empty_value, empty_label;
};

// The CPU by what it declares itself (ggml reads the processor's own brand string), or nothing
// where it declares no more than a backend's name.
std::string cpu_model(const std::vector<ParamDevice> & devices) {
    for (const ParamDevice & d : devices) {
        if (!d.is_cpu) continue;
        std::string a = d.description, b = d.name;
        for (char & ch : a)
            ch = (char) std::tolower((unsigned char) ch);
        for (char & ch : b)
            ch = (char) std::tolower((unsigned char) ch);
        if (a.find_first_not_of(" \t") == std::string::npos || a == b || a == "cpu") return "";
        return d.description;
    }
    return "";
}

// The machine's cards, each once, in the order the backends registered them. Two backends that drive
// one card (CUDA and Vulkan on one board) declare the same physical id: the card is one entry that
// lists both backends, and its value starts on the one a plan keeps for it (`preferred`), else the
// first registered - the one llama.cpp keeps when nothing says otherwise. A device that declares no
// physical id (#421) is an entry of its own, which its backend's name tells apart. Entries a person
// would read alike (one model of card, on the same backends) are numbered in that same order, "(1)",
// "(2)"; each one-backend entry names its backend: "NVIDIA GeForce RTX 3060 (1), CUDA".
struct Card {
    std::vector<const ParamDevice *> drivers; // registration order
    const ParamDevice * chosen = nullptr;
};

std::vector<Card> machine_cards(const std::vector<ParamDevice> & devices) {
    std::vector<Card> cards;
    for (const ParamDevice & dev : devices) {
        if (dev.is_cpu || dev.name.empty()) continue;
        Card * same = nullptr;
        for (Card & c : cards)
            if (!dev.physical_id.empty() && c.drivers.front()->physical_id == dev.physical_id) same = &c;
        if (same)
            same->drivers.push_back(&dev);
        else
            cards.push_back(Card{{&dev}, nullptr});
    }
    for (Card & c : cards) {
        c.chosen = c.drivers.front();
        for (const ParamDevice * d : c.drivers)
            if (d->preferred) {
                c.chosen = d;
                break;
            }
    }
    return cards;
}

std::vector<ParamChoice> card_choices(const std::vector<ParamDevice> & devices) {
    const std::vector<Card> cards = machine_cards(devices);
    auto named = [](const ParamDevice & dev) { return dev.description.empty() ? dev.name : dev.description; };
    auto signature = [&](const Card & c) {
        std::string s = named(*c.drivers.front());
        for (const ParamDevice * d : c.drivers)
            s += '\n' + d->backend;
        return s;
    };
    std::vector<ParamChoice> out;
    for (const Card & c : cards) {
        size_t alike = 0, place = 0;
        for (const Card & o : cards)
            if (signature(o) == signature(c)) {
                ++alike;
                if (&o == &c) place = alike;
            }
        ParamChoice ch;
        ch.value = c.chosen->name;
        ch.verdict = c.chosen->verdict;
        ch.verdict_why = c.chosen->verdict_why;
        ch.label = named(*c.drivers.front());
        if (alike > 1) ch.label += " (" + std::to_string(place) + ")";
        if (c.drivers.size() > 1) {
            for (const ParamDevice * d : c.drivers)
                ch.backends.emplace_back(d->name, d->backend.empty() ? d->name : d->backend);
        } else if (!c.drivers.front()->backend.empty()) {
            ch.label += ", " + c.drivers.front()->backend;
        }
        out.push_back(std::move(ch));
    }
    return out;
}

// Every device by its backend's own name (a card two backends drive, once per backend), the
// processor first where asked: what a row naming devices one by one stores.
std::vector<ParamChoice> each_device(const std::vector<ParamDevice> & devices, bool with_cpu) {
    std::vector<ParamChoice> out;
    const std::string cpu = cpu_model(devices);
    if (with_cpu)
        for (const ParamDevice & d : devices)
            if (d.is_cpu) out.push_back({d.name, cpu.empty() ? "Processor" : cpu + " (processor)", {}});
    for (const ParamChoice & c : card_choices(devices)) {
        if (c.backends.empty()) {
            out.push_back({c.value, c.label, {}});
            continue;
        }
        // A card two backends drive: whichever of them runs, named with it.
        for (const auto & b : c.backends)
            out.push_back({b.first, c.label + ", " + b.second, {}});
    }
    return out;
}

// The CPU is always there, by its own name where it gives one; a card is offered by the backend's own
// description, since that is what a person recognises, and stored by its name, since that is what a
// run reads. The answer can be written on any set of cards: with two or more a form ticks them
// (`multiple`), with one it picks "the processor and that card" from a list. The prompt's "no
// device" is not "the processor": where cards hold layers they read the prompt (the session lets the
// backends take a wide graph's matmuls), so it is named for what it is, the answer's devices.
DeviceRow device_row(const ParamDesc & row, const std::vector<ParamDevice> & devices) {
    const DeviceChoices kind = row.device_choices;
    const std::vector<ParamChoice> cards = card_choices(devices);
    const std::string cpu = cpu_model(devices);
    const std::string alone = cpu.empty() ? "Processor only" : "Processor only: " + cpu;
    // The processor's own name once, where it is alone: beside a card it is just the processor (on a
    // machine whose GPU shares the chip's name, "Apple M5 (processor) and Apple M5" says it twice).
    const std::string beside = "Processor and ";
    DeviceRow r;
    if (kind == DeviceChoices::Answer && cards.size() > 1) {
        r.multiple = true;
        r.empty_value = "cpu";
        r.empty_label = alone;
        r.choices = cards;
    } else if (kind == DeviceChoices::Answer) {
        r.choices.push_back({"cpu", alone, {}});
        for (ParamChoice c : cards) {
            c.label = beside + c.label;
            r.choices.push_back(std::move(c));
        }
    } else if (kind == DeviceChoices::Prompt) {
        r.choices.push_back({"cpu", "Same as writing the answer", {}});
        for (const ParamChoice & c : cards)
            r.choices.push_back(c);
    } else if (kind == DeviceChoices::Backends) {
        r.multiple = true;
        r.empty_value = "";
        r.empty_label = row.device_none_label;
        r.choices = each_device(devices, false);
    } else if (kind == DeviceChoices::One) {
        r.choices.push_back({"", row.device_none_label, {}});
        for (ParamChoice & c : each_device(devices, true))
            r.choices.push_back(std::move(c));
    }
    return r;
}

} // namespace

std::string params_json(const RunConfig & defaults) {
    return params_json(defaults, {});
}

std::vector<ParamChoice> device_labels(const std::vector<ParamDevice> & devices) {
    return each_device(devices, true);
}

std::string params_json(const RunConfig & defaults, const std::vector<ParamDevice> & devices) {
    std::string o = "[";
    bool first = true;
    for (const ParamDesc & row : params()) {
        // A row whose choices are the machine's devices is reported as a choice among them, once the
        // caller knows them; without them it reads as the table has it.
        const bool on_devices = row.device_choices != DeviceChoices::None && !devices.empty();
        ParamDesc shown;
        DeviceRow dr;
        if (on_devices) {
            dr = device_row(row, devices);
            shown = row;
            shown.type = ParamType::Choice;
            shown.choices = dr.choices;
        }
        const ParamDesc & d = on_devices ? shown : row;
        if (!first) o += ',';
        first = false;
        o += "{\"key\":";
        json_str(o, d.key);
        o += ",\"label\":";
        json_str(o, d.label);
        o += ",\"type\":";
        json_str(o, param_type_name(d.type));
        o += ",\"group\":";
        json_str(o, param_group_name(d.group));
        o += ",\"group_label\":";
        json_str(o, param_group_label(d.group));
        o += ",\"group_help\":";
        json_str(o, param_group_help(d.group));
        o += ",\"group_order\":";
        o += std::to_string((int) d.group);
        o += ",\"group_place\":";
        json_str(o, param_group_place(d.group));
        if (*param_group_part(d.group)) {
            o += ",\"group_part\":";
            json_str(o, param_group_part(d.group));
        }
        if (param_group_read_only(d.group)) o += ",\"group_read_only\":true";
        o += ",\"level\":";
        json_str(o, param_level_name(d.level));
        o += ",\"scope\":";
        json_str(o, param_scope_name(d.scope));
        o += d.form ? ",\"form\":true" : ",\"form\":false";
        o += ",\"help\":";
        json_str(o, d.help);
        if (!d.details.empty()) {
            o += ",\"details\":";
            json_str(o, d.details);
        }
        o += ",\"flag\":";
        json_str(o, d.flag);
        if (!d.short_flag.empty()) {
            o += ",\"short\":";
            json_str(o, d.short_flag);
        }
        if (!d.switches.empty()) {
            o += ",\"switches\":[";
            for (size_t i = 0; i < d.switches.size(); ++i) {
                if (i) o += ',';
                o += "{\"flag\":";
                json_str(o, d.switches[i].flag);
                o += ",\"value\":";
                json_str(o, d.switches[i].value);
                o += d.switches[i].deprecated ? ",\"deprecated\":true}" : "}";
            }
            o += ']';
        }
        if (!d.choices.empty()) {
            o += ",\"choices\":[";
            for (size_t i = 0; i < d.choices.size(); ++i) {
                if (i) o += ',';
                o += "{\"value\":";
                json_str(o, d.choices[i].value);
                o += ",\"label\":";
                json_str(o, d.choices[i].label);
                if (!d.choices[i].verdict.empty()) {
                    o += ",\"verdict\":{\"badge\":";
                    json_str(o, d.choices[i].verdict);
                    o += ",\"why\":";
                    json_str(o, d.choices[i].verdict_why);
                    o += '}';
                }
                if (d.choices[i].backends.size() > 1) {
                    o += ",\"backends\":[";
                    for (size_t k = 0; k < d.choices[i].backends.size(); ++k) {
                        if (k) o += ',';
                        o += "{\"value\":";
                        json_str(o, d.choices[i].backends[k].first);
                        o += ",\"label\":";
                        json_str(o, d.choices[i].backends[k].second);
                        o += '}';
                    }
                    o += ']';
                }
                o += '}';
            }
            o += ']';
        }
        if (d.bounded || d.bounded_below) {
            o += ",\"min\":";
            json_num(o, d.min);
        }
        if (d.bounded) {
            o += ",\"max\":";
            json_num(o, d.max);
        }
        if (d.has_typical) {
            o += ",\"typical\":{\"min\":";
            json_num(o, d.typical_min);
            o += ",\"max\":";
            json_num(o, d.typical_max);
            o += '}';
        }
        if (!d.specials.empty()) {
            o += ",\"special\":[";
            for (size_t i = 0; i < d.specials.size(); ++i) {
                if (i) o += ',';
                o += "{\"value\":";
                json_value(o, d, d.specials[i].value);
                o += ",\"label\":";
                json_str(o, d.specials[i].label);
                o += '}';
            }
            o += ']';
        }
        if (!d.unit.empty()) {
            o += ",\"unit\":";
            json_str(o, d.unit);
        }
        if (d.lossy) o += ",\"lossy\":true";
        if (d.accepts_auto) o += ",\"accepts_auto\":true";
        if (on_devices) o += ",\"automatic\":true,\"automatic_label\":\"Automatic\"";
        if (dr.multiple) {
            o += ",\"multiple\":true,\"empty_value\":";
            json_str(o, dr.empty_value);
            o += ",\"empty_label\":";
            json_str(o, dr.empty_label);
        }
        o += ",\"default\":";
        json_value(o, d, d.get(defaults));
        o += '}';
    }
    o += ']';
    return o;
}

std::string config_json(const RunConfig & cfg) {
    std::string o = "{";
    bool first = true;
    for (const ParamDesc & d : params()) {
        if (!first) o += ',';
        first = false;
        json_str(o, d.key);
        o += ':';
        json_value(o, d, d.get(cfg));
    }
    o += '}';
    return o;
}

} // namespace bmoe
