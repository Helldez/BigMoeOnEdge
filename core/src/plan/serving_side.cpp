#include "bmoe/serving_side.h"

#include <algorithm>

namespace bmoe {

SideWeighing weigh_sides(const SideRates & device, const SideRates & cores, double prompt_per_token, double margin) {
    SideWeighing w;
    if (!(device.decode_tps > 0.0) || !(cores.decode_tps > 0.0)) return w;
    const bool prompts = prompt_per_token > 0.0 && device.prompt_tps > 0.0 && cores.prompt_tps > 0.0;
    const auto request_s = [&](const SideRates & r) {
        return 1.0 / r.decode_tps + (prompts ? prompt_per_token / r.prompt_tps : 0.0);
    };
    w.weighed = true;
    w.device_s = request_s(device);
    w.cores_s = request_s(cores);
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
