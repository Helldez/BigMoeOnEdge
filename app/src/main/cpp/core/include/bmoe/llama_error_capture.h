#pragma once

#include <string>
#include <vector>

namespace bmoe::detail {

enum class CapturedLogLevel {
    Debug,
    Info,
    Warn,
    Error,
    Continue
};

// Captures llama.cpp's ERROR messages on the calling thread while a load is in progress.
// Nested captures restore the outer capture when they leave scope.
class LlamaErrorCapture {
public:
    LlamaErrorCapture();
    ~LlamaErrorCapture();

    LlamaErrorCapture(const LlamaErrorCapture &) = delete;
    LlamaErrorCapture & operator=(const LlamaErrorCapture &) = delete;

    void add(CapturedLogLevel level, const char * text);

    // Returns the first captured error line, with the logger's function prefix removed
    // and invalid UTF-8 replaced so it is safe to return through the Android API.
    std::string first() const;

private:
    LlamaErrorCapture * outer_ = nullptr;
    std::vector<std::string> lines_;
    bool in_error_ = false;
};

// Current thread's capture, if any. Used only by the process-wide llama log bridge.
LlamaErrorCapture * current_llama_error_capture() noexcept;

// Installs one forwarding bridge around llama.cpp's existing logger. Existing output is preserved.
void install_llama_log();

} // namespace bmoe::detail
