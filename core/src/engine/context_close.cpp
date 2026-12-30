#include "context_close.h"

#include "bmoe/log.h"
#include "bmoe/session.h"

#include "llama.h"

#include <atomic>
#include <exception>

namespace bmoe {
namespace {
std::atomic<bool> g_backend_lost{false}; // the process's, as the device and the memory are
}

bool backend_lost() {
    return g_backend_lost;
}

namespace detail {

bool contexts_can_close(std::initializer_list<llama_context *> contexts, std::string * why, const ContextWait & wait) {
    // dt:req.backend-failed.close
    for (llama_context * c : contexts) {
        if (!c) continue;
        try {
            wait ? wait(c) : llama_synchronize(c);
        } catch (const std::exception & e) {
            if (why) *why = e.what();
            return false;
        } catch (...) {
            if (why) *why = "unknown error";
            return false;
        }
    }
    return true;
}

bool close_contexts(std::initializer_list<llama_context *> contexts) {
    std::string why;
    if (!contexts_can_close(contexts, &why)) {
        note_contexts_left(why);
        return false;
    }
    for (llama_context * c : contexts)
        if (c) llama_free(c);
    return true;
}

void note_contexts_left(const std::string & why) {
    g_backend_lost = true;
    log_printf(LogLevel::Error,
               "a compute backend no longer answers (%s): what it computed on is left as it is, since closing it "
               "would end the engine at once; the memory it holds returns when the engine is started again",
               why.c_str());
}

} // namespace detail
} // namespace bmoe
