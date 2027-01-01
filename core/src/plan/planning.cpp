// The state one plan_run() call carries through its stages (Planning), and the small helpers every
// rule reads: the residency budget and its margin, the names a rationale prints, the request mix a
// decision fixed at load is weighed by. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

uint64_t mib(uint64_t bytes) {
    return bytes >> 20;
}

std::string u64s(uint64_t v) {
    return std::to_string((unsigned long long) v);
}

const char * first_pinned(const PlanRequest & req, std::initializer_list<const char *> knobs) {
    for (const char * k : knobs)
        if (req.is_pinned(k)) return k;
    return nullptr;
}

bool any_pinned(const PlanRequest & req, std::initializer_list<const char *> knobs) {
    return first_pinned(req, knobs) != nullptr;
}

void drop_decisions(Plan & p, const char * knob) {
    std::vector<Decision> & ds = p.decisions;
    ds.erase(std::remove_if(ds.begin(), ds.end(), [&](const Decision & d) { return d.knob == knob; }), ds.end());
}

void restate(Plan & p, const char * knob, std::string value, Source src, std::string brief, std::string reason) {
    Decision said;
    said.knob = knob;
    said.value = std::move(value);
    said.source = src;
    said.brief = std::move(brief);
    said.reason = std::move(reason);
    std::vector<Decision> & ds = p.decisions;
    const auto is_knob = [&](const Decision & d) { return d.knob == knob; };
    const auto first = std::find_if(ds.begin(), ds.end(), is_knob);
    if (first == ds.end()) {
        ds.push_back(std::move(said));
        return;
    }
    *first = std::move(said);
    ds.erase(std::remove_if(first + 1, ds.end(), is_knob), ds.end());
}

void overlap_yields_to_device_cache(Plan & p, const std::string & device) {
    p.config.moe.overlap = p.config.moe.io_two_wave = false;
    p.config.trial.overlap = false;
    restate(p, "overlap", "off", Source::Derived, "Off: the experts are computed on the device, beside its cache.",
            "overlap hides the CPU's expert compute behind the streamer's reads, and with the device expert "
            "cache armed the experts are computed on " +
                device + ", so there is nothing on the CPU for it to hide");
}

void note_cache_lent(Plan & p, uint64_t lent, const std::string & to) {
    for (Decision & d : p.decisions) {
        if (d.knob != "device-cache-mb" || d.value == "0") continue;
        d.value = u64s((uint64_t) p.config.moe.device_cache_mb);
        d.brief += " " + size_brief(lent) + " of it goes to " + to + ".";
        d.reason += "; " + mib_text(lent) + " of it goes to " + to;
    }
}

bool in_device_list(const RunConfig & c, const std::string & device) {
    return std::find(c.device_list.begin(), c.device_list.end(), device) != c.device_list.end();
}

bool answer_devices_named(const PlanRequest & req, const RunConfig & c) {
    return req.is_pinned("devices") && c.device_use == DeviceUse::All && !c.device_list.empty();
}

bool may_answer(const PlanRequest & req, const RunConfig & c, const ComputeDevice & d) {
    if (req.is_pinned("prefill-device") && c.prefill.enabled() && c.prefill.device != d.name) return false;
    return !answer_devices_named(req, c) || in_device_list(c, d.name);
}

// A fraction as a whole percentage, as every rationale writes a margin or a share: "10%".
std::string pct_text(double frac) {
    return u64s((uint64_t) (frac * 100.0 + 0.5)) + "%";
}

std::string gain_pct(double gain) {
    char b[16];
    std::snprintf(b, sizeof(b), "%+.0f%%", 100.0 * (gain - 1.0));
    return b;
}

std::string margin_pct(const Planning & s) {
    return pct_text(s.pol.min_backend_win);
}

// What this process may hold. The measured figure wins where it exists, because it answers the
// question the rules are actually asking - what can be KEPT - while the reported one answers what
// could be allocated at this instant. They differ by more than rounding wherever a reclaim
// compresses: the reported number is a floor there, and sizing from it leaves memory unused.
uint64_t budget_bytes(const HardwareProfile & hw) {
    return hw.holdable_bytes ? hw.holdable_bytes : hw.residency_budget;
}

// How much of the residency budget to leave for everything that is not us. The fraction is chosen
// by what losing memory costs here, which is the honest axis: it is cheap where a reclaim only
// compresses, and fatal where exceeding the share ends the process.
float margin_frac(const HardwareProfile & hw, const PlannerPolicy & pol) {
    float frac = pol.margin_when_unknown;
    switch (hw.anon_overflow) {
    case Overflow::Compress:
        frac = pol.margin_when_compressed;
        break;
    case Overflow::Swap:
        frac = pol.margin_when_swapped;
        break;
    case Overflow::Kill:
        frac = pol.margin_when_killed;
        break;
    case Overflow::None:
    case Overflow::Refault:
    case Overflow::Unknown:
        break;
    }
    return frac;
}

uint64_t margin_bytes(const HardwareProfile & hw, const PlannerPolicy & pol) {
    const uint64_t by_frac = (uint64_t) ((double) budget_bytes(hw) * margin_frac(hw, pol));
    return std::max(by_frac, pol.margin_min_bytes);
}

// Whether taking resident pages back from us is CHEAP for this kernel, which is the case where
// fitting stops implying being left alone. It is the narrow reading on purpose. Where a reclaim
// only compresses or only drops a clean page, the kernel does it routinely and to anyone, so a
// model with nothing to spare is reclaimed from underneath continuously - that is the case we
// measured. Where a reclaim has to write to a disk the kernel is far more reluctant, where the
// allocation is exempt nothing can take it, and where the limit is a hard cap nothing is taken at
// all. And `Unknown` keeps the default like every other missing fact: the evidence here is specific
// to cheap reclaim, so an unprofiled machine is not entitled to its conclusion. The headroom probe
// is what generalises this from a class of kernel to a measurement.
bool reclaim_is_cheap(Overflow o) {
    switch (o) {
    case Overflow::Compress:
    case Overflow::Refault:
        return true;
    case Overflow::None:
    case Overflow::Swap:
    case Overflow::Kill:
    case Overflow::Unknown:
        break;
    }
    return false;
}

// Where the budget came from, in the words the rationale prints. The distinction matters to a
// reader deciding how much to trust a plan: an estimate and a measurement are not the same claim.
const char * headroom_name(Headroom h) {
    switch (h) {
    case Headroom::Compressible:
        return "estimated from what this machine's compressor is achieving";
    case Headroom::Measured:
        return "measured by holding memory until the machine took some back";
    case Headroom::Unknown:
        break;
    }
    return "as reported available, unmeasured";
}

const char * overflow_name(Overflow o) {
    switch (o) {
    case Overflow::None:
        return "nothing can reclaim it";
    case Overflow::Compress:
        return "reclaimed into compressed RAM";
    case Overflow::Swap:
        return "swapped to disk";
    case Overflow::Refault:
        return "dropped and re-read from the file";
    case Overflow::Kill:
        return "the process is killed";
    case Overflow::Unknown:
        break;
    }
    return "unprobed";
}
// The compute buffer a device reserves when the session arms it. The one the fitter projected for
// THIS device: a device it never places layers on has none in the projection, and charging it the
// others' - a GPU's 467 MiB charged to an NPU beside it on a phone - is memory the expert cache never
// gets. One the profile does not know is charged the whole sum, the reading that cannot overcommit.
// But a device the fitter never placed layers on is still handed a compute buffer when the session
// arms it, for the same graph the host computes, as wide: the host's own projection at this width is
// its size. Charged nothing, it was memory the plan never saw: on a 12 GB phone an NPU armed for a
// 4096 context reserved 450 MiB of compute buffer beside a cache sized as if it had none, the process
// was reclaimed down to a few MiB, and the load never finished.
uint64_t compute_buffer_on(const Placement & pl, const ComputeDevice * dev) {
    if (!dev) return pl.device_compute_bytes;
    const uint64_t own = pl.device_compute_of(dev->name);
    return own > 0 ? own : pl.raw_host_compute_bytes;
}

} // namespace plan_rules

const char * source_name(Source s) {
    switch (s) {
    case Source::Measured:
        return "measured";
    case Source::Derived:
        return "derived";
    case Source::Policy:
        return "policy";
    case Source::Operator:
        return "operator";
    case Source::Unprobed:
        return "unprobed";
    }
    return "?";
}

const char * regime_name(Regime r) {
    switch (r) {
    case Regime::Unknown:
        return "unknown";
    case Regime::NotMoe:
        return "not-moe";
    case Regime::Fits:
        return "fits";
    case Regime::ExpertsStream:
        return "experts-stream";
    case Regime::DenseOversized:
        return "dense-oversized";
    }
    return "?";
}

LayerSlots layer_slots(int32_t n_gpu_layers, const ModelProfile & m) {
    LayerSlots s;
    s.n_layer = m.offload_layers();
    s.n_head = m.n_mtp_layer;
    s.on_device = n_gpu_layers < 0 ? s.count() : std::min<uint32_t>((uint32_t) n_gpu_layers, s.count());
    return s;
}

HostDense host_dense_of(const ModelProfile & m, const LayerSlots & slots) {
    HostDense h;
    h.tables = m.group(WeightGroup::Embedding).bytes;
    const uint64_t output = m.group(WeightGroup::Output).bytes;
    const uint64_t host_blocks = slots.host_blocks();
    const uint32_t n_offload = m.offload_layers();
    uint64_t blocks = 0, blocks_on_host = 0;
    if (n_offload && m.layer_dense_bytes.size() >= n_offload) {
        for (uint32_t il = 0; il < m.layer_dense_bytes.size(); ++il) {
            blocks += m.layer_dense_bytes[il];
            if (il < host_blocks) blocks_on_host += m.layer_dense_bytes[il];
        }
    } else {
        // Without each block's bytes, the blocks are what the parts outside them leave, by count.
        const uint64_t outside = h.tables + output;
        blocks = m.dense_bytes > outside ? m.dense_bytes - outside : 0;
        blocks_on_host = n_offload ? (uint64_t) ((double) blocks * (double) host_blocks / (double) n_offload) : blocks;
    }
    // What is neither a block, a table nor the output head (the final norm and the like) is counted on
    // the host: the side that can only over-reserve, by bytes too few to move a plan.
    const uint64_t named = blocks + h.tables + output;
    const uint64_t rest = m.dense_bytes > named ? m.dense_bytes - named : 0;
    h.bytes = blocks_on_host + h.tables + (slots.output_on_device() ? 0 : output) + rest;
    return h;
}

Placement Placement::at_width(uint32_t width) const {
    Placement q = *this;
    if (compute_width == 0 || width == 0 || width == compute_width) return q;
    // Both directions, clamped at zero: a slope is a measurement, and a narrower graph cannot be
    // credited with more than the buffer it is taken from.
    auto move = [&](uint64_t bytes, uint64_t per_token) {
        if (width > compute_width) return bytes + (uint64_t) (width - compute_width) * per_token;
        const uint64_t less = (uint64_t) (compute_width - width) * per_token;
        return bytes > less ? bytes - less : 0;
    };
    const uint64_t host = move(raw_host_compute_bytes, host_compute_per_token);
    const uint64_t dev = move(device_compute_bytes, device_compute_per_token);
    // A windowed cache holds one ubatch of cells beyond its window, so the context moves with the
    // width too: by the cells the two widths hold apart (none without a window).
    const uint64_t had = window_cells(compute_width), has = window_cells(width);
    auto move_ctx = [&](uint64_t bytes, uint64_t per_cell) {
        if (has >= had) return bytes + (has - had) * per_cell;
        const uint64_t less = (had - has) * per_cell;
        return bytes > less ? bytes - less : 0;
    };
    const uint64_t host_ctx = move_ctx(raw_host_context_bytes, host_window_cell_bytes);
    const uint64_t dev_ctx = move_ctx(device_context_bytes, device_window_cell_bytes);
    q.host_resident_bytes = host_resident_bytes - std::min(host_resident_bytes, raw_host_compute_bytes) + host;
    q.host_resident_bytes = q.host_resident_bytes - std::min(q.host_resident_bytes, raw_host_context_bytes) + host_ctx;
    q.device_bytes = device_bytes - std::min(device_bytes, device_compute_bytes) + dev;
    q.device_bytes = q.device_bytes - std::min(q.device_bytes, device_context_bytes) + dev_ctx;
    q.raw_host_compute_bytes = host;
    q.device_compute_bytes = dev;
    q.raw_host_context_bytes = host_ctx;
    q.device_context_bytes = dev_ctx;
    q.compute_width = width;
    return q;
}

uint64_t Placement::device_compute_of(const std::string & device) const {
    // Each device's part is taken at the projected width and kept in proportion as the sum moves
    // along its slope: the slope was measured for the sum, not per device.
    uint64_t part = 0, projected = 0;
    for (size_t i = 0; i < projected_devices.size() && i < projected_compute_bytes.size(); ++i) {
        projected += projected_compute_bytes[i];
        if (projected_devices[i] == device) part += projected_compute_bytes[i];
    }
    if (part == 0 || projected == 0) return 0;
    return (uint64_t) ((double) device_compute_bytes * (double) part / (double) projected);
}

bool PlanRequest::is_pinned(const char * knob) const {
    for (const std::string & p : pinned)
        if (p == knob) return true;
    return false;
}
namespace plan_rules {

DraftFileKnob draft_file_knob(SpecConfig & spec) {
    if (!spec.has_draft_file()) return {};
    if (spec.is_drafter()) return {&spec.drafter_on_devices, "drafter-on-devices", "draft model"};
    return {&spec.mtp_head_on_devices, "mtp-head-on-devices", "MTP head"};
}

// Whether every device here reads this host's own memory: none has memory of its own. False with
// no devices at all, where the question does not arise.
bool devices_share_host_memory(const HardwareProfile & hw) {
    bool shared = !hw.devices.empty();
    for (const ComputeDevice & d : hw.devices)
        if (d.has_own_memory()) shared = false;
    return shared;
}

// ── what the first stage left for the second ─────────────────────────────────────
// Without a placement every layer's experts are on the host and nothing of the model sits on a
// device; with one, only the host share of the experts is the streamer's to serve, and the dense
// set the fitter kept on the host is what it costs the residency budget.
// Expert bytes prorate over the layers that CARRY experts, not over every block in the file. On an
// architecture with leading dense blocks the two counts differ, and dividing the expert set by the
// larger of them understates what the host still has to stream.
void share_of_host(Planning & s) {
    const Placement & placement = s.placement;
    s.host_bandwidth_win = s.hw.host_bandwidth_gibs * (1.0 + (double) s.pol.min_backend_win);
    s.n_moe_layer = s.model.n_moe_layer;
    // Count the host list against the blocks that carry experts: a placement is expressed in every
    // block of the file, and on a hybrid architecture most blocks carry none.
    uint32_t host_moe = 0;
    for (uint32_t il : placement.host_expert_layers)
        if (s.model.moe_layers.empty() ||
            std::find(s.model.moe_layers.begin(), s.model.moe_layers.end(), il) != s.model.moe_layers.end())
            ++host_moe;
    s.host_layers = placement.fitted ? std::min(host_moe, s.n_moe_layer) : s.n_moe_layer;
    s.host_expert_bytes = (placement.fitted && s.n_moe_layer)
                              ? (uint64_t) ((double) s.model.expert_bytes * s.host_layers / s.n_moe_layer)
                              : s.model.expert_bytes;
}

RequestMix request_mix(const MeasuredKnobs & mk, const PlannerPolicy & pol, uint32_t narrow) {
    RequestMix r;
    const double prior = (double) pol.mix_prior_requests;
    const double prompt_default = (double) pol.mix_prompt_tokens_default;
    const bool served = mk.mix_requests > 0 && (mk.mix_gen_tokens > 0.0 || mk.mix_wide_prompt_tokens > 0.0);
    const double n = served ? (double) mk.mix_requests : 0.0;
    const auto blend = [&](double by_default, double recorded) {
        return (prior * by_default + n * recorded) / (prior + n);
    };
    r.served = served ? mk.mix_requests : 0;
    r.prompt = blend(prompt_default, mk.mix_wide_prompt_tokens);
    r.gen = blend((double) pol.mix_gen_tokens_default, mk.mix_gen_tokens);
    if (narrow > 0) {
        // The long prompts' tokens where a load counted them against this narrow width; else every
        // recorded prompt token where the mean prompt is itself past it.
        const bool counted = mk.usage_requests > 0 && mk.width_narrow == (int) narrow;
        const double recorded = counted                                       ? mk.usage_long_prompt_tokens
                                : mk.mix_wide_prompt_tokens > (double) narrow ? mk.mix_wide_prompt_tokens
                                                                              : 0.0;
        r.long_prompt = blend(prompt_default > (double) narrow ? prompt_default : 0.0, recorded);
    }
    return r;
}

RequestMix request_mix(const Planning & s, uint32_t narrow) {
    return request_mix(s.model.knobs, s.pol, narrow);
}

// A side's two rates as a request weighs them (bmoe/serving_side.h), its prompt rate with the prompt
// length it was measured at (0 where none is known, which no measured length compares with).
SideRates side_rates(double decode_tps, double prompt_tps, double prompt_at) {
    SideRates r;
    r.decode_tps = decode_tps;
    r.prompt_tps = prompt_tps;
    r.prompt_at = prompt_at;
    return r;
}

// What a weighing that read the prompt says about it, for a decision's reason: the request, each side's
// prompt rate, and how much longer the challenger takes; where both prompts were timed and not weighed, why.
// Empty otherwise.
std::string weighed_words(const RequestCosts & c,
                          const RequestMix & mix,
                          const char * in_force,
                          double in_force_prompt,
                          const char * challenger,
                          double challenger_prompt) {
    if (!(c.in_force_s > 0.0) || !(c.challenger_s > 0.0)) return std::string();
    char out[480];
    if (!c.prompts) {
        // Both prompts timed, and still not weighed: their lengths are unlike each other's or a request's.
        if (!(in_force_prompt > 0.0) || !(challenger_prompt > 0.0) || !(mix.prompt_per_token() > 0.0))
            return std::string();
        std::snprintf(out, sizeof(out),
                      "; the prompts were timed at lengths unlike each other's or a request's here (%.0f prompt "
                      "tokens, %s), so the decode decides",
                      mix.prompt, mix.words().c_str());
        return out;
    }
    std::snprintf(out, sizeof(out),
                  "; a request here is %.0f prompt tokens and %.0f decoded (%s), its prompt computed at %.1f tok/s "
                  "%s against %.1f %s (measured on loads here), so a request takes %.2fx as long %s as %s",
                  mix.prompt, mix.gen, mix.words().c_str(), challenger_prompt, challenger, in_force_prompt, in_force,
                  c.challenger_s / c.in_force_s, challenger, in_force);
    return out;
}

// The rate this configuration's prompts are computed at, in GiB of weights applied per second: the prefill
// device's where the plan armed one, else the cores'. 0 where the probe did not measure it.
double prompt_rate(const HardwareProfile & hw, const RunConfig & c) {
    if (!c.prefill.enabled()) return hw.host_wide_matmul_gibs;
    for (const ComputeDevice & d : hw.devices)
        if (!d.is_cpu && d.name == c.prefill.device) return d.wide_matmul_gibs;
    return 0.0;
}

// What a weighing that read the prompt's lag (add_prompt_lag) says about it, for a decision's reason. Empty
// where it read none.
std::string prompt_lag_words(
    const RequestCosts & c, const RequestMix & mix, const std::string & device, double device_gibs, double other_gibs) {
    if (!(c.prompt_lag_s > 0.0) || !(other_gibs > 0.0) || !(c.in_force_s > 0.0)) return std::string();
    char out[480];
    std::snprintf(out, sizeof(out),
                  "; a request here is %.0f prompt tokens and %.0f decoded (%s), and %s computes a prompt-wide "
                  "layer at %.2fx the rate prompts are computed at otherwise (probed), so a request there takes at "
                  "least %.2fx as long",
                  mix.prompt, mix.gen, mix.words().c_str(), device.c_str(), device_gibs / other_gibs,
                  c.challenger_s / c.in_force_s);
    return out;
}

// A side of a decision across loads that failed to open here as often as a plan lets it
// (MeasuredKnobs::unviable_max): it loses, whatever the other side is priced or measured at.
bool lost(int failed_opens) {
    return failed_opens >= MeasuredKnobs::unviable_max;
}

// A side at a rate in tokens per second, and its failed opens, as challenger_wins weighs it.
SideCost side_at(double tokens_per_second, int failed_opens) {
    return {tokens_per_second > 0.0 ? 1.0 / tokens_per_second : 0.0, lost(failed_opens)};
}
} // namespace plan_rules

} // namespace bmoe
