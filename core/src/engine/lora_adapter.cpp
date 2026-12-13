#include "lora_adapter.h"

#include "bmoe/log.h"

namespace bmoe::detail {

bool load_lora_adapter(llama_model * model, const LoraConfig & cfg, llama_adapter_lora *& out, std::string & err) {
    out = nullptr;
    // dt:open.load.lora
    if (!cfg.enabled()) return true;
    llama_adapter_lora * adapter = llama_adapter_lora_init(model, cfg.file.c_str());
    if (!adapter) {
        err = "{lora} could not be applied: " + cfg.file +
              " is not a LoRA adapter made for this model (the engine log says what does not match)";
        return false;
    }
    // Such an adapter is meant to switch on part way through a prompt, at the words it was trained to
    // wait for. Applied from the first token it would answer differently from how it was trained.
    if (llama_adapter_get_alora_n_invocation_tokens(adapter) > 0) {
        llama_adapter_lora_free(adapter);
        err = "{lora} names an adapter that switches on at a phrase in the prompt, which this engine does not do: " +
              cfg.file;
        return false;
    }
    log_printf(LogLevel::Info, "LoRA adapter: %s, scale %g", cfg.file.c_str(), (double) cfg.scale);
    out = adapter;
    return true;
}

void apply_lora_adapter(llama_context * ctx, llama_adapter_lora * adapter, float scale) {
    if (ctx && adapter) llama_set_adapters_lora(ctx, &adapter, 1, &scale);
}

} // namespace bmoe::detail
