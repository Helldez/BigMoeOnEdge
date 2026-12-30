#include "planner_adapter.h"
#include "param_keys.h"

#include "plan_view.h"

#include "bmoe/params.h"

#include "bmoe/auto_plan.h"
#include "bmoe/planner.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace bmoe::server {

bool planner_available() {
    return true;
}

static PlanOutcome outcome_of(const PlanBasis & b);

PlanOutcome plan_with(const PlanOutcome & plan, const json & values, std::string & error) {
    if (!plan.ok || !plan.basis) {
        error = "no plan to change: measure one first";
        return {};
    }
    if (!values.is_object()) {
        error = "values must be an object of parameter keys";
        return {};
    }
    auto basis = std::make_shared<PlanBasis>(*plan.basis);
    std::vector<std::string> & pinned = basis->req.pinned;
    const RunConfig defaults;
    for (auto it = values.begin(); it != values.end(); ++it) {
        const ParamDesc * d = find_param(it.key());
        if (!d) {
            error = "no parameter is called " + it.key();
            return {};
        }
        std::string v;
        if (it->is_null()) {
            v = d->get(defaults); // back to the plan: its default, decided again
            pinned.erase(std::remove(pinned.begin(), pinned.end(), it.key()), pinned.end());
        } else {
            v = it->is_string() ? it->get<std::string>() : it->dump();
            if (std::find(pinned.begin(), pinned.end(), it.key()) == pinned.end()) pinned.push_back(it.key());
        }
        std::string err;
        if (!d->set(basis->cfg, v, err)) {
            error = d->label + ": " + err;
            return {};
        }
    }
    basis->facts.plan = replan(basis->facts, basis->cfg, basis->req, basis->facts.model.knobs);
    PlanOutcome o = outcome_of(*basis);
    o.hardware = plan.hardware;
    o.basis = std::move(basis);
    return o;
}

json estimate_model(const ModelProfile & model, const HardwareProfile & hw) {
    if (!model.ok) return nullptr;
    RunConfig base;
    base.model_path = "-"; // a plan is for one model; the rules read the profile, never the file
    const Plan p = plan_run(base, hw, model, PlanRequest{});
    bool devices = false;
    for (const ComputeDevice & d : hw.devices)
        if (!d.is_cpu && d.shares_host_memory == Tri::No && d.usable != Tri::No) devices = true;
    json o = {{"regime", regime_name(p.regime)}, {"sentence", p.streaming_declined ? p.decline_reason : ""}};
    double s = p.allocation.seconds_per_token;
    // A model with no routed experts has no allocation to price: the engine runs it whole, so a token
    // reads every group's per-token demand at the host's measured rate on dense weights. The same
    // measured facts the allocation prices with, so a dense model and a MoE are set side by side.
    if (s <= 0 && p.regime == Regime::NotMoe && hw.host_dense_rate() > 0) {
        uint64_t per_token = 0;
        for (const GroupDemand & g : model.groups)
            per_token += g.bytes_per_token;
        if (per_token > 0) s = (double) per_token / (1024.0 * 1024.0 * 1024.0) / hw.host_dense_rate();
    }
    if (s > 0) {
        o["s_per_token"] = s;
        o["tok_s"] = 1.0 / s;
        o["text"] = "About " + decode_rate_text(1.0 / s) + " tokens a second here";
    } else {
        o["text"] = "";
    }
    o["scope"] = devices ? "host" : "machine";
    if (devices) o["scope_text"] = "Priced on the processor alone: a graphics card can make it faster.";
    return o;
}

int run_device_probe_child(const std::string & model_path, const std::string & device) {
    std::string line;
    if (!probe_device_child(model_path.c_str(), device, line)) {
        std::fprintf(stderr, "bmoe-server: device not found or would not open: %s\n", device.c_str());
        return 3;
    }
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    return 0;
}

PlanOutcome make_plan(const RunConfig & cfg,
                      const std::vector<std::string> & pinned,
                      bool isolated_probes,
                      const PlanStepFn & on_step,
                      const RoutingTrace * routing,
                      const std::vector<MeasuredKnobs> * knobs,
                      bool measure_knobs,
                      const std::atomic<bool> * stop,
                      const std::string & data_dir,
                      StorageMemo * storage,
                      bool measure_storage) {
    PlanOutcome o;
    if (cfg.model_path.empty()) {
        o.error = "choose a model first: a plan is for one model on this machine";
        return o;
    }
    PlanRequest req;
    req.pinned = pinned;
    req.measure_knobs = measure_knobs;

    // The probe order is core's (probe_and_plan), the one bmoe-cli --auto runs. What the server
    // decides: the storage is measured, the headroom only ever estimated - never the intrusive
    // active probe from a server - and every device beyond the host is asked in a process of its
    // own, because a driver that ends the process it is used from would otherwise end the server
    // with the UI waiting on it, and this server is what an app on a phone runs behind.
    AutoPlanOptions opt;
    opt.probe_io = true;
    opt.probe_mem = false;
    if (storage && !measure_storage)
        opt.known_storage = [storage](const std::string & file, StorageFacts & out) {
            return storage->recall(file, out);
        };
    opt.routing = routing;
    opt.knobs = knobs;
    // A person who cancels or unloads during the measuring: probe_and_plan reads it between stages
    // and returns a plan that declined, saying so (#746).
    opt.stop = stop;
    if (isolated_probes) {
        const std::string model = cfg.model_path;
        opt.isolated_probe_args = [model, data_dir](const std::string & dev) {
            std::vector<std::string> args{"--probe-device", dev, "-m", model};
            if (!data_dir.empty()) args.insert(args.end(), {"--data-dir", data_dir});
            return args;
        };
    }
    if (on_step)
        opt.on_step = [&on_step](const char * step, int index, int count) {
            on_step(step, plan_step_label(step), index, count);
        };
    auto basis = std::make_shared<PlanBasis>();
    basis->facts = probe_and_plan(cfg, req, opt);
    // dt:srv.plan.stopped
    if (stop && stop->load(std::memory_order_relaxed)) {
        o.error = "the measurement was stopped";
        o.body = json{{"available", true}, {"cancelled", true}, {"declined", true}, {"decline_reason", o.error}};
        return o;
    }
    if (storage) {
        const std::string & expert_file = basis->facts.model.expert_file;
        storage->keep(expert_file.empty() ? cfg.model_path : expert_file, basis->facts.hw.storage);
    }
    basis->cfg = cfg;
    basis->req = req;
    o = outcome_of(*basis);
    o.basis = std::move(basis);
    return o;
}

// A plan as the API returns it: what it changes, through the parameter table, and why.
static PlanOutcome outcome_of(const PlanBasis & b) {
    PlanOutcome o;
    const RunConfig & cfg = b.cfg;
    const HardwareProfile & hw = b.facts.hw;
    const Plan & plan = b.facts.plan;

    // What the plan changes, read through the parameter table: every parameter whose value in the
    // plan's config differs from the config it was given.
    json values = json::object();
    for (const ParamDesc & d : params()) {
        const std::string v = d.get(plan.config);
        if (v != d.get(cfg)) {
            o.values[d.key] = v;
            values[d.key] = param_string_to_value(d, v);
        }
    }
    // The plan's other part travels the same way, so the load can hand both to the session: the
    // parameter table carries a configuration, and a configuration's other part is one more.
    if (plan.config.fallback) {
        o.has_fallback = true;
        for (const ParamDesc & d : params()) {
            const std::string v = d.get(*plan.config.fallback);
            if (v != d.get(cfg)) o.fallback_values[d.key] = v;
        }
    }
    // The arguments that reproduce the plan, as the plan itself renders them from the parameter
    // table. Nothing is parsed back here: a decision the table cannot hold is named below instead.
    json not_applicable = json::array();
    json args = json::array();
    for (const std::string & a : plan.reproduce_args())
        args.push_back(a);
    // Tensor-placement patterns are a list the parameter table has no type for: named, not dropped.
    // Only when the table cannot carry them: with a `tensor-overrides` row they are ordinary values.
    if (!find_param(param_key::tensor_overrides))
        for (const std::string & p : plan.config.buft_overrides)
            not_applicable.push_back("tensor override " + p);
    for (const Decision & d : plan.decisions)
        o.decisions.push_back(decision_json(d));
    name_lanes(o.decisions, hw, plan);
    name_cache_cards(o.decisions, hw, plan);

    o.ok = true;
    o.held_bytes = plan.allocation.ledger.held;
    o.hardware = hardware_fingerprint(hw);
    o.body = json{{"available", true},
                  {"model", cfg.model_path},
                  {"machine", hw.label},
                  {"regime", regime_name(plan.regime)},
                  {"streaming_declined", plan.streaming_declined},
                  {"decline_reason", plan.decline_reason},
                  {"decisions", o.decisions},
                  {"values", values},
                  {"settled", settled_keys(values, o.decisions, b.req.pinned)},
                  {"args", args},
                  {"not_applicable", not_applicable},
                  {"explain", plan.explain()}};
    // What a person reads first: the outcome, the memory, the devices (plan_view.h).
    o.body.update(plan_view(hw, plan));
    o.body["model_facts"] = model_view(b.facts.model);
    return o;
}

bool PlanOutcome::names_side() const {
    return ok && basis && bmoe::names_side(basis->facts.plan.config.trial);
}

PlanOutcome plan_other_side(const PlanOutcome & plan) {
    if (!plan.names_side()) return {};
    auto basis = std::make_shared<PlanBasis>(*plan.basis);
    const KnobTrialConfig named = basis->facts.plan.config.trial;
    // The side as one that lost: a count at the limit, whatever the record holds, on a copy of it that
    // goes no further than this plan. The record this machine keeps is not touched here; a failed open
    // is counted there once, by the load it happened to.
    MeasuredKnobs k = basis->facts.model.knobs;
    record_side_unviable(named, k);
    if (int * n = unviable_count(named, k)) *n = (std::max)(*n, MeasuredKnobs::unviable_max);
    basis->facts.plan = replan(basis->facts, basis->cfg, basis->req, k);
    const KnobTrialConfig & now = basis->facts.plan.config.trial;
    // dt:srv.plan.other-same
    if (now.device_tier == named.device_tier && now.width_side == named.width_side &&
        now.shared_device_side == named.shared_device_side && now.spec_side == named.spec_side)
        return {};
    PlanOutcome o = outcome_of(*basis);
    o.hardware = plan.hardware;
    o.basis = std::move(basis);
    return o;
}

} // namespace bmoe::server
