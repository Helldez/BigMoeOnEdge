// Which side of a decision fixed at load serves this machine's requests sooner, from each side's own
// timing of a model.
//
// A decision fixed at load (where a model runs, whether a device holds a cache of experts, whether a
// model drafts) has one answer only for a given request: its decoded tokens at each side's one-token
// rate, and its prompt at each side's rate as wide as a prompt is computed. The two rates do not move
// together: a processor with wide parallel units is slow one token at a time and fast on a wide graph,
// and the cores are the other way round; a draft speeds the decode and computes every prompt again in a
// context of its own; a device expert cache speeds the decode and reads the experts a wide pass needs
// from the host. So neither rate alone ranks two sides.
//
// One rule, used by the load that times both sides of a model (engine/device_answer.h) and by every
// plan made afterwards on what the loads recorded (planner.cpp). Two rules over two instruments gave
// opposite answers on the same machine: the load sent a model to the cores and the next plan sent it
// back.
//
// Pure policy: no backend, device, architecture, model or quantization appears here.
#pragma once

namespace bmoe {

// A side's speed on one model, in tokens per second; 0 where that rate was not measured.
struct SideRates {
    double decode_tps = 0.0; // one token at a time, as an answer is decoded
    double prompt_tps = 0.0; // a prompt's tokens, computed as wide as a prompt is
};

// The seconds a side takes per decoded token of a request: that token, plus the `prompt_per_token` prompt
// tokens a request brings with each decoded one where `with_prompt` and the side has a prompt rate. 0
// without a decode rate.
double request_seconds(const SideRates & side, double prompt_per_token, bool with_prompt);

// Two sides' costs on one request, per decoded token, as challenger_wins weighs them. The prompt is part
// of both only where both sides have a prompt rate and the request brings a prompt; otherwise the decode
// alone is. Where exactly one side's prompt rate is known and the request brings a prompt, the decode's
// verdict may be the wrong one, and only that other side's load can time its prompt: `prompt_untimed`
// names it, and only where serving it once could change the verdict, that is where its decode alone,
// its prompt costing nothing, would still win. A side that loses on its decode alone loses whatever its
// prompt costs, and is never served to find out.
struct RequestCosts {
    bool prompts = false;
    double in_force_s = 0.0, challenger_s = 0.0; // 0 for a side without a decode rate
    enum class Untimed { none, in_force, challenger };
    Untimed prompt_untimed = Untimed::none;
};
RequestCosts
request_costs(const SideRates & in_force, const SideRates & challenger, double prompt_per_token, double margin);

// A request's cost on each side, per decoded token, weighed by request_costs and challenger_wins.
struct SideWeighing {
    bool weighed = false;      // both sides had a decode rate
    bool cores_sooner = false; // the cores serve a request faster than the device by the margin
    double device_s = 0.0, cores_s = 0.0;
};

// The device is the side in force: the cores take the model only where a request is shorter there by
// `margin` (a fraction; below 0 it is 0), because a reopening is paid for and a few tokens' timing is
// not a whole answer's (challenger_wins).
SideWeighing weigh_sides(const SideRates & device, const SideRates & cores, double prompt_per_token, double margin);

// One side of a decision fixed at load, as a plan weighs it: what serving with it costs, in seconds
// (per token or per request: one unit per decision), at its measurement where a load timed it and at
// its price otherwise, 0 where it is neither; and whether loads with it failed to open here as often as
// a plan lets a side fail (MeasuredKnobs::unviable_max).
struct SideCost {
    double seconds = 0.0;
    bool lost = false;
};

// Whether `challenger` takes over from the side `in_force`: the one rule every decision fixed at load
// settles by (the device tier, the graph width, the shared-memory device, the experts' copy, the
// draft). A side that failed to open here never takes over, and a side in force that did gives way to
// one that did not; where both failed the side in force stands, as there is nothing surer to open.
// Otherwise the challenger takes over only where both sides cost something and it is cheaper past
// `margin` (a fraction; below 0 it is 0), so the same figures weighed again on the next load do not
// swing the decision on a few percent. A decision with no side in force (two prices, neither served
// yet) passes a margin of 0, and the cheaper side wins.
bool challenger_wins(const SideCost & in_force, const SideCost & challenger, double margin);

} // namespace bmoe
