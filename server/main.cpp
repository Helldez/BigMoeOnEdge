// bmoe-server: the engine behind the local web UI, and the application framework every UI of this
// project speaks to (docs/application-framework.md). Everything is in the library; this is the
// process around it.
#include "load_notice.h"
#include "server.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>

namespace {

#ifndef _WIN32
// Asked to stop (an app ending its engine, a service manager, Ctrl-C): the record of a load under way
// goes, then the signal ends the process as it would have. Only here, in the process: an app that runs
// the server on a thread of its own (iOS) keeps its own signals.
void on_stop_signal(int sig) {
    bmoe::server::LoadNotice::forget_loading_on_stop();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif

} // namespace

int main(int argc, char ** argv) {
#ifndef _WIN32
    std::signal(SIGTERM, on_stop_signal);
    std::signal(SIGINT, on_stop_signal);
#endif
    const int rc = bmoe::server::run(argc, argv);
    // Everything of the server's is closed by now. What is left is the lost device's driver, whose own
    // teardown at exit may wait for the device as the session's did: the process ends without it.
    if (rc == bmoe::server::k_exit_backend_lost) {
        std::fflush(nullptr);
        std::_Exit(rc);
    }
    return rc;
}
