// A LoRA adapter applied to the model a run loads (RunConfig::lora).
#pragma once

#include <string>

namespace bmoe {

// Low-rank deltas for some of a model's weights, in a gguf of their own. The base weights stay as
// they are and are still streamed: the graph adds the delta beside each multiplication, so any model
// and any quantization llama.cpp applies an adapter to works here, its routed experts included.
struct LoraConfig {
    static constexpr float scale_max = 10.0f;

    std::string file;   // empty: no adapter
    float scale = 1.0f; // how strongly it is applied; 1 is what it was trained at, 0 leaves the model as it is

    bool enabled() const { return !file.empty(); }
};

} // namespace bmoe
