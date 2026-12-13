// Unit tests for the parameter table (core/include/bmoe/params.h).
//
// Three properties, each of which a front-end silently depends on:
//   1. The table is well-formed: unique keys and flags, defaults inside their own bounds, every
//      default readable back through its own setter.
//   2. Every flag the CLI parsed by hand before the table existed sets the same field to the same
//      value. The expectations below are the old parser's semantics, written out one flag at a time.
//   3. to_args() reads back into the config it came from, so "copy as command" and a bench cell
//      reproduce a form's settings exactly.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "bmoe/config.h"
#include "bmoe/params.h"

#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <functional>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace bmoe;

static int failures = 0;

static void check(bool ok, const std::string & what) {
    if (ok) {
        std::printf("[PASS] %s\n", what.c_str());
    } else {
        std::printf("[FAIL] %s\n", what.c_str());
        ++failures;
    }
}

constexpr size_t kHelpWordsMax = 25;
constexpr size_t kDetailsSentencesMax = 2;

static size_t words(const std::string & s) {
    std::istringstream in(s);
    std::string w;
    size_t n = 0;
    while (in >> w)
        ++n;
    return n;
}

// A sentence ends at '.', '!' or '?' followed by a space, as the forms split a help (helpParts):
// "llama.cpp" and "0.95" do not end one.
static size_t sentences(const std::string & s) {
    if (s.empty()) return 0;
    size_t n = 1;
    for (size_t i = 0; i + 1 < s.size(); ++i)
        if ((s[i] == '.' || s[i] == '!' || s[i] == '?') && s[i + 1] == ' ') ++n;
    return n;
}

// Parse argv the way a front-end does: known flags through the table, nothing else expected here.
static bool parse(RunConfig & cfg, const std::vector<std::string> & argv, std::string & err) {
    for (size_t i = 0; i < argv.size(); ++i) {
        const char * next = i + 1 < argv.size() ? argv[i + 1].c_str() : nullptr;
        FlagResult r = apply_flag(cfg, argv[i].c_str(), next);
        if (!r.matched) {
            err = "unknown flag " + argv[i];
            return false;
        }
        if (!r.error.empty()) {
            err = r.error;
            return false;
        }
        if (r.consumed_value) ++i;
    }
    return true;
}

static std::string join(const std::vector<std::string> & v) {
    std::string s;
    for (const std::string & a : v)
        s += (s.empty() ? "" : " ") + a;
    return s;
}

// One old-parser expectation: these arguments, applied to a default config, must satisfy `holds`.
static void expect_flag(const std::vector<std::string> & argv, const std::function<bool(const RunConfig &)> & holds) {
    RunConfig c;
    std::string err;
    const bool ok = parse(c, argv, err);
    check(ok && holds(c), "flag " + join(argv) + (ok ? "" : " (" + err + ")"));
}

static void expect_reject(const std::vector<std::string> & argv) {
    RunConfig c;
    std::string err;
    const bool ok = parse(c, argv, err);
    check(!ok, "rejects " + join(argv) + (ok ? "" : " (" + err + ")"));
}

// Every described parameter, compared by its rendered value.
static bool same_params(const RunConfig & a, const RunConfig & b, std::string & diff) {
    for (const ParamDesc & d : params()) {
        if (d.get(a) != d.get(b)) {
            diff = d.key + ": " + d.get(a) + " vs " + d.get(b);
            return false;
        }
    }
    return true;
}

static void expect_roundtrip(const char * name, const RunConfig & cfg) {
    const std::vector<std::string> args = to_args(cfg);
    RunConfig back;
    std::string err, diff;
    const bool parsed = parse(back, args, err);
    const bool same = parsed && same_params(cfg, back, diff);
    check(same, std::string("to_args round trip: ") + name + " [" + join(args) + "]" +
                    (parsed ? (same ? "" : " differs at " + diff) : " parse failed: " + err));
}

int main() {
    // ── 1. the table is well-formed ──────────────────────────────────────────────────
    {
        std::set<std::string> keys, flags;
        bool unique_keys = true, unique_flags = true;
        for (const ParamDesc & d : params()) {
            unique_keys &= keys.insert(d.key).second;
            if (!d.flag.empty()) unique_flags &= flags.insert(d.flag).second;
            if (!d.short_flag.empty()) unique_flags &= flags.insert(d.short_flag).second;
            for (const ParamSwitch & s : d.switches)
                unique_flags &= flags.insert(s.flag).second;
        }
        check(unique_keys, "keys are unique");
        check(unique_flags, "flags and switches are unique across the table");
    }
    // What decides the answer is the person's to set, since the plan never does: a group that shapes
    // it offers its advanced rows, less a row that opts out (the seed replays a run, it is no choice).
    check(find_param("top-k")->form && find_param("drop-cold-experts")->form,
          "an advanced row that shapes the answer is in the form");
    check(!find_param("seed")->form, "seed stays a flag of the command line");
    const RunConfig defaults;
    for (const ParamDesc & d : params()) {
        check(d.get && d.set, d.key + ": has accessors");
        check(!d.flag.empty() || !d.switches.empty(), d.key + ": reachable from the command line");
        // A person reads a form row's help on a phone with nobody to ask: it explains itself (#468).
        check(!d.form || !d.details.empty(), d.key + ": a form row has details");
        // The help is one line of --help and the details a short note under a form row (#866): the
        // mechanism goes to docs/settings.md, never into the table.
        check(words(d.help) <= kHelpWordsMax && d.help.find('\n') == std::string::npos,
              d.key + ": help is one line of at most " + std::to_string(kHelpWordsMax) + " words");
        check(sentences(d.details) <= kDetailsSentencesMax,
              d.key + ": details are at most " + std::to_string(kDetailsSentencesMax) + " sentences");
        // A form offers every basic row, and nothing still pending an A/B or kept for tests.
        if (d.level == ParamLevel::Basic) check(d.form, d.key + ": a basic row is in the form");
        if (d.level == ParamLevel::Experimental || d.level == ParamLevel::Debug)
            check(!d.form, d.key + ": an experimental or debug row stays out of the form");

        // The default reads back through the setter to itself.
        RunConfig c;
        std::string err;
        const std::string v = d.get(defaults);
        check(d.set(c, v, err) && d.get(c) == v, d.key + ": default '" + v + "' round-trips");

        const bool numeric = d.type == ParamType::Int || d.type == ParamType::Float;
        if (d.bounded && numeric && v != "auto") {
            const double x = std::stod(v);
            check(x >= d.min && x <= d.max, d.key + ": default inside [min, max]");
        }
        if (d.bounded_below && numeric && v != "auto") check(std::stod(v) >= d.min, d.key + ": default >= min");
        // A form shows the bounds as a range, so the type's own limit is not one (#268).
        if (d.bounded)
            check(d.max < (double) std::numeric_limits<int>::max(), d.key + ": max is a limit, not the type's");

        // The typical range is guidance inside the limits, and the default is either in it or one
        // of the row's named values: a form must never present its own default as unusual.
        bool default_special = false;
        for (const ParamSpecial & s : d.specials) {
            RunConfig cs;
            check(numeric, d.key + ": special values belong to numeric rows");
            check(d.set(cs, s.value, err) && d.get(cs) == s.value, d.key + ": special '" + s.value + "' round-trips");
            check(!s.label.empty(), d.key + ": special '" + s.value + "' has a label");
            default_special |= s.value == v;
        }
        if (d.has_typical) {
            check(numeric, d.key + ": a typical range belongs to a numeric row");
            check(d.typical_min <= d.typical_max, d.key + ": typical min <= max");
            if (d.bounded || d.bounded_below) check(d.typical_min >= d.min, d.key + ": typical inside the limits");
            if (d.bounded) check(d.typical_max <= d.max, d.key + ": typical inside the limits");
            if (v != "auto" && !default_special) {
                const double x = std::stod(v);
                check(x >= d.typical_min && x <= d.typical_max, d.key + ": default inside its typical range");
            }
        }
        if (d.type == ParamType::Choice) {
            bool listed = false;
            for (const ParamChoice & ch : d.choices)
                listed |= ch.value == v;
            check(listed, d.key + ": default is one of its choices");
        }
        // Every switch sets a value the setter accepts.
        for (const ParamSwitch & s : d.switches) {
            RunConfig cs;
            check(d.set(cs, s.value, err), d.key + ": switch " + s.flag + " sets a valid value");
        }
    }
    // Keys follow the planner's naming: the long flag without dashes.
    for (const ParamDesc & d : params())
        if (!d.flag.empty()) check(d.flag == "--" + d.key, d.key + ": flag is --key");

    // ── 2. the old parser's semantics, flag by flag ───────────────────────────────────
    expect_flag({"-m", "x.gguf"}, [](const RunConfig & c) { return c.model_path == "x.gguf"; });
    expect_flag({"--model", "y.gguf"}, [](const RunConfig & c) { return c.model_path == "y.gguf"; });
    expect_flag({"-n", "64"}, [](const RunConfig & c) { return c.n_predict == 64; });
    expect_flag({"--n-predict", "65"}, [](const RunConfig & c) { return c.n_predict == 65; });
    expect_flag({"-t", "6"}, [](const RunConfig & c) { return c.n_threads == 6; });
    expect_flag({"--threads", "7"}, [](const RunConfig & c) { return c.n_threads == 7; });
    expect_flag({"-c", "4096"}, [](const RunConfig & c) { return c.n_ctx == 4096; });
    expect_flag({"--ctx-size", "1024"}, [](const RunConfig & c) { return c.n_ctx == 1024; });
    expect_flag({"--ubatch", "256"}, [](const RunConfig & c) { return c.n_ubatch == 256; });
    expect_flag({"-ctk", "f16"}, [](const RunConfig & c) { return c.cache_type_k == KvCacheType::F16; });
    expect_flag({"--cache-type-v", "q4_0"}, [](const RunConfig & c) { return c.cache_type_v == KvCacheType::Q4_0; });
    expect_flag({"--n-expert-used", "4"}, [](const RunConfig & c) { return c.n_expert_used == 4; });
    expect_flag({"--temp", "0.7"}, [](const RunConfig & c) { return c.sampling.temp == 0.7f; });
    expect_flag({"--top-k", "20"}, [](const RunConfig & c) { return c.sampling.top_k == 20; });
    expect_flag({"--top-p", "0.9"}, [](const RunConfig & c) { return c.sampling.top_p == 0.9f; });
    expect_flag({"--seed", "42"}, [](const RunConfig & c) { return c.sampling.seed == 42u; });
    expect_flag({"--seed", "4294967295"}, [](const RunConfig & c) { return c.sampling.seed == 0xFFFFFFFFu; });
    expect_flag({"--presence-penalty", "1.5"}, [](const RunConfig & c) { return c.sampling.presence_penalty == 1.5f; });
    expect_flag({"--frequency-penalty", "-0.5"},
                [](const RunConfig & c) { return c.sampling.frequency_penalty == -0.5f; });
    expect_flag({"--repeat-penalty", "1.05"}, [](const RunConfig & c) { return c.sampling.repeat_penalty == 1.05f; });
    expect_flag({"--repeat-last-n", "-1"}, [](const RunConfig & c) { return c.sampling.penalty_last_n == -1; });
    expect_flag({"--mtp"}, [](const RunConfig & c) { return c.spec.source == DraftSource::mtp; });
    expect_flag({"--mtp-head-on-devices"}, [](const RunConfig & c) { return c.spec.mtp_head_on_devices; });
    expect_flag({"--ngram"}, [](const RunConfig & c) { return c.spec.source == DraftSource::ngram; });
    expect_flag({"--drafter"}, [](const RunConfig & c) { return c.spec.source == DraftSource::drafter; });
    expect_flag({"--drafter-file", "d.gguf"}, [](const RunConfig & c) { return c.spec.drafter_file == "d.gguf"; });
    expect_flag({"--drafter-on-devices"}, [](const RunConfig & c) { return c.spec.drafter_on_devices; });
    expect_flag({"--drafter-on-devices", "--no-drafter-on-devices"},
                [](const RunConfig & c) { return !c.spec.drafter_on_devices; });
    expect_flag({"--draft-device", "CUDA1"}, [](const RunConfig & c) { return c.spec.draft_device == "CUDA1"; });
    expect_flag({"--draft", "5"}, [](const RunConfig & c) { return c.spec.draft_max == 5; });
    expect_flag({"--draft-graphs"}, [](const RunConfig & c) { return c.spec.draft_graphs; });
    expect_flag({"--mtp-p-min", "0.6"}, [](const RunConfig & c) { return c.spec.draft_p_min == 0.6f; });
    expect_flag({"--ngram-min-match", "4"}, [](const RunConfig & c) { return c.spec.ngram_min_match == 4; });
    expect_flag({"--ngram-max-match", "16"}, [](const RunConfig & c) { return c.spec.ngram_max_match == 16; });
    expect_flag({"--chatml"}, [](const RunConfig & c) { return c.chatml; });
    expect_flag({"--no-think"}, [](const RunConfig & c) { return !c.think; });
    expect_flag({"--think"}, [](const RunConfig & c) { return c.think; });
    // Reasoning effort is the template's word, forwarded as typed: the table holds no list of levels.
    expect_flag({"--reasoning-effort", "xhigh"}, [](const RunConfig & c) { return c.reasoning_effort == "xhigh"; });
    expect_flag({"--reasoning-effort", "a-level-no-model-has"},
                [](const RunConfig & c) { return c.reasoning_effort == "a-level-no-model-has"; });
    expect_flag({"--reasoning-budget", "256"}, [](const RunConfig & c) { return c.reasoning_budget == 256; });
    expect_flag({"--reasoning-budget", "0"}, [](const RunConfig & c) { return c.reasoning_budget == 0; });
    expect_flag({"--reasoning-budget", "-1"}, [](const RunConfig & c) { return c.reasoning_budget == -1; });
    expect_reject({"--reasoning-budget", "lots"});
    {
        const RunConfig d;
        check(d.reasoning_effort.empty() && d.reasoning_budget == -1,
              "reasoning: no effort passed and no budget by default");
        const ParamDesc * effort = find_param("reasoning-effort");
        const ParamDesc * budget = find_param("reasoning-budget");
        check(effort && effort->group == ParamGroup::Generation && effort->scope == ParamScope::Request &&
                  effort->type == ParamType::Text && effort->choices.empty(),
              "reasoning-effort: a free per-request text row of Generation, with no list of levels");
        check(budget && budget->group == ParamGroup::Generation && budget->scope == ParamScope::Request &&
                  budget->bounded && budget->min == RunConfig::reasoning_budget_unlimited,
              "reasoning-budget: a per-request row of Generation bounded below by -1");
        RunConfig below;
        below.model_path = "x.gguf";
        below.reasoning_budget = -2;
        check(validate(below).ok == false, "reasoning-budget: below -1 is refused");
        below.reasoning_budget = -1;
        check(validate(below).ok, "reasoning-budget: -1 is accepted");
        // The two words the engine reads as off; every other value is the template's and turns thinking on.
        check(reasoning_effort_off("none") && reasoning_effort_off("off") && !reasoning_effort_off("low") &&
                  !reasoning_effort_off(""),
              "reasoning effort: none and off mean off, nothing else does");
        check(!think_with_effort(true, "none") && !think_with_effort(true, "off") && think_with_effort(false, "high") &&
                  think_with_effort(false, "xhigh") && think_with_effort(true, "") && !think_with_effort(false, ""),
              "reasoning effort: off values turn thinking off, others on, empty keeps the switch");
    }
    expect_flag({"--moe-stream"}, [](const RunConfig & c) { return c.moe.enabled; });
    expect_flag({"--cache-mb", "auto"}, [](const RunConfig & c) { return c.moe.cache_auto && c.moe.cache_mb == 0; });
    expect_flag({"--cache-mb", "2000"},
                [](const RunConfig & c) { return !c.moe.cache_auto && c.moe.cache_mb == 2000; });
    expect_flag({"--cache-mb", "0"}, [](const RunConfig & c) { return !c.moe.cache_auto && c.moe.cache_mb == 0; });
    expect_flag({"--cache-floor-mb", "1024"}, [](const RunConfig & c) { return c.moe.cache_floor_mb == 1024; });
    expect_flag({"--cache-ceil-mb", "3000"}, [](const RunConfig & c) { return c.moe.cache_ceil_mb == 3000; });
    expect_flag({"--io-threads", "2"}, [](const RunConfig & c) { return c.moe.io_threads == 2; });
    expect_flag({"--no-odirect"}, [](const RunConfig & c) { return !c.moe.o_direct; });
    expect_flag({"--release-mmap"}, [](const RunConfig & c) { return c.moe.release_mmap; });
    expect_flag({"--row-stream"}, [](const RunConfig & c) { return c.moe.row_stream; });
    expect_flag({"--row-stream-mb", "32"}, [](const RunConfig & c) { return c.moe.row_stream_mb == 32; });
    expect_flag({"--dense-weights", "mmap"},
                [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Mmap; });
    expect_flag({"--dense-weights", "warm"},
                [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Warmed; });
    expect_flag({"--dense-weights", "anon"},
                [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Anonymous; });
    expect_flag({"--dense-weights", "pinned"},
                [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Pinned; });
    expect_flag({"--dense-weights", "ahwb"},
                [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Pinned; });
    expect_flag({"--no-warm-dense"}, [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Mmap; });
    expect_flag({"--dense-weights", "mmap", "--dense-odirect"},
                [](const RunConfig & c) { return c.moe.dense_weights == DenseWeightsMode::Anonymous; });
    expect_flag({"--load-all"}, [](const RunConfig & c) { return c.moe.load_all; });
    expect_flag({"--llama-debug"}, [](const RunConfig & c) { return c.llama_debug_log; });
    expect_flag({"--force-cache"}, [](const RunConfig & c) { return c.moe.force_cache; });
    expect_flag({"--overlap"}, [](const RunConfig & c) { return c.moe.overlap; });
    expect_flag({"--no-overlap"}, [](const RunConfig & c) { return !c.moe.overlap; });
    expect_flag({"--io-two-wave"}, [](const RunConfig & c) { return c.moe.io_two_wave; });
    expect_flag({"--prefetch", "2"}, [](const RunConfig & c) { return c.moe.prefetch_layers == 2; });
    expect_flag({"--prefetch-sync"}, [](const RunConfig & c) { return c.moe.prefetch_sync; });
    expect_flag({"--drop-cold-experts", "0.75"}, [](const RunConfig & c) { return c.moe.drop_cold_frac == 0.75f; });
    expect_flag({"--expert-substitute", "0.15"}, [](const RunConfig & c) { return c.moe.substitute_lambda == 0.15f; });
    expect_flag({"--drop-no-renorm"}, [](const RunConfig & c) { return !c.moe.drop_renorm; });
    expect_flag({"--drop-in-prefill"}, [](const RunConfig & c) { return c.moe.drop_prefill; });
    expect_flag({"--route-ahead", "2"}, [](const RunConfig & c) { return c.moe.route_ahead == 2; });
    expect_flag({"--predict-log"}, [](const RunConfig & c) { return c.moe.predict_log; });
    expect_flag({"--predict-prefetch"}, [](const RunConfig & c) { return c.moe.predict_prefetch; });
    expect_flag({"--predict-spec-max", "0"}, [](const RunConfig & c) { return c.moe.predict_spec_max == 0; });
    // The planner's placement knobs, carried by the table so an applied plan keeps them.
    expect_flag({"--gpu-layers", "12"}, [](const RunConfig & c) { return c.n_gpu_layers == 12; });
    expect_flag({"--devices", "cpu"}, [](const RunConfig & c) { return c.device_use == bmoe::DeviceUse::CpuOnly; });
    expect_flag({"--dense-mapped", "token_embd.weight;per_layer_token_embd.weight"}, [](const RunConfig & c) {
        return c.moe.dense_mapped == std::vector<std::string>{"token_embd.weight", "per_layer_token_embd.weight"};
    });
    expect_flag({"--tensor-overrides", "blk\\.1\\..*_exps;blk\\.2\\..*_exps"}, [](const RunConfig & c) {
        return c.buft_overrides.size() == 2 && c.buft_overrides[1] == "blk\\.2\\..*_exps";
    });
    {
        RunConfig c;
        c.buft_overrides = {"a", "b.*"};
        c.n_gpu_layers = 3;
        expect_roundtrip("placement knobs", c);
    }

    // Flags the table must NOT claim: they belong to the front-end, not to a run's configuration.
    for (const char * f : {"-p", "--prompt", "--progress", "--session", "--csv", "--route-trace", "--compute-trace",
                           "--compute-trace-layers", "--io-trace", "--ppl", "--help", "--version"}) {
        RunConfig c;
        check(!apply_flag(c, f, "x").matched, std::string("front-end flag ") + f + " is not in the table");
    }

    // Malformed values are errors, not atoi()'s silent 0.
    expect_reject({"--threads", "4x"});
    expect_reject({"--threads", "abc"});
    expect_reject({"--threads"});
    expect_reject({"--cache-mb", "big"});
    expect_reject({"--dense-weights", "foo"});
    expect_reject({"--temp", "hot"});
    expect_reject({"--seed", "-1"});
    expect_reject({"--seed", "4294967296"});

    // ── 3. to_args() reads back into the config it came from ─────────────────────────
    expect_roundtrip("defaults", RunConfig{});
    {
        RunConfig c;
        c.model_path = "models/q.gguf";
        c.n_ctx = 4096;
        c.n_threads = 8;
        c.think = false;
        c.chatml = true;
        c.moe.enabled = true;
        c.moe.cache_auto = true;
        c.moe.cache_ceil_mb = 3000;
        c.moe.overlap = true;
        c.moe.o_direct = false;
        c.moe.dense_weights = DenseWeightsMode::Pinned;
        c.moe.release_mmap = true;
        expect_roundtrip("streaming app-like", c);
    }
    {
        RunConfig c;
        c.sampling.temp = 0.7f;
        c.sampling.top_p = 0.9f;
        c.sampling.seed = 7;
        c.moe.enabled = true;
        c.moe.cache_mb = 2500;
        c.moe.drop_cold_frac = 0.75f;
        c.moe.drop_renorm = false;
        c.moe.substitute_lambda = 0.15f;
        c.n_expert_used = 6;
        expect_roundtrip("sampling + lossy", c);
    }
    {
        RunConfig c;
        c.spec.source = DraftSource::ngram;
        c.spec.draft_max = 4;
        c.spec.ngram_min_match = 2;
        c.spec.ngram_max_match = 20;
        c.n_ubatch = 128;
        c.moe.enabled = true;
        c.moe.predict_prefetch = true;
        c.moe.predict_spec_max = 0;
        c.moe.row_stream = true;
        c.moe.row_stream_mb = 16;
        expect_roundtrip("speculation + prefetch", c);
    }
    {
        RunConfig c;
        c.moe.enabled = true;
        c.trial.threads = {6, 10};
        c.trial.overlap = true;
        c.trial.window_tokens = 4;
        expect_roundtrip("knob trial", c);
    }
    expect_flag({"--trial-threads", "6,10"},
                [](const RunConfig & c) { return c.trial.threads == std::vector<int>({6, 10}); });
    expect_flag({"--trial-threads", "12"},
                [](const RunConfig & c) { return c.trial.threads == std::vector<int>({12}); });
    expect_flag({"--trial-overlap"}, [](const RunConfig & c) { return c.trial.overlap; });
    expect_flag({"--trial-device-answer", "GPU0"}, [](const RunConfig & c) { return c.trial.answer_device == "GPU0"; });
    expect_flag({"--trial-answer-mix", "13.5"},
                [](const RunConfig & c) { return std::fabs(c.trial.answer_prompt_per_token - 13.5f) < 1e-6f; });
    expect_reject({"--trial-threads", "6,"});
    expect_reject({"--trial-threads", "6,,8"});
    expect_reject({"--trial-threads", "x"});
    {
        // Deprecated switches parse but are never emitted.
        RunConfig c;
        c.moe.dense_weights = DenseWeightsMode::Mmap;
        const std::vector<std::string> args = to_args(c);
        check(join(args) == "--dense-weights mmap", "to_args prefers --dense-weights over the deprecated alias");
    }
    {
        // A former spelling still parses, and is written back under the current one.
        RunConfig c;
        std::string err;
        const ParamDesc * d = find_param("dense-weights");
        check(d && d->set(c, "ahwb", err) && d->get(c) == "pinned",
              "dense-weights: the former 'ahwb' reads as pinned and is written back as 'pinned'");
        bool listed = false;
        for (const ParamChoice & ch : d->choices)
            listed = listed || ch.value == "ahwb";
        check(!listed, "dense-weights: the former spelling is not offered as a choice");
    }

    // ── flag_spelling: what prose tells a person to type ─────────────────────────────
    {
        check(flag_spelling("ubatch") == "--ubatch", "flag_spelling names the flag that takes a value");
        check(flag_spelling("ctx-size", "4096") == "--ctx-size 4096", "flag_spelling spells a flag with its value");
        check(flag_spelling("overlap", "true") == "--overlap", "flag_spelling prefers the switch that says the value");
        check(flag_spelling("overlap", "false") == "--no-overlap",
              "flag_spelling spells the off switch where there is one");
        check(flag_spelling("no-such-knob", "1").empty(), "flag_spelling is empty for a key the table lacks");
        // Every spelling the planner's rationale prints must parse back to the value it names.
        const std::pair<const char *, const char *> named[] = {
            {"ctx-size", "4096"}, {"release-mmap", "true"},    {"overlap", "true"},  {"moe-stream", "true"},
            {"ubatch", "256"},    {"prefill-device", "accel"}, {"overlap", "false"},
        };
        for (const auto & kv : named) {
            std::vector<std::string> argv;
            std::istringstream words(flag_spelling(kv.first, kv.second));
            for (std::string w; words >> w;)
                argv.push_back(w);
            RunConfig c;
            std::string err;
            const bool ok = !argv.empty() && parse(c, argv, err);
            check(ok && find_param(kv.first)->get(c) == kv.second,
                  std::string("flag_spelling(") + kv.first + ", " + kv.second + ") parses back: " + join(argv));
        }
    }

    // ── name_params: one engine message, a flag for the CLI and a label for a form ───
    {
        const std::string msg = "{ubatch} (4096) is wider than {ctx-size} (2048)";
        check(name_params(msg, ParamNames::Flags) == "--ubatch (4096) is wider than --ctx-size (2048)",
              "name_params renders flags");
        check(name_params(msg, ParamNames::Labels) == "\"Batch width\" (4096) is wider than \"Context\" (2048)",
              "name_params renders labels");
        check(name_params("{overlap} needs {moe-stream}", ParamNames::Flags) == "--overlap needs --moe-stream",
              "name_params names a switch-only row by its switch");
        check(name_params("it needs {spec=mtp}", ParamNames::Flags) == "it needs --mtp",
              "name_params spells a value as the switch that says it");
        check(name_params("it needs {spec=mtp}", ParamNames::Labels) ==
                  "it needs \"Speculative drafts\" set to MTP head",
              "name_params shows a value by its choice label");
        check(name_params("{cache-mb=auto}", ParamNames::Flags) == "--cache-mb auto",
              "name_params spells a flag with its value");
        check(name_params("{overlap=true}", ParamNames::Labels) == "\"Overlap I/O\" set to on",
              "name_params shows a switch's value as on/off");
        const std::string plain = "{\"a\":1} {no-such-knob} {ubatch";
        check(name_params(plain, ParamNames::Flags) == plain && name_params(plain, ParamNames::Labels) == plain,
              "name_params leaves braces that name no parameter untouched");
        check(name_params("{{ubatch}}", ParamNames::Flags) == "{--ubatch}", "name_params finds a key inside braces");
        check(name_params("", ParamNames::Labels).empty(), "name_params of nothing is nothing");
    }

    // ── where it runs ────────────────────────────────────────────────────────────────
    {
        RunConfig c;
        std::string err;
        const ParamDesc * devices = find_param("devices");
        check(devices->set(c, "GPU0,GPU1", err) && c.device_use == DeviceUse::All &&
                  c.device_list == std::vector<std::string>{"GPU0", "GPU1"} && devices->get(c) == "GPU0,GPU1",
              "devices by name are every device, on those only");
        check(devices->set(c, "cpu", err) && c.device_use == DeviceUse::CpuOnly && devices->get(c) == "cpu",
              "devices: cpu is the CPU alone");
        RunConfig a;
        check(devices->set(a, "all", err) && devices->get(a) == "all", "devices: all without names reads all");
        check(!devices->set(a, "GPU0,", err) && !devices->set(a, ",GPU0", err) && a.device_use == DeviceUse::All,
              "devices: an empty name is refused");
        const ParamDesc * prompt = find_param("prefill-device");
        RunConfig p;
        check(prompt->set(p, "NPU0", err) && p.prefill.device == "NPU0", "prefill-device takes a device");
        check(prompt->set(p, "CPU", err) && p.prefill.device.empty() && !p.prefill.enabled(),
              "prefill-device: cpu is no device");
        check(prompt->set(p, "cpu", err) && p.prefill.device.empty(), "prefill-device: cpu in any case");
        check(prompt->get(p) == "cpu" && prompt->get(RunConfig{}) == "cpu", "prefill-device: none reads as cpu");
        check(devices->device_choices == DeviceChoices::Answer && prompt->device_choices == DeviceChoices::Prompt &&
                  devices->group == ParamGroup::Devices && prompt->group == ParamGroup::Devices && prompt->form,
              "the two roles are offered together, on the form");
    }

    // ── schema ───────────────────────────────────────────────────────────────────────
    {
        const std::string js = params_json(RunConfig{});
        bool all = js.size() > 2 && js.front() == '[' && js.back() == ']';
        for (const ParamDesc & d : params())
            all &= js.find("\"key\":\"" + d.key + "\"") != std::string::npos;
        check(all, "params_json lists every key");
        // Every group a form shows has a title and a line of help, and its place in the form is its
        // own (`group_order`), not where its first row happens to sit in the table.
        bool described = true;
        for (const ParamDesc & d : params()) {
            described &= *param_group_label(d.group) && *param_group_help(d.group);
            described &= js.find("\"group_order\":" + std::to_string((int) d.group)) != std::string::npos;
        }
        check(described, "params_json gives every group a label, a help line and an order");
        check(js.find("\"group_read_only\":true") != std::string::npos, "params_json marks a group a form only shows");
        RunConfig c;
        c.moe.cache_auto = true;
        check(params_json(c).find("\"default\":\"auto\"") != std::string::npos, "params_json takes caller defaults");
        check(config_json(RunConfig{}).find("\"moe-stream\":false") != std::string::npos, "config_json types bools");
        // Every number and switch a person may set says what more and less of it do, in a short line each,
        // and every number, text and choice but a free list offers a menu: a form asks nobody to guess.
        {
            constexpr size_t k_effect_words_max = 16;
            for (const ParamDesc & d : params()) {
                if (param_group_read_only(d.group) && d.type == ParamType::Path) continue;
                const bool numeric = d.type == ParamType::Int || d.type == ParamType::Float;
                if (!numeric && d.type != ParamType::Bool) continue;
                check(!d.more.empty() && !d.less.empty(), d.key + ": says what more and less of it do");
                check(words(d.more) <= k_effect_words_max && words(d.less) <= k_effect_words_max,
                      d.key + ": each effect is at most " + std::to_string(k_effect_words_max) + " words");
                if (numeric) check(!d.picks.empty(), d.key + ": a number offers values to pick");
                for (const std::string & v : d.picks) {
                    RunConfig c;
                    std::string err;
                    check(d.set(c, v, err) && d.get(c) == v, d.key + ": pick " + v + " is a value of it " + err);
                }
            }
        }
        // ParamDevice: name, description, is_cpu, physical_id, backend, preferred, verdict, verdict_why.
        const auto row_of = [](const std::string & j, const std::string & key) {
            const size_t at = j.find("{\"key\":\"" + key + "\"");
            return j.substr(at, j.find("\"default\"", at) - at);
        };
        const auto on = [](std::vector<ParamDevice> devices) {
            ParamMachine m;
            m.devices = std::move(devices);
            return params_json(RunConfig{}, m);
        };
        const auto has = [](const std::string & row, const std::string & value, const std::string & label) {
            return row.find("{\"value\":\"" + value + "\",\"label\":\"" + label + "\"") != std::string::npos;
        };
        // A menu leaves out what the machine does not have: threads past its own, memory past its size.
        {
            ParamMachine m;
            m.threads = 8;
            m.memory_bytes = 8ull << 30;
            const std::string j = params_json(RunConfig{}, m);
            const std::string threads = row_of(j, "threads"), cache = row_of(j, "cache-mb");
            check(has(threads, "8", "8") && !has(threads, "12", "12"), "threads: up to the machine's");
            check(has(cache, "0", "off") && has(cache, "4096", "4 GiB") && !has(cache, "8192", "8 GiB"),
                  "cache-mb: sizes under the machine's memory, 0 by its word");
            check(threads.find("\"custom\":true") != std::string::npos, "a number may also be typed");
            check(threads.find("\"automatic_label\":\"Automatic\"") != std::string::npos &&
                      row_of(j, "temp").find("\"automatic_label\":\"Default\"") != std::string::npos,
                  "the machine's rows go back to Automatic, the answer's to Default");
            check(row_of(j, "overlap").find("\"effects\":[{\"label\":\"On\"") != std::string::npos &&
                      threads.find("\"effects\":[{\"label\":\"Higher\"") != std::string::npos,
                  "a switch says what on and off do, a number what higher and lower do");
        }
        // With the machine's devices, the rows that name them choose among them; without them (the CLI's
        // --describe-params) they read as the table has them.
        const std::vector<ParamDevice> machine = {{"CPU", "Some Processor 9000", true, "", "CPU"},
                                                  {"GPU0", "A graphics card", false, "", "Vulkan"},
                                                  {"NPU0", "An NPU", false, "", "NPUX"}};
        const std::string dj = on(machine);
        const std::string devices_row = row_of(dj, "devices");
        const std::string prompt_row = row_of(dj, "prefill-device");
        check(devices_row.find("\"type\":\"choice\"") != std::string::npos &&
                  devices_row.find("\"multiple\":true,\"empty_value\":\"cpu\",\"empty_label\":\"Processor only: Some "
                                   "Processor 9000\"") != std::string::npos &&
                  has(devices_row, "GPU0", "A graphics card, Vulkan") && has(devices_row, "NPU0", "An NPU, NPUX") &&
                  devices_row.find("GPU0,NPU0") == std::string::npos &&
                  devices_row.find("\"custom\"") == std::string::npos,
              "the answer's row ticks any of two cards, the processor alone with none");
        // The prompt's "no device" is the answer's devices, not "the processor": cards that hold layers
        // read the prompt.
        check(has(prompt_row, "cpu", "Same as writing the answer") && has(prompt_row, "NPU0", "An NPU, NPUX") &&
                  prompt_row.find("\"value\":\"CPU\"") == std::string::npos &&
                  prompt_row.find("\"multiple\"") == std::string::npos,
              "the prompt's row lists the devices one at a time, no device as the answer's");
        // A processor that names itself no more than its backend does is "Processor".
        const std::string one =
            row_of(on({{"CPU", "CPU", true, "", "CPU"}, {"GPU0", "A card", false, "", "Metal"}}), "devices");
        check(has(one, "cpu", "Processor only") && has(one, "GPU0", "Processor and A card, Metal") &&
                  one.find("\"multiple\"") == std::string::npos,
              "one card is a menu, and a processor with no name of its own is the processor");
        // One card two backends drive is listed once for each; two of one model are numbered in
        // registration order, and its entries say they are one card, the backend the plan keeps first.
        const std::vector<ParamDevice> one_card = {{"CPU", "CPU", true, "", "CPU"},
                                                   {"CUDA0", "Card X", false, "0000:01:00.0", "CUDA"},
                                                   {"Vulkan0", "Card X", false, "0000:01:00.0", "Vulkan"}};
        const std::string shared = row_of(on(one_card), "prefill-device");
        check(has(shared, "CUDA0", "Card X, CUDA") && has(shared, "Vulkan0", "Card X, Vulkan"),
              "a card two backends drive is listed by each");
        check(row_of(on(one_card), "devices").find("\"multiple\"") == std::string::npos,
              "one card's two backends are not two cards");
        std::vector<ParamDevice> two = {{"CPU", "CPU", true, "", "CPU"},
                                        {"CUDA0", "Card X", false, "0000:01:00.0", "CUDA"},
                                        {"CUDA1", "Card X", false, "0000:02:00.0", "CUDA"},
                                        {"Vulkan0", "Card X", false, "0000:01:00.0", "Vulkan"},
                                        {"Vulkan1", "Card X", false, "0000:02:00.0", "Vulkan"}};
        const std::string twins = row_of(on(two), "devices");
        check(has(twins, "CUDA0", "Card X (1), CUDA") && has(twins, "CUDA1", "Card X (2), CUDA") &&
                  twins.find("{\"value\":\"Vulkan0\",\"label\":\"Card X (1), Vulkan\",\"card\":\"1\"}") !=
                      std::string::npos &&
                  twins.find("{\"value\":\"CUDA1\",\"label\":\"Card X (2), CUDA\",\"card\":\"2\"}") !=
                      std::string::npos,
              "two cards of one model are told apart, each once per backend");
        two[4].preferred = true;
        const std::string kept = row_of(on(two), "devices");
        check(kept.find("\"Vulkan1\"") < kept.find("\"CUDA1\"") && kept.find("\"CUDA0\"") < kept.find("\"Vulkan0\""),
              "a card's entries start with the backend the plan keeps for it");
        // A plan's finding against a device goes beside its choice, in the server's words.
        std::vector<ParamDevice> refused = machine;
        refused[1].verdict = "Wrong results";
        refused[1].verdict_why = "Its results did not match the host's.";
        check(row_of(on(refused), "devices")
                      .find("\"label\":\"A graphics card, Vulkan\",\"verdict\":{\"badge\":"
                            "\"Wrong results\",\"why\":\"Its results did not match the host's.\"}}") !=
                  std::string::npos,
              "a plan's verdict goes beside the device's choice");
        // The rows that name devices one by one: the list llama.cpp may use, a draft's or a check's one.
        {
            const std::string list = row_of(on(one_card), "device-list");
            check(list.find("\"multiple\":true,\"empty_value\":\"\",\"empty_label\":\"Every device it finds\"") !=
                          std::string::npos &&
                      list.find("\"card\"") == std::string::npos && has(list, "CUDA0", "Card X, CUDA") &&
                      has(list, "Vulkan0", "Card X, Vulkan") && list.find("\"value\":\"CPU\"") == std::string::npos,
                  "device-list: every backend's device, none meaning every device");
            for (const char * key : {"draft-device", "trial-device-answer"}) {
                const std::string r = row_of(on(one_card), key);
                check(r.find("\"choices\":[{\"value\":\"\",\"label\":\"") != std::string::npos &&
                          has(r, "CPU", "Processor") && has(r, "Vulkan0", "Card X, Vulkan"),
                      std::string(key) + ": one device by name, or none first");
            }
            check(row_of(js, "draft-device").find("\"type\":\"text\"") != std::string::npos,
                  "draft-device without the machine's devices stays text");
        }
        // The words a plan's lanes are named by are the rows' own.
        const std::vector<ParamChoice> labels = device_labels(one_card);
        bool cpu_named = false;
        int backends_named = 0;
        for (const ParamChoice & l : labels) {
            cpu_named = cpu_named || (l.value == "CPU" && l.label == "Processor");
            backends_named += (l.value == "CUDA0" && l.label == "Card X, CUDA") ||
                              (l.value == "Vulkan0" && l.label == "Card X, Vulkan");
        }
        check(cpu_named && backends_named == 2, "device_labels names the processor and each backend of a card");
        // What a form stores for a subset of them reads back as that subset.
        {
            const ParamDesc * dv = find_param("devices");
            RunConfig c;
            std::string err;
            check(dv->set(c, "CUDA1", err) && dv->get(c) == "CUDA1" &&
                      c.device_list == std::vector<std::string>{"CUDA1"},
                  "devices: one ticked card round-trips");
            check(dv->set(c, "CUDA0,CUDA1", err) && dv->get(c) == "CUDA0,CUDA1",
                  "devices: two ticked cards round-trip");
            RunConfig none;
            check(dv->set(none, "cpu", err) && dv->get(none) == "cpu", "devices: none ticked is the processor alone");
        }
        check(params_json(RunConfig{}, ParamMachine{}) == js, "params_json with no machine is params_json");
        // A row that names a file lists the ones of its kind by their names, and offers to pick another.
        {
            ParamMachine m;
            m.files = {{CompanionKind::Drafter, "/m/one.gguf"},
                       {CompanionKind::DraftHead, "/m/head.gguf"},
                       {CompanionKind::Drafter, "C:\\m\\two.gguf"}};
            const std::string j = params_json(RunConfig{}, m);
            const std::string row = row_of(j, "drafter-file");
            check(row.find("\"label\":\"one.gguf\"") != std::string::npos &&
                      row.find("\"label\":\"two.gguf\"") != std::string::npos &&
                      row.find("head.gguf") == std::string::npos && row.find("\"file\":true") != std::string::npos &&
                      row.find("\"custom\"") == std::string::npos,
                  "a file row lists the files of its kind");
            check(row_of(js, "drafter-file").find("\"file\":true") != std::string::npos &&
                      row_of(js, "drafter-file").find("\"choices\"") == std::string::npos,
                  "a file row with none found still offers to pick one");
        }
        // A number or bool row's value goes into the JSON bare, so one whose value is not of its type
        // (a text field left at the default Int, #651) breaks the whole answer and every settings form
        // with it.
        bool typed = true;
        for (const ParamDesc & d : params()) {
            const std::string v = d.get(RunConfig{});
            bool ok = true;
            if (d.type == ParamType::Bool) {
                ok = v == "true" || v == "false";
            } else if (d.type == ParamType::Int || d.type == ParamType::Float) {
                char * end = nullptr;
                ok = v == "auto" || (!v.empty() && (std::strtod(v.c_str(), &end), *end == '\0'));
            }
            if (!ok) {
                std::fprintf(stderr, "  %s has the value '%s', not one of its type\n", d.key.c_str(), v.c_str());
                typed = false;
            }
        }
        check(typed, "params_json writes a number or bool row only with a value of its type");
    }

    // Every group says where a front-end shows it, and only a machine group names a part of the
    // machine: a front-end places and pictures the groups from these alone, never from their names.
    for (const ParamDesc & d : params()) {
        const std::string place = param_group_place(d.group);
        const std::string part = param_group_part(d.group);
        check(place == "answer" || place == "machine", d.key + ": its group has a place");
        check(part.empty() || place == "machine", d.key + ": only a machine group names a part");
        check(part.empty() || part == "compute" || part == "memory" || part == "storage", d.key + ": a known part");
    }
    check(std::string(param_group_place(find_param("threads")->group)) == "machine",
          "the compute threads are the machine's, not the answer's");

    if (failures) {
        std::printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("\nall parameter-table checks passed (%zu parameters)\n", params().size());
    return 0;
}
