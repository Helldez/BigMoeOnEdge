// The plan: measured on this machine (or the one held for the loaded model), a change tried against
// it, applied to the settings, and the runs this server made, set beside it (plan_view.h, run_log.h).
#include "routes.h"

#include "http_reply.h"
#include "plan_view.h"

#include <filesystem>

namespace fs = std::filesystem;

namespace bmoe::server {

void register_plan_routes(httplib::Server & svr, App & app) {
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

    // The runs this server made, newest first (run_log.h), the running one with its last turn. Each says
    // whether it is the run the loaded model is (`current`) and whether it can be loaded again
    // (`loadable`: its model's file is still there), so every UI offers the same runs to load.
    svr.Get("/api/runs", [&](const httplib::Request &, httplib::Response & res) {
        const std::string loaded = app.host.model_path();
        app.runs.measured(loaded, app.host.last_turn(), RunLog::Keep::when_read);
        json runs = app.runs.list();
        for (size_t i = 0; i < runs.size(); ++i) {
            const json kept = app.runs.find(runs[i].value("id", ""));
            const std::string path = kept.is_object() ? kept.value("path", "") : "";
            std::error_code ec;
            runs[i]["current"] = i == 0 && !loaded.empty() && path == loaded;
            runs[i]["loadable"] = !path.empty() && fs::is_regular_file(fs::u8path(path), ec);
        }
        send_json(res, json{{"runs", runs}});
    });

    // Load a run again as it was (App::load_run): its settings and the plan it opened on, measuring
    // nothing. `{"id": "..."}` from GET /api/runs. 202 with /api/info once the load is under way.
    svr.Post("/api/runs/load", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("id") || !body["id"].is_string()) return send_error(res, 400, "id must be a string");
        const json run = app.runs.find(body["id"].get<std::string>());
        if (!run.is_object()) return send_error(res, 404, "no such run");
        json model;
        std::string why;
        // A client on the network loads a run only of a model in a folder models are listed from.
        if (!app.model_path_for(req, run.value("path", ""), model, why))
            return send_error(res, 403, why, "outside_models_dir");
        std::error_code ec;
        if (!fs::is_regular_file(fs::u8path(model.get<std::string>()), ec))
            return send_error(res, 409, "the run's model file is gone");
        json chosen = run;
        chosen["path"] = model;
        const std::string err = app.load_run(chosen);
        // dt:srv.runs.load-stopped
        if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);
        if (!err.empty()) return send_error(res, 400, err);
        send_json(res, app.host.info(), 202);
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
        const bool same_model = p.ok && p.body.value("model", "") == app.store.config().model_path;
        // dt:srv.plan.apply-model
        if (!p.ok || (!same_model && !(load && app.auto_plan())))
            return send_error(res, 409, "compute a plan for the current model first (GET /api/plan)");
        if (same_model) {
            std::lock_guard<std::mutex> lk(app.plan_m);
            app.store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
            app.applied_plan = p;
        }
        json cfg = app.config_object();
        app.publish_config();
        if (load && (!same_model || app.host.model_path() != app.store.config().model_path ||
                     cfg.value("reload_required", false))) {
            std::string replan_reason;
            const std::string err = app.load_applied_plan(p, replan_reason);
            if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);
            if (!err.empty()) return send_error(res, 400, err);
            cfg = app.config_object();
            if (!replan_reason.empty()) cfg["replan_reason"] = replan_reason;
        }
        send_json(res, cfg);
    });
}

} // namespace bmoe::server
