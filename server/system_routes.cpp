// The engine and its settings: what the server is doing, the parameter table and the settings a
// person changed, a load and an unload, a turn stopped, a decision, the event stream every UI
// follows, and the backend packs and updates.
#include "routes.h"

#include "access.h"
#include "decide_protocol.h"
#include "http_reply.h"
#include "param_keys.h"
#include "platform.h"

#include "bmoe/params.h"
#include "bmoe/probe.h"

#include <chrono>

namespace bmoe::server {

namespace {

// A burst of frames (an answer's last tokens, done, the state, the conversation idle) is followed,
// once nothing more comes for this long, by an empty comment. WebKit's fetch stream (the desktop
// app on macOS, Safari, every browser on iOS) can hold a burst's last chunk until more bytes arrive:
// without this a finished answer read as still writing until the next ping, 15 s later.
constexpr std::chrono::milliseconds k_event_burst_settle{50};
constexpr const char * k_event_nudge = ":\n\n";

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

} // namespace

void register_system_routes(httplib::Server & svr, App & app) {
    svr.Get("/api/info", [&](const httplib::Request &, httplib::Response & res) {
        json info = app.host.info();
        // The model a load would open now (the settings' model, "" for none): what a UI names
        // before a load, without reading an engine parameter itself.
        info["load_model"] = app.store.config().model_path;
        send_json(res, info);
    });

    svr.Get("/api/params", [&](const httplib::Request &, httplib::Response & res) {
        // The plan in force, where there is one: which backend it keeps for a card two drive, and what
        // it found against a device, in its own words (its `devices`).
        ParamMachine machine;
        machine.devices = machine_devices();
        machine.files = app.lib.companions_of(app.store.config().model_path);
        const json host = platform::host_info();
        machine.threads = host.value("cpu_threads", 0);
        machine.memory_bytes = host.value("ram_total_mib", (uint64_t) 0) << 20;
        {
            std::lock_guard<std::mutex> lk(app.plan_m);
            const PlanOutcome & p = app.last_plan.ok ? app.last_plan : app.load_plan;
            if (p.ok) {
                const auto kept = p.values.find(param_key::device_list);
                for (ParamDevice & d : machine.devices) {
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
        res.set_content(params_json(app.store.defaults(), machine), "application/json");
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
        const bool has_auto_plan = body.contains("auto_plan");
        if (has_auto_plan && !body["auto_plan"].is_boolean())
            return send_error(res, 400, "auto_plan must be a boolean");
        std::vector<std::string> reset_keys;
        for (const json & k : reset)
            if (k.is_string()) reset_keys.push_back(k.get<std::string>());
        // A path the engine WRITES to is not a setting a client may choose: whoever can reach this
        // port could otherwise have the server create or append to any file its user can. The model
        // and the files made for it are the paths a client names: only ever read, and from another machine
        // only where models are listed from.
        json accepted = json::object();
        json refused = json::object();
        for (auto it = values.begin(); it != values.end(); ++it) {
            const ParamDesc * d = find_param(it.key());
            std::string why;
            json read;
            const bool reads = d && (it.key() == param_key::model || d->companion != CompanionKind::None);
            // dt:srv.config.paths
            if (d && !reads && d->type == ParamType::Path)
                refused[it.key()] = "a file the engine writes is set at launch, not over the API";
            else if (reads && !app.model_path_for(req, it.value(), read, why))
                refused[it.key()] = why;
            else
                accepted[it.key()] = reads ? read : it.value();
        }
        json rejected = app.store.apply(accepted, reset_keys);
        if (has_auto_plan) app.store.set_auto_plan(body["auto_plan"].get<bool>());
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
            app.store.apply(json{{param_key::model, model}}, {});
            app.publish_config();
        }
        const std::string err = app.load_current();
        // dt:srv.load.stopped-code
        if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);
        if (!err.empty()) return send_error(res, 400, err);
        send_json(res, app.host.info(), 202);
    });

    svr.Post("/api/session/unload", [&](const httplib::Request &, httplib::Response & res) {
        // What the run measured, kept before its session goes.
        app.runs.measured(app.host.model_path(), app.host.last_turn(), RunLog::Keep::at_end);
        app.host.unload();
        send_json(res, app.host.info());
        app.publish_config();
    });

    // The person read what came of the last load (GET /api/info `last_load`): it is not said again.
    svr.Post("/api/last-load/dismiss", [&](const httplib::Request &, httplib::Response & res) {
        app.last_load.dismiss();
        app.host.set_last_load(app.last_load.current());
        app.host.forget_failure();
        send_json(res, app.host.info());
    });

    svr.Post("/api/cancel", [&](const httplib::Request &, httplib::Response & res) {
        app.host.cancel();
        send_json(res, json{{"ok", true}});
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
        begin_sse(res);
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
                    if (!EventBus::next(*q, frame, nudge ? k_event_burst_settle : k_event_liveness_poll)) break;
                    if (frame.empty() && nudge) {
                        frame = k_event_nudge;
                        nudge = false;
                    } else if (frame.empty()) {
                        if (!sink.is_writable()) break;
                        if (std::chrono::steady_clock::now() - last_write < k_event_ping_interval) continue;
                        frame = k_sse_ping;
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

} // namespace bmoe::server
