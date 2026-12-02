#include "bmoe/serving_side.h"

#include <algorithm>

namespace bmoe {

double request_seconds(const SideRates & side, double prompt_per_token, bool with_prompt) {
    if (!(side.decode_tps > 0.0)) return 0.0;
    const bool prompt = with_prompt && prompt_per_token > 0.0 && side.prompt_tps > 0.0;
    return 1.0 / side.decode_tps + (prompt ? prompt_per_token / side.prompt_tps : 0.0);
}

RequestCosts
request_costs(const SideRates & in_force, const SideRates & challenger, double prompt_per_token, double margin) {
    RequestCosts c;
    const bool asks = prompt_per_token > 0.0;
    const bool in_known = in_force.prompt_tps > 0.0, ch_known = challenger.prompt_tps > 0.0;
    c.prompts = asks && in_known && ch_known;
    c.in_force_s = request_seconds(in_force, prompt_per_token, c.prompts);
    c.challenger_s = request_seconds(challenger, prompt_per_token, c.prompts);
    if (!asks || c.prompts || in_known == ch_known || !(c.in_force_s > 0.0) || !(c.challenger_s > 0.0)) return c;
    // One prompt rate known. The side the decode chose is served either way and times its own prompt;
    // the other is served once only where its decode alone, its prompt free, would win against the
    // chosen side's whole request.
    const double in_floor = request_seconds(in_force, 0.0, false);
    const double ch_floor = request_seconds(challenger, 0.0, false);
    const double in_full = request_seconds(in_force, prompt_per_token, true);
    const double ch_full = request_seconds(challenger, prompt_per_token, true);
    const bool decode_moves = challenger_wins({c.in_force_s, false}, {c.challenger_s, false}, margin);
    if (!decode_moves && in_known && challenger_wins({in_full, false}, {ch_floor, false}, margin))
        c.prompt_untimed = RequestCosts::Untimed::challenger;
    else if (decode_moves && ch_known && !challenger_wins({in_floor, false}, {ch_full, false}, margin))
        c.prompt_untimed = RequestCosts::Untimed::in_force;
    return c;
}

SideWeighing weigh_sides(const SideRates & device, const SideRates & cores, double prompt_per_token, double margin) {
    SideWeighing w;
    if (!(device.decode_tps > 0.0) || !(cores.decode_tps > 0.0)) return w;
    const RequestCosts c = request_costs(device, cores, prompt_per_token, margin);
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
