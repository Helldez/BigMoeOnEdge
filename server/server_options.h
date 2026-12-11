// The server's own command line: its options, the defaults a chat front-end wants, and the one
// table of flags the parser, the usage text and the service installer all read (server_options.cpp).
#pragma once

#include "feed.h"
#include "server.h"

#include "bmoe/config.h"

#include <map>
#include <string>
#include <vector>

namespace bmoe::server {

inline constexpr const char * k_default_hf_endpoint = "https://huggingface.co";

struct Options {
    std::string host = k_default_host;
    int port = k_default_port;
    bool port_fallback = false; // --port-fallback: a taken port moves the server to the next free one
    std::string port_file;      // --port-file: where the port taken is written once bound
    std::string ui_dir, models_dir, data_dir, catalog;
    std::string sources;    // --sources: where models are discovered from; default sources.json beside the catalog
    std::string skills_dir; // the agent's bundled skills; default skills/ beside this binary
    std::string mcp_config; // the MCP servers' config; default <data>/mcp.json
    std::vector<std::string> scan_dirs; // more directories whose models are listed, never written
    std::vector<std::string> allow_origins;
    std::string api_key;
    std::string api_key_file;             // --api-key-file: the key, read at start, never on the command line
    bool no_api_key = false;              // listen beyond loopback with no key, on purpose
    bool models_only = false;             // every client, local ones too, names models in the models folder only
    bool chat_only = false;               // conversations are plain chat: no agent tools, workspaces or tasks
    std::string preview_network = "auto"; // whether a workspace preview reaches the internet (preview_network_for)
    int auto_plan = -1;                   // --auto 1, --no-auto 0, -1 unsaid: the saved choice holds
    bool open_browser = false;
    bool autoload = false;       // load the model the settings name at start and whenever a request finds none
    std::string log_file;        // --log-file: the console's output goes here instead, rotated at start
    bool isolated_probes = true; // the planner asks each device in a child process first
    std::string hf_endpoint = k_default_hf_endpoint; // where repositories are listed and fetched from
    std::string feed_url = k_feed_url;               // the release feed, read only when a person asks
    long parent_pid = 0;                             // --parent-pid: stop when that process is gone
    std::string probe_device;                  // internal: this process IS such a child; probe this device and exit
    std::map<std::string, std::string> launch; // engine parameters given on the command line
};

// What a chat front-end wants when nobody has said otherwise. These are the server's defaults, not
// the engine's: the library keeps its own (an embedder's 0 still means "no cache"), and the CLI
// resolves its own the same way.
RunConfig server_defaults();

void print_usage(const char * argv0);

// Reads the command line into `o`: -1 to go on and serve; otherwise the code to exit with, what is
// wrong already said on stderr (or the help or version printed, with 0). Never exits itself: on iOS
// the server is a thread of the app.
int parse_args(int argc, char ** argv, Options & o);

// Whether `arg` is one of the server's own flags whose value is a path. The service installer makes
// each absolute, since the service starts from the executable's folder, not the shell the install
// was typed in; the engine's own path parameters are told apart by the parameter table.
bool server_flag_takes_path(const std::string & arg);

} // namespace bmoe::server
