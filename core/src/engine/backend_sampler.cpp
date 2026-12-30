#include "backend_sampler.h"

#include "llama.h"

namespace bmoe::detail {

BackendSamplerSpec classify_backend_sampler(const GenerateRequest & req,
                                            const SamplingConfig & defaults,
                                            bool grammar_active,
                                            bool spec_on) {
    (void) spec_on;
    BackendSamplerSpec out{};
    // dt:req.sampler.backend
    if (grammar_active || req.n_probs > 0) return out;

    static const RequestSampling unset{};
    const RequestSampling & r = req.sampling ? *req.sampling : unset;
    if (!r.logit_bias.empty()) return out;

    const float repeat = r.repeat_penalty.value_or(defaults.repeat_penalty);
    const float frequency = r.frequency_penalty.value_or(defaults.frequency_penalty);
    const float presence = r.presence_penalty.value_or(defaults.presence_penalty);
    if (repeat != 1.0f || frequency != 0.0f || presence != 0.0f) return out;

    const float temp = r.temp.value_or(defaults.temp);
    if (temp > 0.0f) return out;

    out.eligible = true;
    return out;
}

BackendSampler::~BackendSampler() {
    detach();
}

void BackendSampler::detach() {
    if (attached_ctx_) {
        llama_set_sampler(attached_ctx_, /*seq_id*/ 0, nullptr);
        attached_ctx_ = nullptr;
    }
    if (chain_) {
        llama_sampler_free(chain_);
        chain_ = nullptr;
    }
    spec_ = BackendSamplerSpec{};
    active_ = false;
}

void BackendSampler::release_lost() {
    attached_ctx_ = nullptr;
    if (chain_) {
        llama_sampler_free(chain_);
        chain_ = nullptr;
    }
    spec_ = BackendSamplerSpec{};
    active_ = false;
}

bool BackendSampler::sync(llama_context * ctx, const BackendSamplerSpec & spec) {
    if (!ctx || !spec.eligible) {
        detach();
        return false;
    }
    if (active_ && attached_ctx_ == ctx && spec_ == spec) return true;

    detach();

    llama_sampler * c = llama_sampler_chain_init(llama_sampler_chain_default_params());
    if (!c) return false;

    llama_sampler_chain_add(c, llama_sampler_init_greedy());

    if (!llama_set_sampler(ctx, /*seq_id*/ 0, c)) {
        llama_sampler_free(c);
        return false;
    }

    attached_ctx_ = ctx;
    chain_ = c;
    spec_ = spec;
    active_ = true;
    return true;
}

int32_t BackendSampler::read_token(llama_context * ctx, int32_t row) const {
    if (!active_ || !ctx) return LLAMA_TOKEN_NULL;
    return llama_get_sampled_token_ith(ctx, row);
}

} // namespace bmoe::detail
