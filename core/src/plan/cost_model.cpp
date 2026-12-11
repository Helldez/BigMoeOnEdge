// What a token costs where it is computed: the decode's ceilings, a device expert cache's step, the
// host's flash reads, a prompt's gather, a draft's verify and its pass. The rules compare sides on these
// prices; none of them decides anything. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

// ── device memory as a tier of the expert cache (docs/measured-planning.md, Step 4) ──
// The same rule as flash and RAM, one level up: the experts used most live in the memory of the
// processor that computes them fastest. The capacity fitter fills a device by capacity, not by use:
// once the dense part of every layer is there, it gives the memory left to whole layers' experts,
// front to back, and the layers it could not fit keep their experts on the host, where every token
// waits for them. Where a device with memory of its own computes the model's experts faster than the
// host, those same bytes hold a cache of the experts used most, from every layer, computed on the
// device; a miss is uploaded from where the host holds it, as a miss in RAM is read from flash. The
// cache fills from use, so it needs no record of the routing to be right; a record says how much of
// a token it serves.
//
// Measured once both ways on a 24 GB card, Qwen3.8-Flash-Next 125B: 63-81 tok/s from the cache
// against 28-47 for the fitter's layers, where a price of the two (the cache's misses at the
// measured upload rate against the host's compute) had called them a tie and kept the layers.

// The share of a token's routed bytes a cache of `bytes` serves: from this model's own routing where
// a record of it was replayed (Step 1), else from the prior in token cycles (prior_hit_curve), else
// the fraction of the expert set it holds.
double expert_share_at(const ModelProfile & model, uint64_t bytes) {
    if (model.hit_curve.credited()) return model.hit_curve.hit_share(bytes);
    if (model.expert_bytes == 0) return 0.0;
    return std::min(1.0, (double) bytes / (double) model.expert_bytes);
}

// Where expert_share_at's figure came from, as a rationale says it.
const char * expert_share_source(const ModelProfile & model) {
    return model.hit_curve.measured ? "from this model's own routing"
           : model.hit_curve.prior  ? "the prior in token cycles every model without a record is credited"
                                    : "the fraction of the expert set it holds";
}

// The fastest the capacity fitter's placement could decode on this machine, in tokens a second: the
// experts it left on the host at the host's expert rate, the rest of the experts and every other byte
// a token reads at the fastest device's rates, one after the other as a token computes them, and
// nothing for the crossings, the misses or any overhead. Called where every dense part is on the
// devices (choose_device_tier's precondition). 0 where a rate or the model's bytes per token is
// unknown: a ceiling that cannot be computed decides nothing. `host_expert_bytes` is what the placement
// leaves on the host: the fitter's own, or what a narrower graph would leave.
double fitter_decode_ceiling(const Planning & s, uint64_t host_expert_bytes) {
    const ModelProfile & m = s.model;
    const double experts_tok = (double) m.group(WeightGroup::Experts).bytes_per_token;
    if (experts_tok <= 0.0 || m.expert_bytes == 0) return 0.0;
    double rest_tok = 0.0;
    for (size_t g = 0; g < (size_t) WeightGroup::count; ++g)
        if ((WeightGroup) g != WeightGroup::Experts) rest_tok += (double) m.group((WeightGroup) g).bytes_per_token;
    double device_experts = 0.0, device_dense = 0.0;
    for (const ComputeDevice & d : s.hw.devices) {
        if (d.is_cpu || d.usable == Tri::No || !d.has_own_memory()) continue;
        device_experts = std::max(device_experts, expert_rates(s.hw, d).device);
        device_dense = std::max(device_dense, dense_rates(s.hw, d).device);
    }
    const double host_share = std::min(1.0, (double) host_expert_bytes / (double) m.expert_bytes);
    const double host_experts = s.hw.host_expert_rate();
    if (device_experts <= 0.0 || device_dense <= 0.0 || (host_share > 0.0 && host_experts <= 0.0)) return 0.0;
    constexpr double gib = 1024.0 * 1024.0 * 1024.0;
    const double seconds = (experts_tok * host_share / host_experts +
                            experts_tok * (1.0 - host_share) / device_experts + rest_tok / device_dense) /
                           gib;
    return seconds > 0.0 ? 1.0 / seconds : 0.0;
}

double fitter_decode_ceiling(const Planning & s) {
    return fitter_decode_ceiling(s, s.host_expert_bytes);
}

// What a decoded token costs with a cache of `cache_bytes` of experts on `dev`, in seconds, from the
// rates this machine measured: every other byte a token reads at the device's dense rate, the routed
// experts the cache serves at its expert rate, and each miss uploaded from the host and then computed
// there. The hits are the share of a token's routed bytes a cache that size serves, from this model's
// own routing where a record was replayed and the prior otherwise (expert_share_at). 0 where a rate
// or the model's bytes per token is unknown: a price that cannot be computed decides nothing.
double device_cache_decode_seconds(const Planning & s, const ComputeDevice & dev, uint64_t cache_bytes) {
    const ModelProfile & m = s.model;
    const RatePair experts = expert_rates(s.hw, dev);
    const double dense = dense_rates(s.hw, dev).device;
    const double upload = dev.upload_gibs > 0.0 ? dev.upload_gibs : dev.upload_host_buffer_gibs;
    const double routed = (double) m.group(WeightGroup::Experts).bytes_per_token;
    if (experts.device <= 0.0 || dense <= 0.0 || upload <= 0.0 || routed <= 0.0) return 0.0;
    double rest = 0.0;
    for (size_t g = 0; g < (size_t) WeightGroup::count; ++g)
        if ((WeightGroup) g != WeightGroup::Experts) rest += (double) m.group((WeightGroup) g).bytes_per_token;
    constexpr double gib = 1024.0 * 1024.0 * 1024.0;
    const double hit = std::clamp(expert_share_at(m, cache_bytes), 0.0, 1.0);
    const double miss = (1.0 - hit) * routed / gib;
    return rest / gib / dense + hit * routed / gib / experts.device + miss * (1.0 / upload + 1.0 / experts.device);
}

// What a decoded token waits on storage for the experts the host holds, in seconds. The two prices
// above are compute: where the experts the host is left with do not fit its memory they are streamed,
// and a token also reads from flash the routed bytes neither cache serves, at the rate this storage
// measured at the model's own slice size. `host_expert_bytes` is what the placement leaves on the
// host and `device_hit` the share of a token's routed bytes a device cache serves (0 without one);
// the host's RAM cache is what its memory holds of them, and the two caches keep the same hottest
// experts, so what misses the larger of the two is what flash is read for. Left out, a placement that
// streams was priced as if it did not: measured on an 8 GB card with a model twice the host's memory,
// the fitter's placement priced at 11 tok/s decoded at 3.5, and a 284B model on two 16 GB cards at 2.3
// to 6.5 against 16. 0 where everything fits or the storage rate is unmeasured.
double host_expert_flash_seconds(const Planning & s, uint64_t host_expert_bytes, double device_hit) {
    const ModelProfile & m = s.model;
    const double routed = (double) m.group(WeightGroup::Experts).bytes_per_token;
    if (routed <= 0.0 || m.expert_bytes == 0 || host_expert_bytes == 0) return 0.0;
    const uint64_t holdable = budget_bytes(s.hw), margin = margin_bytes(s.hw, s.pol);
    const uint64_t ram = holdable > margin ? holdable - margin : 0;
    if (host_expert_bytes <= ram) return 0.0;
    const uint32_t slice = (uint32_t) m.expert_slice_bytes;
    const uint32_t lanes = slice ? s.hw.storage.best_lanes(slice) : 0;
    const double mibs = slice && lanes ? s.hw.storage.rate_at(slice, lanes) : 0.0;
    if (mibs <= 0.0) return 0.0;
    // The RAM cache holds `ram` of the host's experts: its share of the whole set's curve.
    const double scaled = (double) ram * (double) m.expert_bytes / (double) host_expert_bytes;
    const double ram_hit = std::clamp(expert_share_at(m, (uint64_t) scaled), 0.0, 1.0);
    const double miss = 1.0 - std::max(ram_hit, std::clamp(device_hit, 0.0, 1.0));
    const double host_share = std::min(1.0, (double) host_expert_bytes / (double) m.expert_bytes);
    return miss * routed * host_share / (1024.0 * 1024.0) / mibs;
}

// What gathering a prompt's experts costs a pass, in seconds: a pass as wide as a prompt routes nearly
// every expert, so each one computes on the device the experts that are not held there, uploaded from
// the host at the rate this machine measured. `off_device` is those bytes: everything past the device
// cache, or the experts the fitter left on the host. It is what a narrower graph pays more than once
// for a long prompt. Measured on rented cards, a 4.6k-token prompt in three 2048-token passes against
// one: 1.3 s a pass more on an 8 GB card with 13 GB of a model's experts off it, 0.44 s on a 12 GB
// card with 9.5 GB, 25 s on two 16 GB cards with some 50 GB of a 284B model's. 0 where the upload
// rate is unmeasured.
double prompt_gather_seconds(const ComputeDevice & dev, uint64_t off_device) {
    const double upload = dev.upload_gibs > 0.0 ? dev.upload_gibs : dev.upload_host_buffer_gibs;
    return upload > 0.0 ? (double) off_device / (1024.0 * 1024.0 * 1024.0) / upload : 0.0;
}

// ── what a draft is priced at ──
// Tokens a verify yields where each drafted position is accepted with probability `alpha` given the ones
// before it were: 1 + alpha + ... + alpha^draft.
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

StepRates step_rates(const RunConfig & c, const HardwareProfile & hw, const ModelProfile & m) {
    StepRates r;
    constexpr double gib = 1024.0 * 1024.0 * 1024.0, mib_b = 1024.0 * 1024.0;
    double rest = 0.0;
    for (size_t g = 0; g < (size_t) WeightGroup::count; ++g)
        if ((WeightGroup) g != WeightGroup::Experts) rest += (double) m.group((WeightGroup) g).bytes_per_token;
    const ComputeDevice * dev = nullptr;
    for (const ComputeDevice & d : hw.devices) {
        if (d.is_cpu || d.usable == Tri::No) continue;
        bool named = c.device_split.empty();
        for (const auto & e : c.device_split)
            named = named || e.first == d.name;
        if (named) {
            dev = &d;
            break;
        }
    }
    if (c.moe.device_cache_mb > 0) {
        if (!dev) return r;
        const double ex = expert_rates(hw, *dev).device, dn = dense_rates(hw, *dev).device;
        double miss = 0.0;
        if (dev->reads_host_memory()) {
            const uint32_t slice = (uint32_t) m.expert_slice_bytes;
            const uint32_t lanes = c.moe.device_cache_fill_lanes > 0 ? (uint32_t) c.moe.device_cache_fill_lanes
                                                                     : hw.storage.best_lanes(slice);
            const double flash = slice && lanes ? hw.storage.rate_at(slice, lanes) : 0.0;
            if (flash <= 0.0) return r;
            miss = 1.0 / (flash * mib_b);
        } else {
            if (dev->upload_gibs <= 0.0) return r;
            miss = 1.0 / (dev->upload_gibs * gib); // the host holds or streams it: the link is the floor
        }
        if (ex <= 0.0 || dn <= 0.0) return r;
        r.rest_s = rest / (dn * gib);
        r.dense_s_per_byte = 1.0 / (dn * gib);
        r.hit_s_per_byte = 1.0 / (ex * gib);
        r.miss_s_per_byte = miss + r.hit_s_per_byte;
        r.cache = (uint64_t) c.moe.device_cache_mb << 20;
        r.ok = true;
        return r;
    }
    if (c.moe.enabled) return r; // streamed on the cores: a verify widens the reads from the file
    const bool on_device = c.n_gpu_layers > 0 && dev;
    const double ex = on_device ? expert_rates(hw, *dev).device : hw.host_expert_rate();
    const double dn = on_device ? dense_rates(hw, *dev).device : hw.host_dense_rate();
    if (ex <= 0.0 || dn <= 0.0) return r;
    r.held_whole = true;
    r.rest_s = rest / (dn * gib);
    r.dense_s_per_byte = 1.0 / (dn * gib);
    r.hit_s_per_byte = r.miss_s_per_byte = 1.0 / (ex * gib);
    r.ok = true;
    return r;
}

// One step of `width` positions at `cache` bytes of device expert cache: the routed bytes a verify of
// that width reads and the share the cache serves, from the routing record replayed as verifies
// (ModelProfile::verify_curves); a width of one is the token itself, on its own curve. Without a record
// there is no price (a negative return): what a verify reads is the union of its positions' experts, and
// that union is set by how consecutive tokens' routing overlaps, which only a record says. A bound from
// the model alone (positions routed independently) puts a verify of 4 at nearly 4 tokens' bytes on a
// 256-expert top-8 model and prices every draft out, against the measured: a head paying 18% with the
// model resident on a 24 GB card, and Flash-Next's hit falling only from 90.6% to 84.9% at 4 positions.
double step_seconds(const StepRates & r, const ModelProfile & m, uint32_t width, uint64_t cache) {
    double bytes = (double) m.group(WeightGroup::Experts).bytes_per_token, hit = 1.0;
    if (width > 1) {
        const VerifyCurve * v = nullptr;
        for (const VerifyCurve & x : m.verify_curves)
            if (x.width == width) v = &x;
        if (!v) return -1.0;
        bytes = (double) v->bytes_per_step;
        hit = v->curve.hit_share(cache);
    } else {
        hit = expert_share_at(m, cache);
    }
    if (r.held_whole) hit = 1.0;
    hit = std::clamp(hit, 0.0, 1.0);
    return r.rest_s + bytes * (hit * r.hit_s_per_byte + (1.0 - hit) * r.miss_s_per_byte);
}

// ── where a draft file is computed ──
// A draft model runs once a verify step beside the target, so the processor that computes it is in every
// step. On a rented 32 GB card serving Qwen3.8-Flash-Next from the fitter's placement, a draft model left
// on the host cost 10-15 ms against a 5.9 ms target step and took the decode from 85.7 tok/s to 56.2. So
// a draft file the run names goes on the device that computes dense weights fastest, by that device's
// measured rate against the host's from the same experiment, whatever side serves: beside a device
// expert cache, beside the fitter's layers, or beside a model held whole there. It stays on the host
// only where no device has room. A device's room is what it has free beyond the plan's own allocations.
// Where that is short, the room is taken from the plan by the price: the draft's pass on the host against
// on the device, a verify step each, less what the bytes it takes would have served:
// - beside a device expert cache, the cache gives them, and a verify then misses more (the routing
//   record replayed at the verify's width, at the cache with and without them). Without a record there
//   is no price, and the draft goes on the device wherever it fits above one token cycle;
// - elsewhere, whole layers' experts on that device move to the host, lowest first. A verify then reads
//   that share of its experts at the host's rate, and from flash where the host would hold more than
//   it may. Without the routing record a verify's reads are bounded by its positions' tokens.
// A caller who placed it (drafter-on-devices or mtp-head-on-devices, either way) keeps theirs. Where
// every device reads the host's memory the question does not arise: there is one pool, and the host's
// ledger holds it.

// The devices a draft file may be computed on, fastest first: usable, with memory of their own, and
// faster than the host on dense weights.
std::vector<const ComputeDevice *> draft_devices(const HardwareProfile & hw) {
    std::vector<const ComputeDevice *> out;
    for (const ComputeDevice & d : hw.devices) {
        if (d.is_cpu || d.usable == Tri::No || !d.has_own_memory()) continue;
        const RatePair r = dense_rates(hw, d);
        if (r.device <= 0.0 || r.host <= 0.0 || r.device <= r.host) continue;
        out.push_back(&d);
    }
    std::stable_sort(out.begin(), out.end(), [&](const ComputeDevice * a, const ComputeDevice * b) {
        return dense_rates(hw, *a).device > dense_rates(hw, *b).device;
    });
    return out;
}

// A draft file's pass per verify step on `dev` (null: the host), at a draft of `draft`: what a load that
// drafted with the draft model there measured (MeasuredKnobs::drafter_pass_*), or else priced as the
// slower of reading its weights once, at the rate that processor applies weights one token wide, and
// computing them once per position of the block it drafts (1 + draft), at the rate it applies them
// many tokens wide. Its weights alone are no price for the host: on a rented 16 GB card the plan priced
// a 345 MiB DFlash drafter's pass there 1.47 ms below the device's, and it took 16-24 ms a token on the
// CPU against 1-2 ms on a 24 GB card's device. `known` says whether the pass is measured or priced by its
// compute; the host's, priced by its weights alone, is not known, and then a device that holds the draft
// takes it (the drafter goes on the fastest device; the host is a measured choice only).
double draft_pass_seconds(const HardwareProfile & hw,
                          const ModelProfile & m,
                          const SpecConfig & spec,
                          const ComputeDevice * dev,
                          uint64_t weights,
                          int draft,
                          bool * known) {
    if (known) *known = false;
    if (spec.is_drafter())
        if (const double t = drafter_pass(m.knobs, dev != nullptr, draft); t > 0.0) {
            if (known) *known = true;
            return t;
        }
    constexpr double gib = 1024.0 * 1024.0 * 1024.0;
    const ComputeDevice * fast = dev;
    if (!fast) // the host's rates as the experiment that measured the devices' has them (dense_rates)
        for (const ComputeDevice & d : hw.devices)
            if (!d.is_cpu && d.usable != Tri::No) {
                fast = &d;
                break;
            }
    const double read =
        fast ? (dev ? dense_rates(hw, *fast).device : dense_rates(hw, *fast).host) : hw.host_dense_rate();
    const double wide = dev ? dev->wide_matmul_gibs : hw.host_wide_matmul_gibs;
    const double read_s = read > 0.0 ? (double) weights / (read * gib) : 0.0;
    const double compute_s = wide > 0.0 ? (double) weights * (double) (1 + std::max(1, draft)) / (wide * gib) : 0.0;
    if (known) *known = dev != nullptr || compute_s > 0.0;
    return std::max(read_s, compute_s);
}
} // namespace plan_rules

} // namespace bmoe
