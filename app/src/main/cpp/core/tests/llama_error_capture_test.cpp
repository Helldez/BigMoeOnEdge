#include "bmoe/llama_error_capture.h"

#include <iostream>
#include <string>

namespace {
int failures = 0;
int checks = 0;

void check(bool condition, const char * label) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << label << "\n";
    }
}
} // namespace

int main() {
    using bmoe::detail::CapturedLogLevel;
    using bmoe::detail::LlamaErrorCapture;

    check(bmoe::detail::current_llama_error_capture() == nullptr, "no capture before scope");

    {
        LlamaErrorCapture capture;
        check(bmoe::detail::current_llama_error_capture() == &capture, "capture is registered on this thread");
        capture.add(CapturedLogLevel::Info, "loading model\n");
        capture.add(CapturedLogLevel::Debug, "debug detail\n");
        check(capture.first().empty(), "non-error messages are ignored");

        capture.add(CapturedLogLevel::Error, "llama_model_load: error loading model: tensor is truncated\n");
        capture.add(CapturedLogLevel::Continue, " at byte 1234");
        check(capture.first() == "error loading model: tensor is truncated at byte 1234",
              "first error and continuation are preserved without logger prefix");
    }
    check(bmoe::detail::current_llama_error_capture() == nullptr, "capture is cleared after scope");

    {
        LlamaErrorCapture outer;
        outer.add(CapturedLogLevel::Error, "outer: outer failure\n");
        {
            LlamaErrorCapture inner;
            check(bmoe::detail::current_llama_error_capture() == &inner, "inner capture takes precedence");
            inner.add(CapturedLogLevel::Error, "inner: inner failure\n");
            check(inner.first() == "inner failure", "inner capture records its own error");
        }
        check(bmoe::detail::current_llama_error_capture() == &outer, "outer capture is restored");
        check(outer.first() == "outer failure", "outer capture remains isolated");
    }

    {
        LlamaErrorCapture capture;
        std::string invalid = "loader: bad byte ";
        invalid.push_back(static_cast<char>(0xFF));
        invalid += "\n";
        capture.add(CapturedLogLevel::Error, invalid.c_str());
        check(capture.first().find("\xEF\xBF\xBD") != std::string::npos,
              "invalid UTF-8 is replaced before it reaches Kotlin/JSON");
    }

    std::cout << "llama_error_capture: " << checks - failures << "/" << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
