#include "bmoe/llama_error_capture.h"

#include <utility>

namespace bmoe::detail {

namespace {
thread_local LlamaErrorCapture * t_capture = nullptr;

std::string valid_utf8(const std::string & input) {
    std::string output;
    output.reserve(input.size());

    for (size_t i = 0; i < input.size();) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        const size_t count = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        bool valid = count > 0 && i + count <= input.size();

        for (size_t k = 1; valid && k < count; ++k) {
            valid = (static_cast<unsigned char>(input[i + k]) >> 6) == 0x2;
        }

        if (valid && count > 1) {
            const unsigned char second = static_cast<unsigned char>(input[i + 1]);
            valid = !(c == 0xC0 || c == 0xC1 ||
                      (c == 0xE0 && second < 0xA0) ||
                      (c == 0xED && second >= 0xA0) ||
                      (c == 0xF0 && second < 0x90) ||
                      (c == 0xF4 && second >= 0x90) || c > 0xF4);
        }

        if (valid) {
            output.append(input, i, count);
            i += count;
        } else {
            output += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return output;
}

std::string strip_function_prefix(std::string line) {
    const size_t colon = line.find(": ");
    if (colon == std::string::npos || colon == 0) return line;

    const size_t invalid = line.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
    if (invalid == colon) line.erase(0, colon + 2);
    return line;
}
} // namespace

LlamaErrorCapture::LlamaErrorCapture() : outer_(t_capture) {
    t_capture = this;
}

LlamaErrorCapture::~LlamaErrorCapture() {
    t_capture = outer_;
}

void LlamaErrorCapture::add(CapturedLogLevel level, const char * text) {
    if (!text) return;

    if (level == CapturedLogLevel::Continue) {
        if (in_error_ && !lines_.empty()) lines_.back() += text;
        return;
    }

    in_error_ = level == CapturedLogLevel::Error;
    if (in_error_) lines_.emplace_back(text);
}

std::string LlamaErrorCapture::first() const {
    if (lines_.empty()) return "";

    std::string line = valid_utf8(lines_.front());
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return strip_function_prefix(std::move(line));
}

LlamaErrorCapture * current_llama_error_capture() noexcept {
    return t_capture;
}

} // namespace bmoe::detail
