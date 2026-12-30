// The plan as a person reads it: what /api/plan adds to the planner's decisions so a UI can draw
// the Plan screen (docs/screens.md) without knowing a device, a system or a knob.
//
// Pure: it reads the two profiles and the plan, and writes JSON. Every list is as long as the
// machine makes it, every name is the plan's own, and every word a UI shows comes from here, next
// to a code (`status`, `uses`, `phase`, `step`) that a UI reads only to pick a colour. So the
// words live once, for every UI, and a stage or a role added here reaches all of them unchanged.
#pragma once

#include "json_util.h"

#include "bmoe/hardware_profile.h"
#include "bmoe/model_profile.h"
#include "bmoe/plan.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bmoe::server {

// Which held plan answers a read with a model loaded (`GET /api/plan` without `measure`). The two
// plans the server holds are each named by the model they are for and their place in the order
// measured (0: none held): the one the load applied, and the last one measured.
struct PlanRead {
    std::string model; // the loaded model
    bool want_cached = false;
    std::string load_model;
    uint64_t load_seq = 0;
    std::string last_model;
    uint64_t last_seq = 0;
};
// `Runs`: the plan the model was loaded with, while nothing was measured after that load, with what
// the model has done since beside it. `Last`: the last plan measured, for the same model, when the
// caller asked for a held one - a measurement made by hand with the model resident, which Apply
// applies, shown with the model's figures but not compared to them. `None`: nothing held for this
// model; the read measures, or says so.
enum class HeldPlan { None, Runs, Last };
HeldPlan held_plan(const PlanRead & r);

// summary, predicted (decode as priced, the hit rate it credited, the nothing-resident bound),
// memory, devices, devices_none and devices_none_text, as one object to merge into /api/plan.
json plan_view(const HardwareProfile & hw, const Plan & plan);

// The settings this plan settled, by key and in the table's order: every one it changed (`values`),
// every one it decided on (`decisions`), and every one the person pinned, which it kept. A UI shows
// these in the open, whatever their level, so nothing automatic chose is out of sight; a pinned row
// is among them so that setting one by hand does not send it back into the fold. The debug rows are
// left out: they spell a placement other rows already show (a tensor pattern, say).
json settled_keys(const json & values, const json & decisions, const std::vector<std::string> & pinned);

// The model as a person compares it: the facts its check showed before the download (architecture,
// experts, layers, what stays in memory, what streams), its size, and its parameters (all of them, and those one token
// computes with) with the bits each takes in this file, in `size_text`.
json model_view(const ModelProfile & m);
// What stays in memory while the experts stream: the dense weights less the tables a run may leave
// mapped because the graph reads them a row at a time. The same figure before a download and after.
uint64_t resident_bytes(const ModelProfile & m);
std::string params_count_text(uint64_t n); // "35B", "4.5B", "600M"; "" for 0
double bits_per_weight(uint64_t n_params, uint64_t file_bytes);
std::string params_text(uint64_t n_params, uint64_t n_active, uint64_t file_bytes);

// What a change to the plan does, against the plan it changes (`base`), as a list a UI shows as it
// is: each `{code, tone, text}` - `speed` (the cost model's figure for each, with `before` and
// `after` in tokens per second), `memory` (the tried plan's ledger against what may be held, each
// device too), `quality` (a key in `changed_keys` that changes the answers) and `moved` (the
// decisions the rules took again around the change, each with `before` and `after`). `tone` is
// `ok`, `warn`, `err` or "", a code for a colour. Both plans are /api/plan bodies.
constexpr double k_same_speed = 0.03;   // closer than this reads "about the same"
constexpr double k_same_price = 1e-9;   // the very same figure: the price does not read the change
constexpr double k_memory_tight = 0.92; // a plan holding more of what may be held leaves little room
json plan_effects(const json & base, const json & tried, const std::vector<std::string> & changed_keys);

// The machine's devices as a settings form names them (bmoe/params.h, ParamDevice).
std::vector<ParamDevice> param_devices(const HardwareProfile & hw);

// Gives the decisions of the two "Where it runs" rows (`prefill-device`, `devices`) a `now_text`: who
// computes that phase in this plan, by the words the rows use for each device - the prompt's lane and
// the tokens' lane. A row's "no device" is not "the processor" where cards hold layers: they read the
// prompt then, and this is where a form learns it.
void name_lanes(json & decisions, const HardwareProfile & hw, const Plan & plan);

// Says how the device expert cache is spread where several cards hold layers: the row's value is one
// total, which llama.cpp shares among the cards by the layers each holds. `now_text` names the total
// and how many cards, the brief each card's share. One card: nothing to add.
void name_cache_cards(json & decisions, const HardwareProfile & hw, const Plan & plan);

// Decode as a finished turn measured it against decode as the plan priced it (seconds per token
// each), worded once for every UI: `badge` ("+26%", or "84x" once the two are more than
// k_speed_ratio_from apart either way, where a percentage says less than how many times apart they
// are), `against` ("against the 3.3 expected", "the 0.020 expected") and `tone` (`ok` when the run
// met or beat the plan, `warn` when not), a code a UI reads only to pick a colour. Null when either
// figure is missing.
constexpr double k_speed_ratio_from = 2.0;
json speed_check(double predicted_s_per_token, double measured_s_per_token);

// A decode rate as a person reads it: one decimal, or two significant digits where one decimal
// would read 0.0; "-" for none.
std::string decode_rate_text(double tok_s);

// A decision's value as a person reads it: a choice by its settings label, a size in GiB or MiB,
// a number with its unit, a planner word ("experts-stream") as words. `value` stays the raw one.
std::string value_text(const Decision & d);

// One decision on the wire: the planner's fields (`brief` falls back to the reason where a decision
// has none), a label - its knob's settings label, or for a note the name of its topic - and the
// group it is read in (`set`, `kept`, `notes`).
json decision_json(const Decision & d);

// The words for a stage of the measurement (bmoe/auto_plan.h, k_plan_steps); a stage this does
// not know is worded from its key.
std::string plan_step_label(const std::string & step);

} // namespace bmoe::server
