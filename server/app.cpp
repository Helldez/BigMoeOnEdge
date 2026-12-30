#include "app.h"

#include "access.h"
#include "atomic_file.h"
#include "json_util.h"
#include "model_files.h"
#include "param_keys.h"
#include "plan_view.h"
#include "platform.h"
#include "server_seams.h"

#include "bmoe/measured_knobs.h"
#include "bmoe/params.h"
#include "bmoe/version.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

json string_map_json(const std::map<std::string, std::string> & m) {
    json o = json::object();
    for (const auto & [k, v] : m)
        o[k] = v;
    return o;
}

std::map<std::string, std::string> json_string_map(const json & o) {
    std::map<std::string, std::string> m;
    if (!o.is_object()) return m;
    for (auto it = o.begin(); it != o.end(); ++it)
        if (it.value().is_string()) m[it.key()] = it.value().get<std::string>();
    return m;
}

// A plan as a run keeps it in the runs' file: what loading the run again applies. Its basis (the facts
// it was made from) is no file's, so a plan read back has none: it names no side to fall back from and
// lists no experts to warm a device cache with. The plan of a run of this server's life is kept whole
// beside it (App::run_plans).
json plan_record(const PlanOutcome & p) {
    // The plan's long explanation stays out: the file is written on every run, and the explanation
    // is what a screen shows of a fresh plan, not what loading the run again takes.
    json body = p.body;
    if (body.is_object()) body.erase("explain");
    return json{{"values", string_map_json(p.values)},
                {"decisions", p.decisions},
                {"body", body},
                {"has_fallback", p.has_fallback},
                {"fallback_values", string_map_json(p.fallback_values)},
                {"held_bytes", p.held_bytes},
                {"hardware", p.hardware}};
}

PlanOutcome plan_from_record(const json & r) {
    PlanOutcome p;
    if (!r.is_object() || !r.contains("values") || !r["values"].is_object()) return p;
    p.ok = true;
    p.values = json_string_map(r["values"]);
    p.decisions = r.value("decisions", json::array());
    p.body = r.value("body", json::object());
    p.has_fallback = r.value("has_fallback", false);
    p.fallback_values = json_string_map(r.value("fallback_values", json::object()));
    p.held_bytes = r.value("held_bytes", (uint64_t) 0);
    p.hardware = r.value("hardware", "");
    return p;
}

} // namespace

ModelEstimate App::model_estimate() {
    std::shared_ptr<const PlanBasis> basis;
    {
        std::lock_guard<std::mutex> lk(plan_m);
        basis = last_plan.basis ? last_plan.basis : load_plan.basis ? load_plan.basis : machine_basis;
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

void App::load_kept_checks() {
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

bool App::kept_check(const std::string & id, json & out) {
    std::lock_guard<std::mutex> lk(checks_m);
    if (!kept_checks.contains(id)) return false;
    out = kept_checks[id];
    out["estimate"]["kept"] = true;
    return true;
}

void App::keep_check(const std::string & id, const json & facts) {
    if (checks_path.empty() || !facts.contains("estimate") || !facts["estimate"].is_object() ||
        !facts["estimate"].contains("tok_s"))
        return;
    std::lock_guard<std::mutex> lk(checks_m);
    kept_checks[id] = facts;
    std::string err;
    agent::write_file_atomic(checks_path, json{{"version", 1}, {"checks", kept_checks}}.dump(), false, err);
}

void App::log_run_start(const RunConfig & requested, const RunConfig & effective) {
    json changed = json::array();
    // The operator's values as the parameter table reads them: what loading the run again sets back.
    json settings = json::object();
    const std::vector<std::string> launch = store.launch_keys();
    const std::vector<std::string> ops = store.operator_keys();
    const auto has_key = [](const std::vector<std::string> & keys, const std::string & k) {
        return std::find(keys.begin(), keys.end(), k) != keys.end();
    };
    for (const std::string & k : ops) {
        const ParamDesc * d = find_param(k);
        if (!d || k == param_key::model) continue;
        Decision dec;
        dec.knob = k;
        dec.value = d->get(requested);
        changed.push_back({{"key", k}, {"label", d->label}, {"value_text", value_text(dec)}});
        // What this process was launched with is the launch's, not the run's: a later process loading
        // the run again would otherwise make a flag of this one a person's setting.
        if (!has_key(launch, k)) settings[k] = dec.value;
    }
    json e = {{"model", fs::u8path(requested.model_path).filename().u8string()},
              {"path", requested.model_path},
              {"started", (long long) std::time(nullptr)},
              {"auto", auto_plan()},
              {"changed", changed},
              {"settings", settings}};
    std::lock_guard<std::mutex> lk(plan_m);
    // The plan the run opens on: the plan layer in force for its model (an auto load's, or one applied by hand).
    // dt:srv.runs.plan-kept
    const bool planned = applied_plan.ok && applied_plan.body.value("model", "") == requested.model_path &&
                         !store.plan_decisions().is_null();
    // Every parameter whose effective value differs from defaults or was pinned by the operator,
    // driven purely by the parameter table with filename-only path rendering.
    json non_default = json::array();
    const RunConfig & defaults = store.defaults();
    for (const ParamDesc & d : params()) {
        if (d.key == param_key::model) continue;
        if (d.type == ParamType::Path && d.companion == CompanionKind::None) continue;
        const std::string eff = d.get(effective);
        const std::string req = d.get(requested);
        const std::string def = d.get(defaults);
        const bool in_launch = has_key(launch, d.key);
        const bool in_op = has_key(ops, d.key);
        const bool user_effective = in_op && eff == req;
        if (eff == def && !user_effective) continue;
        const auto p_it = planned ? applied_plan.values.find(d.key) : applied_plan.values.end();
        const char * source = (in_launch && eff == req)                                               ? "launch"
                              : user_effective                                                        ? "user"
                              : (planned && p_it != applied_plan.values.end() && p_it->second == eff) ? "plan"
                                                                                                      : "auto";
        Decision dec_eff{d.key, eff, Source::Derived, "", ""};
        Decision dec_def{d.key, def, Source::Derived, "", ""};
        std::string default_text = value_text(dec_def);
        if (default_text.empty() && !d.automatic_label.empty()) default_text = d.automatic_label;
        non_default.push_back({{"key", d.key},
                               {"label", d.label},
                               {"group", param_group_name(d.group)},
                               {"group_label", param_group_label(d.group)},
                               {"value_text", value_text(dec_eff)},
                               {"default_text", default_text},
                               {"source", source}});
    }
    e["non_default"] = std::move(non_default);
    if (planned) e["plan"] = plan_record(applied_plan);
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
    const std::string id = runs.begin(std::move(e));
    if (planned) run_plans[id] = applied_plan;
    for (auto it = run_plans.begin(); it != run_plans.end();)
        it = runs.find(it->first).is_null() ? run_plans.erase(it) : std::next(it);
}

std::string App::load_run(const json & run) {
    const std::string path = run.value("path", "");
    std::lock_guard<std::mutex> load(load_m);
    const std::vector<std::string> launch = store.launch_keys();
    const auto launched = [&](const std::string & k) {
        return std::find(launch.begin(), launch.end(), k) != launch.end();
    };
    // dt:srv.runs.load-launch-model
    if (launched(param_key::model) && store.config().model_path != path)
        return "this server was started with another model, which a run cannot replace";
    // Refused before anything is set: a load that cannot start leaves the person's settings as they were.
    if (host.busy()) return "a model is already loading or being measured";
    // What a person may set over the API, and only that: a file the engine writes is set at launch
    // (srv.config.paths), so a run that was launched with one does not make it the person's setting.
    const auto settable = [&](const std::string & k) {
        const ParamDesc * d = find_param(k);
        // dt:srv.runs.load-settable
        if (!d || launched(k) || k == param_key::model) return false;
        return d->type != ParamType::Path || d->companion != CompanionKind::None;
    };
    const json kept = run.value("settings", json::object());
    json values = json::object();
    for (auto it = kept.begin(); it != kept.end(); ++it)
        if (settable(it.key())) values[it.key()] = it.value();
    if (!launched(param_key::model)) values[param_key::model] = path;
    std::vector<std::string> reset;
    for (const std::string & k : store.operator_keys())
        if (settable(k) && !kept.contains(k)) reset.push_back(k);
    // A value this build no longer reads is left out: the rest of the run still loads.
    const json rejected = store.apply(values, reset);
    for (auto it = rejected.begin(); it != rejected.end(); ++it)
        log_printf(LogLevel::Warn, "the run's %s is not set again: %s", it.key().c_str(),
                   it.value().get<std::string>().c_str());
    PlanOutcome given;
    {
        std::lock_guard<std::mutex> lk(plan_m);
        const auto it = run_plans.find(run.value("id", ""));
        given = it != run_plans.end() ? it->second : plan_from_record(run.value("plan", json()));
    }
    publish_config();
    return load_current_locked(&given);
}

App::App(Options o,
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
    host.set_routing_sink([this](const std::string & model, const RoutingTrace & rec) { routing.keep(model, rec); });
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
    // Every admitted load is told to the record of the last load (load_notice.h): kept while it runs, so a
    // load that ends the process is found by the next start, and dropped or turned into a notice at its end.
    host.set_load_watch(
        [this](const std::string & model_path) {
            last_load.begun(model_path, (long long) std::time(nullptr));
            host.set_last_load(nullptr);
        },
        [this](const EngineHost::LoadEnd & e) {
            // dt:srv.load-notice.end
            if (e.outcome == EngineHost::LoadEnd::Outcome::failed)
                last_load.failed(e.model_path, e.error, (long long) std::time(nullptr));
            else
                last_load.ended_quietly();
            host.set_last_load(last_load.current());
        });
}

App::~App() {
    closing = true;
    // What the last run measured, kept before its session goes.
    runs.measured(host.model_path(), host.last_turn(), RunLog::Keep::at_end);
    host.unload();
}

ModelLibrary::FolderRefusal App::apply_model_folders(const SettingsStore::ModelFolders & chosen) {
    const std::string dir = !opt.models_dir.empty()      ? opt.models_dir
                            : !chosen.models_dir.empty() ? chosen.models_dir
                                                         : default_models_dir;
    std::vector<std::string> scans = opt.scan_dirs;
    scans.insert(scans.end(), chosen.scan_dirs.begin(), chosen.scan_dirs.end());
    return lib.set_folders(dir, scans);
}

std::string App::unlisted_hf_cache() const {
    const std::string hub = platform::hf_hub_dir();
    std::error_code ec;
    if (hub.empty() || !fs::is_directory(fs::u8path(hub), ec)) return "";
    for (const std::string & root : lib.model_roots())
        if (fs::equivalent(fs::u8path(root), fs::u8path(hub), ec)) return "";
    return scan_model_files(hub).empty() ? "" : fs::u8path(hub).generic_u8string();
}

json App::models_object() {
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
        {"chosen_scan_dirs", chosen_scans},
        {"hf_cache", unlisted_hf_cache()}};
    // An adapter is used only where the person chooses it: the setting that names one, and whether it
    // names this file, so a list offers the choice without knowing the parameter.
    const std::string chosen_lora = store.config().lora.file;
    for (json & m : o["local"]) {
        if (m.value("role", "") != file_role_name(FileRole::Adapter)) continue;
        std::error_code ec;
        const bool used =
            !chosen_lora.empty() && fs::equivalent(fs::u8path(chosen_lora), fs::u8path(m.value("path", "")), ec);
        m["setting"] = {{"key", param_key::lora}, {"chosen", used && !ec}};
    }
    // The models loaded here, newest first (paths as the listing spells them).
    json recent = json::array();
    for (const std::string & p : store.recent_models())
        recent.push_back(fs::u8path(p).generic_u8string());
    o["recent"] = recent;
    return o;
}

json App::config_object(const json * rejected) {
    const RunConfig cfg = store.config();
    // Judged as a load opens it: with streaming off, the knobs that only mean something on a
    // stream (the overlap the server arms by default among them) are dropped there, so they must
    // not mark the settings invalid here, nor go into the command a person copies.
    RunConfig opened = cfg;
    if (!opened.moe.enabled) disable_streaming_only(opened);
    settle(opened);
    const ValidationResult v = validate(opened);
    const std::vector<std::string> reload = host.reload_keys(cfg);
    // What each setting adds to the command line, in the words a person would type.
    json flags = json::object();
    for (const ParamDesc & d : params())
        if (const std::string f = flag_spelling(d.key, d.get(cfg)); !f.empty()) flags[d.key] = f;
    // A setting the plan could not follow, with why, while it still holds the value the plan answered.
    json unmet = json::object();
    const json decisions = store.plan_decisions();
    // dt:srv.config.unmet
    for (const json & d : decisions.is_array() ? decisions : json::array()) {
        const ParamDesc * p = d.value("unmet", false) ? find_param(d.value("knob", "")) : nullptr;
        if (p && p->get(cfg) == d.value("value", "")) unmet[p->key] = d.value("brief", "");
    }
    // Nor does a file named for another model: the load leaves it out rather than fail (pair_files).
    // dt:srv.config.unmet-file
    for (const char * key : {param_key::mmproj, param_key::lora, param_key::mtp_head, param_key::drafter_file}) {
        if ((std::string(key) == param_key::mtp_head && !cfg.spec.is_mtp()) ||
            (std::string(key) == param_key::drafter_file && !cfg.spec.is_drafter()))
            continue;
        const ParamDesc * p = find_param(key);
        const std::string named = p->get(cfg);
        if (!named.empty() && p->get(opened) != named)
            unmet[key] = fs::u8path(named).filename().u8string() + " is not made for this model, so it is not used.";
    }
    json o = {{"values", config_values(cfg)},
              {"agent_think", think_with_effort(cfg.think, cfg.reasoning_effort)},
              {"user_keys", store.operator_keys()},
              {"launch_keys", store.launch_keys()},
              {"args", to_args(opened)},
              {"valid", v.ok},
              {"error", engine_message(v.error)},
              {"reload_required", !reload.empty()},
              {"reload_keys", reload},
              {"plan", decisions},
              {"flags", flags},
              {"unmet", unmet},
              {"auto_plan", auto_plan()}};
    if (rejected) o["rejected"] = *rejected;
    return o;
}

bool App::forget_missing_model() {
    return store.forget_missing_model([](const std::string & path) {
        std::error_code ec;
        return fs::exists(fs::u8path(path), ec) || ec;
    });
}

ChatResponseMeta App::new_meta(const char * prefix) {
    ChatResponseMeta meta;
    meta.id = prefix + std::to_string(++chat_seq);
    meta.created = (long long) std::time(nullptr);
    meta.model = host.model_name();
    return meta;
}

bool App::model_path_for(const httplib::Request & req, const json & v, json & out, std::string & err) const {
    out = v;
    if (!v.is_string() || (!opt.models_only && is_loopback_peer(req.remote_addr))) return true;
    std::string path;
    if (!confine_model_path(v.get<std::string>(), lib.model_roots(), path, err)) return false;
    out = path;
    return true;
}

LoadedSession App::loaded_session() {
    LoadedSession s;
    if (!host.loaded_or_loading()) return s;
    const std::string path = host.model_path();
    s.model = host.model_name();
    std::lock_guard<std::mutex> lk(plan_m);
    if (load_plan.ok && !path.empty() && load_plan.body.value("model", "") == path) s.held_bytes = load_plan.held_bytes;
    return s;
}

bool App::auto_plan() const {
    return planner_available() && store.auto_plan(true);
}

} // namespace bmoe::server
