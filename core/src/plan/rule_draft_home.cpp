// Where a draft file is computed, and what it takes on the device its target runs on. See planner.cpp for how the rules
// are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

// ── what a draft takes on the device its target runs on ──
std::vector<DraftOption> draft_options(const ModelProfile & m) {
    std::vector<DraftOption> out;
    if (m.has_mtp || !m.mtp_head_file.path.empty())
        out.push_back({DraftSource::mtp, KnobTrialConfig::spec_side_head, m.knobs.spec_tps, m.knobs.spec_unviable,
                       m.knobs.spec_prompt_tps, m.knobs.spec_prompt_at, "its own MTP head"});
    if (!m.drafter.path.empty())
        out.push_back({DraftSource::drafter, KnobTrialConfig::spec_side_drafter, m.knobs.drafter_tps,
                       m.knobs.drafter_unviable, m.knobs.drafter_prompt_tps, m.knobs.drafter_prompt_at,
                       "the draft model paired with it"});
    return out;
}

// The bytes a draft takes on the device that computes its target, beside the target's own: its weights,
// its context's KV, its compute at the width it runs, and the target's layer input it reads. None of it
// is in the fitter's placement (the draft opens as a context of its own after the target), so a device
// expert cache sized without it fills the card the draft then needs: on a 24 GB card a 15.2 GB cache left
// no room for a draft model at 3 and the session ran out of device memory reserving it.
// - weights: the head's block inside the model, or `file_weights` where the caller places a draft file
//   (a file the run names is placed by its own rule, draft_file_knob, which charges it there);
// - context: what the front-end that opens the draft states (ModelProfile::draft_context_bytes), or else
//   derived from the target's placement and the files' headers: a share of the target's KV on the
//   devices per draft block (one for the head, the draft model's block count for a drafter) where the
//   draft's blocks are on the device, its compute at the draft's width, at least the width a draft
//   context is reserved at, and for a draft that reads the target's layers the buffer the target keeps
//   of their input on its output device, F32, one row of the model's width per layer read and per
//   token of a batch (llama.cpp's layer_inp_dev), whose batch is the context here; for an MTP head the
//   rows of the target's hidden states it reads, kept on the target's output device the same way.
// A draft file on the host leaves its weights and its KV there; the card still holds the draft
// context's compute buffer (the scheduler offloads its ops) and the target's layer input, which the
// draft reads from the device whatever its home. Measured on a rented 16 GB card with a block-diffusion drafter
// on the host: 24 MiB of KV on the CPU, a 31 MiB compute buffer and the 800 MiB layer input on the card.
// The compute is the draft's own graph: the fitter's slope per token at its width, without the
// target's intercept, which is the target's graph of every layer (on a rented 24 GB card the target
// reserved 3035 MiB at 8192 positions and its block-diffusion drafter 32 MiB at 32).
// 0 where no draft that runs on weights is armed.
uint64_t draft_device_bytes(
    const RunConfig & c, const ModelProfile & m, const Placement & pl, int draft, uint64_t file_weights) {
    if (!c.spec.uses_driver()) return 0;
    // A head inside the model is the target's own load: where the fitter placed the target with it
    // (Placement::fitted_with_draft) its block is already in the placement's device bytes, and charging it
    // again would take it twice out of a device expert cache.
    const uint64_t weights =
        c.spec.head_in_model() ? (pl.fitted_with_draft ? (uint64_t) 0 : m.mtp_block_bytes) : file_weights;
    if (m.draft_context_bytes > 0) return weights + m.draft_context_bytes;
    const uint32_t width = (uint32_t) std::max(1 + std::max(0, draft), SpecConfig::draft_context_ubatch);
    const uint64_t blocks = c.spec.is_drafter() ? std::max<uint32_t>(1, m.drafter.n_block) : 1;
    const bool blocks_on_device = c.spec.head_in_model() || c.spec.draft_file_on_devices();
    const uint64_t kv = blocks_on_device && m.n_layer > 0 ? pl.device_context_bytes / m.n_layer * blocks : 0;
    // Its own graph at its width: at least two rows of logits per position (the output and what the
    // backend samples from), which the target's slope per token, spread over every layer of a wide graph,
    // can price at ~0 (8 MiB at 32 positions on a rented 16 GB card, where llama.cpp reserved 36-62).
    const uint64_t slope = pl.device_compute_per_token > 0 ? pl.device_compute_per_token * width
                           : pl.compute_width > 0          ? pl.at_width(width).device_compute_bytes
                                                           : pl.device_compute_bytes;
    const uint64_t compute = std::max<uint64_t>(slope, 2ull * sizeof(float) * m.n_vocab * width);
    // What a load measured the draft's context at on the device, where its blocks are, replaces both.
    const double measured_mb = c.spec.is_mtp() ? m.knobs.head_context_mb : m.knobs.drafter_context_mb;
    const uint64_t context =
        blocks_on_device && measured_mb > 0.0 ? (uint64_t) (measured_mb * units::kMiBf) : kv + compute;
    // The target's batch is its context (session_config_from: a prompt that fits prefills in one batch),
    // so this buffer grows with the context.
    const uint64_t layer_input = c.spec.is_drafter() ? (uint64_t) sizeof(float) * m.drafter.target_layers * m.n_embd *
                                                           (uint64_t) std::max(1, c.n_ctx)
                                                     : 0;
    // An MTP head reads the target's hidden states from a buffer the target keeps on its output device,
    // F32, one row of the model's width per batch row and per sequence (llama.cpp's h_nextn_dev_alloc,
    // n_embd_out x (n_batch + n_seq_max)), whatever the head's own home. On a rented 16 GB card a 9842 MiB
    // cache left no room for its 128 MiB beside a 35B MoE model at a 16k context: llama.cpp fell back to host
    // rows, and the next allocation on the card aborted the decode.
    const uint64_t hidden_rows =
        c.spec.is_mtp() ? (uint64_t) sizeof(float) * m.n_embd * ((uint64_t) std::max(1, c.n_ctx) + 1) : 0;
    return weights + context + layer_input + hidden_rows;
}

// What the whole device expert cache gives up for `bytes` to come off one card: llama.cpp hands each card
// a share of the cache by its layers, so on several cards the cache shrinks by `bytes` over that card's
// share.
uint64_t cache_for_one_card(const Placement & pl, const std::string & dev, uint64_t bytes) {
    uint64_t all = 0, mine = 0;
    for (const auto & e : pl.device_split) {
        all += e.second;
        if (e.first == dev) mine = e.second;
    }
    if (pl.device_split.size() <= 1 || mine == 0 || all == 0) return bytes;
    return (uint64_t) ((double) bytes * (double) all / (double) mine);
}
namespace {

// The layers whose experts the fitter put on `dev`, ascending: the ones a draft's room may come from.
std::vector<uint32_t> expert_layers_on(const Planning & s, const std::string & dev) {
    const Placement & pl = s.placement;
    const ModelProfile & m = s.model;
    std::vector<uint32_t> out;
    if (!pl.fitted || pl.n_gpu_layers == 0 || !m.is_moe) return out;
    const LayerSlots ls = layer_slots(pl.n_gpu_layers, m);
    std::vector<std::pair<std::string, uint32_t>> split = pl.device_split;
    if (split.empty()) {
        size_t own = 0;
        for (const ComputeDevice & d : s.hw.devices)
            if (!d.is_cpu && d.usable != Tri::No && d.has_own_memory()) ++own;
        if (own != 1) return out; // which device holds the layers is not said
        split.emplace_back(dev, ls.on_device);
    }
    const auto is_moe = [&](uint32_t il) {
        return m.moe_layers.empty() || std::find(m.moe_layers.begin(), m.moe_layers.end(), il) != m.moe_layers.end();
    };
    const auto home = [&](uint32_t il) {
        return std::find(pl.host_expert_layers.begin(), pl.host_expert_layers.end(), il) != pl.host_expert_layers.end();
    };
    uint32_t at = ls.first_device_slot();
    for (const auto & e : split)
        for (uint32_t k = 0; k < e.second && at < ls.count(); ++k, ++at)
            if (e.first == dev && at < m.n_layer && is_moe(at) && !home(at)) out.push_back(at);
    return out;
}

// The pattern that keeps layer `il`'s experts on the host, as the adapter wrote it; empty where it did not.
std::string expert_pattern_of(const Placement & pl, const ModelProfile & m, uint32_t il) {
    size_t i = il;
    if (!m.moe_layers.empty()) {
        const auto it = std::find(m.moe_layers.begin(), m.moe_layers.end(), il);
        if (it == m.moe_layers.end()) return {};
        i = (size_t) (it - m.moe_layers.begin());
    }
    return i < pl.all_expert_patterns.size() ? pl.all_expert_patterns[i] : std::string();
}
} // namespace

void place_draft_file(Planning & s) {
    RunConfig & c = s.p.config;
    const DraftFileKnob knob = draft_file_knob(c.spec);
    // dt:plan.draft-home
    if (!knob.on_devices || s.req.is_pinned(knob.param)) return;
    bool own = false;
    for (const ComputeDevice & d : s.hw.devices)
        own = own || (!d.is_cpu && d.usable != Tri::No && d.has_own_memory());
    if (!own) return; // one pool: the host's ledger holds it wherever it is computed
    const ModelProfile & m = s.model;
    Placement & pl = s.placement;
    const std::string what = knob.what;
    *knob.on_devices = false;
    const bool device_pinned = s.req.is_pinned("draft-device");
    if (!device_pinned) c.spec.draft_device.clear();
    const auto on_host = [&](const std::string & why) {
        s.note(knob.param, "false", Source::Derived, "The " + what + " drafts on the host.", why);
    };
    const uint64_t weights = m.draft_file_bytes > 0 ? m.draft_file_bytes
                             : c.spec.is_drafter()  ? m.drafter.bytes
                             : c.spec.is_mtp()      ? m.mtp_head_file.bytes
                                                    : (uint64_t) 0;
    if (weights == 0) return on_host("the file's size is unknown");
    std::vector<const ComputeDevice *> devs = draft_devices(s.hw);
    if (device_pinned) // the caller named the device: it is the only one weighed
        devs.erase(std::remove_if(devs.begin(), devs.end(),
                                  [&](const ComputeDevice * d) { return d->name != c.spec.draft_device; }),
                   devs.end());
    if (devs.empty())
        return on_host("no device with memory of its own here computes dense weights faster than the host");

    const int draft = std::max(1, c.spec.draft_max);
    const uint32_t width = (uint32_t) (1 + draft);
    bool host_known = false;
    const double host_s = draft_pass_seconds(s.hw, m, c.spec, nullptr, weights, draft, &host_known);
    const auto pass_of = [&](const ComputeDevice & d) {
        return draft_pass_seconds(s.hw, m, c.spec, &d, weights, draft);
    };
    const auto ms = [](double sec) {
        char b[32];
        std::snprintf(b, sizeof(b), "%.2f ms", sec * 1e3);
        return std::string(b);
    };
    size_t n_own = 0;
    for (const ComputeDevice & d : s.hw.devices)
        if (!d.is_cpu && d.usable != Tri::No && d.has_own_memory()) ++n_own;
    const auto place = [&](const ComputeDevice & d, uint64_t bytes, const std::string & room) {
        *knob.on_devices = true;
        // One card of several is named, or llama.cpp would spread the draft over every card by free memory.
        if (n_own > 1 && !device_pinned) c.spec.draft_device = d.name;
        pl.device_bytes += bytes;
        auto placed = std::find_if(pl.projected_use.begin(), pl.projected_use.end(),
                                   [&](const auto & v) { return v.first == d.name; });
        if (placed == pl.projected_use.end())
            pl.projected_use.emplace_back(d.name, bytes);
        else
            placed->second += bytes;
        s.p.placement = pl;
        s.note(knob.param, "true", Source::Measured,
               "The " + what + " (" + size_brief(weights) + ") is loaded on " + d.name + ".",
               "a draft is computed every verify step, and " + d.name + " computes its weights in " + ms(pass_of(d)) +
                   " against " + ms(host_s) + " on the host; " + room);
    };

    // The draft's KV is a device's only where its blocks are: what its home on the device adds to the room
    // the card holds for it whatever its home (draft_device_bytes).
    const uint64_t blocks = c.spec.is_drafter() ? std::max<uint32_t>(1, m.drafter.n_block) : 1;
    const uint64_t kv = m.n_layer ? pl.device_context_bytes / m.n_layer * blocks : 0;

    // Beside a device expert cache: what the card holds for the draft wherever it is computed was charged
    // before the cache was sized (draft_device_bytes), so the weights and the KV are what the cache gives.
    if (c.moe.device_cache_mb > 0) {
        const ComputeDevice & d = *devs.front();
        const uint64_t cache = (uint64_t) c.moe.device_cache_mb << 20;
        const uint64_t home_kv = m.draft_context_bytes > 0 ? 0 : kv; // a stated context was charged whole
        const uint64_t lent = std::min(cache, cache_for_one_card(pl, d.name, weights + home_kv));
        if (cache - lent < std::max<uint64_t>(m.token_cycle_bytes, 1))
            return on_host("its " + mib_text(weights) + " do not fit in the cache's " + mib_text(cache) + " on " +
                           d.name + " above one token cycle");
        const StepRates r = step_rates(c, s.hw, m);
        const double with = r.ok ? step_seconds(r, m, width, cache) : -1.0;
        const double less = r.ok ? step_seconds(r, m, width, cache - lent) : -1.0;
        const bool priced = with > 0.0 && less > 0.0;
        const double loss = priced ? less - with : 0.0;
        const std::string price = priced ? "a verify of " + u64s(width) + " positions costs " + ms(loss) +
                                               " more at the cache that is left (this model's routing record)"
                                         : "with no routing record to price the cache it takes, it goes where it is "
                                           "computed fastest";
        const std::string unknown = host_known
                                        ? std::string()
                                        : "; its pass on the host is not measured here and has no wide rate to be "
                                          "priced by, so it goes on the fastest device, and the host is weighed "
                                          "once a load has timed it there";
        if (priced && host_known && host_s - pass_of(d) <= loss)
            return on_host("on " + d.name + " its " + mib_text(lent) + " would come out of the device expert cache: " +
                           price + ", past the " + ms(host_s - pass_of(d)) + " the faster pass saves");
        c.moe.device_cache_mb = (int) mib(cache - lent);
        note_cache_lent(s.p, lent, "the " + std::string(what) + ", computed on " + d.name);
        return place(d, weights,
                     "its " + mib_text(lent) + " come out of the cache's " + mib_text(cache) + "; " + price + unknown);
    }

    // Beside the fitter's layers, or a model held whole there. The fitter fitted the draft's context on the
    // devices where the run named the draft before it ran, and its KV is a device's only where its blocks
    // are: its weights and that KV, or all of it where the fitter never saw the draft.
    RunConfig on_card = c;
    *draft_file_knob(on_card.spec).on_devices = true;
    const uint64_t need = pl.fitted_with_draft ? weights + kv : draft_device_bytes(on_card, m, pl, draft, weights);
    const double routed = (double) m.group(WeightGroup::Experts).bytes_per_token;
    double step_bytes = routed * width; // no record: a verify reads at most its positions' tokens
    for (const VerifyCurve & v : m.verify_curves)
        if (v.width == width) step_bytes = (double) v.bytes_per_step;
    const uint64_t per_layer = s.n_moe_layer ? m.expert_bytes / s.n_moe_layer : 0;
    struct Option {
        const ComputeDevice * dev = nullptr;
        double cost = 0.0; // the draft's pass and what the room costs a verify, seconds
        std::vector<uint32_t> moved;
        std::string room;
    };
    std::vector<Option> options;
    std::string short_of;
    for (const ComputeDevice * d : devs) {
        uint64_t spare = 0;
        for (const auto & e : pl.device_spare)
            if (e.first == d->name) spare = e.second;
        Option o;
        o.dev = d;
        o.cost = pass_of(*d);
        if (need <= spare) {
            o.room = "its " + mib_text(need) + " fit in the " + mib_text(spare) + " the plan leaves free there";
            options.push_back(o);
            continue;
        }
        const std::vector<uint32_t> layers = expert_layers_on(s, d->name);
        const uint64_t k = per_layer ? (need - spare + per_layer - 1) / per_layer : 0;
        const RatePair er = expert_rates(s.hw, *d);
        const std::string lacks =
            d->name + " has " + mib_text(spare) + " free beside the plan for its " + mib_text(need) + ", ";
        bool named = k > 0 && k <= layers.size();
        for (uint64_t i = 0; named && i < k; ++i)
            named = !expert_pattern_of(pl, m, layers[i]).empty();
        if (!named) {
            short_of += (short_of.empty() ? "" : "; ") + lacks + "and not enough layers' experts there to make room";
            continue;
        }
        if (er.host <= 0.0 || er.device <= 0.0) {
            short_of += (short_of.empty() ? "" : "; ") + lacks + "and what its experts cost on the host is unmeasured";
            continue;
        }
        double per_byte = 1.0 / (er.host * units::kGiBf) - 1.0 / (er.device * units::kGiBf);
        const uint64_t home = s.host_expert_bytes + k * per_layer;
        if (s.usable > 0 && pl.host_resident_bytes + home > s.usable) {
            const uint32_t slice = (uint32_t) m.expert_slice_bytes;
            const double flash = slice ? s.hw.storage.rate_at(slice, s.hw.storage.best_lanes(slice)) : 0.0;
            if (flash <= 0.0) {
                short_of += (short_of.empty() ? "" : "; ") + lacks +
                            "and the experts it would move stream from a storage whose rate is unmeasured";
                continue;
            }
            per_byte += 1.0 / (flash * units::kMiBf);
        }
        const double loss = step_bytes * (double) k / (double) std::max<uint32_t>(1, s.n_moe_layer) * per_byte;
        o.cost += loss;
        o.moved.assign(layers.begin(), layers.begin() + (long) k);
        o.room = u64s(k) + " layer" + (k == 1 ? "" : "s") + "' experts there (" + mib_text(k * per_layer) +
                 ") move to the host to make its " + mib_text(need) + " of room, which costs a verify " + ms(loss) +
                 (m.verify_curves.empty() ? " at most (its positions' tokens, with no routing record)" : "");
        options.push_back(o);
    }
    // A device with the room beside the plan takes it, the fastest such first (devs is fastest first):
    // the host is the fallback where no device holds it. Room that has to be made is priced.
    const Option * best = nullptr;
    for (const Option & o : options)
        if (o.moved.empty()) {
            best = &o;
            break;
        }
    if (!best)
        for (const Option & o : options)
            if (!best || o.cost < best->cost) best = &o;
    if (!best) return on_host(short_of.empty() ? "no device has room for it beside the plan" : short_of);
    if (!best->moved.empty() && host_known && best->cost >= host_s)
        return on_host("on " + best->dev->name + " " + best->room + ", and that and its pass, " + ms(best->cost) +
                       ", are no faster than its pass on the host, " + ms(host_s));
    for (uint32_t il : best->moved) {
        pl.host_expert_layers.push_back(il);
        pl.override_patterns.push_back(expert_pattern_of(pl, m, il));
    }
    std::sort(pl.host_expert_layers.begin(), pl.host_expert_layers.end());
    const uint64_t freed = std::min<uint64_t>(pl.device_bytes, best->moved.size() * per_layer);
    pl.device_bytes -= freed;
    if (!best->moved.empty()) share_of_host(s);
    place(*best->dev, need, best->room);
}
} // namespace plan_rules

} // namespace bmoe
