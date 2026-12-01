#pragma once

#include "ggml-backend.h"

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

} // namespace bmoe::detail
