// Closing contexts whose compute backend can no longer be waited for.
//
// llama.cpp waits for a context's backends before it frees anything of it, inside the context's
// destructor. A backend that has lost its device may answer that wait by throwing, and a throw out of a
// destructor ends the process: a turn already reported as failed then took the whole engine down as its
// session closed. So the wait is asked for here first, where a throw can be caught, and contexts that cannot
// be waited for are left as they are. What they hold returns only with the process, which bmoe::backend_lost
// (bmoe/session.h) tells the front-end.
//
// Nothing here names a backend, a device or a reason: what throws when it is waited for is not closed.
#pragma once

#include <functional>
#include <initializer_list>
#include <string>

struct llama_context;

namespace bmoe::detail {

using ContextWait = std::function<void(llama_context *)>;

// Whether every one of `contexts` can be waited for; a null one can. `why` gets the backend's own words.
// `wait` is llama_synchronize, given by hand in the tests.
bool contexts_can_close(std::initializer_list<llama_context *> contexts,
                        std::string * why = nullptr,
                        const ContextWait & wait = {});

// Frees `contexts` in the order given, or leaves every one of them: a context opened on another is asked
// for together with it, since llama.cpp does not close one while the other stays. False where they are left.
bool close_contexts(std::initializer_list<llama_context *> contexts);

// Contexts are left: said in the log, and by bmoe::backend_lost from here on. For an owner that asks
// contexts_can_close itself.
void note_contexts_left(const std::string & why);

} // namespace bmoe::detail
