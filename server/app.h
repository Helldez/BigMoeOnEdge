// The server's state behind its routes, and its composition root's product: one App holds the
// engine (one EngineHost), the configuration (SettingsStore), the model files (ModelLibrary), the
// event stream (EventBus), the plans and the agent. server_run.cpp makes it; the route files
// (routes.h) read and change it; app_load.cpp holds how a model is planned and loaded.
#pragma once

#include "agent.h"
#include "agent_routes.h"
#include "agent_store.h"
#include "connect.h"
#include "device_pictures.h"
#include "engine_host.h"
#include "event_bus.h"
#include "http_fetch.h"
#include "load_notice.h"
#include "mcp.h"
#include "metrics_records.h"
#include "model_discover.h"
#include "model_inspect.h"
#include "model_library.h"
#include "openai_chat.h"
#include "planner_adapter.h"
#include "run_log.h"
#include "server.h"
#include "server_options.h"
#include "settings_store.h"
#include "update_service.h"

#include "bmoe/model_records.h"

#include <cpp-httplib/httplib.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace bmoe::server {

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
    // The machine facts of the last plan this server measured, kept when a run loaded again from the
    // runs' file (a plan with no basis, plan_record) takes the plan's place: the model list still
    // prices from this machine (model_estimate). Under plan_m.
    std::shared_ptr<const PlanBasis> machine_basis;
    // The plan whose values the settings' plan layer holds (SettingsStore::apply_plan), whichever path
    // applied them: the auto load's, the other side a load fell back to, or one applied by hand. Every
    // load opens on that layer, and what the plan chose that no parameter holds (carry_plan_lists) comes
    // from it. Changed with the layer under plan_m.
    PlanOutcome applied_plan;
    std::atomic<uint64_t> plan_seq{0};
    // The pictures a plan's devices are shown with (catalog/devices.json), and the runs this server
    // made, for a person to set a plan beside (GET /api/runs).
    DevicePictures pictures;
    RunLog runs;
    // The plan each run of this server's life opened on, by run id, whole: a run loaded again opens on
    // it as made, its other side and the experts it warms included, which the copy kept in the runs'
    // file (plan_record) cannot carry. Under plan_m; only runs the log still holds.
    std::map<std::string, PlanOutcome> run_plans;
    // What came of the last load that did not open the model (GET /api/info `last_load`), fed by the
    // host's load watch (EngineHost::set_load_watch).
    LoadNotice last_load;
    // The per-token metrics records (GET /api/metrics/records). Declared after the bus it listens to,
    // so it stops listening before the bus goes.
    std::unique_ptr<MetricsRecords> records;

    // The plan a change is tried against (POST /api/plan/try): the one the loaded model runs, else the
    // last one measured, as long as it is for the model the settings name. Not ok when there is none.
    PlanOutcome plan_to_change();

    // What the rules would make of a model on this machine, priced on the rates the last plan
    // measured here (any model's: a machine's byte rates are its own). Empty before any measurement.
    ModelEstimate model_estimate();

    // Each model's last check that was priced (it carries a speed), kept in the data folder: after a
    // restart, before anything was measured again, the list still says how fast each model was priced
    // here, marked `estimate.kept`. A check priced again replaces it.
    std::string checks_path;
    std::mutex checks_m;
    json kept_checks = json::object();

    void load_kept_checks();
    bool kept_check(const std::string & id, json & out);
    void keep_check(const std::string & id, const json & facts);

    // A run begins: what it is and how it was set up, kept for GET /api/runs and for loading it again.
    void log_run_start(const RunConfig & requested);

    // Load the run `run` (RunLog::find) again as it was, without measuring anything: its settings set
    // again (the operator's values it ran with, those set since dropped; what the server was launched
    // with stays the launch's) and the plan it opened on applied as made. "" once the load is under way,
    // else why not (k_load_stopped for a load stopped meanwhile).
    std::string load_run(const json & run);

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
        const Embedding & embedding);

    // The planner, the engine's own unless a test put another in (Embedding).
    std::function<PlanOutcome(const RunConfig &)> plan_fn;
    std::function<HardwareProfile()> plan_hardware_fn;

    // A load's fallback (fallback_for) runs on the host's loader thread and reaches into the members
    // declared after the host (the routing store): the loader is joined while they are all alive.
    // Raised first on the way out: a load that ends meanwhile does not reach into what is going.
    std::atomic<bool> closing{false};
    ~App();

    // Each model's measurements, kept for the next plan of that file (bmoe/model_records.h).
    ModelRecords routing;

    // The models folder when none is chosen: <data dir>/models.
    std::string default_models_dir;

    // The folders the library lists: what the launch names (--models-dir, --scan-dir) over what a
    // person chose (store.model_folders), over the default. Applied at start and on every change; a
    // chosen folder that is gone (a drive unplugged) falls back to the default with a warning, and
    // stays chosen, so it comes back when the drive does.
    ModelLibrary::FolderRefusal apply_model_folders(const SettingsStore::ModelFolders & chosen);
    // This computer's Hugging Face cache, where it holds gguf models and is not a folder listed
    // already: what the Models page offers to add. "" otherwise.
    std::string unlisted_hf_cache() const;

    // /api/models, with which folders a person may change: those the launch named are fixed.
    json models_object();

    // The agent (docs/agent.md): what it keeps, its runs and scheduler, and what its routes reach.
    // Declared after the host, so it is destroyed, and its runs stopped and joined, before the host.
    std::unique_ptr<agent::AgentStore> agent_store;
    std::unique_ptr<McpHub> mcp; // before the agent, so it outlives it
    std::unique_ptr<agent::Agent> agent;
    std::unique_ptr<Connections> connections;
    AgentRouteDeps agent_routes;

    json config_object(const json * rejected = nullptr);

    void publish_config() { bus.publish("config", config_object()); }

    // A saved model whose file is gone is forgotten (SettingsStore::forget_missing_model). A path
    // whose existence cannot be read is kept: only a file known to be gone is a reason to drop it.
    bool forget_missing_model();

    // What stays the same across every object of one response: a fresh id (`prefix` and this
    // server's count of turns), the time, and the model that answers.
    ChatResponseMeta new_meta(const char * prefix);

    // Admitted only after taking measure_m; a queued measurement must never reset an active job.
    struct Planning {
        EngineHost & host;
        EngineHost::LoadJob job;
        ~Planning();
    };

    // A measurement, with each stage announced as it starts (`plan_progress` events) and its end, so
    // a UI says which probe is running rather than waiting blind. The caller holds measure_m.
    PlanOutcome measure_plan(const EngineHost::LoadJob & job, const std::string & reason = {});
    HardwareProfile plan_hardware();
    std::string why_remeasure(const PlanOutcome & p, PlanOutcome & other);

    // A client on the network names a model in a folder this server lists models from (the models
    // folder, the --scan-dir ones) and nowhere else: it may not have the server open any file its
    // user can read. A local client is the person at this machine, as
    // the access rules have it, unless --models-only confines it too.
    bool model_path_for(const httplib::Request & req, const json & v, json & out, std::string & err) const;

    // The model loaded now and what its plan's ledger says it holds: the memory a load of another
    // model gets back, since a load unloads first. Only the plan this session was loaded with
    // counts; one measured by hand afterwards, or a load with no plan, gives no account (0).
    LoadedSession loaded_session();

    // On by default wherever there is a planner to ask: the point of measuring the machine is that
    // nobody has to tune it by hand. A person can turn it off and it stays off.
    bool auto_plan() const;

    // Load the configured model.
    //
    // In auto mode the plan is made first, and on a quiet machine: the session being replaced goes
    // before the probes, because its memory would otherwise read as taken and the plan would size
    // everything for a machine that is not this one. Values a person set stay pinned.
    //
    // A model this build does not stream (a dense one) cannot open with streaming on, so streaming
    // follows the model unless the user set it themselves.
    std::string load_current();

    // Open the measured plan on Apply, unless its planning conditions have changed.
    std::string load_applied_plan(const PlanOutcome & given, std::string & replan_reason);

    // A request that needs a model: "" when one is ready, or loading (the turn then waits for it,
    // as a turn sent during a load does), or, with --autoload, when nothing was loaded and the
    // load of the model the settings name has just been asked for. Otherwise why the request is
    // refused (503 `no_model`). The load is asked for under load_m, so the requests that arrive
    // together ask once and the others find it loading.
    // A load under way, whoever started it (a person or --autoload), is a model coming: the turn waits
    // for it in the host's line. Refusing it would answer 503 for a model seconds from ready.
    std::string model_for_request();

    // The caller holds load_m. `given`: the plan the load opens on instead of one measured now, whatever
    // the auto mode says (a run loaded again, load_run); one that is not ok opens on the settings alone.
    // A non-null replan_reason is an Apply, not a run loaded again: check the measurement first.
    std::string load_current_locked(const PlanOutcome * given = nullptr, std::string * replan_reason = nullptr);

    // A load that arms a prefill device says so in the model's record before it opens. The session
    // replaces the word once it has opened (MeasuredKnobs::prefill_verdict), and a load that never
    // returns leaves it, so the next plan of the model does not arm that device again. Only where a
    // plan of this model names the machine: a record is kept against it.
    void mark_prefill_unconfirmed(const RunConfig & c);

    // The other side of the plan `named`, for a load whose side would not open (EngineHost::OpenFallback):
    // once the other side has opened, its plan becomes the load's, and the failure is kept against the
    // side `named` named (MeasuredKnobs::*_unviable), one more on the count this machine keeps for the
    // model. The next plan may name the side once more; from MeasuredKnobs::unviable_max failures on,
    // it loses in every plan.
    EngineHost::OpenFallback fallback_for(const PlanOutcome & named, const PlanOutcome & other);

    // The config a load opens for the settings `requested`.
    RunConfig effective_config(const RunConfig & requested);
    // Which of a load's configs carry_plan_lists is handed: the one the load opens, or one it opens only
    // where that one does not serve (its fallback half, RunConfig::fallback; the other side, OpenFallback).
    enum class LoadPart { opened, fallback_half, other_side };
    // What a plan chose that no parameter holds, onto `to`: a config a load opens, rebuilt from the values of
    // `made` (from its fallback half's, for that part), or from settings alone where `made` is no plan. Every
    // config a load opens passes here. The experts the device cache starts with come from the model's routing
    // record (ModelProfile::hottest), never from a setting, so the settings cannot carry them: they go with
    // the plan that chose them, to a load of that plan's model whose switch is still on, never to another model.
    static void carry_plan_lists(RunConfig & to, const PlanOutcome & made, LoadPart part);
    // The files this run uses beside its model - projector, LoRA adapter, draft - each settled for that
    // model (model_files.h: companion_used), and no draft file for a source the run does not draft with.
    // A setting this leaves out is said in the config's `unmet`. `weigh`: a plan
    // is being made and no source is named, so each file goes in as a side it prices and times
    // (choose_spec), in the run only where the plan arms it.
    void pair_files(RunConfig & cfg, bool weigh);
    // A plan's own measurement that the person's settings no longer allow (it times a draft they have
    // since changed) is given up rather than refusing the load. One they asked for themselves stays.
    void drop_moot_trial(RunConfig & cfg);
    // The three things settled on any settings before they are opened or judged: a device named twice is
    // one, the files beside the model fit it, and a measurement they rule out is given up.
    void settle(RunConfig & cfg);
};

} // namespace bmoe::server
