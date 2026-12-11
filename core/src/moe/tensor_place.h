#pragma once

// Where a tensor's bytes live, asked of its buffer. The engine asks this in several places with
// different needs, so each distinct question has its own name here rather than one predicate
// standing in for another: a null buffer, for one, reads as host to a reader and as "no buffer to
// trust" to a caller that is about to hand the bytes on.

#include "ggml-backend.h"
#include "ggml.h"

namespace bmoe::tensor_place {

// In memory a device keeps for itself: there is a buffer and the host cannot address it, so `data`
// is the device's address and reading it in place faults. Unified memory reads as host.
inline bool in_device_memory(const ggml_tensor * t) {
    return t && t->buffer && !ggml_backend_buffer_is_host(t->buffer);
}

// The CPU can read `t` where it lies: it has data, and no device-only buffer holds it. A tensor
// without a buffer counts as the host's, which is what a CPU-only run has always presented.
inline bool host_readable(const ggml_tensor * t) {
    return t && t->data && !in_device_memory(t);
}

// In a host buffer, with data: the bytes are at an address the host owns and the buffer says so.
// Stricter than host_readable: a tensor without a buffer does not qualify.
inline bool in_host_buffer(const ggml_tensor * t) {
    return t && t->data && t->buffer && ggml_backend_buffer_is_host(t->buffer);
}

// Whether the load placed `t` in a buffer that belongs to a device other than the host's. Asked as
// "names a non-CPU device" rather than "names the CPU" because the buffer type over the file mapping
// names no device at all in this llama.cpp (a FIXME upstream); that is the host's buffer, and it
// stays ours whether or not the field is ever filled in. A device's host-visible buffer counts as
// that device's, which is what sets this apart from in_device_memory.
inline bool on_other_device(const ggml_tensor * t) {
    if (!t->buffer) return false;
    ggml_backend_dev_t dev = ggml_backend_buft_get_device(ggml_backend_buffer_get_type(t->buffer));
    return dev && ggml_backend_dev_type(dev) != GGML_BACKEND_DEVICE_TYPE_CPU;
}

} // namespace bmoe::tensor_place
