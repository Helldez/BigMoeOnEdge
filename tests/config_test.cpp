// Unit tests for validate() (core/src/config.cpp) — the pure config-consistency gate.
//
// config.h has long advertised validate() as "unit-tested without the native backend"; this is
// that test. It needs no model and no llama.cpp, so it runs unconditionally in ctest. It covers the
// pre-existing rules and the opt-in sampling ranges added in #51.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "bmoe/config.h"
#include "bmoe/params.h"

#include <cctype>
#include <cstdio>
#include <limits>
#include <string>

using namespace bmoe;

static int failures = 0;

// A config that passes validate(): the minimum is a model path. Streaming off, greedy sampling.
static RunConfig ok_base() {
    RunConfig c;
    c.model_path = "model.gguf";
    return c;
}

// A config with MoE streaming on, otherwise valid — the base for the streaming-rule cases.
static RunConfig ok_moe() {
    RunConfig c = ok_base();
    c.moe.enabled = true;
    return c;
}

static void expect_ok(const char * name, const RunConfig & c) {
    ValidationResult r = validate(c);
    if (r.ok) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n  expected ok, got error: %s\n", name, r.error.c_str());
        ++failures;
    }
}

// A rejection is read by whoever set the config: a CLI user who typed flags, or a person in a
// settings form who has never seen one. So the engine names a setting only as a `{key}` placeholder
// the front-end renders (name_params), never as a flag or a field. Returns what is wrong, or empty.
static std::string front_end_neutral(const std::string & msg) {
    std::string bare; // the message with its placeholders taken out
    for (size_t i = 0; i < msg.size(); ++i) {
        if (msg[i] != '{') {
            bare += msg[i];
            continue;
        }
        const size_t close = msg.find('}', i);
        if (close == std::string::npos) return "an unclosed brace";
        const std::string inner = msg.substr(i + 1, close - i - 1);
        const std::string key = inner.substr(0, inner.find('='));
        if (!find_param(key)) return "{" + inner + "} names no parameter";
        bare += ' ';
        i = close;
    }
    if (bare.find("--") != std::string::npos) return "a command-line flag";
    // A field name: a word joined by an underscore (n_ubatch, top_p, cache_mb).
    for (size_t i = 0; i + 2 < bare.size(); ++i)
        if (bare[i + 1] == '_' && std::isalnum((unsigned char) bare[i]) && std::isalnum((unsigned char) bare[i + 2]))
            return "a field name around '" + bare.substr(i > 8 ? i - 8 : 0, 20) + "'";
    return "";
}

static void expect_fail(const char * name, const RunConfig & c) {
    ValidationResult r = validate(c);
    const std::string wrong = r.ok ? "" : front_end_neutral(r.error);
    if (!r.ok && !wrong.empty()) {
        std::printf("[FAIL] %s\n  the message names %s: %s\n", name, wrong.c_str(), r.error.c_str());
        ++failures;
    } else if (!r.ok) {
        std::printf("[PASS] %s (rejected: %s)\n", name, r.error.c_str());
    } else {
        std::printf("[FAIL] %s\n  expected rejection, got ok\n", name);
        ++failures;
    }
}

int main() {
    // Baseline and the pre-existing scalar rules.
    expect_ok("valid minimal config", ok_base());
    {
        RunConfig c = ok_base();
        c.model_path.clear();
        expect_fail("empty model_path", c);
    }
    {
        RunConfig c = ok_base();
        c.n_predict = -1;
        expect_fail("n_predict must not be negative", c);
    }
    {
        RunConfig c = ok_base();
        c.n_threads = 0;
        expect_fail("n_threads must be positive", c);
    }
    {
        RunConfig c = ok_base();
        c.n_ctx = -1;
        expect_fail("n_ctx must be positive", c);
    }
    {
        RunConfig c = ok_base();
        c.n_expert_used = -1;
        expect_fail("n_expert_used must be >= 0", c);
    }

    // Plain ranges come from the parameter table's rows: what a row declares as a run's limit is what
    // validate() enforces, at both ends, and an upper bound the row only offers a form is not one.
    {
        const ParamDesc * io = find_param("io-threads");
        RunConfig c = ok_moe();
        c.moe.io_threads = (int) io->max;
        expect_ok("io-threads at its row's upper bound", c);
        c.moe.io_threads = (int) io->max + 1;
        expect_fail("io-threads above its row's upper bound", c);
        c.moe.io_threads = (int) io->min - 1;
        expect_fail("io-threads below its row's lower bound", c);
    }
    {
        RunConfig c = ok_base();
        c.n_threads = RunConfig::threads_max + 1;
        expect_ok("threads past the form's upper end (threads_max is not a run's limit)", c);
        c.n_ctx = RunConfig::tokens_max + 1;
        expect_ok("ctx-size past the form's upper end (tokens_max is not a run's limit)", c);
    }
    {
        RunConfig c = ok_base();
        c.trial.answer_prompt_per_token = std::numeric_limits<float>::quiet_NaN();
        expect_fail("trial-answer-mix NaN is refused, like every bounded float", c);
    }

    // Streaming rules.
    {
        RunConfig c = ok_base();
        c.moe.overlap = true; // enabled stays false
        expect_fail("overlap requires streaming", c);
    }
    expect_ok("streaming, cache off", ok_moe());
    {
        // The share of a device cache's misses computed on the host: a share, of a cache that exists.
        RunConfig c = ok_base();
        c.moe.device_cache_cpu_share = 0.5f;
        expect_fail("device_cache_cpu_share without a device cache", c);
        c.moe.device_cache_mb = 1024;
        expect_ok("device_cache_cpu_share with a device cache", c);
        RunConfig streamed = c;
        streamed.moe.enabled = true;
        expect_fail("device_cache_cpu_share over streamed experts (not gated)", streamed);
        c.moe.device_cache_cpu_share = MoeStreamConfig::device_cache_cpu_share_max + 0.5f;
        expect_fail("device_cache_cpu_share above 1", c);
        c.moe.device_cache_cpu_share = -0.1f;
        expect_fail("device_cache_cpu_share negative", c);
        c.moe.device_cache_cpu_share = std::numeric_limits<float>::quiet_NaN();
        expect_fail("device_cache_cpu_share NaN", c);
    }
    {
        // The shared-memory device's side: one decision a load, and side 1 with layers on the device.
        RunConfig t = ok_base();
        t.trial.shared_device_side = 0;
        expect_ok("trial shared device, the cores", t);
        t.trial.shared_device_side = 1;
        expect_fail("trial shared device 1 with no layer on a device", t);
        t.n_gpu_layers = 49;
        t.device_split = {{"accel", 49}};
        expect_ok("trial shared device 1, every layer on the device", t);
        RunConfig two = t;
        two.trial.device_tier = 0;
        expect_fail("trial shared device beside the device tier's", two);
        t.trial.shared_device_side = 2;
        expect_fail("trial shared device out of range", t);
    }
    {
        // The draft head's side: one decision a load, side 1 drafting from the model's head, side 0 not.
        RunConfig t = ok_base();
        t.trial.spec_side = 0;
        expect_ok("trial spec, without a draft", t);
        t.trial.spec_side = 1;
        expect_fail("trial spec 1 with no draft armed", t);
        t.spec.source = DraftSource::mtp;
        expect_ok("trial spec 1, the head drafting", t);
        RunConfig zero = t;
        zero.trial.spec_side = 0;
        expect_fail("trial spec 0 with a draft armed", zero);
        RunConfig two = t;
        two.trial.width_side = 1;
        two.trial.width_narrow = 512;
        expect_fail("trial spec beside the width's", two);
        t.trial.spec_side = 2;
        expect_fail("trial spec 2 with the head armed, not a draft model", t);
        RunConfig dm = ok_base();
        dm.spec.source = DraftSource::drafter;
        dm.spec.drafter_file = "drafter.gguf";
        dm.trial.spec_side = 2;
        expect_ok("trial spec 2, a draft model drafting", dm);
        dm.trial.spec_side = 1;
        expect_fail("trial spec 1 with a draft model armed, not the head", dm);
        t.trial.spec_side = 3;
        expect_fail("trial spec out of range", t);
    }
    {
        // The answer check: a model held whole in memory, with layers on a device to compare.
        RunConfig t = ok_base();
        t.trial.answer_device = "accel";
        expect_fail("trial device answer with no layer on a device", t);
        t.n_gpu_layers = 49;
        t.device_split = {{"accel", 49}};
        expect_ok("trial device answer, every layer on the device", t);
        RunConfig timed = t;
        timed.trial.shared_device_side = 1;
        expect_ok("trial device answer on a load that times the device's side", timed);
        RunConfig weighed = timed;
        weighed.trial.answer_prompt_per_token = 13.65f;
        expect_ok("trial device answer that also weighs the two sides it decodes", weighed);
        weighed.trial.answer_prompt_per_token = 0.0f;
        expect_ok("trial device answer weighed on the decode alone", weighed);
        weighed.trial.answer_prompt_per_token = KnobTrialConfig::answer_prompt_per_token_max * 2.0f;
        expect_fail("trial answer mix past its bound", weighed);
        RunConfig unnamed = ok_base();
        unnamed.trial.answer_prompt_per_token = 1.0f;
        expect_fail("trial answer mix with no device to compare", unnamed);
        // The plan's other part (RunConfig::fallback): what the load opens where the model cannot serve
        // from the device it was placed on. A configuration of its own, of the same model, with none
        // behind it.
        RunConfig two = t;
        two.fallback = std::make_shared<const RunConfig>(ok_moe());
        expect_ok("a fallback configuration behind a device whose answers are compared", two);
        RunConfig confirmed = t;
        confirmed.trial.answer_device.clear();
        confirmed.fallback = std::make_shared<const RunConfig>(held_on_cores(confirmed));
        expect_ok("the cores behind a device whose answers were confirmed before", confirmed);
        RunConfig no_device = ok_base();
        no_device.fallback = std::make_shared<const RunConfig>(ok_moe());
        expect_fail("a fallback configuration with no device to fall back from", no_device);
        RunConfig other_model = ok_moe();
        other_model.model_path = "another.gguf";
        two.fallback = std::make_shared<const RunConfig>(other_model);
        expect_fail("a fallback configuration of another model", two);
        RunConfig nested = ok_moe();
        nested.fallback = std::make_shared<const RunConfig>(ok_moe());
        two.fallback = std::make_shared<const RunConfig>(nested);
        expect_fail("a fallback configuration with a fallback of its own", two);
        RunConfig invalid = ok_moe();
        invalid.n_ctx = 0;
        two.fallback = std::make_shared<const RunConfig>(invalid);
        expect_fail("a fallback configuration that is not valid by itself", two);
        // A device expert cache is compared as the device computes with it (the check runs once it is armed).
        RunConfig cached = t;
        cached.moe.device_cache_mb = 2048;
        expect_ok("trial device answer beside a device expert cache", cached);
        RunConfig staged = cached;
        staged.moe.expert_host_buffer = "accel";
        expect_fail("trial device answer beside a staged host copy of the experts", staged);
        RunConfig streamed = ok_moe();
        streamed.n_gpu_layers = 49;
        streamed.trial.answer_device = "accel";
        expect_fail("trial device answer on a streamed model", streamed);
    }
    {
        RunConfig c = ok_moe();
        c.moe.io_threads = MoeStreamConfig::io_threads_max + 1;
        expect_fail("io_threads out of range", c);
    }
    {
        RunConfig c = ok_moe();
        c.moe.cache_mb = MoeStreamConfig::cache_min_mb - 1; // pathological band
        expect_fail("cache_mb in pathological band", c);
        c.moe.force_cache = true;
        expect_ok("cache_mb in band allowed with force_cache", c);
    }
    {
        RunConfig c = ok_moe();
        c.moe.cache_auto = true;
        c.moe.cache_mb = 2048; // both set
        expect_fail("cache_auto and explicit cache_mb are mutually exclusive", c);
    }
    {
        RunConfig c = ok_moe();
        c.moe.prefetch_layers = 2; // cache off
        expect_fail("prefetch requires the cache", c);
        c.moe.cache_mb = MoeStreamConfig::cache_min_mb;
        expect_ok("prefetch allowed with the cache on", c);
    }

    // Route-ahead: needs streaming, bounded, excludes the probe and both prefetchers. It does NOT
    // need the cache — committing the routing is orthogonal to how the committed experts get read.
    {
        RunConfig c = ok_base();
        c.moe.route_ahead = 1; // enabled stays false
        expect_fail("route_ahead requires streaming", c);
    }
    {
        RunConfig c = ok_moe();
        c.moe.route_ahead = 1;
        expect_ok("route_ahead with cache off", c);
        c.moe.route_ahead = MoeStreamConfig::route_ahead_max + 1;
        expect_fail("route_ahead out of range", c);
        c.moe.route_ahead = -1;
        expect_fail("route_ahead negative", c);
    }
    {
        RunConfig c = ok_moe();
        c.moe.route_ahead = 1;
        c.moe.predict_log = true;
        expect_fail("route_ahead excludes predict_log", c);
    }
    {
        RunConfig c = ok_moe();
        c.moe.route_ahead = 1;
        c.moe.cache_mb = MoeStreamConfig::cache_min_mb;
        c.moe.predict_prefetch = true;
        expect_fail("route_ahead excludes predict_prefetch", c);
        c.moe.predict_prefetch = false;
        c.moe.prefetch_layers = 2;
        expect_fail("route_ahead excludes prefetch_layers", c);
        c.moe.prefetch_layers = 0;
        expect_ok("route_ahead with the cache and no predictor", c);
    }
    // A verify decode is several positions wide, and route-ahead declines to commit on every one of
    // them while still paying for the prediction and the early reads — measured, see config.cpp.
    {
        RunConfig c = ok_moe();
        c.moe.route_ahead = 1;
        c.spec.source = DraftSource::mtp;
        expect_fail("route_ahead excludes the MTP draft source", c);
        c.spec.source = DraftSource::ngram;
        expect_fail("route_ahead excludes the n-gram draft source", c);
        c.spec.source = DraftSource::none;
        expect_ok("route_ahead with speculation off", c);
    }
    // A head of its own belongs to the MTP source.
    {
        RunConfig c = ok_base();
        c.spec.mtp_head = "head.gguf";
        expect_fail("an MTP head without --mtp", c);
        c.spec.source = DraftSource::mtp;
        expect_ok("an MTP head with --mtp", c);
    }

    // Sampling ranges — enforced only when temp > 0.
    {
        RunConfig c = ok_base();
        c.sampling.temp = 0.8f;
        c.sampling.top_k = 40;
        c.sampling.top_p = 0.95f;
        expect_ok("valid sampling config", c);
    }
    {
        RunConfig c = ok_base();
        c.sampling.temp = 0.8f;
        c.sampling.top_p = 0.0f;
        expect_fail("top_p must be > 0 when sampling", c);
        c.sampling.top_p = 1.5f;
        expect_fail("top_p must be <= 1 when sampling", c);
    }
    {
        RunConfig c = ok_base();
        c.sampling.temp = 0.8f;
        c.sampling.top_k = -1;
        expect_fail("top_k must be >= 0 when sampling", c);
    }
    {
        // With greedy (temp <= 0) the other knobs are inert, so out-of-range values are still a
        // valid greedy run — the default path must never be rejected on account of sampling fields.
        RunConfig c = ok_base();
        c.sampling.temp = 0.0f;
        c.sampling.top_p = 5.0f;
        c.sampling.top_k = -3;
        expect_ok("out-of-range sampling knobs are inert under greedy", c);
    }
    // The penalties act on greedy decoding too, so their ranges hold at any temperature (#715).
    {
        RunConfig c = ok_base();
        c.sampling.presence_penalty = 1.5f;
        c.sampling.frequency_penalty = -SamplingConfig::penalty_max;
        c.sampling.repeat_penalty = 1.05f;
        c.sampling.penalty_last_n = SamplingConfig::penalty_last_n_ctx;
        expect_ok("penalties under greedy decoding, over the whole context", c);
        c.sampling.presence_penalty = 2.5f;
        expect_fail("a presence penalty above 2 is rejected, greedy or not", c);
        c.sampling.presence_penalty = std::numeric_limits<float>::quiet_NaN();
        expect_fail("a NaN presence penalty is rejected", c);
        c.sampling.presence_penalty = 0.0f;
        c.sampling.frequency_penalty = -2.5f;
        expect_fail("a frequency penalty below -2 is rejected", c);
        c.sampling.frequency_penalty = 0.0f;
        c.sampling.repeat_penalty = 0.0f;
        expect_fail("a repeat penalty of 0 is rejected (the score is divided by it)", c);
        c.sampling.repeat_penalty = 0.0005f;
        expect_fail("a repeat penalty below the floor a request is held to is rejected", c);
        c.sampling.repeat_penalty = 0.001f;
        expect_ok("the floor itself is valid, as for a request", c);
        c.sampling.repeat_penalty = std::numeric_limits<float>::quiet_NaN();
        expect_fail("a NaN repeat penalty is rejected", c);
        c.sampling.repeat_penalty = 1.0f;
        c.sampling.penalty_last_n = -2;
        expect_fail("a penalty window below -1 is rejected", c);
    }

    // Cache-aware expert dropping. The upper bound is not cosmetic: above the uniform share the
    // threshold can exceed every weight in a routing, and a config that can empty a layer must not
    // be accepted just because the implementation happens to guard against it too.
    {
        RunConfig c = ok_base();
        c.moe.enabled = true;
        c.moe.drop_cold_frac = 0.5f;
        expect_fail("dropping without a cache is rejected (nothing to be aware of)", c);

        c.moe.cache_mb = MoeStreamConfig::cache_min_mb;
        c.moe.drop_cold_frac = 0.0f;
        expect_ok("dropping off is the default and valid", c);
        c.moe.drop_cold_frac = 0.5f;
        expect_ok("a threshold below the uniform share is valid", c);
        c.moe.drop_cold_frac = 1.0f;
        expect_ok("the uniform share itself is valid", c);
        c.moe.drop_cold_frac = 1.01f;
        expect_fail("a threshold above the uniform share is rejected", c);
        c.moe.drop_cold_frac = -0.1f;
        expect_fail("a negative threshold is rejected", c);
        // NaN compares false against everything, so a plain min/max pair would wave it through —
        // and it would also skip the cache_on requirement above for the same reason.
        c.moe.drop_cold_frac = std::numeric_limits<float>::quiet_NaN();
        expect_fail("a NaN threshold is rejected", c);
    }

    // Cache-aware substitution: the same shape of contract as dropping — it needs a cache to have
    // residency to prefer, and a margin outside [0, 1] has no meaning.
    {
        RunConfig c = ok_base();
        c.moe.enabled = true;
        c.moe.substitute_lambda = 0.15f;
        expect_fail("substitution without a cache is rejected (nothing resident to prefer)", c);

        c.moe.cache_mb = MoeStreamConfig::cache_min_mb;
        c.moe.substitute_lambda = 0.0f;
        expect_ok("substitution off is the default and valid", c);
        c.moe.substitute_lambda = 0.15f;
        expect_ok("a margin inside the range is valid", c);
        c.moe.substitute_lambda = 1.0f;
        expect_ok("the full range is valid", c);
        c.moe.substitute_lambda = 1.01f;
        expect_fail("a margin above the full range is rejected", c);
        c.moe.substitute_lambda = -0.1f;
        expect_fail("a negative margin is rejected", c);
        c.moe.substitute_lambda = std::numeric_limits<float>::quiet_NaN();
        expect_fail("a NaN margin is rejected", c);
    }

    // n_ubatch: 0 follows the context; a value above it would reserve compute buffers for a batch
    // that cannot occur, which inverts the memory saving the knob exists for.
    {
        RunConfig c = ok_base();
        expect_ok("n_ubatch 0 (follow the context) is the default and valid", c);
        c.n_ubatch = 512;
        expect_ok("an n_ubatch below n_ctx is valid", c);
        c.n_ubatch = c.n_ctx;
        expect_ok("an n_ubatch equal to n_ctx is valid", c);
        c.n_ubatch = c.n_ctx + 1;
        expect_fail("an n_ubatch above n_ctx is rejected", c);
        c.n_ubatch = -1;
        expect_fail("a negative n_ubatch is rejected", c);
    }

    // graph_width: the one place 0 becomes a width (#566). As wide as the context up to
    // ubatch_auto_max; a set n_ubatch is the caller's, never widened past the context.
    {
        auto width_is = [](const char * name, int n_ctx, int n_ubatch, int want) {
            RunConfig c = ok_base();
            c.n_ctx = n_ctx;
            c.n_ubatch = n_ubatch;
            if (c.graph_width() == want) {
                std::printf("[PASS] %s\n", name);
            } else {
                std::printf("[FAIL] %s\n  expected %d, got %d\n", name, want, c.graph_width());
                ++failures;
            }
        };
        const int cap = RunConfig::ubatch_auto_max;
        width_is("0 under the bound follows the context", 4096, 0, 4096);
        width_is("0 at the bound follows the context", cap, 0, cap);
        width_is("0 past the bound stops at it", 32768, 0, cap);
        width_is("a set width is kept", 32768, 512, 512);
        width_is("a set width past the bound is the caller's", 32768, 16384, 16384);
        width_is("a set width is never wider than the context", 2048, 4096, 2048);

        // An image whose tokens must go in one pass: the default width is never under the most one
        // image takes (graph_width_floor), and only where a projector is configured with a cap.
        auto image_width_is = [](const char * name, const char * mmproj, int image_max, int n_ctx, int n_ubatch,
                                 int want_floor, int want) {
            RunConfig c = ok_base();
            c.mmproj = mmproj;
            c.image_max_tokens = image_max;
            c.n_ctx = n_ctx;
            c.n_ubatch = n_ubatch;
            if (c.graph_width_floor() == want_floor && c.graph_width() == want) {
                std::printf("[PASS] %s\n", name);
            } else {
                std::printf("[FAIL] %s\n  expected floor %d width %d, got %d %d\n", name, want_floor, want,
                            c.graph_width_floor(), c.graph_width());
                ++failures;
            }
        };
        image_width_is("no projector: no image floor", "", 16384, 32768, 0, 0, cap);
        image_width_is("a projector without a cap: no image floor", "p.gguf", 0, 32768, 0, 0, cap);
        image_width_is("an image cap under the default width changes nothing", "p.gguf", 4096, 32768, 0, 4096, cap);
        image_width_is("an image cap past the default width widens the default", "p.gguf", 12000, 32768, 0, 12000,
                       12000);
        image_width_is("the image floor never passes the context", "p.gguf", 20000, 16384, 0, 16384, 16384);
        image_width_is("a set width stays the caller's under the image floor", "p.gguf", 12000, 32768, 1024, 12000,
                       1024);
    }

    // Speculation: valid under any temperature, and the draft width is bounded on both sides.
    // These rules are shared by every draft source, so they are checked against the MTP one.
    {
        RunConfig c = ok_base();
        expect_ok("speculation off is the default and valid", c);
        c.spec.source = DraftSource::mtp;
        expect_ok("speculation on with the default draft width is valid", c);
        c.spec.draft_max = SpecConfig::draft_max_limit;
        expect_ok("the largest allowed draft width is valid", c);
        c.spec.draft_max = SpecConfig::draft_max_limit + 1;
        expect_fail("a draft width above the limit is rejected", c);
        c.spec.draft_max = 0;
        expect_fail("drafting zero tokens is rejected", c);
        c.spec.draft_max = 3;
        // The confidence floor is a probability, so both ends are bounded.
        c.spec.draft_p_min = 0.0f;
        expect_ok("no confidence floor is the default and valid", c);
        c.spec.draft_p_min = 0.6f;
        expect_ok("a confidence floor inside (0,1) is valid", c);
        c.spec.draft_p_min = 1.0f;
        expect_ok("a confidence floor of 1 is valid (draft only what is certain)", c);
        c.spec.draft_p_min = 1.5f;
        expect_fail("a confidence floor above 1 is rejected", c);
        c.spec.draft_p_min = -0.1f;
        expect_fail("a negative confidence floor is rejected", c);
        c.spec.draft_p_min = 0.0f;
        c.sampling.temp = 0.8f;
        expect_ok("speculation with a sampling chain is valid (a draft is checked against a draw)", c);
        c.spec.source = DraftSource::none;
        expect_ok("sampling without speculation stays valid", c);
    }

    // The drafter source: a draft model in a file of its own. The file is the source, so one without
    // the other is a contradiction, and it shares the head's confidence floor (both draft by weights).
    {
        RunConfig c = ok_base();
        c.spec.source = DraftSource::drafter;
        expect_fail("the drafter source without its file is rejected", c);
        c.spec.drafter_file = "drafter.gguf";
        expect_ok("the drafter source with its file is valid", c);
        c.spec.draft_p_min = 0.6f;
        expect_ok("the confidence floor applies to a drafter", c);
        c.spec.draft_p_min = 1.5f;
        expect_fail("a confidence floor above 1 is rejected for a drafter", c);
        c.spec.draft_p_min = 0.0f;
        c.spec.draft_device = "CUDA0";
        expect_fail("a draft device for a drafter left on the host is rejected", c);
        c.spec.drafter_on_devices = true;
        expect_ok("a draft device for a drafter on the devices", c);
        c.spec.drafter_on_devices = false;
        c.spec.draft_device.clear();
        c.spec.source = DraftSource::mtp;
        expect_fail("a drafter file with the MTP source is rejected", c);
        c.spec.source = DraftSource::none;
        expect_fail("a drafter file with speculation off is rejected", c);
        c.spec.drafter_file.clear();
        c.spec.drafter_on_devices = true;
        expect_fail("drafter placement without the drafter source is rejected", c);
    }

    // The n-gram source: the same shared rules, plus its own gate, and no cross-talk with the
    // MTP-only knob — a flag the chosen source cannot act on is rejected, not silently ignored.
    {
        RunConfig c = ok_base();
        c.spec.source = DraftSource::ngram;
        expect_ok("the n-gram source with its defaults is valid", c);
        c.sampling.temp = 0.8f;
        expect_ok("the n-gram source with a sampling chain is valid", c);
        c.sampling.temp = 0.0f;
        c.sampling.presence_penalty = 1.5f;
        expect_ok("speculation with a penalty is valid, at temperature 0 too", c);
        c.sampling.presence_penalty = 0.0f;
        c.spec.draft_max = SpecConfig::draft_max_limit + 1;
        expect_fail("the draft-width limit applies to the n-gram source too", c);
        c.spec.draft_max = 3;
        c.spec.draft_p_min = 0.6f;
        expect_fail("the MTP confidence floor is rejected with the n-gram source", c);
        c.spec.draft_p_min = 0.0f;
        c.spec.ngram_min_match = 1;
        expect_ok("a minimum match of 1 is valid (draft on any repeated token)", c);
        c.spec.ngram_min_match = 0;
        expect_fail("a minimum match of 0 is rejected", c);
        c.spec.ngram_min_match = c.spec.ngram_max_match + 1;
        expect_fail("a minimum match above the longest suffix considered is rejected", c);
        c.spec.ngram_min_match = 3;
        c.spec.ngram_max_match = SpecConfig::ngram_match_limit + 1;
        expect_fail("a maximum match above the limit is rejected", c);
        c.spec.ngram_max_match = 0;
        expect_fail("a maximum match of 0 is rejected", c);
        c.spec.ngram_max_match = 12;
        expect_ok("the n-gram bounds back in range are valid", c);
        // The n-gram knobs are inert for the MTP source, so asking for both is a caller error.
        c.spec.source = DraftSource::mtp;
        c.spec.draft_p_min = 0.6f;
        expect_ok("the confidence floor is valid for the source that has one", c);
    }

    // The verify batch must fit in one graph, or the amortisation it exists for is split away.
    {
        RunConfig c = ok_base();
        c.spec.source = DraftSource::mtp;
        c.spec.draft_max = 3;
        expect_ok("the default ubatch (0 = as wide as the context) is valid with speculation", c);
        c.n_ubatch = 4; // exactly 1 + draft_max
        expect_ok("a ubatch exactly as wide as the verify batch is valid", c);
        c.n_ubatch = 3;
        expect_fail("a ubatch narrower than the verify batch is rejected", c);
        // The rule is about the verify batch, so it binds the n-gram source identically.
        c.spec.source = DraftSource::ngram;
        expect_fail("the narrow ubatch is rejected with the n-gram source too", c);
        c.spec.source = DraftSource::none;
        expect_ok("the same narrow ubatch is fine without speculation", c);
    }

    // Prefill device: the rebind is only safe while device graphs and CPU graphs never share a width.
    {
        RunConfig c = ok_base();
        c.prefill.device = "HTP0";
        expect_ok("a prefill device with the default min_tokens is valid", c);
        c.prefill.load_threads = 0;
        expect_fail("no arena loader thread", c);
        c.prefill.load_threads = PrefillDeviceConfig::load_threads_max + 1;
        expect_fail("arena loaders above the cap", c);
        c.prefill.load_threads = PrefillDeviceConfig::load_threads_max;
        expect_ok("arena loaders at the cap", c);
        c.prefill.load_threads = 8;
        c.prefill.min_tokens = PrefillDeviceConfig::min_tokens_floor;
        expect_ok("min_tokens at the floor is valid", c);
        c.prefill.min_tokens = 1;
        expect_fail("a one-token device graph would share the decode graph's shape", c);
        c.prefill.min_tokens = c.n_ctx + 1;
        expect_fail("min_tokens above n_ctx could never reach the device", c);
        c.prefill.min_tokens = 32;
        c.n_ubatch = 16;
        expect_fail("a ubatch narrower than min_tokens sends no piece to the device", c);
        c.n_ubatch = 32;
        expect_ok("a ubatch exactly min_tokens wide reaches the device", c);
        c.n_ubatch = 0;
        c.moe.enabled = true;
        expect_ok("prefill device with streaming (the expert arena)", c);
        c.prefill.routed = true;
        expect_ok("routed arena with streaming", c);
        c.prefill.routed_full_frac = 0.0f;
        expect_fail("routed_full_frac 0 would read every layer whole", c);
        c.prefill.routed_full_frac = 1.5f;
        expect_fail("routed_full_frac above 1", c);
        c.prefill.routed_full_frac = 1.0f;
        expect_ok("routed_full_frac 1 never falls back", c);
        c.prefill.routed_full_frac = 0.85f;
        c.moe.enabled = false;
        expect_ok("routed (the default) is inert without streaming: there is no arena", c);
        c.moe.enabled = true;
        c.prefill.routed = false;
        expect_ok("whole-layer arena (--no-prefill-routed)", c);
        c.prefill.routed = true;
        c.moe.row_stream = true;
        expect_fail("prefill device with the row policy: its gathers happen on the host", c);
        c.moe.row_stream = false;
        c.moe.enabled = false;
        c.spec.source = DraftSource::ngram;
        c.spec.draft_max = 3;
        expect_ok("prefill device with speculation, verify narrower than the device's narrowest piece", c);
        const int min_tokens = c.prefill.min_tokens;
        c.prefill.min_tokens = c.spec.draft_max + 1;
        expect_fail("prefill device with a verify as wide as the device's narrowest piece", c);
        c.prefill.min_tokens = min_tokens;
        c.spec.draft_max = SpecConfig{}.draft_max;
        c.spec.source = DraftSource::none;
        c.decide.enabled = true;
        expect_ok("prefill device with decide, prefix cache auto (resolved off)", c);
        c.decide.prefix_cache = PrefixCacheMode::On;
        expect_fail("prefill device with a forced decide prefix cache: the state is saved from its old place", c);
        c.decide.prefix_cache = PrefixCacheMode::Off;
        expect_ok("prefill device with the decide prefix cache off", c);
        c.decide = DecideConfig{};
        c.prefill.device.clear();
        c.prefill.min_tokens = 1;
        expect_ok("min_tokens is not checked while the prefill device is off", c);
        expect_ok("routed (the default) is inert without a prefill device", c);
        c.decide.probe_path = "probe.jsonl";
        expect_fail("decide probe without decide", c);
        c.decide.enabled = true;
        c.moe.enabled = false;
        expect_fail("decide probe with no eval callback (no streaming, no device)", c);
        c.moe.enabled = true;
        expect_ok("decide probe on a streamed session", c);
        c.decide = DecideConfig{};
    }

    // The knob trial: candidates that could have been the run's own setting, and overlap only where
    // it can be switched with the session open.
    {
        RunConfig c = ok_moe();
        c.n_threads = 4;
        c.trial.threads = {2, 8};
        c.trial.overlap = true;
        expect_ok("trial: two thread counts and overlap on a streamed run", c);
        c.trial.threads = {2, 6, 8};
        expect_fail("trial: three thread candidates", c);
        c.trial.threads = {4};
        expect_fail("trial: the incumbent as a candidate", c);
        c.trial.threads = {2, 2};
        expect_fail("trial: a candidate listed twice", c);
        c.trial.threads = {0};
        expect_fail("trial: zero threads", c);
        c.trial.threads = {2};
        c.trial.window_tokens = 0;
        expect_fail("trial: an empty window", c);
        c.trial.window_tokens = 8;
        c.n_gpu_layers = 12;
        expect_fail("trial: overlap with layers on a device (the context's offload is fixed at creation)", c);
        c.n_gpu_layers = 0;
        c.moe.overlap = true;
        c.moe.cache_auto = true;
        c.moe.io_two_wave = true;
        expect_fail("trial: overlap with two-wave reads, which need it on throughout", c);
        c.moe.io_two_wave = false;
        expect_ok("trial: overlap on, measured against off", c);
        RunConfig d = ok_base();
        d.trial.overlap = true;
        expect_fail("trial: overlap without streaming", d);
        d.trial.overlap = false;
        d.n_threads = 4;
        d.trial.threads = {8};
        expect_ok("trial: the thread count alone needs no streaming", d);
    }

    if (failures == 0) {
        std::printf("all config checks passed\n");
        return 0;
    }
    std::printf("%d config check(s) failed\n", failures);
    return 1;
}
