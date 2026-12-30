// The engine's one use of llama.cpp's LoRA API: an adapter loaded beside a model and put on every
// context that computes with that model's weights.
#pragma once

#include "bmoe/config/lora.h"

#include "llama.h"

#include <string>

namespace bmoe::detail {

// Loads the adapter `cfg` names for `model`, or leaves `out` null where it names none. False with the
// reason when the file is not an adapter of this model. Must run before any context of `model` is
// created: llama.cpp sizes the graph with the adapters the model has. The model owns what is loaded
// and frees it with itself.
bool load_lora_adapter(llama_model * model, const LoraConfig & cfg, llama_adapter_lora *& out, std::string & err);

// Puts `adapter` on `ctx`, a context of the model it was loaded for. Nothing with either null.
void apply_lora_adapter(llama_context * ctx, llama_adapter_lora * adapter, float scale);

} // namespace bmoe::detail
