// What a test of the server's own policy puts in place of the engine and the planner, so the HTTP
// path runs on a real socket with no model (tests/server_app_test.cpp). Handed to run() through
// Embedding::seams; every field left empty is the real one. Kept out of server.h, which an app that
// links the server includes and which stays standard-library-only.
#pragma once

#include "hosted_session.h"
#include "planner_adapter.h"

#include <functional>

namespace bmoe::server {

struct ServerSeams {
    // Opens what a load installs (hosted_session.h).
    SessionOpener open_session;
    // Makes an auto load's plan of a config from what the server hands the planner (make_plan).
    std::function<PlanOutcome(const RunConfig & cfg, const PlanInputs & in)> plan;
    // Hears the port the server listens on as soon as it is bound, before any slow start-up work (with
    // --port 0, the one the system chose).
    std::function<void(int port)> bound;
    // Whether a compute backend is lost to this process (bmoe::backend_lost).
    std::function<bool()> backend_lost;
    // Load the compute backends at start. A test with a scripted engine computes nothing, and leaves
    // them out so its start does not wait on the machine's driver (a GPU library compiled at load).
    bool load_backends = true;
    // A deliberately stuck test module should not keep a gate waiting the full driver bound.
    int backend_probe_seconds = 0;
    // The home folder whose agents Connect sets up ("" is the user's own): a test keeps its hands off
    // the real ones.
    std::string home;
};

} // namespace bmoe::server
