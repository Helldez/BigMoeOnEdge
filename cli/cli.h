// bmoe-cli's parts, shared between its files: the flags (cli_args.cpp), the environment overrides
// (cli_env.cpp), the line protocol and the resident session (cli_session.cpp), perplexity
// (cli_ppl.cpp) and the --auto plan (cli_plan.cpp). main.cpp runs them in order and reports a run.
#pragma once

#include "bmoe/config.h"
#include "bmoe/decode_trace.h"
#include "bmoe/metrics.h"
#include "bmoe/model_records.h"
#include "bmoe/route_trace.h"
#include "bmoe/routing.h"
#include "bmoe/measured_knobs.h"
#include "bmoe/version.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace bmoe::cli {

// Everything the command line said: the run's configuration and the front-end's own flags
// (outputs, modes and sinks, none of which is part of a run's configuration).
struct CliOptions {
    RunConfig cfg;
    std::string csv_path;
    std::string route_trace_path;
    std::string ppl_path;
    int ppl_skip = 8;
    bool ppl_step = false;
    std::string ppl_list;                 // --ppl-list: one text path per line, scored in one session
    std::vector<std::string> ppl_choices; // --ppl-choices: strings whose first-token log-prob is reported
    std::string compute_trace_path;
    bool compute_trace_layers = false; // the compute trace's granularity: a property of the sink
    std::string io_trace_path;
    bool session_mode = false;
    bool progress = false; // the line protocol (docs/telemetry.md) instead of inline text

    bool describe_params = false;
    bool show_config = false;
    bool auto_plan = false;
    bool plan_explain = false;
    bool plan_only = false;
    bool probe_io = true;
    bool probe_mem = false; // off by default: it is the one probe that puts the machine under real pressure
    // Devices are probed in a child process each, so a driver that ends the process ends the child.
    // `probe_device` is that child's mode: probe the one device named, print its facts, exit.
    bool isolated_probes = true;
    std::string probe_device;
    std::string routing_dir; // --routing-dir: where this model's measurements are kept ("": nowhere)
    bool routing_dir_set = false;

    // Which parameters the user actually typed, by key. The env overrides consult this rather than
    // comparing against the default, so passing a flag its default value still wins.
    std::set<std::string> seen;
};

// ---- cli_args.cpp ----
// Parses the command line into `o`. An exit code when the process ends here (--help, --version, a
// bad flag), nothing when the run goes on.
std::optional<int> parse_args(int argc, char ** argv, CliOptions & o);
void print_usage(const char * argv0);

// ---- cli_env.cpp ----
// The environment overrides, each variable read once, by the parameter key it overrides.
struct EnvOverrides {
    std::set<std::string> defined; // set, an empty value included
    // Set and not empty, in the table's order: the caller speaking too, so they pin the plan the
    // way a typed flag does (even one whose value did not parse).
    std::vector<std::string> pinned;
};
EnvOverrides apply_env_overrides(CliOptions & o);

// ---- cli_session.cpp: the line protocol (docs/telemetry.md) ----
// An engine message as this front-end's user reads it: the settings it names, as the flags they type.
std::string flags_named(const std::string & engine_message);
std::string json_escape(const std::string & s);

// What BMOE_PROGRESS already delivered this generation, so each line carries only the new tail.
// One state per generation: reset it (fresh object) when a new one begins.
struct ProgressDelta {
    std::string reasoning;
    std::string text;
};
void emit_progress_line(const TokenMetrics & m, ProgressDelta & st);

// A parsed stdin command. cancel is handled inline by the reader thread (it calls
// Session::cancel directly), so only generate/decide/close travel through the queue.
struct SessionCmd {
    enum Kind { kGenerate, kDecide, kClose } kind;
    std::string prompt;
    int id = 0;
    int n_predict = 128;
    bool think = true;
    std::string reasoning_effort;
    bool effort_from_settings = false; // the line named none (GenerateRequest::effort_from_settings)
    int reasoning_budget = RunConfig::reasoning_budget_unlimited;
    bool clear_kv = true;
    // decide only (bmoe/decide.h)
    std::string prefix, suffix;
    std::vector<std::string> choices;
    bool reuse_prefix = true;
};
// One request line: its `cmd` (empty when the line is not a JSON object naming one) and, for
// generate and decide, the request, with what the line leaves out taken from `cfg`.
std::string parse_session_line(const std::string & line, const RunConfig & cfg, SessionCmd & out);

// ---- the model's own measurements, kept between runs (bmoe/model_records.h) ----
// What this run's model measured about itself here, kept where every front-end keeps it (the per-user
// data folder, frontend/user_dirs.h, unless --routing-dir names another, or none): the next --auto plan
// of the same file starts from it, whichever front-end makes that plan.
struct RunRecords {
    ModelRecords store;
    std::string model;
    std::string hardware; // this machine's hardware_fingerprint, once a plan probed it

    RunRecords(const std::string & dir, std::string model_path) : store(dir), model(std::move(model_path)) {}
    bool kept() { return !store.path_for(model).empty(); }
    bool load(RoutingTrace & out) { return store.load(model, out); }
    bool load_knobs(std::vector<MeasuredKnobs> & out) { return store.load_knobs(model, out); }
    void keep(const RoutingTrace & rec) { store.keep(model, rec); }
    // This machine's measurements, stamped with the machine and engine they answer for.
    void keep_knobs(MeasuredKnobs rec) {
        if (hardware.empty() || rec.empty()) return;
        rec.hardware = hardware;
        rec.engine = version();
        store.keep_knobs(model, rec);
    }
};

// The sinks a run writes besides its output; any may be null.
struct RunSinks {
    IMetricsSink * metrics = nullptr;
    IRouteTraceSink * route_trace = nullptr;
    IComputeTraceSink * compute_trace = nullptr;
    IIoTraceSink * io_trace = nullptr;
};

// Interactive session: keep the model loaded and the expert cache warm across prompts, reading
// one JSON request per line from stdin and emitting the BMOE_* line protocol on stdout. See
// docs/telemetry.md. Returns the process exit code.
int run_session_loop(const RunConfig & cfg, const RunSinks & sinks, RunRecords & routing);

// ---- cli_ppl.cpp ----
// Scores --ppl / --ppl-list. Returns the process exit code.
int run_ppl(const CliOptions & o, const RunSinks & sinks);

// ---- cli_plan.cpp ----
// What the plan predicted for this run, set against what the run measures.
struct PlanPrediction {
    double s_per_token = 0.0;
    double hit_pct = -1.0;
    bool hit_measured = false; // the credit came from the model's own hit curve
};
// Plans the run (--auto) and replaces o.cfg with the plan's. An exit code when the process ends
// here (--plan), nothing when the run goes on.
std::optional<int>
run_auto_plan(CliOptions & o, const EnvOverrides & env, RunRecords & routing, PlanPrediction & predicted);

} // namespace bmoe::cli
