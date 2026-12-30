// A server whose compute backend lost its device, end to end over HTTP with the engine scripted
// (server_seams.h): the turn that lost it is answered with its error, then a server that is a process of
// its own ends with the code that has it started again, and one inside an app goes on serving.

#include "../server/hosted_session.h"
#include "../server/server.h"
#include "../server/server_seams.h"

#include <cpp-httplib/httplib.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace bmoe;
using namespace bmoe::server;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

constexpr auto k_ceiling = 60s; // a bound on a broken run, never waited for by a working one

int failures = 0;

void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// Loses its device in the first turn, as a backend that throws in the middle of a prompt does.
class LosingSession final : public HostedSession {
public:
    explicit LosingSession(std::atomic<bool> & lost) : lost_(lost) {}
    RunResult generate(const GenerateRequest &, const std::function<void(const TokenMetrics &)> &) override {
        lost_ = true;
        RunResult r;
        r.error_kind = RunError::Failed;
        r.error = "the compute backend failed: device gone";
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
    std::atomic<bool> & lost_;
    std::string arch_ = "fakemoe";
};

struct Served {
    std::atomic<bool> lost{false};
    ServerSeams seams;
    std::promise<int> port;
    std::promise<int> ended;
    std::vector<std::string> args;
    std::thread thread;
    int turn_status = 0;
    std::string turn_body;

    // Starts a server, waits for its model and sends the turn that loses the device.
    bool start(const fs::path & dir, Embedding emb) {
        std::error_code ec;
        fs::create_directories(dir / "models", ec);
        const std::string model = (dir / "models" / "fake.gguf").u8string();
        std::ofstream(fs::u8path(model), std::ios::binary) << "GGUF";
        seams.load_backends = false;
        seams.open_session = [this](const SessionConfig &, std::string &) -> std::unique_ptr<HostedSession> {
            return std::make_unique<LosingSession>(lost);
        };
        seams.backend_lost = [this] { return lost.load(); };
        seams.bound = [this](int p) { port.set_value(p); };
        emb.seams = &seams;
        args = {"bmoe-server",
                "--host",
                "127.0.0.1",
                "--port",
                "0",
                "--data-dir",
                dir.u8string(),
                "--models-dir",
                (dir / "models").u8string(),
                "--model",
                model,
                "--no-auto"};
        thread = std::thread([this, emb] {
            std::vector<char *> argv;
            for (std::string & a : args)
                argv.push_back(a.data());
            ended.set_value(run((int) argv.size(), argv.data(), emb));
        });
        auto bound = port.get_future();
        if (bound.wait_for(k_ceiling) != std::future_status::ready) return false;
        client = std::make_unique<httplib::Client>("127.0.0.1", bound.get());
        client->set_read_timeout(k_ceiling);
        const auto deadline = std::chrono::steady_clock::now() + k_ceiling;
        for (;;) {
            const auto r = client->Get("/api/info");
            if (r && r->status == 200 && r->body.find("\"ready\"") != std::string::npos) break;
            if (std::chrono::steady_clock::now() > deadline) return false;
            std::this_thread::sleep_for(20ms);
        }
        const auto r = client->Post("/v1/chat/completions", R"({"messages":[{"role":"user","content":"hi"}]})",
                                    "application/json");
        if (r) {
            turn_status = r->status;
            turn_body = r->body;
        }
        return true;
    }
    std::unique_ptr<httplib::Client> client;
};

} // namespace

int main() {
    std::random_device rd;
    const fs::path root = fs::temp_directory_path() / ("bmoe-backend-lost-" + std::to_string(rd()));

    // A process of its own: the turn is answered, then the server ends to be started again.
    {
        Served s;
        const bool up = s.start(root / "own", Embedding{});
        check(up, "own process: the server is up with its model");
        check(s.turn_status == 500 && s.turn_body.find("device gone") != std::string::npos,
              "own process: the turn that lost the device is answered with why");
        auto ended = s.ended.get_future();
        const bool done = up && ended.wait_for(k_ceiling) == std::future_status::ready;
        check(done && ended.get() == k_exit_backend_lost, "own process: then the server ends, to be started again");
        if (!done) std::_Exit(1); // the thread cannot be joined
        s.thread.join();
    }
    // Inside an app, which hands the way to stop it: it goes on serving, and says what happened.
    {
        Served s;
        std::promise<std::function<void()>> stop;
        std::atomic<bool> given{false};
        Embedding emb;
        emb.listening = [&](std::function<void()> f) {
            if (f && !given.exchange(true)) stop.set_value(f);
        };
        const bool up = s.start(root / "app", emb);
        check(up && s.turn_status == 500, "inside an app: the turn is answered");
        auto ended = s.ended.get_future();
        check(ended.wait_for(3s) == std::future_status::timeout, "inside an app: the server stays");
        const auto r = up ? s.client->Get("/api/info") : httplib::Result{};
        check(r && r->status == 200 && r->body.find("device gone") != std::string::npos,
              "inside an app: its state says why no model is loaded");
        stop.get_future().get()();
        s.thread.join();
        check(ended.get() == 0, "inside an app: stopped by the app, it ends as before");
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
