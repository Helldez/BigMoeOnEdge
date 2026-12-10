// The HTTP face of bmoe-server, and its composition root (server.h).
//
// Composes the engine (one EngineHost), the configuration (SettingsStore), the model files
// (ModelLibrary) and the event stream (EventBus) behind the HTTP API in docs/server-api.md, and
// serves the UI's static files. Like bmoe-cli it is a front-end: every engine tunable arrives
// through the parameter table, and nothing here knows a parameter by more than its key. Who may
// reach the API is decided in access.h; this file only reads the request and answers.
#include "server.h"

#include "access.h"
#include "agent.h"
#include "agent_routes.h"
#include "agent_store.h"
#include "client_watch.h"
#include "cpu_thermal.h"
#include "anthropic_messages.h"
#include "api_paths.h"
#include "connect.h"
#include "connect_command.h"
#include "decide_protocol.h"
#include "engine_host.h"
#include "openai_chat.h"
#include "openai_responses.h"
#include "llama_compat.h"
#include "text_completion.h"
#include "event_bus.h"
#include "feed.h"
#include "feed_key.h"
#include "hf_repo.h"
#include "http_fetch.h"
#include "server_seams.h"
#include "json_util.h"
#include "listen_port.h"
#include "model_discover.h"
#include "model_inspect.h"
#include "model_library.h"
#include "device_pictures.h"
#include "run_log.h"
#include "plan_view.h"
#include "planner_adapter.h"
#include "platform.h"
#include "settings_store.h"
#include "stream_keepalive.h"
#include "update_service.h"
#include "url_entry.h"

#include "log_file.h"
#include "server_flags.h"
#include "service_manager.h"

#include "bmoe/config.h"
#include "bmoe/measured_knobs.h"
#include "bmoe/model_records.h"
#include "backend_env.h"
#include "user_dirs.h"
#include "bmoe/params.h"
#include "bmoe/probe.h"
#include "bmoe/session.h"
#include "bmoe/version.h"

#include <cpp-httplib/httplib.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace bmoe;
using namespace bmoe::server;

namespace {

constexpr const char * kDefaultHfEndpoint = "https://huggingface.co";
constexpr int kHfSearchLimit = 20; // repositories a search answers with: a screen's worth
// Lone files of a listing read for their split keys when a set of it is missing a shard (hf_repo.h):
// one small request each, so a bound, past what a repository puts beside its models.
constexpr size_t kHfStandInReads = 16;
// Ways one set may be completed, each listed as a model of its own: a choice of a few, not a matrix.
constexpr size_t kHfStandInWays = 8;

// The server's workers. A request holds one for its whole life: an event stream for as long as a UI
// is open, a chat turn while it runs and while it waits its place in line. Those are bounded
// (k_max_event_streams, one running turn, k_max_waiting_turns waiting), and the pool is wider than
// all of them together, so a full set of streams and a full line still leave workers for the short
// requests (config, models, the UI's files) that keep the UI working. Seven: a browser opens six
// connections to one host, so a page load is served in one round, with one to spare. 32 in all.
constexpr size_t kShortRequestWorkers = 7;
constexpr size_t kWorkerThreads = k_max_event_streams + 1 + k_max_waiting_turns + kShortRequestWorkers;
// Connections accepted while every worker is busy. Past this the server closes the next one at once:
// a client that floods the port gets refused rather than an unbounded queue in this process.
constexpr size_t kMaxQueuedRequests = 64;
// A request body: a conversation with its images inline as base64 (a screenshot is a few MiB, a
// third more once encoded), never a model file.
constexpr size_t kMaxRequestBytes = 64ull << 20;
// How often an idle event stream is pinged: what keeps it open through a proxy that drops a silent
// connection, and the write that finds a client that stopped reading.
constexpr std::chrono::seconds kEventPingInterval{15};
// How often an idle event stream looks for its client. A stream's place is one of a few, and a UI
// that reloads takes a new one at once: a client that closed its connection must not hold the old
// one until the next ping. The same second a waiting chat turn looks with (TurnQueue::enter), and
// a running one for a client that left (stream_keepalive.h, client_watch.h).
constexpr std::chrono::seconds kEventLivenessPoll{1};
// A burst of frames (an answer's last tokens, done, the state, the conversation idle) is followed,
// once nothing more comes for this long, by an empty comment. WebKit's fetch stream (the desktop
// app on macOS, Safari, every browser on iOS) can hold a burst's last chunk until more bytes arrive:
// without this a finished answer read as still writing until the next ping, 15 s later.
constexpr std::chrono::milliseconds kEventBurstSettle{50};
constexpr const char * kEventNudge = ":\n\n";
// The keep-alive an idle stream gets: an SSE comment, which every client skips.
constexpr const char * kSsePing = ": ping\n\n";
// How often a server started by an app (--parent-pid) looks for it.
constexpr std::chrono::seconds kParentPollInterval{1};
// A client that vanishes without closing (a phone that drops off Wi-Fi) is invisible to the checks
// above: nothing comes back to read, and pings that small never fill the send buffer, so without a
// bound from TCP its stream would keep one of the few places until the stack's own retransmission
// limit, many minutes. These bound it:
// - unacknowledged data is given up after a minute: longer than the stall of a phone moving from
//   Wi-Fi to cellular, short enough that the place is free before a person reloads twice;
constexpr int kTcpUnackedTimeoutS = 60;
// - a connection with nothing in flight is probed after the ping interval, every 5 s, 3 times.
constexpr int kTcpKeepAliveIdleS = 15;
constexpr int kTcpKeepAliveIntervalS = 5;
constexpr int kTcpKeepAliveProbes = 3;

// Set on the listening socket, the one place the library offers (svr.set_socket_options). A stack
// that copies a listener's TCP options to the connections it accepts applies them to every client;
// one that does not keeps its defaults for the options it does not copy. Each option is set where
// the system's headers define it: what the stack can do, not which system it is.
void set_listener_options(socket_t sock) {
    // The port is this server's alone. The library's default shares it (SO_REUSEPORT where the stack
    // has it, SO_REUSEADDR elsewhere, which on Windows lets any program bind over a listening port):
    // a second process bound beside this one would be handed part of the connections, bearer key and
    // all, and a bind that succeeds would not mean the port was free. An exclusive bind where the
    // stack offers one; elsewhere only the reuse that lets a restart bind past its old connections
    // still closing, which no stack extends to a port another socket listens on.
#if defined(SO_EXCLUSIVEADDRUSE)
    httplib::set_socket_opt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    httplib::set_socket_opt(sock, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    httplib::set_socket_opt(sock, SOL_SOCKET, SO_KEEPALIVE, 1);
#if defined(TCP_KEEPIDLE)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPIDLE, kTcpKeepAliveIdleS);
#elif defined(TCP_KEEPALIVE)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPALIVE, kTcpKeepAliveIdleS); // the older name, seconds
#endif
#if defined(TCP_KEEPINTVL)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPINTVL, kTcpKeepAliveIntervalS);
#endif
#if defined(TCP_KEEPCNT)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPCNT, kTcpKeepAliveProbes);
#endif
#if defined(TCP_USER_TIMEOUT)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_USER_TIMEOUT, kTcpUnackedTimeoutS * 1000); // milliseconds
#elif defined(TCP_RXT_CONNDROPTIME)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_RXT_CONNDROPTIME, kTcpUnackedTimeoutS);
#elif defined(TCP_MAXRT)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_MAXRT, kTcpUnackedTimeoutS);
#endif
}

struct Options {
    std::string host = kDefaultHost;
    int port = kDefaultPort;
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
    std::string hf_endpoint = kDefaultHfEndpoint; // where repositories are listed and fetched from
    std::string feed_url = kFeedUrl;              // the release feed, read only when a person asks
    long parent_pid = 0;                          // --parent-pid: stop when that process is gone
    std::string probe_device;                     // internal: this process IS such a child; probe this device and exit
    std::map<std::string, std::string> launch;    // engine parameters given on the command line
};

// What a chat front-end wants when nobody has said otherwise. These are the server's defaults, not
// the engine's: the library keeps its own (an embedder's 0 still means "no cache"), and the CLI
// resolves its own the same way.
RunConfig server_defaults() {
    RunConfig c;
    c.chatml = true;         // a chat UI always renders the model's own chat template
    c.moe.enabled = true;    // this is the engine the UI exists for; a dense model turns it off at load
    c.moe.cache_auto = true; // with streaming on, no cache re-reads every expert every token (#186)
    c.n_ctx = RunConfig::ctx_for_clients;
    // No ceiling but the context: a raised context must lengthen the answer (#460).
    c.n_predict = kChatAnswerTokens;
    c.decide.enabled = true; // POST /api/decide; costs nothing until a decision is asked for
    // Byte-identical and the measured best on every device; needs the fork's hook in the CPU
    // backend, which is a fact about the backend loaded, asked of it rather than assumed.
    // dt:srv.defaults.overlap
    c.moe.overlap = expert_ready_hook_available();
    return c;
}

void print_usage(const char * argv0) {
    std::printf("usage: %s [options] [engine parameters]\n"
                "\n"
                "  --host ADDR          address to bind (default %s; anything else exposes the engine)\n"
                "  --port N             port (default %d; 0 takes any free port and prints it)\n"
                "  --port-fallback      when the port is taken, listen on the next free one (%d tried in all)\n"
                "  --port-file PATH     once listening, write the port to PATH (the digits and a newline):\n"
                "                       how a program that started this server learns where it listens\n"
                "  --open               open the UI in the default browser once listening\n"
                "  --models-dir PATH    where models are listed and downloaded (default: <data dir>/models)\n"
                "  --scan-dir PATH      also list the models in PATH and in the folders directly inside it,\n"
                "                       loaded in place (repeatable; one level deep, links to folders skipped)\n"
                "  --data-dir PATH      settings and models (default: the per-user application data folder)\n"
                "  --ui-dir PATH        the built web UI (default: ui/ beside this binary)\n"
                "  --catalog PATH       the model catalog (default: catalog/models.json beside this binary);\n"
                "                       the client catalog (clients.json) is read from the same folder\n"
                "  --sources PATH       the publishers and rules models are discovered by (default:\n"
                "                       sources.json beside the catalog; none there, nothing is discovered)\n"
                "  --skills-dir PATH    the agent's bundled skills (default: skills/ beside this binary)\n"
                "  --mcp-servers-config PATH\n"
                "                       the MCP servers whose tools the agent offers, as {\"mcpServers\": ...}\n"
                "                       (default: mcp.json in the data folder, when it exists)\n"
                "  --allow-origin URL   also accept requests from this browser origin (a UI dev server):\n"
                "                       an exact origin such as http://host:5173; '*' is not a wildcard\n"
                "  --api-key KEY        require this key on the API (Authorization: Bearer KEY); needed\n"
                "                       with a --host beyond loopback. Other local users can read a\n"
                "                       command line: prefer --api-key-file\n"
                "  --api-key-file PATH  the same, with the key read from PATH (trailing newline ignored)\n"
                "  --no-api-key         listen beyond loopback with no key, on a network you trust\n"
                "  --models-only        local clients too may only open models from the folders models\n"
                "                       are listed from (clients on the network always are)\n"
                "  --chat-only          conversations are plain chat: no agent tools, workspaces or tasks\n"
                "  --preview-network auto|on|off\n"
                "                       whether a page the agent wrote, previewed in the UI, may reach the\n"
                "                       internet (https) as any page you open can; it never reaches this\n"
                "                       server. auto (default): on when listening on loopback only\n"
                "  --auto | --no-auto   whether each load measures the machine and plans first, for this run\n"
                "                       (default: the choice saved from the UI, on until someone turns it off)\n"
                "  --no-isolated-probes the planner probes compute devices in this process instead of a child each\n"
                "  --hf-endpoint URL    where Hugging Face repositories are read from (default %s; a mirror)\n"
                "  --feed-url URL       the signed release feed backend packs and updates are read from\n"
                "                       (https; default: this project's latest release)\n"
                "  --parent-pid PID     stop when process PID ends (the app that started this server)\n"
                "  --autoload           load the model the settings name at start, and again when a request\n"
                "                       finds none loaded (the request waits for it): what a service runs with\n"
                "  --log-file PATH      write the console's output to PATH instead, appended, moved aside at\n"
                "                       start once it passes %d MiB\n"
                "  -h, --help           this text\n"
                "      --version        print the engine version\n"
                "\n"
                "Engine parameters are the flags of the engine's parameter table (bmoe-cli --describe-params\n"
                "lists them; bmoe-cli's own run options, such as --plan-explain, are not among them). Given\n"
                "here, they hold for this run and outrank saved settings; -m loads that model at start.\n"
                "\n"
                "%s connect [<agent> [--off]]: set a coding agent on this computer to use the running\n"
                "server, or give its settings back (%s connect --help).\n"
                "%s service install|uninstall|start|stop|status: the server as a service of your init\n"
                "system, started at login (%s service --help).\n",
                argv0, kDefaultHost, kDefaultPort, kPortFallbackTries, kDefaultHfEndpoint,
                (int) (kLogRotateBytes >> 20), argv0, argv0, argv0, argv0);
}

// -1: continue; otherwise the exit code.
int parse_args(int argc, char ** argv, Options & o) {
    RunConfig scratch;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(1);
            }
            return argv[++i];
        };
        if (a == flag::host)
            o.host = next();
        else if (a == "--port") {
            long long port = 0;
            std::string err;
            if (!parse_int_strict(next(), 0, kPortMax, port, err)) {
                std::fprintf(stderr, "bmoe-server: --port %s\n", err.c_str());
                return 2;
            }
            o.port = (int) port;
        } else if (a == "--port-fallback")
            o.port_fallback = true;
        else if (a == "--port-file")
            o.port_file = next();
        else if (a == flag::open)
            o.open_browser = true;
        else if (a == "--models-dir")
            o.models_dir = next();
        else if (a == "--scan-dir")
            o.scan_dirs.push_back(next());
        else if (a == flag::data_dir)
            o.data_dir = next();
        else if (a == "--ui-dir")
            o.ui_dir = next();
        else if (a == "--catalog")
            o.catalog = next();
        else if (a == "--sources")
            o.sources = next();
        else if (a == "--skills-dir")
            o.skills_dir = next();
        else if (a == "--mcp-servers-config")
            o.mcp_config = next();
        else if (a == "--allow-origin")
            o.allow_origins.push_back(next());
        else if (a == flag::api_key)
            o.api_key = next();
        else if (a == flag::api_key_file)
            o.api_key_file = next();
        else if (a == flag::no_api_key)
            o.no_api_key = true;
        else if (a == "--models-only")
            o.models_only = true;
        else if (a == "--chat-only")
            o.chat_only = true;
        else if (a == "--preview-network") {
            o.preview_network = next();
            if (o.preview_network != "auto" && o.preview_network != "on" && o.preview_network != "off") {
                std::fprintf(stderr, "bmoe-server: --preview-network takes auto, on or off\n");
                return 2;
            }
        } else if (a == "--auto")
            o.auto_plan = 1;
        else if (a == "--no-auto")
            o.auto_plan = 0;
        else if (a == flag::autoload)
            o.autoload = true;
        else if (a == flag::log_file)
            o.log_file = next();
        else if (a == "--no-isolated-probes")
            o.isolated_probes = false;
        else if (a == "--probe-device")
            o.probe_device = next();
        else if (a == "--hf-endpoint") {
            o.hf_endpoint = next();
            while (!o.hf_endpoint.empty() && o.hf_endpoint.back() == '/')
                o.hf_endpoint.pop_back();
            if (o.hf_endpoint.compare(0, 8, "https://") != 0 && o.hf_endpoint.compare(0, 7, "http://") != 0) {
                std::fprintf(stderr, "bmoe-server: --hf-endpoint must be an http(s) URL\n");
                return 2;
            }
        } else if (a == flag::parent_pid) {
            long long pid = 0;
            std::string err;
            if (!parse_int_strict(next(), 1, std::numeric_limits<int>::max(), pid, err)) {
                std::fprintf(stderr, "bmoe-server: --parent-pid %s\n", err.c_str());
                return 2;
            }
            o.parent_pid = (long) pid;
        } else if (a == "--feed-url") {
            o.feed_url = next();
            if (o.feed_url.compare(0, 8, "https://") != 0) {
                std::fprintf(stderr, "bmoe-server: --feed-url must be an https URL\n");
                return 2;
            }
        } else if (a == "-h" || a == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (a == "--version") {
            std::printf("%s\n", version());
            return 0;
        } else {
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

// The first candidate that exists on disk, or "".
std::string first_existing(const std::vector<fs::path> & candidates) {
    std::error_code ec;
    for (const fs::path & p : candidates)
        if (!p.empty() && fs::exists(p, ec)) return p.u8string();
    return "";
}

void send_json(httplib::Response & res, const json & j, int status = 200) {
    res.status = status;
    res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
}

// `error` is for a person; `code`, when the failure has one, is what a client decides on.
void send_error(httplib::Response & res, int status, const std::string & msg, const std::string & code = "") {
    json body{{"error", msg}};
    if (!code.empty()) body["code"] = code;
    send_json(res, body, status);
}

bool is_messages_path(const std::string & path) {
    return path == "/v1/messages" || path.rfind("/v1/messages/", 0) == 0;
}
bool is_responses_path(const std::string & path) {
    for (const char * p : {"/v1/responses", "/responses"}) {
        const std::string root = p;
        if (path == root || path.rfind(root + "/", 0) == 0) return true;
    }
    return false;
}

// The error body the protocol of `path` defines: an Anthropic client and a Responses client each
// read only their own shape, from the refusals before routing as much as from a turn. Every other
// path answers in this API's.
void send_path_error(const std::string & path,
                     httplib::Response & res,
                     int status,
                     const std::string & msg,
                     const std::string & code = "") {
    if (is_messages_path(path)) return send_json(res, anthropic_error_json(status, msg, code), status);
    if (is_responses_path(path)) return send_json(res, responses_error_json(status, msg, code), status);
    send_error(res, status, msg, code);
}

// Every body this API reads is an object; anything else is refused here, so no handler reads a
// field out of an array or a number.
bool parse_body(const httplib::Request & req, httplib::Response & res, json & out) {
    if (req.body.empty()) {
        out = json::object();
        return true;
    }
    try {
        out = json::parse(req.body);
    } catch (const std::exception & e) {
        send_path_error(req.path, res, 400, std::string("invalid JSON body: ") + e.what(), "invalid_request");
        return false;
    }
    if (!out.is_object()) {
        send_path_error(req.path, res, 400, "the request body must be a JSON object", "invalid_request");
        return false;
    }
    return true;
}

bool starts_with(const std::string & s, const std::string & prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

// The machine's compute devices as a settings form offers them (params_json): what each backend
// declares, read once. The backends are registered before the first request, and a pack installed
// later loads on the next start, so the list does not change while the server runs. Declared facts
// only: no device is opened (probe_hardware's device half).
const std::vector<ParamDevice> & machine_devices() {
    static const std::vector<ParamDevice> devices = [] {
        std::vector<ParamDevice> out;
        for (const ComputeDevice & d : probe_hardware(nullptr).devices)
            if (d.usable != Tri::No) out.push_back({d.name, d.description, d.is_cpu, d.physical_id, d.backend});
        return out;
    }();
    return devices;
}

struct App {
    Options opt;
    EventBus bus;
    SettingsStore store;
    EngineHost host;
    ModelLibrary lib;
    std::atomic<long long> chat_seq{0};

    // The plan last shown, so "apply" applies what the person saw: the probes measure a live
    // machine, and a second run could plan differently.
    std::mutex plan_m;
    // One measurement at a time. The probes own the machine while they run - every core, and
    // gigabytes of uncached reads - so two at once measure each other, and nothing below them was
    // written to be entered twice.
    std::mutex measure_m;
    // One load at a time, from "unload the old model" to "the loader has the new one": a second
    // request waits its turn instead of planning for a machine the first is still changing.
    std::mutex load_m;
    PlanOutcome last_plan;
    // The plan the loaded model runs with, made on a quiet machine by the last auto load. Kept apart
    // from last_plan: a plan measured by hand with that model resident is a different, pessimistic
    // measurement and must not replace it.
    PlanOutcome load_plan;
    std::atomic<uint64_t> plan_seq{0};
    // The pictures a plan's devices are shown with (catalog/devices.json), and the runs this server
    // made, for a person to set a plan beside (GET /api/runs).
    DevicePictures pictures;
    RunLog runs;

    // The plan a change is tried against (POST /api/plan/try): the one the loaded model runs, else the
    // last one measured, as long as it is for the model the settings name. Not ok when there is none.
    PlanOutcome plan_to_change() {
        const std::string model = store.config().model_path;
        std::lock_guard<std::mutex> lk(plan_m);
        const bool runs_load = load_plan.ok && (last_plan.seq == 0 || last_plan.seq == load_plan.seq);
        const PlanOutcome & p = runs_load ? load_plan : last_plan;
        if (p.ok && p.basis && p.body.value("model", "") == model) return p;
        if (last_plan.ok && last_plan.basis && last_plan.body.value("model", "") == model) return last_plan;
        return {};
    }

    // What the rules would make of a model on this machine, priced on the rates the last plan
    // measured here (any model's: a machine's byte rates are its own). Empty before any measurement.
    ModelEstimate model_estimate() {
        std::shared_ptr<const PlanBasis> basis;
        {
            std::lock_guard<std::mutex> lk(plan_m);
            basis = last_plan.basis ? last_plan.basis : load_plan.basis;
        }
        if (!basis) return {};
        // The rules' price, set right by what this machine measured against what its plans expected
        // (RunLog::calibration): the same factor the screens show, from runs here, never a constant.
        return [basis, this](const ModelProfile & m) {
            json o = estimate_model(m, basis->facts.hw);
            if (!o.is_object() || !o.contains("tok_s")) return o;
            const double k = runs.calibration(o.value("regime", ""));
            if (k <= 0) return o;
            const double planned = o["tok_s"].get<double>();
            o["planned_tok_s"] = planned;
            o["calibration"] = k;
            o["tok_s"] = planned * k;
            o["s_per_token"] = 1.0 / (planned * k);
            o["text"] = "About " + decode_rate_text(planned * k) + " tokens a second here";
            return o;
        };
    }

    // Each model's last check that was priced (it carries a speed), kept in the data folder: after a
    // restart, before anything was measured again, the list still says how fast each model was priced
    // here, marked `estimate.kept`. A check priced again replaces it.
    std::string checks_path;
    std::mutex checks_m;
    json kept_checks = json::object();

    void load_kept_checks() {
        std::ifstream in(fs::u8path(checks_path), std::ios::binary);
        if (!in) return;
        try {
            json doc = json::parse(in);
            if (doc.is_object() && doc.value("version", 0) == 1 && doc.contains("checks") && doc["checks"].is_object())
                kept_checks = std::move(doc["checks"]);
        } catch (const std::exception &) {
            // A file that does not parse is a list not kept: the next priced check writes it again.
        }
    }
    bool kept_check(const std::string & id, json & out) {
        std::lock_guard<std::mutex> lk(checks_m);
        if (!kept_checks.contains(id)) return false;
        out = kept_checks[id];
        out["estimate"]["kept"] = true;
        return true;
    }
    void keep_check(const std::string & id, const json & facts) {
        if (checks_path.empty() || !facts.contains("estimate") || !facts["estimate"].is_object() ||
            !facts["estimate"].contains("tok_s"))
            return;
        std::lock_guard<std::mutex> lk(checks_m);
        kept_checks[id] = facts;
        std::string err;
        agent::write_file_atomic(checks_path, json{{"version", 1}, {"checks", kept_checks}}.dump(), false, err);
    }

    // A run begins: what it is and how it was set up, kept for GET /api/runs.
    void log_run_start(const RunConfig & requested) {
        json changed = json::array();
        for (const std::string & k : store.operator_keys()) {
            const ParamDesc * d = find_param(k);
            if (!d || k == "model") continue;
            Decision dec;
            dec.knob = k;
            dec.value = d->get(requested);
            changed.push_back({{"key", k}, {"label", d->label}, {"value_text", value_text(dec)}});
        }
        json e = {{"model", fs::u8path(requested.model_path).filename().u8string()},
                  {"path", requested.model_path},
                  {"started", (long long) std::time(nullptr)},
                  {"auto", auto_plan()},
                  {"changed", changed}};
        {
            std::lock_guard<std::mutex> lk(plan_m);
            if (load_plan.ok && load_plan.body.value("model", "") == requested.model_path) {
                const json summary = load_plan.body.value("summary", json::object());
                if (summary.is_object()) e["sentence"] = summary.value("sentence", "");
                e["regime"] = load_plan.body.value("regime", "");
                // What the model list prices this model at (estimate_model): the run's answer is set
                // beside the same price, so the factor it gives is the list's own error here.
                if (load_plan.basis) {
                    const json priced = estimate_model(load_plan.basis->facts.model, load_plan.basis->facts.hw);
                    if (priced.is_object()) {
                        e["priced_tok_s"] = priced.value("tok_s", 0.0);
                        e["regime"] = priced.value("regime", "");
                    }
                }
                const json predicted = load_plan.body.value("predicted", json::object());
                const double s = predicted.is_object() ? predicted.value("s_per_token", 0.0) : 0.0;
                e["predicted_tok_s"] = s > 0 ? 1.0 / s : 0.0;
            }
        }
        runs.begin(std::move(e));
    }

    // The network, for reading a repository (http_fetch.h), and where its bytes in flight go.
    std::unique_ptr<HttpFetch> net;
    std::string scratch_dir;
    // The models found at the publishers catalog/sources.json names (model_discover.h). Declared
    // after the network it reads through, so its refresh thread is joined while that still exists.
    std::unique_ptr<Discovery> discovery;
    // Headers of discovered families already read, so a family is weighed once per commit and run.
    HeaderCache headers;
    // The release feed, backend packs and updates (update_service.h); made once the backends are
    // known.
    std::unique_ptr<UpdateService> updates;

    App(Options o,
        std::string settings_path,
        std::string models_dir,
        std::string catalog,
        std::string added,
        std::string scratch,
        std::string routing_dir,
        const Embedding & embedding)
        : opt(std::move(o)), store(server_defaults(), std::move(settings_path)),
          host(bus,
               embedding.seams && embedding.seams->open_session ? embedding.seams->open_session
                                                                : SessionOpener(open_real_session)),
          lib(std::move(models_dir), opt.scan_dirs, std::move(catalog), std::move(added), opt.hf_endpoint, bus),
          net(embedding.fetch ? embedding.fetch(scratch) : curl_fetch(scratch, opt.hf_endpoint)),
          scratch_dir(std::move(scratch)), routing(std::move(routing_dir)) {
        host.set_routing_sink(
            [this](const std::string & model, const RoutingTrace & rec) { routing.keep(model, rec); });
        // A verdict is kept against the machine the plan of that model measured; with no plan of it
        // there is no machine to name, and it is not kept.
        host.set_knobs_sink([this](const std::string & model, const MeasuredKnobs & mk) {
            MeasuredKnobs rec = mk;
            {
                std::lock_guard<std::mutex> lk(plan_m);
                for (const PlanOutcome * p : {&load_plan, &last_plan})
                    if (p->ok && p->body.value("model", "") == model && !p->hardware.empty()) {
                        rec.hardware = p->hardware;
                        break;
                    }
            }
            if (rec.hardware.empty()) return;
            rec.engine = version();
            routing.keep_knobs(model, rec);
        });
        static const ServerSeams none;
        const ServerSeams & seams = embedding.seams ? *embedding.seams : none;
        plan_fn = seams.plan;
    }

    // The planner, the engine's own unless a test put another in (Embedding).
    std::function<PlanOutcome(const RunConfig &)> plan_fn;

    // A load's fallback (fallback_for) runs on the host's loader thread and reaches into the members
    // declared after the host (the routing store): the loader is joined while they are all alive.
    // Raised first on the way out: a load that ends meanwhile does not reach into what is going.
    std::atomic<bool> closing{false};
    ~App() {
        closing = true;
        host.unload();
    }

    // Each model's measurements, kept for the next plan of that file (bmoe/model_records.h).
    ModelRecords routing;

    // The models folder when none is chosen: <data dir>/models.
    std::string default_models_dir;

    // The folders the library lists: what the launch names (--models-dir, --scan-dir) over what a
    // person chose (store.model_folders), over the default. Applied at start and on every change; a
    // chosen folder that is gone (a drive unplugged) falls back to the default with a warning, and
    // stays chosen, so it comes back when the drive does.
    ModelLibrary::FolderRefusal apply_model_folders(const SettingsStore::ModelFolders & chosen) {
        const std::string dir = !opt.models_dir.empty()      ? opt.models_dir
                                : !chosen.models_dir.empty() ? chosen.models_dir
                                                             : default_models_dir;
        std::vector<std::string> scans = opt.scan_dirs;
        scans.insert(scans.end(), chosen.scan_dirs.begin(), chosen.scan_dirs.end());
        return lib.set_folders(dir, scans);
    }

    // /api/models, with which folders a person may change: those the launch named are fixed.
    json models_object() {
        json o = lib.list();
        const SettingsStore::ModelFolders chosen = store.model_folders();
        json launch_scans = json::array();
        for (const std::string & d : opt.scan_dirs)
            launch_scans.push_back(fs::u8path(d).generic_u8string());
        json chosen_scans = json::array();
        for (const std::string & d : chosen.scan_dirs)
            chosen_scans.push_back(fs::u8path(d).generic_u8string());
        o["folders"] = {
            {"default_models_dir", fs::u8path(default_models_dir).generic_u8string()},
            {"chosen_models_dir", chosen.models_dir.empty() ? "" : fs::u8path(chosen.models_dir).generic_u8string()},
            {"models_dir_at_launch", !opt.models_dir.empty()},
            {"launch_scan_dirs", launch_scans},
            {"chosen_scan_dirs", chosen_scans}};
        // The models loaded here, newest first (paths as the listing spells them).
        json recent = json::array();
        for (const std::string & p : store.recent_models())
            recent.push_back(fs::u8path(p).generic_u8string());
        o["recent"] = recent;
        return o;
    }

    // The agent (docs/agent.md): what it keeps, its runs and scheduler, and what its routes reach.
    // Declared after the host, so it is destroyed, and its runs stopped and joined, before the host.
    std::unique_ptr<agent::AgentStore> agent_store;
    std::unique_ptr<McpHub> mcp; // before the agent, so it outlives it
    std::unique_ptr<agent::Agent> agent;
    std::unique_ptr<Connections> connections;
    AgentRouteDeps agent_routes;

    json config_object(const json * rejected = nullptr) {
        const RunConfig cfg = store.config();
        // Judged as a load opens it: with streaming off, the knobs that only mean something on a
        // stream (the overlap the server arms by default among them) are dropped there, so they must
        // not mark the settings invalid here, nor go into the command a person copies.
        RunConfig opened = cfg;
        if (!opened.moe.enabled) drop_streaming_only(opened);
        const ValidationResult v = validate(opened);
        const std::vector<std::string> reload = host.reload_keys(cfg);
        json o = {{"values", config_values(cfg)},
                  {"user_keys", store.operator_keys()},
                  {"launch_keys", store.launch_keys()},
                  {"args", to_args(opened)},
                  {"valid", v.ok},
                  {"error", engine_message(v.error)},
                  {"reload_required", !reload.empty()},
                  {"reload_keys", reload},
                  {"plan", store.plan_decisions()},
                  {"auto_plan", auto_plan()}};
        if (rejected) o["rejected"] = *rejected;
        return o;
    }

    void publish_config() { bus.publish("config", config_object()); }

    // A saved model whose file is gone is forgotten (SettingsStore::forget_missing_model). A path
    // whose existence cannot be read is kept: only a file known to be gone is a reason to drop it.
    bool forget_missing_model() {
        return store.forget_missing_model([](const std::string & path) {
            std::error_code ec;
            return fs::exists(fs::u8path(path), ec) || ec;
        });
    }

    // Admitted only after taking measure_m; a queued measurement must never reset an active job.
    struct Planning {
        EngineHost & host;
        EngineHost::LoadJob job;
        ~Planning() {
            // dt:srv.plan.scope
            if (job) host.end_planning(job);
        }
    };

    // A measurement, with each stage announced as it starts (`plan_progress` events) and its end, so
    // a UI says which probe is running rather than waiting blind. The caller holds measure_m.
    PlanOutcome measure_plan(const EngineHost::LoadJob & job) {
        RunConfig cfg = store.planning_config();
        // The projector the load pairs (load_current, below) is priced by the plan, so it is paired
        // here first: a plan made without it would size the cache into the projector's bytes.
        // dt:srv.load.projector
        if (cfg.mmproj.empty()) cfg.mmproj = lib.projector_for(cfg.model_path);
        // The draft model of its folder, where the person named no draft: a side the plan weighs and
        // times (choose_spec), named in the run only where the plan arms it.
        // dt:srv.load.drafter
        if (!cfg.spec.enabled() && cfg.spec.drafter_file.empty())
            cfg.spec.drafter_file = lib.drafter_for(cfg.model_path);
        RoutingTrace kept;
        const bool have = routing.load(cfg.model_path, kept);
        // The knob verdicts kept for this model; a plan here always lets the first answer measure
        // what they do not cover, since the verdict has a place to be kept.
        std::vector<MeasuredKnobs> knobs;
        const bool have_knobs = routing.load_knobs(cfg.model_path, knobs);
        if (plan_fn) {
            PlanOutcome p = plan_fn(cfg);
            bus.publish("plan_progress", json{{"step", "done"}});
            p.seq = ++plan_seq;
            return p;
        }
        // The probes compute: on the engine's thread, as everything that computes (engine_thread.h).
        PlanOutcome p = host.on_engine([&] {
            return make_plan(
                cfg, store.operator_keys(), opt.isolated_probes,
                [this](const std::string & step, const std::string & label, int index, int count) {
                    bus.publish("plan_progress",
                                json{{"step", step}, {"label", label}, {"index", index}, {"count", count}});
                },
                have ? &kept : nullptr, have_knobs ? &knobs : nullptr, /*measure_knobs*/ true, job.get());
        });
        bus.publish("plan_progress", json{{"step", "done"}});
        p.seq = ++plan_seq;
        return p;
    }

    // A client on the network names a model in a folder this server lists models from (the models
    // folder, the --scan-dir ones) and nowhere else: it may not have the server open any file its
    // user can read. A local client is the person at this machine, as
    // the access rules have it, unless --models-only confines it too.
    bool model_path_for(const httplib::Request & req, const json & v, json & out, std::string & err) const {
        out = v;
        if (!v.is_string() || (!opt.models_only && is_loopback_peer(req.remote_addr))) return true;
        std::string path;
        if (!confine_model_path(v.get<std::string>(), lib.model_roots(), path, err)) return false;
        out = path;
        return true;
    }

    // The model loaded now and what its plan's ledger says it holds: the memory a load of another
    // model gets back, since a load unloads first. Only the plan this session was loaded with
    // counts; one measured by hand afterwards, or a load with no plan, gives no account (0).
    LoadedSession loaded_session() {
        LoadedSession s;
        if (!host.loaded_or_loading()) return s;
        const std::string path = host.model_path();
        s.model = host.model_name();
        std::lock_guard<std::mutex> lk(plan_m);
        if (load_plan.ok && !path.empty() && load_plan.body.value("model", "") == path)
            s.held_bytes = load_plan.held_bytes;
        return s;
    }

    // On by default wherever there is a planner to ask: the point of measuring the machine is that
    // nobody has to tune it by hand. A person can turn it off and it stays off.
    bool auto_plan() const { return planner_available() && store.auto_plan(true); }

    // Load the configured model.
    //
    // In auto mode the plan is made first, and on a quiet machine: the session being replaced goes
    // before the probes, because its memory would otherwise read as taken and the plan would size
    // everything for a machine that is not this one. Values a person set stay pinned.
    //
    // A model this build does not stream (a dense one) cannot open with streaming on, so streaming
    // follows the model unless the user set it themselves.
    std::string load_current() {
        std::lock_guard<std::mutex> load(load_m);
        return load_current_locked();
    }

    // A request that needs a model: "" when one is ready, or loading (the turn then waits for it,
    // as a turn sent during a load does), or, with --autoload, when nothing was loaded and the
    // load of the model the settings name has just been asked for. Otherwise why the request is
    // refused (503 `no_model`). The load is asked for under load_m, so the requests that arrive
    // together ask once and the others find it loading.
    // A load under way, whoever started it (a person or --autoload), is a model coming: the turn waits
    // for it in the host's line. Refusing it would answer 503 for a model seconds from ready.
    std::string model_for_request() {
        // dt:srv.request.model
        if (host.model_coming()) return "";
        if (!opt.autoload) return "no model is loaded: load one from the Models page";
        if (store.config().model_path.empty()) return "no model is selected: choose one from the Models page";
        std::lock_guard<std::mutex> load(load_m);
        if (host.model_coming()) return "";
        return load_current_locked();
    }

    // The caller holds load_m.
    std::string load_current_locked() {
        if (store.config().model_path.empty()) return "no model selected";
        // What the run being replaced measured last, before its session goes.
        runs.measured(host.model_path(), host.last_turn());
        // Hold through the handoff: no standalone measurement may reset the admitted load's flag.
        // Cancellation/unload never takes this mutex, so it can signal the active job immediately.
        std::unique_lock<std::mutex> measuring(measure_m);
        Planning planning{host, nullptr};
        // The plan as made is what the load opens: no load is opened to try a side first. Where the
        // plan names a side of a decision across loads (the side it priced best, which this load
        // times as it serves), the other side is what opens if that one does not (fallback_for).
        PlanOutcome named, other;
        // dt:srv.load.auto
        if (auto_plan()) {
            host.unload();
            planning.job = host.begin_planning();
            // dt:srv.load.plan-admitted
            if (!planning.job) return "a model is already loading or being measured";
            PlanOutcome p = measure_plan(planning.job);
            // dt:srv.load.plan-stopped
            if (planning.job->load()) return k_load_stopped;
            // Rule evaluation can re-fit a placement: do it outside the acceptance lock, so a
            // cancel does not wait for that work. Only its result is committed under the lock.
            // dt:srv.load.other-side
            if (p.ok && p.names_side()) {
                other = plan_other_side(p);
                if (other.ok) named = p;
            }
            const bool accepted = host.accept_plan(planning.job, [&] {
                // dt:srv.load.plan-ok
                if (p.ok) {
                    store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
                    std::lock_guard<std::mutex> lk(plan_m);
                    load_plan = p;
                    last_plan = std::move(p);
                } else {
                    // No plan for this load: an earlier one, possibly another model's, must not
                    // open under its name (#718).
                    store.clear_plan();
                }
            });
            // dt:srv.load.plan-current
            if (!accepted) return k_load_stopped;
            publish_config();
        } else {
            // A load on the settings as they are runs no plan: an earlier auto load's must not be
            // answered as the one this session runs with. A plan layer the person applied stays
            // under their settings only for the model it was made for (SettingsStore::apply_plan).
            std::lock_guard<std::mutex> lk(plan_m);
            load_plan = PlanOutcome{};
        }
        const RunConfig requested = store.config();
        RunConfig effective = effective_config(requested);
        // A plan in two parts (RunConfig::fallback): the settings hold the part the load opens, and the
        // other is rebuilt from the plan's own values, as that part would be applied, and goes with it
        // to the session, which reopens as it where the device does not keep the model.
        {
            std::lock_guard<std::mutex> lk(plan_m);
            // dt:srv.load.fallback
            if (load_plan.ok && load_plan.has_fallback && !effective.trial.answer_device.empty())
                effective.fallback = std::make_shared<const RunConfig>(
                    effective_config(store.config_with_plan(load_plan.fallback_values)));
        }
        // A cancel after the result was accepted must still prevent record writes and the load.
        // load() checks the same job atomically at admission, closing the check/start gap.
        // dt:srv.load.record-current
        const auto records = [&] {
            mark_prefill_unconfirmed(effective);
            log_run_start(requested);
        };
        if (planning.job) {
            if (!host.accept_plan(planning.job, records)) return k_load_stopped;
        } else {
            records();
        }
        // dt:srv.load.with-other
        if (!other.ok) return host.load(effective, requested, std::nullopt, planning.job);
        return host.load(effective, requested, fallback_for(named, other), planning.job);
    }

    // A load that arms a prefill device says so in the model's record before it opens. The session
    // replaces the word once it has opened (MeasuredKnobs::prefill_verdict), and a load that never
    // returns leaves it, so the next plan of the model does not arm that device again. Only where a
    // plan of this model names the machine: a record is kept against it.
    void mark_prefill_unconfirmed(const RunConfig & c) {
        // dt:srv.load.prefill-unconfirmed
        if (c.prefill.device.empty()) return;
        MeasuredKnobs here;
        {
            std::lock_guard<std::mutex> lk(plan_m);
            if (!load_plan.ok || load_plan.body.value("model", "") != c.model_path) return;
            here.hardware = load_plan.hardware;
        }
        here.engine = version();
        std::vector<MeasuredKnobs> kept;
        if (routing.load_knobs(c.model_path, kept))
            if (const MeasuredKnobs * k = find_measured_knobs(kept, here.hardware, here.engine)) here = *k;
        routing.keep_knobs(c.model_path, here.armed_unconfirmed(c.prefill.device));
    }

    // The other side of the plan `named`, for a load whose side would not open (EngineHost::OpenFallback):
    // once the other side has opened, its plan becomes the load's, and the failure is kept against the
    // side `named` named (MeasuredKnobs::*_unviable), one more on the count this machine keeps for the
    // model. The next plan may name the side once more; from MeasuredKnobs::unviable_max failures on,
    // it loses in every plan.
    EngineHost::OpenFallback fallback_for(const PlanOutcome & named, const PlanOutcome & other) {
        EngineHost::OpenFallback fb;
        fb.requested = store.config_with_plan(other.values);
        fb.effective = effective_config(fb.requested);
        fb.taken = [this, other, named](const std::string & error) {
            log_printf(LogLevel::Warn, "the plan's side could not be opened (%s); its other side was loaded instead",
                       error.c_str());
            const std::string model = named.body.value("model", "");
            // dt:srv.loader.taken
            if (named.names_side() && !model.empty() && !named.hardware.empty()) {
                std::vector<MeasuredKnobs> kept;
                MeasuredKnobs rec;
                if (routing.load_knobs(model, kept))
                    if (const MeasuredKnobs * k = find_measured_knobs(kept, named.hardware, version())) rec = *k;
                record_side_unviable(named.basis->facts.plan.config.trial, rec);
                rec.hardware = named.hardware;
                rec.engine = version();
                routing.keep_knobs(model, rec);
            }
            PlanOutcome p = other;
            p.seq = ++plan_seq;
            store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
            {
                std::lock_guard<std::mutex> lk(plan_m);
                load_plan = p;
                last_plan = std::move(p);
            }
            publish_config();
        };
        return fb;
    }

    // The config a load opens for the settings `requested`.
    RunConfig effective_config(const RunConfig & requested) {
        RunConfig effective = requested;
        const std::vector<std::string> ops = store.operator_keys();
        const bool pinned = std::find(ops.begin(), ops.end(), "moe-stream") != ops.end();
        // A readable file with no routed experts this engine streams runs as plain mmap, unless the
        // operator pinned streaming on, in which case the engine refuses the load with its reason.
        const ModelLibrary::ModelFacts facts = lib.probe(requested.model_path);
        // dt:srv.load.streamable
        if (effective.moe.enabled && !pinned && !facts.arch.empty() && !facts.streamable) effective.moe.enabled = false;
        if (!effective.moe.enabled) drop_streaming_only(effective);
        // The projector beside the model, unless one was named: a model whose folder holds its
        // mmproj file reads images with nothing set.
        if (effective.mmproj.empty()) effective.mmproj = lib.projector_for(requested.model_path);
        return effective;
    }

    // Everything that only means something on a running stream, turned off with it. A default the
    // server arms (overlap) or a plan that declines streaming must not leave a config validate()
    // refuses; the knobs come back on their own the next time streaming does.
    static void drop_streaming_only(RunConfig & c) {
        c.moe.overlap = false;
        c.moe.io_two_wave = false;
        c.moe.predict_log = false;
        c.moe.predict_prefetch = false;
        c.moe.route_ahead = 0;
        c.moe.row_stream = false;
        c.trial.overlap = false;
    }
};

// ── a model from a Hugging Face repository (hf_repo.h) ──
// Three steps, each a request the UI makes in turn: list what a repository holds, inspect one
// model's header against this machine, add it to the catalog. The download is then the catalog's,
// by id, as for every other entry. The server fetches only from its endpoint, with a repository
// id and paths it validated; a token a person pastes is used for the request and kept nowhere.
struct HfRequest {
    HfRef ref;
    std::string name, token;
};

// The request's repository, model name and token; false with the response already sent.
bool read_hf_request(const httplib::Request & req, httplib::Response & res, HfRequest & out, bool need_name) {
    json body;
    if (!parse_body(req, res, body)) return false;
    if (!body.contains("repo") || !body["repo"].is_string()) {
        send_error(res, 400, "repo must be a repository id or URL string", "invalid_request");
        return false;
    }
    std::string err;
    if (!parse_hf_ref(body["repo"].get<std::string>(), out.ref, err)) {
        // Its own code: a UI falls back to a search on it, and on nothing else.
        send_error(res, 400, err, "not_a_repo");
        return false;
    }
    if (body.contains("token")) {
        if (!body["token"].is_string()) {
            send_error(res, 400, "token must be a string", "invalid_request");
            return false;
        }
        out.token = body["token"].get<std::string>();
    }
    if (body.contains("name") && body["name"].is_string()) out.name = body["name"].get<std::string>();
    if (out.name.empty()) out.name = out.ref.file;
    if (need_name && out.name.empty()) {
        send_error(res, 400, "name must be the model's first file in the repository", "invalid_request");
        return false;
    }
    return true;
}

// The repository's models, fetched and parsed; false with the response already sent.
bool list_hf_models(App & app, httplib::Response & res, const HfRequest & r, std::vector<HfModel> & models) {
    std::string body, err;
    if (!app.net->get(hf_tree_url(app.opt.hf_endpoint, r.ref), 0, 0, r.token, body, err)) {
        send_error(res, 502, "could not read " + r.ref.repo + ": " + err, "upstream");
        return false;
    }
    json tree;
    try {
        tree = json::parse(body);
    } catch (const std::exception &) {
        send_error(res, 502, "the listing of " + r.ref.repo + " is not JSON", "upstream");
        return false;
    }
    if (!parse_hf_tree(tree, models, err)) {
        send_error(res, 404, r.ref.repo + ": " + err, "not_found");
        return false;
    }
    const std::vector<HfFile> candidates = hf_stand_in_candidates(models, kHfStandInReads);
    if (!candidates.empty())
        complete_split_sets(
            models, read_split_parts(*app.net, app.opt.hf_endpoint, r.ref, candidates, r.token, app.scratch_dir),
            kHfStandInWays);
    return true;
}

bool find_hf_model(httplib::Response & res, const HfRequest & r, const std::vector<HfModel> & models, HfModel & out) {
    for (const HfModel & m : models)
        if (m.name == r.name) {
            out = m;
            return true;
        }
    send_error(res, 404, r.ref.repo + " has no model named " + r.name, "not_found");
    return false;
}

json hf_model_json(const HfModel & m) {
    json files = json::array();
    for (const HfFile & f : m.files)
        files.push_back({{"path", f.path}, {"bytes", f.bytes}});
    return json{{"name", m.name},   {"quant", m.quant},         {"bytes", m.bytes}, {"role", m.role},
                {"count", m.count}, {"complete", m.complete()}, {"files", files}};
}

// A chat turn answered whole (no stream), watched for its client: one that leaves gives its turn up,
// while it waits and while its turn runs, the prefill included (client_watch.h). A turn the watch
// stopped is answered as one whose client left while it waited, 499 `client_gone`, not as an answer
// cut short.
ChatOutcome watched_chat(App & app,
                         const httplib::Request & req,
                         const ChatRequest & turn,
                         const std::function<bool(const TokenMetrics &)> & on_token) {
    ClientWatch watch([&req] { return req.is_connection_closed(); }, kEventLivenessPoll);
    ChatOutcome out = app.host.chat(turn, on_token, [&req] { return !req.is_connection_closed(); }, watch.stop_flag());
    if (watch.gone() && out.result.cancelled) {
        out.status = 499; // read only by a client that half-closed: one that left reads nothing
        out.code = error_code::client_gone;
        out.error = "the client left during its turn";
    }
    return out;
}

// One turn of an agent protocol (Anthropic Messages, OpenAI Responses): the chat endpoint's turn,
// answered whole through `answer` or streamed through `Stream` (AnthropicStream, ResponsesStream),
// whose frames are append-only (agent_protocol.h). `keepalive` is what the protocol writes while
// the turn waits its place in line, and whenever the turn itself has been silent for a ping
// interval (stream_keepalive.h).
template <class Stream, class Answer>
void agent_turn(App & app,
                const httplib::Request & req,
                httplib::Response & res,
                const ChatRequest & turn,
                bool stream,
                const ChatResponseMeta & meta,
                Answer answer,
                const std::string & keepalive) {
    if (!stream) {
        ChatOutcome out = watched_chat(app, req, turn, nullptr);
        if (out.status != 200) return send_path_error(req.path, res, out.status, out.error, out.code);
        ensure_tool_call_ids(out.result.tool_calls, meta.id);
        return send_json(res, answer(meta, out.result, finish_reason(out.result, out.n_predict)));
    }
    res.set_header("Cache-Control", "no-cache");
    res.set_header("X-Accel-Buffering", "no");
    res.set_chunked_content_provider(
        "text/event-stream", [&app, turn, meta, keepalive](size_t, httplib::DataSink & sink) {
            // As on the chat endpoint, a client that left stops this turn, its prefill included.
            const auto closed = [&sink] { return !sink.is_writable(); };
            StreamKeepalive out_stream([&sink](const std::string & f) { return sink.write(f.data(), f.size()); },
                                       keepalive, kEventPingInterval, closed, kEventLivenessPoll);
            Stream s(meta);
            out_stream.write(s.start());
            ChatOutcome out = app.host.chat(
                turn,
                [&](const TokenMetrics & m) {
                    return out_stream.alive() && out_stream.write(s.on_token(m.text, m.reasoning, m.tool_calls));
                },
                [&] { return out_stream.write(keepalive); }, out_stream.stop_flag());
            if (out.status != 200) {
                out_stream.write(s.error(out.status, out.error, out.code));
            } else {
                ensure_tool_call_ids(out.result.tool_calls, meta.id);
                out_stream.write(s.finish(out.result, finish_reason(out.result, out.n_predict)));
            }
            out_stream.stop();
            sink.done();
            return true;
        });
}

// The prompt a chat request renders to, in tokens, by the loaded model's own template and
// tokenizer: the count a turn would decode from an empty context. Images are not counted by the
// text tokenizer (the projector sizes them), and with no model ready there is no tokenizer: both
// fall back to the estimate.
int count_prompt_tokens(App & app, const ChatRequest & turn) {
    for (const ChatMessage & m : turn.messages)
        if (!m.images.empty()) return estimate_prompt_tokens(turn);
    GenerateRequest gr;
    gr.messages = turn.messages;
    gr.tools = turn.tools;
    gr.tool_choice = turn.tool_choice;
    gr.think = turn.think;
    gr.reasoning_effort = turn.reasoning_effort;
    gr.json_schema = turn.json_schema;
    int n = -1;
    app.host.with_session([&](const HostedSession & s) {
        std::string prompt, err;
        if (s.render_chat(gr, prompt, err)) n = (int) s.tokenize(prompt, true, true).size();
    });
    return n >= 0 ? n : estimate_prompt_tokens(turn);
}

// llama-server's own endpoints beside the protocols (llama_compat.h), for the clients written for
// it: health, properties, metrics, the slot, the tokenizer and the template. Read-only: none of
// them runs a turn, so none waits in the line.
void register_llama_routes(httplib::Server & svr, App & app) {
    svr.Get(R"(/(?:v1/)?health)", [&](const httplib::Request &, httplib::Response & res) {
        if (app.host.ready()) return send_json(res, json{{"status", "ok"}});
        if (app.host.model_coming()) return send_error(res, 503, "Loading model", "loading");
        const std::string why = app.host.load_error();
        send_error(res, 503, why.empty() ? std::string("no model is loaded") : "no model is loaded: " + why,
                   error_code::no_model);
    });

    svr.Get("/props", [&](const httplib::Request &, httplib::Response & res) {
        const RunConfig cfg = app.store.api_config();
        PropsFacts f;
        f.n_ctx = cfg.n_ctx;
        app.host.with_session([&](const HostedSession & s) { f.n_ctx = s.n_ctx(); });
        f.n_predict = cfg.n_predict;
        f.temperature = cfg.sampling.temp;
        f.top_k = cfg.sampling.top_k;
        f.top_p = cfg.sampling.top_p;
        f.seed = cfg.sampling.seed;
        f.presence_penalty = cfg.sampling.presence_penalty;
        f.frequency_penalty = cfg.sampling.frequency_penalty;
        f.repeat_penalty = cfg.sampling.repeat_penalty;
        f.repeat_last_n = cfg.sampling.penalty_last_n;
        f.model_name = app.host.model_name();
        f.model_path = app.host.model_path();
        f.vision = app.host.vision();
        f.build = std::string("bmoe ") + version();
        send_json(res, props_json(f));
    });

    svr.Get("/metrics", [&](const httplib::Request &, httplib::Response & res) {
        res.set_content(app.host.scrape_metrics(), "text/plain; version=0.0.4");
    });

    svr.Get("/slots", [&](const httplib::Request &, httplib::Response & res) {
        int n_ctx = 0;
        if (!app.host.with_session([&](const HostedSession & s) { n_ctx = s.n_ctx(); }))
            return send_error(res, 503, "no model is loaded", error_code::no_model);
        send_json(res, slots_json(n_ctx, app.host.generating()));
    });

    svr.Post("/tokenize", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        TokenizeRequest tr;
        std::string err;
        if (!parse_tokenize_request(body, tr, err)) return send_error(res, 400, err, "invalid_request");
        json tokens = json::array();
        const bool ok = app.host.with_session([&](const HostedSession & s) {
            for (const int32_t t : s.tokenize(tr.content, tr.add_special, tr.parse_special)) {
                if (tr.with_pieces)
                    tokens.push_back({{"id", t}, {"piece", token_piece_json(s.token_piece(t))}});
                else
                    tokens.push_back(t);
            }
        });
        if (!ok) return send_error(res, 503, "no model is loaded", error_code::no_model);
        send_json(res, json{{"tokens", tokens}});
    });

    svr.Post("/detokenize", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        std::vector<int32_t> tokens;
        std::string err;
        if (!parse_detokenize_request(body, tokens, err)) return send_error(res, 400, err, "invalid_request");
        std::string text;
        bool valid = false;
        if (!app.host.with_session([&](const HostedSession & s) { valid = s.detokenize(tokens, text); }))
            return send_error(res, 503, "no model is loaded", error_code::no_model);
        if (!valid) return send_error(res, 400, "a token id is outside the model's vocabulary", "invalid_request");
        send_json(res, json{{"content", text}});
    });

    // The prompt a chat request renders to, as the model's template writes it.
    svr.Post("/apply-template", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        OpenAiChatRequest cr;
        std::string err;
        if (!parse_chat_request(body, app.store.api_config(), cr, err))
            return send_error(res, 400, err, "invalid_request");
        GenerateRequest gr;
        gr.messages = cr.turn.messages;
        gr.tools = cr.turn.tools;
        gr.tool_choice = cr.turn.tool_choice;
        gr.think = cr.turn.think;
        gr.reasoning_effort = cr.turn.reasoning_effort;
        gr.json_schema = cr.turn.json_schema;
        std::string prompt;
        bool rendered = false;
        if (!app.host.with_session([&](const HostedSession & s) { rendered = s.render_chat(gr, prompt, err); }))
            return send_error(res, 503, "no model is loaded", error_code::no_model);
        if (!rendered) return send_error(res, 400, engine_message(err), "template_rejected");
        send_json(res, json{{"prompt", prompt}});
    });

    // What a request's prompt costs in tokens, without running it.
    svr.Post(R"(/(?:v1/)?chat/completions/input_tokens)", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        OpenAiChatRequest cr;
        std::string err;
        if (!parse_chat_request(body, app.store.api_config(), cr, err))
            return send_error(res, 400, err, "invalid_request");
        send_json(res, json{{"input_tokens", count_prompt_tokens(app, cr.turn)}});
    });
    svr.Post(R"(/(?:v1/)?responses/input_tokens)", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        ResponsesRequest rr;
        std::string err;
        if (!parse_responses_request(body, app.store.api_config(), rr, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        send_json(res, json{{"object", "response.input_tokens"}, {"input_tokens", count_prompt_tokens(app, rr.turn)}});
    });
}

void register_routes(httplib::Server & svr, App & app) {
    svr.Get("/api/info", [&](const httplib::Request &, httplib::Response & res) { send_json(res, app.host.info()); });

    svr.Get("/api/params", [&](const httplib::Request &, httplib::Response & res) {
        // The plan in force, where there is one: which backend it keeps for a card two drive, and what
        // it found against a device, in its own words (its `devices`).
        std::vector<ParamDevice> devices = machine_devices();
        {
            std::lock_guard<std::mutex> lk(app.plan_m);
            const PlanOutcome & p = app.last_plan.ok ? app.last_plan : app.load_plan;
            if (p.ok) {
                const auto kept = p.values.find("device-list");
                for (ParamDevice & d : devices) {
                    if (kept != p.values.end())
                        d.preferred = ("," + kept->second + ",").find("," + d.name + ",") != std::string::npos;
                    if (!p.body.contains("devices") || !p.body["devices"].is_array()) continue;
                    for (const json & v : p.body["devices"]) {
                        const std::string status = v.value("status", "");
                        if (v.value("name", "") != d.name || (status != "refused" && status != "unusable")) continue;
                        d.verdict = v.value("badge", "");
                        d.verdict_why = v.value("why", "");
                    }
                }
            }
        }
        res.set_content(params_json(app.store.defaults(), devices), "application/json");
    });

    svr.Get("/api/config",
            [&](const httplib::Request &, httplib::Response & res) { send_json(res, app.config_object()); });

    svr.Put("/api/config", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        const json values = body.value("values", json::object());
        const json reset = body.value("reset", json::array());
        if (!values.is_object() || !reset.is_array())
            return send_error(res, 400, "values must be an object and reset an array");
        if (body.contains("auto_plan")) {
            if (!body["auto_plan"].is_boolean()) return send_error(res, 400, "auto_plan must be a boolean");
            app.store.set_auto_plan(body["auto_plan"].get<bool>());
        }
        std::vector<std::string> reset_keys;
        for (const json & k : reset)
            if (k.is_string()) reset_keys.push_back(k.get<std::string>());
        // A path the engine WRITES to is not a setting a client may choose: whoever can reach this
        // port could otherwise have the server create or append to any file its user can. The model
        // path is the one path a client names, and it is only ever read.
        json accepted = json::object();
        json refused = json::object();
        for (auto it = values.begin(); it != values.end(); ++it) {
            const ParamDesc * d = find_param(it.key());
            std::string why;
            json model;
            // dt:srv.config.paths
            if (d && d->type == ParamType::Path && it.key() != "model")
                refused[it.key()] = "a file path other than the model is set at launch, not over the API";
            else if (it.key() == "model" && !app.model_path_for(req, it.value(), model, why))
                refused[it.key()] = why;
            else
                accepted[it.key()] = it.key() == "model" ? model : it.value();
        }
        json rejected = app.store.apply(accepted, reset_keys);
        rejected.update(refused);
        send_json(res, app.config_object(&rejected));
        app.publish_config();
    });

    svr.Post("/api/session/load", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (body.contains("model")) {
            if (!body["model"].is_string()) return send_error(res, 400, "model must be a path string");
            json model;
            std::string why;
            if (!app.model_path_for(req, body["model"], model, why))
                return send_error(res, 403, why, "outside_models_dir");
            app.store.apply(json{{"model", model}}, {});
            app.publish_config();
        }
        const std::string err = app.load_current();
        // dt:srv.load.stopped-code
        if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);
        if (!err.empty()) return send_error(res, 400, err);
        send_json(res, app.host.info(), 202);
    });

    svr.Post("/api/session/unload", [&](const httplib::Request &, httplib::Response & res) {
        app.host.unload();
        send_json(res, app.host.info());
        app.publish_config();
    });

    svr.Post("/api/cancel", [&](const httplib::Request &, httplib::Response & res) {
        app.host.cancel();
        send_json(res, json{{"ok", true}});
    });

    svr.Get(R"(/(?:v1/)?models)", [&](const httplib::Request &, httplib::Response & res) {
        json data = json::array();
        const std::string name = app.host.model_name();
        // `modalities` is not OpenAI's field: a client that wants to know whether to send an image
        // reads it; one that does not never looks.
        if (!name.empty())
            data.push_back({{"id", name},
                            {"object", "model"},
                            {"owned_by", "local"},
                            {"modalities", app.host.vision() ? json{"text", "image"} : json{"text"}}});
        send_json(res, json{{"object", "list"}, {"data", data}});
    });

    svr.Post(R"(/(?:v1/)?chat/completions)", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        OpenAiChatRequest cr;
        std::string err;
        if (!parse_chat_request(body, app.store.api_config(), cr, err))
            return send_error(res, 400, err, "invalid_request");
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_error(res, 503, why, error_code::no_model);

        ChatResponseMeta meta;
        meta.id = "chatcmpl-" + std::to_string(++app.chat_seq);
        meta.created = (long long) std::time(nullptr);
        meta.model = app.host.model_name();
        const auto dump = [](const json & j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };

        if (!cr.stream) {
            // The answer's logprobs come one token at a time, and only a token's own event carries them.
            json logprobs = json::array();
            const auto collect = [&](const TokenMetrics & m) {
                if (m.has_logprobs) logprobs.push_back(logprob_entry(m, cr.turn.top_logprobs));
                return true;
            };
            ChatOutcome out = watched_chat(
                app, req, cr.turn, cr.turn.logprobs ? std::function<bool(const TokenMetrics &)>(collect) : nullptr);
            if (out.status != 200) return send_error(res, out.status, out.error, out.code);
            ensure_tool_call_ids(out.result.tool_calls, meta.id);
            json body = completion_json(meta, out.result, finish_reason(out.result, out.n_predict));
            if (cr.turn.logprobs) body["choices"][0]["logprobs"] = json{{"content", logprobs}};
            body["timings"] = timings_json(out.result.summary);
            return send_json(res, body);
        }

        res.set_header("Cache-Control", "no-cache");
        res.set_header("X-Accel-Buffering", "no");
        res.set_chunked_content_provider("text/event-stream", [&app, cr, meta, dump](size_t, httplib::DataSink & sink) {
            // A silent stretch of the turn (a long prefill, a tool call sent only once parsed) is
            // bounded by a ping, as on the agent endpoints, and a client that left stops this turn,
            // its prefill included (stream_keepalive.h). The stop is this request's own: a write
            // that fails while another client's turn runs stops nothing of that turn.
            const auto closed = [&sink] { return !sink.is_writable(); };
            StreamKeepalive out_stream([&sink](const std::string & f) { return sink.write(f.data(), f.size()); },
                                       kSsePing, kEventPingInterval, closed, kEventLivenessPoll);
            auto write = [&](const std::string & frame) { out_stream.write(frame); };
            auto chunk = [&](const json & delta, const json & finish, const json & extra) {
                json c = chunk_json(meta, delta, finish);
                if (!extra.is_null()) c["bmoe"] = extra;
                write("data: " + dump(c) + "\n\n");
            };

            // Deltas, as the CLI's line protocol sends them: append the new tail; when the chat
            // parser reclassified text already sent (a closing reasoning tag), send the full state
            // with reset so the client replaces instead of appending.
            std::string sent_text, sent_reasoning;
            const auto stream_text = [&](const std::string & text) {
                // A JSON string value may contain a code point split across byte-fallback tokens.
                // Serializing an incomplete one with replacement would corrupt the final object.
                return cr.turn.json_schema.empty() ? text : text.substr(0, complete_utf8_prefix_size(text));
            };
            bool first = true;
            // Calls travel as the model writes them, argument by argument (ToolCallStream).
            ToolCallStream calls([id = meta.id](size_t i) { return tool_call_id(id, i); });
            ChatOutcome out = app.host.chat(
                cr.turn,
                [&](const TokenMetrics & m) {
                    if (!out_stream.alive()) return false;
                    json delta = json::object();
                    json extra = nullptr;
                    const std::string text = stream_text(m.text), reasoning = stream_text(m.reasoning);
                    if (first) delta["role"] = "assistant";
                    bool text_moved = true;
                    if (starts_with(text, sent_text) && starts_with(reasoning, sent_reasoning)) {
                        const std::string dt = text.substr(sent_text.size());
                        const std::string dr = reasoning.substr(sent_reasoning.size());
                        text_moved = !dt.empty() || !dr.empty();
                        if (!dt.empty()) delta["content"] = dt;
                        if (!dr.empty()) delta["reasoning_content"] = dr;
                    } else {
                        delta["content"] = text;
                        delta["reasoning_content"] = reasoning;
                        extra = json{{"reset", true}};
                    }
                    if (m.has_logprobs) {
                        // A token's logprobs ride on its own chunk, text or none (the parser may hold it).
                        json c = chunk_json(meta, delta, nullptr);
                        if (!extra.is_null()) c["bmoe"] = extra;
                        c["choices"][0]["logprobs"] =
                            json{{"content", json::array({logprob_entry(m, cr.turn.top_logprobs)})}};
                        write("data: " + dump(c) + "\n\n");
                    } else if (text_moved || first) {
                        chunk(delta, nullptr, extra);
                    }
                    first = false;
                    sent_text = text;
                    sent_reasoning = reasoning;
                    const json call_delta = tool_call_events_delta(calls.update(m.tool_calls));
                    if (!call_delta.is_null()) chunk(call_delta, nullptr, nullptr);
                    return out_stream.alive();
                },
                // Waiting for a turn: an SSE comment keeps the connection open through proxies
                // that time out a silent one, and a failed write is how a client that left is seen.
                [&] {
                    write(": waiting for a turn\n\n");
                    return out_stream.alive();
                },
                out_stream.stop_flag(),
                // llama-server's progress chunk: an empty assistant delta carrying where the prompt is.
                [&](const PrefillProgress & p) {
                    if (!cr.return_progress || !out_stream.alive()) return;
                    json c = chunk_json(meta, json{{"role", "assistant"}, {"content", nullptr}}, nullptr);
                    c["prompt_progress"] = prompt_progress_json(p);
                    write("data: " + dump(c) + "\n\n");
                });
            if (out.status != 200) {
                write("data: " + dump(json{{"error", {{"message", out.error}, {"code", out.code}}}}) + "\n\n");
            } else {
                // The per-token text can lag the final answer (the chat parser holds back what it
                // cannot classify yet), so close the gap before the last chunk: a client must end
                // with exactly the answer the turn produced.
                const std::string ft = stream_text(out.result.generated_text),
                                  fr = stream_text(out.result.reasoning_text);
                if (out_stream.alive() && (ft != sent_text || fr != sent_reasoning)) {
                    json delta = json::object();
                    json extra = nullptr;
                    if (starts_with(ft, sent_text) && starts_with(fr, sent_reasoning)) {
                        if (ft.size() > sent_text.size()) delta["content"] = ft.substr(sent_text.size());
                        if (fr.size() > sent_reasoning.size())
                            delta["reasoning_content"] = fr.substr(sent_reasoning.size());
                    } else {
                        delta["content"] = ft;
                        delta["reasoning_content"] = fr;
                        extra = json{{"reset", true}};
                    }
                    chunk(delta, nullptr, extra);
                }
                // What the parsed calls add to the streamed ones, and any call no token showed, whole.
                if (calls.opened() == 0) {
                    if (!out.result.tool_calls.empty()) {
                        ensure_tool_call_ids(out.result.tool_calls, meta.id);
                        chunk(tool_calls_delta(out.result.tool_calls), nullptr, nullptr);
                    }
                } else {
                    const json rest = tool_call_events_delta(calls.finish(out.result.tool_calls));
                    if (!rest.is_null()) chunk(rest, nullptr, nullptr);
                }
                {
                    json last = chunk_json(meta, json::object(), finish_reason(out.result, out.n_predict));
                    last["bmoe"] = json{{"summary", summary_json(out.result.summary, out.result.cancelled)}};
                    last["timings"] = timings_json(out.result.summary);
                    write("data: " + dump(last) + "\n\n");
                }
                if (cr.include_usage) write("data: " + dump(usage_chunk_json(meta, out.result.summary)) + "\n\n");
            }
            write("data: [DONE]\n\n");
            out_stream.stop();
            sink.done();
            return true;
        });
    });

    // A plain text completion, in llama-server's shape (/completion) and OpenAI's legacy one
    // (/v1/completions): the prompt continued as written, with no chat template (text_completion.h).
    const auto text_completion = [&](CompletionDialect dialect) {
        return [&app, dialect](const httplib::Request & req, httplib::Response & res) {
            json body;
            if (!parse_body(req, res, body)) return;
            TextCompletionRequest tr;
            std::string err;
            if (!parse_text_completion(body, dialect, app.store.api_config(), tr, err))
                return send_error(res, 400, err, "invalid_request");
            if (const std::string why = app.model_for_request(); !why.empty())
                return send_error(res, 503, why, error_code::no_model);
            ChatResponseMeta meta;
            meta.id = "cmpl-" + std::to_string(++app.chat_seq);
            meta.created = (long long) std::time(nullptr);
            meta.model = app.host.model_name();

            if (!tr.stream) {
                ChatOutcome out = watched_chat(app, req, tr.turn, nullptr);
                if (out.status != 200) return send_error(res, out.status, out.error, out.code);
                return send_json(res, text_completion_json(dialect, meta, out.result,
                                                           finish_reason(out.result, out.n_predict), tr.turn.prompt));
            }
            res.set_header("Cache-Control", "no-cache");
            res.set_header("X-Accel-Buffering", "no");
            res.set_chunked_content_provider("text/event-stream", [&app, tr, meta, dialect](size_t,
                                                                                            httplib::DataSink & sink) {
                const auto dump = [](const json & j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
                // A client that left stops this turn, its prefill included (stream_keepalive.h).
                const auto closed = [&sink] { return !sink.is_writable(); };
                StreamKeepalive out_stream([&sink](const std::string & f) { return sink.write(f.data(), f.size()); },
                                           kSsePing, kEventPingInterval, closed, kEventLivenessPoll);
                const auto write = [&](const json & j) { out_stream.write("data: " + dump(j) + "\n\n"); };
                // The text is the generation as written, so each token's text extends the last one's.
                // A piece goes out once it is whole UTF-8; the answer's end sends whatever is left,
                // whole or not, so a client always ends with every byte the model wrote.
                std::string sent;
                const auto send_up_to = [&](const std::string & text, bool last) {
                    const std::string upto = last ? text : text.substr(0, complete_utf8_prefix_size(text));
                    if (upto.size() > sent.size() && starts_with(upto, sent)) {
                        write(text_completion_chunk(dialect, meta, upto.substr(sent.size())));
                        sent = upto;
                    }
                };
                ChatOutcome out = app.host.chat(
                    tr.turn,
                    [&](const TokenMetrics & m) {
                        if (!out_stream.alive()) return false;
                        send_up_to(m.text, false);
                        return out_stream.alive();
                    },
                    [&] {
                        out_stream.write(": waiting for a turn\n\n");
                        return out_stream.alive();
                    },
                    out_stream.stop_flag());
                if (out.status != 200) {
                    write(json{{"error", {{"message", out.error}, {"code", out.code}}}});
                } else {
                    send_up_to(out.result.generated_text, true);
                    write(text_completion_last_chunk(dialect, meta, out.result,
                                                     finish_reason(out.result, out.n_predict), tr.turn.prompt,
                                                     tr.include_usage));
                }
                // OpenAI's stream ends with [DONE]; llama-server's /completion ends at its stop:true object.
                if (dialect == CompletionDialect::OpenAi) out_stream.write("data: [DONE]\n\n");
                out_stream.stop();
                sink.done();
                return true;
            });
        };
    };
    svr.Post(kLlamaCompletionPath, text_completion(CompletionDialect::Llama));
    svr.Post("/completions", text_completion(CompletionDialect::Llama));
    svr.Post("/v1/completions", text_completion(CompletionDialect::OpenAi));

    // The Anthropic Messages API, for Claude Code (anthropic_messages.h). The request names a model;
    // the loaded one answers, as on the chat endpoint.
    svr.Post(kAnthropicMessagesPath, [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        AnthropicRequest ar;
        std::string err;
        if (!parse_messages_request(body, app.store.api_config(), ar, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_path_error(req.path, res, 503, why, error_code::no_model);
        ChatResponseMeta meta;
        meta.id = "msg_" + std::to_string(++app.chat_seq);
        meta.created = (long long) std::time(nullptr);
        meta.model = app.host.model_name();
        agent_turn<AnthropicStream>(app, req, res, ar.turn, ar.stream, meta, message_json, AnthropicStream::ping());
    });

    // Counted by the loaded model's template and tokenizer; estimated with none ready (count_prompt_tokens).
    svr.Post("/v1/messages/count_tokens", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        AnthropicRequest ar;
        std::string err;
        if (!parse_messages_request(body, app.store.api_config(), ar, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        send_json(res, json{{"input_tokens", count_prompt_tokens(app, ar.turn)}});
    });

    // The OpenAI Responses API, for Codex CLI (openai_responses.h). Stateless: the whole
    // conversation comes in every request.
    svr.Post(R"(/(?:v1/)?responses)", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        ResponsesRequest rr;
        std::string err;
        if (!parse_responses_request(body, app.store.api_config(), rr, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_path_error(req.path, res, 503, why, error_code::no_model);
        ChatResponseMeta meta;
        meta.id = "resp_" + std::to_string(++app.chat_seq);
        meta.created = (long long) std::time(nullptr);
        meta.model = app.host.model_name();
        agent_turn<ResponsesStream>(app, req, res, rr.turn, rr.stream, meta, response_json, std::string(kSsePing));
    });

    // A decision: which of a list of choices the model would answer next, from one prefill and no
    // decode (docs/decide.md). Not streamed: there is nothing to stream, and the answer is one object.
    svr.Post("/api/decide", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        DecideRequest dr;
        std::string err;
        if (!parse_decide_request(body, dr, err)) return send_error(res, 400, err);
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_error(res, 503, why, error_code::no_model);
        DecideOutcome out = app.host.decide(dr, [&req] { return !req.is_connection_closed(); });
        if (out.status != 200) return send_error(res, out.status, out.error, out.code);
        send_json(res, decide_json(out.result));
    });

    // A stream holds a worker for as long as it is open, so the bus caps how many there are and the
    // place is taken here, before the 200: past the cap the answer is a 503 the client can retry.
    // A client that closed its connection is seen within a liveness poll; one that keeps it open
    // but stops reading is let go by the ping, whose write times out (the server's write timeout)
    // once the socket's buffer is full.
    svr.Get("/api/events", [&](const httplib::Request & req, httplib::Response & res) {
        std::shared_ptr<EventBus::Queue> q = app.bus.subscribe(is_loopback_peer(req.remote_addr));
        if (!q)
            return send_error(res, 503,
                              "too many event streams are open (" + std::to_string(k_max_event_streams) +
                                  "): close another tab or app connected to this server",
                              error_code::streams_full);
        res.set_header("Cache-Control", "no-cache");
        res.set_header("X-Accel-Buffering", "no");
        res.set_chunked_content_provider(
            "text/event-stream",
            [&app, q](size_t, httplib::DataSink & sink) {
                std::string f =
                    EventBus::frame("state", app.host.info()) + EventBus::frame("config", app.config_object());
                bool ok = sink.write(f.data(), f.size());
                auto last_write = std::chrono::steady_clock::now();
                bool nudge = false; // a burst was written and nothing has followed it yet
                while (ok) {
                    std::string frame;
                    if (!EventBus::next(*q, frame, nudge ? kEventBurstSettle : kEventLivenessPoll)) break;
                    if (frame.empty() && nudge) {
                        frame = kEventNudge;
                        nudge = false;
                    } else if (frame.empty()) {
                        if (!sink.is_writable()) break;
                        if (std::chrono::steady_clock::now() - last_write < kEventPingInterval) continue;
                        frame = kSsePing;
                    } else {
                        nudge = true;
                    }
                    ok = sink.write(frame.data(), frame.size());
                    last_write = std::chrono::steady_clock::now();
                }
                sink.done();
                return true;
            },
            // Runs however the response ends, the provider never called included (a client that
            // left before its headers were sent), so the place is always given back.
            [&app, q](bool) { app.bus.unsubscribe(q); });
    });

    svr.Get("/api/models",
            [&](const httplib::Request &, httplib::Response & res) { send_json(res, app.models_object()); });

    // Where models are kept: the folder downloads land in and the other folders listed. A path the
    // server writes to, so a local-only route (access.cpp), and a folder the launch named stays.
    svr.Put("/api/models/folders", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        SettingsStore::ModelFolders chosen = app.store.model_folders();
        if (body.contains("models_dir")) {
            if (!body["models_dir"].is_string()) return send_error(res, 400, "models_dir must be a string");
            const std::string d = body["models_dir"].get<std::string>();
            if (!app.opt.models_dir.empty() && !d.empty())
                return send_error(res, 409, "the models folder was set at launch (--models-dir)");
            chosen.models_dir = d;
        }
        if (body.contains("scan_dirs")) {
            if (!body["scan_dirs"].is_array()) return send_error(res, 400, "scan_dirs must be an array");
            chosen.scan_dirs.clear();
            for (const json & d : body["scan_dirs"]) {
                if (!d.is_string()) return send_error(res, 400, "scan_dirs must hold strings");
                chosen.scan_dirs.push_back(d.get<std::string>());
            }
        }
        const ModelLibrary::FolderRefusal r = app.apply_model_folders(chosen);
        if (r.status) return send_error(res, r.status, r.error);
        app.store.set_model_folders(chosen);
        app.bus.publish("models_folders", json::object());
        send_json(res, app.models_object());
    });

    svr.Post("/api/models/download", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("id") || !body["id"].is_string())
            return send_error(res, 400, "id must be a catalog id string", "invalid_request");
        const ModelLibrary::DownloadRefusal r = app.lib.start_download(body["id"].get<std::string>());
        if (r.status) return send_error(res, r.status, r.error);
        send_json(res, json{{"ok", true}}, 202);
    });

    // What a catalog entry is on this machine, before its download: the check /api/hf/inspect
    // makes of a repository's model, asked by the entry's id and read from the entry's own files.
    svr.Post("/api/models/inspect", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("id") || !body["id"].is_string())
            return send_error(res, 400, "id must be a catalog id string", "invalid_request");
        CatalogEntry e;
        const std::string id = body["id"].get<std::string>();
        json facts;
        std::string err;
        const ModelEstimate estimate = app.model_estimate();
        if (!estimate && app.kept_check(id, facts)) return send_json(res, facts);
        // A discovered family (GET /api/discover) is weighed on this machine (inspect_family): the answer
        // is the picked variant's check, and `picked.id` is the entry a download or an add uses.
        DiscoveredModel fam;
        if (!app.lib.entry(id, e) && app.discovery && app.discovery->family(id, fam)) {
            HfRef ref;
            ref.repo = fam.repo;
            ref.revision = fam.revision;
            if (!inspect_family(*app.net, app.opt.hf_endpoint, ref, fam.variants, id, app.scratch_dir,
                                app.lib.models_dir(), app.loaded_session(), app.headers, facts, err, estimate))
                return send_error(res, 502, "could not read the header of " + fam.repo + ": " + err, "upstream");
            app.keep_check(id, facts);
            return send_json(res, facts);
        }
        // A variant of a discovered family is checked by the same id it will have once added.
        if (!app.lib.entry(id, e) && !(app.discovery && app.discovery->entry(id, e)))
            return send_error(res, 404, "no catalog entry has this id", "not_found");
        if (!inspect_catalog_entry(*app.net, e, app.scratch_dir, app.lib.models_dir(), app.loaded_session(), facts, err,
                                   estimate))
            return send_error(res, 502, "could not read the header of " + e.title + ": " + err, "upstream");
        app.keep_check(id, facts);
        send_json(res, facts);
    });

    svr.Delete(R"(/api/models/download/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        const bool cancelled = app.lib.cancel_download(req.matches[1].str());
        send_json(res, json{{"ok", cancelled}}, cancelled ? 200 : 404);
    });

    // A catalog id, never a path: the library deletes only the `.part` files that entry names, in
    // the models folder (download_policy.h).
    svr.Delete(R"(/api/models/partial/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        uint64_t freed = 0;
        const ModelLibrary::DownloadRefusal r = app.lib.delete_partial(req.matches[1].str(), freed);
        if (r.status) return send_error(res, r.status, r.error);
        send_json(res, json{{"ok", true}, {"freed", freed}});
    });

    // A model of the models folder, named as the listing names it (`folder/name`), never a path:
    // the library deletes the files the folder's own scan groups under that name (model_delete.h).
    // Only the person at this machine deletes files: a client on the network, key or not, may not
    // (local_only_routes, access.h, refuses it before routing).
    svr.Delete(R"(/api/models/local/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        // Under the load lock: a load cannot start on the file between the check and the delete.
        std::lock_guard<std::mutex> load(app.load_m);
        const std::string loaded = app.host.loaded_or_loading() ? app.host.model_path() : "";
        uint64_t freed = 0;
        // `dir`: a folder the person added (Models, "Where models are kept"), whose models are theirs
        // to delete as well; a folder the launch named is the operator's and is not offered.
        const std::string root = req.has_param("dir") ? req.get_param_value("dir") : "";
        const ModelLibrary::DownloadRefusal r =
            app.lib.delete_model(req.matches[1].str(), root, app.store.model_folders().scan_dirs, loaded, freed);
        if (r.status) return send_error(res, r.status, r.error, r.status == 409 ? "in_use" : "");
        send_json(res, json{{"ok", true}, {"freed", freed}});
        if (app.forget_missing_model()) app.publish_config();
    });

    // A direct link to a gguf becomes a catalog entry (url_entry.h), and its download is then the
    // catalog's, by id. The server fetches what a client named here, so only a local client may (local_only_routes).
    svr.Post("/api/models/url", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("url") || !body["url"].is_string())
            return send_error(res, 400, "url must be a link to a gguf file", "invalid_request");
        UrlModel m;
        std::string err;
        if (!parse_model_url(body["url"].get<std::string>(), m, err)) return send_error(res, 400, err, "invalid_url");
        std::vector<uint64_t> sizes;
        bool timed_out = false;
        if (!fetch_url_sizes(*app.net, m, kUrlSizeDeadline, sizes, timed_out, err))
            return send_error(res, timed_out ? 504 : 502, err, "upstream");
        const CatalogEntry e = url_catalog_entry(m, sizes);
        err = app.lib.add_entry(e);
        if (!err.empty()) return send_error(res, 409, err);
        uint64_t total = 0;
        for (uint64_t n : sizes)
            total += n;
        send_json(res, json{{"id", e.id}, {"title", e.title}, {"quant", e.quant}, {"bytes", total}}, 201);
    });

    // Models found at the publishers catalog/sources.json names (model_discover.h): answered at once
    // from what is kept, refreshed in the background when stale or when `?refresh=1` asks. A model the
    // catalog already lists is left out. Each is a family (every variant of one repository), checked by
    // POST /api/models/inspect with its id, which answers the variant this machine should take
    // (`picked`); that variant is added by POST /api/hf/add with `repo` "<repo>/tree/<revision>" and its
    // `name`.
    svr.Get("/api/discover", [&](const httplib::Request & req, httplib::Response & res) {
        if (!app.discovery) return send_json(res, json{{"configured", false}, {"models", json::array()}});
        const Discovery::Snapshot s = app.discovery->snapshot(req.get_param_value("refresh") == "1");
        std::set<std::string> listed;
        const json lib = app.lib.list();
        if (lib.contains("catalog") && lib["catalog"].is_array())
            for (const json & c : lib["catalog"]) {
                listed.insert(c.value("id", ""));
                listed.insert("file:" + c.value("file", ""));
            }
        json models = json::array();
        for (const DiscoveredModel & d : s.models) {
            json j = discovered_json(app.opt.hf_endpoint, d);
            // A family the catalog already offers one variant of is the catalog's.
            bool known = false;
            for (const HfModel & v : d.variants) {
                const CatalogEntry ve = discovered_entry(app.opt.hf_endpoint, d, v);
                if (listed.count(ve.id) || (!ve.files.empty() && listed.count("file:" + ve.files[0].name)))
                    known = true;
            }
            if (known) continue;
            models.push_back(std::move(j));
        }
        send_json(res, json{{"configured", s.configured},
                            {"fetched_at", (long long) s.fetched_at},
                            {"stale", s.stale},
                            {"refreshing", s.refreshing},
                            {"error", s.error},
                            {"ttl_s", (long long) kDiscoverTtlSeconds},
                            {"models", models}});
    });

    // ── a model from a Hugging Face repository (hf_repo.h, the helpers above register_routes) ──
    svr.Post("/api/hf/search", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("query") || !body["query"].is_string())
            return send_error(res, 400, "query must be a string", "invalid_request");
        std::string query = body["query"].get<std::string>();
        while (!query.empty() && std::isspace((unsigned char) query.back()))
            query.pop_back();
        while (!query.empty() && std::isspace((unsigned char) query.front()))
            query.erase(query.begin());
        if (query.empty()) return send_error(res, 400, "query is empty", "invalid_request");
        std::string token;
        if (body.contains("token") && body["token"].is_string()) token = body["token"].get<std::string>();
        std::string text, err;
        if (!app.net->get(hf_search_url(app.opt.hf_endpoint, query, kHfSearchLimit), 0, 0, token, text, err))
            return send_error(res, 502, "could not search: " + err, "upstream");
        json hits;
        try {
            hits = json::parse(text);
        } catch (const std::exception &) {
            return send_error(res, 502, "the search answer is not JSON", "upstream");
        }
        std::vector<HfRepoHit> repos;
        if (!parse_hf_search(hits, repos, err)) return send_error(res, 502, err, "upstream");
        json out = json::array();
        for (const HfRepoHit & r : repos)
            out.push_back({{"id", r.id},
                           {"downloads", r.downloads},
                           {"likes", r.likes},
                           {"modified", r.modified},
                           {"gated", r.gated}});
        send_json(res, json{{"query", query}, {"repos", out}});
    });

    svr.Post("/api/hf/models", [&](const httplib::Request & req, httplib::Response & res) {
        HfRequest r;
        std::vector<HfModel> models;
        if (!read_hf_request(req, res, r, false) || !list_hf_models(app, res, r, models)) return;
        json out = json::array();
        for (const HfModel & m : models)
            out.push_back(hf_model_json(m));
        send_json(res, json{{"repo", r.ref.repo}, {"revision", r.ref.revision}, {"file", r.ref.file}, {"models", out}});
    });

    svr.Post("/api/hf/inspect", [&](const httplib::Request & req, httplib::Response & res) {
        HfRequest r;
        std::vector<HfModel> models;
        HfModel m;
        if (!read_hf_request(req, res, r, true) || !list_hf_models(app, res, r, models) ||
            !find_hf_model(res, r, models, m))
            return;
        json facts;
        std::string err;
        if (!inspect_remote_model(*app.net, app.opt.hf_endpoint, r.ref, m, r.token, app.scratch_dir,
                                  app.lib.models_dir(), app.loaded_session(), facts, err, app.model_estimate()))
            return send_error(res, 502, "could not read the header of " + m.name + ": " + err, "upstream");
        send_json(res, facts);
    });

    svr.Post("/api/hf/add", [&](const httplib::Request & req, httplib::Response & res) {
        HfRequest r;
        std::vector<HfModel> models;
        HfModel m;
        if (!read_hf_request(req, res, r, true) || !list_hf_models(app, res, r, models) ||
            !find_hf_model(res, r, models, m))
            return;
        if (!m.complete())
            return send_error(res, 409, r.ref.repo + ": " + m.name + " is a split set with shards missing",
                              "incomplete");
        const CatalogEntry e = hf_catalog_entry(app.opt.hf_endpoint, r.ref, m);
        const std::string err = app.lib.add_entry(e);
        if (!err.empty()) return send_error(res, 409, err);
        send_json(res, json{{"id", e.id}, {"title", e.title}, {"quant", e.quant}, {"bytes", m.bytes}}, 201);
    });

    svr.Delete(R"(/api/hf/entry/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        const std::string id = req.matches[1].str();
        if (!is_hf_catalog_id(id) && !is_url_catalog_id(id))
            return send_error(res, 404, "not an added entry", "not_found");
        const bool removed = app.lib.remove_entry(id);
        send_json(res, json{{"ok", removed}}, removed ? 200 : 404);
    });

    svr.Get("/api/plan", [&](const httplib::Request & req, httplib::Response & res) {
        if (!planner_available())
            return send_json(res, json{{"available", false},
                                       {"reason", "this build does not include the automatic hardware planner"}});
        // With a model loaded, the answer is a plan this server holds for it (plan_view.h, held_plan):
        // measuring again now would count that model's memory as taken. `?measure=1` asks for a
        // fresh measurement anyway.
        if (!req.has_param("measure") && app.host.loaded_or_loading()) {
            PlanOutcome lp, last;
            {
                std::lock_guard<std::mutex> lk(app.plan_m);
                lp = app.load_plan;
                last = app.last_plan;
            }
            PlanRead r;
            r.model = app.store.config().model_path;
            r.want_cached = req.has_param("cached");
            if (lp.ok) {
                r.load_model = lp.body.value("model", "");
                r.load_seq = lp.seq;
            }
            if (last.ok) {
                r.last_model = last.body.value("model", "");
                r.last_seq = last.seq;
            }
            const HeldPlan held = held_plan(r);
            if (held != HeldPlan::None) {
                json body = held == HeldPlan::Runs ? lp.body : last.body;
                body[held == HeldPlan::Runs ? "from_last_load" : "cached"] = true;
                // What the loaded model has done since, beside the plan (compared to it by a UI only
                // when the model runs that plan).
                const json measured = app.host.last_turn();
                if (!measured.is_null()) {
                    body["measured"] = measured;
                    // The comparison in words, so every UI says it the same way.
                    if (held == HeldPlan::Runs) {
                        const json pred = body.value("predicted", json::object());
                        const json c = speed_check(pred.value("s_per_token", 0.0), measured.value("s_per_token", 0.0));
                        if (!c.is_null()) body["speed_check"] = c;
                    }
                }
                app.pictures.decorate(body);
                return send_json(res, body);
            }
        }
        // `?cached=1`: the last plan this server holds, never a measurement. A screen opens on it, so
        // opening the Plan screen costs nothing on any machine and every UI shows the same thing.
        if (req.has_param("cached")) {
            PlanOutcome last;
            {
                std::lock_guard<std::mutex> lk(app.plan_m);
                last = app.last_plan.ok ? app.last_plan : app.load_plan;
            }
            if (!last.ok) return send_json(res, json{{"available", true}, {"none", true}});
            json body = last.body;
            body["cached"] = true;
            app.pictures.decorate(body);
            return send_json(res, body);
        }
        if (app.host.generating())
            return send_error(res, 409, "busy: a plan measures the machine, and a running generation would skew it");
        // A load holds the engine's thread the probes run on.
        if (app.host.loading()) return send_error(res, 409, "busy: a model is loading; plan once it is ready");
        std::unique_lock<std::mutex> measuring(app.measure_m, std::try_to_lock);
        if (!measuring) return send_error(res, 409, "busy: a plan is already being measured");
        App::Planning planning{app.host, app.host.begin_planning()};
        // dt:srv.plan.measure-admitted
        if (!planning.job) return send_error(res, 409, "busy: a model is loading or being measured");
        PlanOutcome p = app.measure_plan(planning.job);
        const bool accepted = app.host.accept_plan(planning.job, [&] {
            // dt:srv.plan.cache
            if (p.ok) {
                std::lock_guard<std::mutex> lk(app.plan_m);
                app.last_plan = p;
            }
        });
        // dt:srv.plan.measure-current
        if (!accepted)
            return send_json(res, json{{"available", true},
                                       {"cancelled", true},
                                       {"declined", true},
                                       {"decline_reason", "the measurement was stopped"}});
        if (!p.ok) return send_json(res, json{{"available", true}, {"error", p.error}});
        json body = p.body;
        if (app.host.loaded_or_loading())
            body["warning"] = "measured with a model loaded: its memory reads as taken, so this plan is sized for a "
                              "smaller machine than this one. Auto mode plans with the model unloaded.";
        app.pictures.decorate(body);
        send_json(res, body);
    });

    // A change to the plan, tried before it is kept: the rules run again on the facts the plan was made
    // from, with the person's values pinned, and the answer says what the change does against it.
    svr.Post("/api/plan/try", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        const json values = body.value("values", json::object());
        if (!values.is_object() || values.empty())
            return send_error(res, 400, "values must name at least one parameter", "invalid_request");
        const PlanOutcome base = app.plan_to_change();
        if (!base.ok) return send_error(res, 409, "measure a plan for this model first (GET /api/plan)", "no_plan");
        std::unique_lock<std::mutex> measuring(app.measure_m, std::try_to_lock);
        if (!measuring) return send_error(res, 409, "busy: a plan is being measured");
        std::string err;
        const PlanOutcome tried = plan_with(base, values, err);
        measuring.unlock();
        if (!tried.ok) return send_error(res, 400, err, "invalid_value");
        std::vector<std::string> keys;
        for (auto it = values.begin(); it != values.end(); ++it)
            if (!it->is_null()) keys.push_back(it.key());
        json out = tried.body;
        out["effects"] = plan_effects(base.body, tried.body, keys);
        out["tried"] = values;
        app.pictures.decorate(out);
        send_json(res, out);
    });

    // The runs this server made, newest first (run_log.h), the running one with its last turn.
    svr.Get("/api/runs", [&](const httplib::Request &, httplib::Response & res) {
        app.runs.measured(app.host.model_path(), app.host.last_turn());
        send_json(res, json{{"runs", app.runs.list()}});
    });

    svr.Post("/api/plan/apply", [&](const httplib::Request & req, httplib::Response & res) {
        // `{"load": true}` also opens the model on the plan: the one place that decides whether
        // applying needs a load, for every UI (the plan's model is not the open one, or a value the
        // plan set takes effect only at load).
        json body = json::object();
        if (!req.body.empty() && !parse_body(req, res, body)) return;
        const bool load = body.contains("load") && body["load"].is_boolean() && body["load"].get<bool>();
        if (!planner_available())
            return send_error(res, 409, "this build does not include the automatic hardware planner");
        PlanOutcome p;
        {
            std::lock_guard<std::mutex> lk(app.plan_m);
            p = app.last_plan;
        }
        if (!p.ok || p.body.value("model", "") != app.store.config().model_path)
            return send_error(res, 409, "compute a plan for the current model first (GET /api/plan)");
        app.store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
        json cfg = app.config_object();
        app.publish_config();
        if (load && (app.host.model_path() != app.store.config().model_path || cfg.value("reload_required", false))) {
            const std::string err = app.load_current();
            if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);
            if (!err.empty()) return send_error(res, 400, err);
            cfg = app.config_object();
        }
        send_json(res, cfg);
    });

    // ── backend packs and updates (update_service.h; local clients only, access.h) ──
    const auto reply = [](httplib::Response & res, const UpdateService::Reply & r) {
        send_json(res, r.body, r.status);
    };
    svr.Get("/api/backends", [&, reply](const httplib::Request & req, httplib::Response & res) {
        reply(res, app.updates->backends(req.get_param_value("refresh") == "1"));
    });
    svr.Post(R"(/api/backends/([^/]+)/install)", [&, reply](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        const bool force = body.contains("force") && body["force"].is_boolean() && body["force"].get<bool>();
        reply(res, app.updates->install_pack(req.matches[1].str(), force));
    });
    svr.Get("/api/update",
            [&, reply](const httplib::Request &, httplib::Response & res) { reply(res, app.updates->update()); });
    svr.Post("/api/update/download", [&, reply](const httplib::Request &, httplib::Response & res) {
        reply(res, app.updates->download_update());
    });
}

// Every rule about who may reach the API lives in access.h; here the request is read into the
// facts those rules take, ahead of routing, so that no handler can forget one.
void register_guards(httplib::Server & svr, const Options & o) {
    AccessPolicy policy;
    policy.loopback = is_loopback_host(o.host);
    policy.api_key = o.api_key;
    policy.origins = {"http://127.0.0.1:" + std::to_string(o.port), "http://localhost:" + std::to_string(o.port),
                      "http://[::1]:" + std::to_string(o.port)};
    policy.origins.insert(o.allow_origins.begin(), o.allow_origins.end());
    svr.set_pre_routing_handler([policy](const httplib::Request & req, httplib::Response & res) {
        RequestFacts f;
        f.method = req.method;
        f.path = req.path;
        f.host = req.get_header_value("Host");
        f.has_origin = req.has_header("Origin");
        f.origin = req.get_header_value("Origin");
        f.sec_fetch_site = req.get_header_value("Sec-Fetch-Site");
        f.content_type = req.get_header_value("Content-Type");
        f.authorization = req.get_header_value("Authorization");
        f.x_api_key = req.get_header_value("X-Api-Key");
        f.remote_addr = req.remote_addr;
        AccessDecision d = check_access(policy, f);
        // What reaches this computer's files, processes or keys answers to this computer only, key
        // or no key (docs/agent.md). A route that depends on its conversation checks in its handler.
        if (d.allowed() && agent_route_locality(req.path) == Locality::Always && !is_loopback_peer(req.remote_addr))
            d = {403, "only a client on this computer may do this: it reaches this computer's files, processes or keys",
                 k_local_only_code};
        if (d.allowed()) return httplib::Server::HandlerResponse::Unhandled;
        if (d.status == 401) res.set_header("WWW-Authenticate", "Bearer realm=\"bmoe-server\"");
        send_path_error(req.path, res, d.status, d.error, d.code);
        return httplib::Server::HandlerResponse::Handled;
    });
    // On every response, the refusals above and the UI's files alike.
    const bool preview_network = preview_network_for(o.preview_network, policy.loopback);
    svr.set_post_routing_handler([preview_network](const httplib::Request & req, httplib::Response & res) {
        const bool preview = is_preview_path(req.path) && res.status == 200;
        for (const auto & h : preview ? preview_headers(preview_network) : security_headers())
            if (!res.has_header(h.first)) res.set_header(h.first, h.second);
    });
    // A handler that reads a field of the wrong type out of a request throws; that is the client's
    // mistake (400), not the server's (500). Anything else is a fault here, said as one.
    svr.set_exception_handler([](const httplib::Request & req, httplib::Response & res, std::exception_ptr ep) {
        try {
            std::rethrow_exception(ep);
        } catch (const json::exception & e) {
            send_path_error(req.path, res, 400, std::string("malformed request: ") + e.what(), "invalid_request");
        } catch (const std::exception & e) {
            send_path_error(req.path, res, 500, std::string("internal error: ") + e.what(), "failed");
        } catch (...) {
            send_path_error(req.path, res, 500, "internal error", "failed");
        }
    });
}

} // namespace

namespace bmoe::server {

int run(int argc, char ** argv) {
    return run(argc, argv, Embedding{});
}

int run(int argc, char ** argv, const Embedding & embedding) {
    // `service <verb>`: the server as a service of the init system (service_manager.h). The
    // installer parses the arguments the service will start with exactly as this start does.
    if (argc >= 2 && std::string(argv[1]) == "connect") return run_connect_command(argc - 2, argv + 2);
    if (argc >= 2 && std::string(argv[1]) == "service")
        return run_service_command(argc - 2, argv + 2, [argv](const std::vector<std::string> & args) {
            std::vector<char *> av{argv[0]};
            for (const std::string & a : args)
                av.push_back(const_cast<char *>(a.c_str()));
            Options o;
            const int rc = parse_args((int) av.size(), av.data(), o);
            if (rc == 0) return std::string("they end the server before it serves (--help, --version)");
            if (rc > 0) return std::string("refused, as said above");
            return launch_refusal(o.host, o.api_key, o.no_api_key);
        });
    Options o;
    const int rc = parse_args(argc, argv, o);
    if (rc >= 0) return rc;
    if (!o.log_file.empty()) {
        // From here on everything the console would have shown goes to the file, this start's own
        // lines included; what came before (an argument refused) was for whoever typed it.
        std::string err;
        if (!rotate_log(o.log_file, kLogRotateBytes, err) || !platform::redirect_output(o.log_file, err)) {
            std::fprintf(stderr, "bmoe-server: %s\n", err.c_str());
            return 2;
        }
    }
    const std::string data_dir = o.data_dir.empty() ? platform::default_data_dir() : o.data_dir;
    // The socket is bound before any slow start-up work (loading the compute backends, which on some
    // machines compiles a GPU library for tens of seconds): the port is the server's from here, a
    // client that connects meanwhile waits in the listen queue until the server serves, and --port 0
    // reports the port it took at once. A device probe's child serves nothing and binds nothing.
    httplib::Server svr;
    if (o.probe_device.empty()) {
        // A worker is held for a request's whole life, and a connection past the queue is closed at
        // once instead of waiting with no bound behind workers that may not come free.
        svr.new_task_queue = [] { return new httplib::ThreadPool(kWorkerThreads, 0, kMaxQueuedRequests); };
        svr.set_socket_options(set_listener_options);
        // A request body here is a chat history, with its images inline as base64, or a handful of
        // settings. The library's default would let every worker buffer far more than that.
        svr.set_payload_max_length(kMaxRequestBytes);
        // The port taken is the one printed, served, allowed as an origin and written to the port
        // file: bound before the guards are made from it. --port 0 takes any free port.
        if (o.port == 0) {
            o.port = svr.bind_to_any_port(o.host);
            if (o.port <= 0) {
                std::fprintf(stderr, "bmoe-server: cannot listen on %s\n", o.host.c_str());
                return 1;
            }
        } else {
            const std::string probe = probe_host(o.host);
            const int preferred = o.port;
            const int tries = o.port_fallback ? kPortFallbackTries : 1;
            o.port = take_first_port(preferred, tries, [&](int port) {
                if (port_answers(probe, port)) return false;
                if (svr.bind_to_port(o.host, port)) return true;
                svr.stop(); // a failed bind leaves the library refusing every later one until stopped
                return false;
            });
            if (o.port == 0) {
                if (tries > 1)
                    std::fprintf(stderr, "bmoe-server: cannot listen on %s: ports %d to %d are all in use\n",
                                 o.host.c_str(), preferred, std::min(preferred + tries - 1, kPortMax));
                else
                    std::fprintf(stderr, "bmoe-server: cannot listen on %s:%d (in use?)\n", o.host.c_str(), preferred);
                return 1;
            }
            if (o.port != preferred)
                std::fprintf(stderr, "bmoe-server: port %d is in use, listening on %d\n", preferred, o.port);
        }
        if (!o.port_file.empty()) {
            std::string err;
            if (!agent::write_file_atomic(o.port_file, port_file_text(o.port), false, err)) {
                std::fprintf(stderr, "bmoe-server: --port-file: %s\n", err.c_str());
                return 1;
            }
        }
        if (embedding.seams && embedding.seams->bound) embedding.seams->bound(o.port);
    }
    // A test with the engine scripted (ServerSeams::load_backends) loads no compute backend: nothing
    // it runs computes, and its timing would hang on the machine's driver.
    const bool load_backends = !embedding.seams || embedding.seams->load_backends;
    // What a backend reads from its environment, set before any backend is loaded.
    if (load_backends) frontend::prepare_compute_backends(data_dir);
    // Every backend beside the executable, then the packs installed into the data folder (a pack
    // replaced while in use is moved into place first), before anything asks ggml about devices.
    const std::string backends_root = (fs::u8path(data_dir) / "backends").u8string();
    for (const std::string & w : finish_pending_packs(backends_root))
        std::fprintf(stderr, "warning: %s\n", w.c_str());
    // Only the packs of this release: one left by an earlier version is not loaded (backend_packs.h).
    std::vector<std::string> other_release;
    const std::vector<std::string> pack_dirs = loadable_pack_dirs(backends_root, version(), &other_release);
    for (const std::string & p : other_release)
        std::fprintf(stderr,
                     "warning: backend pack %s is not this release's (%s) and is not loaded: install it again "
                     "from Settings\n",
                     p.c_str(), version());
    if (load_backends) {
        platform::prepare_backend_modules(extra_backend_modules(platform::executable_dir(), pack_dirs));
        register_backends(pack_dirs, frontend::explicit_backend_module());
    }
    // The child of an isolated device probe: one device, its facts on one line, nothing else. If
    // the driver ends this process, or it never returns, that is the parent's answer about the device.
    if (!o.probe_device.empty()) {
        const auto model = o.launch.find("model");
        if (model == o.launch.end() || model->second.empty()) {
            std::fprintf(stderr, "bmoe-server: --probe-device needs -m MODEL\n");
            return 2;
        }
        return run_device_probe_child(model->second, o.probe_device);
    }
    const std::string refusal = launch_refusal(o.host, o.api_key, o.no_api_key);
    if (!refusal.empty()) {
        std::fprintf(stderr, "bmoe-server: %s\n", refusal.c_str());
        return 2;
    }

    const fs::path exe = fs::u8path(platform::executable_dir());
    // Absolute from here on: the library lists models by these paths and the confinement resolves a
    // relative request against the first, so a relative one typed at launch would count twice.
    const auto absolute = [](const std::string & p) {
        std::error_code ec;
        const fs::path a = fs::absolute(fs::u8path(p), ec);
        return ec ? p : a.lexically_normal().u8string();
    };
    const std::string models_dir =
        absolute(o.models_dir.empty() ? (fs::u8path(data_dir) / "models").u8string() : o.models_dir);
    if (!o.models_dir.empty()) o.models_dir = models_dir; // the launch's folder, absolute like the rest
    for (std::string & d : o.scan_dirs)
        d = absolute(d);
    const std::string ui_dir = o.ui_dir.empty()
                                   ? first_existing({exe / "ui" / "index.html"}).empty() ? "" : (exe / "ui").u8string()
                                   : o.ui_dir;
    const std::string catalog = o.catalog.empty() ? (exe / "catalog" / "models.json").u8string() : o.catalog;
    const std::string settings = (fs::u8path(data_dir) / "settings.json").u8string();
    const std::string added = (fs::u8path(data_dir) / "added-models.json").u8string();
    const std::string scratch = (fs::u8path(data_dir) / "tmp").u8string();

    const std::string routing_dir = frontend::records_dir(data_dir);
    App app(o, settings, models_dir, catalog, added, scratch, routing_dir, embedding);
    {
        // The publishers models are discovered from (catalog/sources.json, model_discover.h), and the
        // last answer, kept in the data folder so the list is there offline.
        app.discovery = std::make_unique<Discovery>(*app.net, o.hf_endpoint,
                                                    (fs::u8path(data_dir) / "discovered-models.json").u8string(),
                                                    [&app] { app.bus.publish("discover", json::object()); });
        const fs::path path =
            o.sources.empty() ? fs::u8path(catalog).parent_path() / "sources.json" : fs::u8path(o.sources);
        std::error_code ec;
        if (fs::exists(path, ec)) {
            std::ifstream in(path, std::ios::binary);
            try {
                DiscoverSources src;
                std::vector<std::string> warnings;
                std::string err;
                if (parse_discover_sources(json::parse(in), src, warnings, err)) {
                    for (const std::string & w : app.discovery->configure(src))
                        warnings.push_back(w);
                } else {
                    warnings.push_back(path.u8string() + ": " + err + "; no model is discovered");
                }
                for (const std::string & w : warnings)
                    std::fprintf(stderr, "warning: %s\n", w.c_str());
            } catch (const std::exception & e) {
                std::fprintf(stderr, "warning: %s does not parse: %s\n", path.u8string().c_str(), e.what());
            }
        } else if (!o.sources.empty()) {
            std::fprintf(stderr, "bmoe-server: --sources %s: no such file\n", o.sources.c_str());
            return 2;
        }
    }
    app.default_models_dir = absolute((fs::u8path(data_dir) / "models").u8string());
    app.checks_path = (fs::u8path(data_dir) / "model-checks.json").u8string();
    {
        // What an earlier build kept: each model's raw header bytes, megabytes a model. The facts
        // read from them replace them, kilobytes a model.
        std::error_code ec;
        fs::remove_all(fs::u8path(data_dir) / "headers", ec);
    }
    keep_headers_in((fs::u8path(data_dir) / "model-facts").u8string());
    app.load_kept_checks();
    for (const std::string & w : app.store.load())
        std::fprintf(stderr, "warning: %s\n", w.c_str());
    {
        const SettingsStore::ModelFolders chosen = app.store.model_folders();
        if (!chosen.models_dir.empty() || !chosen.scan_dirs.empty()) {
            const ModelLibrary::FolderRefusal r = app.apply_model_folders(chosen);
            if (r.status) {
                std::fprintf(stderr, "warning: the chosen model folders are not usable (%s); using the default\n",
                             r.error.c_str());
                app.apply_model_folders({});
            }
        }
    }
    for (const std::string & w : app.lib.warnings())
        std::fprintf(stderr, "warning: %s\n", w.c_str());
    app.store.set_launch_values(o.launch);
    if (o.auto_plan >= 0) app.store.set_launch_auto_plan(o.auto_plan == 1);
    if (app.forget_missing_model())
        std::fprintf(stderr, "note: the saved model's file is gone; no model is selected until one is chosen\n");
    app.host.set_host_info(platform::host_info);
    auto thermal = std::make_shared<CpuThermal>(platform::thermal_zone_root());
    app.host.set_cpu_temperature([thermal] { return thermal->sample(); });
    app.host.set_planner_available(planner_available());
    app.host.set_serves_network(!is_loopback_host(o.host));
    {
        UpdateConfig uc;
        uc.data_dir = data_dir;
        uc.feed_url = o.feed_url;
        uc.public_key = kFeedPublicKey;
        uc.target = platform::build_target();
        uc.version = version();
        if (load_backends) {
            const BackendInventory inv = backend_inventory();
            uc.registered = inv.names;
            uc.graphics = inv.graphics;
        }
        uc.library_loads = platform::library_loads;
        app.updates = std::make_unique<UpdateService>(app.bus, *app.net, uc);
    }

    app.agent_store = std::make_unique<agent::AgentStore>(data_dir);
    for (const std::string & w : app.agent_store->load())
        std::fprintf(stderr, "warning: %s\n", w.c_str());
    {
        // The clients a person can connect, beside the model catalog; a server without it lists none.
        const fs::path clients = fs::u8path(catalog).parent_path() / "clients.json";
        std::ifstream in(clients, std::ios::binary);
        if (in) {
            try {
                app.agent_routes.clients = json::parse(in);
            } catch (const std::exception & e) {
                std::fprintf(stderr, "warning: %s does not parse: %s\n", clients.u8string().c_str(), e.what());
            }
        }
    }
    {
        // The pictures a plan's devices are shown with, beside the model catalog (device_pictures.h).
        const fs::path pictures = fs::u8path(catalog).parent_path() / "devices.json";
        std::ifstream in(pictures, std::ios::binary);
        if (in) {
            try {
                for (const std::string & w : app.pictures.load(json::parse(in)))
                    std::fprintf(stderr, "warning: %s\n", w.c_str());
            } catch (const std::exception & e) {
                std::fprintf(stderr, "warning: %s does not parse: %s\n", pictures.u8string().c_str(), e.what());
            }
        }
    }
    if (!o.chat_only && platform::can_run_commands()) {
        // The MCP servers (docs/agent.md): an explicit file must exist; the default one may not.
        const std::string path = o.mcp_config.empty() ? (fs::u8path(data_dir) / "mcp.json").u8string() : o.mcp_config;
        std::error_code ec;
        if (fs::exists(fs::u8path(path), ec)) {
            std::ifstream in(fs::u8path(path), std::ios::binary);
            std::vector<std::string> warnings;
            std::vector<McpServerConfig> servers;
            try {
                servers = parse_mcp_config(json::parse(in), warnings);
            } catch (const std::exception & e) {
                warnings.push_back(path + " does not parse: " + e.what());
            }
            for (const std::string & w : warnings)
                std::fprintf(stderr, "warning: %s\n", w.c_str());
            if (!servers.empty()) app.mcp = std::make_unique<McpHub>(std::move(servers));
        } else if (!o.mcp_config.empty()) {
            std::fprintf(stderr, "warning: --mcp-servers-config %s does not exist\n", path.c_str());
        }
    }
    {
        agent::AgentDeps deps;
        deps.bus = &app.bus;
        deps.store = app.agent_store.get();
        deps.local_chat = [&app](const ChatRequest & req, const std::function<bool(const TokenMetrics &)> & on_token,
                                 const std::atomic<bool> & stop, const agent::PrefillFn & on_prefill) {
            // The agent's turns need a model as the API's do, --autoload included.
            if (const std::string why = app.model_for_request(); !why.empty()) {
                ChatOutcome out;
                out.status = 503;
                out.error = why;
                out.code = error_code::no_model;
                return out;
            }
            return app.host.chat(req, on_token, [&stop] { return !stop.load(); }, &stop, on_prefill);
        };
        deps.config = [&app] { return app.store.config(); };
        deps.net = app.net.get();
        deps.mcp = app.mcp.get();
        deps.bundled_skills_dir = o.skills_dir.empty() ? (exe / "skills").u8string() : o.skills_dir;
        deps.user_skills_dir = (fs::u8path(data_dir) / "skills").u8string();
        deps.tools = !o.chat_only;
        deps.can_run_commands = platform::can_run_commands();
        deps.os_name = platform::os_name();
        deps.external_agents = acp_agents(app.agent_routes.clients);
        app.agent = std::make_unique<agent::Agent>(std::move(deps));
    }
    app.agent_routes.agent = app.agent.get();
    app.agent_routes.store = app.agent_store.get();
    app.agent_routes.host = &app.host;
    app.agent_routes.bus = &app.bus;
    app.agent_routes.user_skills_dir = (fs::u8path(data_dir) / "skills").u8string();
    app.agent_routes.has_key = !o.api_key.empty();
    app.agent_routes.serves_network = !is_loopback_host(o.host);
    app.agent_routes.home =
        embedding.seams && !embedding.seams->home.empty() ? embedding.seams->home : platform::home_dir();
    // What Connect wrote, and what each key held before, is kept beside the server's other data.
    app.connections =
        std::make_unique<Connections>(app.agent_routes.clients, (fs::u8path(data_dir) / "connections.json").u8string());
    app.agent_routes.connections = app.connections.get();
    app.agent_routes.configured_ctx = [&app] { return app.store.config().n_ctx; };
    // A model loaded: it joins the recent models (a load that failed or was stopped never does), and
    // the agents Connect set up ask for it, at its context, from now on.
    app.host.set_ready_sink([&app] {
        if (app.closing) return;
        app.store.note_loaded(app.host.model_path());
        const std::vector<std::string> ids = app.connections->refresh(local_connect_facts(app.agent_routes));
        for (const std::string & id : ids)
            log_printf(LogLevel::Info, "connect: %s now asks for the loaded model", id.c_str());
    });

    register_guards(svr, o);
    register_routes(svr, app);
    register_llama_routes(svr, app);
    register_agent_routes(svr, app.agent_routes);
    if (!ui_dir.empty()) {
        // no-cache means "revalidate", not "never store": the browser keeps the files and asks with
        // the ETag each time, so a rebuilt UI is picked up on the next load instead of whenever the
        // browser's heuristic decides the old index.html has aged out.
        svr.set_mount_point("/", ui_dir, httplib::Headers{{"Cache-Control", "no-cache"}});
    } else {
        svr.Get("/", [](const httplib::Request &, httplib::Response & res) {
            res.set_content("<!doctype html><title>bmoe-server</title><p>The web UI is not built. Run "
                            "<code>npm ci &amp;&amp; npm run build</code> in <code>ui/</code> and rebuild, or pass "
                            "<code>--ui-dir</code>. The API is up: see docs/server-api.md.</p>",
                            "text/html");
        });
    }

    const std::string url = browse_url(o.host, o.port);
    {
        std::string origin = url;
        if (!origin.empty() && origin.back() == '/') origin.pop_back();
        app.agent_routes.origin = origin;
    }
    if (!o.chat_only) app.agent->start_scheduler();
    std::printf("bmoe-server %s listening on %s\n", version(), url.c_str());
    std::printf("  data: %s\n  models: %s\n  ui: %s\n", data_dir.c_str(), models_dir.c_str(),
                ui_dir.empty() ? "(not built)" : ui_dir.c_str());
    if (!o.api_key.empty()) std::printf("  API key: required (Authorization: Bearer ...)\n");
    if (!is_loopback_host(o.host))
        std::printf(
            o.api_key.empty()
                ? "  WARNING: bound to %s with no API key: anyone who can reach this address can use the engine.\n"
                : "  bound to %s: reachable from the network, with the key. Prompts and answers travel in clear.\n",
            o.host.c_str());
    std::fflush(stdout);

    // dt:srv.autoload
    if (o.launch.count("model") || o.autoload) {
        const std::string err = app.load_current();
        if (!err.empty()) std::fprintf(stderr, "warning: not loading the model at start: %s\n", err.c_str());
    }
    if (o.open_browser || (argc == 1 && platform::started_by_double_click())) platform::open_url(url);

    // A stop ends what keeps a worker busy first (a generation, every event stream), since the
    // server's stop waits for its workers.
    const auto stop = [&svr, &app] {
        app.host.cancel();
        app.agent->shutdown();
        app.updates->cancel();
        app.bus.close_all();
        svr.stop();
    };
    if (embedding.listening) embedding.listening(stop);
    // The app that started this server is looked for every second; once it is gone, so is the
    // server, whatever ended the app.
    std::atomic<bool> listening_done{false};
    std::thread parent_watch;
    if (o.parent_pid > 0)
        parent_watch = std::thread([&] {
            while (!listening_done) {
                if (!platform::process_alive(o.parent_pid)) {
                    std::fprintf(stderr, "bmoe-server: the process that started it (%ld) ended; stopping\n",
                                 o.parent_pid);
                    stop();
                    return;
                }
                std::this_thread::sleep_for(kParentPollInterval);
            }
        });
    svr.listen_after_bind();
    listening_done = true;
    if (parent_watch.joinable()) parent_watch.join();
    if (embedding.listening) embedding.listening(nullptr);
    // Every run and the scheduler end here, before the host they ask goes away.
    app.agent->shutdown();
    app.bus.close_all();
    return 0;
}

} // namespace bmoe::server
