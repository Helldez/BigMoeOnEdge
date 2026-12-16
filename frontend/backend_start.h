// A driver can stop a process in a module's initializer. Ask in a disposable copy of
// the front-end first. Both front-ends use the same record and the same child protocol.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace bmoe::frontend {

inline constexpr int kBackendProbeSeconds = 120;

using PreparePack = void (*)(const std::vector<std::string> &);
using BackendProgress = std::function<void(const std::string & file, bool probing)>;

// Called before normal argument parsing. The child inherits all backend defaults, opens
// just its named module and exits before a server can bind a port or another probe can run.
std::optional<int> backend_probe_child(int argc, char ** argv, PreparePack prepare = nullptr);

struct BackendStart {
    std::string data_dir;
    std::vector<std::string> pack_dirs;
    PreparePack prepare = nullptr;
    BackendProgress progress;
    int timeout_seconds = kBackendProbeSeconds;
    bool device_child = false;
};

// Returns the warnings a UI must show. The CLI gets the same words through the log.
std::vector<std::string> start_backends(const BackendStart & start);

} // namespace bmoe::frontend
