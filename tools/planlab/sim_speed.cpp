#include "sim_speed.h"

#include "bmoe/allocate.h"
#include "bmoe/measured_knobs.h"
#include "bmoe/placement.h"
#include "bmoe/planner.h"
#include "bmoe/routing.h"

#include <algorithm>
#include <cmath>
#include <regex>
#include <set>
#include <string>

namespace bmoe {

namespace {

constexpr double k_gib = 1024.0 * 1024.0 * 1024.0;

double seconds(double bytes, double gibs) {
    return gibs > 0.0 ? bytes / k_gib / gibs : NAN;
}

// The layers whose routed experts a buffer-type override keeps on the host: the fitter writes one
// pattern per layer, `blk\.N\.` and the expert tensors' names (tensor_names.h is the engine's parser;
// the tool reads only the index the fitter put in front).
std::set<uint32_t> host_expert_layers(const std::vector<std::string> & overrides) {
    static const std::regex blk(R"(blk\\+\.(\d+)\\+\.)");
    std::set<uint32_t> out;
    for (const std::string & p : overrides) {
        if (p.find("exps") == std::string::npos) continue;
        std::smatch m;
        if (std::regex_search(p, m, blk)) out.insert((uint32_t) std::stoul(m[1].str()));
    }
    return out;
}

// What a verify yields, as the planner prices it (planner.cpp, draft pricing): each drafted position
// accepted with probability `alpha` given the ones before it, so 1 + alpha + ... + alpha^draft tokens.
double tokens_per_verify(double alpha, int draft) {
    double sum = 1.0, term = 1.0;
    for (int i = 0; i < draft; ++i)
        sum += (term *= alpha);
    return sum;
}
// The per-position acceptance that gives `share` of `draft` drafted tokens accepted on average.
double accept_alpha(double share, int draft) {
    if (draft <= 0) return 0.0;
    share = std::clamp(share, 0.0, 1.0);
    double lo = 0.0, hi = 1.0;
    for (int i = 0; i < 40; ++i) {
        const double mid = 0.5 * (lo + hi);
        ((tokens_per_verify(mid, draft) - 1.0) / draft < share ? lo : hi) = mid;
    }
    return 0.5 * (lo + hi);
}

// One decode step `width` positions wide: a token (1) or a verify (1 + draft). The weights are read
// once a step whatever its width; the experts are the union its positions route to, from the model's
// routing record replayed at that width (ModelProfile::verify_curves) where one was given, else bounded
// by `width` tokens' experts.
DecodeEstimate step_estimate(const Plan & plan, const HardwareProfile & hw, const ModelProfile & model, uint32_t width);

} // namespace

DecodeEstimate estimate_decode(const Plan & plan,
                               const HardwareProfile & hw,
                               const ModelProfile & model,
                               const Placement & placement) {
    (void) placement;
    const SpecConfig & spec = plan.config.spec;
    if (!spec.uses_driver()) return step_estimate(plan, hw, model, 1);
    // A draft armed: a verify of 1 + draft positions and the draft's own pass, over the tokens a verify
    // yields at the acceptance a load measured, or the planner's prior where none did.
    const int d = std::max(1, spec.draft_max);
    const DecodeEstimate token = step_estimate(plan, hw, model, 1);
    DecodeEstimate verify = step_estimate(plan, hw, model, (uint32_t) (1 + d));
    if (!verify.why.empty() || token.seconds <= 0.0) return verify.why.empty() ? token : verify;
    const MeasuredKnobs & mk = model.knobs;
    const PlannerPolicy pol;
    const bool head = spec.is_mtp();
    const double share = head ? mk.spec_accept : mk.drafter_accept;
    const int share_at = head ? mk.spec_draft : mk.drafter_draft;
    const double alpha =
        share_at > 0 ? accept_alpha(share, share_at) : accept_alpha((double) pol.draft_accept_prior, pol.draft_tokens);
    verify.draft_accept_measured = share_at > 0;
    double draft_s = 0.0;
    if (head) {
        // The head is one more block a drafted token: a layer's share of a token's step.
        draft_s = d * token.seconds / std::max<uint32_t>(1, model.n_layer);
    } else if (const double t = drafter_pass(mk, spec.drafter_on_devices, d); t > 0.0) {
        draft_s = t;
    } else {
        // A draft model's weights read once, or computed once per position, the slower, where it runs.
        constexpr double gib = 1024.0 * 1024.0 * 1024.0;
        const ComputeDevice * dev = nullptr;
        if (spec.drafter_on_devices)
            for (const ComputeDevice & x : hw.devices)
                if (!x.is_cpu && x.usable != Tri::No && (spec.draft_device.empty() || x.name == spec.draft_device)) {
                    dev = &x;
                    break;
                }
        const double read = dev ? dense_rates(hw, *dev).device : hw.host_dense_rate();
        const double wide = dev ? dev->wide_matmul_gibs : hw.host_wide_matmul_gibs;
        const double bytes = (double) model.drafter.bytes;
        draft_s = std::max(read > 0.0 ? bytes / (read * gib) : 0.0, wide > 0.0 ? bytes * (1 + d) / (wide * gib) : 0.0);
    }
    const double tokens = tokens_per_verify(alpha, d);
    DecodeEstimate e = verify;
    e.parts.clear();
    for (const auto & [name, sec] : verify.parts)
        e.parts.emplace_back(name + " (verify of " + std::to_string(1 + d) + ")", sec / tokens);
    e.parts.emplace_back(head ? "the MTP head's passes" : "the draft model's pass", draft_s / tokens);
    e.seconds = 0.0;
    for (const auto & p : e.parts)
        e.seconds += p.second;
    e.draft = d;
    e.tokens_per_verify = tokens;
    e.no_draft_seconds = token.seconds;
    return e;
}

namespace {

DecodeEstimate
step_estimate(const Plan & plan, const HardwareProfile & hw, const ModelProfile & model, uint32_t width) {
    DecodeEstimate e;
    const RunConfig & c = plan.config;
    const uint32_t L = model.n_layer;
    const uint32_t M = model.n_moe_layer ? model.n_moe_layer : L;
    if (L == 0) {
        e.why = "the model's layer count is unknown";
        return e;
    }
    auto part = [&e](const std::string & name, double s) {
        if (std::isnan(s)) {
            e.why = "the rate for " + name + " is unmeasured";
            return;
        }
        if (s > 0.0) e.parts.emplace_back(name, s);
    };

    // The cards that hold layers, with how many each: the plan's split, else all on the first card.
    std::vector<std::pair<const ComputeDevice *, int>> cards;
    // The slots as llama.cpp assigns them (the planner's own rule, bmoe/placement.h): the output first,
    // then an MTP head's blocks, then the blocks downwards, so the cards hold the top blocks.
    const LayerSlots ls = layer_slots(c.n_gpu_layers, model);
    const int on_cards = (int) ls.on_device;
    for (const auto & [name, n] : c.device_split)
        for (const ComputeDevice & d : hw.devices)
            if (d.name == name && !d.is_cpu) cards.emplace_back(&d, n);
    if (cards.empty() && on_cards > 0)
        for (const ComputeDevice & d : hw.devices)
            if (!d.is_cpu && d.usable != Tri::No) {
                cards.emplace_back(&d, on_cards);
                break;
            }
    const bool shared_pool = !cards.empty() && !cards.front().first->has_own_memory();
    const int card_layers = cards.empty() || shared_pool ? 0 : (int) (L - ls.host_blocks());
    const uint32_t first_card_block = L - (uint32_t) card_layers;

    // A token's bytes by group.
    const double dense_tok = (double) model.group(WeightGroup::Attention).bytes_per_token +
                             (double) model.group(WeightGroup::DenseFfn).bytes_per_token +
                             (double) model.group(WeightGroup::Other).bytes_per_token;
    const double output_tok = (double) model.group(WeightGroup::Output).bytes_per_token;
    // A verify reads the union of its positions' experts: replayed from the routing where a record of
    // it was given at this width, else bounded by that many tokens' worth.
    const VerifyCurve * vcurve = nullptr;
    for (const VerifyCurve & v : model.verify_curves)
        if (width > 1 && v.width == width) vcurve = &v;
    const double experts_one = (double) model.group(WeightGroup::Experts).bytes_per_token;
    const double experts_tok = width <= 1 ? experts_one
                               : vcurve   ? (double) vcurve->bytes_per_step
                                          : experts_one * (double) width;
    if (width > 1 && !vcurve) e.verify_bounded = true;

    // ── the dense part ──
    const double host_dense = hw.host_dense_rate();
    for (const auto & [d, n] : cards)
        if (!shared_pool)
            part("dense on " + d->name, seconds(dense_tok * std::min(n, (int) L) / L, dense_rates(hw, *d).device));
    part("dense on the host", seconds(dense_tok * (double) (L - card_layers) / L, host_dense));
    const bool output_on_card = !shared_pool && ls.output_on_device() && !cards.empty();
    part("output", seconds(output_tok, output_on_card ? dense_rates(hw, *cards.back().first).device : host_dense));

    // ── the experts ──
    std::set<uint32_t> host_layers = host_expert_layers(c.buft_overrides);
    for (uint32_t i = 0; i < first_card_block; ++i)
        host_layers.insert(i);
    const double host_share = std::min(1.0, (double) host_layers.size() / (double) M);
    const ComputeDevice * slowest = nullptr;
    for (const auto & [d, n] : cards)
        if (!slowest || expert_rates(hw, *d).device < expert_rates(hw, *slowest).device) slowest = d;
    if (slowest && !shared_pool && host_share < 1.0)
        part("experts on the cards", seconds(experts_tok * (1.0 - host_share), expert_rates(hw, *slowest).device));

    const double host_experts_tok = experts_tok * host_share;
    const uint64_t dcache = (uint64_t) std::max(0, c.moe.device_cache_mb) << 20;
    HitCurve prior;
    if (host_experts_tok > 0.0 && dcache > 0 && slowest && !shared_pool) {
        // The cache's share of the host's experts: the model's own routing replayed at its size where a
        // record of it was given, else the fraction of those experts it holds.
        // A model with no routing of its own is credited the prior in token cycles, as the planner
        // credits it (prior_hit_curve, bmoe/routing.h): the share of the set held is far below what a
        // cache of a skewed router serves, and pricing on it halved the estimate of every such card.
        const uint64_t host_expert_bytes = (uint64_t) ((double) model.expert_bytes * host_share);
        const HitCurve & curve = vcurve && vcurve->curve.credited() ? vcurve->curve
                                 : model.hit_curve.credited()
                                     ? model.hit_curve
                                     : (prior = prior_hit_curve(model.expert_bytes, model.token_cycle_bytes));
        double hit = 0.0;
        if (curve.credited()) {
            hit = curve.hit_share((uint64_t) ((double) dcache / std::max(host_share, 1e-9)));
            e.hit_from_routing = curve.measured;
            e.hit_from_prior = curve.prior;
        } else if (host_expert_bytes > 0) {
            hit = std::min(1.0, (double) dcache / (double) host_expert_bytes);
        }
        e.device_cache_hit = hit;
        const double dev = expert_rates(hw, *slowest).device;
        const double up = !c.moe.expert_host_buffer.empty() && slowest->upload_host_buffer_gibs > 0.0
                              ? slowest->upload_host_buffer_gibs
                              : slowest->upload_gibs;
        const double miss_tok = host_experts_tok * (1.0 - hit);
        part("device cache hits", seconds(host_experts_tok * hit, dev));
        if (c.moe.enabled && miss_tok > 0.0) {
            // Streamed: a miss is fetched from the RAM cache before it is uploaded, and from flash where
            // that misses too. The RAM cache holds what the device cache holds and more, so the share of
            // the device's misses it serves is what its larger size adds over the device's.
            const uint64_t ram = (uint64_t) std::max(0, c.moe.cache_mb) << 20;
            double ram_hit = 0.0;
            if (curve.credited()) {
                const double h_ram = curve.hit_share((uint64_t) ((double) ram / std::max(host_share, 1e-9)));
                ram_hit = hit < 1.0 ? std::clamp((h_ram - hit) / (1.0 - hit), 0.0, 1.0) : 1.0;
            } else if (host_expert_bytes > dcache) {
                ram_hit =
                    std::min(1.0, (double) (ram > dcache ? ram - dcache : 0) / (double) (host_expert_bytes - dcache));
            }
            const double flash = hw.storage.rate_at((uint32_t) model.expert_slice_bytes, (uint32_t) c.moe.io_threads);
            part("device cache misses read from flash",
                 flash > 0.0 ? miss_tok * (1.0 - ram_hit) / (flash * 1024.0 * 1024.0) : NAN);
        }
        const double share = c.moe.device_cache_cpu_share;
        if (share > 0.0) {
            const double on_card = seconds(miss_tok * (1.0 - share), up) + seconds(miss_tok * (1.0 - share), dev);
            const double on_host = seconds(miss_tok * share, hw.host_expert_rate());
            part("device cache misses (card and host side by side)", std::max(on_card, on_host));
            part("host hops", (double) M * slowest->host_hop_seconds);
        } else {
            part("device cache misses uploaded", seconds(miss_tok, up));
            part("device cache misses computed", seconds(miss_tok, dev));
        }
    } else if (host_experts_tok > 0.0) {
        if (c.moe.enabled) {
            // Streamed: the cost model's own price of the host's experts (RAM cache hits, flash reads).
            part("experts streamed (the cost model's price)",
                 plan.allocation.at(WeightGroup::Experts).seconds_per_token * experts_tok / std::max(experts_one, 1.0));
        } else {
            part("experts on the host", seconds(host_experts_tok, hw.host_expert_rate()));
        }
        // A card layer whose experts the host computes crosses to the host and back.
        if (slowest && !shared_pool) {
            uint32_t crossing_layers = 0;
            for (uint32_t i : host_layers)
                if (i >= first_card_block) ++crossing_layers;
            part("crossings", 2.0 * crossing_layers * slowest->split_seconds);
        }
    }

    if (!e.why.empty()) {
        e.parts.clear();
        return e;
    }
    for (const auto & p : e.parts)
        e.seconds += p.second;
    return e;
}

} // namespace

} // namespace bmoe
