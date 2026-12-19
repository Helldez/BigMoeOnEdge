#include "llama_log.h"

#include "llama.h"

#include <atomic>
#include <mutex>

namespace bmoe::detail {

namespace {

std::atomic<bool> g_debug{false};
std::atomic<int> g_cancelling{0};
// What was installed before the bridge, to forward to. Written once, under call_once, before the
// bridge is installed; read only by the bridge.
ggml_log_callback g_prev = nullptr;
void * g_prev_user = nullptr;

// The capture alive on this thread, if any (LlamaErrorCapture).
thread_local LlamaErrorCapture * t_capture = nullptr;

void bridge(ggml_log_level level, const char * text, void *) {
    if (t_capture) t_capture->add(level, text);
    thread_local LlamaLogFilter filter;
    if (!filter.pass(level, g_debug.load(std::memory_order_relaxed), g_cancelling.load(std::memory_order_relaxed) > 0))
        return;
    if (g_prev) g_prev(level, text, g_prev_user);
}

} // namespace

void install_llama_log() {
    static std::once_flag once;
    std::call_once(once, [] {
        llama_log_get(&g_prev, &g_prev_user);
        llama_log_set(&bridge, nullptr);
    });
}

void set_llama_log_debug(bool on) {
    g_debug.store(on, std::memory_order_relaxed);
}

void llama_log_cancel_begin() {
    g_cancelling.fetch_add(1, std::memory_order_relaxed);
}

void llama_log_cancel_end() {
    g_cancelling.fetch_sub(1, std::memory_order_relaxed);
}

LlamaErrorCapture::LlamaErrorCapture() : outer_(t_capture) {
    t_capture = this;
}

LlamaErrorCapture::~LlamaErrorCapture() {
    t_capture = outer_;
}

void LlamaErrorCapture::add(ggml_log_level level, const char * text) {
    if (!text) return;
    if (level == GGML_LOG_LEVEL_CONT) {
        if (in_error_ && !lines_.empty()) lines_.back() += text;
        return;
    }
    in_error_ = level == GGML_LOG_LEVEL_ERROR;
    if (in_error_) lines_.emplace_back(text);
}

namespace {

// `s` as valid UTF-8: a byte that does not start or continue a well-formed sequence becomes U+FFFD.
// llama.cpp prints bytes of the file it read into its messages (a non-GGUF file's first four as the
// "magic"), and the message goes on into JSON, which refuses invalid UTF-8.
std::string valid_utf8(const std::string & s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char) s[i];
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        bool ok = n > 0 && i + n <= s.size();
        for (size_t k = 1; ok && k < n; ++k)
            ok = ((unsigned char) s[i + k] >> 6) == 0x2;
        if (ok && n > 1) {
            // Overlong forms, surrogates and code points past U+10FFFF are not valid either.
            const unsigned char d = (unsigned char) s[i + 1];
            ok = !(c == 0xC0 || c == 0xC1 || (c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) ||
                   (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90) || c > 0xF4);
        }
        if (ok) {
            out.append(s, i, n);
            i += n;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

} // namespace

std::string LlamaErrorCapture::first() const {
    if (lines_.empty()) return "";
    std::string line = valid_utf8(lines_.front());
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' '))
        line.pop_back();
    // llama.cpp starts a line with the function that logged it ("llama_model_load: "): a name, then
    // ": ". The cause is what follows; a line that does not start that way is kept whole.
    const size_t colon = line.find(": ");
    if (colon != std::string::npos && colon > 0 &&
        line.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == colon)
        line.erase(0, colon + 2);
    return line;
}

} // namespace bmoe::detail
