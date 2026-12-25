// bmoe-server's composition root (server.h): reads the command line, binds the port, loads the
// compute backends, makes the App (app.h) and everything it reaches, registers the routes and
// serves until stopped. Like bmoe-cli it is a front-end: every engine tunable arrives through the
// parameter table, and nothing here knows a parameter by more than its key. Who may reach the API
// is decided in access.h, ahead of routing (register_guards).
#include "server.h"

#include "access.h"
#include "agent_routes.h"
#include "app.h"
#include "atomic_file.h"
#include "backend_env.h"
#include "backend_start.h"
#include "backend_packs.h"
#include "connect_command.h"
#include "cpu_thermal.h"
#include "feed_key.h"
#include "http_reply.h"
#include "listen_port.h"
#include "log_file.h"
#include "param_keys.h"
#include "platform.h"
#include "routes.h"
#include "server_seams.h"
#include "service_manager.h"
#include "user_dirs.h"

#include "bmoe/probe.h"
#include "bmoe/version.h"

#include <cpp-httplib/httplib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

// The server's workers. A request holds one for its whole life: an event stream for as long as a UI
// is open, a chat turn while it runs and while it waits its place in line. Those are bounded
// (k_max_event_streams, one running turn, k_max_waiting_turns waiting), and the pool is wider than
// all of them together, so a full set of streams and a full line still leave workers for the short
// requests (config, models, the UI's files) that keep the UI working. Seven: a browser opens six
// connections to one host, so a page load is served in one round, with one to spare. 32 in all.
constexpr size_t k_short_request_workers = 7;
constexpr size_t k_worker_threads = k_max_event_streams + 1 + k_max_waiting_turns + k_short_request_workers;
// Connections accepted while every worker is busy. Past this the server closes the next one at once:
// a client that floods the port gets refused rather than an unbounded queue in this process.
constexpr size_t k_max_queued_requests = 64;
// A request body: a conversation with its images inline as base64 (a screenshot is a few MiB, a
// third more once encoded), never a model file.
constexpr size_t k_max_request_bytes = 64ull << 20;
// How often a server looks for a reason to end by itself: the app that started it gone (--parent-pid), or a
// compute backend lost.
constexpr std::chrono::seconds k_end_poll_interval{1};
// A client that vanishes without closing (a phone that drops off Wi-Fi) is invisible to the checks
// above: nothing comes back to read, and pings that small never fill the send buffer, so without a
// bound from TCP its stream would keep one of the few places until the stack's own retransmission
// limit, many minutes. These bound it:
// - unacknowledged data is given up after a minute: longer than the stall of a phone moving from
//   Wi-Fi to cellular, short enough that the place is free before a person reloads twice;
constexpr int k_tcp_unacked_timeout_s = 60;
// - a connection with nothing in flight is probed after the ping interval, every 5 s, 3 times.
constexpr int k_tcp_keep_alive_idle_s = 15;
constexpr int k_tcp_keep_alive_interval_s = 5;
constexpr int k_tcp_keep_alive_probes = 3;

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
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPIDLE, k_tcp_keep_alive_idle_s);
#elif defined(TCP_KEEPALIVE)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPALIVE, k_tcp_keep_alive_idle_s); // the older name, seconds
#endif
#if defined(TCP_KEEPINTVL)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPINTVL, k_tcp_keep_alive_interval_s);
#endif
#if defined(TCP_KEEPCNT)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_KEEPCNT, k_tcp_keep_alive_probes);
#endif
#if defined(TCP_USER_TIMEOUT)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_USER_TIMEOUT, k_tcp_unacked_timeout_s * 1000); // milliseconds
#elif defined(TCP_RXT_CONNDROPTIME)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_RXT_CONNDROPTIME, k_tcp_unacked_timeout_s);
#elif defined(TCP_MAXRT)
    httplib::set_socket_opt(sock, IPPROTO_TCP, TCP_MAXRT, k_tcp_unacked_timeout_s);
#endif
}

// The first candidate that exists on disk, or "".
std::string first_existing(const std::vector<fs::path> & candidates) {
    std::error_code ec;
    for (const fs::path & p : candidates)
        if (!p.empty() && fs::exists(p, ec)) return p.u8string();
    return "";
}

// A slow module can occupy the main thread. Start the single, already routed listener
// at the first such load. Until publication, only the access checks and this reply run.
// On a failed start the listener must stop before the App its handlers capture goes away.
class Startup {
public:
    explicit Startup(httplib::Server & server) : server_(server) {}
    ~Startup() {
        if (listener_.joinable()) {
            server_.stop();
            listener_.join();
        }
    }

    void loading(const std::string & file, bool probing) {
        std::lock_guard<std::mutex> lock(mutex_);
        message_ = {{"code", "starting"},
                    {"error", "starting: loading " + file},
                    {"module", file},
                    {"step", ++step_},
                    {"probing", probing}};
        if (!listener_.joinable()) listener_ = std::thread([this] { server_.listen_after_bind(); });
    }

    void modules_done() {
        if (!listener_.joinable()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        message_ = {{"code", "starting"}, {"error", "starting"}, {"step", ++step_}};
    }

    bool waiting(httplib::Response & res) {
        if (ready_) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        res.set_header("Retry-After", "1");
        send_json(res, message_, 503);
        return true;
    }

    void publish() { ready_ = true; }
    void serve() {
        if (listener_.joinable())
            listener_.join();
        else
            server_.listen_after_bind();
    }

private:
    httplib::Server & server_;
    std::thread listener_;
    std::atomic<bool> ready_{false};
    std::mutex mutex_;
    json message_;
    int step_ = 0;
};

// Every rule about who may reach the API lives in access.h; here the request is read into the
// facts those rules take, ahead of routing, so that no handler can forget one.
void register_guards(httplib::Server & svr, const Options & o, Startup & startup) {
    AccessPolicy policy;
    policy.loopback = is_loopback_host(o.host);
    policy.api_key = o.api_key;
    policy.origins = {"http://127.0.0.1:" + std::to_string(o.port), "http://localhost:" + std::to_string(o.port),
                      "http://[::1]:" + std::to_string(o.port)};
    policy.origins.insert(o.allow_origins.begin(), o.allow_origins.end());
    svr.set_pre_routing_handler([policy, &startup](const httplib::Request & req, httplib::Response & res) {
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
        if (d.allowed()) {
            // dt:srv.start.waiting
            if (startup.waiting(res)) return httplib::Server::HandlerResponse::Handled;
            return httplib::Server::HandlerResponse::Unhandled;
        }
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

// The socket is bound before any slow start-up work (loading the compute backends, which on some
// machines compiles a GPU library for tens of seconds). The port is the server's from here.
// --port 0 reports the port it took at once, including on a start still checking modules.
// 0 once bound, `o.port` the port taken; otherwise the code to
// exit with, said on stderr.
int bind_listener(httplib::Server & svr, Options & o, const Embedding & embedding) {
    // A worker is held for a request's whole life, and a connection past the queue is closed at
    // once instead of waiting with no bound behind workers that may not come free.
    svr.new_task_queue = [] { return new httplib::ThreadPool(k_worker_threads, 0, k_max_queued_requests); };
    svr.set_socket_options(set_listener_options);
    // A request body here is a chat history, with its images inline as base64, or a handful of
    // settings. The library's default would let every worker buffer far more than that.
    svr.set_payload_max_length(k_max_request_bytes);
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
        const int tries = o.port_fallback ? k_port_fallback_tries : 1;
        o.port = take_first_port(preferred, tries, [&](int port) {
            if (port_answers(probe, port)) return false;
            if (svr.bind_to_port(o.host, port)) return true;
            svr.stop(); // a failed bind leaves the library refusing every later one until stopped
            return false;
        });
        if (o.port == 0) {
            if (tries > 1)
                std::fprintf(stderr, "bmoe-server: cannot listen on %s: ports %d to %d are all in use\n",
                             o.host.c_str(), preferred, std::min(preferred + tries - 1, k_port_max));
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
    return 0;
}

// Every backend beside the executable, then the packs installed into the data folder, before
// anything asks ggml about devices. `load` false: a test with the engine scripted
// (ServerSeams::load_backends) loads no compute backend, and only the packs are tidied.
frontend::BackendStart prepare_backends(const std::string & data_dir, bool load) {
    // What a backend reads from its environment, set before any backend is loaded.
    if (load) frontend::prepare_compute_backends(data_dir);
    // A pack replaced while in use is moved into place first.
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
    frontend::BackendStart start;
    start.data_dir = data_dir;
    start.pack_dirs = pack_dirs;
    start.prepare = platform::prepare_backend_modules;
    return start;
}

std::string absolute(const std::string & p) {
    std::error_code ec;
    const fs::path a = fs::absolute(fs::u8path(p), ec);
    return ec ? p : a.lexically_normal().u8string();
}

// Where a start finds and keeps things: the data folder and what it holds, beside what the launch
// named, absolute.
struct StartPaths {
    fs::path exe;
    std::string data_dir, models_dir, ui_dir, catalog;
};

StartPaths resolve_paths(Options & o, const std::string & data_dir) {
    StartPaths p;
    p.data_dir = data_dir;
    p.exe = fs::u8path(platform::executable_dir());
    // Absolute from here on: the library lists models by these paths and the confinement resolves a
    // relative request against the first, so a relative one typed at launch would count twice.
    p.models_dir = absolute(o.models_dir.empty() ? (fs::u8path(data_dir) / "models").u8string() : o.models_dir);
    if (!o.models_dir.empty()) o.models_dir = p.models_dir; // the launch's folder, absolute like the rest
    for (std::string & d : o.scan_dirs)
        d = absolute(d);
    p.ui_dir = o.ui_dir.empty() ? first_existing({p.exe / "ui" / "index.html"}).empty() ? "" : (p.exe / "ui").u8string()
                                : o.ui_dir;
    p.catalog = o.catalog.empty() ? (p.exe / "catalog" / "models.json").u8string() : o.catalog;
    return p;
}

// Everything the App reaches beyond its constructor: discovery, kept facts, settings and folders,
// the host's sinks, updates, the agent and Connect. 0, or the code to exit with, said on stderr.
int wire_app(App & app, const Options & o, const StartPaths & paths, bool load_backends, const Embedding & embedding) {
    const std::string & data_dir = paths.data_dir;
    const std::string & catalog = paths.catalog;
    const fs::path & exe = paths.exe;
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
    // The runs and the record of the last load, read back before anything loads (run_log.h, load_notice.h).
    app.runs.keep_in((fs::u8path(data_dir) / "runs.json").u8string());
    app.host.set_last_load(
        app.last_load.keep_in((fs::u8path(data_dir) / "last-load.json").u8string(), (long long) std::time(nullptr)));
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
    auto thermal = std::make_shared<CpuThermal>(platform::thermal_zone_root());
    app.host.set_cpu_temperature([thermal] { return thermal->sample(); });
    app.records = std::make_unique<MetricsRecords>(app.bus, (fs::u8path(data_dir) / "metrics").u8string(),
                                                   (fs::u8path(data_dir) / "metrics.json").u8string(),
                                                   [&app] { return config_values(app.store.config()); });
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
    return 0;
}

// The UI's files at "/", or a page that says how to build them.
void mount_ui(httplib::Server & svr, const std::string & ui_dir) {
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
}

// Serves until stopped: by the embedder (Embedding::listening), by the end of the process that
// started this server (--parent-pid), by the loss of a compute backend, or by the process's own end.
// Returns run()'s exit code.
int serve_until_stopped(
    httplib::Server & svr, App & app, const Options & o, const Embedding & embedding, Startup & startup) {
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
    // Looked at every second, on a thread of its own: a stop waits for the workers and the agent's runs,
    // so none of them may ask for it.
    const std::function<bool()> lost =
        embedding.seams && embedding.seams->backend_lost ? embedding.seams->backend_lost : bmoe::backend_lost;
    const bool own_process = !embedding.listening;
    std::atomic<bool> listening_done{false};
    int exit_code = 0;
    std::thread end_watch;
    if (o.parent_pid > 0 || own_process)
        end_watch = std::thread([&] {
            bool lost_before = false;
            while (!listening_done) {
                // The app that started this server is gone, whatever ended it: so is the server.
                if (o.parent_pid > 0 && !platform::process_alive(o.parent_pid)) {
                    std::fprintf(stderr, "bmoe-server: the process that started it (%ld) ended; stopping\n",
                                 o.parent_pid);
                    stop();
                    return;
                }
                // The device and what was left on it come back only with a new process. Seen twice, so the
                // turn that lost it is reported to every client first; an answer on its way is finished by
                // the stop itself. In an app's own process there is nothing to end but the app.
                // dt:srv.backend-lost
                if (own_process && lost()) {
                    if (lost_before) {
                        std::fprintf(stderr, "bmoe-server: a compute device was lost, and with it the memory it held "
                                             "until this process ends; stopping, to be started again\n");
                        exit_code = k_exit_backend_lost;
                        stop();
                        return;
                    }
                    lost_before = true;
                }
                std::this_thread::sleep_for(k_end_poll_interval);
            }
        });
    startup.serve();
    listening_done = true;
    if (end_watch.joinable()) end_watch.join();
    if (embedding.listening) embedding.listening(nullptr);
    // Every run and the scheduler end here, before the host they ask goes away.
    app.agent->shutdown();
    app.bus.close_all();
    return exit_code;
}

} // namespace

int run(int argc, char ** argv) {
    return run(argc, argv, Embedding{});
}

int run(int argc, char ** argv, const Embedding & embedding) {
    if (const auto rc = frontend::backend_probe_child(argc, argv, platform::prepare_backend_modules)) return *rc;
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
        if (!rotate_log(o.log_file, k_log_rotate_bytes, err) || !platform::redirect_output(o.log_file, err)) {
            std::fprintf(stderr, "bmoe-server: %s\n", err.c_str());
            return 2;
        }
    }
    const std::string data_dir = o.data_dir.empty() ? platform::default_data_dir() : o.data_dir;
    // A device probe's child serves nothing and binds nothing.
    httplib::Server svr;
    if (o.probe_device.empty())
        if (const int rc = bind_listener(svr, o, embedding)) return rc;
    const bool load_backends = !embedding.seams || embedding.seams->load_backends;
    auto backends = prepare_backends(data_dir, load_backends);
    if (embedding.seams && embedding.seams->backend_probe_seconds > 0)
        backends.timeout_seconds = embedding.seams->backend_probe_seconds;
    // The child of an isolated device probe: one device, its facts on one line, nothing else. If
    // the driver ends this process, or it never returns, that is the parent's answer about the device.
    if (!o.probe_device.empty()) {
        const auto model = o.launch.find(param_key::model);
        if (model == o.launch.end() || model->second.empty()) {
            std::fprintf(stderr, "bmoe-server: --probe-device needs -m MODEL\n");
            return 2;
        }
        backends.device_child = true;
        if (load_backends) frontend::start_backends(backends);
        return run_device_probe_child(model->second, o.probe_device);
    }
    const std::string refusal = launch_refusal(o.host, o.api_key, o.no_api_key);
    if (!refusal.empty()) {
        std::fprintf(stderr, "bmoe-server: %s\n", refusal.c_str());
        return 2;
    }
    const StartPaths paths = resolve_paths(o, data_dir);
    const std::string settings = (fs::u8path(data_dir) / "settings.json").u8string();
    const std::string added = (fs::u8path(data_dir) / "added-models.json").u8string();
    const std::string scratch = (fs::u8path(data_dir) / "tmp").u8string();
    const std::string routing_dir = frontend::records_dir(data_dir);
    App app(o, settings, paths.models_dir, paths.catalog, added, scratch, routing_dir, embedding);
    Startup startup(svr);
    register_guards(svr, o, startup);
    register_system_routes(svr, app);
    register_chat_routes(svr, app);
    register_model_routes(svr, app);
    register_plan_routes(svr, app);
    register_metrics_routes(svr, app);
    register_llama_routes(svr, app);
    register_agent_routes(svr, app.agent_routes);
    mount_ui(svr, paths.ui_dir);

    backends.progress = [&startup](const std::string & file, bool probing) { startup.loading(file, probing); };
    std::vector<std::string> warnings;
    if (load_backends) warnings = frontend::start_backends(backends);
    startup.modules_done();
    app.host.set_host_info([warnings] {
        json info = platform::host_info();
        if (!warnings.empty()) info["backend_warnings"] = warnings;
        return info;
    });
    if (const int rc = wire_app(app, o, paths, load_backends, embedding)) return rc;

    const std::string url = browse_url(o.host, o.port);
    {
        std::string origin = url;
        if (!origin.empty() && origin.back() == '/') origin.pop_back();
        app.agent_routes.origin = origin;
    }
    if (!o.chat_only) app.agent->start_scheduler();
    std::printf("bmoe-server %s listening on %s\n", version(), url.c_str());
    std::printf("  data: %s\n  models: %s\n  ui: %s\n", data_dir.c_str(), paths.models_dir.c_str(),
                paths.ui_dir.empty() ? "(not built)" : paths.ui_dir.c_str());
    if (!o.api_key.empty()) std::printf("  API key: required (Authorization: Bearer ...)\n");
    if (!is_loopback_host(o.host))
        std::printf(
            o.api_key.empty()
                ? "  WARNING: bound to %s with no API key: anyone who can reach this address can use the engine.\n"
                : "  bound to %s: reachable from the network, with the key. Prompts and answers travel in clear.\n",
            o.host.c_str());
    std::fflush(stdout);

    // dt:srv.autoload
    if (o.launch.count(param_key::model) || o.autoload) {
        const std::string err = app.load_current();
        if (!err.empty()) std::fprintf(stderr, "warning: not loading the model at start: %s\n", err.c_str());
    }
    startup.publish();
    if (o.open_browser || (argc == 1 && platform::started_by_double_click())) platform::open_url(url);
    return serve_until_stopped(svr, app, o, embedding, startup);
}

} // namespace bmoe::server
