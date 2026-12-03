#include "planner_adapter.h"

#include "plan_view.h"

#include "bmoe/params.h"

#include "bmoe/auto_plan.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace bmoe::server {

bool planner_available() {
    return true;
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

static PlanOutcome outcome_of(const PlanBasis & b);

PlanOutcome make_plan(const RunConfig & cfg,
                      const std::vector<std::string> & pinned,
                      bool isolated_probes,
                      const PlanStepFn & on_step,
                      const RoutingTrace * routing,
                      const std::vector<MeasuredKnobs> * knobs,
                      bool measure_knobs,
                      const PlanStageFn & on_stage) {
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
    opt.routing = routing;
    opt.knobs = knobs;
    if (isolated_probes) {
        const std::string model = cfg.model_path;
        opt.isolated_probe_args = [model](const std::string & dev) {
            return std::vector<std::string>{"--probe-device", dev, "-m", model};
        };
    }
    if (on_step)
        opt.on_step = [&on_step](const char * step, int index, int count) {
            on_step(step, plan_step_label(step), index, count);
        };
    if (on_stage)
        opt.on_step_done = [&on_stage](const char * step, int index, double seconds, const AutoPlan & so_far) {
            on_stage(json{{"step", step},
                          {"label", plan_step_label(step)},
                          {"index", index},
                          {"count", k_plan_step_count},
                          {"seconds", seconds},
                          {"found", plan_stage_found(step, so_far)}});
        };
    auto basis = std::make_shared<PlanBasis>();
    basis->facts = probe_and_plan(cfg, req, opt);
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
    if (!find_param("tensor-overrides"))
        for (const std::string & p : plan.config.buft_overrides)
            not_applicable.push_back("tensor override " + p);
    for (const Decision & d : plan.decisions)
        o.decisions.push_back(decision_json(d));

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
                  {"args", args},
                  {"not_applicable", not_applicable},
                  {"explain", plan.explain()}};
    // What a person reads first: the outcome, the memory, the devices (plan_view.h).
    o.body.update(plan_view(hw, plan));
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
