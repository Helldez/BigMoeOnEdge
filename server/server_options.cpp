#include "server_options.h"

#include "access.h"
#include "listen_port.h"
#include "log_file.h"
#include "server_flags.h"

#include "bmoe/params.h"
#include "bmoe/probe.h"
#include "bmoe/version.h"

#include <cstdio>
#include <functional>
#include <limits>

namespace bmoe::server {

namespace {

// One of the server's own flags: how it reads, what the usage says of it, and what it sets.
struct ServerOption {
    enum class Value {
        None, // a switch
        Text, // takes a value
        Path, // takes a value that names a file or folder (server_flag_takes_path)
        Exit, // prints and ends the start (help, version)
    };
    std::vector<std::string> flags; // the spellings that mean it
    Value value;
    // The flag as the usage shows it; the help's lines, the first beside it, the rest below.
    std::string usage;
    std::string help;
    // Sets the option from the value given ("" for a switch); a refusal for a person, or "". An
    // Exit row prints instead, with argv[0].
    std::function<std::string(Options & o, const std::string & v)> apply;
    std::function<void(const char * argv0)> exit;
};

using V = ServerOption::Value;

std::string format(const char * fmt, long long a) {
    char buf[256];
    std::snprintf(buf, sizeof buf, fmt, a);
    return buf;
}

std::string https_only(std::string & url, const char * flag) {
    return url.compare(0, 8, "https://") != 0 ? std::string(flag) + " must be an https URL" : "";
}

const std::vector<ServerOption> & server_options() {
    static const std::vector<ServerOption> rows = [] {
        std::vector<ServerOption> r;
        const auto set = [](std::string Options::*field) {
            return [field](Options & o, const std::string & v) {
                o.*field = v;
                return std::string();
            };
        };
        const auto add = [](std::vector<std::string> Options::*field) {
            return [field](Options & o, const std::string & v) {
                (o.*field).push_back(v);
                return std::string();
            };
        };
        const auto on = [](bool Options::*field, bool value) {
            return [field, value](Options & o, const std::string &) {
                o.*field = value;
                return std::string();
            };
        };
        r.push_back({{flag::host},
                     V::Text,
                     "--host ADDR",
                     std::string("address to bind (default ") + k_default_host + "; anything else exposes the engine)",
                     set(&Options::host),
                     nullptr});
        r.push_back({{"--port"},
                     V::Text,
                     "--port N",
                     format("port (default %lld; 0 takes any free port and prints it)", k_default_port),
                     [](Options & o, const std::string & v) {
                         long long port = 0;
                         std::string err;
                         if (!parse_int_strict(v, 0, k_port_max, port, err)) return "--port " + err;
                         o.port = (int) port;
                         return std::string();
                     },
                     nullptr});
        r.push_back(
            {{"--port-fallback"},
             V::None,
             "--port-fallback",
             format("when the port is taken, listen on the next free one (%lld tried in all)", k_port_fallback_tries),
             on(&Options::port_fallback, true),
             nullptr});
        r.push_back({{"--port-file"},
                     V::Text,
                     "--port-file PATH",
                     "once listening, write the port to PATH (the digits and a newline):\n"
                     "how a program that started this server learns where it listens",
                     set(&Options::port_file),
                     nullptr});
        r.push_back({{flag::open},
                     V::None,
                     "--open",
                     "open the UI in the default browser once listening",
                     on(&Options::open_browser, true),
                     nullptr});
        r.push_back({{"--models-dir"},
                     V::Path,
                     "--models-dir PATH",
                     "where models are listed and downloaded (default: <data dir>/models)",
                     set(&Options::models_dir),
                     nullptr});
        r.push_back({{"--scan-dir"},
                     V::Path,
                     "--scan-dir PATH",
                     "also list the models in PATH and in the folders directly inside it,\n"
                     "loaded in place (repeatable; one level deep, links to folders skipped)",
                     add(&Options::scan_dirs),
                     nullptr});
        r.push_back({{flag::data_dir},
                     V::Path,
                     "--data-dir PATH",
                     "settings and models (default: the per-user application data folder)",
                     set(&Options::data_dir),
                     nullptr});
        r.push_back({{"--ui-dir"},
                     V::Path,
                     "--ui-dir PATH",
                     "the built web UI (default: ui/ beside this binary)",
                     set(&Options::ui_dir),
                     nullptr});
        r.push_back({{"--catalog"},
                     V::Path,
                     "--catalog PATH",
                     "the model catalog (default: catalog/models.json beside this binary);\n"
                     "the client catalog (clients.json) is read from the same folder",
                     set(&Options::catalog),
                     nullptr});
        r.push_back({{"--sources"},
                     V::Path,
                     "--sources PATH",
                     "the publishers and rules models are discovered by (default:\n"
                     "sources.json beside the catalog; none there, nothing is discovered)",
                     set(&Options::sources),
                     nullptr});
        r.push_back({{"--skills-dir"},
                     V::Path,
                     "--skills-dir PATH",
                     "the agent's bundled skills (default: skills/ beside this binary)",
                     set(&Options::skills_dir),
                     nullptr});
        r.push_back({{"--mcp-servers-config"},
                     V::Path,
                     "--mcp-servers-config PATH",
                     "the MCP servers whose tools the agent offers, as {\"mcpServers\": ...}\n"
                     "(default: mcp.json in the data folder, when it exists)",
                     set(&Options::mcp_config),
                     nullptr});
        r.push_back({{"--allow-origin"},
                     V::Text,
                     "--allow-origin URL",
                     "also accept requests from this browser origin (a UI dev server):\n"
                     "an exact origin such as http://host:5173; '*' is not a wildcard",
                     add(&Options::allow_origins),
                     nullptr});
        r.push_back({{flag::api_key},
                     V::Text,
                     "--api-key KEY",
                     "require this key on the API (Authorization: Bearer KEY); needed\n"
                     "with a --host beyond loopback. Other local users can read a\n"
                     "command line: prefer --api-key-file",
                     set(&Options::api_key),
                     nullptr});
        r.push_back({{flag::api_key_file},
                     V::Path,
                     "--api-key-file PATH",
                     "the same, with the key read from PATH (trailing newline ignored)",
                     set(&Options::api_key_file),
                     nullptr});
        r.push_back({{flag::no_api_key},
                     V::None,
                     "--no-api-key",
                     "listen beyond loopback with no key, on a network you trust",
                     on(&Options::no_api_key, true),
                     nullptr});
        r.push_back({{"--models-only"},
                     V::None,
                     "--models-only",
                     "local clients too may only open models from the folders models\n"
                     "are listed from (clients on the network always are)",
                     on(&Options::models_only, true),
                     nullptr});
        r.push_back({{"--chat-only"},
                     V::None,
                     "--chat-only",
                     "conversations are plain chat: no agent tools, workspaces or tasks",
                     on(&Options::chat_only, true),
                     nullptr});
        r.push_back({{"--preview-network"},
                     V::Text,
                     "--preview-network auto|on|off",
                     "whether a page the agent wrote, previewed in the UI, may reach the\n"
                     "internet (https) as any page you open can; it never reaches this\n"
                     "server. auto (default): on when listening on loopback only",
                     [](Options & o, const std::string & v) {
                         o.preview_network = v;
                         if (v != "auto" && v != "on" && v != "off")
                             return std::string("--preview-network takes auto, on or off");
                         return std::string();
                     },
                     nullptr});
        r.push_back({{"--auto"},
                     V::None,
                     "--auto | --no-auto",
                     "whether each load measures the machine and plans first, for this run\n"
                     "(default: the choice saved from the UI, on until someone turns it off)",
                     [](Options & o, const std::string &) {
                         o.auto_plan = 1;
                         return std::string();
                     },
                     nullptr});
        r.push_back({{"--no-auto"},
                     V::None,
                     "",
                     "",
                     [](Options & o, const std::string &) {
                         o.auto_plan = 0;
                         return std::string();
                     },
                     nullptr});
        r.push_back({{"--no-isolated-probes"},
                     V::None,
                     "--no-isolated-probes",
                     "the planner probes compute devices in this process instead of a child each",
                     on(&Options::isolated_probes, false),
                     nullptr});
        // Internal: the child of an isolated device probe (run_device_probe_child); not in the usage.
        r.push_back({{"--probe-device"}, V::Text, "", "", set(&Options::probe_device), nullptr});
        r.push_back({{"--hf-endpoint"},
                     V::Text,
                     "--hf-endpoint URL",
                     std::string("where Hugging Face repositories are read from (default ") + k_default_hf_endpoint +
                         "; a mirror)",
                     [](Options & o, const std::string & v) {
                         o.hf_endpoint = v;
                         while (!o.hf_endpoint.empty() && o.hf_endpoint.back() == '/')
                             o.hf_endpoint.pop_back();
                         if (o.hf_endpoint.compare(0, 8, "https://") != 0 &&
                             o.hf_endpoint.compare(0, 7, "http://") != 0)
                             return std::string("--hf-endpoint must be an http(s) URL");
                         return std::string();
                     },
                     nullptr});
        r.push_back({{"--feed-url"},
                     V::Text,
                     "--feed-url URL",
                     "the signed release feed backend packs and updates are read from\n"
                     "(https; default: this project's latest release)",
                     [](Options & o, const std::string & v) {
                         o.feed_url = v;
                         return https_only(o.feed_url, "--feed-url");
                     },
                     nullptr});
        r.push_back({{flag::parent_pid},
                     V::Text,
                     "--parent-pid PID",
                     "stop when process PID ends (the app that started this server)",
                     [](Options & o, const std::string & v) {
                         long long pid = 0;
                         std::string err;
                         if (!parse_int_strict(v, 1, std::numeric_limits<int>::max(), pid, err))
                             return std::string(flag::parent_pid) + " " + err;
                         o.parent_pid = (long) pid;
                         return std::string();
                     },
                     nullptr});
        r.push_back({{flag::autoload},
                     V::None,
                     "--autoload",
                     "load the model the settings name at start, and again when a request\n"
                     "finds none loaded (the request waits for it): what a service runs with",
                     on(&Options::autoload, true),
                     nullptr});
        r.push_back({{flag::log_file},
                     V::Path,
                     "--log-file PATH",
                     format("write the console's output to PATH instead, appended, moved aside at\n"
                            "start once it passes %lld MiB",
                            (long long) (k_log_rotate_bytes >> 20)),
                     set(&Options::log_file),
                     nullptr});
        r.push_back({{"-h", "--help"}, V::Exit, "-h, --help", "this text", nullptr, print_usage});
        r.push_back({{"--version"}, V::Exit, "    --version", "print the engine version", nullptr, [](const char *) {
                         std::printf("%s\n", version());
                     }});
        return r;
    }();
    return rows;
}

const ServerOption * find_option(const std::string & arg) {
    for (const ServerOption & o : server_options())
        for (const std::string & f : o.flags)
            if (arg == f) return &o;
    return nullptr;
}

// The usage's column the help starts at, past "  " and the widest flag that shares its line.
constexpr size_t k_usage_help_column = 23;

} // namespace

// What a chat front-end wants when nobody has said otherwise (server_options.h).
RunConfig server_defaults() {
    RunConfig c;
    c.chatml = true;         // a chat UI always renders the model's own chat template
    c.moe.enabled = true;    // this is the engine the UI exists for; a dense model turns it off at load
    c.moe.cache_auto = true; // with streaming on, no cache re-reads every expert every token (#186)
    c.n_ctx = RunConfig::ctx_for_clients;
    // No ceiling but the context: a raised context must lengthen the answer (#460).
    c.n_predict = k_chat_answer_tokens;
    c.decide.enabled = true; // POST /api/decide; costs nothing until a decision is asked for
    // Byte-identical and the measured best on every device; needs the fork's hook in the CPU
    // backend, which is a fact about the backend loaded, asked of it rather than assumed.
    // dt:srv.defaults.overlap
    c.moe.overlap = expert_ready_hook_available();
    return c;
}

void print_usage(const char * argv0) {
    std::string text = std::string("usage: ") + argv0 + " [options] [engine parameters]\n\n";
    const std::string indent(k_usage_help_column, ' ');
    for (const ServerOption & o : server_options()) {
        if (o.usage.empty()) continue; // internal, or shown on another row's line
        std::string line = "  " + o.usage;
        // A flag too wide to share its line puts its help on the next.
        if (line.size() + 1 > k_usage_help_column)
            line += "\n" + indent;
        else
            line.resize(k_usage_help_column, ' ');
        for (char c : o.help) {
            line += c;
            if (c == '\n') line += indent;
        }
        text += line + "\n";
    }
    text += "\n"
            "Engine parameters are the flags of the engine's parameter table (bmoe-cli --describe-params\n"
            "lists them; bmoe-cli's own run options, such as --plan-explain, are not among them). Given\n"
            "here, they hold for this run and outrank saved settings; -m loads that model at start.\n"
            "\n";
    text += std::string(argv0) +
            " connect [<agent> [--off]]: set a coding agent on this computer to use the running\n" +
            "server, or give its settings back (" + argv0 + " connect --help).\n" + argv0 +
            " service install|uninstall|start|stop|status: the server as a service of your init\n" +
            "system, started at login (" + argv0 + " service --help).\n";
    std::fputs(text.c_str(), stdout);
}

int parse_args(int argc, char ** argv, Options & o) {
    RunConfig scratch;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (const ServerOption * opt = find_option(a)) {
            if (opt->value == V::Exit) {
                opt->exit(argv[0]);
                return 0;
            }
            std::string v;
            if (opt->value != V::None) {
                if (i + 1 >= argc) {
                    std::fprintf(stderr, "missing value for %s\n", a.c_str());
                    return 1;
                }
                v = argv[++i];
            }
            const std::string err = opt->apply(o, v);
            if (!err.empty()) {
                std::fprintf(stderr, "bmoe-server: %s\n", err.c_str());
                return 2;
            }
            continue;
        }
        const FlagResult r = apply_flag(scratch, a.c_str(), i + 1 < argc ? argv[i + 1] : nullptr);
        if (!r.matched) {
            std::fprintf(stderr, "unknown arg: %s\n", a.c_str());
            print_usage(argv[0]);
            return 1;
        }
        if (!r.error.empty()) {
            std::fprintf(stderr, "bmoe-server: %s\n", r.error.c_str());
            return 2;
        }
        if (r.consumed_value) ++i;
        o.launch[r.param->key] = r.param->get(scratch);
    }
    if (!o.api_key_file.empty()) {
        if (!o.api_key.empty()) {
            std::fprintf(stderr, "bmoe-server: --api-key and --api-key-file are alternatives; choose one\n");
            return 2;
        }
        std::string err;
        if (!read_api_key_file(o.api_key_file, o.api_key, err)) {
            std::fprintf(stderr, "bmoe-server: %s\n", err.c_str());
            return 2;
        }
    }
    return -1;
}

bool server_flag_takes_path(const std::string & arg) {
    const ServerOption * o = find_option(arg);
    return o && o->value == V::Path;
}

} // namespace bmoe::server
