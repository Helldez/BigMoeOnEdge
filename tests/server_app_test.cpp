// bmoe-server end to end over HTTP, with the engine and the planner replaced by scripted ones
// (server_seams.h): the server's own policy on a real listening socket, no model. Started without
// --autoload, the way the desktop and the apps run it.
//
//   * a model named at launch is planned and loaded on the plan as made, the side it names included:
//     one open, no model opened to try a side, none reopened before or after the first answer;
//   * a load whose named side will not open opens the plan's other side instead, and the failure is
//     kept against the side, one more each time: a second failure reaches the count a plan drops the
//     side at (MeasuredKnobs::unviable_max);
//   * where the other side does not open either, the load ends in error and nothing is kept;
//   * a client that leaves while its turn is in the prefill stops that turn, on each of the four
//     endpoints that run one, streaming or not, and no other: the turn waiting behind it runs and
//     answers in full. One without a stream that leaves while it waits gives its place up at once,
//     while the turn before it still runs. A streaming client that only closes its sending side once
//     its stream has begun (a half-close) keeps the turn, and so do the turns of a connection kept
//     alive for a second request; without a stream a half-close counts as leaving, and its client
//     reads `499 client_gone`.
//   * cancel and unload during auto planning discard even a successful late measurement, without
//     opening a session, changing settings or records, or leaving waiting turns asleep;
//   * standalone measurements have fresh cancellation jobs, preserve the cached plan when stopped,
//     and end their planning state on both cancellation and success.
//
// Every wait is for an event (a state, a count, bytes read), never for time to pass.
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "bmoe/log.h"
#include "listen_port.h"
#include "server.h"
#include "server_seams.h"
#include "stream_keepalive.h"

#include <cpp-httplib/httplib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#define BMOE_PID _getpid()
#else
#include <unistd.h>
#define BMOE_PID getpid()
#endif

using namespace bmoe;
using namespace bmoe::server;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

static int failures = 0;

// The most any one event here may take: a ceiling, never a pace. Every wait is for an event (the
// port bound, a state, a count), which on a fast machine comes in milliseconds; the ceiling is for the
// slowest runner, where loading the server's own libraries alone has taken tens of seconds, and only
// a server that never answers reaches it.
constexpr std::chrono::seconds k_ceiling{180};

static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
}

namespace {

// The scripted engine's turns, and what the test tells them: while `hold` is set, a turn waits in
// its prefill until the test lets one go or the turn's stop is raised, the engine's cancellation
// point as far as the server can see.
struct Turns {
    std::mutex m;
    std::condition_variable cv;
    bool hold = false;
    int let_go = 0;
    int started = 0, stopped = 0, answered = 0;

    template <class F> bool wait(F pred) {
        std::unique_lock<std::mutex> lk(m);
        return cv.wait_for(lk, k_ceiling, pred);
    }
    int count(const int & n) {
        std::lock_guard<std::mutex> lk(m);
        return n;
    }
    void set_hold(bool h) {
        std::lock_guard<std::mutex> lk(m);
        hold = h;
        cv.notify_all();
    }
    void release_one() {
        std::lock_guard<std::mutex> lk(m);
        ++let_go;
        cv.notify_all();
    }
};

// A session that answers "hi" to every turn.
class EchoSession final : public HostedSession {
public:
    explicit EchoSession(Turns & turns) : turns_(turns) {}

    RunResult generate(const GenerateRequest & gr,
                       const std::function<void(const TokenMetrics &)> & on_token) override {
        RunResult r;
        r.ok = true;
        {
            std::unique_lock<std::mutex> lk(turns_.m);
            ++turns_.started;
            turns_.cv.notify_all();
            while (turns_.hold && turns_.let_go == 0) {
                if (gr.stop && gr.stop->load()) {
                    ++turns_.stopped;
                    turns_.cv.notify_all();
                    r.cancelled = true;
                    return r;
                }
                // The stop is the caller's atomic, raised with no notice: looked at, as the engine does.
                turns_.cv.wait_for(lk, 5ms);
            }
            if (turns_.hold) --turns_.let_go;
        }
        TokenMetrics m;
        m.step = 1;
        m.steps = 1;
        m.piece = "hi";
        m.text = "hi";
        if (on_token) on_token(m);
        r.generated_text = "hi";
        r.summary.n_generated = 1;
        r.summary.s_per_token = 0.01;
        std::lock_guard<std::mutex> lk(turns_.m);
        ++turns_.answered;
        turns_.cv.notify_all();
        return r;
    }
    DecideResult decide(const DecideRequest &) override { return {}; }
    void cancel() override {}
    const std::string & arch() const override { return arch_; }
    int n_ctx() const override { return 32768; }
    int n_expert_used() const override { return 8; }
    ThinkControl think_control() const override { return ThinkControl::Template; }
    double load_seconds() const override { return 0.01; }

private:
    Turns & turns_;
    std::string arch_ = "fakemoe";
};

// A client on a socket of its own, for what an HTTP library's client does not do: leave while its
// request runs, or close only its sending side.
class RawClient {
public:
    explicit RawClient(int port) : s_(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((unsigned short) port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (s_ != INVALID_SOCKET && ::connect(s_, (const sockaddr *) &a, sizeof a) != 0) close();
        if (s_ == INVALID_SOCKET) return;
#if defined(_WIN32)
        const DWORD ms = (DWORD) std::chrono::duration_cast<std::chrono::milliseconds>(k_ceiling).count();
        ::setsockopt(s_, SOL_SOCKET, SO_RCVTIMEO, (const char *) &ms, sizeof ms);
#else
        timeval tv{};
        tv.tv_sec = (decltype(tv.tv_sec)) k_ceiling.count();
        ::setsockopt(s_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#endif
    }
    ~RawClient() { close(); }
    RawClient(const RawClient &) = delete;
    RawClient & operator=(const RawClient &) = delete;

    bool send(const std::string & bytes) {
        size_t off = 0;
        while (s_ != INVALID_SOCKET && off < bytes.size()) {
            const auto n = ::send(s_, bytes.data() + off, (int) (bytes.size() - off), 0);
            if (n <= 0) return false;
            off += (size_t) n;
        }
        return s_ != INVALID_SOCKET;
    }
    // A half-close: the request is sent, and the client still reads.
    void half_close() {
#if defined(_WIN32)
        ::shutdown(s_, SD_SEND);
#else
        ::shutdown(s_, SHUT_WR);
#endif
    }
    void close() {
        if (s_ == INVALID_SOCKET) return;
#if defined(_WIN32)
        ::closesocket(s_);
#else
        ::close(s_);
#endif
        s_ = INVALID_SOCKET;
    }
    // Reads until `done` holds for what has arrived; false when the connection ends (or the ceiling
    // passes) first.
    bool read_until(const std::function<bool(const std::string &)> & done) {
        char buf[4096];
        while (!done(got)) {
            if (s_ == INVALID_SOCKET) return false;
            const auto n = ::recv(s_, buf, (int) sizeof buf, 0);
            if (n <= 0) return false;
            got.append(buf, (size_t) n);
        }
        return true;
    }
    bool read_until(const std::string & marker) {
        return read_until([&](const std::string & g) { return g.find(marker) != std::string::npos; });
    }

    std::string got; // everything read so far

private:
    socket_t s_;
};

int occurrences(const std::string & s, const std::string & what) {
    int n = 0;
    for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + what.size()))
        ++n;
    return n;
}

// A POST as raw HTTP/1.1.
std::string http_post(const char * path, const json & body, const char * connection = "close") {
    const std::string b = body.dump();
    return std::string("POST ") + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n" +
           "Content-Length: " + std::to_string(b.size()) + "\r\nConnection: " + connection + "\r\n\r\n" + b;
}

const json k_hello = json::array({{{"role", "user"}, {"content", "hello"}}});

// A chat request as raw HTTP/1.1.
std::string chat_request(bool stream, const char * connection = "close") {
    return http_post("/v1/chat/completions", {{"messages", k_hello}, {"max_tokens", 4}, {"stream", stream}},
                     connection);
}

// The endpoints that run a chat turn, each with the last thing its stream sends before the turn's
// first token: the headers, or the protocol's opening frames.
struct TurnEndpoint {
    const char * path;
    json body;
    const char * opening;
};

std::vector<TurnEndpoint> turn_endpoints(bool stream) {
    std::vector<TurnEndpoint> e = {
        {"/v1/chat/completions", {{"messages", k_hello}, {"max_tokens", 4}}, "\r\n\r\n"},
        {"/v1/messages", {{"model", "m"}, {"messages", k_hello}, {"max_tokens", 4}}, "message_start"},
        {"/v1/responses", {{"model", "m"}, {"input", "hello"}, {"max_output_tokens", 4}}, "response.in_progress"},
        {"/v1/completions", {{"prompt", "hello"}, {"max_tokens", 4}}, "\r\n\r\n"},
    };
    for (TurnEndpoint & x : e)
        x.body["stream"] = stream;
    return e;
}

// Whether `got` holds all a stream sent up to `opening`, its chunk's end included: a client that has
// read it has nothing left unread, so its close is a plain end of stream rather than a reset.
bool has_opening(const std::string & got, const char * opening) {
    const auto ends = [&](const char * e) {
        const size_t n = std::strlen(e);
        return got.size() >= n && got.compare(got.size() - n, n, e) == 0;
    };
    return got.find(opening) != std::string::npos && (ends("\r\n\r\n") || ends("\n\n\r\n"));
}

// What the scripted engine and planner did, and what the test tells them to do next.
struct Script {
    std::mutex m;
    std::condition_variable cv;
    int opened = 0;        // sessions opened
    int open_failures = 0; // opens made to fail
    int fail_next_opens = 0;
    int plans = 0; // plans made
    uint64_t host_free = 4ull << 30;
    uint64_t device_free = 2ull << 30;
    uint64_t other_free = 3ull << 30, private_memory = 0;
    float opened_temp = 0;
    bool draft_capable = false, shared_device = false, lockable_known = true;
    uint64_t lockable = 2ull << 30;
    uint64_t holdable = 0;
    bool hold_hardware = false;
    bool hardware_entered = false;
    int hardware_gate_timeouts = 0;
    int held_plan = 0;
    int released_plan = 0;
    int plan_gate_timeouts = 0;
    // The device-cache warm the last session opened with: the list's length (-1 for none), its first
    // expert, and the switch.
    long opened_warm = -2;
    uint32_t opened_warm_first = 0;
    bool opened_warm_on = false;

    int hold_next_plan() {
        std::lock_guard<std::mutex> lk(m);
        return held_plan = plans + 1;
    }
    void release_plan(int plan) {
        std::lock_guard<std::mutex> lk(m);
        released_plan = plan;
        changed();
    }

    template <class F> bool wait(F pred, std::chrono::milliseconds limit = k_ceiling) {
        std::unique_lock<std::mutex> lk(m);
        return cv.wait_for(lk, limit, pred);
    }
    void changed() { cv.notify_all(); }
};

json get_json(httplib::Client & cli, const char * path) {
    auto res = cli.Get(path);
    if (!res || res->status != 200) return json::object();
    try {
        return json::parse(res->body);
    } catch (...) {
        return json::object();
    }
}

int post(httplib::Client & cli, const char * path, const json & body, const char * method = "POST") {
    auto res = std::string(method) == "PUT" ? cli.Put(path, body.dump(), "application/json")
                                            : cli.Post(path, body.dump(), "application/json");
    return res ? res->status : -1;
}

int chat(httplib::Client & cli) {
    return post(cli, "/v1/chat/completions",
                {{"messages", json::array({{{"role", "user"}, {"content", "hello"}}})}, {"max_tokens", 4}});
}

struct HttpReply {
    int status = -1;
    json body = json::object();
};

// Concurrent requests must not share httplib's client or its connection.
HttpReply request(int port, const char * method, const char * path, const json & body = json::object()) {
    httplib::Client cli("127.0.0.1", port);
    cli.set_connection_timeout(k_ceiling);
    cli.set_read_timeout(k_ceiling);
    cli.set_write_timeout(k_ceiling);
    auto res = std::string(method) == "GET" ? cli.Get(path) : cli.Post(path, body.dump(), "application/json");
    if (!res) return {};
    json parsed = json::parse(res->body, nullptr, false);
    return {res->status, parsed.is_discarded() ? json::object() : parsed};
}

HttpReply finish(std::future<HttpReply> & pending, const std::string & what) {
    const bool done = pending.wait_for(k_ceiling) == std::future_status::ready;
    check(done, what + " returns");
    return done ? pending.get() : HttpReply{};
}

// Two turns admitted while planning leave one holding the serving ticket and one in the line.
// The metric proves they reached the host before we cancel; a client-side "started" flag would not.
bool wait_deferred(httplib::Client & cli) {
    const auto end = std::chrono::steady_clock::now() + k_ceiling;
    while (std::chrono::steady_clock::now() < end) {
        auto res = cli.Get("/metrics");
        if (res && res->status == 200 && res->body.find("llamacpp:requests_deferred 1\n") != std::string::npos)
            return true;
    }
    return false;
}

// Wait until /api/info satisfies `pred`; it changes on the server's own threads.
bool wait_info(httplib::Client & cli, const std::function<bool(const json &)> & pred) {
    const auto end = std::chrono::steady_clock::now() + k_ceiling;
    while (std::chrono::steady_clock::now() < end) {
        if (pred(get_json(cli, "/api/info"))) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

// Wait until `n` turns wait in line, as /metrics counts them (llama-server's requests_deferred); the
// line changes on the server's own threads.
bool wait_deferred(httplib::Client & cli, int n) {
    const std::string key = "\nllamacpp:requests_deferred ";
    const auto end = std::chrono::steady_clock::now() + k_ceiling;
    while (std::chrono::steady_clock::now() < end) {
        auto res = cli.Get("/metrics");
        const size_t at = res && res->status == 200 ? res->body.find(key) : std::string::npos;
        if (at != std::string::npos && std::atoi(res->body.c_str() + at + key.size()) == n) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

bool ready(const json & i) {
    return i.value("state", "") == "ready";
}

bool empty_host(const json & i) {
    return i.value("state", "") == "empty" && i.contains("model") && i["model"].is_null() &&
           i.value("error", "missing") == "" && !i.value("generating", true);
}

std::string config_value(httplib::Client & cli, const char * key) {
    const json c = get_json(cli, "/api/config");
    if (!c.contains("values") || !c["values"].contains(key)) return "";
    const json & v = c["values"][key];
    return v.is_string() ? v.get<std::string>() : v.dump();
}

std::string read_knobs(const fs::path & routing) {
    std::error_code ec;
    for (const auto & e : fs::directory_iterator(routing, ec))
        if (e.path().extension() == ".knobs") {
            std::ifstream f(e.path());
            std::stringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }
    return "";
}

std::string read_file(const fs::path & path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

json read_records(const fs::path & routing) {
    json records = json::object();
    std::error_code ec;
    for (const auto & e : fs::directory_iterator(routing, ec))
        if (e.is_regular_file()) records[e.path().filename().u8string()] = read_file(e.path());
    return records;
}

} // namespace

int main() {
    static int counter = 0;
    const fs::path dir = fs::temp_directory_path() / ("bmoe-server-app-test-" + std::to_string((long long) BMOE_PID) +
                                                      "-" + std::to_string(++counter));
    fs::remove_all(dir);
    fs::create_directories(dir / "models");
    const fs::path model = dir / "models" / "fake.gguf";
    {
        std::ofstream f(model, std::ios::binary);
        f << "not a real model " << model.filename().u8string();
    }

    Script sc;
    Turns turns;
    ServerSeams seams;
    seams.open_session = [&](const SessionConfig & cfg, std::string & error) -> std::unique_ptr<HostedSession> {
        std::lock_guard<std::mutex> lk(sc.m);
        sc.opened_temp = cfg.sampling.temp;
        sc.opened_warm = cfg.moe.device_cache_warm_experts ? (long) cfg.moe.device_cache_warm_experts->size() : -1;
        sc.opened_warm_first = sc.opened_warm > 0 ? (*cfg.moe.device_cache_warm_experts)[0] : 0;
        sc.opened_warm_on = cfg.moe.device_cache_warm;
        if (sc.fail_next_opens > 0) {
            --sc.fail_next_opens;
            ++sc.open_failures;
            error = "out of device memory";
            sc.changed();
            return nullptr;
        }
        ++sc.opened;
        sc.changed();
        return std::make_unique<EchoSession>(turns);
    };
    // A plan that names a side of the device tier, as one beside a card of its own does; its own value
    // `trial-device-cache` tells the plan as made from the other side's.
    seams.plan = [&](const RunConfig & cfg) {
        std::unique_lock<std::mutex> lk(sc.m);
        const int serial = ++sc.plans;
        const bool held = serial == sc.held_plan;
        sc.changed();
        // Deliberately ignore cancellation: acceptance must reject even a successful result from
        // a probe that could not stop inside its current stage. Time only bounds a broken test.
        if (held && !sc.cv.wait_for(lk, k_ceiling, [&] { return sc.released_plan >= serial; })) ++sc.plan_gate_timeouts;
        lk.unlock();
        PlanOutcome p;
        p.ok = true;
        p.hardware = "0123456789abcdef";
        p.body = json{{"available", true}, {"model", cfg.model_path}, {"script_plan", serial}};
        // And a device-cache warm it turned on: which experts it reads is the plan's, from the record, in no value.
        p.values = {{"trial-device-cache", "1"}, {"device-cache-warm", "true"}};
        p.decisions =
            json::array({{{"knob", "devices"}, {"value", "NPU0"}, {"unmet", true}, {"brief", "NPU0 cannot hold it."}}});
        if (held) {
            p.values["ctx-size"] = "16384";
            // An accepted auto plan would arm an unconfirmed verdict before the opener runs.
            p.values["prefill-device"] = "script-device";
            p.decisions = json::array({{{"key", "ctx-size"}, {"reason", "a held scripted measurement"}}});
        }
        auto basis = std::make_shared<PlanBasis>();
        basis->cfg = cfg;
        basis->facts.hw = seams.plan_hardware();
        {
            std::lock_guard<std::mutex> lk(sc.m);
            basis->facts.model.has_mtp = sc.draft_capable;
            Plan & plan = basis->facts.plan;
            plan.placement.device_bytes = 1536ull << 20;
            plan.placement.projected_use = {{"script-device", 512ull << 20}, {"other-device", 1024ull << 20}};
            plan.allocation.ledger.held = 1ull << 30;
            plan.allocation.ledger.locked = 256ull << 20;
            plan.fallback_memory.host = 1536ull << 20; // instead of the selected side, not beside it
            if (sc.shared_device) {
                plan.side_memory.host = 2ull << 30; // host + shared allocation in the same pool
                plan.side_memory.devices["script-device"] = 768ull << 20;
            }
        }
        basis->facts.plan.config = cfg;
        basis->facts.plan.config.trial.device_tier = 1;
        basis->facts.plan.config.moe.device_cache_warm_experts =
            std::make_shared<const std::vector<uint32_t>>(std::vector<uint32_t>{(3u << 16) | 7u, 5u, (1u << 16) | 2u});
        p.basis = basis;
        return p;
    };
    seams.plan_hardware = [&] {
        std::unique_lock<std::mutex> lk(sc.m);
        if (sc.hold_hardware) {
            sc.hardware_entered = true;
            sc.changed();
            if (!sc.cv.wait_for(lk, k_ceiling, [&] { return !sc.hold_hardware; })) ++sc.hardware_gate_timeouts;
        }
        HardwareProfile hw;
        hw.memory_total = 8ull << 30;
        hw.residency_budget = sc.host_free;
        hw.holdable_bytes = sc.holdable;
        hw.holdable_from = sc.holdable ? Headroom::Compressible : Headroom::Unknown;
        hw.lockable_bytes = hw.lock_in_place_bytes = sc.lockable;
        hw.lockable_bytes_known = sc.lockable_known;
        hw.n_cores = 4;
        ComputeDevice gpu;
        gpu.name = "script-device";
        gpu.memory_total = 4ull << 30;
        gpu.memory_free = sc.device_free;
        gpu.shares_host_memory = sc.shared_device ? Tri::Yes : Tri::No;
        gpu.private_memory_total = sc.private_memory;
        hw.devices.push_back(gpu);
        gpu.name = "other-device";
        gpu.private_memory_total = 0;
        gpu.shares_host_memory = Tri::No;
        gpu.memory_free = sc.other_free;
        hw.devices.push_back(gpu);
        return hw;
    };
    seams.load_backends = false; // nothing here computes; the start does not wait on the machine's driver
    // Connect writes into a home of the test's own, from a client catalog of its own.
    seams.home = (dir / "home").u8string();
    {
        fs::create_directories(dir / "catalog");
        std::ofstream c(dir / "catalog" / "clients.json", std::ios::binary);
        c << R"({"clients": [{"id": "t", "name": "T", "files": [{"path": "~/.t/settings.json", "format": "json",
              "set": [{"key": ["model"], "value": "{{model}}"}, {"key": ["ctx"], "value": "{{context}}"}]}]}]})";
        fs::create_directories(dir / "home" / ".t");
        std::ofstream t(dir / "home" / ".t" / "settings.json", std::ios::binary);
        t << "{\n  \"model\": \"theirs\"\n}\n";
    }
    std::promise<int> port_promise;
    seams.bound = [&](int port) { port_promise.set_value(port); };

    Embedding emb;
    emb.seams = &seams;
    std::promise<std::function<void()>> stop_promise;
    std::atomic<bool> stop_set{false};
    emb.listening = [&](std::function<void()> stop) {
        if (stop && !stop_set.exchange(true)) stop_promise.set_value(stop);
    };

    // Another program's server holds the port this one prefers, with the library's default options (a
    // port shared where the stack allows it): the server must move past it, not share it, and say
    // where it went in the port file.
    httplib::Server holder;
    holder.Get("/",
               [](const httplib::Request &, httplib::Response & res) { res.set_content("not bmoe", "text/plain"); });
    // A port with room for the fallback after it: the system may hand out one at the top of the range.
    int held = holder.bind_to_any_port("127.0.0.1");
    for (int i = 0; i < 16 && held > k_port_max - k_port_fallback_tries; ++i) {
        holder.stop();
        held = holder.bind_to_any_port("127.0.0.1");
    }
    std::thread holding([&] { holder.listen_after_bind(); });
    holder.wait_until_ready();
    check(held > 0, "another server holds a port");

    const std::string dir_s = dir.u8string(), models_s = (dir / "models").u8string(), model_s = model.u8string();
    const std::string port_file = (dir / "server.port").u8string();
    const std::string catalog_s = (dir / "catalog" / "models.json").u8string();
    std::vector<std::string> args = {"bmoe-server",     "--host",      "127.0.0.1", "--port",     std::to_string(held),
                                     "--port-fallback", "--port-file", port_file,   "--data-dir", dir_s,
                                     "--models-dir",    models_s,      "--model",   model_s,      "--catalog",
                                     catalog_s};
    std::vector<char *> argv;
    for (std::string & a : args)
        argv.push_back(a.data());
    std::thread server([&] { run((int) argv.size(), argv.data(), emb); });

    // The port is reported as soon as the socket is bound, before the server's start-up work; a request
    // sent before the server serves waits in the listen queue.
    auto port_future = port_promise.get_future();
    auto stop_future = stop_promise.get_future();
    const bool bound = port_future.wait_for(k_ceiling) == std::future_status::ready;
    check(bound, "the server binds a port");
    if (!bound) {
        server.detach();
        holder.stop();
        holding.join();
        return 1;
    }
    const int port = port_future.get();
    check(port != held && port > held && port < held + k_port_fallback_tries,
          "a port in use is moved past, to a free one after it");
    check(read_port_file(port_file) == port, "the port taken is in the port file once bound");
    holder.stop();
    holding.join();
    httplib::Client cli("127.0.0.1", port);
    cli.set_connection_timeout(k_ceiling);
    cli.set_read_timeout(k_ceiling);
    cli.set_write_timeout(k_ceiling);

    const auto opened = [&] {
        std::lock_guard<std::mutex> lk(sc.m);
        return sc.opened;
    };
    const auto plans = [&] {
        std::lock_guard<std::mutex> lk(sc.m);
        return sc.plans;
    };
    const auto knobs = [&] { return read_knobs(dir / "routing"); };
    const auto open_attempts = [&] {
        std::lock_guard<std::mutex> lk(sc.m);
        return sc.opened + sc.open_failures;
    };
    // Host state changes on unload; only these settings and on-disk effects must stay unchanged.
    const auto effects = [&] {
        const json c = get_json(cli, "/api/config");
        return json{{"values", c.value("values", json::object())},
                    {"plan", c.value("plan", json())},
                    {"settings", read_file(dir / "settings.json")},
                    {"records", read_records(dir / "routing")}};
    };

    // ── the model named at launch: planned once, and loaded on the plan as made ──
    check(wait_info(cli, ready) && opened() == 1 && plans() == 1,
          "the model named at launch is planned once and opened once");
    check(config_value(cli, "trial-device-cache") == "1", "it runs the plan as made, the side it names included");
    check(
        sc.wait([&] { return sc.opened_warm == 3 && sc.opened_warm_first == ((3u << 16) | 7u) && sc.opened_warm_on; }),
        "the device-cache warm the plan turned on opens with the plan's experts, which no setting carries");
    check(chat(cli) == 200 && chat(cli) == 200 && opened() == 1 && plans() == 1 &&
              get_json(cli, "/api/info").value("state", "") == "ready",
          "the first answers come from that load: no model is opened to try a side, none reopened");
    check(knobs().find("unviable") == std::string::npos, "a side that opened has no failure kept");

    // ── settings that do not belong to this run never refuse it ──
    {
        const auto set = [&](const json & update) {
            const auto r = cli.Put("/api/config", update.dump(), "application/json");
            return r && r->status == 200 ? json::parse(r->body, nullptr, false) : json::object();
        };
        check(get_json(cli, "/api/config").value("valid", false), "the plan's settings are valid");
        json c = set({{"values", {{"drafter-file", "/gone/drafter.gguf"}}}});
        check(c.value("valid", false) && config_value(cli, "drafter-file") == "/gone/drafter.gguf",
              "a draft file is kept, and not used, by a run that drafts with nothing");
        c = set({{"values", {{"trial-width", 0}, {"trial-width-narrow", 64}}}});
        check(c.value("valid", false), "a person's measurement stands where the plan's own rules it out");
        c = set({{"reset", {"drafter-file", "trial-width", "trial-width-narrow"}}});
        check(c.value("valid", false) && config_value(cli, "trial-device-cache") == "1", "back on the plan as made");
        // What the plan could not follow is said while the setting holds the value it answered.
        check(c.value("unmet", json()) == json::object(), "a setting nobody set has nothing unmet");
        c = set({{"values", {{"devices", "NPU0"}}}});
        check(c.value("unmet", json()) == json{{"devices", "NPU0 cannot hold it."}},
              "a device the plan could not use says why");
        check(c["flags"].value("devices", "") == "--devices NPU0", "a setting says what it adds to the command line");
        c = set({{"values", {{"devices", "cpu"}}}});
        check(c.value("unmet", json()) == json::object(), "changed, the setting is no longer answered by that plan");
        set({{"reset", {"devices"}}});
    }

    // A load of the model whose first `fail` opens fail.
    const auto load_failing = [&](int fail) {
        std::lock_guard<std::mutex> lk(sc.m);
        sc.fail_next_opens = fail;
    };

    // ── a load whose named side will not open opens the other side, and remembers ──
    {
        load_failing(1);
        const int failed = sc.open_failures, before = opened();
        check(post(cli, "/api/session/load", {{"model", model.u8string()}}) == 202, "a load whose side will fail");
        check(sc.wait([&] { return sc.open_failures > failed && sc.opened > before; }) && wait_info(cli, ready) &&
                  opened() == before + 1,
              "the named side fails to open, and the other side is loaded instead");
        check(config_value(cli, "trial-device-cache") != "1", "the plan served is the other side's");
        check(knobs().find("unviable=device_cache:1") != std::string::npos, "the failure is kept against the side");
        check(chat(cli) == 200, "and the other side answers");
    }

    // ── neither side opens: an error, and nothing more is kept against the side ──
    {
        load_failing(2);
        const int failed = sc.open_failures, before = opened();
        check(post(cli, "/api/session/load", {{"model", model.u8string()}}) == 202, "a load neither side of opens");
        check(sc.wait([&] {
            return sc.open_failures >= failed + 2;
        }) && wait_info(cli, [](const json & i) { return i.value("state", "") == "error" && i["model"].is_null(); }),
              "it ends in error with no model named");
        check(opened() == before && knobs().find("unviable=device_cache:1") != std::string::npos,
              "nothing opened, and the count is as it was: only an open of the other side says the failure was the "
              "side's");
    }

    // ── a load that failed is said until a person dismisses it, and kept for a restart ──
    {
        const json ll = get_json(cli, "/api/info").value("last_load", json());
        check(ll.value("outcome", "") == "failed" && ll.value("model", "") == "fake.gguf" &&
                  !ll.value("message", "").empty() && !ll.contains("path"),
              "the failed load is in /api/info, by file name, with why");
        check(fs::exists(dir / "last-load.json"), "and kept in the data folder for the next start");
        check(post(cli, "/api/last-load/dismiss", json::object()) == 200 &&
                  get_json(cli, "/api/info")["last_load"].is_null() && !fs::exists(dir / "last-load.json"),
              "dismissed, it is said no more");
        check(get_json(cli, "/api/info").value("state", "") == "empty",
              "and the host is no longer in error: no client says the same failure again in other words");
    }

    // ── a second failure reaches the count a plan drops the side at ──
    {
        load_failing(1);
        const int failed = sc.open_failures, before = opened();
        check(post(cli, "/api/session/load", {{"model", model.u8string()}}) == 202, "the side fails a second time");
        check(sc.wait([&] { return sc.open_failures > failed && sc.opened > before; }) && wait_info(cli, ready),
              "the other side is loaded again");
        check(knobs().find("unviable=device_cache:" + std::to_string(MeasuredKnobs::unviable_max)) != std::string::npos,
              "the second failure is counted on the first: the side has reached the limit");
    }

    // ── a run loaded again opens as it was, measuring nothing ──
    {
        check(get_json(cli, "/api/info")["last_load"].is_null() && !fs::exists(dir / "last-load.json"),
              "a load that opened leaves no notice");
        const json runs = get_json(cli, "/api/runs").value("runs", json::array());
        check(runs.size() >= 2 && runs[0].value("current", false) && runs[0].value("loadable", false) &&
                  !runs[1].value("current", true) && !runs[0].contains("path") && !runs[0].contains("plan"),
              "the runs say which is loaded and which can load again, by name only");
        check(fs::exists(dir / "runs.json"), "the runs are kept in the data folder");
        // A setting changed since that run: loading the run again sets its own back.
        check(post(cli, "/api/config", {{"values", {{"ctx-size", 4096}}}}, "PUT") == 200 &&
                  config_value(cli, "ctx-size") == "4096",
              "a setting is changed after the run");
        const int planned = plans(), before = opened();
        check(post(cli, "/api/runs/load", {{"id", runs[1].value("id", "")}}) == 202, "an earlier run is loaded again");
        check(sc.wait([&] { return sc.opened > before; }) && wait_info(cli, ready) && plans() == planned,
              "it opens on the plan it ran with: nothing is measured");
        const json user = get_json(cli, "/api/config").value("user_keys", json::array());
        check(std::find(user.begin(), user.end(), json("ctx-size")) == user.end(),
              "with the settings it ran with: the one changed since is dropped");
        check(post(cli, "/api/runs/load", {{"id", "no-such-run"}}) == 404, "a run the server never made is refused");
    }

    // ── a streaming client that leaves stops its own turn, in the prefill, on every streaming endpoint ──
    // What the stream sent is read first, so the close is a plain end of stream, not a reset: the first
    // keep-alive after it still goes out, and only the second fails.
    for (const TurnEndpoint & e : turn_endpoints(true)) {
        const int started = turns.count(turns.started), stopped = turns.count(turns.stopped);
        turns.set_hold(true);
        RawClient a(port);
        check(a.send(http_post(e.path, e.body)) && turns.wait([&] { return turns.started == started + 1; }) &&
                  a.read_until([&](const std::string & g) { return has_opening(g, e.opening); }),
              std::string(e.path) + ": a streamed turn is held in its prefill, its stream begun");
        a.close();
        check(turns.wait([&] { return turns.stopped == stopped + 1; }),
              std::string(e.path) + ": the client that leaves stops its turn inside the prefill");
        turns.set_hold(false);
    }

    // ── ... and so does one that does not stream: nothing is sent before its answer, so its close is a
    // plain end of stream as well ──
    for (const TurnEndpoint & e : turn_endpoints(false)) {
        const int started = turns.count(turns.started), stopped = turns.count(turns.stopped);
        turns.set_hold(true);
        RawClient a(port);
        check(a.send(http_post(e.path, e.body)) && turns.wait([&] { return turns.started == started + 1; }),
              std::string(e.path) + " without streaming: a turn is held in its prefill");
        a.close();
        check(turns.wait([&] { return turns.stopped == stopped + 1; }),
              std::string(e.path) + " without streaming: the client that leaves stops its turn inside the prefill");
        turns.set_hold(false);
    }

    // ── ... and no other: the turn waiting behind it runs ──
    for (const bool stream : {true, false}) {
        const std::string held = stream ? "a streamed turn" : "a turn without streaming";
        const int started = turns.count(turns.started), stopped = turns.count(turns.stopped);
        turns.set_hold(true);
        RawClient a(port), b(port);
        check(a.send(chat_request(stream)) && turns.wait([&] { return turns.started == started + 1; }),
              held + " is held in its prefill");
        check(b.send(chat_request(true)) && b.read_until(": waiting for a turn"), "a second waits behind it");
        if (stream)
            check(a.read_until([](const std::string & g) { return has_opening(g, "\r\n\r\n"); }),
                  "the held turn's stream has begun");
        a.close();
        check(turns.wait([&] { return turns.stopped == stopped + 1; }),
              "the client of " + held + " that leaves stops its turn inside the prefill");
        check(turns.wait([&] { return turns.started == started + 2; }), "and the turn waiting behind it runs");
        turns.release_one();
        check(b.read_until("data: [DONE]") && turns.count(turns.stopped) == stopped + 1,
              "it answers in full: the stop was the leaving client's alone");
        turns.set_hold(false);
    }

    // ── a client without a stream that leaves while it waits gives its place up at once ──
    {
        const int started = turns.count(turns.started), stopped = turns.count(turns.stopped);
        turns.set_hold(true);
        RawClient a(port), b(port);
        check(a.send(chat_request(true)) && turns.wait([&] { return turns.started == started + 1; }),
              "a streamed turn is held in its prefill");
        check(b.send(chat_request(false)) && wait_deferred(cli, 1), "a second, without streaming, waits behind it");
        b.close();
        check(wait_deferred(cli, 0) && turns.count(turns.started) == started + 1,
              "the waiting client that leaves gives its place up while the turn before it still runs");
        turns.release_one();
        check(a.read_until("data: [DONE]") && turns.count(turns.stopped) == stopped,
              "and the running turn answers in full");
        turns.set_hold(false);
    }

    // ── a streaming client that only half-closes keeps its turn (without a stream a half-close counts as
    // leaving, docs/server-api.md) ──
    {
        const int started = turns.count(turns.started), stopped = turns.count(turns.stopped);
        turns.set_hold(true);
        RawClient c(port);
        check(c.send(chat_request(true)) && turns.wait([&] { return turns.started == started + 1; }),
              "a streamed turn is held in its prefill");
        c.half_close();
        check(c.read_until([](const std::string & g) { return occurrences(g, ": ping") >= StreamKeepalive::k_probes; }),
              "a client that half-closes reads the keep-alives the closed-reading connection gets");
        turns.release_one();
        check(c.read_until("data: [DONE]") && turns.count(turns.stopped) == stopped,
              "and keeps its turn: the answer comes in full");
        turns.set_hold(false);
    }

    // ── without a stream nothing tells a half-close from a client that left: it counts as leaving, and
    // the client reads why ──
    {
        const int started = turns.count(turns.started), stopped = turns.count(turns.stopped);
        turns.set_hold(true);
        RawClient n(port);
        check(n.send(chat_request(false)) && turns.wait([&] { return turns.started == started + 1; }),
              "a turn without streaming is held in its prefill");
        n.half_close();
        check(turns.wait([&] { return turns.stopped == stopped + 1; }) && n.read_until([](const std::string & g) {
            return g.find("client_gone") != std::string::npos;
        }) && n.got.rfind("HTTP/1.1 499", 0) == 0,
              "a half-close without streaming stops its turn, answered 499 client_gone");
        turns.set_hold(false);
    }

    // ── a connection kept alive: neither request's turn is stopped ──
    {
        const int answered = turns.count(turns.answered), stopped = turns.count(turns.stopped);
        RawClient k(port);
        check(k.send(chat_request(true, "keep-alive")) && k.read_until("data: [DONE]") && k.read_until("\r\n0\r\n\r\n"),
              "a streamed answer on a connection kept alive");
        k.got.clear();
        check(k.send(chat_request(false)) && k.read_until([](const std::string & g) {
            return g.find("\"hi\"") != std::string::npos;
        }) && k.got.rfind("HTTP/1.1 200", 0) == 0,
              "then a second request on it");
        check(turns.count(turns.answered) == answered + 2 && turns.count(turns.stopped) == stopped,
              "both turns answered, none stopped");
    }

    // Connect: an agent set up from the loaded model, brought to the next model when it loads, and
    // given back as it was.
    {
        const fs::path settings = dir / "home" / ".t" / "settings.json";
        const auto read = [&] {
            std::ifstream f(settings, std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            return ss.str();
        };
        check(wait_info(cli, ready), "a model is ready to connect an agent to");
        check(post(cli, "/api/connect/t", json::object()) == 200, "Connect answers");
        json s = json::parse(read(), nullptr, false);
        check(s.value("model", "") == "fake.gguf" && s.value("ctx", 0) == 32768,
              "the agent asks for the loaded model, at its context");
        check(get_json(cli, "/api/connect")["clients"][0].value("state", "") == "connected", "and is listed connected");
        const fs::path other = dir / "models" / "other.gguf";
        {
            std::ofstream f(other, std::ios::binary);
            f << "not a real model either";
        }
        check(post(cli, "/api/session/load", {{"model", other.u8string()}}) == 202, "another model is loaded");
        check(wait_info(cli,
                        [](const json & i) {
                            return ready(i) && i.value("model", json::object()).value("name", "") == "other.gguf";
                        }),
              "and is ready");
        const auto until = std::chrono::steady_clock::now() + k_ceiling;
        while (std::chrono::steady_clock::now() < until && read().find("other.gguf") == std::string::npos)
            std::this_thread::sleep_for(5ms);
        check(read().find("\"model\": \"other.gguf\"") != std::string::npos,
              "a load brings the connected agent to the new model");
        auto del = cli.Delete("/api/connect/t", "{}", "application/json");
        check(del && del->status == 200 && read() == "{\n  \"model\": \"theirs\"\n}\n",
              "Disconnect gives the agent's settings back as they were");
    }

    // A standalone measurement after a stop must have its own fresh job. It caches, but does not
    // apply, its result, and its RAII end must leave no model "coming" for the next request.
    const auto measure_fresh = [&](const std::string & why) {
        const int before = plans(), before_opens = open_attempts();
        const json before_effects = effects();
        const HttpReply measured = request(port, "GET", "/api/plan?measure=1");
        check(measured.status == 200 && measured.body.value("available", false) &&
                  !measured.body.value("cancelled", false) && measured.body.value("script_plan", 0) == before + 1,
              why + ": a fresh standalone measurement succeeds");
        const json cached = get_json(cli, "/api/plan?cached=1");
        check(cached.value("cached", false) && cached.value("script_plan", 0) == before + 1 && plans() == before + 1,
              why + ": exactly that measurement replaces the cached plan");
        check(empty_host(get_json(cli, "/api/info")) && effects() == before_effects && open_attempts() == before_opens,
              why + ": measurement ends planning without applying settings, writing records or opening a model");
    };
    const json chat_body = {{"messages", json::array({{{"role", "user"}, {"content", "hello"}}})}, {"max_tokens", 4}};
    const auto ask_chat = [&] { return request(port, "POST", "/v1/chat/completions", chat_body); };

    // ── #746: an auto load stopped inside measurement cannot load later ──
    for (const char * stop : {"/api/cancel", "/api/session/unload"}) {
        const std::string why = std::string("auto planning, ") + stop;
        const int before = plans(), before_opens = open_attempts();
        const json before_effects = effects();
        const int held_plan = sc.hold_next_plan();
        // The model is already selected. No request-side settings write can mask a plan's effects.
        auto loading = std::async(std::launch::async, [&] { return request(port, "POST", "/api/session/load"); });
        check(sc.wait([&] { return sc.plans == held_plan; }) &&
                  get_json(cli, "/api/info").value("state", "") == "planning" && open_attempts() == before_opens,
              why + ": the auto load is held in planning, before any opener");
        const json cached_before = get_json(cli, "/api/plan?cached=1");
        auto first_turn = std::async(std::launch::async, ask_chat);
        auto second_turn = std::async(std::launch::async, ask_chat);
        check(wait_deferred(cli), why + ": chat turns are admitted and waiting for the planned model");
        check(request(port, "POST", stop).status == 200, why + ": the stop answers while the probe is still held");
        sc.release_plan(held_plan);
        const HttpReply loaded = finish(loading, why + ": load");
        check(loaded.status == 400 && loaded.body.value("error", "") == "the load was stopped" &&
                  loaded.body.value("code", "") == "stopped",
              why + ": a late successful plan is refused as a stopped load, with the code a UI reads");
        const HttpReply first = finish(first_turn, why + ": first waiting turn");
        const HttpReply second = finish(second_turn, why + ": second waiting turn");
        check(first.status == 503 && first.body.value("code", "") == "no_model" && second.status == 503 &&
                  second.body.value("code", "") == "no_model",
              why + ": waiting turns wake with no model, rather than answering from a delayed load");
        check(empty_host(get_json(cli, "/api/info")) && open_attempts() == before_opens && plans() == before + 1,
              why + ": the host stays empty, with one measurement and no delayed or fallback opener");
        check(effects() == before_effects, why + ": no plan settings, persisted settings or knob records changed");
        check(get_json(cli, "/api/plan?cached=1") == cached_before, why + ": the rejected plan was not cached");
        measure_fresh(why);
    }

    // ── #746: stopping a standalone measurement preserves last_plan, not a sticky stop flag ──
    for (const char * stop : {"/api/cancel", "/api/session/unload"}) {
        const std::string why = std::string("standalone planning, ") + stop;
        const int before = plans(), before_opens = open_attempts();
        const json before_effects = effects(), cached_before = get_json(cli, "/api/plan?cached=1");
        const int held_plan = sc.hold_next_plan();
        auto measuring = std::async(std::launch::async, [&] { return request(port, "GET", "/api/plan?measure=1"); });
        check(sc.wait([&] { return sc.plans == held_plan; }) &&
                  get_json(cli, "/api/info").value("state", "") == "planning",
              why + ": the standalone measurement owns an admitted planning job");
        check(request(port, "POST", stop).status == 200, why + ": the stop answers before the probe returns");
        // A refused concurrent request must neither measure nor re-admit/reset the active job,
        // including after unload has already cleared the visible planning state.
        check(request(port, "GET", "/api/plan?measure=1").status == 409 && plans() == before + 1,
              why + ": an overlapping measurement is refused without resetting the stopped job");
        sc.release_plan(held_plan);
        const HttpReply measured = finish(measuring, why + ": measurement");
        check(measured.status == 200 && measured.body.value("available", false) &&
                  measured.body.value("cancelled", false) && measured.body.value("declined", false) &&
                  measured.body.value("decline_reason", "") == "the measurement was stopped" &&
                  !measured.body.contains("script_plan"),
              why + ": a late success is returned as an available, cancelled, declined measurement");
        check(get_json(cli, "/api/plan?cached=1") == cached_before,
              why + ": cancellation does not replace the last successful cached plan");
        check(empty_host(get_json(cli, "/api/info")) && open_attempts() == before_opens && plans() == before + 1 &&
                  effects() == before_effects,
              why + ": planning ends empty with exact serial counts and no settings, records or opener effects");
        measure_fresh(why);
    }
    {
        std::lock_guard<std::mutex> lk(sc.m);
        check(sc.plan_gate_timeouts == 0, "every held measurement was released by an event, never by its watchdog");
    }

    // ── #899: Apply loads the measured plan, unless its inputs no longer match ──
    {
        const auto apply = [&] { return request(port, "POST", "/api/plan/apply", {{"load", true}}); };
        const auto measure = [&] { return request(port, "GET", "/api/plan?measure=1").body.value("script_plan", 0); };
        const auto unload = [&] {
            check(request(port, "POST", "/api/session/unload").status == 200 && empty_host(get_json(cli, "/api/info")),
                  "the model is unloaded for the next Apply measurement");
        };
        const auto expect_apply = [&](int serial, const std::string & reason) {
            const HttpReply r = apply();
            const int expected = reason.empty() ? serial : serial + 1;
            check(serial > 0 && r.status == 200 && wait_info(cli, ready) && plans() == expected &&
                      get_json(cli, "/api/plan?cached=1").value("script_plan", 0) == expected &&
                      r.body.value("replan_reason", "") == reason,
                  reason.empty() ? "Apply opens the exact measured plan, with no second measurement"
                                 : "Apply measures once again: " + reason);
        };

        // Both ways a client can Stop while checking the plan must share the load's job.
        for (const char * stop : {"/api/cancel", "/api/session/unload"}) {
            const int serial = measure(), opened_before = open_attempts();
            {
                std::lock_guard<std::mutex> lk(sc.m);
                sc.hardware_entered = false;
                sc.hold_hardware = true;
            }
            auto pending = std::async(std::launch::async, apply);
            check(sc.wait([&] { return sc.hardware_entered; }) &&
                      get_json(cli, "/api/info").value("state", "") == "planning",
                  std::string(stop) + ": Apply is admitted while checking its measurement");
            check(request(port, "POST", stop).status == 200, std::string(stop) + ": Stop answers during the check");
            {
                std::lock_guard<std::mutex> lk(sc.m);
                sc.hold_hardware = false;
                sc.changed();
            }
            const HttpReply stopped = finish(pending, "Apply after Stop");
            check(stopped.status == 400 && stopped.body.value("code", "") == "stopped" &&
                      empty_host(get_json(cli, "/api/info")) && plans() == serial && open_attempts() == opened_before,
                  "a late successful Apply check cannot open a model or remeasure after Stop");
        }
        {
            std::lock_guard<std::mutex> lk(sc.m);
            check(sc.hardware_gate_timeouts == 0, "Apply checks released by Stop events, never watchdog");
        }

        // Applying without load still only changes the plan layer.
        int serial = measure();
        check(request(port, "POST", "/api/plan/apply", {{"load", false}}).status == 200 && plans() == serial &&
                  empty_host(get_json(cli, "/api/info")),
              "Apply without load neither opens the model nor measures again");

        // Stable host/device memory, including ordinary read noise.
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.host_free -= 1ull << 20;
            sc.lockable -= 1ull << 20;
        }
        expect_apply(serial, "");
        unload();

        serial = measure();
        check(post(cli, "/api/config", {{"values", {{"ctx-size", 8192}}}}, "PUT") == 200,
              "the operator changes a setting after measuring");
        expect_apply(serial, "the settings changed since the measurement");
        unload();
        check(post(cli, "/api/config", {{"reset", {"ctx-size"}}}, "PUT") == 200, "restore the context choice");

        const uint64_t MiB = 1ull << 20;
        const auto move = [&](uint64_t & bytes, uint64_t next, const std::string & reason = "") {
            const int before = measure();
            {
                std::lock_guard<std::mutex> lk(sc.m);
                bytes = next;
            }
            expect_apply(before, reason);
            unload();
        };
        const auto set_temp = [&](double temp) {
            return post(cli, "/api/config", {{"values", {{"temp", temp}}}}, "PUT") == 200;
        };
        check(set_temp(0.0), "set greedy decoding on a model without a draft");
        serial = measure();
        check(set_temp(0.5), "switch sampling on when the model has no automatic draft");
        expect_apply(serial, "");
        unload();
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.draft_capable = true;
        }
        serial = measure();
        check(set_temp(0.9) && post(cli, "/api/config", {{"values", {{"n-predict", 80}, {"seed", 111}}}}, "PUT") == 200,
              "change sampler and request-only settings and pins without changing planning inputs");
        expect_apply(serial, "");
        {
            std::lock_guard<std::mutex> lk(sc.m);
            check(sc.opened_temp == 0.9f, "reused placement opens with the new sampler");
        }
        unload();
        check(set_temp(0), "restore greedy decoding for an automatic draft");
        serial = measure();
        check(set_temp(0.5), "make an automatic greedy draft ineligible");
        expect_apply(serial, "the settings changed since the measurement");
        unload();
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.draft_capable = false;
        }
        check(post(cli, "/api/config", {{"reset", {"temp", "n-predict", "seed"}}}, "PUT") == 200,
              "restore the request and sampler defaults");

        // The reported fluctuations on a busy host: neither a large fall that still fits,
        // nor even larger growth on the next Apply, changes the selected side.
        move(sc.host_free, 3 * 1024 * MiB);
        move(sc.host_free, 5 * 1024 * MiB);
        move(sc.lockable, 256 * MiB); // exactly enough
        move(sc.lockable, 256 * MiB - 1, "the measured plan no longer fits in the available locked host memory");
        move(sc.lockable, 2 * 1024 * MiB);
        serial = measure();
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.lockable_known = false;
        }
        expect_apply(serial, "the locked host memory needed by the plan could not be checked");
        unload();
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.lockable_known = true;
        }
        move(sc.holdable, 6 * 1024 * MiB);
        move(sc.holdable, 0);           // still fits on the reported budget alone
        move(sc.host_free, 1536 * MiB); // either the selected or the fallback side fits; not both together
        move(sc.host_free, 1536 * MiB - 1, "the measured plan no longer fits in the available host memory");
        move(sc.host_free, 4 * 1024 * MiB);
        move(sc.host_free, 0, "the available host memory could not be checked");
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.host_free = 4 * 1024 * MiB;
        }

        // Uneven device split: neither the sum nor an equal division describes these two cards.
        move(sc.device_free, 512 * MiB);
        move(sc.other_free, 1024 * MiB);
        move(sc.device_free, 512 * MiB - 1,
             "the measured plan no longer fits in the available memory of script-device");
        move(sc.device_free, 3 * 1024 * MiB);
        move(sc.other_free, 1024 * MiB - 1, "the measured plan no longer fits in the available memory of other-device");
        move(sc.other_free, 3 * 1024 * MiB);
        move(sc.device_free, 0, "the available memory of script-device could not be checked");
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.device_free = 3 * 1024 * MiB;
            sc.shared_device = true;
        }
        move(sc.host_free, 3 * 1024 * MiB); // not 2 GiB host + the same GPU's 768 MiB again
        move(sc.host_free, 2 * 1024 * MiB);
        move(sc.host_free, 2 * 1024 * MiB - 1, "the measured plan no longer fits in the available host memory");
        move(sc.host_free, 4 * 1024 * MiB);
        move(sc.device_free, 768 * MiB - 1,
             "the measured plan no longer fits in the available memory of script-device");
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.device_free = 2 * 1024 * MiB;
            sc.private_memory = 64 * MiB;
        }
        serial = measure();
        expect_apply(serial, "the private device memory could not be checked without measuring again");
        unload();
        {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.private_memory = 0;
            sc.shared_device = false;
        }
        serial = measure();
        expect_apply(serial, "");

        // A fresh measurement while resident is stale even after the resident model goes.
        serial = measure();
        unload();
        expect_apply(serial, "the plan was measured with a model loaded");
        unload();

        serial = measure();
        {
            std::ofstream f(fs::u8path(config_value(cli, "model")), std::ios::app);
            f << "changed";
        }
        expect_apply(serial, "the model or a companion file changed since the measurement");
        unload();

        // Changing model selection in the form cannot apply placement for the old model.
        serial = measure();
        const std::string chosen = config_value(cli, "model");
        const fs::path replacement = dir / "models" / "apply-other.gguf";
        {
            std::ofstream f(replacement);
            f << "another test model";
        }
        check(post(cli, "/api/config", {{"values", {{"model", replacement.u8string()}}}}, "PUT") == 200,
              "a different model is selected after measuring");
        expect_apply(serial, "the selected model changed since the measurement");
        const json selected_info = get_json(cli, "/api/info").value("model", json());
        check(selected_info.is_object() && selected_info.value("name", "") == "apply-other.gguf",
              "Apply opens the newly selected model, never the old plan's model");
        unload();
        check(post(cli, "/api/config", {{"values", {{"model", chosen}}}}, "PUT") == 200,
              "restore the original model selection");

        // Normal auto loads keep measuring once, not silently reusing the Apply cache.
        const int before = plans();
        check(request(port, "POST", "/api/session/load").status == 202 && wait_info(cli, ready) &&
                  plans() == before + 1,
              "a normal auto load still measures the machine");
        unload();
    }

    // A plan applied by hand, then loaded without auto planning: its values turn the device warm on, and
    // the experts it reads must still be that plan's.
    {
        check(post(cli, "/api/config", {{"values", json::object()}, {"auto_plan", false}}, "PUT") == 200 &&
                  get_json(cli, "/api/config").value("auto_plan", true) == false,
              "auto planning turned off");
        check(request(port, "GET", "/api/plan?measure=1").status == 200 &&
                  request(port, "POST", "/api/plan/apply").status == 200,
              "a plan measured and applied by hand");
        const auto forget_warm = [&] {
            std::lock_guard<std::mutex> lk(sc.m);
            sc.opened_warm = -2;
            sc.opened_warm_first = 0;
            sc.opened_warm_on = false;
        };
        forget_warm();
        const int loaded = request(port, "POST", "/api/session/load").status;
        check(
            loaded == 202 && wait_info(cli, ready) && sc.wait([&] { return sc.opened_warm != -2; }) &&
                [&] {
                    std::lock_guard<std::mutex> lk(sc.m);
                    return sc.opened_warm == 3 && sc.opened_warm_first == ((3u << 16) | 7u) && sc.opened_warm_on;
                }(),
            "a load on the applied plan opens the device warm with that plan's experts");

        // The applied plan stays this model's. Another model, with the warm pinned on, opens it with no
        // list: a plan's experts are indices into its own model's layers and never go to another's. With a
        // device cache as well, the session's warm would run with nothing to read, and the log says so.
        const fs::path second = dir / "models" / "second.gguf";
        {
            std::ofstream f(second, std::ios::binary);
            f << "not a real model, a second one";
        }
        check(post(cli, "/api/config", {{"values", {{"device-cache-warm", true}, {"device-cache-mb", 64}}}}, "PUT") ==
                  200,
              "the device warm pinned on, with a device cache");
        // The log, read for this load. The engine host's sink goes back to the plain stderr one after it: this
        // block is the last, and nothing after it reads the log.
        struct Logged {
            std::mutex m;
            std::vector<std::string> lines;
        } logged;
        set_log_sink(
            [](LogLevel, const char * message, void * user) {
                Logged & l = *static_cast<Logged *>(user);
                std::lock_guard<std::mutex> lk(l.m);
                l.lines.push_back(message);
            },
            &logged);
        forget_warm();
        check(
            post(cli, "/api/session/load", {{"model", second.u8string()}}) == 202 &&
                wait_info(cli,
                          [](const json & i) {
                              return ready(i) && i.value("model", json::object()).value("name", "") == "second.gguf";
                          }) &&
                sc.wait([&] { return sc.opened_warm != -2; }) &&
                [&] {
                    std::lock_guard<std::mutex> lk(sc.m);
                    return sc.opened_warm == -1 && sc.opened_warm_on;
                }(),
            "another model's load, its warm pinned on, opens with no list: the applied plan's stays with its model");
        set_log_sink(nullptr);
        {
            std::lock_guard<std::mutex> lk(logged.m);
            const auto warned = std::count_if(logged.lines.begin(), logged.lines.end(), [](const std::string & l) {
                return l.rfind("device-cache-warm is on, but no plan of this model lists the experts", 0) == 0;
            });
            check(warned == 1, "and the log says once that the warm has nothing to read");
        }
        post(cli, "/api/config",
             {{"values", json::object()},
              {"reset", json::array({"device-cache-warm", "device-cache-mb"})},
              {"auto_plan", true}},
             "PUT");
    }

    const bool listening = stop_future.wait_for(k_ceiling) == std::future_status::ready;
    check(listening, "the server is listening");
    if (!listening) {
        server.detach();
        return 1;
    }
    stop_future.get()();
    server.join();
    std::error_code ec;
    fs::remove_all(dir, ec);

    if (failures) {
        std::printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("\nall server app checks passed\n");
    return 0;
}
