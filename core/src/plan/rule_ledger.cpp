// The dense policy and the memory ledger's inputs: what each group of the model is worth. See planner.cpp for how the
// rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

// ── the dense policy: held in memory; how is what a reclaim COSTS here ─────────
// Every decoded token reads the whole dense set, so a page of it the kernel drops is a page read
// back from flash on the next token, in fault-sized pieces and outside every counter the streamer
// keeps. A mapping is free of whatever limit the process is held to for exactly the reason it is
// dropped: the kernel owes it nothing. There used to be a branch here that left the dense set
// mapped where exceeding the limit is fatal and clean file pages are not charged to it. It held the
// run inside its share and cost it 25581 major faults a token (about 400 MiB read back per token,
// the cores 75% idle): 1.2 tok/s where the same model held in memory makes 5. What a fatal limit
// asks for is a wider margin (margin_frac), which the ledger then sizes against, not a weight the
// kernel may take back. (A tensor larger than the process may hold at all still stays mapped: that
// is the runtime's rule and dense_pending's below, and it is about size, not about the platform.)
//
// One branch is only a candidate at this point. That a reclaim-exempt store exists says the dense
// set MAY be pinned; whether it is depends on what else is charged to the same total, which is the
// ledger's to say. So that branch is settled after the allocation (settle_dense_pin), and this
// returns whether it was taken.
bool choose_dense_policy(Planning & s) {
    Plan & p = s.p;
    const HardwareProfile & hw = s.hw;
    if (s.pinned("dense-weights", dense_weights_mode_name(p.config.moe.dense_weights))) return false;
    // dt:plan.dense
    if (hw.reclaim_exempt_max > 0 && hw.lockable_bytes_known && hw.anon_overflow == Overflow::Compress) {
        // Anonymous memory keeps the dense set off flash but not out of a compressed swap, where
        // every touch costs a decompression that no I/O counter shows. A store the kernel may not
        // reclaim is the only thing that closes that gap.
        p.config.moe.dense_weights = DenseWeightsMode::Pinned;
        return true;
    } else if (hw.reclaim_exempt_max > 0 && !hw.lockable_bytes_known && hw.anon_overflow == Overflow::Compress) {
        p.config.moe.dense_weights = DenseWeightsMode::Anonymous;
        s.note("dense-weights", dense_weights_mode_name(DenseWeightsMode::Anonymous), Source::Unprobed,
               "Dense weights are copied into RAM: the reclaim-exempt total is unmeasured.",
               "a reclaim-exempt allocation exists, but an unread ceiling cannot establish that the whole dense "
               "set fits it; anonymous buffers keep the dense set off flash without assuming a lock grant");
    } else if (hw.anon_overflow == Overflow::Unknown) {
        p.config.moe.dense_weights = DenseWeightsMode::Anonymous;
        s.note("dense-weights", dense_weights_mode_name(DenseWeightsMode::Anonymous), Source::Policy,
               "Dense weights are copied into RAM, the default where memory pressure is unknown.",
               "what a reclaim costs here was not probed; anonymous buffers are the default that at "
               "least keeps the dense set off a flash refault");
    } else {
        p.config.moe.dense_weights = DenseWeightsMode::Anonymous;
        s.note("dense-weights", dense_weights_mode_name(DenseWeightsMode::Anonymous), Source::Derived,
               "Dense weights are copied into RAM, so they are never re-read from storage.",
               "no reclaim-exempt store here, so anonymous buffers are what keeps the dense set off a "
               "flash refault (a reclaim then means: " +
                   std::string(overflow_name(hw.anon_overflow)) + ")");
    }
    return false;
}

// Bytes the dense policy is about to take out of reclaimable page cache. Mirrors the runtime's own
// rule: a tensor bigger than what this process may hold is never converted, it stays mapped. The
// comparison stays on the REPORTED figure rather than the measured headroom, because it is
// mirroring a decision the runtime makes from the reported one - a plan that predicted a conversion
// the engine will then refuse would be worse than one that is merely conservative.
uint64_t dense_pending_bytes(const Planning & s) {
    const DenseWeightsMode mode = s.p.config.moe.dense_weights;
    const bool converts_dense = mode == DenseWeightsMode::Anonymous || mode == DenseWeightsMode::Pinned;
    uint64_t dense_pending = converts_dense ? s.host_dense - s.host_fixed - s.beside_host - s.checkpoint_bytes : 0;
    if (converts_dense && s.model.largest_dense_tensor > s.hw.residency_budget)
        dense_pending = dense_pending > s.model.largest_dense_tensor ? dense_pending - s.model.largest_dense_tensor : 0;
    return dense_pending;
}

// ── the allocation: what each group is WORTH, not what is left over ─────────────
//
// This is where the residual sizing used to be - cache gets `usable` minus whatever the dense
// policy took - and the residual is the shape that cannot express the two cases that matter. On a
// machine with room it hands the cache more than a hit is worth; on a pressured one it hands the
// dense set memory that would have bought more hits. Both halves now compete in one unit, seconds
// per byte of weights, and the cache is a fractional candidate above its own floor rather than the
// remainder.
//
// The allocator sees the HOST's share: where the first stage put some layers' experts on a device,
// those bytes are not the streamer's to hold and must not be planned for.
ModelProfile host_model(const Planning & s) {
    ModelProfile m = s.model;
    m.group(WeightGroup::Experts).bytes = s.host_expert_bytes;
    if (s.n_moe_layer && s.host_layers < s.n_moe_layer) {
        const double share = (double) s.host_layers / (double) s.n_moe_layer;
        m.token_cycle_bytes = (uint64_t) ((double) s.model.token_cycle_bytes * share);
        m.group(WeightGroup::Experts).bytes_per_token = m.token_cycle_bytes;
    }
    return m;
}
namespace {

// The decode thread count this plan will run with: what choose_threads, at the end of the plan, will
// settle on (the caller's, a count measured on this model, the sweep's, or the default).
int planned_decode_threads(const Planning & s) {
    const RunConfig & c = s.p.config;
    if (s.req.is_pinned("threads")) return c.n_threads;
    if (s.model.knobs.threads > 0) return s.model.knobs.threads;
    if (s.hw.best_threads > 0) return (int) s.hw.best_threads;
    return c.n_threads;
}
} // namespace

// ── the decode's own cost, measured on an earlier load (MeasuredKnobs::decode_*) ─────────────
// The ledger prices decode compute from a probed matmul rate and the cache's hits from a replay of
// the routing, and a one-token decode pays what neither sees: per-op and thread-synchronisation
// costs, and a cache that serves less than the replay of a few hundred tokens did. Measured on a
// 12 GB phone, Ling-3.0-tiny Q8_0: 0.037 s/token predicted at a 95% credited hit rate, 0.107
// measured at 77-85%, and compute alone ~64 ms. A load of this model on this machine timed what its
// decode cost, so the plan prices with that: the compute terms all scale by the ratio between the
// measured compute and what this cost model priced the same configuration at, so the groups keep
// their relative prices and the ranking still weighs them against each other, and the cache's credit
// scales by the ratio between the hits measured at that load's budget and the credit there - lowered
// toward the measurement, never raised past what the replay justified (the prior, which is no
// measurement of this model, moves both ways). A figure answers only for the configuration it was
// measured under: the same decode thread count and the same placement on the devices.
void calibrate_decode_cost(Planning & s) {
    const MeasuredKnobs & mk = s.model.knobs;
    if (!(mk.decode_compute_s > 0.0) && !(mk.decode_hit >= 0.0)) return;
    const RunConfig & c = s.p.config;
    const int threads = planned_decode_threads(s);
    // dt:plan.decode-cost
    if (mk.decode_gpu_layers != c.n_gpu_layers || (mk.decode_device_cache_mb > 0) != (c.moe.device_cache_mb > 0)) {
        const auto layers = [](int n) { return n < 0 ? std::string("every layer") : u64s((uint64_t) n) + " layers"; };
        s.note("decode-cost", "probed", Source::Derived,
               "Decode is priced from the probes: the decode measured here ran with another device placement.",
               "an earlier load measured this decode with " + layers(mk.decode_gpu_layers) + " on devices and " +
                   (mk.decode_device_cache_mb > 0 ? std::string("a") : std::string("no")) +
                   " device expert cache, and this plan places " + layers(c.n_gpu_layers) + " with " +
                   (c.moe.device_cache_mb > 0 ? "a" : "no") +
                   " device cache: a figure measured under another placement does not answer for this one");
        return;
    }
    char nums[320] = "";
    std::string brief, value;
    // Compute.
    const double predicted = host_compute_seconds(s.hw, s.host_model);
    bool compute_other_threads = false;
    if (mk.decode_compute_s > 0.0 && predicted > 0.0) {
        if (mk.decode_threads == threads) {
            s.compute_scale = mk.decode_compute_s / predicted;
            char b[160];
            std::snprintf(b, sizeof(b), "compute %.0f ms/token against %.0f predicted", 1e3 * mk.decode_compute_s,
                          1e3 * predicted);
            brief = b;
            std::snprintf(b, sizeof(b), "compute x%.2f", s.compute_scale);
            value = b;
            std::snprintf(nums, sizeof(nums),
                          "its decode computed for %.1f ms a token at %d threads, flash waits excluded, where the "
                          "matmul rates price the same placement at %.1f ms, so every group's compute is priced "
                          "%.2fx",
                          1e3 * mk.decode_compute_s, threads, 1e3 * predicted, s.compute_scale);
        } else
            compute_other_threads = true;
    }
    // Hits, at the budget the load ran with, on the same expert set this plan caches.
    std::string hits;
    const uint64_t budget = (uint64_t) (mk.decode_cache_mib * units::kMiBf);
    if (mk.decode_hit >= 0.0 && budget > 0 && s.host_expert_bytes > 0 && s.model.is_moe) {
        const HitCurve & curve = s.model.hit_curve;
        const bool from_curve = curve.credited() && s.model.expert_bytes > 0;
        const double credited =
            from_curve
                ? curve.hit_share(
                      (uint64_t) ((double) budget * (double) s.model.expert_bytes / (double) s.host_expert_bytes))
                : std::min(1.0, (double) s.pol.cache_hit_optimism * (double) budget / (double) s.host_expert_bytes);
        if (credited > 0.0) {
            double scale = mk.decode_hit / credited;
            // A load measuring more than this model's own record replays is the cache warming past what a
            // short record saw, not a better model of it; the prior is a guess either way.
            if (curve.measured) scale = std::min(1.0, scale);
            if (scale != 1.0) {
                s.hit_scale = scale;
                char b[200];
                std::snprintf(b, sizeof(b), "hits %.0f%% against %.0f%%", 100.0 * mk.decode_hit, 100.0 * credited);
                brief += (brief.empty() ? "" : ", ") + std::string(b);
                std::snprintf(b, sizeof(b), "hits x%.2f", scale);
                value += (value.empty() ? "" : ", ") + std::string(b);
            }
            char b[320];
            std::snprintf(b, sizeof(b),
                          "its expert cache served %.0f%% of the decode lookups at %.0f MiB, where %s credits "
                          "%.0f%% there, %s",
                          100.0 * mk.decode_hit, mk.decode_cache_mib,
                          from_curve ? "the replay of this model's routing" : "the linear credit", 100.0 * credited,
                          scale == 1.0 ? "so the credit stands: a measurement above the replay is not a reason to "
                                         "credit past it"
                          : from_curve ? "so the curve is credited at that ratio at every size"
                                       : "so the linear credit is scaled to it at every size");
            hits = b;
        }
    }
    if (value.empty()) {
        if (compute_other_threads)
            s.note("decode-cost", "probed", Source::Derived,
                   "Decode is priced from the probes: the decode measured here ran at " +
                       u64s((uint64_t) mk.decode_threads) + " threads, this plan runs " + u64s((uint64_t) threads) +
                       ".",
                   "an earlier load measured this decode's compute at " + u64s((uint64_t) mk.decode_threads) +
                       " threads; this plan decodes at " + u64s((uint64_t) threads) +
                       ", and a figure measured at another count does not answer for it" +
                       (hits.empty() ? std::string() : "; " + hits));
        return;
    }
    std::string reason = "measured on an earlier load of this model here: ";
    reason += nums[0] ? std::string(nums) : std::string();
    if (!hits.empty()) reason += (nums[0] ? "; " : "") + hits;
    if (compute_other_threads)
        reason += "; its compute ran at " + u64s((uint64_t) mk.decode_threads) + " threads, not this plan's " +
                  u64s((uint64_t) threads) + ", so the compute stays priced from the probes";
    s.note("decode-cost", value, Source::Measured, "Decode priced from a load here: " + brief + ".", reason);
}

AllocationInputs ledger_inputs(const Planning & s, uint64_t dense_pending) {
    const RunConfig & c = s.p.config;
    AllocationInputs ai;
    if (s.home.priced) {
        ai.layers_home_bytes = s.home.bytes;
        ai.layers_home_saved = s.home.saved;
        ai.layers_home_count = s.home.layers;
    }
    ai.budget_bytes = s.usable;
    ai.engine_cache_min = (uint64_t) MoeStreamConfig::cache_min_mb << 20;
    ai.can_pin = c.moe.dense_weights == DenseWeightsMode::Pinned;
    ai.pin_forced = ai.can_pin && s.req.is_pinned("dense-weights");
    ai.reserved_bytes = dense_pending;
    ai.cacheable_bytes = s.host_expert_bytes;
    // The person's bound on an automatic cache holds for the one the plan sizes too (#697): the plan
    // turns the cache into a fixed size, which the runtime's ceiling never sees. A cache-mb the caller
    // pinned is not sized for them: charge_caller_cache keeps it whole, so a ceiling here would size the
    // other groups around a cache the run never has and report a bound that did not hold.
    if (!s.req.is_pinned("cache-mb")) ai.cache_ceiling_bytes = (uint64_t) std::max(0, c.moe.cache_ceil_mb) << 20;
    ai.fixed_bytes = s.host_fixed;
    // Held on one side together (residency_regime), and a row each.
    if (s.beside_host > 0) {
        ai.projector_bytes = s.model.projector_bytes;
        ai.adapter_bytes = s.model.adapter_bytes;
    }
    ai.checkpoint_bytes = s.checkpoint_bytes;
    // A discardable cache is never locked (the engine drops the pin where it can offer instead).
    ai.cache_lock = c.moe.cache_pin && !(c.moe.cache_discard && s.hw.discardable_memory);
    ai.cache_offered = c.moe.cache_discard && s.hw.discardable_memory;
    ai.holdable_bytes = s.holdable;
    ai.margin_frac = margin_frac(s.hw, s.pol);
    ai.margin_min_bytes = s.pol.margin_min_bytes;
    ai.compute_scale = s.compute_scale;
    ai.hit_scale = s.hit_scale;

    // The second ceiling, with its own margin. A store that publishes no total is bounded by what
    // the process may hold, which is the only bound there is on it.
    auto lock_cap = [&](uint64_t reported) {
        const uint64_t bounded = std::min(reported, s.holdable);
        const uint64_t m = std::max((uint64_t) ((double) bounded * (double) s.pol.lock_margin), s.pol.margin_min_bytes);
        return bounded > m ? bounded - m : 0;
    };
    ai.lockable_bytes = lock_cap(s.hw.lockable_bytes);
    ai.lock_in_place_bytes = lock_cap(s.hw.lock_in_place_bytes);
    ai.lockable_bytes_known = s.hw.lockable_bytes_known;
    ai.lock_in_place_bytes_known = s.hw.lock_in_place_bytes_known;
    return ai;
}
} // namespace plan_rules

} // namespace bmoe
