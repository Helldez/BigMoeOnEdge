#pragma once

#include "ggml-alloc.h"
#include "ggml-backend.h"
#include "ggml.h"

#include <exception>
#include <string>

namespace bmoe::detail {

// Open a device the one way every backend defines as making it ready. A registered device can still
// refuse, and some backends say so by throwing rather than by returning null: an accelerator
// registers on any machine that has its driver, and only opening a session finds hardware its
// kernels were not built for. Both are the same answer here, a device that did not open, so no
// caller (a probe, the plan, the prefill path) ends because one device would not. `why`, when given,
// gets the backend's message.
inline ggml_backend_t open_device(ggml_backend_dev_t dev, std::string * why = nullptr) {
    if (!dev) return nullptr;
    try {
        ggml_backend_t backend = ggml_backend_dev_init(dev, nullptr);
        if (!backend && why) *why = "no backend";
        return backend;
    } catch (const std::exception & e) {
        if (why) *why = e.what();
    } catch (...) {
        if (why) *why = "unknown error";
    }
    return nullptr;
}

// Whether the device still computes: one addition on a backend opened anew. What tells a lost device, on
// which nothing runs any more, from a graph that failed on a working one (memory another program held for a
// moment). True where the addition cannot be asked of it, which says nothing against it.
inline bool device_computes(ggml_backend_dev_t dev) {
    ggml_backend_t backend = open_device(dev);
    if (!backend) return false;
    ggml_init_params ip{};
    ip.mem_size = 4 * ggml_tensor_overhead() + ggml_graph_overhead();
    ip.no_alloc = true;
    ggml_context * ctx = ggml_init(ip);
    ggml_backend_buffer_t buf = nullptr;
    bool ok = true;
    if (ctx) {
        ggml_tensor * a = ggml_new_tensor_1d(ctx, GGML_TYPE_F32, 1);
        ggml_tensor * sum = ggml_add(ctx, a, a);
        ggml_cgraph * gf = ggml_new_graph(ctx);
        ggml_build_forward_expand(gf, sum);
        if (ggml_backend_dev_supports_op(dev, sum)) {
            const float one = 1.0f;
            float two = 0.0f;
            try {
                buf = ggml_backend_alloc_ctx_tensors(ctx, backend);
                // The result starts wrong: the memory may still hold an earlier check's right answer, and
                // a device that reports a graph it did not compute would pass on it.
                if (buf) ggml_backend_tensor_set(sum, &two, 0, sizeof(two));
                if (buf) ggml_backend_tensor_set(a, &one, 0, sizeof(one));
                if (buf && ggml_backend_graph_compute(backend, gf) == GGML_STATUS_SUCCESS)
                    ggml_backend_tensor_get(sum, &two, 0, sizeof(two));
            } catch (const std::exception &) {
                two = 0.0f;
            }
            ok = two == one + one;
        }
    }
    if (buf) ggml_backend_buffer_free(buf);
    if (ctx) ggml_free(ctx);
    ggml_backend_free(backend);
    return ok;
}

} // namespace bmoe::detail
