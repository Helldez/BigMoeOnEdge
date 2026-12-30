// The hardware planner, as the server offers it.
//
// The planner is a library the engine may or may not carry (see server/CMakeLists.txt). With it,
// this makes the plan with the same call as `bmoe-cli --auto` (bmoe/auto_plan.h) and turns the Plan
// into what the API returns: its decisions, and the parameter values it would set, expressed through the
// parameter table so they land in the same settings layers as everything else. Without it, every
// call says so.
#pragma once

#include "json_util.h"
#include "storage_memo.h"

#include "bmoe/auto_plan.h"
#include "bmoe/config.h"
#include "bmoe/measured_knobs.h"
#include "bmoe/routing.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bmoe::server {

// What a plan was made from, for the rules to run again on (bmoe/auto_plan.h, replan): the probed
// facts, the config the plan was asked for and the keys the operator pinned. The plan's other side
// (plan_other_side) is planned on it, without probing the machine again.
struct PlanBasis {
    AutoPlan facts;
    RunConfig cfg;
    PlanRequest req;
};

struct PlanOutcome {
    bool ok = false;
    std::string error;                         // why there is no plan (no planner, no model)
    json body;                                 // the /api/plan object
    std::map<std::string, std::string> values; // parameters the plan changes, by key
    // The plan's other part, where it has one (RunConfig::fallback), in the same form: the parameters
    // that configuration changes from the one the plan was given. Empty where the plan is one part.
    bool has_fallback = false;
    std::map<std::string, std::string> fallback_values;
    json decisions = json::array();
    // What the plan's memory ledger charges the run with (Ledger::held): the session's own account
    // of the memory it holds once loaded, which a question about loading another model gives back.
    uint64_t held_bytes = 0;
    // The machine the plan measured (hardware_fingerprint): what a knob verdict measured under this
    // plan is kept against.
    std::string hardware;
    // Its place in the order this server measured plans in (0: no plan): the load's plan is the one
    // the model runs with only while no measurement followed it (plan_view.h, held_plan).
    uint64_t seq = 0;
    // What it was made from; null without a planner.
    std::shared_ptr<const PlanBasis> basis;

    // Whether it names a side of a decision across loads (bmoe/measured_knobs.h, names_side): the side
    // its load serves and times, with the other to open if this one does not.
    bool names_side() const;
};

// `plan` with the side it names counted as one that cannot open here: the plan on the other side,
// which a load falls back to when the named side's open fails. Not ok when `plan` names no side, or
// when the rules name the same side again (there is no other side to open).
PlanOutcome plan_other_side(const PlanOutcome & plan);

bool planner_available();

// `plan` with the values a person is trying: each key of `values` a parameter set to that value
// (a string, as a flag would carry it) and pinned, as one the person set themselves, or, with null,
// unpinned and left to the plan again. The rules run again on the facts `plan` was made from
// (replan): nothing is probed, so the answer is the cost model's own and takes no time worth
// measuring. Not ok, with `error`, for a key the parameter table does not know or a value it refuses.
PlanOutcome plan_with(const PlanOutcome & plan, const json & values, std::string & error);

// What the rules would make of `model` on the machine `hw` describes, before a byte of it is
// downloaded: the plan's priced decode, its regime and the plan's sentence. `hw` is a measured
// machine (a plan's facts): with its rates unmeasured nothing is priced and the answer says so. The
// model is placed on the host alone (no device is fitted for a file that is not here), which
// `scope` says where the machine has devices that could hold layers.
json estimate_model(const ModelProfile & model, const HardwareProfile & hw);

// Plan `cfg` (its model must be set) on this machine. `pinned` are the operator's keys, which the
// planner leaves alone. Probes the machine: a second or two of storage reads and a bandwidth run.
// With `isolated_probes`, each compute device beyond the host is first asked in a process of its
// own (this executable again, with --probe-device), so a driver that ends the process it is used
// from marks the device unusable instead of ending the server; where a second process cannot be
// started the probes run here. `on_step` (nullable) hears each stage of the measurement as it
// starts: its key (bmoe/auto_plan.h, k_plan_steps), its words for a person, its position and how
// many there are.
using PlanStepFn = std::function<void(const std::string & step, const std::string & label, int index, int count)>;
// `routing` (nullable) is the model's own recorded routing from an earlier load (bmoe/model_records.h):
// with it the cache is priced on the model's hit curve. `knobs` (nullable) are the knob verdicts kept
// for the model; with `measure_knobs` the plan arms the first answer to measure what is not measured
// yet, for the caller to keep. `storage` (nullable) keeps what the storage probe measures; without
// `measure_storage` the plan takes what it already holds for this model's file instead of measuring.
PlanOutcome make_plan(const RunConfig & cfg,
                      const std::vector<std::string> & pinned,
                      bool isolated_probes = true,
                      const PlanStepFn & on_step = nullptr,
                      const RoutingTrace * routing = nullptr,
                      const std::vector<MeasuredKnobs> * knobs = nullptr,
                      bool measure_knobs = false,
                      const std::atomic<bool> * stop = nullptr,
                      const std::string & data_dir = {},
                      StorageMemo * storage = nullptr,
                      bool measure_storage = true);

// The child's side of an isolated probe: probe `device` for `model_path`, print its facts after
// the marker, and return the process's exit code. 3 when there is no such device or no planner.
int run_device_probe_child(const std::string & model_path, const std::string & device);

} // namespace bmoe::server
