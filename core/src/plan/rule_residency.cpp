// The regime: what the host holds against what it may hold, and the placement the fitter's answer
// becomes on this machine. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {
namespace {

// A model with no experts streams nothing, but the capacity fitter's placement still holds: it is
// what puts a model that fits a card on the card. Without it the run keeps n_gpu_layers 0 and, with
// the devices left to the plan, opens on the CPU alone. The fitter's answer is applied as it is, the
// same fields apply_placement sets; nothing below prices it, since nothing streams.
void place_dense(Planning & s) {
    const Placement & placement = s.placement;
    if (!placement.fitted) return;
    RunConfig & c = s.p.config;
    if (placement.n_ctx && !s.req.is_pinned("ctx-size")) c.n_ctx = (int) placement.n_ctx;
    c.n_gpu_layers = placement.n_gpu_layers;
    c.buft_overrides = placement.override_patterns;
    c.device_split.clear();
    for (const auto & d : placement.device_split)
        c.device_split.emplace_back(d.first, (int) d.second);
    const std::string layers =
        placement.n_gpu_layers < 0 ? "every layer" : u64s((uint64_t) std::max(0, placement.n_gpu_layers)) + " layers";
    s.note("placement", layers + " on devices", Source::Measured,
           layers + " on a device, as the capacity fitter placed them.", placement.outcome);
}
} // namespace

// ── the regime: a ratio of the two profiles, never a property of either ─────────
// The three inputs no plan can be made from. True when the plan has declined and is complete.
bool declines_unplannable(Planning & s) {
    // dt:plan.unplannable
    if (!s.model.ok) {
        s.p.regime = Regime::Unknown;
        s.decline("the model file could not be read, so nothing about it could be planned");
        s.note("moe-stream", "off", Source::Unprobed, "Not streamed: the model file could not be read.",
               "model profile unavailable");
        return true;
    }
    if (!s.model.is_moe) {
        s.p.regime = Regime::NotMoe;
        s.decline("this model has no routed experts: there is nothing for the expert streamer to do");
        s.note("moe-stream", "off", Source::Derived, "Not streamed: this model has no experts to stream.",
               "the file carries no expert tensors");
        place_dense(s);
        return true;
    }
    if (s.hw.residency_budget == 0) {
        s.p.regime = Regime::Unknown;
        s.decline("this machine reported no residency budget, so no size could be derived from it");
        s.note("moe-stream", "off", Source::Unprobed, "Not streamed: this machine's memory was not measured.",
               "machine not profiled");
        return true;
    }
    return false;
}

void size_budget(Planning & s) {
    s.margin = margin_bytes(s.hw, s.pol);
    s.holdable = budget_bytes(s.hw);
    s.usable = s.holdable > s.margin ? s.holdable - s.margin : 0;
}
namespace {

// The bytes that would have to be resident on the host if nothing were streamed, and the regime
// they put the run in.
//
// The memory the context checkpoints will take: one copy of the context's fixed part per checkpoint
// kept. Only a chat run makes them (the session keeps them at the end of a templated prompt), and a
// context that is all attention has no fixed part, so both cost nothing.
uint64_t checkpoint_reserve(const RunConfig & c, const Placement & placement) {
    if (!c.chatml || c.ctx_checkpoints <= 0) return 0;
    return placement.context_fixed_bytes * (uint64_t) c.ctx_checkpoints;
}
} // namespace

// The context and the compute buffers a placement leaves on the host (residency_regime says what is
// counted and why). A function of the placement alone, so a graph narrowed later is charged again.
uint64_t host_fixed_of(const Placement & placement) {
    uint64_t host_fixed = placement.raw_host_context_bytes + placement.raw_host_compute_bytes;
    if (placement.shared_memory_placement) host_fixed += placement.device_context_bytes;
    if (placement.fitted) host_fixed = std::min(host_fixed, placement.host_resident_bytes);
    return host_fixed;
}

// The embedding tables inside the host's dense set that the run may leave in the mapping rather than
// hold. The graph gathers a table by row, and the run leaves in the mapping any tensor it is handed by
// name, under every dense policy (MoeStreamConfig::dense_mapped), so a table is never a set the run
// must hold whole: whether it is held is the ledger's call (settle_mapped_tables), made later. Counted
// as the host set counted them: the file's tables without a placement, the placement's own figure
// with one (Placement::host_table_bytes). A caller who pinned the list decides instead: the tables
// are left mapped only where the list names every one of them.
uint64_t mappable_host_tables(const Planning & s) {
    const ModelProfile & m = s.model;
    if (m.embedding_tensors.empty()) return 0;
    if (s.req.is_pinned("dense-mapped")) {
        const std::vector<std::string> & named = s.p.config.moe.dense_mapped;
        for (const std::string & t : m.embedding_tensors)
            if (std::find(named.begin(), named.end(), t) == named.end()) return 0;
    }
    return s.placement.fitted ? s.placement.host_table_bytes : m.group(WeightGroup::Embedding).bytes;
}

// What the host holds against what it may (s.host_all, s.air and the rest), and the regime that puts
// the run in. Read for a model with no experts too, where the only question it answers is whether the
// whole model is held in memory.
Regime residency_regime(Planning & s) {
    const Placement & placement = s.placement;
    // With a placement, what the fitter left here; without one, the whole file.
    //
    // On a machine where every device's memory IS the host's, what the fitter put "on a device" is
    // in this same pool and has to be charged to it. The fitter's own arithmetic treats the two as
    // separate - it was told an integrated accelerator had 15 GB free on an 11 GB machine - and a
    // budget that inherits that mistake will size a cache for memory that is already spoken for.
    // Where devices have memory of their own the term is zero and nothing changes.
    s.devices_share_host_memory = devices_share_host_memory(s.hw);
    s.device_on_host = s.devices_share_host_memory ? placement.device_bytes : 0;

    // The context and the compute buffers, as their own line. A fitted placement already carries
    // them inside its host figure; an unfitted one never charged them at all, which on a machine
    // whose devices share the host's memory - where the fitter's answer is always set aside - meant
    // they were charged nowhere. There the context is counted wherever the fitter put it, because
    // a context is the same size on either side of a boundary this machine does not have; the
    // compute buffer is the host's own, since what a device reserves to compute is not what the
    // cores will.
    const uint64_t host_fixed = host_fixed_of(placement);
    // Context checkpoints are host memory the fitter never saw, and the run fills it as the chat
    // goes: charged up front, at the count the run may keep, so the cache is not sized into it.
    s.checkpoint_bytes = checkpoint_reserve(s.p.config, placement);
    s.host_fixed = host_fixed;
    // The projector goes where llama.cpp's library puts it, by the session's rule for the devices: a
    // layer placed on one means they are wanted, none means they are not. On a device with memory
    // of its own it is that device's cost: the fitter reserved its room there before placing layers
    // (Placement::device_projector_bytes), and choose_device_tier charges what it did not. Here it
    // is the host's, which on a machine whose devices share the host's memory is both.
    {
        const RunConfig & c = s.p.config;
        const bool devices_wanted =
            c.device_use == DeviceUse::All || (c.device_use == DeviceUse::Auto && placement.n_gpu_layers != 0);
        s.projector_on_device = s.model.projector_bytes > 0 && devices_wanted;
        s.projector_host = s.projector_on_device && !s.devices_share_host_memory ? 0 : s.model.projector_bytes;
    }
    const uint64_t unfitted_fixed = placement.fitted ? 0 : host_fixed + s.checkpoint_bytes;

    s.host_all = placement.fitted
                     ? placement.host_resident_bytes + s.host_expert_bytes + s.device_on_host + s.checkpoint_bytes
                     : s.model.file_bytes + unfitted_fixed;
    s.host_all += s.projector_host;
    s.host_dense = placement.fitted ? placement.host_resident_bytes + s.device_on_host + s.checkpoint_bytes
                                    : s.model.dense_bytes + unfitted_fixed;
    s.host_dense += s.projector_host;
    // Both questions are asked of what the run has to hold, so neither counts a table it may leave
    // mapped. Weighing the dense set with one called a model whose per-layer table alone is larger
    // than the machine "not even the dense weights fit" while its dense set held in a quarter of the
    // memory (#664). Weighing the whole model with one streams a model that is held whole beside the
    // table, which on two 16 GB cards also gives up the copy of the experts a device reads them from
    // (choose_expert_staging) and with it the decode that load measured. Held whole, the run reads
    // the rows a token needs from the mapping; a table it reads whole is one llama.cpp keeps small
    // enough to read at load, which the margin below the budget is there for.
    s.host_tables = mappable_host_tables(s);
    // dt:plan.regime
    Regime regime = s.held_all() <= s.usable     ? Regime::Fits
                    : s.held_dense() <= s.usable ? Regime::ExpertsStream
                                                 : Regime::DenseOversized;

    // Fitting is not the same as being left alone. Where the machine can take pages back, residency
    // has to clear a second bar: room beyond the model itself, so its weights are not reclaimed and
    // refaulted a page at a time under whatever else the machine is doing. The bar is a policy ratio
    // rather than a measurement, and the reason it can be this crude is that the error is asymmetric
    // by two orders of magnitude: streaming a model that would have fitted costs some reads, while
    // residency on a model that does not is 0.1 tok/s against 5.0. The bar is a fifth of the model
    // beyond the margin (PlannerPolicy::fits_air_ratio): enough to keep a model that fits only just
    // off residency, not so much that a machine with room to spare streams.
    s.air = s.usable > s.held_all() ? s.usable - s.held_all() : 0;
    // The pass that plans the model as held whole (whole_room) is asked what that plan is, not
    // whether to make it: the plan that streams was made first and is what it is weighed against.
    if (s.whole_room > 0) return Regime::Fits;
    const uint64_t air_needed = (uint64_t) ((double) s.held_all() * (double) s.pol.fits_air_ratio);
    s.air_short = regime == Regime::Fits && reclaim_is_cheap(s.hw.anon_overflow) && s.air < air_needed;
    if (s.air_short) regime = s.held_dense() <= s.usable ? Regime::ExpertsStream : Regime::DenseOversized;
    return regime;
}

void classify_regime(Planning & s) {
    s.p.regime = residency_regime(s);
}

// What the first stage placed, applied, and said - or why nothing was.
void apply_placement(Planning & s) {
    Plan & p = s.p;
    const Placement & placement = s.placement;
    // dt:plan.placement
    if (!placement.fitted) {
        s.note("placement", "none", placement.shared_memory_placement ? Source::Derived : Source::Unprobed,
               placement.shared_memory_placement ? "The fitter's placement is set aside: the device shares this memory."
                                                 : "Every layer stays on the CPU: no device placement was tried.",
               placement.shared_memory_placement
                   ? "the capacity fitter ran and its answer was set aside: the device it placed layers on "
                     "reads this host's own memory, so 'what fits where' has one pool and no answer. "
                     "Everything is on the host, which is what it already was, unless the model is held in "
                     "memory whole and a measurement moves it (shared-device)"
                   : "the capacity fitter was not run, so no layer is placed on a device: everything is on "
                     "the host");
        return;
    }
    // The fitter leaves the count at its default, every layer, where the model fits the devices whole.
    const std::string layers =
        placement.n_gpu_layers < 0 ? "every layer" : u64s((uint64_t) std::max(0, placement.n_gpu_layers)) + " layers";
    s.note("placement", layers + " on devices", Source::Measured,
           layers + " on a device; " + u64s(s.host_layers) + " of " + u64s(s.n_moe_layer) +
               " layers keep their experts on the CPU.",
           placement.outcome + "; " + u64s(s.host_layers) + " of " + u64s(s.n_moe_layer) +
               " MoE layers keep their experts on the host, host-resident " + u64s(mib(placement.host_resident_bytes)) +
               " MiB, on devices " + u64s(mib(placement.device_bytes)) + " MiB, context " + u64s(placement.n_ctx) +
               " (fitter's host breakdown: model " + u64s(mib(placement.raw_host_model_bytes)) + ", context " +
               u64s(mib(placement.raw_host_context_bytes)) + ", compute " +
               u64s(mib(placement.raw_host_compute_bytes)) + " MiB; file " + u64s(mib(s.model.file_bytes)) +
               ", experts " + u64s(mib(s.model.expert_bytes)) + ")");
    // The context is NOT the fitter's decision, and this line used to claim it was. Upstream
    // modifies the context if and ONLY if it is handed a zero, and the placement adapter always
    // pins it to the caller's - so what comes back is the number that went in. Reporting that as
    // `[measured]` credited a measurement nobody made, on the one knob whose default has been
    // observed to decide whether a model streams at all: a 26B model was refused for a cache
    // 184 MiB short while its context reserved 440 MiB, and halving it was the difference
    // between declining and running. Nothing has priced this number - not the fitter, which
    // cannot, and not this planner, which believed the fitter had.
    if (placement.n_ctx && !s.req.is_pinned("ctx-size")) {
        p.config.n_ctx = (int) placement.n_ctx;
        s.note("ctx-size", u64s(placement.n_ctx), Source::Policy,
               u64s(placement.n_ctx) + " tokens of context, as given: not weighed against the cache.",
               "the value this run was given, not a choice: the capacity fitter only picks a context when it "
               "is handed a zero and this planner always pins it, so nothing has weighed this number against "
               "what the memory it reserves would buy as expert cache");
    }
    p.config.n_gpu_layers = placement.n_gpu_layers;
    p.config.buft_overrides = placement.override_patterns;
    p.config.device_split.clear();
    for (const auto & d : placement.device_split)
        p.config.device_split.emplace_back(d.first, (int) d.second);

    // The two stages answer different questions, and where they disagree the disagreement is the
    // finding. The fitter solves CAPACITY - what fits where - and its answer is applied because it
    // is the only route to a device this engine has, and because a model that only fits with
    // layers on a device must keep them there. This planner owns the tier below and would not have
    // chosen the move: dense and expert halves alternate per layer, so the placement crosses the
    // host/device boundary twice per layer, and what a crossing costs is unmeasured. Saying so is
    // what stops a slow run from being read as the engine being slow.
    bool any_split_priced = false;
    for (const ComputeDevice & d : s.hw.devices)
        if (!d.is_cpu && d.split_seconds > 0.0) any_split_priced = true;
    if (placement.n_gpu_layers != 0 && !any_split_priced)
        s.note("placement-cost", "unpriced", Source::Unprobed,
               "Layers go to the device, but the cost of each hop to it is unknown.",
               "the capacity fitter placed layers on a device and that placement is applied, but this "
               "plan's cost model did not choose it and could not have: the move crosses the "
               "host/device boundary twice per layer and the price of a crossing is unmeasured here. "
               "If this run is slower than the same model with the device left out, that is the reason "
               "to check first");
}

void note_regime(Planning & s) {
    std::string brief;
    switch (s.p.regime) {
    case Regime::Fits:
        brief = "The whole model (" + size_brief(s.held_all()) + ") fits in the " + size_brief(s.usable) + " usable.";
        break;
    case Regime::ExpertsStream:
        brief = "Experts stream from storage: the model needs " + size_brief(s.held_all()) + ", " +
                size_brief(s.usable) + " is usable.";
        break;
    case Regime::DenseOversized:
        brief = "Even the dense weights (" + size_brief(s.held_dense()) + ") exceed the " + size_brief(s.usable) +
                " usable.";
        break;
    case Regime::NotMoe:
    case Regime::Unknown:
        brief = "Nothing to stream.";
        break;
    }
    const uint64_t tables = s.host_dense - s.held_dense();
    const std::string left_out = tables ? ", of which " + u64s(mib(tables)) +
                                              " MiB are embedding tables the run may leave mapped, weighed without"
                                        : "";
    s.note("regime", regime_name(s.p.regime), Source::Derived, brief,
           "on the host " + u64s(mib(s.host_all)) + " MiB (dense " + u64s(mib(s.host_dense)) + left_out + ") against " +
               u64s(mib(s.usable)) + " MiB usable, which is the " + u64s(mib(s.holdable)) +
               " MiB this process may hold (" + headroom_name(s.hw.holdable_from) + ") less a " + u64s(mib(s.margin)) +
               " MiB margin (" + overflow_name(s.hw.anon_overflow) + ")");

    if (s.air_short)
        s.note("residency", "not verified", Source::Derived,
               "Experts stream anyway: the model would fit with only " + size_brief(s.air) + " to spare.",
               "the host set fits with " + u64s(mib(s.air)) + " MiB to spare against the " + u64s(mib(s.held_all())) +
                   " MiB it would hold, and a reclaim is cheap here (" + overflow_name(s.hw.anon_overflow) +
                   "): a model that fits only just is reclaimed from underneath and refaults its weights one page "
                   "at a time, so the experts stream instead. Run without the planner to keep plain residency");
}

// The two outcomes of the first stage that leave the streamer nothing to do. True when the plan
// has declined and is complete.
bool declines_residency(Planning & s) {
    // dt:plan.resident
    if (s.placement.fitted && s.host_layers == 0) {
        s.p.regime = Regime::Fits;
        s.decline("the capacity fitter placed every layer's experts on a device; nothing is left on the host for "
                  "the streamer to serve");
        s.note("moe-stream", "off", Source::Measured, "Not streamed: every expert already sits on a device.",
               "no expert tensor remains on the host");
        return true;
    }
    if (s.p.regime == Regime::Fits) {
        s.decline("what is left on the host fits in this machine's residency budget; streaming it from flash "
                  "would only add reads that resident weights do not need");
        s.note("moe-stream", "off", Source::Derived, "Not streamed: the whole model fits in memory.",
               s.placement.fitted ? "the host residual fits: llama.cpp's placement is the whole plan"
                                  : "the model fits: hand the placement to llama.cpp instead");
        return true;
    }
    return false;
}
} // namespace plan_rules

} // namespace bmoe
