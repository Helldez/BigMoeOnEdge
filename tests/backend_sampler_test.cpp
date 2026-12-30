// Pure eligibility checks for BackendSampler (core/src/engine/backend_sampler.h).
#include "backend_sampler.h"

#include <cstdio>

static int failures = 0;

static void check(bool ok, const char * msg) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    }
}

int main() {
    using bmoe::GenerateRequest;
    using bmoe::RequestSampling;
    using bmoe::SamplingConfig;
    using bmoe::detail::classify_backend_sampler;

    SamplingConfig def{};
    def.temp = 0.0f;
    def.repeat_penalty = 1.0f;
    def.frequency_penalty = 0.0f;
    def.presence_penalty = 0.0f;

    // 1. Greedy plain decode -> eligible.
    {
        GenerateRequest req{};
        const auto s = classify_backend_sampler(req, def, /*grammar*/ false, /*spec_on*/ false);
        check(s.eligible, "greedy plain decode must be eligible");
    }

    // 2. Greedy speculative/MTP verify -> eligible.
    {
        GenerateRequest req{};
        const auto s = classify_backend_sampler(req, def, /*grammar*/ false, /*spec_on*/ true);
        check(s.eligible, "greedy speculative verify must be eligible");
    }

    // 3. Grammar active -> ineligible (needs host logit masking).
    {
        GenerateRequest req{};
        const auto s = classify_backend_sampler(req, def, /*grammar*/ true, /*spec_on*/ false);
        check(!s.eligible, "grammar active must disable backend sampler");
    }

    // 4. n_probs > 0 -> ineligible (needs raw host logits).
    {
        GenerateRequest req{};
        req.n_probs = 5;
        const auto s = classify_backend_sampler(req, def, /*grammar*/ false, /*spec_on*/ false);
        check(!s.eligible, "n_probs > 0 must disable backend sampler");
    }

    // 5. logit_bias present -> ineligible.
    {
        GenerateRequest req{};
        RequestSampling rs{};
        rs.logit_bias.push_back({42, -10.0f});
        req.sampling = rs;
        const auto s = classify_backend_sampler(req, def, /*grammar*/ false, /*spec_on*/ false);
        check(!s.eligible, "logit_bias must disable backend sampler");
    }

    // 6. Penalties active -> ineligible (session/request defaults).
    {
        GenerateRequest req{};
        SamplingConfig pen = def;
        pen.repeat_penalty = 1.1f;
        check(!classify_backend_sampler(req, pen, false, false).eligible, "repeat penalty must disable backend");
        SamplingConfig freq = def;
        freq.frequency_penalty = 0.2f;
        check(!classify_backend_sampler(req, freq, false, false).eligible, "frequency penalty must disable backend");
        SamplingConfig pres = def;
        pres.presence_penalty = 0.3f;
        check(!classify_backend_sampler(req, pres, false, false).eligible, "presence penalty must disable backend");
    }

    // 7. Stochastic plain decode -> ineligible (keeps RNG reset and draw-for-draw host semantics).
    {
        GenerateRequest req{};
        RequestSampling rs{};
        rs.temp = 0.7f;
        rs.top_k = 40;
        rs.top_p = 0.9f;
        rs.min_p = 0.05f;
        rs.seed = 1234u;
        req.sampling = rs;
        check(!classify_backend_sampler(req, def, /*grammar*/ false, /*spec_on*/ false).eligible,
              "stochastic plain decode must stay on host");
    }

    // 8. Stochastic speculative decode -> ineligible (preserve exact rejection-sampling RNG order).
    {
        GenerateRequest req{};
        RequestSampling rs{};
        rs.temp = 0.7f;
        req.sampling = rs;
        check(!classify_backend_sampler(req, def, false, true).eligible,
              "stochastic speculative decode must stay on host");
    }

    // 9. Spec equality operator.
    {
        GenerateRequest req{};
        const auto a = classify_backend_sampler(req, def, false, false);
        const auto b = classify_backend_sampler(req, def, false, true);
        check(a == b, "identical greedy specs must compare equal to reuse attached chain");
    }

    if (failures) return 1;
    std::printf("backend_sampler_test: all checks passed\n");
    return 0;
}
