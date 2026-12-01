#pragma once

// The matmul of a weight the engine builds outside the model's graph (the device and bandwidth
// probes, the device arena's support question), of any weight type the model may carry.
//
// A type that keeps its scale outside its blocks (ggml_needs_scale: FP8, NVFP4) is only multiplied
// with that scale: ggml aborts on a plain ggml_mul_mat / ggml_mul_mat_id of one. These matmuls ask
// about a kernel or time it, not about the model's numbers, so the scale is one scalar. Where the
// matmul runs, set_unit_scales writes 1 into every scale once the context is allocated, so the
// product is the unscaled one the probes compare against. Every other type is built exactly as
// before, with no scale at all.

#include "ggml-backend.h"
#include "ggml.h"

#include <vector>

namespace bmoe {

// The scale `w` needs, as a new scalar of ctx, or nullptr for a type that carries its own.
// `scales` (if given) collects it for set_unit_scales.
inline ggml_tensor * weight_scale_for(ggml_context * ctx, const ggml_tensor * w, std::vector<ggml_tensor *> * scales) {
    if (!ggml_needs_scale(w->type)) return nullptr;
    ggml_tensor * s = ggml_new_tensor_1d(ctx, GGML_TYPE_F32, 1);
    if (s && scales) scales->push_back(s);
    return s;
}

inline ggml_tensor *
weight_mul_mat(ggml_context * ctx, ggml_tensor * w, ggml_tensor * x, std::vector<ggml_tensor *> * scales = nullptr) {
    return ggml_mul_mat_ext(ctx, w, x, weight_scale_for(ctx, w, scales), nullptr);
}

inline ggml_tensor * weight_mul_mat_id(ggml_context * ctx,
                                       ggml_tensor * w,
                                       ggml_tensor * x,
                                       ggml_tensor * ids,
                                       std::vector<ggml_tensor *> * scales = nullptr) {
    return ggml_mul_mat_id_ext(ctx, w, x, ids, weight_scale_for(ctx, w, scales), nullptr);
}

// 1 into every collected scale; call after the context's tensors are allocated.
inline void set_unit_scales(const std::vector<ggml_tensor *> & scales) {
    const float one = 1.0f;
    for (ggml_tensor * s : scales)
        if (s->buffer) ggml_backend_tensor_set(s, &one, 0, sizeof(one));
}

} // namespace bmoe
