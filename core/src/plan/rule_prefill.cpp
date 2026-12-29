// The prefill plan: a separate placement, decided on its own axis. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {
namespace {

// ── the prefill plan: a separate placement, decided on its own axis ─────────────
// Prefill and decode want opposite hardware, so this is not the device question above asked again.
// A decode graph is one token wide and bound by reading weights; a prefill graph is hundreds wide
// and bound by computing on them, and the same device can lose one and win the other several times
// over. What decides it is therefore the WIDE measurement, never the one-token bandwidth - and three
// more things, each a fact rather than a name: the device reproduced the host's answer at that
// width, the run's other settings can coexist with it, and what it costs in memory still leaves the
// ledger closed.
//
// What a device costs is the model's own arithmetic: under streaming it carries a layer's experts
// and a layer's other weights through two slots each - the layer being computed and the one being
// loaded behind it - plus the compute buffer llama.cpp projects for it. It is charged to this pool
// only where the device's memory IS this pool.
//
// The expert slots are the part with a choice in it: two read a layer while the one before it
// computes, one waits for each layer and costs a layer less. Same result, so it is a trade of
// prefill time for memory and the ledger decides it - two where they fit, one where only one does.
// A layer's other weights always take the two slots: the layer computing and the one loading behind it.
constexpr uint64_t k_prefill_dense_slots = 2;

uint64_t prefill_expert_bytes(const ModelProfile & model, int slots) {
    return (uint64_t) slots * model.largest_expert_layer_bytes;
}

uint64_t prefill_dense_bytes(const ModelProfile & model) {
    return k_prefill_dense_slots * model.largest_layer_dense_bytes;
}

uint64_t prefill_need(const ModelProfile & model, int slots) {
    return prefill_expert_bytes(model, slots) + prefill_dense_bytes(model);
}

// "Its own memory" is believed only where it comes with a size. A device measured as not drawing on
// the host and reporting no memory of its own is one whose buffers this process cannot see being
// taken - an accelerator fed through a kernel allocator answers exactly so - and a pool with no
// stated size cannot be budgeted against. It is charged here, which is the reading that cannot
// overcommit: seen on a phone whose NPU was armed at a cost of 0 MiB.
bool own_pool(const ComputeDevice * dev) {
    return dev && dev->has_own_memory() && dev->memory_total > 0;
}

// The device as a ledger row. Slots held only during a prefill take turns with the cache instead of
// standing beside it: they are charged as such, and what stays for the session is the rest.
void charge_prefill(const Planning & s, const ComputeDevice * dev, AllocationInputs & in, int slots, bool on_demand) {
    if (own_pool(dev)) return;
    const uint64_t experts = prefill_expert_bytes(s.model, slots);
    const uint64_t compute = compute_buffer_on(s.placement, dev);
    const uint64_t rest = prefill_dense_bytes(s.model) + compute;
    in.device_bytes = on_demand ? rest : rest + experts;
    in.device_turn_bytes = on_demand ? experts : 0;
    // Device buffers compete with locks wherever that pool may grant them. A known zero cannot
    // be outbid, so it must not reject a device; an unread ceiling keeps its independent bounds.
    // Every device allocation still consumes the ordinary process memory budget.
    in.device_locked = (in.lockable_bytes > 0 || in.lock_in_place_bytes > 0) && (!dev || dev->charges_lockable());
}

// What the profile says about prefill-width devices: the fastest that is both measured and
// verified, one that answered wrong, and the counts the refusals quote.
struct PrefillSurvey {
    const ComputeDevice * best = nullptr;
    const ComputeDevice * wrong = nullptr;
    const ComputeDevice * refused = nullptr;       // what an earlier load of this model here did not keep
    const ComputeDevice * unaddressable = nullptr; // whose layout cannot hold one streamed expert at a time
    uint32_t n_accel = 0;
    uint32_t n_measured = 0;
    uint32_t n_broken = 0;
    // Each accelerator the rule did not weigh, and why, appended to whatever the rule concludes: a
    // device that drops out without a word reads as a device the planner never saw, which is the
    // wrong lesson when it is the fastest one on the machine for another model.
    std::string unweighed;
};

PrefillSurvey survey_prefill(const HardwareProfile & hw, const MeasuredKnobs & knobs) {
    PrefillSurvey v;
    // A card's other backends too: a prefill device is handed to llama.cpp by name, and runs on the
    // backend named, whichever one drives the card's layers.
    std::vector<const ComputeDevice *> all;
    for (const ComputeDevice & d : hw.devices)
        all.push_back(&d);
    for (const ComputeDevice & d : hw.other_backends)
        all.push_back(&d);
    for (const ComputeDevice * dp : all) {
        const ComputeDevice & d = *dp;
        if (d.is_cpu) continue;
        ++v.n_accel;
        if (d.usable == Tri::No) { // it did not survive being probed: nothing to weigh
            ++v.n_broken;
            continue;
        }
        // An earlier load of this model here armed it and the session did not keep it: its check on
        // this model refused it, or the load never said (MeasuredKnobs::prefill). The probe
        // graph is not this model, and the session's check is; a load that never returned is the one
        // thing worse than a slow prompt.
        if (knobs.prefill_refused(d.name)) {
            v.refused = &d;
            v.unweighed += "; " + d.name + " was not armed: " +
                           (knobs.prefill_word(d.name)->verdict < 0
                                ? "an earlier load of this model here handed it back, its check on this model "
                                  "refused it"
                                : "earlier loads of this model here armed it and never kept it");
            continue;
        }
        if (d.addresses_one_expert == Tri::No) {
            if (!v.unaddressable) v.unaddressable = &d;
            v.unweighed += "; " + d.name +
                           " was not weighed: its buffer layout pads or re-lays out an expert tensor so the "
                           "prefill arena cannot write one expert at a time";
            continue;
        }
        if (d.wide_matmul_gibs <= 0.0) {
            v.unweighed +=
                "; " + d.name + " was not weighed: " +
                (d.runs_expert_op == Tri::No ? "it does not run this model's expert matmul in the model's own format"
                                             : "it gave no measurement at that width");
            continue;
        }
        ++v.n_measured;
        if (d.wide_identity_ok != Tri::Yes) {
            v.wrong = &d;
            continue;
        }
        if (!v.best || d.wide_matmul_gibs > v.best->wide_matmul_gibs) v.best = &d;
    }
    return v;
}

// What else in this run a device prefill cannot share a session with. The same conditions
// validate() refuses, read here so the plan declines them with a reason instead of producing a
// config that does not start. Empty when nothing conflicts.
std::string prefill_conflict(const RunConfig & c) {
    // The prefill device joins the load as the model's only device, with no layer of its own; with
    // layers already placed, that list would hand every one of them to this one device.
    if (c.n_gpu_layers != 0)
        return "the capacity fitter already placed layers on devices, and a prefill device loads as the model's "
               "only device with none of its own";
    if (c.moe.row_stream)
        return "row-streamed tables are gathered on the host, inside a graph that would run on the device";
    if (c.spec.enabled() && c.spec.draft_max + 1 >= c.prefill.min_tokens)
        return "a speculative verify is as wide as the narrowest piece a device is handed, so it would reuse a graph "
               "the device ran";
    if (c.decide.enabled && c.decide.prefix_cache == PrefixCacheMode::On)
        return "a kept prefix state would be saved from where the model state was before it moved";
    if (c.n_ubatch > 0 && c.n_ubatch < c.prefill.min_tokens)
        return "the ubatch is narrower than the narrowest graph a device is handed";
    if (c.prefill.min_tokens > c.n_ctx) return "the context is shorter than the narrowest graph a device is handed";
    return "";
}
} // namespace

// Whether an allocation's expert stream has a price to set against the mapping: what lets a cache
// under the floor be turned off rather than the stream declined (size_cache).
bool stream_priced(const Allocation & a) {
    const GroupPlacement & experts = a.at(WeightGroup::Experts);
    return experts.lane == Lane::ExpertStream && experts.seconds_per_token > 0.0 &&
           experts.seconds_per_token < experts.seconds_worst_case;
}
namespace {

// A device whose room takes the expert cache away - under one token cycle with it, where without it
// the cache streamed - is a trade, not a refusal: every long prompt runs faster, every decoded token
// slower, and which is worth more is how this machine is used. A chat with long prompts and short
// answers wants the device, a long answer from a short prompt the cache. Measured on a 12 GB phone with
// a 125B model streamed: a 1054-token prompt prefilled on the cores in 122 s and decoded at 1.39
// tok/s, the plan having kept a 988 MiB cache over an NPU it measured at 3.0x the cores, where another
// model's prompts ran 8x faster on that NPU.
//
// So a request of this machine's own (MeasuredKnobs::mix_*) is priced both ways: its long prompts at
// the host's measured prefill rate, or at that rate times the device's measured wide ratio, and its
// answer at the decode each allocation predicts. The device is armed where the request is cheaper with
// it by the margin every device decision uses. Unpriced - nothing recorded of the requests, or of the
// host's prefill, or a decode either allocation cannot price - the cache is kept, as it always was.
struct PrefillTrade {
    bool priced = false;
    bool device_wins = false;
    std::string account; // the figures, or what pricing them is owed
};

PrefillTrade
price_prefill_trade(const Planning & s, double wide_ratio, const Allocation & without, const Allocation & with) {
    PrefillTrade t;
    const MeasuredKnobs & mk = s.model.knobs;
    if (mk.mix_requests <= 0 || mk.host_prefill_tps <= 0.0) {
        t.account = "unpriced: " +
                    std::string(mk.mix_requests <= 0 ? "no request of this machine is recorded yet"
                                                     : "the host's prefill of a long prompt is not measured here yet") +
                    ", and a load records it; the next plan weighs the prompts' prefill against the answers' decode, "
                    "and arms the device where long prompts and short answers make it the cheaper";
        return t;
    }
    if (!stream_priced(with) || !(with.seconds_per_token > 0.0) || !(without.seconds_per_token > 0.0) ||
        !(wide_ratio > 0.0)) {
        t.account = "unpriced: the decode with the device or without it has no price here";
        return t;
    }
    const double host_tps = mk.host_prefill_tps, dev_tps = host_tps * wide_ratio;
    const double prompt = mk.mix_wide_prompt_tokens, gen = mk.mix_gen_tokens;
    const double cost_with = prompt / dev_tps + gen * with.seconds_per_token;
    const double cost_without = prompt / host_tps + gen * without.seconds_per_token;
    t.priced = true;
    t.device_wins = cost_with * (1.0 + (double) s.pol.min_backend_win) < cost_without;
    char b[480];
    std::snprintf(b, sizeof(b),
                  "priced on this machine's requests (%d recorded): %.0f prompt tokens and %.0f decoded per request; "
                  "with the device %.1f s (prefill at %.1f tok/s, %.1fx the host's measured %.1f, decode %.3f s/token "
                  "with no cache), without it %.1f s (decode %.3f s/token with the cache)",
                  mk.mix_requests, prompt, gen, cost_with, dev_tps, wide_ratio, host_tps, with.seconds_per_token,
                  cost_without, without.seconds_per_token);
    t.account = b;
    return t;
}

// A device that pays for itself, and whether it FITS - which is the ledger's to say, with the device
// as a row: the run must not lose what decode had without it - a cache of at least one token cycle,
// and the protection of the dense set and of the cache - since those are paid on every decoded token
// and a prefill is paid once. Each is measured against the allocation WITHOUT the device: a cache
// that was already under a token cycle (and so off) is not something the device takes away, and
// refusing a faster prefill for it costs the prompt and saves decode nothing. A device that fails on the cache
// alone is the exception: it is a trade, priced on this machine's requests where they are recorded
// (price_prefill_trade), and refused as above where they are not. Two slots first, then one: the wider
// scheme where it fits, the narrower where only it does. A caller who set the count has chosen, and only that count is
// tried. Returns the allocation the run gets, armed or not.
Allocation fit_prefill_device(Planning & s,
                              const ComputeDevice & best,
                              const std::string & ratio,
                              double wide_ratio,
                              const std::string & width,
                              AllocationInputs & ai,
                              const Allocation & alloc,
                              const std::string & unweighed) {
    Plan & p = s.p;
    const bool slots_by_caller = s.req.is_pinned("prefill-slots");
    // Slots that take turns with the cache are the scheme a plan arms: the cache is idle exactly
    // when they are busy, so standing them beside it charges decode, on every token, for memory only
    // a prefill uses. A caller who set it either way has chosen.
    const bool turns = s.req.is_pinned("prefill-slots-on-demand") ? p.config.prefill.slots_on_demand : true;
    // Weighed with the graph the device will run. Armed, the device computes every pass and the graph
    // is held to its bound (bound_prefill_width), and a narrower graph reserves smaller buffers, on
    // the host and as the device's own row. The ledger used to be made at the width the plan had
    // before, and the bound applied after it: the wide graph's buffers stayed charged and the cache
    // was sized under them (at a 32768 context, 384 MiB of cache for a graph of 16 KiB a token). So
    // the placement is the bounded one from here on, and put back on every refusal.
    const Placement wide = s.placement;
    const uint64_t wide_fixed = s.host_fixed, wide_all = s.host_all, wide_dense = s.host_dense;
    if (const uint32_t bound = prefill_width_bound(s)) {
        s.placement = wide.at_width(bound);
        s.host_fixed = host_fixed_of(s.placement);
        const uint64_t freed = wide_fixed > s.host_fixed ? wide_fixed - s.host_fixed : 0;
        s.host_all = wide_all - std::min(wide_all, freed);
        s.host_dense = wide_dense - std::min(wide_dense, freed);
    }
    const auto refused = [&]() -> const Allocation & {
        s.placement = wide;
        s.host_fixed = wide_fixed;
        s.host_all = wide_all;
        s.host_dense = wide_dense;
        return alloc;
    };
    AllocationInputs narrow = ai;
    narrow.fixed_bytes = s.host_fixed;
    AllocationInputs with = narrow;
    Allocation armed;
    int slots = 0;
    const uint64_t cycle = s.host_model.token_cycle_bytes;
    const auto cache_streams = [cycle](const Allocation & a) { return a.cache_bytes > 0 && a.cache_bytes >= cycle; };
    const bool streamed = cache_streams(alloc);
    bool keeps_cache = false, keeps_dense = false, fits_held = false, own_short = false;
    // The widest scheme that fails on the cache alone: the trade price_prefill_trade weighs.
    AllocationInputs traded_in;
    Allocation traded;
    int traded_slots = 0;
    for (int n = slots_by_caller ? p.config.prefill.slots : PrefillDeviceConfig::slots_max;
         n >= PrefillDeviceConfig::slots_min; --n) {
        with = narrow;
        charge_prefill(s, &best, with, n, turns);
        own_short = own_pool(&best) && best.memory_free > 0 && best.memory_free < prefill_need(s.model, n);
        armed = allocate(s.hw, s.host_model, with, s.pol);
        keeps_cache = !streamed || cache_streams(armed);
        // "Protection" is the dense set's pin and the cache's lock alike: a device that leaves the
        // cache as ordinary memory where it was locked has taken from decode the very thing the
        // ledger exists to keep.
        const bool keeps_pin = armed.dense_pinned == alloc.dense_pinned;
        keeps_dense = keeps_pin && (armed.cache_locked_bytes > 0) == (alloc.cache_locked_bytes > 0) &&
                      armed.cache_lock_unverified == alloc.cache_lock_unverified;
        // What decode holds with the device must still fit what the process may hold - or, where the
        // ledger did not close without it (a pin the caller forced), hold no more than it did. Where a
        // cache streamed, the ledger shrinks it to make room and this holds by construction; where
        // none did, nothing yields, and the device's row is new memory on a pool that may be full.
        fits_held = armed.ledger.held <= armed.ledger.holdable_cap || armed.ledger.held <= alloc.ledger.held;
        // dt:plan.prefill.fit
        if (!own_short && keeps_cache && keeps_dense && fits_held && armed.turn_fits) {
            slots = n;
            break;
        }
        // The cache's lock goes with the cache: a trade that gives up the one gives up the other.
        if (!own_short && !keeps_cache && keeps_pin && fits_held && armed.turn_fits && traded_slots == 0) {
            traded_in = with;
            traded = armed;
            traded_slots = n;
        }
        if (slots_by_caller) break;
    }
    const uint64_t least =
        prefill_need(s.model, slots_by_caller ? p.config.prefill.slots : PrefillDeviceConfig::slots_min);
    if (slots == 0 && own_short) {
        s.note("prefill-device", "off", Source::Measured,
               "Prompts run on the CPU: " + best.name + " has " + size_brief(best.memory_free) + " free, needs " +
                   size_brief(least) + ".",
               best.name + " computes a wide prefill at " + ratio + " the host's rate and has " +
                   mib_text(best.memory_free) + " free of the " + mib_text(least) +
                   " even one layer of this model takes there: refused on memory" + unweighed);
        return refused();
    }
    // The cache is the only thing the device takes: a trade, settled by the price where there is one.
    PrefillTrade trade;
    if (slots == 0 && traded_slots > 0) {
        trade = price_prefill_trade(s, wide_ratio, alloc, traded);
        // Priced, what is reported - armed or refused - is the scheme that was weighed; unpriced, the
        // refusal reads as it always did.
        if (trade.priced) {
            with = traded_in;
            armed = traded;
            keeps_cache = false;
        }
        if (trade.device_wins) slots = traded_slots;
    }
    if (slots == 0 && trade.priced) {
        s.note("prefill-device", "off", Source::Measured,
               "Prompts run on the CPU: on this machine's requests the expert cache is worth more than " + best.name +
                   " (" + ratio + " faster).",
               best.name + " computes a wide prefill at " + ratio + " the host's rate, and with " +
                   (traded_slots == 1 ? "a single expert slot" : "two expert slots") + " it would hold " +
                   mib_text(with.device_bytes + with.device_turn_bytes) +
                   " of this pool, which leaves the expert cache " + mib_text(armed.cache_bytes) +
                   " against a token cycle of " + mib_text(cycle) + ", where it had " + mib_text(alloc.cache_bytes) +
                   " without the device; " + trade.account +
                   ", so the cache is kept: the device is not cheaper by the " + margin_pct(s) + " margin" + unweighed);
        return refused();
    }
    if (slots == 0) {
        s.note("prefill-device", "off", Source::Derived,
               "Prompts run on the CPU: " + best.name + " (" + ratio + " faster) would take " +
                   size_brief(with.device_bytes + with.device_turn_bytes) +
                   (!keeps_cache   ? " the cache needs."
                    : !keeps_dense ? " the dense weights' protection needs."
                                   : ", more than this run may hold."),
               best.name + " computes a wide prefill at " + ratio +
                   " the host's rate and is refused on memory: with a single expert slot it would still hold " +
                   mib_text(with.device_bytes + with.device_turn_bytes) +
                   " of this pool (a layer of this model and its compute buffer), " +
                   (!keeps_cache ? "which leaves the expert cache " + mib_text(armed.cache_bytes) +
                                       " against a token cycle of " + u64s(mib(cycle)) + ", where it had " +
                                       mib_text(alloc.cache_bytes) +
                                       " without the device. That is paid on every decoded token, and a "
                                       "prefill is paid once" +
                                       (trade.account.empty() ? std::string() : "; " + trade.account)
                    : !keeps_dense ? "which leaves the dense set or the cache without the protection it has. That "
                                     "is paid on every decoded token, and a prefill is paid once"
                    : !fits_held   ? "which does not fit what the process may hold while it decodes"
                                   : "which does not fit what the process may hold while a prompt runs") +
                   unweighed);
        return refused();
    }
    ai = with;
    p.config.prefill.device = best.name;
    bound_prefill_width(s);
    p.config.prefill.best_effort = true;
    p.config.prefill.slots = slots;
    p.config.prefill.slots_on_demand = turns;
    const bool cache_traded = trade.device_wins;
    s.note("prefill-device", best.name, Source::Measured,
           "Prompts run on " + best.name + ", " + ratio + " faster than the CPU, same results" +
               (cache_traded ? ": on this machine's requests that is worth more than the expert cache." : "."),
           "computes this model's matmul " + width + " at " + ratio + " the host's rate with the same result; its " +
               mib_text(with.device_bytes) +
               (with.device_turn_bytes
                    ? ", plus " + mib_text(with.device_turn_bytes) + " of expert slots that take turns with the cache,"
                    : "") +
               " fit with " +
               (slots == PrefillDeviceConfig::slots_max
                    ? "two expert slots, so a layer is read while the one before it computes"
                    : "one expert slot - two did not fit - so the device waits for each layer's read") +
               ", and the expert cache gives up " +
               mib_text(alloc.cache_bytes > armed.cache_bytes ? alloc.cache_bytes - armed.cache_bytes : 0) + " for it" +
               (cache_traded ? ", which leaves it under the token cycle of " + mib_text(cycle) + ", so it is off: " +
                                   trade.account + ", cheaper with the device by the " + margin_pct(s) + " margin"
                             : std::string()) +
               ". Decode stays on the host, and so does the prefill if the device cannot be set up at "
               "load. A device's arithmetic is not the host's to the last bit, so the text can differ from a host "
               "prefill's: pass an empty " +
               flag_spelling("prefill-device") + " to keep the prefill on the host" + unweighed);
    return armed;
}
} // namespace

// The allocation, with the prefill device in it where one is armed - by the caller, or here.
// `ai` is updated to the inputs the returned allocation was made from.
Allocation plan_prefill(Planning & s, AllocationInputs & ai) {
    Plan & p = s.p;
    const HardwareProfile & hw = s.hw;
    if (p.config.prefill.enabled()) {
        // Armed by the caller: charged as asked, and reported. The name is the caller's, matched to
        // find that device's facts and for nothing else; one the profile does not know is charged
        // as if it shared the pool, which is the safe reading.
        const ComputeDevice * dev = nullptr;
        for (const auto * list : {&hw.devices, &hw.other_backends})
            for (const ComputeDevice & d : *list)
                if (!d.is_cpu && d.name == p.config.prefill.device) dev = &d;
        charge_prefill(s, dev, ai, p.config.prefill.slots, p.config.prefill.slots_on_demand);
        Allocation alloc = allocate(hw, s.host_model, ai, s.pol);
        s.note("prefill-device", p.config.prefill.device, Source::Operator,
               "Prompts run on " + p.config.prefill.device + ", as you set it; it takes " +
                   size_brief(ai.device_bytes + ai.device_turn_bytes) + ".",
               "set by the caller; the planner leaves it alone and charges it " +
                   mib_text(ai.device_bytes + ai.device_turn_bytes) + " in the ledger");
        return alloc;
    }
    const Allocation alloc = allocate(hw, s.host_model, ai, s.pol);
    // dt:plan.prefill
    if (s.req.is_pinned("prefill-device")) {
        s.note("prefill-device", "off", Source::Operator, "Prompts run on the CPU, as you set it.",
               "set by the caller; the planner leaves it alone");
        return alloc;
    }
    // A prefill device loads as the model's only device and moves layer weights onto it for a wide
    // graph; computing the experts from a device cache needs the layers on their device for good.
    // The session refuses the pair, so the plan does not arm one beside the other.
    if (p.config.moe.device_cache_mb > 0) {
        s.note("prefill-device", "off", Source::Derived,
               "Prompts are not given a device of their own: the experts are computed on the layers' device.",
               "a device expert cache is set, which keeps the layers on their device and computes the experts "
               "there; a prefill device is not combined with it");
        return alloc;
    }

    const PrefillSurvey v = survey_prefill(hw, s.model.knobs);
    const auto prefill_note = [&](std::string value, Source src, std::string brief, std::string reason) {
        s.note("prefill-device", std::move(value), src, std::move(brief), std::move(reason) + v.unweighed);
    };
    const double host_wide = hw.host_wide_matmul_gibs;
    auto ratio = [&](const ComputeDevice & d) {
        char b[32];
        std::snprintf(b, sizeof(b), "%.1fx", d.wide_matmul_gibs / host_wide);
        return std::string(b);
    };
    const std::string width = u64s(hw.wide_batch) + " tokens wide";
    const std::string conflict = prefill_conflict(p.config);

    // dt:plan.prefill.survey
    if (v.n_accel == 0) {
        // The same three answers as the offload line: only one of them is about this machine.
        const bool build_blind = hw.backends_looked && hw.backends_linked <= 1 && hw.backends_loaded == 0;
        prefill_note("off", hw.backends_looked && !build_blind ? Source::Measured : Source::Unprobed,
                     build_blind ? "Prompts run on the CPU: this build has no accelerator support."
                                 : "Prompts run on the CPU: no other device was found.",
                     build_blind ? "this build carries no accelerator backend, so there was no device to consider: a "
                                   "property of the build, not of this machine"
                                 : "no compute device beyond the host CPU was enumerated, so the prefill runs where "
                                   "the decode does");
    } else if (v.n_broken == v.n_accel) {
        prefill_note("off", Source::Measured, "Prompts run on the CPU: every other device failed its check.",
                     "every device here failed its own probe, so the prefill runs where the decode does; see the "
                     "devices line for what each one did");
    } else if (!v.best && !v.wrong && v.refused) {
        prefill_note("off", Source::Measured,
                     "Prompts run on the CPU: " + v.refused->name +
                         " did not hold up for this model on an earlier load.",
                     "the device that could compute a wide prefill here was not kept by an earlier load of this model "
                     "on this machine and engine; a new engine version tries it again");
    } else if (!v.best && !v.wrong && !v.refused && v.n_measured == 0 && v.unaddressable) {
        prefill_note("off", Source::Measured,
                     "Prompts run on the CPU: " + v.unaddressable->name + " cannot hold one streamed expert at a time.",
                     "a streamed prefill writes only the experts a prompt routes to, one expert at a time, which " +
                         v.unaddressable->name +
                         "'s layout of this model's expert tensors does not allow, and no other device here was "
                         "measured on a prompt");
    } else if (host_wide <= 0.0 || v.n_measured == 0) {
        prefill_note("off", Source::Unprobed, "Prompts run on the CPU: no device was measured on a prompt.",
                     "a prefill is many tokens wide and bound by compute, not by the bandwidth a one-token graph "
                     "measures, and no device here was measured at that width: an unmeasured device is not armed");
    } else if (!v.best) {
        prefill_note("off", Source::Measured, "Prompts run on the CPU: " + v.wrong->name + " gave wrong results.",
                     v.wrong->name + " ran this model's matmul " + width +
                         " and did not reproduce the host's result: refused on correctness, whatever its speed");
    } else if (v.best->wide_matmul_gibs <= host_wide * (1.0 + (double) s.pol.min_backend_win)) {
        prefill_note("off", Source::Measured,
                     "Prompts run on the CPU: " + v.best->name + " is only " + ratio(*v.best) + " as fast.",
                     v.best->name + " computes this model's matmul " + width + " at " + ratio(*v.best) +
                         " the host's rate, which is not a win worth a second placement");
    } else if (!conflict.empty()) {
        prefill_note("off", Source::Derived,
                     "Prompts run on the CPU: " + v.best->name + " conflicts with another setting of this run.",
                     v.best->name + " computes a wide prefill at " + ratio(*v.best) +
                         " the host's rate and is not armed, because " + conflict);
    } else {
        return fit_prefill_device(s, *v.best, ratio(*v.best), v.best->wide_matmul_gibs / host_wide, width, ai, alloc,
                                  v.unweighed);
    }
    return alloc;
}
} // namespace plan_rules

} // namespace bmoe
