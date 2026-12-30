// On-device sampling adapter over llama.cpp's public backend sampler API
// (llama_set_sampler / llama_get_sampled_token_ith). Pure eligibility policy is kept separate
// from the context attachment state so it can be unit-tested without loading a model.
#pragma once

#include "bmoe/config.h"
#include "bmoe/session.h"

#include <cstdint>

struct llama_context;
struct llama_sampler;

namespace bmoe::detail {

struct BackendSamplerSpec {
    bool eligible = false;

    bool operator==(const BackendSamplerSpec & o) const { return eligible == o.eligible; }
    bool operator!=(const BackendSamplerSpec & o) const { return !(*this == o); }
};

// Pure classifier: determines whether a request can run its sampling on the target backend
// without changing semantics relative to the host loop.
//   - Only greedy argmax (temp <= 0) runs on-device, eliminating full-vocab D2H logits copies on
//     both plain and speculative/MTP verify batches with zero RNG state divergence.
//   - Stochastic sampling, grammar masking, logprobs, logit_bias, and penalties stay on the host.
BackendSamplerSpec classify_backend_sampler(const GenerateRequest & req,
                                            const SamplingConfig & defaults,
                                            bool grammar_active,
                                            bool spec_on);

// Owns the llama_sampler chain attached to a target context's sequence 0. Reuses the attached
// chain across turns whenever the spec is unchanged so backend reservations and captured CUDA
// graphs stay intact.
class BackendSampler {
public:
    BackendSampler() = default;
    ~BackendSampler();

    BackendSampler(const BackendSampler &) = delete;
    BackendSampler & operator=(const BackendSampler &) = delete;

    // Ensures `ctx` has a matching backend sampler attached (or detached when ineligible).
    // Returns true if on-device sampling is active on `ctx` after this call.
    bool sync(llama_context * ctx, const BackendSamplerSpec & spec);

    // Detaches the sampler from its context and frees the chain. Safe to call repeatedly.
    void detach();

    // Drops references without calling into a lost context (used after leave_lost_contexts()).
    void release_lost();

    bool active() const { return active_; }

    // Reads the backend-sampled token for output row `row`, or LLAMA_TOKEN_NULL if unavailable.
    int32_t read_token(llama_context * ctx, int32_t row) const;

private:
    llama_context * attached_ctx_ = nullptr;
    llama_sampler * chain_ = nullptr;
    BackendSamplerSpec spec_{};
    bool active_ = false;
};

} // namespace bmoe::detail
