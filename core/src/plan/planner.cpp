// The planning rules. See bmoe/planner.h for the contract and the two invariants.
//
// Read the rules as a table rather than as code: each block is one knob, the fact that decides it,
// and what happens when that fact is missing. Nothing in them reads a platform, an architecture or a
// tensor name — the inputs carry no such thing — so the only way to add hardware is to teach an
// adapter to measure one more fact.
//
// Each block is a stage: a function over the Planning state (planning.h), kept with its family in a
// rule_*.cpp file, priced where it needs a price by cost_model.cpp. This file is the order they run in
// (plan_once), readable on one screen, and the passes around it (plan_from, plan_run). A reason that
// tells a person what to type spells the flag through the parameter table (flag_spelling), so a
// renamed flag cannot leave the rationale advising one that no longer parses.

#include "planning.h"

namespace bmoe {

namespace plan_rules {
namespace {

Plan plan_from(const RunConfig & base,
               const HardwareProfile & hw,
               const ModelProfile & model,
               const Placement & projected,
               const PlanRequest & req,
               const PlannerPolicy & pol,
               const Planning::LayersHome * home_from);

Plan plan_once(const RunConfig & base,
               const HardwareProfile & hw,
               const ModelProfile & model,
               const Placement & projected,
               const PlanRequest & req,
               const PlannerPolicy & pol,
               const Planning::LayersHome * home_from,
               uint64_t whole_room = 0,
               bool * whole_on_shared_device = nullptr) {
    Plan p;
    Planning s(base, hw, model, projected, req, pol, p);
    // Reported on every return below, early ones included, so no path can lose the move. A plan made
    // again from the layers brought home (plan_from) reports nothing here: that inner plan already
    // had the cores put behind it.
    struct Report {
        const Planning & s;
        bool * out;
        ~Report() {
            if (out) *out = s.whole_on_shared_device;
        }
    } report{s, whole_on_shared_device};
    s.whole_room = whole_room;
    if (home_from) s.home.considered = false;

    // The machine and the model, against each other.
    share_of_host(s);
    if (declines_unplannable(s)) {
        if (p.regime == Regime::NotMoe) {
            choose_shared_device_dense(s);
            place_draft_file(s);
        }
        return p;
    }
    choose_device_tier(s);
    size_budget(s);
    choose_graph_width(s);
    place_draft_file(s);
    classify_regime(s);
    apply_placement(s);
    price_layers_home(s);
    // The account of the device's split layers: said now where nothing is left to weigh, after the
    // ranking where it is.
    if (home_from)
        s.p.decisions.push_back(home_from->decision);
    else if (!s.home.decision.knob.empty() && !s.home.priced)
        s.p.decisions.push_back(s.home.decision);
    note_regime(s);
    choose_expert_staging(s);
    choose_device_cache_cpu_share(s);
    if (declines_residency(s)) {
        // Nothing is streamed and nothing ranked: the layers stay as the fitter put them.
        if (s.home.priced) {
            s.home.decision.brief = u64s(s.home.layers) + " layers keep their dense part on the device: not weighed, "
                                                          "nothing is streamed.";
            s.home.decision.reason = home_reason(s.home, "with nothing streamed there is no ranking to weigh bringing "
                                                         "them home in, so the fitter's placement stands");
            s.p.decisions.push_back(s.home.decision);
        }
        p.side_memory.host = s.held_all();
        choose_shared_device(s, s.held_all());
        // Resident, the cores still compute whatever the devices do not: the layers the fitter left on
        // the host, or all of them. Leaving the count at its default here ran a 24 GB card's 21 host
        // layers on 4 threads of a 32-core box, at 26 tok/s where 16 threads decoded at 47.5.
        leave_out_failed_devices(s);
        choose_threads(s);
        return p;
    }

    // What could leave the host beyond the first stage's placement, and why it does not.
    const DeviceSurvey devices = survey_devices(hw);
    note_extra_offload(s, devices);
    note_expert_compute(s, devices);

    // The memory ledger: the dense policy, then every row priced against the others.
    const bool pin_candidate = choose_dense_policy(s);
    p.dense_pending_bytes = dense_pending_bytes(s);
    s.host_model = host_model(s);
    calibrate_decode_cost(s);
    // Which lane the tables take is the ranking's answer, and the ranking does not spend the
    // reservation (it only labels a pinned lane), so one pricing settles what to take out of it
    // before the one the plan keeps.
    p.dense_pending_bytes -=
        unheld_table_bytes(s, allocate(hw, s.host_model, ledger_inputs(s, p.dense_pending_bytes), s.pol));
    AllocationInputs ai = ledger_inputs(s, p.dense_pending_bytes);
    const Allocation alloc = plan_prefill(s, ai);
    if (s.home.priced) {
        // Funded: the plan is made again with those layers on the host, so every line below - the
        // regime, the ledger, the cache - is the one of the placement the run will load.
        // dt:plan.layers-home.funded
        if (alloc.layers_home) {
            Planning::LayersHome home = s.home;
            home.decision.value = u64s(home.layers) + " home";
            home.decision.brief =
                u64s(home.layers) + " layers come home whole: the hops to the device cost more than it saves.";
            home.decision.reason = home_reason(home, "they come onto the host whole, for " + mib_text(home.bytes) +
                                                         " the ranking funded, and the devices keep the layers "
                                                         "they held whole");
            return plan_from(base, hw, model, home.whole, req, pol, &home);
        }
        s.p.decisions.push_back(s.home.decision);
    }
    p.allocation = alloc;
    settle_dense_pin(s, pin_candidate, alloc, ai);
    settle_mapped_tables(s, alloc);
    settle_cache_lock(s, alloc);
    charge_caller_cache(s);
    price_caller_cache(s, ai);
    note_ledger(s, alloc);
    note_hit_curve(s, alloc);
    if (!size_cache(s, alloc)) return p;
    note_kv_budget(s);
    note_checkpoint_budget(s);

    // The knobs each settled by one fact.
    choose_io_lanes(s);
    choose_direct_io(s);
    choose_release_mmap(s);
    disarm_lossy(s);
    choose_gate_mirror(s);
    choose_devices(s);
    note_shared_pool(s);
    note_overlap(s);
    choose_threads(s);
    return p;
}

// The line a streaming plan carries where the pass that holds the model whole gave it to no device
// that shares this memory: why, the memory the plan read, and what earlier loads here measured. The
// two sides can be several times apart, so a load that streams where others held the model whole
// has to say which input moved; without it the plan's output named nothing at all.
Decision not_held_whole(const Plan & whole, uint64_t room, const HardwareProfile & hw, const ModelProfile & model) {
    const Decision * why = nullptr;
    for (const Decision & x : whole.decisions)
        if (x.knob == "shared-device") why = &x;
    Decision d;
    d.knob = "held-whole";
    d.value = "off";
    d.source = why ? why->source : Source::Derived;
    d.brief = "Streamed: no device that shares this memory took the whole model (planned with " +
              size_brief(hw.residency_budget) + " available).";
    std::string measured;
    const MeasuredKnobs & mk = model.knobs;
    if (mk.shared_device_tps > 0.0 && mk.no_shared_device_tps > 0.0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "; an earlier load here decoded it held whole at %.2f tok/s on the device "
                      "against %.2f on the cores",
                      mk.shared_device_tps, mk.no_shared_device_tps);
        measured = buf;
    }
    d.reason = "planned with " + mib_text(hw.residency_budget) + " available of " + mib_text(hw.memory_total) +
               ", where the plan that streams the model may hold " + mib_text(room) + "; " +
               (why ? why->reason : std::string("the pass that holds it whole placed it on no device")) + measured;
    return d;
}

Plan plan_from(const RunConfig & base,
               const HardwareProfile & hw,
               const ModelProfile & model,
               const Placement & projected,
               const PlanRequest & req,
               const PlannerPolicy & pol,
               const Planning::LayersHome * home_from) {
    bool whole_on_shared_device = false;
    Plan p = plan_once(base, hw, model, projected, req, pol, home_from, 0, &whole_on_shared_device);
    back_with_cores(p, whole_on_shared_device);
    // ── a model the plan streams, on a machine whose device reads this same memory ──
    // llama.cpp would hold such a model whole on the device, and where that fits it can be the faster
    // run by far: on a laptop with integrated graphics a 21 GB model streamed with an 18 GiB cache
    // decoded at 12 tok/s, and llama.cpp with every layer on the GPU at 40. Nothing in the plan
    // above says which is faster, and no probe does (choose_shared_device), so where the model held
    // whole on the device stays inside what the streaming plan itself may hold of this pool, the
    // first load is asked: it opens the model there, compares its answers with the cores' and times
    // both (KnobTrialConfig::answer_device, answer_prompt_per_token), and keeps the device unless the
    // cores decode the model faster by the margin. The cores' rate there is the model held whole on
    // them, which is the most a stream on the same cores can reach, so a device the cores do not
    // beat is one the stream does not beat. Where the device does not keep the model, the session
    // reopens with the plan above, unchanged (RunConfig::fallback): the stream is what this engine
    // adds, and it serves wherever holding the model whole is not the faster run.
    if (p.regime != Regime::ExpertsStream || !p.config.moe.enabled || p.streaming_declined || !model.is_moe)
        return shared_device_cache(std::move(p), base, hw, model, projected, req, pol);
    // What the streaming plan may hold of this pool: its ledger's ceiling, the margin already off it.
    const uint64_t room = p.allocation.ledger.holdable_cap;
    // dt:plan.held-whole
    if (!devices_share_host_memory(hw) || projected.fitted || room == 0)
        return shared_device_cache(std::move(p), base, hw, model, projected, req, pol);
    // a cache size given by hand, on the host or on the device, asks for a stream, not the model held whole
    if (req.is_pinned("moe-stream") || req.is_pinned("cache-mb") || req.is_pinned("device-cache-mb"))
        return shared_device_cache(std::move(p), base, hw, model, projected, req, pol);
    Plan whole = plan_once(base, hw, model, projected, req, pol, home_from, room);
    if (whole.config.n_gpu_layers == 0 || whole.config.device_split.size() != 1 || whole.config.moe.enabled) {
        p.decisions.push_back(not_held_whole(whole, room, hw, model));
        return shared_device_cache(std::move(p), base, hw, model, projected, req, pol);
    }
    const std::string dev = whole.config.device_split.front().first;
    whole.config.fallback = std::make_shared<const RunConfig>(p.config);
    whole.fallback_memory = p.memory_to_open();
    std::string stream_knobs;
    for (const Decision & x : p.decisions)
        if (x.knob == "moe-stream" || x.knob == "cache-mb" || x.knob == "prefill-device" || x.knob == "dense-weights")
            stream_knobs += (stream_knobs.empty() ? "" : "; ") + x.knob + " " + x.value;
    Decision d;
    d.knob = "held-whole";
    d.value = dev;
    d.source = Source::Derived;
    d.brief = "Held whole on " + dev + " if it runs the model faster; otherwise streamed, with a " +
              size_brief((uint64_t) p.config.moe.cache_mb << 20) + " cache.";
    d.reason = "this model does not fit beside the room this machine asks for, and the plan that streams it may "
               "hold " +
               mib_text(room) + " of this memory, " + mib_text(p.allocation.ledger.held) + " of it with a " +
               u64s((uint64_t) p.config.moe.cache_mb) + " MiB expert cache. " + dev +
               " reads this same memory, and the model held whole there with its compute buffer stays inside that, "
               "so the load decides between the two on the model itself (shared-device says how); where " +
               dev + " does not keep it, the session reopens as the streaming plan (" + stream_knobs + ")";
    whole.decisions.push_back(d);
    return whole;
}

} // namespace

Plan plan_run_placed(const RunConfig & base,
                     const HardwareProfile & hw,
                     const ModelProfile & model,
                     const Placement & projected,
                     const PlanRequest & req,
                     const PlannerPolicy & pol) {
    // A model with no routing record of its own is priced on the prior curve, so the cache is ranked
    // and credited by one path whichever it has (bmoe/routing.h).
    // dt:plan.prior-curve
    if (!model.hit_curve.credited() && model.is_moe && model.expert_bytes > 0 && model.token_cycle_bytes > 0) {
        ModelProfile with_prior = model;
        with_prior.hit_curve = prior_hit_curve(model.expert_bytes, model.token_cycle_bytes);
        with_prior.hit_curve.rejected = model.hit_curve.rejected;
        return plan_run(base, hw, with_prior, projected, req, pol);
    }
    // Which backend drives each card, before anything is weighed on the card: the rules below then
    // see one device per card, the one that will run (bmoe/backend_choice.h).
    // dt:plan.backends
    if (req.is_pinned("device-list") || req.is_pinned("devices"))
        return plan_from(base, hw, model, projected, req, pol, nullptr);
    const BackendChoice choice = choose_backends(hw, (double) pol.min_backend_win);
    // Every rule sees one device per card, whichever backend drives it (#806).
    if (choice.left_out.empty())
        return plan_from(base, one_backend_per_card(hw, choice), model, projected, req, pol, nullptr);
    Plan p = plan_from(base, one_backend_per_card(hw, choice), model, projected, req, pol, nullptr);
    p.config.device_list = choice.keep;
    Decision d;
    d.knob = "device-list";
    for (const std::string & n : choice.keep)
        d.value += (d.value.empty() ? "" : ",") + n;
    d.source = Source::Measured;
    d.brief = "One backend per card, the fastest measured: " + d.value + ".";
    for (const std::string & w : choice.why)
        d.reason += (d.reason.empty() ? "" : "; ") + w;
    d.reason += "; on the same card the backend registered first is what llama.cpp keeps, and another replaces "
                "it only where it measured faster by the margin";
    p.decisions.insert(p.decisions.begin(), std::move(d));
    return p;
}
} // namespace plan_rules

void one_trial_a_load(KnobTrialConfig & t) {
    bool timed = false;
    for (int * side : {&t.device_tier, &t.width_side, &t.shared_device_side, &t.spec_side, &t.staging_side}) {
        if (*side < 0) continue;
        if (timed) *side = -1;
        timed = true;
    }
}

void one_trial_a_load(RunConfig & c) {
    one_trial_a_load(c.trial);
    if (c.fallback) {
        RunConfig f = *c.fallback;
        one_trial_a_load(f);
        c.fallback = std::make_shared<const RunConfig>(std::move(f));
    }
}

Plan plan_run(const RunConfig & base, const HardwareProfile & hw, const ModelProfile & model, const PlanRequest & req) {
    return plan_run(base, hw, model, Placement{}, req, PlannerPolicy::defaults());
}

Plan plan_run(const RunConfig & base,
              const HardwareProfile & hw,
              const ModelProfile & model,
              const Placement & placement,
              const PlanRequest & req) {
    return plan_run(base, hw, model, placement, req, PlannerPolicy::defaults());
}
namespace {
// The storage as this model's own decode met it on a load here, set on a copy of the probed facts, which every
// price then reads; `why` is what the plan says, empty where nothing was measured.
//
// The lanes' rate (MeasuredKnobs::decode_read_mibs), where it is slower than the probe's at the same slice and
// lane count: StorageFacts::rate_scale. Only for the lane count this plan reads with, as the decode's compute
// is only for its thread count. Never above the probe: a decode that read faster than the file read alone was
// served from the system's file cache, which held those bytes that once and promises nothing for the next load.
//
// What a major fault cost the decode's steps (MeasuredKnobs::decode_fault_s): StorageFacts::decode_fault_s, the
// rate a miss copied out of the mapping is priced at (miss_read).
HardwareProfile calibrate_storage(const HardwareProfile & probed,
                                  const ModelProfile & model,
                                  const RunConfig & base,
                                  const PlanRequest & req,
                                  std::string & why) {
    HardwareProfile hw = probed;
    hw.storage.rate_scale = 1.0;
    why.clear();
    const MeasuredKnobs & mk = model.knobs;
    hw.storage.decode_fault_s = mk.decode_fault_s;
    if (mk.decode_fault_s > 0.0) {
        char b[160];
        std::snprintf(b, sizeof(b), "a decode here spent %.0f us per major fault", 1e6 * mk.decode_fault_s);
        why = b;
    }
    const uint32_t slice = (uint32_t) model.expert_slice_bytes;
    if (!(mk.decode_read_mibs > 0.0) || mk.decode_io_lanes <= 0 || slice == 0) return hw;
    const uint32_t best = hw.storage.best_lanes(slice);
    const int lanes = req.is_pinned("io-threads")
                          ? base.moe.io_threads
                          : std::max(1, std::min<int>((int) best, MoeStreamConfig::io_threads_max));
    const double probe = hw.storage.rate_at(slice, (uint32_t) lanes);
    char b[360];
    // dt:plan.read-rate
    if (best == 0 || probe <= 0.0 || lanes != mk.decode_io_lanes) {
        std::snprintf(b, sizeof(b),
                      "a decode here read the experts at %.0f MiB/s on %d lane(s); this plan reads on %d, where the "
                      "storage probe %s, so a figure measured on another count does not answer for it",
                      mk.decode_read_mibs, mk.decode_io_lanes, lanes, probe > 0.0 ? "has its own rate" : "has none");
    } else {
        hw.storage.rate_scale = std::min(1.0, mk.decode_read_mibs / probe);
        std::snprintf(b, sizeof(b),
                      "a decode here read the experts at %.0f MiB/s on %d lane(s), where the storage probe read this "
                      "model's %u KiB slices at %.0f: %s",
                      mk.decode_read_mibs, lanes, slice >> 10, probe,
                      hw.storage.rate_scale < 1.0 ? "every flash read is priced at the decode's rate"
                                                  : "the probe's rate stands, since a decode that read faster was "
                                                    "served from the file cache, which promises nothing for the next "
                                                    "load");
    }
    why = why.empty() ? std::string(b) : why + "; " + b;
    return hw;
}
} // namespace

Plan plan_run(const RunConfig & base,
              const HardwareProfile & probed,
              const ModelProfile & model,
              const Placement & projected,
              const PlanRequest & req,
              const PlannerPolicy & pol) {
    std::string read_why;
    const HardwareProfile hw = calibrate_storage(probed, model, base, req, read_why);
    Plan p = plan_rules::plan_run_placed(base, hw, model, projected, req, pol);
    if (!read_why.empty() && std::none_of(p.decisions.begin(), p.decisions.end(),
                                          [](const Decision & d) { return d.knob == "read-rate"; })) {
        Decision d;
        d.knob = "read-rate";
        const bool scaled = hw.storage.rate_scale < 1.0;
        char v[32];
        std::snprintf(v, sizeof(v), "x%.2f", hw.storage.rate_scale);
        d.value = scaled ? v : "probed";
        d.source = scaled || hw.storage.decode_fault_s > 0.0 ? Source::Measured : Source::Derived;
        d.brief = scaled ? "Flash reads priced at the rate a decode here read them."
                  : hw.storage.decode_fault_s > 0.0
                      ? "Reads the cache copies out of the mapping priced at what a fault cost a decode here."
                      : "Flash reads priced at the storage probe's rate.";
        d.reason = read_why;
        p.decisions.push_back(d);
    }
    plan_rules::cap_failed_width(p, model, req);
    // The rules after the placement weigh one device per card too, as plan_run_placed's did.
    const HardwareProfile one_per_card =
        req.is_pinned("device-list") || req.is_pinned("devices")
            ? hw
            : one_backend_per_card(hw, choose_backends(hw, (double) pol.min_backend_win));
    // A rule after the staging one may have started a trial of its own: settled before the draft's rule,
    // which arms its side only on a configuration validate() accepts, and again on what is handed over.
    one_trial_a_load(p.config);
    plan_rules::choose_cache_warm(p, one_per_card, model, req, pol);
    plan_rules::choose_spec(p, base, one_per_card, model, projected, req, pol);
    // dt:plan.staging.drafting
    // A draft armed after the copy's rule (choose_spec decides last): a load that drafts keeps no rate
    // for the copy's side (record_side_rate), so the copy's trial would be armed again on every load and
    // never close. The load serves the side the copy's rule chose and times nothing for it.
    if (p.config.spec.enabled()) p.config.trial.staging_side = -1;
    plan_rules::choose_record_unstreamed(p, model, req);
    one_trial_a_load(p.config);
    settle_prompt_device(p.config);
    plan_rules::note_unused_named_devices(p, hw, req);
    plan_rules::note_layers_home(p, req);
    return p;
}

} // namespace bmoe
