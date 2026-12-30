#include "bmoe/serving_side.h"

#include <algorithm>

namespace bmoe {

double request_seconds(const SideRates & side, double prompt_per_token, bool with_prompt) {
    if (!(side.decode_tps > 0.0)) return 0.0;
    const bool prompt = with_prompt && prompt_per_token > 0.0 && side.prompt_tps > 0.0;
    return 1.0 / side.decode_tps + (prompt ? prompt_per_token / side.prompt_tps : 0.0);
}

bool prompt_lengths_alike(const SideRates & a, const SideRates & b) {
    if (a.prompt_at <= 0.0 || b.prompt_at <= 0.0) return a.prompt_at <= 0.0 && b.prompt_at <= 0.0;
    return std::max(a.prompt_at, b.prompt_at) <= prompt_length_span * std::min(a.prompt_at, b.prompt_at);
}

bool prompt_rate_answers(const SideRates & side, double request_prompt) {
    if (side.prompt_at <= 0.0 || request_prompt <= 0.0) return true;
    return std::max(side.prompt_at, request_prompt) <= prompt_length_span * std::min(side.prompt_at, request_prompt);
}

RequestCosts request_costs(const SideRates & in_force,
                           const SideRates & challenger,
                           double prompt_per_token,
                           double request_prompt) {
    RequestCosts c;
    c.prompts = prompt_per_token > 0.0 && in_force.prompt_tps > 0.0 && challenger.prompt_tps > 0.0 &&
                prompt_lengths_alike(in_force, challenger) && prompt_rate_answers(in_force, request_prompt) &&
                prompt_rate_answers(challenger, request_prompt);
    c.in_force_s = request_seconds(in_force, prompt_per_token, c.prompts);
    c.challenger_s = request_seconds(challenger, prompt_per_token, c.prompts);
    return c;
}

double prompt_lag_seconds(double weights_gib, double in_force_gibs, double challenger_gibs) {
    if (!(weights_gib > 0.0) || !(in_force_gibs > 0.0) || !(challenger_gibs > 0.0)) return 0.0;
    return std::max(0.0, weights_gib / challenger_gibs - weights_gib / in_force_gibs);
}

RequestCosts add_prompt_lag(RequestCosts costs, double lag_s, double prompt_per_token) {
    if (costs.prompts || !(costs.challenger_s > 0.0) || !(lag_s > 0.0) || !(prompt_per_token > 0.0)) return costs;
    costs.prompt_lag_s = lag_s * prompt_per_token;
    costs.challenger_s += costs.prompt_lag_s;
    return costs;
}

SideWeighing weigh_sides(const SideRates & device, const SideRates & cores, double prompt_per_token, double margin) {
    SideWeighing w;
    if (!(device.decode_tps > 0.0) || !(cores.decode_tps > 0.0)) return w;
    const RequestCosts c = request_costs(device, cores, prompt_per_token);
    w.weighed = true;
    w.device_s = c.in_force_s;
    w.cores_s = c.challenger_s;
    w.cores_sooner = challenger_wins({w.device_s, false}, {w.cores_s, false}, margin);
    return w;
}

bool challenger_wins(const SideCost & in_force, const SideCost & challenger, double margin) {
    if (challenger.lost) return false;
    if (in_force.lost) return true;
    return in_force.seconds > 0.0 && challenger.seconds > 0.0 &&
           in_force.seconds > challenger.seconds * (1.0 + std::max(margin, 0.0));
}

} // namespace bmoe
