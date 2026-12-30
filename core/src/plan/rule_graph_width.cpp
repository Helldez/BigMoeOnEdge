// The widest graph: the prompt's pass width, the compute buffers it reserves, and the bound a failed
// device puts on it. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {

// ── the widest graph ────────────────────────────────────────────────────────────
// A prompt is computed in graphs `n_ubatch` tokens wide, and the compute buffers are reserved for
// the widest of them. Left to follow the context that is one graph per context, which is the
// fastest prefill there is and costs nothing at a small context; at a large one it is several GiB
// taken from the cache for a pass that happens once per prompt. So the width is the widest whose
// buffers stay inside their share of what the process may hold, found by halving from the context.
// A width the caller set is the caller's; a slope that was not measured decides nothing, and the
// knob keeps its default.
//
// A device's buffers come out of this pool where its memory is the host's. A device with memory of
// its own pays for its width in that memory, and where the model does not fit the device, every byte
// there is one the expert cache or a layer's dense part would have used: the same trade, on the
// device. Measured on a 12 GB card at a 16384 context: a graph as wide as the context reserved 6.6 GB
// of the card for compute buffers, the fitter left two layers' dense part on the host, no device cache
// was armed, and the decode ran at 13 tok/s, where 2048 tokens of width reserved 0.7 GB and the same
// card decoded at 37 with a 6 GB cache. So where a device is short of room, its buffers are held to
// the same share of its memory as the host's are of the host's; a device the whole model fits keeps
// the widest graph, since its buffers take nothing from anything there.

uint32_t device_share_width(const Placement & placement,
                            const HardwareProfile & hw,
                            const PlannerPolicy & policy,
                            uint32_t min_width) {
    const uint32_t full = placement.compute_width;
    if (full == 0 || placement.device_compute_per_token == 0) return 0;
    const uint64_t device_memory = hw.device_local_memory();
    if (device_memory == 0) return 0;
    // Each card against its own memory: two cards of different sizes each reserve their own buffers,
    // and the smaller is the one that runs short. The sum against the sum where the fitter did not say
    // which card takes what.
    auto over = [&](uint32_t w) {
        const Placement q = placement.at_width(w);
        bool per_card = false;
        for (const ComputeDevice & d : hw.devices) {
            if (!d.has_own_memory() || d.memory_total == 0) continue;
            const uint64_t part = q.device_compute_of(d.name);
            if (part == 0) continue;
            per_card = true;
            if ((double) part > (double) d.memory_total * policy.compute_share_max) return true;
        }
        return !per_card && (double) q.device_compute_bytes > (double) device_memory * policy.compute_share_max;
    };
    return plan_rules::narrowed_width(full, std::max(policy.ubatch_min, min_width), over);
}
namespace plan_rules {
namespace {

// The graph width where the rule above leaves it wide and the devices are short of the room it takes:
// every layer on a card of its own, the experts not all there, and the card's buffers past its share.
// A narrower graph then gives the experts more of the card - a larger cache of them, or more of them
// placed there - so every decoded token is faster, and it prefills a long prompt in more passes, each
// gathering onto the device the experts that are not held there. Which wins is this machine's and this
// use's: the width is the one whose request takes less time,
//
//   t(w) = prompt tokens x prefill seconds a token + passes(w) x gather seconds a pass
//          + decoded tokens x decode seconds a token (w)
//
// priced from the rates this machine probed (device_cache_decode_seconds, fitter_decode_ceiling,
// prompt_gather_seconds) over the requests it served (MeasuredKnobs::mix_*), or
// PlannerPolicy::mix_*_default on a first load. A load serves the width priced faster and times what it
// serves; a side's measured decode or prefill corrects the price of both (the ratio between the two
// stays the price's until both are measured, and is then the measurements'). Taken on the decode
// alone, as it was, the narrow graph won everywhere it decoded faster: +40% decode and -40% on a
// 4.6k-token prompt on an 8 GB card, -28% on a 12 GB one, -47% on two 16 GB cards with a 284B model.
// Measured on two 24 GB cards with a 106B MoE model: 14.2 tok/s decoded at 16384 tokens wide against 19.4 at
// 512, where the wide graph prefilled a 9.5k-token prompt at 610 tok/s and a 512-wide one at 104.
// True when it decided the width and said so.
bool width_across_loads(Planning & s, uint32_t full) {
    Plan & p = s.p;
    const Placement & pl = s.placement;
    const ModelProfile & m = s.model;
    // dt:plan.width.loads
    if (s.req.is_pinned("ubatch") || devices_share_host_memory(s.hw) || !pl.fitted || pl.n_gpu_layers == 0 ||
        pl.host_expert_layers.empty() || m.expert_bytes == 0)
        return false;
    const uint32_t narrow = device_share_width(pl, s.hw, s.pol, (uint32_t) p.config.graph_width_floor());
    if (narrow == 0 || narrow >= full) return false;
    // The device whose rates price the two widths: the one the cache is on, or with no cache the first
    // card that holds layers.
    const bool cache = p.config.moe.device_cache_mb > 0;
    std::string why;
    const ComputeDevice * dev = cache ? device_tier_device(s, why) : nullptr;
    if (!cache)
        for (const ComputeDevice & d : s.hw.devices)
            if (!dev && !d.is_cpu && d.usable != Tri::No && d.has_own_memory()) dev = &d;
    if (!dev) return false;
    const MeasuredKnobs & mk = s.model.knobs;
    const bool same = mk.width_narrow == (int) narrow;
    const std::string n = u64s(narrow);
    const std::string room = "the devices' compute buffers at the full width are past their share of the cards' "
                             "memory, which a narrower graph gives the experts";
    const auto take_narrow = [&] {
        s.placement = s.placement.at_width(narrow);
        p.placement = s.placement;
        p.config.n_ubatch = (int) narrow;
    };
    // The width in force: the one an earlier load ran as decided, else the full width. The other takes
    // over only by challenger_wins, so a width whose loads failed here gives way, and one that failed
    // never takes over.
    const bool narrow_held = same && mk.width_held == 0;
    const auto narrow_wins_at = [&](double wide_s, double narrow_s) {
        const SideCost wide{wide_s, same && lost(mk.wide_unviable)},
            narrow_side{narrow_s, same && lost(mk.narrow_unviable)};
        const double m = (double) s.pol.min_backend_win;
        return narrow_held ? !challenger_wins(narrow_side, wide, m) : challenger_wins(wide, narrow_side, m);
    };
    // A side that could not be opened here loses.
    if (same && (lost(mk.narrow_unviable) || lost(mk.wide_unviable))) {
        const bool narrow_wins = narrow_wins_at(0.0, 0.0);
        if (narrow_wins) take_narrow();
        s.note("ubatch", narrow_wins ? n : u64s((uint64_t) p.config.graph_width()), Source::Measured,
               narrow_wins ? n + " tokens per pass: the full width could not be opened here."
                           : "A prompt runs in one pass: a graph " + n + " tokens wide could not be opened here.",
               room + "; loads " + (narrow_wins ? std::string("at the full width") : n + " tokens wide") +
                   " failed on this machine, so the other width stands");
        return true;
    }
    // What each width leaves the experts: the room the narrower buffers give goes to the device cache
    // where one is armed, and to the experts the fitter places on the devices where none is.
    const uint64_t narrow_buffers = pl.at_width(narrow).device_compute_bytes;
    const uint64_t freed = pl.device_compute_bytes > narrow_buffers ? pl.device_compute_bytes - narrow_buffers : 0;
    uint64_t off_wide = 0, off_narrow = 0; // the experts not on the devices, which a prompt's pass gathers
    double dec_wide = 0.0, dec_narrow = 0.0;
    if (cache) {
        const uint64_t held = std::min<uint64_t>((uint64_t) p.config.moe.device_cache_mb << 20, m.expert_bytes);
        const uint64_t held_narrow = std::min<uint64_t>(held + freed, m.expert_bytes);
        off_wide = m.expert_bytes - held;
        off_narrow = m.expert_bytes - held_narrow;
        dec_wide = device_cache_decode_seconds(s, *dev, held);
        dec_narrow = device_cache_decode_seconds(s, *dev, held_narrow);
        if (dec_wide > 0.0 && dec_narrow > 0.0) {
            dec_wide += host_expert_flash_seconds(s, m.expert_bytes, expert_share_at(m, held));
            dec_narrow += host_expert_flash_seconds(s, m.expert_bytes, expert_share_at(m, held_narrow));
        }
    } else {
        off_wide = s.host_expert_bytes;
        off_narrow = off_wide > freed ? off_wide - freed : 0;
        const double wide_tps = fitter_decode_ceiling(s, off_wide), narrow_tps = fitter_decode_ceiling(s, off_narrow);
        dec_wide = wide_tps > 0.0 ? 1.0 / wide_tps + host_expert_flash_seconds(s, off_wide, 0.0) : 0.0;
        dec_narrow = narrow_tps > 0.0 ? 1.0 / narrow_tps + host_expert_flash_seconds(s, off_narrow, 0.0) : 0.0;
    }
    double token_bytes = 0.0;
    for (size_t g = 0; g < (size_t) WeightGroup::count; ++g)
        token_bytes += (double) m.group((WeightGroup) g).bytes_per_token;
    const double wide_rate = dev->wide_matmul_gibs > 0.0 ? dev->wide_matmul_gibs : dense_rates(s.hw, *dev).device;
    const double gather_wide = prompt_gather_seconds(*dev, off_wide),
                 gather_narrow = prompt_gather_seconds(*dev, off_narrow);
    if (dec_wide <= 0.0 || dec_narrow <= 0.0 || wide_rate <= 0.0 || token_bytes <= 0.0 ||
        (off_wide > 0 && gather_wide <= 0.0))
        return false; // a rate is unmeasured: nothing to price the two widths with
    const double prefill_token = units::to_gib(token_bytes) / wide_rate;
    // The requests: this machine's own, weighed with the default mix. A prompt of l tokens takes
    // ceil(l / w) passes, about l / w + 1/2, so a request's passes at a width are one and, for its
    // long prompts, their tokens over the width less a half for each. The mean prompt would not do:
    // one 4.6k-token prompt among three short ones is a mean of 1181 tokens, which fits one pass.
    const RequestMix mix = request_mix(s, narrow);
    const double gen = mix.gen, prompt = mix.prompt;
    const double long_share = std::min(1.0, mix.long_prompt / (double) narrow); // of requests, at most
    const auto prefill_s = [&](uint32_t width, double gather) {
        const double passes = 1.0 + std::max(0.0, mix.long_prompt / (double) width - 0.5 * long_share);
        return prompt > 0.0 ? prompt * prefill_token + passes * gather : 0.0;
    };
    double pre_wide = prefill_s(full, gather_wide), pre_narrow = prefill_s(narrow, gather_narrow);
    // What the loads served here measured: a side's own figure where both were timed, and where one
    // was, both prices scaled by how far that side's ran from its measurement.
    const double wd = same ? mk.wide_decode_tps : 0.0, nd = same ? mk.narrow_decode_tps : 0.0;
    const double wp = same ? mk.wide_prefill_tps : 0.0, np = same ? mk.narrow_prefill_tps : 0.0;
    const auto correct = [](double & wide, double & narrow_side, double wide_measured, double narrow_measured) {
        if (wide <= 0.0 || narrow_side <= 0.0) return;
        if (wide_measured > 0.0 && narrow_measured > 0.0) {
            wide = wide_measured;
            narrow_side = narrow_measured;
        } else if (wide_measured > 0.0) {
            narrow_side *= wide_measured / wide;
            wide = wide_measured;
        } else if (narrow_measured > 0.0) {
            wide *= narrow_measured / narrow_side;
            narrow_side = narrow_measured;
        }
    };
    correct(dec_wide, dec_narrow, wd > 0.0 ? 1.0 / wd : 0.0, nd > 0.0 ? 1.0 / nd : 0.0);
    correct(pre_wide, pre_narrow, wp > 0.0 ? prompt / wp : 0.0, np > 0.0 ? prompt / np : 0.0);
    const double t_wide = gen * dec_wide + pre_wide, t_narrow = gen * dec_narrow + pre_narrow;
    // The margin guards the width in force, so the same figures weighed again keep the graph where it
    // is rather than swinging it on a few percent. No side is lost here: that was settled above.
    const bool narrow_wins = narrow_wins_at(t_wide, t_narrow);
    const bool measured = wd > 0.0 && nd > 0.0;
    char nums[512];
    std::snprintf(nums, sizeof(nums),
                  "a request here is %.0f prompt tokens and %.0f decoded (%s); at the full width it decodes at %.2f "
                  "tok/s and prefills that prompt in %.2f s, at %u tokens at %.2f tok/s and %.2f s (%s), so %.2f s "
                  "a request against %.2f",
                  prompt, gen, mix.words().c_str(), 1.0 / dec_wide, pre_wide, narrow, 1.0 / dec_narrow, pre_narrow,
                  measured ? "both widths' decode measured on loads here"
                  : wd > 0.0 || nd > 0.0
                      ? "priced from the probed rates, corrected by the width measured on a load here"
                      : "priced from the probed rates",
                  t_wide, t_narrow);
    const std::string margin = margin_pct(s);
    // The load times the width it serves where that side has no decode of its own yet, and records the
    // requests it serves against the narrow width either way. One decision's rate a load: the device
    // tier's goes first.
    if (p.config.trial.device_tier < 0) {
        p.config.trial.width_narrow = (int) narrow;
        if ((narrow_wins ? nd : wd) <= 0.0) p.config.trial.width_side = narrow_wins ? 0 : 1;
    }
    const Source src = measured ? Source::Measured : Source::Derived;
    if (narrow_wins) {
        take_narrow();
        s.note("ubatch", n, src, n + " tokens per pass: on this machine's requests that is faster.",
               room + "; " + nums +
                   (narrow_held ? "; the narrow graph is in force, and the full width is not faster by the " + margin +
                                      " margin"
                                : ", past the " + margin + " margin") +
                   ". " + flag_spelling("ubatch") + " sets it by hand");
        return true;
    }
    s.note("ubatch", u64s((uint64_t) p.config.graph_width()), src,
           "A prompt runs in one pass: on this machine's requests the full width is as fast or faster.",
           room + "; " + nums +
               (narrow_held ? ", the full width past the " + margin + " margin over the narrow graph in force"
                            : "; the narrow graph is not faster by the " + margin + " margin") +
               ". " + flag_spelling("ubatch") + " sets it by hand");
    return true;
}

// Whether a device computes this graph's matmuls, from what the plan already holds: layers on a device
// of its own (where llama.cpp's op offload also hands that device the wide host-weight matmuls), a device
// expert cache (the experts computed on the device), or a prefill device the caller named. A device the
// plan itself arms for the prefill is decided later, and bound_prefill_width holds the graph then.
bool device_computes_graph(const Planning & s) {
    const bool own = !devices_share_host_memory(s.hw) && s.hw.device_local_memory() > 0;
    // n_gpu_layers is -1 where the fitter placed every layer (llama.cpp's "all"), so "a layer on a
    // device" is any count but zero. Read as > 0, a model that fills a 24 GB card whole was planned
    // as if no device computed it: its graph went as wide as the context, past the card's memory.
    const bool layers = own && s.placement.fitted && s.placement.n_gpu_layers != 0;
    const bool cache = s.p.config.moe.device_cache_mb > 0 || s.p.config.trial.device_tier == 1;
    return layers || cache || s.p.config.prefill.enabled();
}
} // namespace

// A card with memory of its own holds part of the model for the whole run: layers the fitter
// placed on it, or the expert cache. A prefill device alone is not this: it holds the model only
// during a prompt, and on shared memory not at all.
bool card_holds_model(const Planning & s) {
    if (devices_share_host_memory(s.hw) || s.hw.device_local_memory() == 0) return false;
    const bool layers = s.placement.fitted && s.placement.n_gpu_layers != 0;
    return layers || s.p.config.moe.device_cache_mb > 0 || s.p.config.trial.device_tier == 1;
}
namespace {

// The widest pass a device is planned at (PlannerPolicy::ubatch_max_device), never under ubatch_min.
// The image floor does not lift it: a cap on an image's tokens would otherwise widen every prompt's
// pass on the device past what its expert matmul is known to run (#533).
uint32_t device_pass_bound(const PlannerPolicy & pol) {
    return pol.ubatch_max_device > 0 ? std::max(pol.ubatch_max_device, pol.ubatch_min) : 0;
}

// What a device's bound does to images, said where it is narrower than their cap: an image wider than
// the pass is refused with the error that names the settings, rather than every prompt going wider.
std::string image_past_bound(const RunConfig & c, uint32_t bound) {
    const uint32_t floor_w = (uint32_t) c.graph_width_floor();
    if (bound == 0 || floor_w <= bound) return std::string();
    return " An image may take up to " + u64s(floor_w) + " tokens (" + flag_spelling("image-max-tokens") +
           "), past this bound: such an image, if its tokens attend both ways, is refused with a message naming "
           "the settings, since the bound holds every prompt and an image is the rarer case.";
}
} // namespace

void choose_graph_width(Planning & s) {
    Plan & p = s.p;
    const bool device_in_pool = devices_share_host_memory(s.hw);
    auto buffers = [&](uint32_t w) {
        const Placement q = s.placement.at_width(w);
        return q.raw_host_compute_bytes + (device_in_pool ? q.device_compute_bytes : 0);
    };
    // Short of room: the fitter left a whole layer, and with it that layer's dense part, on the host
    // beside a device of its own. Where every layer is on the device, the wide graph costs the device
    // tier cache, not a dense part: that trade (a larger cache for decode against a narrower graph for
    // prefill) is left to the widest graph until it is priced. Measured on a 24 GB card where every
    // layer fit: narrowing to 4096 tokens grew the cache from 12.4 to 17.6 GB and decode by 7-12%, and
    // cost a 9756-token prompt's prefill 24-28% (1560-1668 to 1189-1201 tok/s). The one narrowing
    // there that is no trade, the whole model fitting the device, is asked of the fitter by
    // probe_and_plan, since only a placement can say it.
    const uint64_t device_memory = device_in_pool ? 0 : s.hw.device_local_memory();
    // No layer on the card at all is the shortest of all: the wide graph's buffers took the room the
    // first layer needed. Measured on a 24 GB card with 12 GiB left free, a 35B MoE model at 4 bits at a 40960
    // context: the full width reserved 11.8 GiB of device buffers, the fitter placed 0 of 41 layers and
    // the decode ran on the host at 12.5 tok/s; at 10240 tokens it placed all 41 and decoded at 75-81.
    const bool device_short = device_memory > 0 && s.placement.fitted && s.placement.device_compute_per_token > 0 &&
                              s.placement.n_gpu_layers >= 0 && (uint32_t) s.placement.n_gpu_layers <= s.model.n_layer;
    // The narrowest graph: llama.cpp's own physical batch, or the most tokens one image takes where
    // its tokens must go in one pass (RunConfig::graph_width_floor).
    // Where a device computes the graph, the image floor is held to the device's bound: the bound wins.
    const uint32_t bound = device_computes_graph(s) ? device_pass_bound(s.pol) : 0;
    const uint32_t image_w = (uint32_t) p.config.graph_width_floor();
    const uint32_t narrowest = std::max(s.pol.ubatch_min, bound > 0 ? std::min(image_w, bound) : image_w);
    const uint32_t device_width = device_short ? device_share_width(s.placement, s.hw, s.pol, narrowest) : 0;
    auto device_buffers = [&](uint32_t w) { return s.placement.at_width(w).device_compute_bytes; };
    auto device_over = [&](uint32_t w) { return device_width > 0 && w > device_width; };
    auto over = [&](uint32_t w) {
        return buffers(w) > s.holdable * (double) s.pol.compute_share_max || (device_short && device_over(w));
    };
    const uint32_t probed = s.placement.compute_width;
    // dt:plan.width
    if (s.req.is_pinned("ubatch")) {
        s.note("ubatch", u64s((uint64_t) p.config.n_ubatch), Source::Operator,
               u64s((uint64_t) p.config.n_ubatch) + " tokens per pass, as you set it.",
               "set by the caller; the planner leaves it alone" +
                   (probed ? ", and the compute buffers are counted at that width: " + mib_text(buffers(probed))
                           : std::string()));
        return;
    }
    if (probed == 0 || s.placement.host_compute_per_token == 0) {
        s.note("ubatch", u64s((uint64_t) p.config.graph_width()), Source::Unprobed,
               u64s((uint64_t) p.config.graph_width()) +
                   " tokens per pass, the default: its memory cost was not measured.",
               "what a token of graph width costs in compute buffers was not measured here, so the "
               "width is not this plan's to choose; keeping the default");
        return;
    }
    // The widest candidate is the whole context where the width was left to the default. The probe
    // measured the buffers at the default width (RunConfig::graph_width), which a long context caps,
    // and at half of it, both at this context, so the per-token slope already carries what the
    // attention mask costs a token of width here: a wider graph at the same context is priced by
    // extending that line (Placement::at_width). Where a device's part of the buffers was not
    // measured, a wider graph is not priced, and the candidate stays the probed width.
    uint32_t n_ctx = (uint32_t) p.config.n_ctx;
    if (s.placement.n_ctx > 0 && s.placement.n_ctx < n_ctx) n_ctx = s.placement.n_ctx;
    const bool device_priced = s.placement.device_compute_bytes == 0 || s.placement.device_compute_per_token > 0;
    const bool extend = p.config.n_ubatch == 0 && device_priced && probed < n_ctx;
    const uint32_t full = extend ? n_ctx : probed;
    // A device that computes the graph is bounded by the widest pass its expert matmul is known to
    // run (PlannerPolicy::ubatch_max_device, `bound` above), whatever its memory allows.
    const std::string images = image_past_bound(p.config, bound);
    const uint32_t top = bound > 0 && full > bound ? bound : full;
    const uint32_t w = narrowed_width(top, narrowest, over);
    // The width taken: its buffers charged, and the session told it whenever it is not the width the
    // config opens with anyway (at the context the placement settles, which apply_placement adopts).
    RunConfig opened = p.config;
    opened.n_ctx = (int) n_ctx;
    const uint32_t default_width = (uint32_t) opened.graph_width();
    auto take = [&](uint32_t width) {
        s.placement = s.placement.at_width(width);
        p.placement = s.placement;
        if (width != default_width) p.config.n_ubatch = (int) width;
    };
    const std::string pct = pct_text(s.pol.compute_share_max);
    const std::string share = pct + " of the " + mib_text(s.holdable) + " this process may hold";
    const bool device_bound = device_short && device_over(full);
    // What the widest graph is, said as it is, and how its buffers were priced when it is wider than
    // the probe measured.
    const std::string widest =
        full >= n_ctx ? "a graph as wide as the context (" + u64s(full) + " tokens" +
                            (full > probed ? ", its buffers priced by extending the " + mib_text(buffers(probed)) +
                                                 " measured " + u64s(probed) +
                                                 " tokens wide at this context along the cost of a token of width "
                                                 "measured there)"
                                           : std::string(")"))
                      : "a graph " + u64s(full) +
                            " tokens wide (the width the placement was measured at; a wider one is not priced here)";
    // dt:plan.width.bound
    if (bound > 0 && w == top && top < full) {
        // Narrowed by the bound: inside it, the memory takes the graph.
        const bool full_fits = !over(full);
        take(w);
        if (width_across_loads(s, w)) return;
        s.note("ubatch", u64s(w), Source::Policy,
               u64s(w) + " tokens per pass: the widest a device's expert matmul is known to run.",
               widest + (full_fits ? " would fit in memory" : " would not fit in memory either") +
                   ", but a device computes it, and past " + u64s(bound) +
                   " tokens a pass can abort in the backend's expert matmul (#533); a longer prompt takes more "
                   "passes." +
                   images + " " + flag_spelling("ubatch") + " sets it by hand");
        return;
    }
    if (w == full) {
        take(full);
        if (width_across_loads(s, full)) return;
        s.note("ubatch", u64s(full), Source::Derived,
               (full < n_ctx ? "A prompt up to " + u64s(full) + " tokens runs in one pass: that takes only "
                             : std::string("A prompt runs in one pass: that takes only ")) +
                   size_brief(buffers(full)) + ".",
               widest + " reserves " + mib_text(buffers(full)) + " of compute buffers, inside " + share +
                   ": a prompt that wide is computed in one pass." + images);
        return;
    }
    const uint64_t before = device_bound ? device_buffers(full) : buffers(full);
    const uint64_t after = device_bound ? device_buffers(w) : buffers(w);
    const std::string where = device_bound ? pct + " of the " + mib_text(device_memory) +
                                                 " of device memory, where the fitter left layers on the host"
                                           : share;
    // Held at the floor an image sets, past the share: said, since the share alone would go narrower.
    const std::string image_floor =
        narrowest > s.pol.ubatch_min && w == narrowest && over(w)
            ? " It stays at least " + u64s(narrowest) + " tokens wide: an image takes up to that many, in one pass."
            : std::string();
    take(w);
    s.note("ubatch", u64s(w), Source::Policy,
           u64s(w) + " tokens per pass; wider would take " + size_brief(before) +
               (device_bound ? " of the device's memory." : " from the cache."),
           widest + " would reserve " + mib_text(before) + " of compute buffers" +
               (device_bound ? " on the devices" : "") + ", more than " + where + "; at " + u64s(w) + " tokens it is " +
               mib_text(after) +
               ". A prompt takes more passes and the expert cache keeps the rest: a prompt is paid once and a "
               "token every time." +
               image_floor + images + " " + flag_spelling("ubatch") + " sets it by hand");
}

// The width for a model with no experts, whose plan ends before the rule above. Where the cards hold a
// part of it, their compute buffers and the layers share the same memory, so a buffer past its share of a
// card is layers the host computes on every token; probe_and_plan then places again at the width taken.
// The prompt gives nothing back for a wide graph here: with no expert to gather a pass costs the layers'
// own weights. Measured on an 8 GB card behind PCIe 3 x8 with a 12B model at 4 bits and a 131072 context:
// 8192 tokens wide placed 10 of 48 layers, read a 23.9k-token prompt in 28.7 s and decoded at 2.2 tok/s;
// 1024 wide placed 32, read it in 27.4 s and decoded at 7.1 (512 wide: 34 layers, 34.3 s, 8.1).
// A model whole on the cards or on the host keeps the width it had: neither has a layer to win.
void narrow_dense_split(Planning & s) {
    const Placement & pl = s.placement;
    // dt:plan.width.dense
    if (s.req.is_pinned("ubatch") || devices_share_host_memory(s.hw) || !pl.fitted ||
        layer_slots(pl.n_gpu_layers, s.model).host_blocks() == 0)
        return;
    RunConfig & c = s.p.config;
    const uint32_t image_w = (uint32_t) c.graph_width_floor(), bound = device_pass_bound(s.pol);
    const uint32_t w = device_share_width(pl, s.hw, s.pol, bound > 0 ? std::min(image_w, bound) : image_w);
    if (w == 0 || w >= pl.compute_width) return;
    const uint32_t full = pl.compute_width;
    const uint64_t before = pl.device_compute_bytes, after = pl.at_width(w).device_compute_bytes;
    s.placement = pl.at_width(w);
    s.p.placement = s.placement;
    c.n_ubatch = (int) w;
    s.note("ubatch", u64s(w), Source::Policy,
           u64s(w) + " tokens per pass; wider would take " + size_brief(before) +
               " of the device's memory from layers.",
           "the card holds only a part of this model, and a graph " + u64s(full) + " tokens wide reserves " +
               mib_text(before) + " of compute buffers there, more than " + pct_text(s.pol.compute_share_max) +
               " of its memory; at " + u64s(w) + " tokens it is " + mib_text(after) +
               ", and the room goes to layers the CPU would compute on every token." + image_past_bound(c, bound) +
               " " + flag_spelling("ubatch") + " sets it by hand");
}

// A prefill device the plan armed computes every prompt's pass, as wide as the graph: held to the
// device's bound like any device that computes the graph (#533). The width rule ran before the device
// was chosen, so a graph it left wider is narrowed here; narrower only gives memory back.
// The width that rule holds the graph to, or 0 where it leaves the graph as it is. Asked before the
// device is armed too (fit_prefill_device), so the device is weighed with the graph it will run.
uint32_t prefill_width_bound(const Planning & s) {
    const uint32_t bound = device_pass_bound(s.pol);
    return s.req.is_pinned("ubatch") || bound == 0 || (uint32_t) s.p.config.graph_width() <= bound ? 0 : bound;
}

void bound_prefill_width(Planning & s) {
    Plan & p = s.p;
    const uint32_t bound = prefill_width_bound(s);
    if (bound == 0) return;
    const uint32_t was = (uint32_t) p.config.graph_width();
    s.placement = s.placement.at_width(bound);
    p.placement = s.placement;
    p.config.n_ubatch = (int) bound;
    restate(p, "ubatch", u64s(bound), Source::Policy,
            u64s(bound) + " tokens per pass: the widest a device's expert matmul is known to run.",
            "the plan chose " + u64s(was) + " tokens wide, and then armed " + p.config.prefill.device +
                " for the prefill, which computes every pass; past " + u64s(bound) +
                " tokens a pass can abort in the backend's expert matmul (#533), so a longer prompt takes more "
                "passes." +
                image_past_bound(p.config, bound) + " " + flag_spelling("ubatch") + " sets it by hand");
}

// A device that failed under this model's graph on an earlier load (MeasuredKnobs::device_failed_width)
// is handed half that width from then on, whatever the rules above chose: they priced memory and speed,
// and a pass the device does not finish has neither. Run last, so no rule widens past it, and only
// where a device computes part of the graph, the only place that failure was recorded from. Narrower
// only gives compute buffers back, so what the rules sized against the wider graph still fits. A width
// typed by hand is the caller's and stands.
void cap_failed_width(Plan & p, const ModelProfile & model, const PlanRequest & req) {
    const int failed = model.knobs.device_failed_width;
    // dt:plan.failed-width
    if (failed <= 0 || req.is_pinned("ubatch")) return;
    const RunConfig & c = p.config;
    if (c.n_gpu_layers == 0 && !c.prefill.enabled() && c.moe.device_cache_mb <= 0) return;
    const int was = c.graph_width();
    const int cap = std::max(1, failed / 2);
    if (was <= cap) return;
    p.config.n_ubatch = cap;
    p.placement = p.placement.at_width((uint32_t) cap);
    // A width trial was armed against the width the rules chose: neither of its sides runs now, and a
    // load timed at the cap and filed under either would make its record say what it did not measure.
    p.config.trial.width_side = -1;
    p.config.trial.width_narrow = 0;
    restate(p, "ubatch", std::to_string(cap), Source::Measured,
            std::to_string(cap) + " tokens per pass: a device failed under " + std::to_string(failed) +
                "-token passes on an earlier load.",
            "the rules chose " + std::to_string(was) + " tokens wide; a compute backend failed while a device ran " +
                "this model's graph at " + std::to_string(failed) + " tokens on an earlier load (a device lost, most " +
                "often a driver ending a submission it found too long), so a pass is half that, and a failure at " +
                "this width halves it again. A long prompt takes more passes. " + flag_spelling("ubatch") +
                " sets it by hand");
}
} // namespace plan_rules

} // namespace bmoe
