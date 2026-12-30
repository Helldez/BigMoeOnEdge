// Which devices the run lists, and what may leave the host beyond the fitter's placement. See planner.cpp for how the
// rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

// ── the accelerator axis: what may leave the host BEYOND the fitter's placement ─
// Read the `placement` decision first: layers the fitter put on a device are already there,
// computed there, and none of this touches them. What follows is only about the residue the fitter
// left on the host - the experts this engine streams - and whether anything more can be done with
// them than running them on the CPU cores.
//
// Two facts settle this, and neither is a vendor name. A device whose memory IS the host's has no
// bandwidth of its own to win, and batch-1 decode is a chain of GEMVs that reads every weight once
// for a single multiply-accumulate: it is bandwidth-bound, so on such a device an offload moves the
// work without moving the bottleneck. A device with memory of its own wins in proportion to that
// memory's bandwidth, which is a number this profile does not yet carry.
//
// The streamed experts are separately constrained, and absolutely: the streamer serves a tensor by
// rebinding `data` onto the file's native layout, so a weight it serves must live in a host buffer
// that is not repacked. A device that only executes a repacked layout is excluded here by that
// property rather than by name, which is how an NPU with two native quant formats ends up excluded
// without a single line written for it.
DeviceSurvey survey_devices(const HardwareProfile & hw) {
    DeviceSurvey v;
    for (const ComputeDevice & d : hw.devices) {
        if (!d.is_cpu) ++v.n_accelerators;
        if (!d.has_own_memory()) continue;
        v.own_memory += d.memory_total;
        if (!v.candidate) v.candidate = &d;
    }
    return v;
}

void note_extra_offload(Planning & s, const DeviceSurvey & v) {
    const HardwareProfile & hw = s.hw;
    if (v.n_accelerators == 0) {
        // Three different answers, and only the first is about this machine. A build that compiled
        // no accelerator backend and found none beside itself will report a machine with no
        // accelerator on ANY hardware, which is a fact about the build being read as a fact about
        // the room.
        if (!hw.backends_looked)
            s.note("extra-offload", "none", Source::Unprobed,
                   "No device was looked for, so nothing more moves off the CPU.",
                   "nothing was enumerated because nobody went to look: the backend registry was never "
                   "asked, so this says nothing about what this machine has");
        else if (hw.backends_linked <= 1 && hw.backends_loaded == 0)
            s.note("extra-offload", "none", Source::Unprobed,
                   "This build has no accelerator support, so nothing moves off the CPU.",
                   "this build carries no accelerator backend and found none beside the executable, so it "
                   "would report a machine with no accelerator on any hardware. That is a property of the "
                   "build, not of this machine: configure the backends whose SDK is present, or ship them "
                   "as loadable libraries next to the binary");
        else
            s.note("extra-offload", "none", Source::Measured, "No device beyond the CPU was found.",
                   u64s(hw.backends_linked + hw.backends_loaded) +
                       " backends were registered and none of them offered a compute device beyond the "
                       "host CPU, so there was nothing to consider past what the fitter placed");
    } else if (v.own_memory == 0) {
        // Two claims used to be made here and only one of them was provable. That moving a weight
        // onto a device whose memory IS the host's frees nothing is arithmetic. That it "wins no
        // bandwidth" was an assumption, and a wrong one: on shared memory an accelerator can still
        // reach more of the bus than the cores do - which is measured elsewhere at roughly twice -
        // because a CPU core count is not a memory controller. So the capacity half is stated and
        // the bandwidth half is compared, or admitted unknown.
        const ComputeDevice * fastest = nullptr;
        for (const ComputeDevice & d : hw.devices) {
            if (d.is_cpu || d.memory_bandwidth_gibs <= 0.0) continue;
            if (!fastest || d.memory_bandwidth_gibs > fastest->memory_bandwidth_gibs) fastest = &d;
        }
        const std::string capacity = "every device here reads the host's own memory, so moving a weight onto "
                                     "one frees nothing: the capacity tier is inert. ";
        // "More" only past the policy's margin: see PlannerPolicy::min_backend_win for why a
        // difference inside the probe's own repeatability is not reported as a win.
        if (fastest && hw.host_bandwidth_gibs > 0.0 && fastest->memory_bandwidth_gibs > s.host_bandwidth_win)
            s.note("extra-offload", "none", Source::Measured,
                   "Nothing more moves to the device: it shares this memory, though it reads faster.",
                   capacity + "What is left is bandwidth, and here the device has more of it (" +
                       u64s((uint64_t) fastest->memory_bandwidth_gibs) + " against " +
                       u64s((uint64_t) hw.host_bandwidth_gibs) +
                       " GiB/s): what the fitter placed is worth having there, and the streamed experts "
                       "would be too if they could be handed over");
        else if (fastest && hw.host_bandwidth_gibs > 0.0)
            s.note("extra-offload", "none", Source::Measured,
                   "Nothing to move to the device: it shares this memory and reads no faster.",
                   capacity + "What is left is bandwidth, and here the device has no more of it (" +
                       u64s((uint64_t) fastest->memory_bandwidth_gibs) + " against " +
                       u64s((uint64_t) hw.host_bandwidth_gibs) + " GiB/s), so there is nothing to win");
        else
            s.note("extra-offload", "none", Source::Unprobed,
                   "Nothing more moves to the device: it shares this memory, its speed unmeasured.",
                   capacity + "What is left is bandwidth, and no device's own figure was measured here - "
                              "which is the number that would say whether an offload pays at all");
    } else if (v.candidate && v.candidate->memory_bandwidth_gibs <= 0.0) {
        s.note("extra-offload", "none", Source::Unprobed, "Nothing more moves to the device: its speed is unmeasured.",
               "a device with " + mib_text(v.own_memory) +
                   " of its own is present and the fitter has already used it; moving anything FURTHER "
                   "would turn on its memory bandwidth, which is unmeasured here");
    } else {
        s.note("extra-offload", "none", Source::Policy, "Nothing beyond the layer placement moves to a device.",
               "the fitter has already placed what fits on the devices - see the placement line above - and "
               "placing weights across devices is a capacity problem it solves exactly; this planner owns "
               "the tier below it and does not second-guess it");
    }
}

// Where the streamed experts are COMPUTED, which is a different question from where they live. They
// must live in a host buffer - that is absolute, since serving one means rebinding its pointer onto
// the file's native layout, and a repack replaces exactly that layout. But a device that offers a
// host buffer reads that same memory directly, so it can execute over the bytes we read from flash
// without a copy and without a repack, and the pair of properties is one device's answer rather
// than a class of hardware.
//
// Whether it is worth doing is a second question, and the honest gate is not "is there a device"
// but "is compute even on the critical path". Reading an expert costs far more than multiplying by
// it, so where the stall dominates the engine that computes is irrelevant and moving the work buys
// nothing. Where the cache is large enough that most tokens hit, the compute emerges and the faster
// engine is worth having. Both halves of that comparison need a bandwidth figure for the device, and
// until one is measured this stays a stated unknown rather than a decision - which on the machines
// where it matters most, the ones whose memory is unified, is the whole of the difference between an
// idle accelerator and a used one.
void note_expert_compute(Planning & s, const DeviceSurvey & v) {
    const HardwareProfile & hw = s.hw;
    const ComputeDevice * host_capable = nullptr;
    for (const ComputeDevice & d : hw.devices) {
        if (d.is_cpu) continue; // the CPU is where they already are
        if (!is_yes(d.host_buffer) || d.runs_expert_op != Tri::Yes || d.needs_repack == Tri::Yes) continue;
        host_capable = &d;
        break;
    }
    const bool repack_blocks = v.candidate && v.candidate->needs_repack == Tri::Yes;
    if (host_capable && !s.pol.streamer_serves_device_memory)
        s.note("experts", "host", Source::Derived, "Experts compute on the CPU: no device can reach streamed memory.",
               std::string("this device could compute them on paper - it offers a host buffer and runs the "
                           "model's own layout - and it still cannot. The streamer rebinds every expert onto "
                           "memory it reserved itself, which no device was given access to; and a host buffer "
                           "type would not survive the load anyway, since a mapped model has one substituted "
                           "for the CPU's. ") +
                   (is_yes(host_capable->host_ptr_buffers)
                        ? "This device can wrap memory a caller already owns, which is the one opening: the "
                          "streamer's own reservations would have to be handed over that way"
                    : host_capable->host_ptr_buffers == Tri::No
                        ? "This device cannot wrap memory a caller already owns, so there is no opening here "
                          "at all"
                        : "Whether this device can wrap memory a caller already owns - the one opening left - "
                          "is unprobed. What it advertises is a blanket promise, and a backend whose support "
                          "is conditional declines to make one while implementing the call anyway, so the "
                          "absence of a yes decides nothing here"));
    else if (host_capable && host_capable->memory_bandwidth_gibs <= 0.0)
        s.note("experts", "host", Source::Unprobed, "Experts compute on the CPU: the device's speed is unmeasured.",
               "this device offers a host buffer and executes this model's expert matmul on the file's own "
               "layout, so streamed experts could be computed on it - but what that is worth is the ratio of "
               "its bandwidth to the host's, and its own is unmeasured here");
    else if (host_capable && hw.host_bandwidth_gibs > 0.0 &&
             host_capable->memory_bandwidth_gibs > hw.host_bandwidth_gibs)
        s.note("experts", "device", Source::Measured,
               "Experts belong on " + host_capable->name + ", at " +
                   u64s((uint64_t) host_capable->memory_bandwidth_gibs) + " GiB/s against the CPU's " +
                   u64s((uint64_t) hw.host_bandwidth_gibs) + ".",
               "this device offers a host buffer, executes the model's own layout, and reaches " +
                   u64s((uint64_t) host_capable->memory_bandwidth_gibs) + " GiB/s against the host's " +
                   u64s((uint64_t) hw.host_bandwidth_gibs) +
                   ": once the streamer can hand it their memory, "
                   "this is where they belong");
    else
        s.note("experts", "host", Source::Derived,
               repack_blocks ? "Experts compute on the CPU: the device needs a different weight layout."
                             : "Experts compute on the CPU, from memory the streamer controls.",
               repack_blocks ? "a streamed expert must keep the file's native layout so its pointer can be "
                               "rebound, and the device here executes only a repacked layout"
                             : "a streamed expert must live in a host buffer whose pointer we may rebind onto "
                               "the file's native layout");
}

// ── which devices the run lists ─────────────────────────────────────────────────
// A device that did not survive its probe stays out of the run, whatever else is decided. This is
// not a preference: what ended the probe - a driver without a function the backend calls, a build
// with no code for that device, a device that never answers - would end the run the same way, at
// load. The devices that did survive carry what the fitter placed on them, and the run lists them by
// name, so llama.cpp's default list does not hand the failed one back. With nothing placed on them,
// the host carries it, unless a different device was armed for the prefill, which is then the only
// one listed.
//
// And where nothing is going on a device, no device should be in the graph. It is not enough to
// decline a placement: a registered backend collects work on its own, and every piece it collects
// is a crossing. Measured with zero layers placed - 61 splits a token, and a build carrying the
// backend losing to one without it. A caller who wants the device anyway pins the knob.
// Returns whether a device failed, which settles the knob. Asked on every path, the resident one
// too: there the fitter's placement is the whole plan, and an unnamed list would load the failed
// device beside the layers.
bool leave_out_failed_devices(Planning & s) {
    RunConfig & c = s.p.config;
    std::string broken;
    for (const ComputeDevice & d : s.hw.devices)
        if (!d.is_cpu && d.usable == Tri::No)
            broken += (broken.empty() ? "" : "; ") + d.name + ": " + d.unusable_reason;
    // dt:plan.devices
    if (!broken.empty()) {
        bool dropped = false;
        const std::vector<std::string> alive = surviving_devices(s.hw, c.device_list, &dropped);
        if (s.req.is_pinned("devices")) {
            s.note("devices", "as set", Source::Operator, "Devices as you set them, though one failed its check.",
                   "set by the caller, and left alone - but a device here failed its probe (" + broken +
                       "), and a run that lists it may end the same way");
        } else if (!alive.empty() && c.n_gpu_layers != 0) {
            if (dropped) c.device_list = alive;
            std::string names;
            for (const std::string & n : alive)
                names += (names.empty() ? "" : ",") + n;
            s.note("devices", names, Source::Measured,
                   "A device that failed its check is left out; the others run the model.",
                   "a device was probed in a process of its own and did not survive it (" + broken +
                       "): it is kept out of the run, and the devices that survived keep what the fitter "
                       "placed on them");
        } else {
            if (!c.prefill.enabled()) c.device_use = DeviceUse::CpuOnly;
            c.n_gpu_layers = 0;
            c.device_split.clear();
            s.note("devices", c.prefill.enabled() ? "prefill device only" : "cpu only", Source::Measured,
                   "A device that failed its check is left out of the run.",
                   "a device was probed in a process of its own and did not survive it (" + broken +
                       "): it is kept out of the run, which is the only way the run starts");
        }
        return true;
    }
    return false;
}

void choose_devices(Planning & s) {
    if (leave_out_failed_devices(s)) return;
    RunConfig & c = s.p.config;
    if (s.req.is_pinned("devices") || c.n_gpu_layers != 0 || c.prefill.enabled()) return;
    size_t non_cpu = 0;
    for (const ComputeDevice & d : s.hw.devices)
        if (!d.is_cpu) ++non_cpu;
    if (non_cpu == 0) return;
    c.device_use = DeviceUse::CpuOnly;
    s.note("devices", "cpu only", Source::Derived,
           "CPU only: no weight goes to the other " + std::string(non_cpu == 1 ? "device" : "devices") +
               ", so none is loaded.",
           u64s(non_cpu) + " device(s) registered and no weight going to any of them: a backend left in the graph "
                           "takes the nodes it can execute simply for being there, and each is a boundary crossed "
                           "twice. Measured at 61 splits a token with nothing placed");
}

namespace {
// Why no layer of this plan went on a device the caller named to write the answer, as the rest of a
// sentence about it: what the caller's other settings rule out, then what the rule that weighed the
// device said of it (Plan::kept_out).
std::string why_not_answering(const Plan & p, const ComputeDevice & d, const PlanRequest & req) {
    const RunConfig & c = p.config;
    if (c.n_gpu_layers != 0) return "the model's layers are all on " + c.device_split.front().first;
    if (d.usable == Tri::No) return "it failed its check on this machine";
    if (!may_answer(req, c, d))
        return "{prefill-device} is set to " + c.prefill.device +
               ", and the layers that write the answer cannot go on one device while another reads the prompt";
    if (!p.kept_by_setting.empty()) return "{" + p.kept_by_setting + "}, which you set, keeps the model with the CPU";
    for (auto k = p.kept_out.rbegin(); k != p.kept_out.rend(); ++k)
        if (k->first == d.name) return k->second;
    return "the plan found no place for this model's layers on it";
}
} // namespace

// A device named to write the answer that the plan put no layer on: said on the setting itself, with
// why and with what writes the answer instead. A name is a wish the rules follow where they can
// (choose_shared_device, shared_device_cache, the fitter); left unsaid, a form shows the device as
// chosen while the cores do the work.
void note_unused_named_devices(Plan & p, const HardwareProfile & hw, const PlanRequest & req) {
    const RunConfig & c = p.config;
    // dt:plan.devices.unused
    if (!answer_devices_named(req, c) || (c.n_gpu_layers != 0 && c.device_split.empty())) return;
    std::string brief;
    bool reads = false; // a named one could read the prompt all the same
    for (const ComputeDevice & d : hw.devices) {
        if (d.is_cpu || !in_device_list(c, d.name)) continue;
        const bool used = std::any_of(c.device_split.begin(), c.device_split.end(),
                                      [&](const std::pair<std::string, int> & x) { return x.first == d.name; });
        if (used && c.n_gpu_layers != 0) continue;
        brief += (brief.empty() ? "" : " ") + (d.description.empty() ? d.name : d.description + " (" + d.name + ")") +
                 " does not write the answer: " + why_not_answering(p, d, req) + ".";
        reads = reads || (d.wide_matmul_gibs > 0.0 && d.wide_identity_ok == Tri::Yes);
    }
    if (brief.empty()) return;
    if (c.n_gpu_layers == 0) {
        brief += c.prefill.enabled() ? " The CPU writes it, and " + c.prefill.device + " reads your message."
                                     : " The CPU does.";
        if (!c.prefill.enabled() && reads && req.is_pinned("prefill-device"))
            brief += " To have it read your message, choose it in {prefill-device}.";
    }
    drop_decisions(p, "devices");
    Decision d;
    d.knob = "devices";
    for (const std::string & n : c.device_list)
        d.value += (d.value.empty() ? "" : ",") + n;
    d.source = Source::Operator;
    d.brief = brief;
    d.reason = "named by the caller, and the plan places no layer there: " + brief;
    d.unmet = true;
    p.decisions.push_back(std::move(d));
}

void note_layers_home(Plan & p, const PlanRequest & req) {
    const RunConfig & c = p.config;
    if (c.n_gpu_layers == 0) return;
    std::string names, split;
    for (const auto & e : c.device_split) {
        if (e.second <= 0) continue;
        names += (names.empty() ? "" : ", ") + e.first;
        split += (split.empty() ? "" : ", ") + std::to_string(e.second) + " on " + e.first;
    }
    if (names.empty()) return;
    const auto say = [&](const char * knob, const std::string & brief, const std::string & reason) {
        const bool said =
            std::any_of(p.decisions.begin(), p.decisions.end(), [&](const Decision & d) { return d.knob == knob; });
        if (!said && !req.is_pinned(knob)) restate(p, knob, find_param(knob)->get(c), Source::Derived, brief, reason);
    };
    say("devices", "The answer is written on " + names + ", where the plan put the model's layers.",
        "left to the plan, which placed " + split + "; naming a device here asks for that one instead");
    say("gpu-layers", "Layers: " + split + ".",
        "the layers the plan placed on devices (" + split + "); the rest, if any, are computed by the CPU");
}

// A placement the fitter made and this planner did not apply, because on shared memory its capacity
// arithmetic counts the same pool twice. Said out loud: "no layers on devices" on a machine that has
// one is a sentence a reader would otherwise take as "there is no device".
void note_shared_pool(Planning & s) {
    const Placement & placement = s.placement;
    if (s.device_on_host > 0)
        s.note("shared-pool", mib_text(s.device_on_host), Source::Derived,
               "The " + size_brief(s.device_on_host) + " meant for the device is counted against this same memory.",
               "every device here reads this host's own memory, so what the fitter placed on one is in the "
               "same pool as what it left here and is charged to it: " +
                   mib_text(s.device_on_host) + " added to the " + mib_text(placement.host_resident_bytes) +
                   " host set before anything was sized, because the fitter counts the two as separate");

    if (placement.shared_memory_placement)
        s.note("placement-declined", mib_text(placement.device_bytes), Source::Derived,
               "Not applied: placing " + size_brief(placement.device_bytes) +
                   " on the device would count this memory twice.",
               "the capacity fitter would have placed " + mib_text(placement.device_bytes) +
                   " on a device whose memory is this host's own, counting it as separate from the " +
                   mib_text(placement.host_resident_bytes) +
                   " it left here - the same pool, twice. Acting on that overcommits the pool; charging it "
                   "instead reads as a model twice its real size and declines a run that works. So the "
                   "placement is quoted and not applied: using such a device is a bandwidth decision, not a "
                   "capacity one");
}
} // namespace plan_rules

} // namespace bmoe
