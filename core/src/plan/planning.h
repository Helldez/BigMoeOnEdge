// The planner's internal header: the state the rules share and the functions one rule file reads from
// another. Not a public interface: everything here lives in bmoe::plan_rules and is included only by
// core/src/plan's rule files (planner.cpp, planning.cpp, cost_model.cpp, rule_*.cpp).
#pragma once

#include "bmoe/backend_choice.h"
#include "bmoe/params.h"
#include "bmoe/planner.h"
#include "bmoe/routing.h"
#include "bmoe/serving_side.h"

#include "../util/units.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace bmoe {
namespace plan_rules {

// planning.cpp: the helpers every rule reads.
uint64_t mib(uint64_t bytes);
std::string u64s(uint64_t v);
std::string pct_text(double frac);
std::string gain_pct(double gain);
uint64_t budget_bytes(const HardwareProfile & hw);
float margin_frac(const HardwareProfile & hw, const PlannerPolicy & pol);
uint64_t margin_bytes(const HardwareProfile & hw, const PlannerPolicy & pol);
bool reclaim_is_cheap(Overflow o);
const char * headroom_name(Headroom h);
const char * overflow_name(Overflow o);
bool devices_share_host_memory(const HardwareProfile & hw);
// Whether the caller set any of `knobs`. Every key a rule asks about is a parameter table key, by a
// literal at the call (pinned, is_pinned, any_pinned), which planner_test checks against the table.
bool any_pinned(const PlanRequest & req, std::initializer_list<const char *> knobs);
// The first of them the caller set, or nullptr: for a rule that says which one stopped it.
const char * first_pinned(const PlanRequest & req, std::initializer_list<const char *> knobs);
// Takes a knob's decisions back, for a rule that says it again with what it now knows.
void drop_decisions(Plan & p, const char * knob);
// Says a knob's decision again, in its place on the list: for a rule that changes a value another rule
// already accounted for. A changed value whose line is left as it was tells a person what does not run.
void restate(Plan & p, const char * knob, std::string value, Source src, std::string brief, std::string reason);
// Overlap gives way to a cache of experts on `device`: the setting, its trial and its line, together.
void overlap_yields_to_device_cache(Plan & p, const std::string & device);
// What a device expert cache already sized (its new size is in the config) gave up to `to`, added to its line.
void note_cache_lent(Plan & p, uint64_t lent, const std::string & to);
// The compute buffer `dev` reserves when the session arms it (null: the whole projected sum); the
// prefill charge and both shared-device rules read it.
uint64_t compute_buffer_on(const Placement & pl, const ComputeDevice * dev);

// Whether the caller named the devices that write the answer ("Writing the answer"), and whether `d` is
// one a layer may go on: not left out by that list, and not beside a prompt device the caller named
// elsewhere, which loads as the model's only device (validate_prefill_device).
bool answer_devices_named(const PlanRequest & req, const RunConfig & c);
bool in_device_list(const RunConfig & c, const std::string & device);
bool may_answer(const PlanRequest & req, const RunConfig & c, const ComputeDevice & d);

// The draft file a run names, as the one placement decision it carries: the field the plan sets, the
// parameter it reports it under and what to call the file in a sentence. on_devices is null where the
// run drafts from no file of its own.
struct DraftFileKnob {
    bool * on_devices = nullptr;
    const char * param = "";
    const char * what = "";
};

// The shortest context the rationale will suggest: llama.cpp's own physical batch. A context
// narrower than one graph is not a run anyone would shorten theirs to, whatever cache it bought.
constexpr uint64_t k_min_suggested_ctx = 512;

// One plan_run() call, carried through its stages: the inputs, the plan being written, and the
// figures a stage derives for a later one to read. Each stage below is one block of the table this
// file is meant to be read as - a knob or two, the fact that decides it, and what happens when that
// fact is missing - and runs in the order plan_run() lists them, because a later stage reads what
// an earlier one settled: the width moves the compute buffers, the regime gates everything after
// it, the ledger sizes the cache the I/O policy then reads.
struct Planning {
    Planning(const RunConfig & base,
             const HardwareProfile & hw_,
             const ModelProfile & model_,
             const Placement & projected,
             const PlanRequest & req_,
             const PlannerPolicy & pol_,
             Plan & plan)
        : hw(hw_), model(model_), req(req_), pol(pol_), p(plan), placement(projected), projected(projected) {
        p.config = base;
        p.placement = placement;
    }

    const HardwareProfile & hw;
    const ModelProfile & model;
    const PlanRequest & req;
    const PlannerPolicy & pol;
    Plan & p;

    // The first stage's answer at the graph width this stage chose (choose_graph_width). The
    // width is this stage's to choose, and the compute figures move with it.
    Placement placement;
    // And as the first stage gave it, for a plan made again from an alternative to it.
    const Placement projected;

    // The device's dense-only layers brought home (price_layers_home): the alternative placement,
    // what it costs the host and what it saves a token, and the account of it. `considered` is
    // false in the plan made again from that alternative, so it is priced once. `measured` is the
    // account's first half, what the split measured; the decision's reason is that and the outcome
    // (home_reason), so a later stage that settles the outcome rewrites only its own half.
    struct LayersHome {
        bool considered = true;
        bool priced = false;
        uint32_t layers = 0;
        uint64_t bytes = 0;
        double saved = 0.0;
        Placement whole;
        std::string measured;
        Decision decision;
    } home;

    // The rate a device has to beat before it is said to read this model's weights faster than the
    // host: the policy's margin over the host's own figure, computed once so the lines quoting it
    // cannot drift apart.
    double host_bandwidth_win = 0.0;

    // What the first stage left for the second (share_of_host).
    uint32_t n_moe_layer = 0;
    uint32_t host_layers = 0;
    uint64_t host_expert_bytes = 0;

    // What this process may hold, the margin left for everything that is not us, and the rest.
    uint64_t holdable = 0;
    uint64_t margin = 0;
    uint64_t usable = 0;

    // The host set and the regime it puts the run in (classify_regime).
    bool devices_share_host_memory = false;
    uint64_t device_on_host = 0;
    uint64_t host_fixed = 0;
    // The projector and the LoRA adapter, where the run has them: on a device where the run uses one (the session's own
    // rule, below), on the host otherwise; `beside_host` is the part this pool holds.
    bool beside_on_device = false;
    uint64_t beside_host = 0;
    uint64_t checkpoint_bytes = 0; // the context checkpoints a chat run will keep (checkpoint_reserve)
    uint64_t host_all = 0;         // the host's share of the model, every byte of it
    uint64_t host_dense = 0;       // of that, all but the experts
    // Of both, the embedding tables the run may leave in the mapping (mappable_host_tables). What
    // the regime weighs is what is left: the bytes the run has to hold.
    uint64_t host_tables = 0;
    uint64_t held_all() const { return host_all - std::min(host_all, host_tables); }
    uint64_t held_dense() const { return host_dense - std::min(host_dense, host_tables); }
    uint64_t air = 0;
    bool air_short = false;
    // Set on the second pass of a plan that streams (plan_from): the model is planned as held whole,
    // to see whether a device that reads this memory may be given it, and this is the room it may
    // take there with its compute buffer: what the plan that streams it may hold of this pool, its
    // own ledger's ceiling. 0 on every other pass, where the regime and the margin decide.
    uint64_t whole_room = 0;
    // Set where choose_shared_device moved every layer onto a device that reads this memory: the move
    // back_with_cores puts the cores behind. A flag rather than a reading of the decision's words, so
    // rewording a line cannot leave a move without its fallback.
    bool whole_on_shared_device = false;

    // The model as the allocator sees it: only the host's share of the experts (host_model).
    ModelProfile host_model;

    // What an earlier load measured of this decode, as the ledger's coefficients
    // (calibrate_decode_cost; AllocationInputs::compute_scale, hit_scale). 1: nothing measured applies.
    double compute_scale = 1.0;
    double hit_scale = 1.0;

    // Every decision says itself twice: a brief, one plain sentence a person reads on a screen, and
    // the reason, the full account --explain prints. The brief is required so that no rule can add a
    // decision that only an engineer can read.
    void note(const char * knob, std::string value, Source src, std::string brief, std::string reason) {
        Decision d;
        d.knob = knob;
        d.value = std::move(value);
        d.source = src;
        d.reason = std::move(reason);
        d.brief = std::move(brief);
        p.decisions.push_back(std::move(d));
    }

    // A knob the caller set is a knob we do not own. Records it and reports that it is off-limits.
    bool pinned(const char * knob, std::string value) {
        if (!req.is_pinned(knob)) return false;
        const std::string brief = "Kept at " + value + ", as you set it.";
        note(knob, std::move(value), Source::Operator, brief, "set by the caller; the planner leaves it alone");
        return true;
    }

    void decline(std::string why) {
        p.streaming_declined = true;
        p.decline_reason = std::move(why);
        p.config.moe.enabled = false;
        // What acts only on the streamer's own reads has nothing to act on now. A caller who set one
        // asked for it on a streamed run; this plan does not stream, so it is turned off and said so,
        // where leaving it set made the run refuse to start (`moe.overlap requires moe.enabled`).
        for (const StreamingOnlyKnob & k : streaming_only_knobs()) {
            if (!k.is_set(p.config)) continue;
            note(k.key, "off", Source::Derived, "Off: nothing is streamed, so it has nothing to act on.",
                 "it acts on the expert streamer's own reads, and this plan does not stream: " + p.decline_reason);
        }
        disable_streaming_only(p.config);
    }
};

// The request a decision fixed at load is weighed by: the prompt tokens prefilled and the tokens
// decoded per request, and of the prompt tokens those in prompts longer than `narrow` (0: not asked).
// The requests this machine's last load recorded (MeasuredKnobs::mix_*), weighed with the default mix
// as PlannerPolicy::mix_prior_requests more, so a handful of requests does not swing the decision.
struct RequestMix {
    double prompt = 0.0, gen = 0.0, long_prompt = 0.0;
    int served = 0; // requests recorded here
    // The prompt tokens a request brings per token it decodes: what a side's prompt rate is weighed by
    // against its decode (request_costs). 0 where a request decodes nothing.
    double prompt_per_token() const { return gen > 0.0 ? prompt / gen : 0.0; }
    std::string words() const {
        return served > 0 ? u64s((uint64_t) served) + " requests served here, weighed with the default mix"
                          : std::string("none served yet: the default mix");
    }
};

// The drafts this model has, as the sides of one decision: its own head, read from its file or in a file
// of its own the front-end paired with it (ModelProfile::mtp_head_file), and a draft model the front-end
// paired with it (ModelProfile::drafter). The engine never looks for a
// draft file; the rules ask which drafts there are and never name a kind.
struct DraftOption {
    DraftSource source = DraftSource::none;
    int side = -1;           // KnobTrialConfig::spec_side
    double tps = 0.0;        // its decode measured on a load here, 0 untimed
    int unviable = 0;        // loads of it that failed to open here
    double prompt_tps = 0.0; // its prompt rate measured on loads here, 0 untimed
    double prompt_at = 0.0;  // the prompt length that rate was measured at
    const char * words = ""; // what it is, in a sentence
};

// From `top`, halve the graph's width while its buffers are past their share, and stop at `floor`
// rather than above it: a width that is not a power of two times the floor (a context of 4092
// tokens) used to stop at the last halving still over it (1023, where 511 is under a 512 floor),
// with the buffers past their share and the floor never reached.
template <typename Over> uint32_t narrowed_width(uint32_t top, uint32_t floor, Over over) {
    uint32_t w = top;
    while (w > floor && over(w))
        w = std::max(floor, w / 2);
    return w;
}

// What the devices offer beyond the fitter's placement, surveyed once (rule_devices.cpp).
struct DeviceSurvey {
    uint64_t own_memory = 0;                   // total memory of the devices that have their own
    const ComputeDevice * candidate = nullptr; // the first of them
    uint32_t n_accelerators = 0;               // devices that are not the CPU: the only ones an offload means
};

// The cost of one decode step on a processor, per byte it reads: the dense part once a step at the
// dense rate, a routed byte at the expert rate where the cache holds it and through the miss path (the
// file into a shared device's slots, an upload to a card) and then the expert rate where it does not.
// The one price every rule weighing a device expert cache reads (device_step_cost). `ok` false where a
// rate is unmeasured: a price that cannot be computed decides nothing.
struct DeviceStepCost {
    bool ok = false;
    double rest_s = 0.0;           // the dense part of a step, seconds
    double dense_s_per_byte = 0.0; // what a dense byte costs, a draft model's weights read once a step
    double hit_s_per_byte = 0.0, miss_s_per_byte = 0.0;
    // A step that reads `routed` bytes of experts, `hit` of them from the cache.
    double seconds(double routed, double hit) const {
        return rest_s + routed * (hit * hit_s_per_byte + (1.0 - hit) * miss_s_per_byte);
    }
};

// How a miss reaches a device expert cache: uploaded from where the host holds it, to a device with
// memory of its own, or read from the file straight into the slot of one that reads the host's memory.
enum class MissPath { Upload, Flash };

// The same cost on the side a configuration serves: the device that computes the experts, or the host
// where nothing streams and no device does. `ok` false also where the model streams on the cores.
struct StepRates : DeviceStepCost {
    bool held_whole = false; // every routed byte is in memory: no miss
    uint64_t cache = 0;      // the device expert cache's bytes, 0 when held whole
};
// planning.cpp
DraftFileKnob draft_file_knob(SpecConfig & spec);
void share_of_host(Planning & s);
std::string margin_pct(const Planning & s);
RequestMix request_mix(const MeasuredKnobs & mk, const PlannerPolicy & pol, uint32_t narrow);
RequestMix request_mix(const Planning & s, uint32_t narrow);
SideRates side_rates(double decode_tps, double prompt_tps, double prompt_at);
std::string weighed_words(const RequestCosts & c,
                          const RequestMix & mix,
                          const char * in_force,
                          double in_force_prompt,
                          const char * challenger,
                          double challenger_prompt);
double prompt_rate(const HardwareProfile & hw, const RunConfig & c);
std::string prompt_lag_words(
    const RequestCosts & c, const RequestMix & mix, const std::string & device, double device_gibs, double other_gibs);
bool lost(int failed_opens);
SideCost side_at(double tokens_per_second, int failed_opens);

// planner.cpp
Plan plan_run_placed(const RunConfig & base,
                     const HardwareProfile & hw,
                     const ModelProfile & model,
                     const Placement & projected,
                     const PlanRequest & req,
                     const PlannerPolicy & pol);

// What a device expert cache's miss is read at, in MiB/s, and the words for it: the one place a miss's rate
// is chosen, for every rule that prices one. `fill_lanes` is the fill's lanes: > 0 as asked, < 0 the storage's
// best count at the expert's slice (the plan's own choice), 0 no fill. The three ways a miss reaches a slot:
// - in place (ComputeDevice::miss_fill InPlace, or Unknown): the lanes read straight into the slot, at the
//   storage's rate there;
// - staged (Staged): the lanes read into host memory and the backend's own write uploads it, at the device's
//   upload rate from its own host memory (effective_upload_gibs), one after the other;
// - copied (no fill): the cache copies each miss out of the model's mapping, whose expert pages were handed
//   back, and the thread that copies faults the bytes in. Its rate, from the surest source there is: a decode
//   here (the seconds a fault cost its steps, StorageFacts::decode_fault_s, over the bytes a fault moves on
//   that path, mapped_copy_fault_bytes), else the storage probe's timing of the copy (mapped_copy_mibs), else
//   the one-lane rate at the slice, said to be unmeasured.
// Measured on a 12 GB phone with a Snapdragon NPU before the staged fill existed, a cache priced at the best
// lanes at about 22 tok/s decoded at 5.5 to 8.4, each token's time 67 ms plus 270 us per major fault (#876).
struct MissRead {
    enum class Path { InPlace, Staged, Copied };
    enum class From { Lanes, Decode, Probe, OneLane }; // where the rate of a copied miss came from
    Path path = Path::InPlace;
    From from = From::Lanes;
    double mibs = 0.0;        // the miss's whole rate; 0: no price
    double read_mibs = 0.0;   // staged: the lanes' part of it
    double upload_gibs = 0.0; // staged: the upload's part of it, 0 when unmeasured
    uint32_t lanes = 0;
    // how the misses reach the slots, in a few words
    const char * path_words() const {
        return path == Path::InPlace  ? "filled in place"
               : path == Path::Staged ? "whose misses are staged in host memory and uploaded"
                                      : "whose misses are copied out of the model's mapping";
    }
    std::string words() const {
        char b[260];
        const char * s = lanes == 1 ? "" : "s";
        switch (path) {
        case Path::InPlace:
            std::snprintf(b, sizeof(b), "read into the slots at %.0f MiB/s on %u lane%s", mibs, lanes, s);
            break;
        case Path::Staged:
            if (upload_gibs > 0.0)
                std::snprintf(b, sizeof(b),
                              "read into host memory at %.0f MiB/s on %u lane%s and uploaded at %.1f GiB/s, %.0f MiB/s "
                              "in all",
                              read_mibs, lanes, s, upload_gibs, mibs);
            else
                std::snprintf(b, sizeof(b),
                              "read into host memory at %.0f MiB/s on %u lane%s and uploaded (the upload's own rate "
                              "unmeasured)",
                              read_mibs, lanes, s);
            break;
        case Path::Copied:
            if (from == From::Decode)
                std::snprintf(b, sizeof(b),
                              "copied out of the model's mapping at %.0f MiB/s, as a decode here faulted them", mibs);
            else if (from == From::Probe)
                std::snprintf(b, sizeof(b),
                              "copied out of the model's mapping at %.0f MiB/s, as the storage probe copied them",
                              mibs);
            else
                std::snprintf(b, sizeof(b),
                              "copied out of the model's mapping, priced at %.0f MiB/s on 1 lane (the copy's own rate "
                              "unmeasured)",
                              mibs);
            break;
        }
        return b;
    }
};

// cost_model.cpp
MissRead miss_read(const HardwareProfile & hw, const ComputeDevice & dev, uint32_t slice, int fill_lanes);
double expert_share_at(const ModelProfile & model, uint64_t bytes);
const char * expert_share_source(const ModelProfile & model);
double fitter_decode_ceiling(const Planning & s, uint64_t host_expert_bytes);
double fitter_decode_ceiling(const Planning & s);
double device_cache_decode_seconds(const Planning & s, const ComputeDevice & dev, uint64_t cache_bytes);
double host_expert_flash_seconds(const Planning & s, uint64_t host_expert_bytes, double device_hit);
double prompt_gather_seconds(const ComputeDevice & dev, uint64_t off_device);
DeviceStepCost device_step_cost(
    const HardwareProfile & hw, const ModelProfile & m, const ComputeDevice & dev, MissPath path, int fill_lanes = -1);
double tokens_per_verify(double alpha, int draft);
double accept_alpha(double share, int draft);
StepRates step_rates(const RunConfig & c, const HardwareProfile & hw, const ModelProfile & m);
double step_seconds(const StepRates & r, const ModelProfile & m, uint32_t width, uint64_t cache);
std::vector<const ComputeDevice *> draft_devices(const HardwareProfile & hw);
double draft_pass_seconds(const HardwareProfile & hw,
                          const ModelProfile & m,
                          const SpecConfig & spec,
                          const ComputeDevice * dev,
                          uint64_t weights,
                          int draft,
                          bool * known = nullptr);

// rule_device_tier.cpp
const ComputeDevice * device_tier_device(const Planning & s, std::string & why);
void choose_device_tier(Planning & s);

// rule_draft_home.cpp
std::vector<DraftOption> draft_options(const ModelProfile & m);
uint64_t
draft_device_bytes(const RunConfig & c, const ModelProfile & m, const Placement & pl, int draft, uint64_t file_weights);
uint64_t cache_for_one_card(const Placement & pl, const std::string & dev, uint64_t bytes);
void place_draft_file(Planning & s);

// rule_expert_staging.cpp
void choose_expert_staging(Planning & s);
void choose_device_cache_cpu_share(Planning & s);

// rule_layers_home.cpp
std::string home_reason(const Planning::LayersHome & h, const std::string & outcome);
void price_layers_home(Planning & s);

// rule_residency.cpp
bool declines_unplannable(Planning & s);
void size_budget(Planning & s);
uint64_t host_fixed_of(const Placement & placement);
uint64_t mappable_host_tables(const Planning & s);
Regime residency_regime(Planning & s);
void classify_regime(Planning & s);
void apply_placement(Planning & s);
void note_regime(Planning & s);
bool declines_residency(Planning & s);

// rule_graph_width.cpp
bool card_holds_model(const Planning & s);
void choose_graph_width(Planning & s);
// What a request takes on a dense model split between cards and the host as `pl` places it, in seconds;
// 0 where a rate it is priced from was not measured.
double
dense_split_seconds(const Placement & pl, const HardwareProfile & hw, const ModelProfile & m, const RequestMix & mix);
uint32_t prefill_width_bound(const Planning & s);
void bound_prefill_width(Planning & s);
void cap_failed_width(Plan & p, const ModelProfile & model, const PlanRequest & req);

// rule_shared_device.cpp
void choose_shared_device(Planning & s, uint64_t resident);
void choose_shared_device_dense(Planning & s);
void back_with_cores(Plan & p, bool whole_on_shared_device);
Plan shared_device_cache(Plan p,
                         const RunConfig & base,
                         const HardwareProfile & hw,
                         const ModelProfile & m,
                         const Placement & projected,
                         const PlanRequest & req,
                         const PlannerPolicy & pol);

// rule_devices.cpp
DeviceSurvey survey_devices(const HardwareProfile & hw);
void note_extra_offload(Planning & s, const DeviceSurvey & v);
void note_expert_compute(Planning & s, const DeviceSurvey & v);
bool leave_out_failed_devices(Planning & s);
void choose_devices(Planning & s);
void note_unused_named_devices(Plan & p, const HardwareProfile & hw, const PlanRequest & req);
// Where the plan put layers on devices: which of them write the answer, and how many layers each holds,
// said on the two settings that choose it, for whichever rule placed them.
void note_layers_home(Plan & p, const PlanRequest & req);
void note_shared_pool(Planning & s);

// rule_ledger.cpp
bool choose_dense_policy(Planning & s);
uint64_t dense_pending_bytes(const Planning & s);
ModelProfile host_model(const Planning & s);
void calibrate_decode_cost(Planning & s);
AllocationInputs ledger_inputs(const Planning & s, uint64_t dense_pending);

// rule_prefill.cpp
bool stream_priced(const Allocation & a);
Allocation plan_prefill(Planning & s, AllocationInputs & ai);

// rule_cache.cpp
void settle_dense_pin(Planning & s, bool pin_candidate, const Allocation & alloc, const AllocationInputs & ai);
uint64_t unheld_table_bytes(const Planning & s, const Allocation & alloc);
void settle_mapped_tables(Planning & s, const Allocation & alloc);
void settle_cache_lock(Planning & s, const Allocation & alloc);
void charge_caller_cache(Planning & s);
void price_caller_cache(Planning & s, const AllocationInputs & ai);
void note_ledger(Planning & s, const Allocation & alloc);
std::string ledger_brief(const Ledger & l);
std::string ledger_reason(const Ledger & l);
void note_hit_curve(Planning & s, const Allocation & alloc);
bool size_cache(Planning & s, const Allocation & alloc);
void note_kv_budget(Planning & s);
void note_checkpoint_budget(Planning & s);

// rule_io_runtime.cpp
void choose_io_lanes(Planning & s);
void choose_direct_io(Planning & s);
void choose_release_mmap(Planning & s);
void disarm_lossy(Planning & s);
void choose_gate_mirror(Planning & s);
void note_overlap(Planning & s);

// rule_threads.cpp
void choose_threads(Planning & s);

// rule_spec.cpp
// The decode rate of the draft it armed, measured or priced: 0 where it armed none, or one with no price.
double choose_spec(Plan & p,
                   const RunConfig & base,
                   const HardwareProfile & hw,
                   const ModelProfile & m,
                   const Placement & projected,
                   const PlanRequest & req,
                   const PlannerPolicy & pol);
// What a configuration that drafts with the caller's draft decodes at, priced; 0 without a price.
double
drafting_rate(const RunConfig & c, const HardwareProfile & hw, const ModelProfile & m, const PlannerPolicy & pol);
// The device tier's side at its measurement, as this run would serve it: drafting where the caller typed a
// draft, or not. A plan made again with a draft of its own armed (price_draft_options) is no such run. 0 untimed.
double tier_side_tps(const RunConfig & c, const PlanRequest & req, const MeasuredKnobs & mk, bool cache);

// rule_cache_warm.cpp
void choose_record_unstreamed(Plan & p, const ModelProfile & m, const PlanRequest & req);
void choose_cache_warm(
    Plan & p, const HardwareProfile & hw, const ModelProfile & m, const PlanRequest & req, const PlannerPolicy & pol);

} // namespace plan_rules
} // namespace bmoe
