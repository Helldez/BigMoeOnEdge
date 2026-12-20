#pragma once
// What of llama.cpp's and ggml's own log reaches the process's stderr.
//
// Left alone, both write every line they log, DEBUG included: about 1200 lines of graph-input
// bookkeeping per model load, one load per isolated probe child, so an `--auto` run printed ~9700
// and the engine's own lines were lost among them (#287). The bridge installed here keeps
// llama.cpp's output what it was for everything else - the same text, to wherever the callback it
// replaces wrote it - and drops DEBUG unless RunConfig::llama_debug_log asks for it.
//
// It also knows one thing llama.cpp cannot: when a decode fails because the ENGINE asked it to
// stop. A cancel reaches llama.cpp through the abort callback as GGML_STATUS_ABORTED, which it
// reports as three ERROR lines ("graph_compute: ... failed with error 1", "process_ubatch: failed
// to compute graph", "llama_decode: failed to decode"). While such an abort is in flight, ERROR
// lines are demoted to DEBUG. The window opens only when the abort callback answers yes because
// of a cancel (never for a fatal streaming error, which is a real failure) and closes when the
// call that was cancelled returns, so what it can hide is what that cancelled decode logged.
//
// llama.cpp's public API only: llama_log_get / llama_log_set (which sets ggml's logger too).
#include "ggml.h"

#include <string>
#include <vector>

namespace bmoe::detail {

// The line-by-line decision, apart from the process-wide state so it can be tested. One per
// thread: a CONT line continues the message the same thread logged last, so it follows that
// message's fate - shown if it was shown, dropped if it was dropped.
class LlamaLogFilter {
public:
    bool pass(ggml_log_level level, bool debug, bool cancelling) {
        if (level == GGML_LOG_LEVEL_CONT) return last_;
        const bool demoted = cancelling && level == GGML_LOG_LEVEL_ERROR;
        last_ = debug || (level != GGML_LOG_LEVEL_DEBUG && !demoted);
        return last_;
    }

private:
    bool last_ = true;
};

// Install the bridge, once per process; later calls do nothing. The callback it replaces (the
// default stderr writer, or an embedder's own) receives every line that passes.
void install_llama_log();

// Show llama.cpp's DEBUG lines (RunConfig::llama_debug_log). Process-wide, like the log itself.
void set_llama_log_debug(bool on);

// Bracket an abort the engine requested. Counted, so two sessions cancelling at once each close
// only their own window.
void llama_log_cancel_begin();
void llama_log_cancel_end();

// The ERROR lines llama.cpp logs on the calling thread while one is alive, whether or not they reach
// stderr: what a call that failed said about why. A model that does not load comes back as a null
// pointer, and the reason ("error loading model: ...") is only in the log, which a person reading the
// failure on a phone or in a UI never sees. Nested ones on a thread: the innermost hears the lines
// until it ends, then the one around it again. It needs the bridge installed.
class LlamaErrorCapture {
public:
    LlamaErrorCapture();
    ~LlamaErrorCapture();
    LlamaErrorCapture(const LlamaErrorCapture &) = delete;
    LlamaErrorCapture & operator=(const LlamaErrorCapture &) = delete;

    // The first line captured, which is where llama.cpp names the cause before its summary lines,
    // without the function name it starts with or its line end, as valid UTF-8 (a byte of the file
    // llama.cpp quotes that is not becomes U+FFFD). Empty when nothing was logged.
    std::string first() const;

    // Called by the bridge: one piece of a line (a CONT piece continues the line before it).
    void add(ggml_log_level level, const char * text);

private:
    LlamaErrorCapture * outer_;
    std::vector<std::string> lines_;
    bool in_error_ = false;
};

} // namespace bmoe::detail
