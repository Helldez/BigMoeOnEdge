#include "engine_host.h"
#include "param_keys.h"
#include "bmoe/probe.h"

#include "decide_protocol.h"

#include "bmoe/log.h"
#include "bmoe/params.h"
#include "bmoe/version.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <utility>

namespace bmoe::server {

namespace {

// How often a token event carries a fresh CPU temperature: a sensor read is a file read, and the
// temperature moves over seconds, not tokens.
constexpr std::chrono::milliseconds k_cpu_temp_interval{1500};

const char * state_name(int s) {
    static const char * names[] = {"empty", "loading", "ready", "error"};
    return names[s];
}

// Chat turns and decisions wait in the same line and hold the same lock: the context is one.
struct Admission {
    int status = 0;
    std::string error;
};

const char * level_name(LogLevel l) {
    return l == LogLevel::Error ? "error" : l == LogLevel::Warn ? "warn" : "info";
}

// A Session, as the host sees it.
class RealSession final : public HostedSession {
public:
    explicit RealSession(std::unique_ptr<Session> s) : s_(std::move(s)) {}
    RunResult generate(const GenerateRequest & req,
                       const std::function<void(const TokenMetrics &)> & on_token) override {
        return s_->generate(req, on_token, nullptr);
    }
    DecideResult decide(const DecideRequest & req) override { return s_->decide(req); }
    void cancel() override { s_->cancel(); }
    const std::string & arch() const override { return s_->arch(); }
    int n_ctx() const override { return s_->n_ctx(); }
    int n_expert_used() const override { return s_->n_expert_used(); }
    ThinkControl think_control() const override { return s_->think_control(); }
    double load_seconds() const override { return s_->load_seconds(); }
    bool vision() const override { return s_->vision(); }
    RoutingTrace routing_record() const override { return s_->routing_record(); }
    MeasuredKnobs measured_knobs() const override { return s_->measured_knobs(); }
    std::vector<int32_t> tokenize(const std::string & text, bool add_special, bool parse_special) const override {
        return s_->tokenize(text, add_special, parse_special);
    }
    std::string token_piece(int32_t token) const override { return s_->token_piece(token); }
    bool detokenize(const std::vector<int32_t> & tokens, std::string & text) const override {
        return s_->detokenize(tokens, text);
    }
    bool render_chat(const GenerateRequest & req, std::string & prompt, std::string & error) const override {
        return s_->render_chat(req, prompt, error);
    }

private:
    std::unique_ptr<Session> s_;
};

} // namespace

json context_advice(int n_ctx, bool serves_network, bool refused) {
    const bool short_of = n_ctx < RunConfig::ctx_for_clients;
    return json{{"recommended", RunConfig::ctx_for_clients},
                {"short", short_of},
                {"param", param_key::ctx_size},
                {"refused", refused},
                {"warn", short_of && (serves_network || refused)}};
}

// A client that hides the server's message (an agent showing "unknown error") leaves the person at
// the server with nothing to go on: the server's own log says what was refused and what fixes it.
static void log_context_full(int n_ctx) {
    log_printf(LogLevel::Warn,
               "a request did not fit the context of %d tokens and was refused with context_full: load the model "
               "with a larger context (%s) to serve it",
               n_ctx, flag_spelling(param_key::ctx_size).c_str());
}

std::string engine_message(const std::string & message) {
    return name_params(message, ParamNames::Labels);
}

// The other end of a full context: a request that fits is served, but its answer gets only the room
// the prompt left. A client that summarizes its history when the context fills (an agent compacting)
// then gets a cut or empty summary and may only say it failed, so the cut is said here.
// One line per answer in the log, whatever client asked for it: a server left running for days has
// no UI watching its event stream, and the question "how much did it read, how fast did it go" is
// otherwise unanswerable afterwards. The figures are the summary's (docs/telemetry.md names them).
static void log_answer(const RunSummary & sum, bool cancelled) {
    log_printf(LogLevel::Info,
               "answer%s: %d tokens at %.1f tok/s, prompt %d tokens prefilled in %.1f s (%.0f tok/s, %.0f MiB "
               "read), context %d tokens, experts %.0f MiB read%s",
               cancelled ? " (cancelled)" : "", sum.n_generated, sum.served_tokens_per_second(), sum.n_prompt,
               sum.prefill_seconds, sum.prefill_seconds > 0 ? sum.n_prompt / sum.prefill_seconds : 0.0,
               sum.prefill_read_mib, sum.n_past, sum.moe_read_mib,
               sum.cache_hit_pct >= 0 ? (", cache hit " + std::to_string((int) (sum.cache_hit_pct + 0.5)) + "%").c_str()
                                      : "");
}

static void log_context_cut(int n_ctx, int asked, int given) {
    if (asked <= 0) {
        log_printf(LogLevel::Warn,
                   "an answer stopped at %d tokens: the prompt left no more room in the context of %d tokens. A "
                   "client that summarizes a long conversation gets a cut summary; load the model with a larger "
                   "context (%s)",
                   given, n_ctx, flag_spelling(param_key::ctx_size).c_str());
        return;
    }
    log_printf(LogLevel::Warn,
               "an answer stopped at %d tokens of the %d asked: the prompt left no more room in the context "
               "of %d tokens. A client that summarizes a long conversation gets a cut summary; load the model "
               "with a larger context (%s)",
               given, asked, n_ctx, flag_spelling(param_key::ctx_size).c_str());
}

std::unique_ptr<HostedSession> open_real_session(const SessionConfig & cfg, std::string & error) {
    std::unique_ptr<Session> s = Session::open(cfg, error);
    if (!s) return nullptr;
    return std::make_unique<RealSession>(std::move(s));
}

// The bytes the default sink writes, so the server's stderr reads as it always has, the same line
// kept for GET /api/log, and on the bus for a UI. Runs under the log port's lock, on whichever engine thread logged.
void EngineHost::log_to_bus(LogLevel level, const char * message, void * self) {
    std::fprintf(stderr, "bmoe: %s\n", message);
    auto * host = static_cast<EngineHost *>(self);
    host->log_.push(std::string("bmoe: ") + message);
    host->bus_.publish("log", json{{"level", level_name(level)}, {"message", message}});
}

EngineHost::EngineHost(EventBus & bus, SessionOpener open) : bus_(bus), open_(std::move(open)) {
    set_log_sink(&EngineHost::log_to_bus, this);
}

EngineHost::~EngineHost() {
    set_log_sink(nullptr); // before anything goes: the sink reaches into bus_
    cancel();
    if (loader_.joinable()) loader_.join();
    std::lock_guard<std::mutex> g(gen_m_);
    std::lock_guard<std::mutex> lk(m_);
    session_.reset();
}

void EngineHost::set_host_info(std::function<json()> provider) {
    host_info_ = std::move(provider);
}

void EngineHost::set_cpu_temperature(std::function<double()> provider) {
    cpu_temp_ = std::move(provider);
}

EngineHost::LoadJob EngineHost::begin_planning(const std::string & load_of) {
    std::lock_guard<std::mutex> life(life_m_);
    LoadJob job;
    {
        std::lock_guard<std::mutex> operation(job_m_);
        std::lock_guard<std::mutex> lk(m_);
        // dt:srv.plan.admit
        if (planning_.load() || state_ == State::Loading) return nullptr;
        job_ = job = std::make_shared<std::atomic<bool>>(false);
        load_started_ = std::chrono::steady_clock::now();
        planning_ = true;
        if (!load_of.empty()) {
            watched_ = job;
            watched_model_ = load_of;
        }
    }
    if (!load_of.empty() && began_sink_) began_sink_(load_of);
    publish_state();
    return job;
}

void EngineHost::end_planning(const LoadJob & job) {
    LoadEnd told;
    bool tell = false;
    {
        std::lock_guard<std::mutex> operation(job_m_);
        // dt:srv.plan.end-current
        if (job != job_) return;
        // Under the lock a waiting turn reads it with (take_turn), so its wake-up is not lost.
        std::lock_guard<std::mutex> lk(m_);
        planning_ = false;
        // A measurement no load took over (a load clears the watch when it ends): it was stopped, or
        // its load refused to start and said so itself.
        // dt:srv.plan.end-watch
        if (state_ != State::Loading) tell = take_watch_locked(job, LoadEnd::Outcome::stopped, "", told);
    }
    if (tell) tell_ended(told);
    publish_state();
}

bool EngineHost::take_watch_locked(const LoadJob & job,
                                   LoadEnd::Outcome outcome,
                                   const std::string & error,
                                   LoadEnd & out) {
    if (!job || job != watched_) return false;
    out.outcome = outcome;
    out.model_path = watched_model_;
    out.error = error;
    watched_ = nullptr;
    watched_model_.clear();
    return true;
}

void EngineHost::tell_ended(const LoadEnd & e) const {
    if (ended_sink_) ended_sink_(e);
}

void EngineHost::set_last_load(json notice) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (last_load_ == notice) return;
        last_load_ = std::move(notice);
    }
    publish_state();
}

void EngineHost::forget_failure() {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != State::Error) return;
        state_ = State::Empty;
        error_.clear();
    }
    publish_state();
}

bool EngineHost::accept_plan(const LoadJob & job, const std::function<void()> & accept) {
    std::lock_guard<std::mutex> operation(job_m_);
    // dt:srv.plan.accept
    if (!job || job != job_ || job->load()) return false;
    accept();
    return true;
}

std::string EngineHost::load(const RunConfig & effective, const RunConfig & requested) {
    return load(effective, requested, std::nullopt);
}

std::string EngineHost::load(const RunConfig & effective,
                             const RunConfig & requested,
                             std::optional<OpenFallback> fallback,
                             LoadJob job) {
    const ValidationResult v = validate(effective);
    if (!v) {
        // A load its measurement admitted ends here: the watch is told why. One never admitted is
        // the caller's to report.
        const std::string why = engine_message(v.error);
        LoadEnd told;
        bool tell;
        {
            std::lock_guard<std::mutex> operation(job_m_);
            tell = take_watch_locked(job, LoadEnd::Outcome::failed, why, told);
        }
        if (tell) tell_ended(told);
        return why;
    }
    std::lock_guard<std::mutex> life(life_m_);
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ == State::Loading) return "a model is already loading";
    }
    if (loader_.joinable()) loader_.join(); // the previous load finished: its state was not Loading
    std::shared_ptr<HostedSession> previous;
    bool began = false;
    {
        std::lock_guard<std::mutex> operation(job_m_);
        std::lock_guard<std::mutex> lk(m_);
        // dt:srv.load.handoff
        if (job && (job != job_ || job->load())) return k_load_stopped;
        // dt:srv.load.admit
        if (!job) {
            if (planning_.load()) return "a plan is already being measured";
            job_ = job = std::make_shared<std::atomic<bool>>(false);
        }
        // A load with no measurement before it is admitted here; one that had one was told at its start.
        if (watched_ != job) {
            watched_ = job;
            watched_model_ = requested.model_path;
            began = true;
        }
        if (!planning_.load()) load_started_ = std::chrono::steady_clock::now(); // else the planning's clock runs on
        state_ = State::Loading;
        error_.clear();
        model_ = nullptr;
        requested_ = requested;
        last_turn_ = nullptr;
        previous = session_;
    }
    // Stop only the old turn: cancel() would also stop the new load. Its job was admitted before
    // Loading became observable and is never reset afterwards, including across a plan's handoff.
    // dt:srv.load.previous
    if (previous) previous->cancel();
    previous.reset();
    if (began && began_sink_) began_sink_(requested.model_path);
    publish_state();
    start_loader(effective, std::move(fallback), std::move(job));
    return "";
}

bool EngineHost::loading() const {
    std::lock_guard<std::mutex> lk(m_);
    return state_ == State::Loading;
}

void EngineHost::start_loader(const RunConfig & effective_in, std::optional<OpenFallback> fallback, LoadJob job) {
    loader_ = std::thread([this, effective_in, fallback, job] {
        RunConfig effective = effective_in;
        // Wait out any generation, then drop the old session BEFORE opening the new one: two large
        // models resident at once is exactly the memory this engine exists to avoid spending.
        std::lock_guard<std::mutex> g(gen_m_);
        {
            std::lock_guard<std::mutex> lk(m_);
            session_.reset();
            // Again here, under gen_m_: a turn still running when load() cleared it records its
            // figure on its way out, and that figure is the old model's.
            last_turn_ = nullptr;
        }
        // A backend that throws while a model opens (a device lost in the load's own decodes) would end
        // this thread uncaught, and with it the process: it is a failed open like any other (#775).
        // Each open borrows this load's stop flag, so cancel and unload reach it while it reads the file.
        const auto open_guarded = [&](const RunConfig & c, std::string & err) -> std::shared_ptr<HostedSession> {
            SessionConfig sc = session_config_from(c);
            sc.stop = job.get();
            // dt:srv.loader.open-current
            if (job->load()) return nullptr;
            try {
                return open_(sc, err);
            } catch (const std::exception & e) {
                err = std::string("the compute backend failed while the model opened: ") + e.what();
                return nullptr;
            }
        };
        std::string error;
        std::shared_ptr<HostedSession> s = engine_.run([&] { return open_guarded(effective, error); });
        bool used_fallback = false;
        // The plan's side would not open: the other side, which a plan may serve instead. Not for a
        // load an unload has cancelled. Only an open of the other side says the first failure was the
        // side's: where both fail, the first error is the one reported, and nothing is told.
        // dt:srv.loader.fallback
        if (!s && fallback && !job->load()) {
            std::string second;
            std::shared_ptr<HostedSession> other =
                engine_.run([&] { return open_guarded(fallback->effective, second); });
            if (other) {
                s = std::move(other);
                effective = fallback->effective;
                used_fallback = true;
            }
        }
        // A stopped load's session, freed once the locks are released: tearing a model down takes a
        // while, and a cancel or a state read must not wait behind it.
        std::shared_ptr<HostedSession> stopped;
        LoadEnd told;
        bool tell = false;
        {
            std::lock_guard<std::mutex> operation(job_m_);
            // A fallback's settings/records are committed only if this load is still wanted. The
            // callback may read the host, so m_ is not held; cancel uses job_m_ to order acceptance.
            // dt:srv.loader.accept-fallback
            if (!job->load() && used_fallback) {
                {
                    std::lock_guard<std::mutex> lk(m_);
                    requested_ = fallback->requested;
                }
                if (fallback->taken) fallback->taken(error);
            }
            // The watch is told before the state is set, with job_m_ held (a cancel cannot change the
            // outcome meanwhile): a client that reads the new state reads what the record of the last
            // load says of it with it, never the notice of the load before.
            const LoadEnd::Outcome outcome = job->load() ? LoadEnd::Outcome::stopped
                                             : !s        ? LoadEnd::Outcome::failed
                                                         : LoadEnd::Outcome::ready;
            const std::string failure = outcome != LoadEnd::Outcome::failed ? std::string()
                                        : error.empty()                     ? std::string("the model failed to load")
                                                                            : engine_message(error);
            tell = take_watch_locked(job, outcome, failure, told);
            if (tell) tell_ended(told);
            std::lock_guard<std::mutex> lk(m_);
            // dt:srv.loader.stopped
            if (outcome == LoadEnd::Outcome::stopped) {
                stopped = std::move(s);
                state_ = State::Empty;
                error_.clear();
                model_ = nullptr;
                log_printf(LogLevel::Info, "the load was stopped");
            } else if (outcome == LoadEnd::Outcome::failed) {
                state_ = State::Error;
                error_ = failure;
                model_ = nullptr;
                // Said in the log too: a server started with a model and nobody at the UI otherwise
                // shows only "no model is loaded" to the client that asks.
                log_printf(LogLevel::Error, "the model failed to load: %s", error_.c_str());
            } else {
                session_ = s;
                routing_kept_ = 0; // a new session records afresh
                knobs_kept_ = 0;   // and measures afresh
                state_ = State::Ready;
                model_ = json{{"path", effective.model_path},
                              {"name", std::filesystem::u8path(effective.model_path).filename().u8string()},
                              {"arch", s->arch()},
                              {"n_ctx", s->n_ctx()},
                              {"n_expert_used", s->n_expert_used()},
                              {"think_ctl", think_control_name(s->think_control())},
                              {"load_s", s->load_seconds()},
                              {"streaming", effective.moe.enabled},
                              // Whether a request may carry images, and the projector that reads
                              // them (its file name; "" without one).
                              {"vision", s->vision()},
                              {"projector", effective.mmproj.empty()
                                                ? ""
                                                : std::filesystem::u8path(effective.mmproj).filename().u8string()},
                              // The LoRA adapter its answers are changed by ("" without one).
                              {"lora", effective.lora.enabled()
                                           ? std::filesystem::u8path(effective.lora.file).filename().u8string()
                                           : ""},
                              // What a CPU figure is read against: the compute threads, and every
                              // thread busy in a decode, the read lanes included when they run
                              // beside compute. A UI reads these instead of the parameters.
                              {"compute_threads", effective.n_threads},
                              {"busy_threads",
                               effective.n_threads +
                                   (effective.moe.enabled && effective.moe.overlap ? effective.moe.io_threads : 0)},
                              {"ctx_advice", context_advice(s->n_ctx(), serves_network_.load())}};
            }
        }
        stopped.reset();
        // What came of the prefill device is known now, not after the first answer: kept at once, so a
        // load nobody asks anything of does not leave the record saying it never finished opening.
        if (s) keep_knobs(*s);
        publish_state();
        if (s && ready_sink_) ready_sink_();
        // Said at load, where a person starting the server reads it, and not first by a client that
        // shows the refusal as an unknown error after its first request.
        if (s && s->n_ctx() < RunConfig::ctx_for_clients) {
            const std::string raise = flag_spelling(param_key::ctx_size, std::to_string(RunConfig::ctx_for_clients));
            log_printf(LogLevel::Warn,
                       "the context is %d tokens, under the %d a coding agent's first request needs (its system "
                       "prompt and tools alone are ~10k): such a client is refused with context_full. Load with "
                       "%s to serve one; a larger context takes RAM from the expert cache",
                       s->n_ctx(), RunConfig::ctx_for_clients, raise.c_str());
        }
    });
}

void EngineHost::unload() {
    // Signal before waiting for lifecycle ownership too: load() may still be announcing itself.
    cancel();
    std::lock_guard<std::mutex> life(life_m_);
    // Catch a load admitted between the first signal and taking life_m_.
    cancel();
    if (loader_.joinable()) loader_.join();
    {
        std::lock_guard<std::mutex> g(gen_m_);
        std::lock_guard<std::mutex> lk(m_);
        session_.reset();
        state_ = State::Empty;
        planning_ = false;
        error_.clear();
        model_ = nullptr;
        last_turn_ = nullptr;
    }
    publish_state();
}

bool EngineHost::with_session(const std::function<void(const HostedSession &)> & f) const {
    // Held across `f`: every place that closes a session takes m_ to drop it, so it outlives the call.
    std::lock_guard<std::mutex> lk(m_);
    if (state_ != State::Ready || !session_) return false;
    f(*session_);
    return true;
}

std::string EngineHost::scrape_metrics() {
    ServeTotals t;
    {
        std::lock_guard<std::mutex> lk(m_);
        t = totals_;
        totals_.window_prompt_tokens = totals_.window_predicted_tokens = 0;
        totals_.window_prompt_seconds = totals_.window_predicted_seconds = 0.0;
    }
    return metrics_text(t, generating_ ? 1 : 0, (int) turns_.waiting());
}

SlotProgress EngineHost::slot_progress() const {
    std::lock_guard<std::mutex> lk(slot_m_);
    return slot_;
}

json EngineHost::last_turn() const {
    std::lock_guard<std::mutex> lk(m_);
    return last_turn_;
}

void EngineHost::cancel() {
    {
        std::lock_guard<std::mutex> operation(job_m_);
        // dt:srv.cancel.job
        if (job_) job_->store(true);
    }
    std::shared_ptr<HostedSession> s;
    {
        std::lock_guard<std::mutex> lk(m_);
        s = session_;
    }
    if (s) s->cancel();
}

bool EngineHost::ready() const {
    std::lock_guard<std::mutex> lk(m_);
    return state_ == State::Ready;
}

bool EngineHost::loaded_or_loading() const {
    std::lock_guard<std::mutex> lk(m_);
    return state_ == State::Ready || state_ == State::Loading;
}

std::string EngineHost::model_name() const {
    std::lock_guard<std::mutex> lk(m_);
    if (model_.is_object()) return model_.value("name", "");
    // Loading: the file being loaded, which a request that waits for the load is answered by.
    if (state_ == State::Loading && !requested_.model_path.empty())
        return std::filesystem::u8path(requested_.model_path).filename().u8string();
    return "";
}

std::string EngineHost::load_error() const {
    std::lock_guard<std::mutex> lk(m_);
    return state_ == State::Error ? error_ : std::string();
}

bool EngineHost::model_coming() const {
    std::lock_guard<std::mutex> lk(m_);
    return state_ == State::Ready || state_ == State::Loading || planning_.load();
}

bool EngineHost::busy() const {
    std::lock_guard<std::mutex> lk(m_);
    return state_ == State::Loading || planning_.load();
}

bool EngineHost::vision() const {
    std::lock_guard<std::mutex> lk(m_);
    return model_.is_object() && model_.value("vision", false);
}

std::string EngineHost::model_path() const {
    std::lock_guard<std::mutex> lk(m_);
    return model_.is_object() ? model_.value("path", "") : "";
}

std::vector<std::string> EngineHost::reload_keys(const RunConfig & current) const {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<std::string> keys;
    if (state_ != State::Ready) return keys;
    for (const ParamDesc & d : params())
        if (d.scope == ParamScope::Session && d.get(requested_) != d.get(current)) keys.push_back(d.key);
    return keys;
}

json EngineHost::info() const {
    const bool overlap = expert_ready_hook_available();
    std::lock_guard<std::mutex> lk(m_);
    const bool planning = planning_.load();
    json j{{"version", version()},
           {"overlap_available", overlap},
           {"planner_available", planner_available_.load()},
           {"host", host_info_ ? host_info_() : json::object()},
           {"state", planning && state_ == State::Empty ? "planning" : state_name((int) state_)},
           {"error", error_},
           {"model", model_},
           {"generating", generating_.load()},
           // What came of the last load that did not open the model, until the next load or a dismissal.
           {"last_load", last_load_}};
    // Seconds since the load under way began, planning included: a UI counts on from the value
    // it received and the moment it received it, so its own clock and the server's never meet.
    if (planning || state_ == State::Loading)
        j["load_elapsed_s"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - load_started_).count();
    return j;
}

void EngineHost::note_context_full(int n_ctx) {
    log_context_full(n_ctx);
    std::lock_guard<std::mutex> lk(m_);
    if (model_.is_object()) model_["ctx_advice"] = context_advice(n_ctx, serves_network_.load(), true);
}

void EngineHost::publish_state() const {
    state_cv_.notify_all();
    bus_.publish("state", info());
}

std::unique_lock<std::mutex> EngineHost::take_turn() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(m_);
            // A load in auto mode measures first: a turn waits through that as through the load.
            state_cv_.wait(lk, [&] { return state_ != State::Loading && !planning_.load(); });
        }
        std::unique_lock<std::mutex> g(gen_m_);
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != State::Loading && !planning_.load()) return g;
    }
}

ChatOutcome EngineHost::chat(const ChatRequest & req,
                             const std::function<bool(const TokenMetrics &)> & on_token,
                             const std::function<bool()> & still_wanted,
                             const std::atomic<bool> * stop,
                             const std::function<void(const PrefillProgress &)> & on_prefill) {
    ChatOutcome out;
    switch (turns_.enter(still_wanted)) {
    case TurnQueue::Admit::Granted:
        break;
    case TurnQueue::Admit::Full:
        out.status = 429;
        out.code = error_code::busy;
        out.error = "busy: too many requests are already waiting for the model";
        return out;
    case TurnQueue::Admit::Abandoned:
        out.status = 499; // never sent: the client that would read it is gone
        out.code = error_code::client_gone;
        out.error = "the client stopped waiting";
        return out;
    }
    struct Leave {
        TurnQueue & q;
        ~Leave() { q.leave(); }
    } leave{turns_};
    std::unique_lock<std::mutex> g = take_turn();
    // A turn may have been stopped after admission while a load held the context. Do not start
    // it on the new session. Queue callbacks may write, so only the atomic is read here.
    if (stop && stop->load(std::memory_order_relaxed)) {
        out.status = 499;
        out.code = error_code::client_gone;
        out.error = "the client stopped waiting";
        return out;
    }

    std::shared_ptr<HostedSession> s;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ == State::Ready) s = session_;
    }
    if (!s) {
        out.status = 503;
        out.code = error_code::no_model;
        out.error = "no model is loaded";
        return out;
    }

    // A reload (including autoload) may have finished while the request waited for this session.
    // Only the built-in plain chat has a window to select; protocol clients send their own history.
    out.n_ctx = s->n_ctx();
    GenerateRequest gr;
    gr.messages = req.local_history ? req.local_history(out.n_ctx) : req.messages;
    gr.trim_chat_history = static_cast<bool>(req.local_history);
    gr.tools = req.tools;
    gr.tool_choice = req.tool_choice;
    gr.parallel_tool_calls = req.parallel_tool_calls;
    gr.clear_kv = false;
    // A text completion is no conversation, but the context's tokens are reused all the same: a
    // prompt sent again (a regenerate) or extended prefills only what changed, as llama-server's
    // cache_prompt does, and a chat turn after it diffs against what the completion left.
    if (req.raw) {
        gr.raw = true;
        gr.prompt = req.prompt;
    }
    gr.n_predict = req.n_predict;
    gr.think = req.think;
    gr.reasoning_effort = req.reasoning_effort;
    gr.effort_from_settings = req.effort_from_settings;
    gr.reasoning_budget = req.reasoning_budget;
    gr.json_schema = req.json_schema;
    gr.render_text = true;
    gr.stop = stop;
    // /slots follows the prompt chunk by chunk, whoever asked for the turn and whether or not its
    // client streams the progress itself.
    {
        std::lock_guard<std::mutex> lk(slot_m_);
        slot_ = SlotProgress{slot_.id_task + 1};
    }
    gr.on_prefill = [this, &on_prefill](const PrefillProgress & p) {
        {
            std::lock_guard<std::mutex> lk(slot_m_);
            slot_.n_prompt = p.total;
            slot_.cached = p.cached;
            slot_.processed = p.processed;
        }
        if (on_prefill) on_prefill(p);
    };
    gr.sampling = req.sampling;
    gr.stop_text = req.stop_text;
    gr.grammar = req.grammar;
    gr.n_probs = req.logprobs ? std::max(1, req.top_logprobs) : 0;

    generating_ = true;
    publish_state();
    // The session is this turn's for as long as generate() runs, so a cancel from inside the
    // callback stops this turn and cannot reach another client's.
    bool client_gone = false;
    // A sensor read is a few files, but a token can take milliseconds: read at most once a second
    // and a half, the last reading riding on the tokens between.
    double temp_c = -1.0;
    std::chrono::steady_clock::time_point temp_at{};
    RunResult r = engine_.run([&] {
        return s->generate(gr, [&](const TokenMetrics & tm) {
            {
                std::lock_guard<std::mutex> lk(slot_m_);
                slot_.n_decoded = tm.step;
                slot_.n_predict = tm.steps;
            }
            json ev = token_json(tm);
            if (cpu_temp_) {
                const auto now = std::chrono::steady_clock::now();
                if (temp_at == std::chrono::steady_clock::time_point{} || now - temp_at > k_cpu_temp_interval) {
                    temp_at = now;
                    temp_c = cpu_temp_();
                }
                if (temp_c > 0) ev["cpu_temp_c"] = temp_c;
            }
            bus_.publish("token", ev);
            if (on_token && !client_gone && !on_token(tm)) {
                client_gone = true;
                s->cancel();
            }
        });
    });
    generating_ = false;

    if (!r) {
        out.error = engine_message(r.error);
        out.code = run_error_name(r.error_kind);
        if (r.error_kind == RunError::ContextFull) note_context_full(s->n_ctx());
        // dt:srv.chat.error
        if (run_error_recoverable(r.error_kind)) {
            // Bad generated output is a server error, but its rolled-back turn leaves the
            // loaded model usable. A client should not have to reload it to retry a request.
            out.status = r.error_kind == RunError::InvalidOutput ? 500 : 400;
        } else {
            // A failed decode leaves the context in an unknown state: the session is not reused. What it
            // measured is kept first, a device's failure among it (MeasuredKnobs::device_failed_width).
            out.status = 500;
            keep_knobs(*s);
            std::lock_guard<std::mutex> lk(m_);
            session_.reset();
            state_ = State::Error;
            error_ = "the session failed and was closed: " + engine_message(r.error);
            model_ = nullptr;
        }
        publish_state();
        return out;
    }

    out.n_predict = gr.n_predict;
    out.result = std::move(r);
    const RunSummary & sum = out.result.summary;
    const bool context_set_budget = gr.n_predict <= 0 || sum.n_predict < gr.n_predict;
    if (!out.result.cancelled && sum.n_predict > 0 && context_set_budget && sum.n_generated >= sum.n_predict)
        log_context_cut(s->n_ctx(), gr.n_predict, sum.n_predict);
    // A cancelled turn is no measurement: it stopped at a moment the person chose, often mid-load.
    {
        std::lock_guard<std::mutex> lk(m_);
        totals_.add(sum);
    }
    if (!out.result.cancelled && sum.n_generated > 0 && sum.s_per_token > 0) {
        std::lock_guard<std::mutex> lk(m_);
        // The decode's own hit rate, the figure the plan credits; the session-cumulative one also
        // counts every prompt and earlier turn.
        const double hit = sum.cache_hit_decode_pct >= 0.0 ? sum.cache_hit_decode_pct : sum.cache_hit_pct;
        last_turn_ =
            json{{"s_per_token", sum.served_s_per_token()}, {"cache_hit_pct", hit}, {"tokens", sum.n_generated}};
    }
    log_answer(sum, out.result.cancelled);
    bus_.publish("done", summary_json(out.result.summary, out.result.cancelled));
    publish_state();
    keep_routing(*s);
    keep_knobs(*s);
    return out;
}

// The record grows over a session's first turns and then stops: handed on each time it grew, still
// inside the turn's lock, so the session is not read while another turn runs on it.
// The knob trial's verdicts come in one knob at a time during the first answers: each is handed on
// as it arrives, so a session ended any way at all has kept what it measured.
void EngineHost::keep_knobs(const HostedSession & s) {
    if (!knobs_sink_) return;
    const MeasuredKnobs mk = s.measured_knobs();
    const int verdicts = mk.verdicts();
    if (verdicts <= knobs_kept_) return;
    knobs_kept_ = verdicts;
    knobs_sink_(model_path(), mk);
}

void EngineHost::keep_routing(const HostedSession & s) {
    if (!routing_sink_) return;
    RoutingTrace rec = s.routing_record();
    if (rec.decode_tokens <= routing_kept_) return;
    routing_kept_ = rec.decode_tokens;
    routing_sink_(model_path(), rec);
}

DecideOutcome EngineHost::decide(const DecideRequest & req, const std::function<bool()> & still_wanted) {
    DecideOutcome out;
    switch (turns_.enter(still_wanted)) {
    case TurnQueue::Admit::Granted:
        break;
    case TurnQueue::Admit::Full:
        out.status = 429;
        out.code = error_code::busy;
        out.error = "busy: too many requests are already waiting for the model";
        return out;
    case TurnQueue::Admit::Abandoned:
        out.status = 499;
        out.code = error_code::client_gone;
        out.error = "the client stopped waiting";
        return out;
    }
    struct Leave {
        TurnQueue & q;
        ~Leave() { q.leave(); }
    } leave{turns_};
    std::unique_lock<std::mutex> g = take_turn();

    std::shared_ptr<HostedSession> s;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ == State::Ready) s = session_;
    }
    if (!s) {
        out.status = 503;
        out.code = error_code::no_model;
        out.error = "no model is loaded";
        return out;
    }

    generating_ = true;
    publish_state();
    // A backend that throws in the middle of a graph (a device lost) fails the call like a decode that
    // returned an error, rather than leaving this host counting a turn that will never end (#775).
    DecideResult r = engine_.run([&] {
        try {
            return s->decide(req);
        } catch (const std::exception & e) {
            DecideResult failed;
            failed.fatal = true;
            failed.error_kind = RunError::Failed;
            failed.error = std::string("the compute backend failed: ") + e.what();
            log_printf(LogLevel::Error, "%s", failed.error.c_str());
            return failed;
        }
    });
    generating_ = false;

    if (!r.ok && !r.cancelled) {
        out.error = engine_message(r.error);
        out.code = run_error_name(r.error_kind);
        if (r.error_kind == RunError::ContextFull) note_context_full(s->n_ctx());
        if (!r.fatal) {
            out.status = 400;
        } else {
            out.status = 500;
            std::lock_guard<std::mutex> lk(m_);
            session_.reset();
            state_ = State::Error;
            error_ = "the session failed and was closed: " + engine_message(r.error);
            model_ = nullptr;
        }
        publish_state();
        return out;
    }
    out.result = std::move(r);
    bus_.publish("decide", decide_json(out.result));
    publish_state();
    return out;
}

} // namespace bmoe::server
