#include "bmoe/llama_error_capture.h"

#include "llama.h"

#include <mutex>

namespace bmoe::detail {

namespace {
ggml_log_callback g_previous_callback = nullptr;
void * g_previous_user_data = nullptr;

CapturedLogLevel capture_level(ggml_log_level level) {
    switch (level) {
        case GGML_LOG_LEVEL_DEBUG: return CapturedLogLevel::Debug;
        case GGML_LOG_LEVEL_INFO: return CapturedLogLevel::Info;
        case GGML_LOG_LEVEL_WARN: return CapturedLogLevel::Warn;
        case GGML_LOG_LEVEL_ERROR: return CapturedLogLevel::Error;
        case GGML_LOG_LEVEL_CONT: return CapturedLogLevel::Continue;
        default: return CapturedLogLevel::Info;
    }
}

void forwarding_log_callback(ggml_log_level level, const char * text, void *) {
    if (LlamaErrorCapture * capture = current_llama_error_capture()) {
        capture->add(capture_level(level), text);
    }

    if (g_previous_callback) {
        g_previous_callback(level, text, g_previous_user_data);
    }
}
} // namespace

void install_llama_log() {
    static std::once_flag installed;
    std::call_once(installed, [] {
        llama_log_get(&g_previous_callback, &g_previous_user_data);
        llama_log_set(&forwarding_log_callback, nullptr);
    });
}

} // namespace bmoe::detail
