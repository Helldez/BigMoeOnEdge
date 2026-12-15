// A model on a device that reads the host's own memory: held whole there, or streamed into a device
// expert cache in the same pool. See planner.cpp for how the rules are read.

#include "planning.h"

#include <optional>

namespace bmoe {
namespace plan_rules {
namespace {

// ── a model held in memory, on a device that reads that same memory ─────────────
// The capacity fitter's answer is set aside on such a machine because its arithmetic counts one pool
// twice (apply_placement). That settles capacity, and capacity is not the question here: the model is
// in this pool either way, so running it on the device frees nothing and costs nothing. What is left
// is which engine serves this machine's requests faster, and it is priced: a request's decoded tokens
// at the rate each processor applies a real layer of this model one token wide, its prompt at the
// rate each applies it as wide as a prompt, both probed here with the host's results. The cores are
// the side in force; the device takes the model where the request is shorter there by the margin.
// The load times the decode of the side it serves (MeasuredKnobs::shared_device_tps), and once both
// sides have one their ratio replaces the probe's; the load that compares a model's answers also
// times both sides' prompt (shared_device_prompt_tps), and with those the whole request is weighed on
// the loads' own measurements, by the rule that load decided by (bmoe/serving_side.h).
//
// A probe of one layer does not always predict the whole model's decode: on a unified-memory laptop
// the one-token probe read the cores 60% ahead (109 GiB/s against 67) while the model itself decoded
// 54 tok/s on the GPU against 40 on the cores; a laptop iGPU through one backend decoded a 1.7B model 28%
// faster than its cores, and one through another 37% slower (#602, #375). Timing both sides as loads of
// their own caught those, and cost every first load the model's reopening, so no load is opened to
// try the device: a machine like that laptop keeps the cores unless its prompts decide it.
//
// The whole model or none of it: a partial placement crosses the boundary twice per split layer, the
// shape measured slower on a phone. One device, named, so llama.cpp does not divide the layers between
// two backends that drive the same silicon. A candidate has to have computed the host's results in
// the probes, one token wide and as wide as a prompt (ComputeDevice::identity_ok, wide_identity_ok),
// since the prompt runs there too, run its expert matmul in the file's own format, take the mapped
// weights without a repack (hard rule 2), and have room for the compute buffer it reserves beside the
// model in this pool. Whether its weights then stay the file's mapping or are copied into the device's
// own buffers is the backend's (host_ptr_verified); either way they occupy this pool once, and the plan
// says which.
//
// The probes are a filter, not the guarantee. Each computes a part of a model in isolation (a
// synthetic matmul, one layer's matrices where the model has experts, nothing of the model at all
// where it has none), and a device can pass every one and still not compute a given model: on a 16 GB
// unified-memory laptop a 256M vision model at 8 bits wrote one repeated character with every layer on the GPU and
// sane text on the cores, where two other dense models were correct on the same GPU and the probes
// passed for all three. What a model answers on a device is only known by decoding the model there, so
// the load that moves it compares the two before it serves (KnobTrialConfig::answer_device) and the
// record keeps the word (MeasuredKnobs::device_answers): a device whose answers for this model
// differed here is no candidate, and one that matched is not compared again.
// What a device applies this model's weights at, one token wide: on one real layer of the model where
// that was probed, its memory bandwidth otherwise.
double layer_rate_of(const Planning & s, const ComputeDevice & d) {
    const double r = s.model.is_moe ? d.expert_gibs : d.dense_gibs;
    return r > 0.0 ? r : d.memory_bandwidth_gibs;
}

// Why a device was left out, in words for the person who named it (Plan::kept_out): both rules of this
// file refuse on the same facts, so each is worded once.
constexpr const char * k_out_failed = "it failed its check on this machine";
constexpr const char * k_out_differs = "its results for this model did not match the CPU's";
constexpr const char * k_out_unchecked = "it has not been shown to give the CPU's results for this model";
constexpr const char * k_out_format = "it cannot compute this model in the format of this file";
constexpr const char * k_out_cached = "it cannot compute this model's experts from a cache in its memory";
constexpr const char * k_out_layout =
    "it needs the model's weights in a layout of its own, which this file does not have";
constexpr const char * k_out_untimed = "its speed at writing this model's answer could not be measured";
constexpr const char * k_out_room = "there is not enough free memory to hold this model's layers on it";
constexpr const char * k_out_loads = "loads of this model on it failed on this machine";

struct SharedDeviceCandidate {
    const ComputeDevice * dev = nullptr;
    uint64_t compute = 0; // the compute buffer it reserves, from the fitter's projection
    uint64_t own = 0;     // what of the move its private memory takes off this pool (device_private_share)
    std::string refused;  // why each device that is not one is not, "; "-separated
    std::vector<std::pair<std::string, std::string>> kept_out; // the same, in a person's words
    std::string differed; // the ones the record refused: their answers for this model differed, ", "-separated
};

// What of `in_own_buffers` bytes a device keeps in buffers of its own lands in memory the host never
// counted, and so is not taken from this pool (ComputeDevice::private_memory_total): no more than is
// free there. 0 on a device with no private memory, which leaves every rule that asks as it was.
uint64_t device_private_share(const ComputeDevice & d, uint64_t in_own_buffers) {
    return std::min(d.private_memory_free, in_own_buffers);
}

// What a device holds with every layer of the model on it, besides an expert cache: `weights`, the
// whole context and the compute buffer it reserves, at the placement's width.
uint64_t held_with_every_layer(const Placement & pl, const ComputeDevice & d, uint64_t weights) {
    return weights + pl.raw_host_context_bytes + pl.device_context_bytes + compute_buffer_on(pl, &d);
}

// The weights a device holds with every layer on it while the routed experts stay on the host: every
// other group, less a table the graph gathers by row, which llama.cpp keeps on the host.
uint64_t layer_weights_without_experts(const ModelProfile & m) {
    uint64_t bytes = 0;
    for (size_t g = 0; g < (size_t) WeightGroup::count; ++g) {
        const GroupDemand & group = m.group((WeightGroup) g);
        if ((WeightGroup) g != WeightGroup::Experts && !group.row_gatherable) bytes += group.bytes;
    }
    return bytes;
}

// What a device's backend says it can still take (ggml_backend_dev_props::memory_free), less the room
// the fitter leaves on every device (Placement::device_margin_bytes): the bound on everything a plan
// puts in the buffers a device addresses, the file's pages it maps included. A device that reads the
// host's memory has one of its own below the host's figures: its driver keeps a working set. On a 16
// GB unified-memory desktop that was 12.1 GiB, and a device expert cache of 8.8 GiB beside the
// model's dense weights, its context and its compute buffer overran it by 70 MiB: every allocation was
// accepted, and the first command buffer failed (#860). Of a device whose backend states nothing (0),
// nothing is asked here: the host's figures stay its only bound.
std::optional<uint64_t> device_bound(const ComputeDevice & d, const Placement & pl) {
    if (d.memory_free == 0) return std::nullopt;
    return d.memory_free > pl.device_margin_bytes ? d.memory_free - pl.device_margin_bytes : 0;
}

// The weights of a model held on `d` that sit in buffers of its own: all of them where the backend
// copies them, none where the device reads the file's pages in place.
uint64_t weights_in_own_buffers(const ComputeDevice & d, uint64_t weights) {
    return is_yes(d.host_ptr_verified) && is_yes(d.host_ptr_buffers) ? 0 : weights;
}

// The device a whole model held in `resident` bytes of this pool could move to, or none and why.
SharedDeviceCandidate shared_device_candidate(const Planning & s, uint64_t resident) {
    SharedDeviceCandidate c;
    const bool cheap = reclaim_is_cheap(s.hw.anon_overflow);
    // The room a move has to leave beside the model where this machine takes pages back cheaply
    // (PlannerPolicy::fits_air_ratio), measured against what the move is weighed against. Where part of
    // the model could stream instead, holding it whole is itself the choice that bar guards, and the
    // move has to clear it for the whole model as residency did. Where nothing could stream, the cores
    // hold the whole model on every plan, so the bar applies to what the move adds to this pool: its
    // compute buffer, and the weights as well where the backend copies them into buffers of its own
    // (they are then this process's memory rather than the file's pages the system reads back). On a
    // 16 GB laptop a 2B dense model was kept on the cores because 1638 MiB left beside it fell short of
    // the 2670 MiB it holds, which the cores held all the same.
    const bool could_stream = s.model.is_moe;
    // Both are what lands in this pool: the share the device's private memory takes is not here.
    const uint64_t base_host_compute = std::min(resident, s.placement.raw_host_compute_bytes);
    const uint64_t base_host_context = std::min(resident - base_host_compute, s.placement.raw_host_context_bytes);
    const uint64_t base_weights = resident - base_host_compute - base_host_context;
    const auto air_needed = [&](const ComputeDevice & d, uint64_t compute) {
        const bool in_place = is_yes(d.host_ptr_verified) && is_yes(d.host_ptr_buffers);
        const uint64_t own = device_private_share(d, compute + weights_in_own_buffers(d, base_weights));
        const uint64_t added = compute + (in_place ? 0 : base_weights);
        const uint64_t base = could_stream ? resident : added;
        return (uint64_t) ((double) (base > own ? base - own : 0) * (double) s.pol.fits_air_ratio);
    };
    // Among several, the one that applies this model's weights fastest on one real layer at decode
    // width: a ranking only, since the timed decode is what decides against the cores.
    const auto layer_rate = [&](const ComputeDevice & d) { return layer_rate_of(s, d); };
    for (const ComputeDevice & d : s.hw.devices) {
        if (d.is_cpu || !may_answer(s.req, s.p.config, d)) continue;
        std::string why;
        const char * plain = k_out_room; // the rest of the list is about room
        // A shared-memory device the capacity fitter never placed a layer on has no projection of
        // its own (llama.cpp takes a device with no stated memory out of the fit), but the session
        // still reserves a compute buffer on it when the model is held whole there, sized like the
        // host's graph at this width (compute_buffer_on). A caller who names the device for the
        // answer (Writing the answer = HTP0) asks for it, so let it be weighed on that projection;
        // without a name this stays the old "never projected" refusal.
        const uint64_t projected = s.placement.device_compute_of(d.name);
        const uint64_t compute =
            projected > 0 ? projected
                          : (answer_devices_named(s.req, s.p.config) ? compute_buffer_on(s.placement, &d) : 0);
        // `resident` is s.held_all(): the weights held whole plus the host's own context and compute
        // buffer. Moving the model to this device replaces that host compute buffer with the
        // device's (compute_buffer_on gives the same figure where none was projected), so charge
        // the difference instead of counting both; and count the weights alone when the bar asks
        // what a copy of them adds.
        // What the move takes from this pool: the model and its compute buffer, less what lands in
        // memory of the device's own that the host never counted.
        const uint64_t own = device_private_share(d, compute + weights_in_own_buffers(d, base_weights));
        const uint64_t pooled = resident - base_host_compute + compute - own;
        // What the device holds of it, against what its backend says it can take.
        const uint64_t held = held_with_every_layer(s.placement, d, base_weights);
        const std::optional<uint64_t> bound = device_bound(d, s.placement);
        const std::string besides = own > 0 ? " (less the " + mib_text(own) + " of it held in " + d.name +
                                                  "'s own memory, which the host does not count)"
                                            : std::string();
        if (d.has_own_memory())
            continue; // the capacity fitter's device: not this question
        else if (s.model.knobs.device_answer(d.name) < 0) {
            why = "its answers for this model differed from the cores' on this machine";
            plain = k_out_differs;
            c.differed += (c.differed.empty() ? "" : ", ") + d.name;
        } else if (d.usable == Tri::No) {
            why = "it did not survive being probed";
            plain = k_out_failed;
        } else if (d.identity_ok != Tri::Yes) {
            why = "it has not been shown to compute the host's results on this model";
            plain = d.identity_ok == Tri::No ? k_out_differs : k_out_unchecked;
        } else if (d.wide_identity_ok != Tri::Yes) {
            // The whole model there runs every prompt there too, and a backend's batched kernel is not its
            // one-token path: on a phone a GPU matched the host one token wide and wrote garbage on a prompt.
            why = "it has not been shown to compute the host's results as wide as a prompt";
            plain = d.wide_identity_ok == Tri::No ? k_out_differs : k_out_unchecked;
        } else if (s.model.is_moe && d.runs_expert_op != Tri::Yes) {
            why = "it does not run this model's expert matmul in the file's own format";
            plain = k_out_format;
        } else if (d.needs_repack == Tri::Yes) {
            why = "it needs the weights repacked into a layout of its own, and the model loads as mapped";
            plain = k_out_layout;
        } else if (compute == 0) {
            why = "the compute buffer it would reserve was never projected";
            plain = k_out_untimed;
        } else if (bound && held > *bound) {
            why = "the " + mib_text(held) +
                  " it would hold (the model whole, its context and compute buffer) are past the " + mib_text(*bound) +
                  " its backend says it can take, less the fitter's margin";
        } else if (s.whole_room > 0 && pooled > s.whole_room)
            // Weighed against the plan that streams: on the device the whole model is this process's
            // memory, as that plan's cache and dense set are, so it may take what that plan would.
            why = "the " + mib_text(resident) + " the model holds whole and its compute buffer of " +
                  mib_text(compute) + besides + " are past the " + mib_text(s.whole_room) +
                  " the plan that streams it may hold of this memory";
        else if (s.whole_room > 0)
            ; // inside what the streaming plan may hold: the margin is already off that ceiling
        else if (pooled > s.usable)
            why = "its compute buffer of " + mib_text(compute) + " beside the " + mib_text(resident) +
                  " the model holds" + besides + " is past the " + mib_text(s.usable) + " usable";
        else if (cheap && s.usable - pooled < air_needed(d, compute))
            why = "its compute buffer of " + mib_text(compute) + " beside the " + mib_text(resident) +
                  " the model holds" + besides + " leaves " + u64s(mib(s.usable - pooled)) + " of the " +
                  mib_text(s.usable) + " usable, short of the " + mib_text(air_needed(d, compute)) +
                  " this machine's reclaim asks to be left beside " +
                  (could_stream ? std::string("a model held whole") : std::string("what the move adds"));
        if (!why.empty()) {
            c.refused += (c.refused.empty() ? "" : "; ") + d.name + ": " + why;
            c.kept_out.emplace_back(d.name, plain);
            continue;
        }
        if (!c.dev || layer_rate(d) > layer_rate(*c.dev)) {
            c.dev = &d;
            c.compute = compute;
            c.own = own;
        }
    }
    return c;
}
} // namespace

void choose_shared_device(Planning & s, uint64_t resident) {
    // dt:plan.shared
    if (s.placement.fitted || !s.devices_share_host_memory) return;
    if (const char * set = first_pinned(s.req, {"gpu-layers", "device-split", "tensor-overrides"})) {
        s.p.kept_by_setting = set;
        return;
    }
    // Devices the caller named to write the answer ask for the model there, so the one that can take it
    // does, whatever the cores' rate; any other list of theirs is left as it is.
    const bool named = answer_devices_named(s.req, s.p.config);
    if (!named && any_pinned(s.req, {"devices", "device-list"})) return;
    // One decision is timed a load: another one this plan left pending goes first.
    const KnobTrialConfig & pending = s.p.config.trial;
    if (pending.device_tier >= 0 || pending.width_side >= 0) return;
    const char * knob = "shared-device";
    const SharedDeviceCandidate cand = shared_device_candidate(s, resident);
    s.p.kept_out = cand.kept_out;
    if (!cand.dev) {
        // A device the record refused is this machine's own measurement of this model, and the line
        // says so: it is not a device that could not, it is one that did and answered differently.
        if (!cand.differed.empty())
            s.note(knob, "cpu", Source::Measured,
                   "The model runs on the CPU: " + cand.differed + " did not give the CPU's answers for it here.",
                   "a device that reads this memory could run the whole model at no cost in capacity, but " +
                       cand.refused);
        else if (!cand.refused.empty())
            s.note(knob, "cpu", Source::Derived, "The model runs on the CPU: no device that shares this memory can.",
                   "a device that reads this memory could run the whole model at no cost in capacity, but " +
                       cand.refused);
        return;
    }
    const ComputeDevice & dev = *cand.dev;
    RunConfig & c = s.p.config;
    KnobTrialConfig & trial = c.trial;
    const MeasuredKnobs & mk = s.model.knobs;
    const double on = mk.shared_device_tps, off = mk.no_shared_device_tps;
    const double m = (double) s.pol.min_backend_win;
    const std::string margin = pct_text(m);
    const std::string held = is_yes(dev.host_ptr_verified) && is_yes(dev.host_ptr_buffers)
                                 ? "its weights stay the file's mapping, which the device reads in place"
                                 : "its weights are copied into the device's own buffers, which are this same "
                                   "memory, and the mapping's pages are left for the system to reclaim";
    const std::string place =
        "every layer could run on " + dev.name + " at no cost in capacity, since it reads this memory: " + held +
        ", and its compute " + "buffer, " + mib_text(cand.compute) + ", fits beside the model" +
        (cand.own > 0
             ? ", " + mib_text(cand.own) + " of it in " + dev.name + "'s own memory, which the host does not count"
             : std::string());
    char measured[128];
    std::snprintf(measured, sizeof(measured), "%.2f tok/s on %s against %.2f on the CPU", on, dev.name.c_str(), off);

    const auto on_device = [&](Source src, const std::string & brief, const std::string & reason) {
        const int layers = (int) layer_slots(-1, s.model).count(); // every slot
        c.n_gpu_layers = layers;
        c.buft_overrides.clear();
        c.device_split.assign(1, {dev.name, layers});
        s.whole_on_shared_device = true;
        // The probes let the device through; what this model answers there is compared by the load
        // that moves it, once: a device the record already confirmed for it is not asked again.
        const bool confirmed = mk.device_answer(dev.name) > 0;
        if (!confirmed) trial.answer_device = dev.name;
        s.note(knob, dev.name, src, brief,
               place + "; " + reason +
                   (confirmed ? "; its answers for this model matched the cores' on this machine"
                              : "; the load compares its answers for this model with the cores' before it serves, "
                                "and reopens on the cores where they differ"));
    };
    const auto on_cores = [&](Source src, const std::string & brief, const std::string & reason) {
        s.note(knob, "cpu", src, brief, place + "; " + reason);
    };

    // A device that could not open this model is not named again until it reports more room than it
    // had when it failed, by PlannerPolicy::shared_device_regrowth: what a driver lets a device allocate
    // can grow (another program lets go of it, a setting raises it), and the cores stay behind it
    // (back_with_cores) if it still cannot. A failure with no figure beside it stands.
    const uint64_t failed_free = mk.shared_device_unviable_free_mib << 20;
    const bool more_room = failed_free > 0 && (double) dev.memory_free >
                                                  (double) failed_free * (1.0 + (double) s.pol.shared_device_regrowth);
    // The device is the side in force (challenger_wins): the cores take the model where its loads
    // failed and theirs did not, and never where theirs failed.
    const bool device_lost = lost(mk.shared_device_unviable) && !more_room;
    const bool cores_lost = lost(mk.no_shared_device_unviable);
    // dt:plan.shared.sides
    if (challenger_wins({0.0, device_lost}, {0.0, cores_lost}, m)) {
        s.p.kept_out.emplace_back(dev.name, k_out_loads);
        on_cores(Source::Measured, "The model runs on the CPU: loads with it on " + dev.name + " failed here.",
                 "loads of this model with every layer on " + dev.name + " failed on this machine" +
                     (failed_free > 0 ? ", with " + mib_text(failed_free) + " free on it then and " +
                                            mib_text(dev.memory_free) + " now"
                                      : std::string()));
        return;
    }
    // dt:plan.shared.named
    if (named) {
        on_device(Source::Operator, "Every layer runs on " + dev.name + ", as you set it.",
                  "the caller named it to write the answer, so it is not weighed against the cores");
        return;
    }
    if (cores_lost) {
        on_device(Source::Measured, "Every layer runs on " + dev.name + ": loads on the CPU failed here.",
                  "loads of this model on the cores failed on this machine");
        return;
    }
    // Until a load has timed both sides on this model here, the load decides, on the model itself. The
    // probes that let the device through each compute a part of a model, and they do not say which side
    // decodes the whole of it faster: on one unified-memory laptop they read the cores 60% ahead of a
    // GPU that decoded the model 35% faster, and on a laptop with integrated graphics 74% ahead of one
    // that decoded it at more than twice their rate. The load that moves the model compares its answers
    // with the cores' anyway, which decodes it on both; it times the two as it does, keeps the side a
    // request is shorter on (KnobTrialConfig::answer_prompt_per_token), and records both rates, so
    // every plan after this one reads a measurement. The device is the side opened because the
    // comparison needs the placement open; where the cores win the model is reopened on them, once.
    const bool both = on > 0.0 && off > 0.0;
    if (!both) {
        const RequestMix mix = request_mix(s, 0);
        const double per_token = mix.gen > 0.0 ? mix.prompt / mix.gen : 0.0;
        char weighed[200];
        std::snprintf(weighed, sizeof(weighed),
                      "a request here is %.0f prompt tokens and %.0f decoded (%s), so a prompt-wide graph's time "
                      "weighs %.1f tokens a decoded one",
                      mix.prompt, mix.gen, mix.words().c_str(), per_token);
        on_device(Source::Derived,
                  "Every layer opens on " + dev.name + ", and the load keeps whichever of it and the CPU is faster.",
                  "no load has timed this model on both sides here, and no probe of a part of a model says which "
                  "decodes the whole faster: the load times it one token at a time and as wide as a prompt on " +
                      dev.name +
                      " and on the cores, keeps the side a request is shorter on (the cores where they "
                      "are faster by the " +
                      margin + " margin, reopening on them) and records both rates; " + weighed);
        trial.answer_device = dev.name;
        trial.answer_prompt_per_token =
            (float) std::min(per_token, (double) KnobTrialConfig::answer_prompt_per_token_max);
        trial.shared_device_side = 1;
        return;
    }
    const RequestMix mix = request_mix(s, 0);
    // The device keeps the model unless the cores serve a request faster by the margin: the rule the
    // first load decided by (weigh_sides), so a plan made on its measurements does not undo it.
    const auto settle = [&](bool cores_sooner, const std::string & nums) {
        if (cores_sooner)
            on_cores(Source::Measured, "The model runs on the CPU, which serves this machine's requests faster.",
                     nums + ", past the " + margin + " margin");
        else
            on_device(Source::Measured,
                      "Every layer runs on " + dev.name + ": the CPU would not serve a request faster.",
                      nums + ", which the cores do not beat by the " + margin + " margin");
    };
    // The load that compared the answers also timed each side's prompt, as wide as the session computes
    // one: a request is then weighed on that load's own measurements, by its own rule. The probes below
    // time one layer's matmul at a width of their own, where a GPU and the cores can rank the other way
    // round from how they rank on a prompt.
    const double on_prompt = mk.shared_device_prompt_tps, off_prompt = mk.no_shared_device_prompt_tps;
    if (on_prompt > 0.0 && off_prompt > 0.0) {
        const double per_token = mix.gen > 0.0 ? mix.prompt / mix.gen : 0.0;
        const SideWeighing w = weigh_sides({on, on_prompt}, {off, off_prompt}, per_token, m);
        char nums[400];
        std::snprintf(nums, sizeof(nums),
                      "a request here is %.0f prompt tokens and %.0f decoded (%s); %s decodes at %.2fx the cores' "
                      "rate (%s) and computes this model's prompt at %.2fx (%.1f against %.1f tok/s, timed as wide "
                      "as a prompt runs), so a request takes %.2fx the time it takes on the cores",
                      mix.prompt, mix.gen, mix.words().c_str(), dev.name.c_str(), on / off, measured,
                      on_prompt / off_prompt, on_prompt, off_prompt, w.device_s / w.cores_s);
        settle(w.cores_sooner, nums);
        return;
    }
    // A record from before the prompt was timed: a request's time on each side, in the same unit: its
    // decoded tokens at the rate each processor applies a real layer of this model one token wide, and
    // its prompt at the rate each applies it as wide as a prompt, both probed here with the host's
    // results (a token reads the same bytes on either, so the bytes cancel). The decode's ratio is the
    // loads' own once both sides were timed.
    const double decode_host = s.model.is_moe ? s.hw.host_expert_rate() : s.hw.host_dense_rate();
    if (decode_host <= 0.0) {
        on_cores(Source::Unprobed, "The model runs on the CPU: its rate on this model was not measured.",
                 "the rate the cores apply this model's weights at was not probed, so a prompt's share of a "
                 "request has no unit to be weighed in, and nothing moves");
        return;
    }
    const double decode_dev = decode_host * on / off;
    const bool wide_probed = s.hw.host_wide_matmul_gibs > 0.0 && dev.wide_matmul_gibs > 0.0;
    const double gen = mix.gen, prompt = wide_probed ? mix.prompt : 0.0;
    const double t_cores = gen / decode_host + (prompt > 0.0 ? prompt / s.hw.host_wide_matmul_gibs : 0.0);
    const double t_dev = gen / decode_dev + (prompt > 0.0 ? prompt / dev.wide_matmul_gibs : 0.0);
    char nums[400];
    std::snprintf(nums, sizeof(nums),
                  "a request here is %.0f prompt tokens and %.0f decoded (%s); %s decodes at %.2fx the cores' rate "
                  "(%s) and computes a prompt-wide layer at %.2fx, so a request takes %.2fx the time it takes on "
                  "the cores",
                  prompt, gen, mix.words().c_str(), dev.name.c_str(), decode_dev / decode_host, measured,
                  wide_probed ? dev.wide_matmul_gibs / s.hw.host_wide_matmul_gibs : 0.0, t_dev / t_cores);
    settle(challenger_wins({t_dev, false}, {t_cores, false}, m), nums);
}

// The same question for a model with no experts. Nothing streams, so the cores hold the whole model
// whatever the regime says of the room beside it, and the question is asked on every regime: the
// candidate's own room test (shared_device_candidate) decides, and the plan says why where it refuses.
// Asked only where the model is held well, a 4B dense model on a 16 GB laptop with 6 GB available ran
// on the cores with no word about the device at all.
void choose_shared_device_dense(Planning & s) {
    size_budget(s);
    residency_regime(s); // the books the candidate reads: what the model holds here, the projector's side
    choose_shared_device(s, s.held_all());
}

// A whole model the plan moved onto a device that reads the host's memory (choose_shared_device),
// with the cores behind it as the configuration's other part (RunConfig::fallback). Such a device can
// refuse the allocation all the same: its driver may keep a ceiling of its own below the memory the
// host has, and an integrated GPU allowed 7.8 GiB of a 16 GB laptop refused a 9.3 GiB model the plan
// held whole, which ended the load. With the cores behind it the load serves from them instead, and
// keeps the failure (MeasuredKnobs::shared_device_unviable). A configuration that already carries its
// other part keeps it: a model the plan streams, tried whole on the device, falls back to the stream.
void back_with_cores(Plan & p, bool whole_on_shared_device) {
    if (!whole_on_shared_device || p.config.fallback || p.config.n_gpu_layers == 0) return;
    p.config.fallback = std::make_shared<const RunConfig>(held_on_cores(p.config));
}

// The streaming plan's lines, said again for the plan that computes every layer on `device` from the
// cache in its memory: the stream, its cache, what only acts on them, and who computes the prompt and
// the experts. What sized the cache (its floor, its hits, the ledger) stands: the memory is the same.
static void move_stream_account(Plan & q, const std::string & device, uint64_t cache_bytes, uint64_t host_bytes) {
    const std::string moved = "every layer is computed on " + device + " from a " + mib_text(cache_bytes) +
                              " expert cache in this same memory (device-cache-mb says why)";
    const auto said = [&](const char * knob, const std::string & value, const std::string & brief,
                          const std::string & reason) {
        restate(q, knob, value, Source::Derived, brief, moved + "; " + reason);
    };
    said("moe-stream", "off", "Off: " + device + "'s expert cache reads the experts it misses itself.",
         "the engine's own streamer serves experts computed on the CPU, and none are");
    said("cache-mb", "0", "Off: its memory is the device expert cache's, " + size_brief(cache_bytes) + ".",
         "a second cache would hold the same experts twice");
    said("prefill-device", "off", "Prompts run on " + device + " with every layer, so no second device is armed.",
         "a prefill device is for a prompt whose answer is computed elsewhere");
    said("experts", device, "Experts compute on " + device + ", from its cache.",
         "a miss is brought into the cache and computed there");
    overlap_yields_to_device_cache(q, device);
    drop_decisions(q, "extra-offload"); // "nothing more moves to the device": everything did

    // The ledger follows the cache. It is a device buffer now, which no reclaim can take back, so it is
    // charged as locked memory; and the prefill device it was sized beside is gone (the device holds
    // every layer and reads the prompt itself), so that device's rows go with it. Left as it was, the
    // plan printed the stream's account under a run that no longer had it. What the cache took of the
    // device's own memory (device_private_share) is not this pool's, and is not charged here.
    Ledger & l = q.allocation.ledger;
    l.rows.erase(std::remove_if(l.rows.begin(), l.rows.end(),
                                [](const LedgerRow & r) {
                                    return r.kind == LedgerKind::ExpertCache || r.kind == LedgerKind::Device ||
                                           r.kind == LedgerKind::DeviceSlots;
                                }),
                 l.rows.end());
    if (host_bytes > 0)
        l.rows.push_back({LedgerKind::ExpertCache, ledger_kind_name(LedgerKind::ExpertCache), host_bytes, true});
    l.held = l.locked = 0;
    for (const LedgerRow & r : l.rows) {
        if (r.in_turn) continue;
        l.held += r.bytes;
        if (r.locked) l.locked += r.bytes;
    }
    restate(q, "memory-ledger", mib_text(l.held), Source::Derived, ledger_brief(l), ledger_reason(l));
}

// ── a model the plan streams, its experts computed on a device that reads this same memory ──
// Where the device's memory is the host's, a cache of experts on it is no second copy: the streaming
// plan's expert cache, in the same pool, becomes the device's, its misses read from the file straight
// into the cache's slots (moe/cache_fill.h), and every layer computes on the device. Nothing else moves:
// the dense part is the same mapping either way. Measured on a 16 GB unified-memory laptop with a model
// four times its memory, the stream on the cores decoded at 3.6-6.3 tok/s and the device from such a
// cache at 13.6, the text identical. Whether it wins is this machine and this model: both sides are
// priced (the stream's own allocation, the cache from the device's rates, the model's hit curve and the
// storage's rate at the expert's size), the faster serves and is timed as it serves
// (MeasuredKnobs::device_cache_tps, no_device_cache_tps, which no device of its own sets on such a
// machine), and a side measured stands until the other is priced or measured past it by the margin.
// The stream stays behind it (RunConfig::fallback) where the device cannot open the model.
Plan shared_device_cache(Plan p,
                         const RunConfig & base,
                         const HardwareProfile & hw,
                         const ModelProfile & m,
                         const Placement & projected,
                         const PlanRequest & req,
                         const PlannerPolicy & pol) {
    // dt:plan.shared-cache
    if (p.regime != Regime::ExpertsStream || !p.config.moe.enabled || p.streaming_declined || !m.is_moe) return p;
    if (!devices_share_host_memory(hw) || m.n_moe_layer == 0 || m.n_expert_used == 0) return p;
    if (projected.all_expert_patterns.empty()) return p; // no adapter said how to name the experts
    if (const char * set =
            first_pinned(req, {"moe-stream", "gpu-layers", "tensor-overrides", "device-split", "cache-mb"})) {
        p.kept_by_setting = set;
        return p;
    }
    if (req.is_pinned("devices") && p.config.device_use == DeviceUse::CpuOnly) return p;
    // A size given by hand asks for this side at that size: the placement is still the plan's to make.
    // Skipping the side left the experts streamed on the cores beside a cache size nothing could use,
    // and the load failed on it. A size of 0 asks for no cache.
    const bool sized_by_caller = req.is_pinned("device-cache-mb");
    if (sized_by_caller && p.config.moe.device_cache_mb <= 0) {
        p.kept_by_setting = "device-cache-mb";
        return p;
    }
    const KnobTrialConfig & pending = p.config.trial;
    if (pending.device_tier >= 0 || pending.shared_device_side >= 0 || pending.width_side >= 0) return p;
    // The stream stays on the cores for a reason the plan shows on the cache's own setting.
    const auto keep_stream = [&p](std::string brief, std::string reason) {
        Decision d;
        d.knob = "device-cache-mb";
        d.value = "0";
        d.source = Source::Derived;
        d.brief = "Streamed on the cores: " + std::move(brief);
        d.reason = std::move(reason);
        p.decisions.push_back(std::move(d));
    };
    const ComputeDevice * dev = nullptr;
    const ComputeDevice * no_cached_op = nullptr; // refuses only the cache's form of the matmul
    for (const ComputeDevice & d : hw.devices) {
        if (d.is_cpu || !d.reads_host_memory() || !may_answer(req, p.config, d)) continue;
        // a device whose answers for this model differed from the cores' here is no candidate
        const char * out = d.usable == Tri::No                                                     ? k_out_failed
                           : d.identity_ok == Tri::No || m.knobs.device_answer(d.name) < 0         ? k_out_differs
                           : d.runs_expert_op != Tri::Yes                                          ? k_out_format
                           : !d.computes_cached_experts()                                          ? k_out_cached
                           : expert_rates(hw, d).device <= 0.0 || dense_rates(hw, d).device <= 0.0 ? k_out_untimed
                                                                                                   : nullptr;
        if (out) {
            p.kept_out.emplace_back(d.name, out);
            if (out == k_out_cached) no_cached_op = &d;
            continue;
        }
        if (!dev || expert_rates(hw, d).device > expert_rates(hw, *dev).device) dev = &d;
    }
    if (!dev && no_cached_op) {
        keep_stream(no_cached_op->name + " cannot compute the experts from a cache in its memory.",
                    no_cached_op->name +
                        "'s backend runs this model's expert matmul on a weight of its own and refuses it on a view of "
                        "a larger tensor, which is how the cache binds its slots: the cache would be allocated and "
                        "never read, the experts computed on the cores from the model's mapping");
        return p;
    }
    // The stream's cache becomes the device's, and the device's own memory, which the host never
    // counted, is room beside it: the cache is a buffer of the device's own, so it can grow by all of
    // what is free there without taking a byte more of this pool (device_private_share). 0 on a device
    // with none, which leaves the cache the stream's. A size given by hand is taken as given.
    //
    // The stream's cache was sized as memory offered to the kernel, which drops an offered entry
    // under pressure, so the margin left beside it was sized without it (Ledger::offered_raise). A
    // device buffer is never offered: the kernel can neither drop nor compress it, so the cache
    // gives that raise back and the margin stands whole. Kept, it took the margin on a 12 GB phone:
    // the plan held 5066 of 5066 MiB with 2554 MiB of them a cache on the NPU (#927).
    const uint64_t offered = (uint64_t) std::max(0, p.config.moe.cache_mb) << 20;
    const uint64_t stream_cache = offered - std::min(offered, p.allocation.ledger.offered_raise);
    const uint64_t own =
        dev && !sized_by_caller ? device_private_share(*dev, stream_cache + dev->private_memory_free) : 0;
    // Every layer computes on the device, so it holds the weights the experts leave, the context and its
    // compute buffer beside the cache, and what its backend says it can take bounds the four together
    // (device_bound): what is left of it beside the other three is the most the cache gets.
    const uint32_t now = (uint32_t) p.config.graph_width();
    const Placement at_now = projected.at_width(now);
    const std::optional<uint64_t> bound = dev ? device_bound(*dev, at_now) : std::nullopt;
    const uint64_t beside = dev ? held_with_every_layer(at_now, *dev, layer_weights_without_experts(m)) : 0;
    const uint64_t wanted = stream_cache + own;
    const uint64_t cache_bytes = sized_by_caller ? (uint64_t) std::max(0, p.config.moe.device_cache_mb) << 20
                                 : bound         ? std::min(wanted, *bound > beside ? *bound - beside : 0)
                                                 : wanted;
    const bool held_to_bound = !sized_by_caller && cache_bytes < wanted;
    if (dev && held_to_bound && cache_bytes < m.token_cycle_bytes) {
        keep_stream(dev->name + " cannot hold a cache beside the rest of the model.",
                    dev->name + "'s backend says it can take " + mib_text(*bound) +
                        " less the fitter's margin, and every layer there holds " + mib_text(beside) +
                        " beside a cache (the weights the experts leave, the context and the compute buffer): " +
                        "what is left is short of the " + mib_text(m.token_cycle_bytes) + " one token's experts take");
        p.kept_out.emplace_back(dev->name, k_out_room);
        return p;
    }
    // The device's token: every other byte at its dense rate, the hits at its expert rate, each miss read
    // from flash into its slot and then computed there (device_step_cost). The storage's rate at the
    // expert's slice is what the line below quotes for those reads.
    const uint32_t slice = (uint32_t) m.expert_slice_bytes;
    // what a miss is priced at: on the fill's lanes the plan sets below (the storage's best count), in place or
    // staged; on a count the caller typed, and copied out of the mapping where that count is none
    const int fill_lanes = req.is_pinned("device-cache-fill-lanes") ? p.config.moe.device_cache_fill_lanes : -1;
    const MissRead miss = dev ? miss_read(hw, *dev, slice, fill_lanes) : MissRead{};
    const uint32_t lanes = miss.lanes;
    const bool staged = miss.path == MissRead::Path::Staged;
    const DeviceStepCost cost = dev ? device_step_cost(hw, m, *dev, MissPath::Flash, fill_lanes) : DeviceStepCost{};
    const double routed = (double) m.group(WeightGroup::Experts).bytes_per_token;
    const double stream_s = p.allocation.seconds_per_token;
    if (!dev || cache_bytes < m.token_cycle_bytes || !cost.ok || routed <= 0.0 || stream_s <= 0.0) {
        if (dev) p.kept_out.emplace_back(dev->name, cache_bytes < m.token_cycle_bytes ? k_out_room : k_out_untimed);
        return p;
    }
    const double hit = std::clamp(expert_share_at(m, cache_bytes), 0.0, 1.0);
    const double cache_s = cost.seconds(routed, hit);
    const MeasuredKnobs & mk = m.knobs;
    // This side, whole, before the two are weighed: the draft's rule is asked on it, and a draft priced on a part
    // of it is priced on another configuration (without the fill's lanes every miss is a copy, and none pays).
    Plan q = p;
    RunConfig & c = q.config;
    const int layers = (int) layer_slots(-1, m).count(); // every slot
    c.n_gpu_layers = layers;
    c.device_split.assign(1, {dev->name, layers});
    c.buft_overrides = projected.all_expert_patterns;
    c.moe.enabled = false; // the misses are read into the slots; nothing else streams
    c.moe.cache_mb = 0;    // its memory is the device cache's now
    c.moe.cache_auto = false;
    c.prefill = RunConfig().prefill; // the device holds every layer: a prompt computes there too
    c.moe.device_cache_mb = (int) mib(cache_bytes);
    if (!req.is_pinned("force-cache")) // it allowed the size of a cache that is off now
        c.moe.force_cache = RunConfig().moe.force_cache;
    // The stream left no weight on a device, so the devices rule may have kept them all out (a cache size given by
    // hand also turns off the prefill device that otherwise keeps them in): every layer is on one now.
    if (c.device_use == DeviceUse::CpuOnly && !req.is_pinned("devices")) {
        c.device_use = DeviceUse::Auto;
        drop_decisions(q, "devices");
    }
    move_stream_account(q, dev->name, cache_bytes, cache_bytes - std::min(cache_bytes, own));
    if (!req.is_pinned("force-cache")) drop_decisions(q, "force-cache");
    // A prompt's wide passes borrow the cache's memory while they run (the cache empties before each and refills from
    // the misses after), so a pass as wide as the cache and the small batches' buffers hold together costs the answer
    // nothing; and on this side every pass re-reads each expert the cache does not hold, so a pass fewer is that read
    // fewer. Measured on a 16 GB laptop, a 35B MoE model, 2959-token prompt: 215 tok/s in 1024-token passes, 390 in one
    // pass, the decode's cache unchanged.
    //
    // The lend binds the cache inside the device's compute buffer, past what small batches use there, so
    // the two have to be one buffer. A backend that allocates its compute buffer in pieces smaller than
    // that keeps the cache in memory of its own beside it, and a pass widened on the lend then holds
    // both: on a 12 GB phone a 2.2 GiB cache beside a 2.8 GiB compute buffer for 4096-token passes, a
    // backend whose largest buffer is 512 MiB, took the memory from under the system. A size not read
    // is not one the lend can be shown to fit.
    const uint64_t small_bytes = at_now.device_compute_bytes;
    const bool lend_fits = dev->buffer_max_bytes > 0 && small_bytes + cache_bytes <= dev->buffer_max_bytes;
    uint32_t lent_width = 0;
    if (!req.is_pinned("device-cache-lend")) {
        c.moe.device_cache_lend = lend_fits;
        restate(q, "device-cache-lend", lend_fits ? "on" : "off", Source::Derived,
                lend_fits
                    ? "On: a long prompt borrows the cache's memory, so it is read in fewer passes."
                    : "Off: " + dev->name + " cannot hold the cache and a prompt's buffers in one piece of memory.",
                "the cache and the small batches' buffers take " + mib_text(cache_bytes + small_bytes) + ", and " +
                    dev->name + " allocates " +
                    (dev->buffer_max_bytes ? mib_text(dev->buffer_max_bytes) + " at most in one buffer"
                                           : std::string("a size it does not state")));
    }
    if (c.moe.device_cache_lend && !req.is_pinned("ubatch") && projected.compute_width > 0) {
        auto buffers = [&](uint32_t w) {
            const Placement at = projected.at_width(w);
            return at.raw_host_compute_bytes + at.device_compute_bytes; // one pool: the device reads host memory
        };
        const uint64_t room = buffers(now) + cache_bytes;
        const uint32_t w = narrowed_width(projected.compute_width, now, [&](uint32_t x) { return buffers(x) > room; });
        if (w > now) {
            c.n_ubatch = (int) w;
            lent_width = w;
            restate(q, "ubatch", u64s(w), Source::Derived,
                    u64s(w) + " tokens per pass: a prompt borrows the device expert cache's memory while it runs.",
                    "the streaming plan ran " + u64s(now) + " tokens wide beside the cache; here a pass takes the " +
                        "cache's memory only while it runs, so " + u64s(w) + " tokens fit in the " + mib_text(room) +
                        " the buffers and the cache hold together, and a prompt takes fewer passes. " +
                        flag_spelling("ubatch") + " sets it by hand");
        }
    }
    // a lane count or read-ahead the caller typed is a pin this rule keeps
    if (!req.is_pinned("device-cache-fill-lanes")) {
        c.moe.device_cache_fill_lanes = (int) lanes;
        restate(q, "device-cache-fill-lanes", u64s(lanes), Source::Derived,
                lanes > 0
                    ? u64s(lanes) + " parallel reads bring in the experts the cache misses: the count this storage "
                                    "reads them fastest at."
                    : "Off: a missed expert is copied from the model's mapping.",
                "the misses are " + miss.words());
    }
    // the router's own top-k, one layer ahead; a cache not filled in place only predicts (llama.cpp reads ahead only
    // into slots the host writes in place), which would cost the graph a prediction and buy nothing
    if (!req.is_pinned("device-cache-read-ahead")) {
        const uint32_t ahead = miss.path == MissRead::Path::InPlace ? m.n_expert_used : 0;
        c.moe.device_cache_read_ahead = (int) ahead;
        restate(q, "device-cache-read-ahead", u64s(ahead), Source::Derived,
                ahead > 0 ? "While a layer computes, the " + u64s(ahead) +
                                " experts the next one is likely to need are "
                                "read: as many as it uses per token."
                          : "Off: only a cache the CPU can write in place reads ahead.",
                "the next layer's router, applied to this layer's input, names them; it changes no output");
    }
    // Each side as this run would serve it: where the caller typed a draft, at what drafting loads measured
    // (tier_side_tps), and the cache priced with that draft's verify.
    const double cache_timed = tier_side_tps(p.config, req, mk, true);
    const double stream_timed = tier_side_tps(p.config, req, mk, false);
    const bool typed = req.is_pinned("spec");
    const double drafting_at = drafting_rate(c, hw, m, pol); // 0 where nothing drafts, or without a price
    const double alone_at = cache_timed > 0.0 ? cache_timed : typed && drafting_at > 0.0 ? drafting_at : 1.0 / cache_s;
    // A draft the plan itself would arm there (choose_spec, asked on this side) is part of what this side
    // decodes at, and the stream has none: its verify widens the reads from the file. Weighed without it, the
    // pair that decodes fastest is never served, since the draft's rule is asked only on the side that won:
    // on a 16 GB laptop a 35B model's cache without a draft was timed at 13 tok/s, the stream at 20 stood for
    // good, and the cache drafting with the model's own head, never tried, decodes at 33.
    // A plan made again with such a draft armed (price_draft_options) reads it the same way.
    Plan drafting = q;
    double with_draft = 0.0;
    // dt:plan.shared-cache.draft
    if (!typed && !sized_by_caller) {
        if (c.spec.uses_driver()) {
            const double timed = c.spec.is_mtp() ? mk.spec_tps : mk.drafter_tps;
            with_draft = timed > 0.0 ? timed : drafting_at;
        } else {
            with_draft = choose_spec(drafting, base, hw, m, projected, req, pol);
        }
    }
    const bool draft_counts = with_draft > alone_at;
    // The margin keeps a measured incumbent from flipping on noise. Between two prices there is no
    // incumbent: the stream's price ran 1.7x optimistic on a 16 GB unified-memory laptop (its reads
    // contend with the cores' compute) against 1.3x for the device's, so a margin there only hands
    // the first load to the stream. The faster price serves, and the load's own timing corrects it.
    const bool any_measured = cache_timed > 0.0 || stream_timed > 0.0;
    const double win = any_measured ? 1.0 + (double) pol.min_backend_win : 1.0;
    const double cache_at = draft_counts ? with_draft : alone_at;
    const double stream_at = stream_timed > 0.0 ? stream_timed : 1.0 / stream_s;
    char sides[768];
    std::snprintf(sides, sizeof(sides),
                  "%.2f tok/s with every layer on %s from a %s cache %s (%s; %.0f%% of a token's "
                  "routed bytes served, %s; misses %s%s) against %.2f streamed on the cores (%s)",
                  alone_at, dev->name.c_str(), size_brief(cache_bytes).c_str(), miss.path_words(),
                  cache_timed > 0.0 ? "measured on a load here" : "priced from the probed rates", 100.0 * hit,
                  expert_share_source(m), miss.words().c_str(),
                  staged ? ", since its backend does not let the host write its buffers in place" : "", stream_at,
                  stream_timed > 0.0 ? "measured on a load here" : "the stream's own price");
    std::string drafted;
    if (draft_counts) {
        char b[160];
        const bool timed = drafting.config.spec.is_mtp() ? mk.spec_tps > 0.0 : mk.drafter_tps > 0.0;
        std::snprintf(b, sizeof(b),
                      "; drafting there with %s it decodes at %.2f tok/s (%s), which is what it is weighed at",
                      drafting.config.spec.is_mtp() ? "the model's own head" : "its draft model", with_draft,
                      timed ? "measured on a load here" : "priced, and timed by the load that serves it");
        drafted = b;
    }
    const std::string margin = any_measured ? "the " + pct_text(pol.min_backend_win) + " margin" : "the other price";
    // A request is its decoded tokens and its prompt, and the two sides do not rank the same on both: on
    // a 16 GB unified-memory laptop the device cache decoded a 35B MoE model 40% faster than the stream and
    // computed a 1505-token prompt at 255 tok/s against 470. Where both sides served prompts here
    // (MeasuredKnobs::device_cache_prompt_tps), a request's time on each decides, its prompt as this
    // machine's requests bring one (request_mix), where both prompts were measured at lengths alike
    // (prompt_lengths_alike); otherwise the decode decides.
    const RequestMix mix = request_mix(mk, pol, 0);
    const double on_prompt = mk.device_cache_prompt_tps, off_prompt = mk.no_device_cache_prompt_tps;
    const RequestCosts rc =
        request_costs(side_rates(stream_at, off_prompt, mk.no_device_cache_prompt_at),
                      side_rates(cache_at, on_prompt, mk.device_cache_prompt_at), mix.prompt_per_token(), mix.prompt);
    const std::string weighed = drafted + weighed_words(rc, mix, "streamed", off_prompt, "from the cache", on_prompt);
    // The stream is the incumbent: the device takes over only past it by the margin, or where the
    // stream failed to open here; a device that failed to open stays out.
    // A device the caller named to write the answer is not weighed, only kept out where its loads failed.
    const bool named = answer_devices_named(req, p.config) && !lost(mk.device_cache_unviable);
    const bool device_wins = sized_by_caller || named ||
                             challenger_wins({rc.in_force_s, lost(mk.no_device_cache_unviable)},
                                             {rc.challenger_s, lost(mk.device_cache_unviable)}, win - 1.0);
    Decision d;
    d.knob = "device-cache-mb";
    if (!device_wins) {
        d.value = "0";
        d.source = stream_timed > 0.0 || cache_timed > 0.0 ? Source::Measured : Source::Derived;
        d.brief = "Streamed on the cores: on this machine that serves a request at least as fast as " + dev->name +
                  " from a cache in this memory.";
        d.reason = std::string(sides) + weighed +
                   (lost(mk.device_cache_unviable) ? std::string("; loads with the device cache failed on this machine")
                                                   : ", not past " + margin);
        // The stream serving here is timed, so the next plan reads it against the cache's price.
        if (stream_timed <= 0.0) p.config.trial.device_tier = 0;
        if (lost(mk.device_cache_unviable)) p.kept_out.emplace_back(dev->name, k_out_loads);
        p.decisions.push_back(d);
        return p;
    }
    q.allocation.seconds_per_token = alone_at > 0.0 ? 1.0 / alone_at : cache_s; // what this side is predicted at
    // served, and timed as it serves; a size given by hand is not the plan's, so its rate is not recorded as one
    if (cache_timed <= 0.0 && !sized_by_caller) c.trial.device_tier = 1;
    // The device computes this model whole now: its answers are compared with the cores' before it serves,
    // as for a model held whole there (KnobTrialConfig::answer_device), and where they differ the session
    // reopens as the stream. A device the record already confirmed for this model is not asked again.
    const bool confirmed = mk.device_answer(dev->name) > 0;
    if (!confirmed) c.trial.answer_device = dev->name;
    c.fallback = std::make_shared<const RunConfig>(p.config);
    d.value = u64s(mib(cache_bytes));
    d.source = sized_by_caller || named ? Source::Operator : cache_timed > 0.0 ? Source::Measured : Source::Derived;
    d.brief = "Every layer on " + dev->name + ", its experts from a " + size_brief(cache_bytes) +
              " cache in this memory filled from the file.";
    d.reason = (sized_by_caller ? "the cache's size was given by hand; "
                : named ? "the caller named " + dev->name + " to write the answer, so the prices do not decide; "
                        : std::string()) +
               std::string(sides) + weighed + (sized_by_caller || named ? std::string() : ", past " + margin) +
               "; the streaming plan's expert cache becomes the device's (the same memory)" +
               (own > 0 ? ", with " + mib_text(own) + " of " + dev->name +
                              "'s own memory beside it, which the host does not count"
                        : std::string()) +
               (held_to_bound ? ", held to the " + mib_text(cache_bytes) + " " + dev->name +
                                    "'s backend says it can take beside the " + mib_text(beside) +
                                    " every layer holds there, less the fitter's margin"
                              : std::string()) +
               (miss.path == MissRead::Path::InPlace
                    ? ", its misses read into the slots on " + u64s(lanes) + " lanes and the next layer's " +
                          u64s(m.n_expert_used) + " experts per token read ahead"
                    : std::string(", its misses ") +
                          (staged ? "read into host memory on " + u64s(lanes) + " lanes and uploaded (" + dev->name +
                                        " does not let the host write its buffers in place)"
                                  : std::string("copied out of the model's mapping (no fill lanes)")) +
                          ", with no read-ahead (only a cache filled in place reads ahead)") +
               "; where the device cannot open the model the session reopens as the stream" +
               (cache_timed > 0.0 ? "" : "; this load times its own decode as it serves") +
               (!c.moe.device_cache_lend && !lend_fits
                    ? "; a prompt does not borrow the cache's memory: the cache and the small batches' buffers (" +
                          mib_text(cache_bytes + small_bytes) + ") are not one buffer " + dev->name + " allocates (" +
                          (dev->buffer_max_bytes ? mib_text(dev->buffer_max_bytes) + " at most"
                                                 : std::string("its size unread")) +
                          "), so the cache is held beside the compute buffer and the passes keep their width"
                    : std::string()) +
               (lent_width > 0 ? "; a prompt borrows the cache's memory for passes " + u64s(lent_width) +
                                     " tokens wide, re-reading the experts it misses once per pass"
                               : std::string()) +
               (confirmed ? "; its answers for this model matched the cores' on this machine"
                          : "; the load compares its answers for this model with the cores' before it serves, and "
                            "reopens as the stream where they differ");
    q.decisions.push_back(d);
    return q;
}
} // namespace plan_rules

} // namespace bmoe
