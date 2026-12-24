// Which contexts a session closes (context_close.h). llama.cpp waits for a context's backends inside its
// destructor, where a backend that throws ends the process, so the wait is asked for first. The waits here
// are given by hand: what is checked is that a throw is an answer, whatever is thrown, and that it holds
// for every context asked about together.

#include "../core/src/engine/context_close.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace bmoe::detail;

namespace {

int failures = 0;

void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

} // namespace

int main() {
    // Never dereferenced: the waits below only compare them.
    int a = 0, b = 0;
    llama_context * target = reinterpret_cast<llama_context *>(&a);
    llama_context * draft = reinterpret_cast<llama_context *>(&b);

    std::vector<llama_context *> waited;
    const ContextWait answers = [&](llama_context * c) { waited.push_back(c); };
    check(contexts_can_close({draft, target}, nullptr, answers) &&
              waited == std::vector<llama_context *>{draft, target},
          "contexts whose backends answer are closed, each asked once");

    waited.clear();
    check(contexts_can_close({nullptr, target}, nullptr, answers) && waited == std::vector<llama_context *>{target},
          "a session without a draft context asks for the other alone");
    check(contexts_can_close({nullptr, nullptr}, nullptr, answers), "nothing open: nothing to wait for");

    std::string why;
    const ContextWait target_lost = [&](llama_context * c) {
        if (c == target) throw std::runtime_error("device gone");
    };
    check(!contexts_can_close({draft, target}, &why, target_lost) && why == "device gone",
          "one context that throws keeps both open, with the backend's words");
    check(contexts_can_close({draft}, nullptr, target_lost), "a context on a backend that answers closes alone");

    const ContextWait not_an_exception = [](llama_context *) { throw 7; };
    check(!contexts_can_close({target}, &why, not_an_exception) && !why.empty(),
          "whatever is thrown is an answer, not the end of the process");

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
