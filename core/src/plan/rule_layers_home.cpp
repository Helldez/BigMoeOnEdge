// The device crossing: a device's dense-only layers, priced against bringing them home whole. See planner.cpp for how
// the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

// The account of the layers home: what the split measured, then how it came out. Each stage that
// settles the outcome passes only its own clause, so none of them has to find the other's in prose.
std::string home_reason(const Planning::LayersHome & h, const std::string & outcome) {
    return h.measured + "; " + outcome;
}

// ── the device crossing: layers on a device for decode, or fewer (measured-planning.md, Step 3) ──
// Where not every dense part fits beside the experts, the capacity fitter puts the dense part of
// some layers on a device and leaves their experts on the host: each such layer then crosses the
// host/device boundary twice a token, its dense matmuls on the device and its experts on the host.
// The fitter decides that by capacity alone, and it is right wherever the device's dense rate saves
// more than two crossings cost. Where it does not - a slow link, a device no faster on those shapes -
// the same layers are cheaper whole on the host, and the device keeps only the layers it holds
// whole, contiguous at the top, crossing once each way.
//
// Priced on measured facts only: each device's rate on the model's own dense matrices against the
// host's on the same experiment, and its measured crossing. The RAM is not free - the host then
// holds those layers' dense part and their context - so the saving enters the ranking (allocate.cpp)
// as one more use of the budget, against the cache; where it is funded the plan is made again from
// the layers brought home.
//
// The device keeps as many layers whole as the fitter gave it, so what it holds can only shrink -
// but they become the top ones, so each is bounded by the largest layer the file has, and a device
// whose bound does not fit its free memory keeps the fitter's placement.
void price_layers_home(Planning & s) {
    const Placement & pl = s.projected;
    const ModelProfile & m = s.model;
    // dt:plan.layers-home
    if (!s.home.considered || !pl.fitted || pl.n_gpu_layers == 0 || m.n_layer == 0) return;
    for (const char * knob : {"gpu-layers", "tensor-overrides", "devices", "device-cache-mb"})
        if (s.req.is_pinned(knob)) return;
    if (s.p.config.moe.device_cache_mb > 0) return; // the device tier keeps every layer on the device

    // The device slots, top down as llama.cpp fills them: the layers and, last, the output.
    const LayerSlots ls = layer_slots(pl.n_gpu_layers, m);
    const uint32_t slots = ls.count(), ngl = ls.on_device;
    std::vector<std::pair<std::string, uint32_t>> split = pl.device_split;
    if (split.empty()) {
        for (const ComputeDevice & d : s.hw.devices)
            if (!d.is_cpu && d.has_own_memory()) split.emplace_back(d.name, ngl);
        if (split.size() != 1) return; // which device holds the layers is not said
    }
    const auto is_moe = [&](uint32_t il) {
        return m.moe_layers.empty() || std::find(m.moe_layers.begin(), m.moe_layers.end(), il) != m.moe_layers.end();
    };
    const auto experts_home = [&](uint32_t il) {
        return std::find(pl.host_expert_layers.begin(), pl.host_expert_layers.end(), il) != pl.host_expert_layers.end();
    };
    struct Part {
        const ComputeDevice * dev = nullptr;
        uint32_t dense_only = 0, whole = 0;
        uint32_t head = 0; // the head's slots: they stay where they are
        bool output = false;
    };
    std::vector<Part> parts;
    uint32_t at = ls.first_device_slot(), dense_only = 0;
    for (const auto & e : split) {
        Part q;
        for (const ComputeDevice & d : s.hw.devices)
            if (!d.is_cpu && d.name == e.first) q.dev = &d;
        for (uint32_t k = 0; k < e.second && at < slots; ++k, ++at) {
            if (at == ls.output_slot())
                q.output = true;
            else if (at >= m.n_layer)
                ++q.head;
            else if (is_moe(at) && experts_home(at))
                ++q.dense_only;
            else
                ++q.whole;
        }
        dense_only += q.dense_only;
        parts.push_back(q);
    }
    if (dense_only == 0) return; // every device layer is whole: one boundary, nothing to price

    const auto mib_s = [](uint64_t b) { return u64s(mib(b)); };
    std::string unpriced;
    for (const Part & q : parts) {
        if (q.dense_only == 0) continue;
        if (!q.dev || !q.dev->has_own_memory())
            unpriced = "a device holding them is not known to have memory of its own";
        else if (q.dev->identity_ok != Tri::Yes)
            unpriced = q.dev->name + " has not been shown to compute the host's results";
        else if (q.dev->split_seconds <= 0.0 || dense_rates(s.hw, *q.dev).device <= 0.0 ||
                 dense_rates(s.hw, *q.dev).host <= 0.0)
            unpriced = "what a crossing to " + q.dev->name + " or its dense matmuls cost is unmeasured";
    }
    Decision & d = s.home.decision;
    d.knob = "device-layers";
    d.value = u64s(dense_only) + " split";
    if (!unpriced.empty()) {
        d.source = Source::Unprobed;
        d.brief = u64s(dense_only) + " layers are split between a device and the CPU; the hops are unpriced.";
        d.reason = "the capacity fitter put the dense part of " + u64s(dense_only) +
                   " layers on a device and their experts on the host, two crossings a token each, and " + unpriced +
                   ": the placement stands as the fitter made it";
        return;
    }

    // Per token, only what differs: those layers' dense matmuls on the device plus two crossings each,
    // against the same matmuls on the host.
    constexpr double gib = 1024.0 * 1024.0 * 1024.0;
    const double dense_tok =
        (double) (m.group(WeightGroup::Attention).bytes_per_token + m.group(WeightGroup::DenseFfn).bytes_per_token) /
        (double) m.n_layer;
    double on_device = 0.0, on_host = 0.0;
    for (const Part & q : parts) {
        if (q.dense_only == 0) continue;
        const RatePair r = dense_rates(s.hw, *q.dev);
        on_device += q.dense_only * (dense_tok / (r.device * gib) + 2.0 * q.dev->split_seconds);
        on_host += q.dense_only * dense_tok / (r.host * gib);
    }
    char nums[256];
    std::snprintf(nums, sizeof(nums),
                  "their dense matmuls and two crossings each cost %.2f ms a token on the device, the same matmuls "
                  "%.2f ms on the host",
                  1e3 * on_device, 1e3 * on_host);
    d.source = Source::Measured;
    if (on_host * (1.0 + (double) s.pol.min_backend_win) >= on_device) {
        d.brief = u64s(dense_only) + " layers keep their dense part on the device: it saves more than the hops cost.";
        d.reason = "the capacity fitter put the dense part of " + u64s(dense_only) +
                   " layers on a device and their experts on the host; measured, " + nums + ", so the split stands";
        return;
    }

    // The alternative: each device keeps as many whole layers, at the top; the rest come home whole.
    const uint64_t layer_bound = m.largest_expert_layer_bytes + m.largest_layer_dense_bytes;
    const uint64_t kv = pl.device_context_bytes; // bounded by all of it: per layer it need not be uniform
    const uint64_t dense_home = (uint64_t) dense_only * m.largest_layer_dense_bytes;
    std::string refused = layer_bound == 0 || dense_home == 0 ? "the size of the file's layers is unknown" : "";
    uint32_t whole_total = 0;
    for (const Part & q : parts) {
        const uint32_t keep = q.whole + q.head + (q.output ? 1 : 0);
        whole_total += keep;
        if (keep == 0 || !refused.empty()) continue;
        const uint64_t bound = (uint64_t) q.whole * layer_bound + (q.output ? m.group(WeightGroup::Output).bytes : 0) +
                               kv + pl.device_compute_of(q.dev->name);
        if (q.dev->memory_free == 0 || bound > q.dev->memory_free)
            refused = q.dev->name + " could not be shown to hold its whole layers at the top (" + mib_s(bound) +
                      " MiB bound against " + mib_s(q.dev->memory_free) + " MiB free)";
    }
    if (!refused.empty()) {
        d.brief = u64s(dense_only) + " layers stay split: bringing them home cannot be accounted here.";
        d.reason =
            std::string("measured, ") + nums + "; bringing them onto the host is not accounted, because " + refused;
        return;
    }
    Placement w = pl;
    w.n_gpu_layers = (int32_t) whole_total;
    w.device_split.clear();
    if (!pl.device_split.empty())
        for (const Part & q : parts) {
            const uint32_t keep = q.whole + q.head + (q.output ? 1 : 0);
            if (keep && q.dev) w.device_split.emplace_back(q.dev->name, keep);
        }
    // Below the devices' slots every block is the host's, experts and all, so no override is needed,
    // and the layers the devices keep are whole.
    w.override_patterns.clear();
    w.host_expert_layers.clear();
    const uint32_t first_device = slots - std::min(whole_total, slots);
    for (uint32_t il = 0; il < m.n_layer && il < first_device; ++il)
        if (is_moe(il)) w.host_expert_layers.push_back(il);
    w.host_resident_bytes += dense_home + kv;
    w.raw_host_context_bytes += kv;
    w.device_bytes -= std::min(w.device_bytes, dense_home + kv);
    w.device_context_bytes = 0;

    s.home.priced = true;
    s.home.layers = dense_only;
    s.home.bytes = dense_home + kv;
    s.home.saved = on_device - on_host;
    s.home.whole = std::move(w);
    d.brief = u64s(dense_only) + " layers keep their dense part on the device: the RAM to bring them home buys more "
                                 "as cache.";
    s.home.measured = std::string("measured, ") + nums;
    d.reason = home_reason(s.home, "bringing them home costs the host " + mib_s(s.home.bytes) +
                                       " MiB (their dense part and, bounded by all of it, the context), which the "
                                       "ranking weighed against the cache and did not fund");
}
} // namespace plan_rules

} // namespace bmoe
