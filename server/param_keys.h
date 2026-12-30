// The engine parameters the server reads or sets by name, as keys of the parameter table
// (core/src/params.cpp, find_param). A front-end knows a parameter by its key and nothing more;
// naming each one here once keeps a renamed row from leaving a silent miss behind, and server_test
// checks that every key below is one the table declares.
#pragma once

namespace bmoe::server::param_key {

inline constexpr const char * model = "model";
// The one row that sets n_ctx: what a short context is raised with.
inline constexpr const char * ctx_size = "ctx-size";
// The files beside a model a load leaves out where they do not fit it.
inline constexpr const char * mmproj = "mmproj";
inline constexpr const char * lora = "lora";
inline constexpr const char * mtp_head = "mtp-head";
inline constexpr const char * drafter_file = "drafter-file";
inline constexpr const char * moe_stream = "moe-stream";
inline constexpr const char * device_list = "device-list";
inline constexpr const char * n_predict = "n-predict";
inline constexpr const char * reasoning_budget = "reasoning-budget";
inline constexpr const char * tensor_overrides = "tensor-overrides";

// Every key above, for the check that each is the table's.
inline constexpr const char * all[] = {model,     ctx_size,         moe_stream,       device_list,
                                       n_predict, reasoning_budget, tensor_overrides, mmproj,
                                       lora,      mtp_head,         drafter_file};

} // namespace bmoe::server::param_key
