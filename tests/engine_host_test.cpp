// The engine host's state machine (server/engine_host.h), driven with a scripted session in place
// of a model: what a load, a turn, a cancel and an unload do to one another across threads, and
// which failures close the session. No model, no llama.cpp graph — the session is a fake behind
// the host's one seam (server/hosted_session.h).
//
//   * a load runs in the background and ends ready, or in error with the opener's reason;
//   * a turn with nothing loaded is a 503 `no_model`; a turn sent while a load runs waits for it,
//     then runs on the new session or gets the 503 if the load failed;
//   * cancel() and unload() during a turn stop it: the turn answers cancelled, and unload leaves the
//     host empty with the session gone;
//   * the last full turn is the measured one; a cancelled turn is not, and a load clears it;
//   * a failed decode closes the session (500, state error), while a refused request (400) or
//     rolled-back invalid output (500) keeps it;
//   * decide() follows the same rule on `fatal`;
//   * the engine's diagnostics reach the bus as `log` events while a host lives;
//   * a context short of what a server's clients send is flagged in the ready state and warned of
//     in the log at load, and a context_full refusal is logged with the way to raise it;
//   * a load whose config will not open opens its fallback, and is told why only when that opens.
//   * a load's stop flag survives planning and loader admission: cancelled opens and fallbacks are
//     dropped without an error or acceptance side effects, and the next job gets a fresh flag.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "engine_host.h"
#include "bmoe/model_records.h"

#include "bmoe/log.h"
#include "bmoe/params.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace bmoe;
using namespace bmoe::server;
using namespace std::chrono_literals;

static int failures = 0;

static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    std::fflush(stdout); // a check that hangs the next one is still on record
    if (!ok) ++failures;
}

// A one-shot gate a test opens from its own thread.
struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool open = false;
    void release() {
        std::lock_guard<std::mutex> lk(m);
        open = true;
        cv.notify_all();
    }
    bool wait(std::chrono::milliseconds limit = 5s) {
        std::unique_lock<std::mutex> lk(m);
        return cv.wait_for(lk, limit, [&] { return open; });
    }
};

// What the fake sessions of one test share with it: how each turn ends, and what happened.
struct Script {
    // How generate() ends. Blocking turns signal `started` and run until cancel(); streaming ones
    // do the same while sending a token every millisecond, counted in `tokens`.
    enum class Turn { Ok, Block, HeldBeforeToken, Stream, Fail, ContextFull, InvalidOutput } turn = Turn::Ok;
    DecideResult decide_result;
    int n_ctx = 4096; // the session's context: short of what a server's clients send

    Gate started;
    Gate before_reset, allow_reset, cancel_called;
    bool hold_before_reset = false;
    Gate open_started;
    std::atomic<const std::atomic<bool> *> open_stop{nullptr};
    std::atomic<bool> open_timed_out{false};
    Gate before_first_cancel, allow_first_cancel;
    bool hold_first_cancel = false;
    std::atomic<bool> first_cancel_timed_out{false};
    std::atomic<int> opened{0};
    std::atomic<int> alive{0};
    std::atomic<int> turns{0};
    // The threads the engine's work ran on: opens and generations (engine_thread.h).
    std::mutex threads_m;
    std::vector<std::thread::id> engine_threads;
    void ran_here() {
        std::lock_guard<std::mutex> lk(threads_m);
        engine_threads.push_back(std::this_thread::get_id());
    }
    GenerateRequest last_request;
    std::atomic<int> tokens{0};
    std::atomic<int> cancels{0};

    // Each held turn ends only on its own cancel or an explicit release, not on a token callback.
    // Numbered gates allow a successor to wait on the same session without reusing an open gate.
    std::mutex held_m;
    std::condition_variable held_cv;
    int held_started = 0;
    int held_finished = 0;
    int held_released = 0;
    bool held_timed_out = false;
    bool wait_held(int count, bool finished = false, std::chrono::milliseconds limit = 5s) {
        std::unique_lock<std::mutex> lk(held_m);
        return held_cv.wait_for(lk, limit, [&] { return (finished ? held_finished : held_started) >= count; });
    }
    void release_held(int count) {
        std::lock_guard<std::mutex> lk(held_m);
        held_released = std::max(held_released, count);
        held_cv.notify_all();
    }
};

class FakeSession final : public HostedSession {
public:
    explicit FakeSession(Script & s) : s_(s) { ++s_.alive; }
    ~FakeSession() override { --s_.alive; }

    RunResult generate(const GenerateRequest & req,
                       const std::function<void(const TokenMetrics &)> & on_token) override {
        ++s_.turns;
        s_.ran_here();
        const auto stopped = [&] { return cancelled_.load() || (req.stop && req.stop->load()); };
        if (s_.hold_before_reset) {
            s_.before_reset.release();
            s_.allow_reset.wait();
        }
        cancelled_ = false; // as the session does: a cancel latches for the generation it lands in
        s_.last_request = req;
        RunResult r;
        switch (s_.turn) {
        case Script::Turn::Ok: {
            if (req.on_prefill) req.on_prefill(PrefillProgress{10, 4, 6, 0.01});
            TokenMetrics m;
            m.step = 1;
            m.steps = 1;
            if (on_token) on_token(m);
            r.ok = true;
            r.generated_text = "hi";
            r.summary.n_generated = 1;
            r.summary.s_per_token = 0.1;
            return r;
        }
        case Script::Turn::HeldBeforeToken: {
            std::unique_lock<std::mutex> lk(s_.held_m);
            const int held_turn = ++s_.held_started;
            s_.held_cv.notify_all();
            // The fake checks at bounded work steps, as real graph/encoder callbacks do.
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (!stopped() && s_.held_released < held_turn && std::chrono::steady_clock::now() < deadline)
                s_.held_cv.wait_for(lk, 1ms);
            const bool ended = stopped() || s_.held_released >= held_turn;
            s_.held_timed_out = s_.held_timed_out || !ended;
            r.ok = true;
            r.cancelled = stopped();
            lk.unlock();
            if (ended && !r.cancelled) {
                TokenMetrics m;
                m.step = 1;
                m.text = "hi";
                ++s_.tokens;
                if (on_token) on_token(m);
                r.generated_text = "hi";
                r.summary.n_generated = 1;
            }
            lk.lock();
            s_.held_finished = held_turn;
            s_.held_cv.notify_all();
            return r;
        }
        case Script::Turn::Block:
            // Partway through its prompt, as a long prefill is when a client asks where it stands.
            if (req.on_prefill) req.on_prefill(PrefillProgress{100, 30, 40, 0.5});
            s_.started.release();
            // As the abort callback does: a cancel ends the decode, and the turn answers cancelled.
            for (int i = 0; i < 5000 && !stopped(); ++i)
                std::this_thread::sleep_for(1ms);
            r.ok = true;
            r.cancelled = stopped();
            // A turn stopped mid-answer has tokens and a rate too: they must not count as measured.
            r.summary.n_generated = 3;
            r.summary.s_per_token = 0.5;
            return r;
        case Script::Turn::Stream:
            for (int i = 0; i < 5000 && !stopped(); ++i) {
                TokenMetrics m;
                m.step = i + 1;
                ++s_.tokens;
                if (on_token) on_token(m);
                if (i == 0) s_.started.release();
                std::this_thread::sleep_for(1ms);
            }
            r.ok = true;
            r.cancelled = stopped();
            return r;
        case Script::Turn::Fail:
            r.error = "decode failed during generation";
            r.error_kind = RunError::Failed;
            return r;
        case Script::Turn::ContextFull:
            r.error = "the conversation exceeds the session n_ctx";
            r.error_kind = RunError::ContextFull;
            return r;
        case Script::Turn::InvalidOutput:
            r.error = "JSON output constraint produced invalid JSON";
            r.error_kind = RunError::InvalidOutput;
            return r;
        }
        return r;
    }
    DecideResult decide(const DecideRequest &) override { return s_.decide_result; }
    void cancel() override {
        // A replacement load calls the old session before starting its loader. Hold only that
        // first call, outside held_m_, so an external second cancel can finish in the gap.
        if (++s_.cancels == 1 && s_.hold_first_cancel) {
            s_.before_first_cancel.release();
            if (!s_.allow_first_cancel.wait()) s_.first_cancel_timed_out = true;
        }
        std::lock_guard<std::mutex> lk(s_.held_m);
        cancelled_ = true;
        s_.cancel_called.release();
        s_.held_cv.notify_all();
    }

    const std::string & arch() const override { return arch_; }
    int n_ctx() const override { return s_.n_ctx; }
    int n_expert_used() const override { return 8; }
    ThinkControl think_control() const override { return ThinkControl::Template; }
    double load_seconds() const override { return 0.25; }
    // A record that grows two decoded tokens a turn and stops at four, as a session's bound does.
    RoutingTrace routing_record() const override {
        RoutingTrace t;
        t.decode_tokens = (uint32_t) std::min(4, 2 * s_.turns.load());
        if (t.decode_tokens) t.batches.push_back({0, true, {1, 2}});
        return t;
    }
    // The knob trial's verdicts: the thread count after the first turn, overlap after the second.
    MeasuredKnobs measured_knobs() const override {
        MeasuredKnobs k;
        if (s_.turns.load() >= 1) {
            k.threads = 6;
            k.threads_tried = {8, 6};
        }
        if (s_.turns.load() >= 2) k.overlap = 1;
        return k;
    }

private:
    Script & s_;
    std::atomic<bool> cancelled_{false};
    std::string arch_ = "fakemoe";
};

// An opener over `script`. A non-null `hold` keeps the load open until the test releases it; a
// non-empty `fail` makes the load fail with that reason.
static SessionOpener opener(Script & script, Gate * hold = nullptr, std::string fail = "") {
    return [&script, hold, fail](const SessionConfig & cfg, std::string & error) -> std::unique_ptr<HostedSession> {
        script.open_stop = cfg.stop;
        script.open_started.release();
        // Deliberately ignore cfg.stop: the host must discard even a successful cancelled open.
        if (hold && !hold->wait()) script.open_timed_out = true;
        ++script.opened;
        script.ran_here();
        if (!fail.empty()) {
            error = fail;
            return nullptr;
        }
        return std::make_unique<FakeSession>(script);
    };
}

static RunConfig config() {
    RunConfig c;
    c.model_path = "models/fake.gguf"; // never opened: the fake opener stands in for the load
    return c;
}

static std::string state(const EngineHost & h) {
    return h.info().value("state", "");
}

// Every test's bus and host live on the heap. libstdc++'s std::mutex destructor is trivial, so
// ThreadSanitizer never sees one end: a later test's mutex placed in a stack frame at the same address
// inherits an earlier one's lock-order edges, and two unrelated mutexes read as a deadlock cycle that
// cannot happen (the bus of one test and the generation lock of the next). Freed memory resets them.
// Wait until the host's state reads `want`, or give up.
static bool wait_state(const EngineHost & h, const std::string & want, std::chrono::milliseconds limit = 5s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (state(h) == want) return true;
        std::this_thread::sleep_for(2ms);
    }
    return state(h) == want;
}

// A stop flag has no notifier in C++17. Wait for its value, with a deadline only to fail a broken
// cancellation path; callers keep the opener/lifecycle gate held until this observation is made.
static bool wait_stopped(const std::atomic<bool> * stop) {
    if (!stop) return false;
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!stop->load() && std::chrono::steady_clock::now() < end)
        std::this_thread::yield();
    return stop->load();
}

// A failed synchronization must not hang in get() or an async future's destructor. All normal
// ordering comes from gates/promises; this deadline is only a deadlock watchdog.
template <class T> static T finish(std::future<T> & pending, const std::string & what) {
    if (pending.wait_for(5s) != std::future_status::ready) {
        check(false, what);
        std::exit(1);
    }
    return pending.get();
}

static ChatRequest turn() {
    ChatRequest r;
    ChatMessage m;
    m.role = "user";
    m.content = "hello";
    r.messages.push_back(m);
    r.n_predict = 4;
    return r;
}

static void load_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        check(state(host) == "empty" && !host.ready(), "a new host holds nothing");
        const ChatOutcome none = host.chat(turn(), nullptr);
        check(none.status == 503 && none.code == error_code::no_model, "a turn with nothing loaded is a 503 no_model");

        check(host.load(config(), config()).empty(), "a valid config starts a load");
        check(wait_state(host, "ready") && host.ready(), "the load ends ready");
        const json info = host.info();
        check(info["model"].value("arch", "") == "fakemoe" && info["model"].value("n_ctx", 0) == 4096 &&
                  info["model"].value("name", "") == "fake.gguf",
              "the ready state describes the session the opener made");
        check(host.model_name() == "fake.gguf" && script.opened == 1, "one load opened one session");
        check(host.reload_keys(config()).empty() && !host.reload_required(config()),
              "the config the session loaded with needs no reload");
        RunConfig changed = config();
        check(apply_flag(changed, "--threads", "3").matched && apply_flag(changed, "--n-predict", "7").matched,
              "the test edits one session row and one request row");
        check(host.reload_keys(changed) == std::vector<std::string>{"threads"} && host.reload_required(changed),
              "only a session row that differs from the loaded session needs a reload");

        RunConfig bad = config();
        bad.model_path.clear();
        check(!host.load(bad, bad).empty() && host.ready(),
              "a config that cannot start is refused, and changes nothing");

        check(host.load(config(), config()).empty() && wait_state(host, "ready"), "a second load replaces the first");
        check(script.opened == 2 && script.alive == 1, "the replaced session is gone before the new one runs");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        auto host_owner =
            std::make_unique<EngineHost>(bus, opener(script, nullptr, "failed to load model: models/fake.gguf"));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        check(wait_state(host, "error") && !host.ready(), "a failed load ends in error");
        check(host.info().value("error", "") == "failed to load model: models/fake.gguf",
              "the error is the opener's reason");
    }
}

static void loading_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        Gate hold;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script, &hold));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        check(wait_state(host, "loading") && host.loaded_or_loading() && !host.ready(), "a held load reads loading");
        check(host.load(config(), config()) == "a model is already loading", "a load while loading is refused");
        check(!host.begin_planning(), "a measurement while loading is refused");

        // The turn takes its place in line and waits out the load, which holds the generation lock.
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        check(pending.wait_for(50ms) == std::future_status::timeout, "a turn sent while loading waits for the load");
        hold.release();
        const ChatOutcome out = pending.get();
        check(out.status == 200 && out.result.generated_text == "hi", "then runs on the session the load made");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        Gate hold;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script, &hold, "not a MoE this engine streams"));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "loading");
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        check(pending.wait_for(50ms) == std::future_status::timeout, "a turn waits for a load that will fail");
        hold.release();
        const ChatOutcome out = pending.get();
        check(out.status == 503 && out.code == error_code::no_model, "and gets the 503 once it has");
    }
}

// The load watch (set_load_watch): told once at an admitted load's start and once at its end, a measurement
// and its load being one, and never of a measurement alone.
static void load_watch_tests() {
    // The end is told on the loader's thread, just before the state that follows is published: a test
    // waits for what it was told, not for the state.
    struct Told {
        std::mutex m;
        std::condition_variable cv;
        std::vector<std::string> said;
        void add(const std::string & s) {
            std::lock_guard<std::mutex> lk(m);
            said.push_back(s);
            cv.notify_all();
        }
        std::vector<std::string> get(size_t n = 0) {
            std::unique_lock<std::mutex> lk(m);
            cv.wait_for(lk, 5s, [&] { return said.size() >= n; });
            return said;
        }
    };
    const auto watch = [](EngineHost & host, Told & told) {
        host.set_load_watch([&told](const std::string & model) { told.add("began " + model); },
                            [&told](const EngineHost::LoadEnd & e) {
                                const char * o = e.outcome == EngineHost::LoadEnd::Outcome::ready    ? "ready"
                                                 : e.outcome == EngineHost::LoadEnd::Outcome::failed ? "failed"
                                                                                                     : "stopped";
                                told.add(std::string(o) + " " + e.model_path + (e.error.empty() ? "" : " !"));
                            });
    };
    const std::string m = config().model_path;
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        auto told_owner = std::make_unique<Told>();
        Told & told = *told_owner;
        watch(host, told);
        check(host.load(config(), config()).empty() && wait_state(host, "ready"), "load watch: a load opens");
        check(told.get(2) == std::vector<std::string>{"began " + m, "ready " + m}, "load watch: its start and its end");
        const EngineHost::LoadJob alone = host.begin_planning();
        host.end_planning(alone);
        check(told.get().size() == 2, "load watch: a measurement alone is no load");
        host.set_last_load(json{{"outcome", "failed"}});
        check(host.info()["last_load"].value("outcome", "") == "failed", "load watch: the notice is in the info");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script, nullptr, "no such tensor"));
        EngineHost & host = *host_owner;
        auto told_owner = std::make_unique<Told>();
        Told & told = *told_owner;
        watch(host, told);
        const EngineHost::LoadJob job = host.begin_planning(m);
        check(host.load(config(), config(), std::nullopt, job).empty(), "load watch: a planned load starts");
        host.end_planning(job);
        check(wait_state(host, "error"), "load watch: and fails");
        check(told.get(2) == std::vector<std::string>{"began " + m, "failed " + m + " !"},
              "load watch: a measurement and its load are told once, with why it failed");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        auto told_owner = std::make_unique<Told>();
        Told & told = *told_owner;
        watch(host, told);
        const EngineHost::LoadJob job = host.begin_planning(m);
        host.unload();
        host.end_planning(job);
        check(told.get(2) == std::vector<std::string>{"began " + m, "stopped " + m},
              "load watch: a load unloaded while it measures is told as stopped");
    }
}

// #746: cancellation belongs to one admitted load, including the gap before its loader starts.
static void load_cancel_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        Gate hold;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script, &hold));
        EngineHost & host = *host_owner;
        const EngineHost::LoadJob job = host.begin_planning();
        check(job && !job->load(), "load cancel: planning admits an unset job flag");
        check(host.load(config(), config(), std::nullopt, job).empty(), "load cancel: the planned load starts");
        host.end_planning(job);
        check(script.open_started.wait() && host.loading(), "load cancel: the opener is held inside the load");
        const std::atomic<bool> * stop = script.open_stop.load();
        check(stop && stop == job.get() && !stop->load(),
              "load cancel: SessionConfig borrows the planning job's unchanged flag");
        host.cancel();
        check(stop && stop->load() && job && job->load(), "load cancel: cancel raises the flag while open is held");
        hold.release();
        check(wait_state(host, "empty") && !host.ready() && !host.model_coming() && script.opened == 1 &&
                  script.alive == 0 && !script.open_timed_out,
              "load cancel: even a successful opener that ignores stop is dropped, not installed");
        check(host.load_error().empty() && host.info().value("error", "").empty() && host.info()["model"].is_null(),
              "load cancel: a stopped load leaves no error or model metadata");

        check(host.load(config(), config()).empty() && wait_state(host, "ready"),
              "load cancel: a genuine next standalone load succeeds");
        const std::atomic<bool> * next_stop = script.open_stop.load();
        check(next_stop && next_stop != job.get() && !next_stop->load() && job && job->load() && script.opened == 2 &&
                  script.alive == 1,
              "load cancel: the next load has a fresh unset flag without clearing the retired job");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        Gate hold;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script, &hold));
        EngineHost & host = *host_owner;
        check(host.load(config(), config()).empty(), "load unload: a standalone load starts");
        check(script.open_started.wait(), "load unload: the native opener has received its config");
        const std::atomic<bool> * stop = script.open_stop.load();
        check(stop && !stop->load(), "load unload: a standalone open also receives an unset stop pointer");
        auto unloading = std::async(std::launch::async, [&] { host.unload(); });
        check(wait_stopped(stop), "load unload: unload signals stop BEFORE the opener gate is released");
        hold.release();
        finish(unloading, "load unload: unload must finish after the opener is released");
        check(state(host) == "empty" && !host.model_coming() && script.opened == 1 && script.alive == 0 &&
                  !script.open_timed_out && host.load_error().empty() && host.info().value("error", "").empty() &&
                  host.info()["model"].is_null(),
              "load unload: the returned session is dropped and unload finishes empty without an error");
    }
    {
        // Do not hold host_info(): it runs under m_ and would block cancel itself. The old
        // session's first cancel instead holds load() after Loading is observable, before start_loader.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        script.hold_first_cancel = true;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        check(host.load(config(), config()).empty() && wait_state(host, "ready"),
              "loader admission cancel: the old session is ready");
        auto replacing = std::async(std::launch::async, [&] { return host.load(config(), config()); });
        check(script.before_first_cancel.wait() && host.loading(),
              "loader admission cancel: Loading is observable before the loader starts");
        auto cancelling = std::async(std::launch::async, [&] { host.cancel(); });
        const bool cancelled = cancelling.wait_for(5s) == std::future_status::ready;
        check(cancelled, "loader admission cancel: an external second cancel completes while the first is held");
        script.allow_first_cancel.release();
        finish(cancelling, "loader admission cancel: external cancel must finish after failure cleanup");
        check(finish(replacing, "loader admission cancel: the replacement must return").empty(),
              "loader admission cancel: the replacement load was admitted");
        check(wait_state(host, "empty") && !host.model_coming() && script.alive == 0 &&
                  !script.first_cancel_timed_out && host.load_error().empty() && host.info().value("error", "").empty(),
              "loader admission cancel: starting the loader cannot erase the completed cancel");
    }
    {
        // load() still owns life_m_ at this gate. unload() must signal before taking that lock,
        // not merely once it can join the loader, and must leave the planned job stopped.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        script.hold_first_cancel = true;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        check(host.load(config(), config()).empty() && wait_state(host, "ready"),
              "lifecycle unload: the old session is ready");
        const EngineHost::LoadJob job = host.begin_planning();
        auto replacing =
            std::async(std::launch::async, [&] { return host.load(config(), config(), std::nullopt, job); });
        check(script.before_first_cancel.wait() && host.loading(),
              "lifecycle unload: the replacement owns the lifecycle lock before starting its loader");
        auto unloading = std::async(std::launch::async, [&] { host.unload(); });
        check(wait_stopped(job.get()), "lifecycle unload: stop is raised BEFORE releasing load's lifecycle gate");
        script.allow_first_cancel.release();
        check(finish(replacing, "lifecycle unload: the replacement must return").empty(),
              "lifecycle unload: the planned replacement was admitted");
        finish(unloading, "lifecycle unload: unload must finish after lifecycle ownership is released");
        host.end_planning(job);
        check(job && job->load() && state(host) == "empty" && !host.model_coming() && script.alive == 0 &&
                  !script.first_cancel_timed_out && host.load_error().empty() && host.info().value("error", "").empty(),
              "lifecycle unload: the loader cannot revive the stopped job and unload ends empty");
    }
    {
        // An unload can signal the old job, then lose the race for life_m_ to a new load. Its
        // second signal, after taking that lock, must catch the newly admitted job as well.
        auto bus_owner = std::make_unique<EventBus>();
        Script old_script, new_script;
        old_script.hold_first_cancel = true;
        Gate hold;
        const SessionOpener old_open = opener(old_script), new_open = opener(new_script, &hold);
        std::atomic<int> attempts{0};
        SessionOpener open = [&](const SessionConfig & cfg, std::string & error) -> std::unique_ptr<HostedSession> {
            return attempts++ == 0 ? old_open(cfg, error) : new_open(cfg, error);
        };
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, open);
        EngineHost & host = *host_owner;
        check(host.load(config(), config()).empty() && wait_state(host, "ready"),
              "unload readmission: the old session is ready");
        auto unloading = std::async(std::launch::async, [&] { host.unload(); });
        check(old_script.before_first_cancel.wait(), "unload readmission: unload is held before lifecycle ownership");
        check(host.load(config(), config()).empty() && new_script.open_started.wait(),
              "unload readmission: a fresh load is admitted after unload's first signal");
        const std::atomic<bool> * stop = new_script.open_stop.load();
        check(stop && !stop->load(), "unload readmission: the first signal did not poison the new load's flag");
        old_script.allow_first_cancel.release();
        check(wait_stopped(stop), "unload readmission: the second signal stops the new open BEFORE gate release");
        hold.release();
        finish(unloading, "unload readmission: unload must finish after the new opener is released");
        check(state(host) == "empty" && !host.model_coming() && old_script.alive == 0 && new_script.alive == 0 &&
                  !old_script.first_cancel_timed_out && !new_script.open_timed_out && host.load_error().empty() &&
                  host.info().value("error", "").empty(),
              "unload readmission: unload catches the intervening load and finishes empty without an error");
    }
}

static void planning_job_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        std::atomic<int> accepted{0};
        check(!host.accept_plan(nullptr, [&] { ++accepted; }) && accepted == 0,
              "planning jobs: a null job cannot accept a result");
        const EngineHost::LoadJob job = host.begin_planning();
        check(job && !job->load() && state(host) == "planning" && !host.begin_planning(),
              "planning jobs: one measurement is admitted at a time");
        check(!host.load(config(), config()).empty() && script.opened == 0 && state(host) == "planning",
              "planning jobs: a standalone load cannot replace an active measurement");
        json accepted_info;
        auto accepting = std::async(std::launch::async, [&] {
            return host.accept_plan(job, [&] {
                accepted_info = host.info();
                ++accepted;
            });
        });
        check(finish(accepting, "planning jobs: acceptance must be able to read the host") && accepted == 1 &&
                  accepted_info.value("state", "") == "planning",
              "planning jobs: the current result is accepted, with its callback outside the host state lock");
        host.cancel();
        check(job && job->load() && !host.accept_plan(job, [&] { ++accepted; }) && accepted == 1,
              "planning jobs: cancel rejects later result side effects");
        check(!host.load(config(), config(), std::nullopt, job).empty() && script.opened == 0 &&
                  state(host) == "planning",
              "planning jobs: cancellation between acceptance and load rejects the handoff without opening");
        host.end_planning(job);
        check(state(host) == "empty" && !host.model_coming() && host.load_error().empty(),
              "planning jobs: ending the cancelled measurement leaves an empty, non-error host");
        check(host.load(config(), config()).empty() && wait_state(host, "ready"),
              "planning jobs: the next standalone load is admitted");
        const std::atomic<bool> * stop = script.open_stop.load();
        check(stop && stop != job.get() && !stop->load() && job && job->load() && script.opened == 1,
              "planning jobs: the standalone load uses a new flag and never clears the cancelled measurement");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        Gate hold;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script, &hold));
        EngineHost & host = *host_owner;
        const EngineHost::LoadJob retired = host.begin_planning();
        host.end_planning(retired);
        const EngineHost::LoadJob current = host.begin_planning();
        check(retired && current && retired != current && !retired->load() && !current->load(),
              "planning jobs: a new measurement makes an uncancelled predecessor obsolete");
        host.end_planning(retired);
        check(state(host) == "planning" && host.model_coming() && !host.begin_planning(),
              "planning jobs: ending an old job must not clear the new measurement");
        int accepted = 0;
        const EngineHost::LoadJob foreign = std::make_shared<std::atomic<bool>>(false);
        check(!host.accept_plan(retired, [&] { ++accepted; }) && !host.accept_plan(foreign, [&] { ++accepted; }) &&
                  accepted == 0,
              "planning jobs: obsolete and foreign unset flags cannot commit results");
        check(!host.load(config(), config(), std::nullopt, retired).empty() &&
                  !host.load(config(), config(), std::nullopt, foreign).empty() && script.opened == 0 &&
                  state(host) == "planning",
              "planning jobs: obsolete and foreign handoffs cannot displace the current job");
        check(host.accept_plan(current, [&] { ++accepted; }) && accepted == 1,
              "planning jobs: refusing old work leaves the current result acceptable");
        check(host.load(config(), config(), std::nullopt, current).empty(),
              "planning jobs: the current measurement hands its job to the load");
        host.end_planning(current);
        check(script.open_started.wait() && script.open_stop.load() == current.get() && current && !current->load(),
              "planning jobs: the loader receives exactly the admitted measurement's flag");
        hold.release();
        check(wait_state(host, "ready") && script.opened == 1 && script.alive == 1 && !script.open_timed_out,
              "planning jobs: the accepted current handoff finishes ready");
    }
}

static void request_tests() {
    auto bus_owner = std::make_unique<EventBus>();
    EventBus & bus = *bus_owner;
    Script script;
    auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
    EngineHost & host = *host_owner;
    host.load(config(), config());
    check(wait_state(host, "ready"), "the request-mapping session is ready");
    ChatRequest constrained = turn();
    constrained.think = false;
    constrained.json_schema = R"({"type":"object"})";
    check(host.chat(constrained, nullptr).status == 200 && script.last_request.json_schema == constrained.json_schema &&
              !script.last_request.think && !script.last_request.clear_kv && script.last_request.render_text &&
              script.last_request.messages.size() == 1 && script.last_request.messages.back().content == "hello" &&
              script.last_request.n_predict == 4,
          "a JSON object constraint reaches the session beside the existing request fields");
    check(host.chat(turn(), nullptr).status == 200 && script.last_request.json_schema.empty(),
          "a following ordinary request carries no constraint");
    check(host.chat(constrained, nullptr).status == 200 && script.last_request.json_schema == constrained.json_schema &&
              script.opened == 1,
          "JSON object output can be requested again without reloading the session");
    ChatRequest array = turn();
    array.json_schema = R"({"type":"array","items":{"type":"integer"}})";
    array.think = true;
    array.tools = {{"lookup", "Look up a value", R"({"type":"object"})"}};
    array.tool_choice = ToolChoice::Required;
    array.parallel_tool_calls = false;
    check(host.chat(array, nullptr).status == 200 && script.last_request.json_schema == array.json_schema &&
              script.last_request.think && script.last_request.tools.size() == 1 &&
              script.last_request.tools[0].name == "lookup" &&
              script.last_request.tool_choice == ToolChoice::Required &&
              script.last_request.parallel_tool_calls == false,
          "a non-object output schema reaches the session with thinking and tools unchanged");
    check(host.chat(turn(), nullptr).status == 200 && script.last_request.json_schema.empty() &&
              script.last_request.tools.empty() && script.last_request.tool_choice == ToolChoice::Auto &&
              !script.last_request.parallel_tool_calls.has_value(),
          "schema, tools and tool choice do not leak into the next ordinary request");
    ChatRequest completion;
    completion.raw = true;
    completion.prompt = "Once upon a time";
    check(host.chat(completion, nullptr).status == 200 && script.last_request.raw &&
              script.last_request.prompt == "Once upon a time" && script.last_request.messages.empty() &&
              !script.last_request.clear_kv,
          "a text completion reaches the session raw, reusing the context like a chat turn (#853)");
}

// /slots reads where the running turn stands, chunk by chunk, and keeps how the last one ended.
static void slot_tests() {
    auto bus_owner = std::make_unique<EventBus>();
    EventBus & bus = *bus_owner;
    Script script;
    auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
    EngineHost & host = *host_owner;
    check(host.slot_progress().id_task == -1, "slot: no turn before the first");
    host.load(config(), config());
    wait_state(host, "ready");
    script.turn = Script::Turn::Block;
    int streamed = 0;
    auto pending = std::async(std::launch::async, [&] {
        return host.chat(turn(), nullptr, nullptr, nullptr, [&](const PrefillProgress & p) { streamed = p.processed; });
    });
    check(script.started.wait(), "slot: the turn is in its prompt");
    const SlotProgress live = host.slot_progress();
    check(live.id_task == 0 && live.n_prompt == 100 && live.cached == 30 && live.processed == 40 && live.n_decoded == 0,
          "slot: the prompt's progress is read while it goes in");
    host.cancel();
    finish(pending, "slot: the blocked turn ends");
    check(streamed == 40, "slot: the caller's own progress callback still hears every chunk");
    script.turn = Script::Turn::Ok;
    check(host.chat(turn(), nullptr).status == 200, "slot: a second turn answers");
    const SlotProgress done = host.slot_progress();
    check(done.id_task == 1 && done.n_prompt == 10 && done.cached == 4 && done.processed == 6 && done.n_decoded == 1 &&
              done.n_predict == 1,
          "slot: a new turn starts its own counters and keeps them once it has ended");
}

static void cancel_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Block;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        check(script.started.wait(), "the turn is generating");
        check(host.generating(), "the host says so");
        host.cancel();
        const ChatOutcome out = pending.get();
        check(out.status == 200 && out.result.cancelled, "cancel() during a turn answers it cancelled");
        check(host.ready() && !host.generating() && script.alive == 1, "and keeps the session");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Block;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        script.started.wait();
        host.unload(); // cancels the turn, waits for it, then drops the session
        const ChatOutcome out = pending.get();
        check(out.status == 200 && out.result.cancelled, "unload() during a turn cancels it");
        check(state(host) == "empty" && !host.loaded_or_loading() && script.alive == 0,
              "and leaves the host empty, the session closed");
        const ChatOutcome after = host.chat(turn(), nullptr);
        check(after.status == 503, "the next turn finds no model");
    }
    {
        // A client that goes away mid-answer: its on_token says so, and the host stops its turn.
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Stream;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        int seen = 0;
        const ChatOutcome out = host.chat(turn(), [&](const TokenMetrics &) { return ++seen < 3; });
        check(out.status == 200 && out.result.cancelled && seen == 3,
              "a turn whose client is gone (on_token false) is cancelled");
        check(host.ready() && !host.generating(), "and the session stays for the next client");
    }
    {
        // Two clients: one answering, one waiting behind it. The waiting one leaves; the answering
        // one must not notice (#346: a failed keep-alive write used to cancel whatever ran).
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Stream;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        auto running = std::async(std::launch::async,
                                  [&] { return host.chat(turn(), [](const TokenMetrics &) { return true; }); });
        script.started.wait();
        std::atomic<bool> asked{false};
        const ChatOutcome left = host.chat(
            turn(), [](const TokenMetrics &) { return true; },
            [&] {
                asked = true;
                return false;
            });
        check(left.status == 499 && asked, "the waiting client that leaves gives up its place");
        const int before = script.tokens.load();
        std::this_thread::sleep_for(30ms);
        check(running.wait_for(0ms) == std::future_status::timeout && script.tokens.load() > before,
              "and the turn that was answering keeps answering");
        host.cancel();
        const ChatOutcome out = running.get();
        check(out.status == 200 && out.result.cancelled, "until its own cancel");
    }
}

// The request-scoped cancellation signal must reach a session before it emits any token, without
// affecting another request's turn. A held fake models image encoding/prefill, not a token stream.
static void request_cancel_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        script.turn = Script::Turn::HeldBeforeToken;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        check(wait_state(host, "ready"), "request cancel: the session is ready");
        std::atomic<bool> cancel_requested{false};
        std::atomic<int> callbacks{0};
        auto pending = std::async(std::launch::async, [&] {
            return host.chat(
                turn(),
                [&](const TokenMetrics &) {
                    ++callbacks;
                    return true;
                },
                nullptr, &cancel_requested);
        });
        check(script.wait_held(1) && callbacks == 0, "request cancel: generation is held before its first token");
        cancel_requested = true;
        const bool ended = pending.wait_for(2s) == std::future_status::ready;
        check(ended, "request cancel: the signal ends pre-token work without releasing the fake");
        if (!ended) host.cancel(); // failure cleanup, never evidence that the request signal worked
        const ChatOutcome out = pending.get();
        check(out.status == 200 && out.result.cancelled && out.result.summary.n_generated == 0 && callbacks == 0,
              "request cancel: the result is cancelled with no generated token or token callback");
        check(script.cancels == 0 && script.last_request.stop == &cancel_requested && !script.held_timed_out &&
                  host.ready() && !host.generating(),
              "request cancel: the caller flag reaches the session without a cancel call and stays ready");
        script.turn = Script::Turn::Ok;
        const ChatOutcome next = host.chat(turn(), nullptr);
        check(next.status == 200 && !next.result.cancelled && next.result.generated_text == "hi" && script.opened == 1,
              "request cancel: the same loaded session answers the next request normally");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        script.turn = Script::Turn::HeldBeforeToken;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        auto running = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        check(script.wait_held(1), "queued request cancel: the unrelated request is in pre-token work");
        Gate queued_probe;
        std::atomic<bool> queued_stop{true};
        auto queued = std::async(std::launch::async, [&] {
            return host.chat(
                turn(), nullptr,
                [&] {
                    queued_probe.release();
                    return false;
                },
                &queued_stop);
        });
        const bool left = queued.wait_for(2s) == std::future_status::ready;
        check(left && queued_probe.wait(0ms), "queued request cancel: the unwanted request leaves the queue");
        check(script.cancels == 0 && running.wait_for(0ms) == std::future_status::timeout,
              "queued request cancel: no cancellation reaches the unrelated session turn");
        script.release_held(1);
        const ChatOutcome active_out = running.get();
        const ChatOutcome queued_out = queued.get();
        check(queued_out.status == 499 && queued_out.code == error_code::client_gone && script.turns == 1,
              "queued request cancel: the abandoned request never generates");
        check(active_out.status == 200 && !active_out.result.cancelled && active_out.result.generated_text == "hi",
              "queued request cancel: the unrelated request completes normally when released");
    }
    {
        // Stop lands after host admission but before generate() resets its own cancel latch.
        // The caller owns the flag, so that reset must not erase the request.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        script.turn = Script::Turn::HeldBeforeToken;
        script.hold_before_reset = true;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        std::atomic<bool> requested{false};
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr, nullptr, &requested); });
        check(script.before_reset.wait(), "cancel/reset race: generate is held before its latch reset");
        requested = true;
        script.allow_reset.release();
        check(script.wait_held(1), "cancel/reset race: the generation resets its latch and enters pre-token work");
        const bool ended = pending.wait_for(2s) == std::future_status::ready;
        check(ended, "cancel/reset race: the caller flag survives the reset without a token callback");
        if (!ended) host.cancel();
        const ChatOutcome out = pending.get();
        check(out.status == 200 && out.result.cancelled && script.cancels == 0 &&
                  script.last_request.stop == &requested && script.tokens == 0 && !script.held_timed_out,
              "cancel/reset race: the request is cancelled before any token despite the intervening reset");
    }
    {
        // Admission can precede an outstanding model load. A stop in that gap must be checked
        // after taking the generation lock, before a newly loaded session starts the request.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        Gate loading;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script, &loading));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        check(wait_state(host, "loading"), "loading request cancel: the opener is held");
        std::atomic<bool> cancel_requested{false};
        Gate called;
        auto pending = std::async(std::launch::async, [&] {
            called.release();
            return host.chat(turn(), nullptr, nullptr, &cancel_requested);
        });
        called.wait();
        cancel_requested = true;
        loading.release();
        const ChatOutcome out = pending.get();
        check(out.status == 499 && out.code == error_code::client_gone && script.turns == 0 && script.cancels == 0,
              "loading request cancel: a stopped request never enters the newly loaded session");
        check(host.ready() && host.chat(turn(), nullptr).result.generated_text == "hi",
              "loading request cancel: the completed load is usable by the next request");
    }
    {
        // A caller's flag can outlive its turn, but the successor must never read it.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        script.turn = Script::Turn::HeldBeforeToken;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        std::atomic<bool> retired_stop{false};
        auto first = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr, nullptr, &retired_stop); });
        check(script.wait_held(1), "flag handoff: the first request owns pre-token work");
        script.release_held(1);
        check(first.get().status == 200, "flag handoff: the first turn finishes normally");
        auto second = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        check(script.wait_held(2), "flag handoff: the successor owns the same loaded session");
        retired_stop = true;
        check(second.wait_for(100ms) == std::future_status::timeout && script.cancels == 0 &&
                  script.last_request.stop == nullptr,
              "flag handoff: a retired caller's flag cannot cancel its successor");
        script.release_held(2);
        const ChatOutcome out = second.get();
        check(out.status == 200 && !out.result.cancelled && out.result.generated_text == "hi" && !script.held_timed_out,
              "flag handoff: the successor completes normally on its own release");
    }
}

// The plan screen shows the loaded model's last turn as "measured": a full turn records it, a
// cancelled one does not, and a load clears it even when a turn of the old model ends after.
static void measured_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        check(host.last_turn().is_null(), "a fresh load has no measured turn");
        host.chat(turn(), nullptr);
        check(host.last_turn().value("s_per_token", 0.0) == 0.1, "a full turn is the measured one");
    }
    {
        // The routing record goes to the sink after each turn that added to it, with the model's file.
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        std::vector<uint32_t> kept;
        std::string kept_path;
        host.set_routing_sink([&](const std::string & path, const RoutingTrace & rec) {
            kept.push_back(rec.decode_tokens);
            kept_path = path;
        });
        host.load(config(), config());
        wait_state(host, "ready");
        for (int i = 0; i < 3; ++i)
            host.chat(turn(), nullptr);
        check(kept == std::vector<uint32_t>{2, 4} && kept_path == config().model_path,
              "the routing record is handed on while it grows, and not once it stops");
    }
    {
        // The knob trial's verdicts go to their sink as each one comes in, and not again.
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        std::vector<int> verdicts;
        host.set_knobs_sink([&](const std::string & path, const MeasuredKnobs & k) {
            verdicts.push_back((k.threads > 0) + (k.overlap >= 0));
            check(path == config().model_path, "the knob verdicts name the model's file");
        });
        host.load(config(), config());
        wait_state(host, "ready");
        for (int i = 0; i < 4; ++i)
            host.chat(turn(), nullptr);
        check(verdicts == std::vector<int>{1, 2}, "a knob verdict is handed on when it comes in, once");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Block;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        script.started.wait();
        host.cancel();
        check(pending.get().result.cancelled && host.last_turn().is_null(), "a cancelled turn is no measurement");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Ok;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        host.chat(turn(), nullptr);
        script.turn = Script::Turn::Block;
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        script.started.wait();
        check(host.load(config(), config()).empty(), "a load during a turn starts");
        (void) pending.get();
        check(wait_state(host, "ready") && host.last_turn().is_null(),
              "the new model shows no figure measured on the old one");
    }
}

static void failure_tests() {
    check(std::string(run_error_name(RunError::InvalidOutput)) == "invalid_output" &&
              run_error_recoverable(RunError::InvalidOutput) && !run_error_recoverable(RunError::Failed),
          "invalid output has a stable recoverable code, distinct from a failed decode");
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::InvalidOutput;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        check(wait_state(host, "ready"), "the invalid-output session is ready");
        ChatRequest constrained = turn();
        constrained.think = false;
        constrained.json_schema = R"({"type":"object"})";
        const ChatOutcome out = host.chat(constrained, nullptr);
        check(out.status == 500 && out.code == "invalid_output" && !out.result.ok,
              "invalid generated JSON is a server error, not a successful or malformed request");
        check(host.ready() && state(host) == "ready" && script.alive == 1 && script.opened == 1,
              "a rolled-back invalid output keeps the loaded session ready");
        check(host.last_turn().is_null(), "invalid output is not recorded as a completed measurement");
        script.turn = Script::Turn::Ok;
        check(host.chat(turn(), nullptr).status == 200 && script.last_request.json_schema.empty(),
              "an ordinary request succeeds after invalid output");
        check(host.chat(constrained, nullptr).status == 200 &&
                  script.last_request.json_schema == constrained.json_schema && script.alive == 1 && script.opened == 1,
              "a constrained request also succeeds without reloading the session");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::ContextFull;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        const ChatOutcome out = host.chat(turn(), nullptr);
        check(out.status == 400 && out.code == "context_full", "a recoverable kind is a 400 with its code");
        check(host.ready() && script.alive == 1, "and keeps the session");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.turn = Script::Turn::Fail;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        const ChatOutcome out = host.chat(turn(), nullptr);
        check(out.status == 500 && out.code == "failed", "a failed decode is a 500");
        check(state(host) == "error" && script.alive == 0, "and closes the session");
        check(host.info().value("error", "").find("the session failed and was closed") == 0,
              "the error says the session was closed");
        check(host.chat(turn(), nullptr).status == 503, "the next turn finds no model");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        script.decide_result.error = "no choices";
        script.decide_result.error_kind = RunError::InvalidRequest;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        const DecideOutcome refused = host.decide(DecideRequest{});
        check(refused.status == 400 && refused.code == "invalid_request" && host.ready(),
              "a refused decision is a 400 and keeps the session");
        script.decide_result.fatal = true;
        script.decide_result.error_kind = RunError::Failed;
        const DecideOutcome failed = host.decide(DecideRequest{});
        check(failed.status == 500 && state(host) == "error" && script.alive == 0,
              "a fatal decision is a 500 and closes the session");
    }
}

static void log_tests() {
    auto bus_owner = std::make_unique<EventBus>();
    EventBus & bus = *bus_owner;
    Script script;
    auto q = bus.subscribe();
    {
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script)); // its life is the sink's
        log_printf(LogLevel::Warn, "prefill stays on the %s", "CPU");
        std::string frame;
        bool seen = false;
        while (EventBus::next(*q, frame, 100ms) && !frame.empty())
            if (frame.find("event: log\n") == 0)
                seen = frame.find("\"level\":\"warn\"") != std::string::npos &&
                       frame.find("\"message\":\"prefill stays on the CPU\"") != std::string::npos;
        check(seen, "an engine diagnostic reaches the bus as a log event");
    }
    log_printf(LogLevel::Info, "after the host");
    std::string frame;
    bool seen = false;
    while (EventBus::next(*q, frame, 50ms) && !frame.empty())
        seen = seen || frame.find("after the host") != std::string::npos;
    check(!seen, "a host gone hands the log back to stderr");
    bus.unsubscribe(q);
}

// The next `log` event on `q` whose message contains `needle`, or "".
static std::string log_with(EventBus::Queue & q, const std::string & needle) {
    std::string frame;
    while (EventBus::next(q, frame, 100ms) && !frame.empty())
        if (frame.find("event: log\n") == 0 && frame.find(needle) != std::string::npos) return frame;
    return "";
}

static void context_tests() {
    const std::string recommended = std::to_string(RunConfig::ctx_for_clients);
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        auto q = bus.subscribe();
        Script script; // a 4096-token session, a context set short of the default
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        wait_state(host, "ready");
        const json advice = host.info()["model"].value("ctx_advice", json::object());
        check(advice.value("recommended", 0) == RunConfig::ctx_for_clients && advice.value("short", false) &&
                  find_param(advice.value("param", "")) != nullptr,
              "a short context is flagged in the ready state, with the recommendation and the parameter");
        check(!advice.value("warn", true) && !advice.value("refused", true),
              "but a server only this device reaches does not ask a UI to warn before a refusal");
        const std::string warn = log_with(*q, "under the " + recommended);
        check(warn.find("\"level\":\"warn\"") != std::string::npos &&
                  warn.find(flag_spelling(advice.value("param", ""), recommended)) != std::string::npos,
              "and warned of at load, with the flag that raises it");

        script.turn = Script::Turn::ContextFull;
        check(host.chat(turn(), nullptr).code == "context_full", "a turn past the context is refused");
        const std::string refused = log_with(*q, "refused with context_full");
        check(refused.find("\"level\":\"warn\"") != std::string::npos &&
                  refused.find(flag_spelling(advice.value("param", ""))) != std::string::npos,
              "and the refusal is logged with the way to raise the context");
        const json after = host.info()["model"].value("ctx_advice", json::object());
        check(after.value("refused", false) && after.value("warn", false),
              "and a refusal asks a UI to warn, on a server only this device reaches too");
        bus.unsubscribe(q);
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        Script script;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.set_serves_network(true);
        host.load(config(), config());
        wait_state(host, "ready");
        const json advice = host.info()["model"].value("ctx_advice", json::object());
        check(advice.value("short", false) && advice.value("warn", false),
              "served on the network, a short context asks a UI to warn");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        EventBus & bus = *bus_owner;
        auto q = bus.subscribe();
        Script script;
        script.n_ctx = RunConfig::ctx_for_clients;
        auto host_owner = std::make_unique<EngineHost>(bus, opener(script));
        EngineHost & host = *host_owner;
        host.set_serves_network(true);
        host.load(config(), config());
        wait_state(host, "ready");
        const json advice = host.info()["model"].value("ctx_advice", json::object());
        check(advice.value("recommended", 0) == RunConfig::ctx_for_clients && !advice.value("short", true) &&
                  !advice.value("warn", true),
              "a context at the recommendation is not short, served on the network or not");
        check(log_with(*q, "under the ").empty(), "and draws no warning");
        bus.unsubscribe(q);
    }
}

// The server's store of routing records: by the model file's content, the longer record kept.
static void routing_store_tests() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() /
                          ("bmoe-routing-store-" +
                           std::to_string((long long) std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root, ec);
    auto write = [](const fs::path & p, char fill) {
        std::ofstream f(p, std::ios::binary);
        const std::string bytes(3u << 20, fill);
        f << bytes;
    };
    const fs::path model = root / "a.gguf", copy = root / "renamed.gguf", other = root / "b.gguf";
    write(model, 'a');
    fs::copy_file(model, copy, ec);
    write(other, 'b');
    auto record = [](uint32_t decoded) {
        RoutingTrace t;
        t.n_layer = 1;
        t.n_expert = 4;
        t.n_expert_used = 1;
        t.expert_bytes = {10};
        t.decode_tokens = decoded;
        t.batches.push_back({0, true, {3}});
        return t;
    };
    ModelRecords store((root / "routing").u8string());
    RoutingTrace got;
    check(!store.load(model.u8string(), got), "no record before one is kept");
    store.keep(model.u8string(), record(40));
    check(store.load(model.u8string(), got) && got.decode_tokens == 40, "a kept record reads back");
    store.keep(model.u8string(), record(10));
    check(store.load(model.u8string(), got) && got.decode_tokens == 40, "a shorter record does not replace it");
    store.keep(model.u8string(), record(64));
    check(store.load(model.u8string(), got) && got.decode_tokens == 64, "a longer one does");
    check(store.load(copy.u8string(), got) && got.decode_tokens == 64, "a copy of the file finds its record");
    check(!store.load(other.u8string(), got), "another model of the same size does not");

    // The knob verdicts beside it: one per machine and engine, a machine's newer verdict replacing its own.
    MeasuredKnobs k;
    k.hardware = "aaaaaaaaaaaaaaaa";
    k.engine = "1.0";
    k.threads = 6;
    k.threads_tried = {8, 6};
    std::vector<MeasuredKnobs> kk;
    check(!store.load_knobs(model.u8string(), kk), "no knob verdict before one is kept");
    store.keep_knobs(model.u8string(), k);
    MeasuredKnobs k2 = k;
    k2.hardware = "bbbbbbbbbbbbbbbb";
    k2.threads = 4;
    store.keep_knobs(model.u8string(), k2);
    k.overlap = 1;
    store.keep_knobs(model.u8string(), k);
    check(store.load_knobs(copy.u8string(), kk) && kk.size() == 2 && kk[0].overlap == 1 && kk[1].threads == 4,
          "knob verdicts: one per machine, by the file's content, the newer replacing a machine's own");
    MeasuredKnobs unstamped = k;
    unstamped.hardware.clear();
    store.keep_knobs(other.u8string(), unstamped);
    check(!store.load_knobs(other.u8string(), kk), "knob verdicts: one naming no machine is not kept");
    fs::remove_all(root, ec);
}

// A load whose config will not open opens its fallback (the plan's other side); a turn sent while a
// load in auto mode is still measuring waits for it rather than being refused.
static void fallback_tests() {
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        std::atomic<int> attempts{0};
        std::atomic<const std::atomic<bool> *> primary_stop{nullptr}, fallback_stop{nullptr};
        SessionOpener first_fails = [&](const SessionConfig & c,
                                        std::string & error) -> std::unique_ptr<HostedSession> {
            if (attempts++ == 0) {
                primary_stop = c.stop;
                error = "out of device memory";
                return nullptr;
            }
            ++script.opened;
            fallback_stop = c.stop;
            return std::make_unique<FakeSession>(script);
        };
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, first_fails);
        EngineHost & host = *host_owner;
        EngineHost::OpenFallback fb;
        fb.effective = config();
        fb.requested = config();
        fb.requested.n_threads = 3;
        std::string why;
        std::promise<json> taken_info;
        auto read_info = taken_info.get_future();
        fb.taken = [&](const std::string & e) {
            why = e;
            taken_info.set_value(host.info());
        };
        const std::string started = host.load(config(), config(), fb);
        const json during_acceptance = finish(read_info, "fallback: the taken callback must be able to read the host");
        check(started.empty() && wait_state(host, "ready"),
              "fallback: the first config fails, the load still ends ready");
        const std::atomic<bool> * stop = primary_stop.load();
        check(stop && stop == fallback_stop.load() && !stop->load() && during_acceptance.contains("state"),
              "fallback: both native opens receive the same live stop pointer, and taken can read host info");
        RunConfig three = config();
        three.n_threads = 3;
        check(why == "out of device memory" && attempts == 2 && host.reload_keys(three).empty(),
              "fallback: told why, and the session runs the fallback's settings");
    }
    {
        // Both fail: the first open's reason is the error, and the side is not blamed.
        auto bus_owner = std::make_unique<EventBus>();
        std::atomic<int> attempts{0};
        SessionOpener both_fail = [&](const SessionConfig &, std::string & error) -> std::unique_ptr<HostedSession> {
            error = attempts++ == 0 ? "first: out of device memory" : "second: no such file";
            return nullptr;
        };
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, both_fail);
        EngineHost & host = *host_owner;
        EngineHost::OpenFallback fb;
        fb.effective = config();
        fb.requested = config();
        bool told = false;
        fb.taken = [&](const std::string &) { told = true; };
        check(host.load(config(), config(), fb).empty() && wait_state(host, "error"), "fallback: both fail, an error");
        check(attempts == 2 && !told && host.info().value("error", "").find("first") != std::string::npos,
              "fallback: the first reason is reported, and the side is not blamed");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        const EngineHost::LoadJob job = host.begin_planning();
        check(host.model_coming() && !host.loaded_or_loading(), "planning: a model is coming");
        auto pending = std::async(std::launch::async, [&] { return host.chat(turn(), nullptr); });
        check(host.load(config(), config(), std::nullopt, job).empty(), "planning: then the load");
        host.end_planning(job);
        const ChatOutcome out = pending.get();
        check(out.status == 200 && out.result.generated_text == "hi", "planning: a turn sent while measuring waits");
    }
}

static void fallback_cancel_tests() {
    {
        // Cancellation of a held primary that later reports failure must not try the other side.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        Gate hold;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script, &hold, "primary open failed"));
        EngineHost & host = *host_owner;
        EngineHost::OpenFallback fb;
        fb.effective = config();
        fb.requested = config();
        fb.requested.n_threads = 3;
        std::atomic<int> taken{0}, stored_threads{config().n_threads};
        fb.taken = [&](const std::string &) {
            ++taken;
            stored_threads = fb.requested.n_threads;
        };
        check(host.load(config(), config(), fb).empty(), "fallback cancel: the held primary starts");
        check(script.open_started.wait(), "fallback cancel: the primary is held before reporting failure");
        const std::atomic<bool> * stop = script.open_stop.load();
        check(stop && !stop->load(), "fallback cancel: the primary receives an unset stop pointer");
        host.cancel();
        check(stop && stop->load(), "fallback cancel: the primary observes cancellation before it fails");
        hold.release();
        check(wait_state(host, "empty") && script.opened == 1 && script.alive == 0 && !script.open_timed_out,
              "fallback cancel: a cancelled failed primary suppresses the fallback open entirely");
        check(taken == 0 && stored_threads == config().n_threads && host.load_error().empty() &&
                  host.info().value("error", "").empty() && host.info()["model"].is_null(),
              "fallback cancel: no fallback side effects and no error survive the cancelled primary");
    }
    {
        // The primary fails normally, but cancellation lands while its fallback opens. Even if
        // that open ignores the flag and succeeds, its settings/records must never be accepted.
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        Gate hold;
        std::atomic<int> attempts{0};
        std::atomic<const std::atomic<bool> *> primary_stop{nullptr};
        const SessionOpener held_fallback = opener(script, &hold);
        SessionOpener first_fails = [&](const SessionConfig & cfg,
                                        std::string & error) -> std::unique_ptr<HostedSession> {
            if (attempts++ == 0) {
                primary_stop = cfg.stop;
                error = "primary device open failed";
                return nullptr;
            }
            return held_fallback(cfg, error);
        };
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, first_fails);
        EngineHost & host = *host_owner;
        EngineHost::OpenFallback fb;
        fb.effective = config();
        fb.requested = config();
        fb.requested.n_threads = 3;
        std::atomic<int> taken{0}, stored_threads{config().n_threads};
        fb.taken = [&](const std::string &) {
            ++taken;
            stored_threads = fb.requested.n_threads;
        };
        check(host.load(config(), config(), fb).empty(), "fallback cancel: a primary with a fallback starts");
        check(script.open_started.wait() && attempts == 2, "fallback cancel: the successful fallback is held open");
        const std::atomic<bool> * stop = script.open_stop.load();
        check(stop && stop == primary_stop.load() && !stop->load(),
              "fallback cancel: the fallback receives the primary's same unset stop pointer");
        host.cancel();
        check(stop && stop->load(), "fallback cancel: cancel reaches the fallback before it returns a session");
        hold.release();
        check(wait_state(host, "empty") && attempts == 2 && script.opened == 1 && script.alive == 0 &&
                  !script.open_timed_out,
              "fallback cancel: a successful but cancelled fallback session is discarded");
        check(taken == 0 && stored_threads == config().n_threads && host.load_error().empty() &&
                  host.info().value("error", "").empty() && host.info()["model"].is_null(),
              "fallback cancel: a cancelled successful fallback is not taken and changes no stored settings");
    }
}

// Every computation runs on one thread, whichever thread asked for it (engine_thread.h).
static void engine_thread_tests() {
    {
        EngineThread engine;
        check(engine.run([] { return 42; }) == 42, "engine thread: a job's result comes back");
        std::thread::id a, b;
        std::thread t1([&] { a = engine.run([] { return std::this_thread::get_id(); }); });
        std::thread t2([&] { b = engine.run([] { return std::this_thread::get_id(); }); });
        t1.join();
        t2.join();
        check(a == b && a != std::thread::id() && a != std::this_thread::get_id(),
              "engine thread: jobs from two callers run on the same thread, which is neither");
        check(engine.run([&] { return engine.run([] { return 7; }); }) == 7,
              "engine thread: a job that asks for another runs it at once instead of waiting on itself");
        bool thrown = false;
        try {
            engine.run([]() -> int { throw std::runtime_error("x"); });
        } catch (const std::runtime_error &) {
            thrown = true;
        }
        check(thrown, "engine thread: what a job throws reaches its caller");
        int n = 0;
        engine.run([&] { ++n; });
        check(n == 1, "engine thread: a job with no result runs");
    }
    {
        auto bus_owner = std::make_unique<EventBus>();
        Script script;
        auto host_owner = std::make_unique<EngineHost>(*bus_owner, opener(script));
        EngineHost & host = *host_owner;
        host.load(config(), config());
        check(wait_state(host, "ready"), "engine thread: the session is ready");
        std::thread other([&] { host.chat(turn(), nullptr); });
        other.join();
        host.chat(turn(), nullptr);
        const std::thread::id engine = host.on_engine([] { return std::this_thread::get_id(); });
        bool one = true;
        {
            std::lock_guard<std::mutex> lk(script.threads_m);
            for (const std::thread::id & id : script.engine_threads)
                one = one && id == engine;
            one = one && script.engine_threads.size() == 3;
        }
        check(one, "engine thread: the open and two turns from two threads all ran on the engine's thread");
    }
}

int main() {
    engine_thread_tests();
    routing_store_tests();
    fallback_tests();
    fallback_cancel_tests();
    load_tests();
    loading_tests();
    load_watch_tests();
    load_cancel_tests();
    planning_job_tests();
    request_tests();
    slot_tests();
    cancel_tests();
    request_cancel_tests();
    measured_tests();
    failure_tests();
    log_tests();
    context_tests();
    if (failures) {
        std::printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("\nall engine host checks passed\n");
    return 0;
}
