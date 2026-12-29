// The backend entry points the engine asks ggml's registries for by name, in one place.
//
// ggml exposes what is specific to one backend through ggml_backend_reg_get_proc_address(reg, name):
// a backend that has the function returns it, any other returns null, and the caller then goes on
// without it. That is right for a backend that lacks one, and silent for an upstream rename: the
// feature would stop with nothing in the log. So every name is spelled here once, and the
// llama_contract test (tests/llama_contract.cmake) checks that each is still exported by the pinned
// llama.cpp, so a bump that renames one fails at build time instead.
//
// A name belongs here only if it is asked for with get_proc_address; functions called through
// llama.h or ggml's public headers are checked by the linker. Pure: no include, no llama.cpp.
#pragma once

namespace bmoe::procs {

// Sets the threads of a backend's own compute (the CPU's, and the libraries it calls into).
inline constexpr const char * k_set_n_threads = "ggml_backend_set_n_threads";

// The CPU backend's expert-ready hook, the one call this project's llama.cpp commit adds: --overlap
// computes an expert as soon as its bytes arrive (docs/seam.md). Stock upstream returns null.
inline constexpr const char * k_expert_ready_hook = "ggml_cpu_set_expert_ready_hook";

// The host address of a backend buffer the host writes in place (unified memory), the name llama.cpp's
// MoE cache asks before it fills a miss in place.
inline constexpr const char * k_buffer_host_base = "ggml_backend_buffer_get_host_base";

// Pins host memory for a device's transfers, and releases it.
inline constexpr const char * k_register_host_buffer = "ggml_backend_register_host_buffer";
inline constexpr const char * k_unregister_host_buffer = "ggml_backend_unregister_host_buffer";

// Reports whether a backend buffer type supports nb[2]-aligned partial set_tensor writes directly
// into a contiguous 3-D expert tensor (e.g. OpenCL SOA weights in the fork, docs/seam.md section 3e).
inline constexpr const char * k_buft_supports_slice_set = "ggml_backend_buft_supports_slice_set";

// The RPC backend: its devices are added by naming a server, which is how a backend is known to be
// remote, and the server a test fronts the CPU with.
inline constexpr const char * k_rpc_add_server = "ggml_backend_rpc_add_server";
inline constexpr const char * k_rpc_start_server = "ggml_backend_rpc_start_server";

} // namespace bmoe::procs
