// The desktop app's own rules, apart from any window or process so they are tested on their own
// (tests/desktop_test.cpp): its preferences and their bounds, the arguments the server gets (the port
// it prefers among them; the server takes it or the next free one, listen_port.h), which pages may use the bridge, and
// which file may be run as an update. docs/desktop-app.md is the contract.
#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace bmoe::desktop {

using json = nlohmann::ordered_json;

// The preferences' bounds. A port below 1024 needs privileges a person's app does not have; the
// scale is the range the UI's own setting offers, past which its layout no longer holds.
inline constexpr int kMinPort = 1024;
inline constexpr int kMaxPort = 65535;
inline constexpr double kMinUiScale = 0.9;
inline constexpr double kMaxUiScale = 1.5;
// The file the preferences are kept in, in the server's data folder.
inline constexpr const char * kPrefsFile = "desktop.json";
// The key other devices use while the server serves the network, beside the preferences, readable
// by this user only. A file, so it never appears on a command line.
inline constexpr const char * kNetworkKeyFile = "network-key";
// Where the server writes the port it took (--port-file), beside the preferences.
inline constexpr const char * kServerPortFile = "server.port";

struct DesktopPrefs {
    bool close_to_tray = true; // closing the window keeps the app (and its server) running
    int port = 0;              // 0: the server's default port
    bool notifications = true;
    double ui_scale = 1.0;
    // The server listens on every address, behind the network key, instead of this computer only.
    bool serve_on_network = false;
};

json prefs_to_json(const DesktopPrefs & p);

// Apply the fields `patch` names to `p`. Unknown fields are ignored (an older app reading a newer
// file); a known one of the wrong type or out of bounds is refused, and nothing is applied.
bool merge_prefs(DesktopPrefs & p, const json & patch, std::string & err);

// The preferences in `path`, or the defaults when the file is missing or unreadable (with a
// warning for the latter, so a hand-edit gone wrong is said rather than lost silently).
DesktopPrefs load_prefs(const std::string & path, std::string & warning);
bool save_prefs(const std::string & path, const DesktopPrefs & p, std::string & err);

// "http://127.0.0.1:<port>": the server's origin, which every page the bridge answers is on.
std::string server_origin(int port);

// How the app learns that the server it started is serving. It asks the one route that needs no
// key under any access policy (the server's `/health`, check_access): serving on the network puts a
// key on every other route, and the app asks before it holds one, so asking `/api/info` read a
// running server as one that never started (#644). A 503 for an unloaded model is a
// serving engine. Only the dedicated startup reply asks the supervisor to keep waiting.
inline constexpr const char * kServerReadyPath = "/health";
struct ServerReadiness {
    bool serving = false;
    int step = 0;
    bool probing = false;
    std::string module;
};
ServerReadiness server_readiness(int status, const std::string & body);

// Whether `url` is a page of `origin`: the same scheme, host and port, and nothing more. A prefix
// match would take "http://127.0.0.1:8765.evil" for the server.
bool same_origin(const std::string & url, const std::string & origin);

// Whether `path` is a file the server downloaded and checked as an update: a regular file directly
// inside `updates_dir`, after links and `..` are resolved. The bridge runs nothing else.
bool is_update_file(const std::string & path, const std::string & updates_dir);

// A new network key: 32 random bytes as hex.
std::string new_network_key();

// The key in `path`, made and written there (this user only) when there is none or `replace` is
// set. "" with `err` when it could not be written.
std::string network_key(const std::string & path, bool replace, std::string & err);

// What the server is started with: `server_path` is bmoe-server beside the app; `preferred_port` is
// the port the person chose (0: the server's default), which the server takes or, when it is in use,
// the next free one after it, and writes the one it took to `port_file`; `resources_dir`,
// when the app is a bundle whose web UI, catalog and bundled skills sit apart from the code, holds
// ui/, catalog/ and skills/; `data_dir` is passed on when the app was given one; `parent_pid` is the app's, so the
// server stops when the app is gone however it ended; `network_key_file`, when not "", serves the
// network behind the key in that file, and this computer alone otherwise.
struct ServerLaunch {
    std::string server_path;
    std::vector<std::string> args;
};
ServerLaunch server_launch(const std::string & server_path,
                           const std::string & resources_dir,
                           const std::string & data_dir,
                           int preferred_port,
                           const std::string & port_file,
                           long parent_pid,
                           const std::string & network_key_file,
                           const std::vector<std::string> & extra_args);

// The script every page of the window starts with: `window.bmoeDesktop`, over the native
// bindings, and links to other sites opened in the browser rather than in the window. The native
// side answers only pages of the server's origin (same_origin); this script is convenience, not
// the guard.
std::string bridge_script();

// A JSON string literal of `s`, for a value handed into a script.
std::string js_string(const std::string & s);

} // namespace bmoe::desktop
