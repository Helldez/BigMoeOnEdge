#pragma once

// bmoe::KvCacheType to the ggml type llama.cpp's context takes for it. The names and the set are
// llama.cpp's own (common's --cache-type-k / --cache-type-v), so the mapping is one to one.

#include "bmoe/config.h"

#include "ggml-backend.h"
#include "ggml.h"

#include <string>
#include <vector>

namespace bmoe::detail {

inline ggml_type to_ggml_type(KvCacheType t) {
    switch (t) {
    case KvCacheType::F16:
        return GGML_TYPE_F16;
    case KvCacheType::BF16:
        return GGML_TYPE_BF16;
    case KvCacheType::F32:
        return GGML_TYPE_F32;
    case KvCacheType::Q8_0:
        return GGML_TYPE_Q8_0;
    case KvCacheType::Q5_1:
        return GGML_TYPE_Q5_1;
    case KvCacheType::Q5_0:
        return GGML_TYPE_Q5_0;
    case KvCacheType::Q4_1:
        return GGML_TYPE_Q4_1;
    case KvCacheType::Q4_0:
        return GGML_TYPE_Q4_0;
    case KvCacheType::IQ4_NL:
        return GGML_TYPE_IQ4_NL;
    }
    return GGML_TYPE_F16;
}

// Whether `dev` can write rows of `type` into a cache it holds: the SET_ROWS a context runs to
// store each token's K and V. A KV cache lives on the device of its layer, and a backend that holds
// the buffer but has no kernel for that destination type makes the scheduler abort at the first
// reservation ("pre-allocated tensor ... in a buffer that cannot run the operation"): an NPU that
// writes F32, F16 and Q8_0 rows only, asked for a q4_0 cache (#831). Asked of the backend with a
// representative op, the way the planner asks about the expert matmuls; no type or device is named.
inline bool kv_rows_writable(ggml_backend_dev_t dev, ggml_type type) {
    if (!dev) return true;
    const int64_t blk = ggml_blck_size(type);
    if (blk <= 0) return false;
    // A row of a typical head width, a whole number of blocks: the shape only has to be legal.
    const int64_t n_embd = blk * ((128 + blk - 1) / blk);
    ggml_init_params ip{};
    ip.mem_size = 8 * ggml_tensor_overhead();
    ip.no_alloc = true;
    ggml_context * ctx = ggml_init(ip);
    if (!ctx) return true;
    ggml_tensor * dst = ggml_new_tensor_2d(ctx, type, n_embd, 4);
    ggml_tensor * src = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, n_embd, 1);
    ggml_tensor * idx = ggml_new_tensor_1d(ctx, GGML_TYPE_I64, 1);
    ggml_tensor * op = (dst && src && idx) ? ggml_set_rows(ctx, dst, src, idx) : nullptr;
    const bool ok = !op || ggml_backend_dev_supports_op(dev, op);
    ggml_free(ctx);
    return ok;
}

// The devices llama.cpp places layers on when it is handed no list (llama_model_load_from_file):
// the discrete GPUs, or the integrated ones where there is none. Accelerators of other kinds
// hold no layers and are left out.
inline std::vector<ggml_backend_dev_t> default_layer_devices() {
    std::vector<ggml_backend_dev_t> gpus, igpus;
    for (size_t i = 0; i < ggml_backend_dev_count(); ++i) {
        ggml_backend_dev_t d = ggml_backend_dev_get(i);
        const enum ggml_backend_dev_type t = ggml_backend_dev_type(d);
        if (t == GGML_BACKEND_DEVICE_TYPE_GPU) gpus.push_back(d);
        if (t == GGML_BACKEND_DEVICE_TYPE_IGPU) igpus.push_back(d);
    }
    return gpus.empty() ? igpus : gpus;
}

// Whether every device in `devs`, the devices a load may put layers on, can hold a KV cache of
// these types. One that cannot keeps the whole cache on the host (offload_kqv = false): the layers
// stay where they were placed, and only the cache and the attention over it run on the cores.
inline bool kv_offload_writable(const std::vector<ggml_backend_dev_t> & devs,
                                ggml_type type_k,
                                ggml_type type_v,
                                std::string * refused_by = nullptr) {
    for (ggml_backend_dev_t d : devs) {
        if (!d || ggml_backend_dev_type(d) == GGML_BACKEND_DEVICE_TYPE_CPU) continue;
        if (!kv_rows_writable(d, type_k) || !kv_rows_writable(d, type_v)) {
            if (refused_by) *refused_by = ggml_backend_dev_name(d);
            return false;
        }
    }
    return true;
}

} // namespace bmoe::detail
