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
    // The prompt length `prompt_tps` was measured at, in tokens; 0 where the two sides of a weighing were
    // timed on the same prompt (the device answer check), so their lengths are equal by construction.
    double prompt_at = 0.0;
};

// How far apart, as a ratio, the prompt lengths two sides' prompt rates were measured at may be for the
// two rates to be compared. A prompt's rate grows with its length (each pass's fixed cost is spread
// over more tokens), so a side timed on a 40-token prompt and another on a 4612-token one are not
// ranked by their rates: on a rented 16 GB card a device cache timed at 40 tokens read 63 tok/s against
// the fitter's 571 at 4612, where the cache computed that same 4612-token prompt at 1890. A factor of 2
// is one doubling of the length, the step a prompt's rate is read at on either side of it.
constexpr double prompt_length_span = 2.0;

// Whether two sides' prompt rates were measured on prompts long enough alike to be compared
// (prompt_length_span): both on the same prompt (prompt_at 0 on both), or both at a known length within
// the span of each other. A side whose length is unknown beside one whose length is known is not.
bool prompt_lengths_alike(const SideRates & a, const SideRates & b);

// Whether a side's prompt rate answers for the prompts a request brings, `request_prompt` tokens on average:
// measured at a length within prompt_length_span of it, or on the weighing's own prompt (prompt_at 0), or
// where the request's length is unknown (0). A rate timed on the 44-token prompts of a rented card's first
// answers said nothing of a 2857-token one, which the default mix put in every request: weighed there, a head
// that decoded 306 tok/s against 168 without was turned off as a request 0.96x as long with it (#887).
bool prompt_rate_answers(const SideRates & side, double request_prompt);

// The seconds a side takes per decoded token of a request: that token, plus the `prompt_per_token` prompt
// tokens a request brings with each decoded one where `with_prompt` and the side has a prompt rate. 0
// without a decode rate.
double request_seconds(const SideRates & side, double prompt_per_token, bool with_prompt);

// Two sides' costs on one request, per decoded token, as challenger_wins weighs them. The prompt is part
// of both only where the request brings a prompt and both sides have a prompt rate measured on prompts
// alike in length (prompt_lengths_alike) and alike to the request's own (`request_prompt` tokens,
// prompt_rate_answers; 0 where unknown); otherwise the decode alone is, as no plan opens a load only to
// time a side's prompt.
struct RequestCosts {
    bool prompts = false;
    double in_force_s = 0.0, challenger_s = 0.0; // 0 for a side without a decode rate
    // What the challenger's prompt adds per decoded token where the loads timed no two prompts to weigh
    // (add_prompt_lag); 0 where they did, or where its prompt is not the slower one.
    double prompt_lag_s = 0.0;
};
RequestCosts request_costs(const SideRates & in_force,
                           const SideRates & challenger,
                           double prompt_per_token,
                           double request_prompt = 0.0);

// How much longer a prompt token takes on the challenger than on the side in force, in seconds, from what a
// probe measured of the processor that computes the prompt on each: the weights a token applies over the
// rate each applies them at as wide as a prompt is. A price of the compute alone, so only the difference is
// read (what both sides do alike, reading the experts from the file above all, cancels), and only against
// the challenger: compute is the least a prompt can take, which rules a side out and never recommends it.
// 0 where the challenger is no slower, or a rate is unmeasured.
double prompt_lag_seconds(double weights_gib, double in_force_gibs, double challenger_gibs);

// The same costs with that lag on the challenger's side, for the `prompt_per_token` prompt tokens a request
// brings with each decoded one. Costs that already weigh both sides' timed prompts are left as they are.
//
// Without it a side no load had timed a prompt on was weighed on its decode alone: on a 12 GB phone the GPU
// was priced 1.5x the cores one token at a time and probed at 0.04x of them on a prompt, so a load served
// from it, and its first answers waited 40 seconds for a 48-token prompt.
RequestCosts add_prompt_lag(RequestCosts costs, double lag_s, double prompt_per_token);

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
