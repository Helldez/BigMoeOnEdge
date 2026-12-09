// `bmoe-server connect`: Connect and Disconnect from a terminal, for a server with no screen (a home
// server over SSH) or a person who prefers one. It asks the running server on this computer, the
// same routes the UI uses (docs/agent.md, "Connecting other apps"), so there is one Connect.
#pragma once

namespace bmoe::server {

// argv after `connect`. Returns the process exit code.
int run_connect_command(int argc, char ** argv);

} // namespace bmoe::server
