
// Whether a model drafts and with which draft, decided across loads. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {
namespace {

// ── a draft, decided across loads where the verify's reads stay in memory ──
// Whether the side this configuration serves keeps a verify's reads in memory. A verify computes
// 1 + draft positions in one pass and reads the union of their experts, more than a token reads. Held
// whole, every expert is in memory. From a device expert cache, the cache has to hold that union, which
// is at most 1 + draft token cycles; under it a verify evicts what the same pass still needs. Streamed
// from the file it is not: on a 16 GB laptop a verify took a token's reads from 32 to 51 MiB and the
// draft lost. The facts are the configuration's and the model's, so it reads the same on any machine.
bool verify_reads_held(const RunConfig & c, const ModelProfile & m, int draft, std::string & why) {
    const uint64_t cache = (uint64_t) std::max(0, c.moe.device_cache_mb) << 20;
    if (cache > 0) {
        const uint64_t need = (uint64_t) (1 + std::max(0, draft)) * m.token_cycle_bytes;
        why = "a " + mib_text(cache) + " device expert cache " +
              (need > 0 && cache >= need ? "holds" : "does not hold") + " a verify's experts (" +
              u64s((uint64_t) (1 + draft)) + " token cycles, " + mib_text(need) + " at most)";
        return need > 0 && cache >= need;
    }
    why = c.moe.enabled ? "the model streams: a verify widens the experts a step reads from the file"
                        : "the model is held whole";
    return !c.moe.enabled;
}

// Each draft as it would be armed, at each width it may run at: the width typed, the width its load
// was measured at, or the plan's two (draft_tokens, draft_tokens_wide), the one priced faster kept.
// On a device whose memory is its own, the draft opens beside the target in room the device expert
// cache was sized into (draft_device_bytes): the cache gives the draft those bytes, and what is left
// has to hold a token's experts still; where the device's memory is the host's, the host's ledger
// holds it. A draft model goes where its target's experts are computed: on the device of a device
// expert cache, unless the caller placed it. Priced: the verify step from the routing record at the
// cache that is left (step_seconds), the draft's own pass, and the tokens a verify yields at its
// acceptance - measured on its load, or the prior (draft_accept_prior) - against the decode without.
struct ArmedDraft {
    DraftOption o;
    RunConfig config;
    uint64_t lent = 0;
    std::string where;
    int draft = 0;
    double priced = 0.0; // tok/s, 0 unpriced
    // The plan made again with the draft model armed, where its room came from the target's own
    // placement (place_draft_file): it replaces this one when the draft serves.
    std::shared_ptr<Plan> replanned;
};

std::vector<ArmedDraft> price_draft_options(const Plan & p,
                                            const std::vector<DraftOption> & all,
                                            const RunConfig & base,
                                            const HardwareProfile & hw,
                                            const ModelProfile & m,
                                            const Placement & projected,
                                            const PlanRequest & req,
                                            const PlannerPolicy & pol,
                                            const StepRates & rates,
                                            double none_priced);
double pick_and_arm(Plan & p,
                    const std::vector<ArmedDraft> & options,
                    const ModelProfile & m,
                    const PlannerPolicy & pol,
                    double none_priced);

// The per-position acceptance a draft is priced at: what its loads measured, or the prior.
double draft_alpha(const MeasuredKnobs & mk, bool head, const PlannerPolicy & pol) {
    const int at = head ? mk.spec_draft : mk.drafter_draft;
    return at > 0 ? accept_alpha(head ? mk.spec_accept : mk.drafter_accept, at)
                  : accept_alpha((double) pol.draft_accept_prior, pol.draft_tokens);
}

// One step of a head's own pass: it runs one block per drafted token.
double head_pass_seconds(const StepRates & at, const ModelProfile & m, int draft, uint64_t cache) {
    return draft * step_seconds(at, m, 1, cache) / std::max<uint32_t>(1, m.n_layer);
}

} // namespace

// Whether a model drafts and with which draft, decided across loads like the shared-memory device
// (MeasuredKnobs::spec_tps, drafter_tps, no_spec_tps). Asked on the plan as it will serve, so it covers
// every side whose verify reads stay in memory (verify_reads_held): the model held whole, or served from a
// device expert cache that holds a verify, on a device that shares the host's memory as on a card with
// memory of its own. Its sides are the drafts the model has (draft_options) and none. The sign is the
// machine's and the draft's: on a 16 GB laptop serving a 35B model from a device expert cache the head at
// a draft of 3 took the decode from 24.2 to 34.6 tok/s and a draft model to 37.7; on a rented 24 GB card a
// draft model took a 125B model from 66 to 110-114. So the loads measure each draft, one a load, and the
// fastest is kept only past the margin over no draft. The decode without a draft is timed inside a load that
// times a draft, in windows of the same answer that skip it (the session's draft-off windows), never by a
// load of its own: on a rented 32 GB card holding a 35B model whole, its head decoded 341 and 279 tok/s and a
// load timing no draft served both prompts at 204. One decision is timed a load: any other this plan left
// pending goes first, and so does a device whose answers the load compares.
double choose_spec(Plan & p,
                   const RunConfig & base,
                   const HardwareProfile & hw,
                   const ModelProfile & m,
                   const Placement & projected,
                   const PlanRequest & req,
                   const PlannerPolicy & pol) {
    // dt:plan.spec
    const std::vector<DraftOption> all = draft_options(m);
    if (all.empty() || !req.measure_knobs) return 0.0;
    // A model without a routing record of its own is planned again on the prior curve (plan_run_placed),
    // and that plan asked: asked again here on the uncredited curve, a draft it priced out would be
    // weighed on a different hit rate.
    if (!m.hit_curve.credited() && m.is_moe && m.expert_bytes > 0 && m.token_cycle_bytes > 0) return 0.0;
    // A typed mtp-head is not a pin here: without spec=mtp it is the head file the front-end paired
    // (plan_on_facts), and with it spec is pinned.
    if (any_pinned(req, {"spec", "trial-spec"})) return 0.0;
    for (const Decision & x : p.decisions)
        if (x.knob == "spec") return 0.0; // a plan made again from this one already asked
    const RunConfig & c = p.config;
    if (c.spec.enabled()) return 0.0;
    // The experts' copy's side yields to the draft's: a load that times a draft times nothing else, and the
    // copy's side waits for one that does not.
    KnobTrialConfig pending = c.trial;
    pending.staging_side = -1;
    if (names_side(pending) || !pending.answer_device.empty()) return 0.0;
    const StepRates rates = step_rates(c, hw, m);
    // The decode without a draft, priced the same way as the drafts, so the two prices are compared with
    // each other and a measurement with a measurement.
    const double none_priced = rates.ok ? 1.0 / step_seconds(rates, m, 1, rates.cache) : 0.0;

    const std::vector<ArmedDraft> options =
        price_draft_options(p, all, base, hw, m, projected, req, pol, rates, none_priced);
    if (options.empty()) return 0.0;
    return pick_and_arm(p, options, m, pol, none_priced);
}

namespace {

std::vector<ArmedDraft> price_draft_options(const Plan & p,
                                            const std::vector<DraftOption> & all,
                                            const RunConfig & base,
                                            const HardwareProfile & hw,
                                            const ModelProfile & m,
                                            const Placement & projected,
                                            const PlanRequest & req,
                                            const PlannerPolicy & pol,
                                            const StepRates & rates,
                                            double none_priced) {
    const RunConfig & c = p.config;
    const MeasuredKnobs & mk = m.knobs;
    const bool own_memory = c.moe.device_cache_mb > 0 && !devices_share_host_memory(hw);
    // A draft model goes on the device that computes it fastest, whatever side serves
    // (place_draft_file). Beside a card's device expert cache both homes are weighed here, its pass and
    // the cache that is left against the host's pass and the whole cache; elsewhere the plan is made
    // again with it armed, and the room the target's placement gives it is that plan's.
    const std::vector<const ComputeDevice *> fast = draft_devices(hw);
    bool any_own = false;
    for (const ComputeDevice & d : hw.devices)
        any_own = any_own || (!d.is_cpu && d.usable != Tri::No && d.has_own_memory());
    const bool place_drafter = !req.is_pinned("drafter-on-devices") && !fast.empty();
    const double host_dense_s = hw.host_dense_rate() > 0.0 ? 1.0 / (hw.host_dense_rate() * units::kGiBf) : 0.0;
    const double fast_dense_s = fast.empty() ? 0.0 : 1.0 / (dense_rates(hw, *fast.front()).device * units::kGiBf);
    std::vector<ArmedDraft> options;
    for (const DraftOption & o : all) {
        const bool head = o.source == DraftSource::mtp;
        const int share_at = head ? mk.spec_draft : mk.drafter_draft;
        std::vector<int> widths;
        if (req.is_pinned("draft"))
            widths = {c.spec.draft_max};
        else if (o.tps > 0.0 && share_at > 0)
            widths = {share_at};
        else
            widths = {pol.draft_tokens, pol.draft_tokens_wide};
        const double alpha = draft_alpha(mk, head, pol);
        bool have = false;
        ArmedDraft best;
        // The homes a draft model is weighed in: the fastest device first, then the host; a head is the
        // model's own block, where its layer is.
        const bool drafter = o.source == DraftSource::drafter;
        std::vector<int> homes = {-1};
        if (drafter && place_drafter && own_memory)
            homes = {1, 0};
        else if (drafter && !req.is_pinned("drafter-on-devices"))
            homes = {0};
        for (int d : widths) {
            // The card holds it beside the cache at this width: the host is weighed only on a pass it can
            // price from a measurement or its compute (draft_pass_seconds), never on its weights alone.
            bool on_card = false;
            for (int home : homes) {
                if (home == 0 && on_card) {
                    SpecConfig host = c.spec;
                    host.source = DraftSource::drafter;
                    host.drafter_on_devices = false;
                    bool known = false;
                    draft_pass_seconds(hw, m, host, nullptr, m.drafter.bytes, d, &known);
                    if (!known) continue;
                }
                ArmedDraft a{o, c, 0, "", d, 0.0, nullptr};
                a.config.spec.source = o.source;
                a.config.spec.draft_max = d;
                uint64_t file_weights = 0;
                StepRates at = rates;
                // A head in a file of its own is placed by the plan made again with it armed (place_draft_file),
                // as a draft model off a card's cache is.
                if (head && !m.mtp_head_file.path.empty()) {
                    a.config.spec.mtp_head = m.mtp_head_file.path;
                    RunConfig armed = base;
                    armed.spec = a.config.spec;
                    armed.spec.mtp_head_on_devices = false;
                    auto q = std::make_shared<Plan>(plan_run_placed(armed, hw, m, projected, req, pol));
                    if (q->config.spec.is_mtp() && !names_side(q->config.trial) &&
                        q->config.trial.answer_device.empty()) {
                        a.config = q->config;
                        a.replanned = q;
                        at = step_rates(a.config, hw, m);
                        if (!at.ok) at = rates;
                    }
                }
                if (drafter) {
                    a.config.spec.drafter_file = m.drafter.path;
                    if (home >= 0) a.config.spec.drafter_on_devices = home == 1;
                    // Off a card's cache, the plan made again with it armed places it (place_draft_file).
                    if (home == 0 && place_drafter && !own_memory && any_own) {
                        RunConfig armed = base;
                        armed.spec = a.config.spec;
                        armed.spec.drafter_on_devices = false;
                        auto q = std::make_shared<Plan>(plan_run_placed(armed, hw, m, projected, req, pol));
                        if (q->config.spec.drafter_on_devices && !names_side(q->config.trial) &&
                            q->config.trial.answer_device.empty()) {
                            a.config = q->config;
                            a.replanned = q;
                            at = step_rates(a.config, hw, m);
                            if (!at.ok) at = rates;
                        }
                    }
                    if (a.config.spec.drafter_on_devices && fast.size() > 1 && !req.is_pinned("draft-device") &&
                        !a.replanned)
                        a.config.spec.draft_device = fast.front()->name;
                    if (a.config.spec.drafter_on_devices && !a.replanned) file_weights = m.drafter.bytes;
                }
                if (own_memory) {
                    const uint64_t cache = (uint64_t) c.moe.device_cache_mb << 20;
                    const uint64_t context = draft_device_bytes(a.config, m, projected, d, 0);
                    const uint64_t weights = file_weights && !fast.empty()
                                                 ? cache_for_one_card(projected, fast.front()->name, file_weights)
                                                 : file_weights;
                    a.lent = std::min(cache, context + weights);
                    if (cache - a.lent < std::max<uint64_t>(m.token_cycle_bytes, 1)) continue; // no room for both
                    a.config.moe.device_cache_mb = (int) mib(cache - a.lent);
                    if (home == 1) on_card = true;
                }
                const uint64_t at_cache = at.held_whole ? 0 : (uint64_t) a.config.moe.device_cache_mb << 20;
                const double verify_s = at.ok ? step_seconds(at, m, (uint32_t) (1 + d), at_cache) : -1.0;
                if (verify_s > 0.0) {
                    const uint64_t cache = at_cache;
                    // The draft's own pass: the head's blocks (head_pass_seconds), or a draft model's weights
                    // read once for the block it proposes, where it was placed.
                    const double dense_s = !drafter                            ? at.dense_s_per_byte
                                           : !a.config.spec.drafter_on_devices ? host_dense_s
                                           : fast_dense_s > 0.0                ? fast_dense_s
                                                                               : at.dense_s_per_byte;
                    // A draft model's pass where it is computed, measured there or priced
                    // (draft_pass_seconds), where the plan has a device to put it on.
                    const double draft_s =
                        head ? head_pass_seconds(at, m, d, cache)
                        : !fast.empty() || !a.config.spec.drafter_on_devices
                            ? draft_pass_seconds(hw, m, a.config.spec,
                                                 a.config.spec.drafter_on_devices ? fast.front() : nullptr,
                                                 m.drafter.bytes, d)
                            : (double) m.drafter.bytes * dense_s;
                    a.priced = tokens_per_verify(alpha, d) / (verify_s + draft_s);
                    a.where =
                        at.held_whole ? "the model is held whole" : "a " + mib_text(cache) + " device expert cache";
                } else if (!verify_reads_held(a.config, m, d, a.where)) {
                    continue; // unpriced: the coarse bound, a cache of 1 + draft token cycles
                }
                if (!have || a.priced > best.priced) {
                    best = std::move(a);
                    have = true;
                }
            }
        }
        if (!have) continue;
        // A draft the price puts inside the margin over no draft is not worth a load to time; one a
        // load measured is weighed on its measurement.
        if (o.tps <= 0.0 && best.priced > 0.0 && none_priced > 0.0 &&
            best.priced <= none_priced * (1.0 + (double) pol.min_draft_win))
            continue;
        options.push_back(std::move(best));
    }
    return options;
}

// The drafts priced (price_draft_options) against the decode without one: a draft not yet timed is
// timed, then the fastest is kept only past the margin, weighed on this machine's request mix.
double pick_and_arm(Plan & p,
                    const std::vector<ArmedDraft> & options,
                    const ModelProfile & m,
                    const PlannerPolicy & pol,
                    double none_priced) {
    RunConfig & c = p.config;
    const MeasuredKnobs & mk = m.knobs;
    const char * knob = "spec";
    const double off = mk.no_spec_tps;
    const double margin_f = (double) pol.min_draft_win;
    const std::string margin = pct_text(margin_f);
    std::string sides;
    for (const ArmedDraft & a : options) {
        char r[160];
        if (a.o.tps > 0.0)
            std::snprintf(r, sizeof(r), "%.2f tok/s with %s (measured)", a.o.tps, a.o.words);
        else if (a.priced > 0.0)
            std::snprintf(r, sizeof(r), "%.2f tok/s with %s at a draft of %d (priced)", a.priced, a.o.words, a.draft);
        else
            std::snprintf(r, sizeof(r), "untimed with %s", a.o.words);
        sides += (sides.empty() ? "" : ", ") + std::string(r);
    }
    if (none_priced > 0.0) {
        char r[64];
        std::snprintf(r, sizeof(r), " (%.2f priced without)", none_priced);
        sides += r;
    }
    char off_s[64];
    std::snprintf(off_s, sizeof(off_s), "%.2f without", off);
    const std::string measured = sides + " against " + (off > 0.0 ? std::string(off_s) : "untimed without");
    const std::string held = options.front().where;

    // The draft armed as its option has it, or nothing where validate() refuses it there: the plan never
    // hands a load a configuration that cannot open.
    std::string refused;
    const auto arm = [&](const ArmedDraft & a, int side) -> bool {
        RunConfig armed = a.config;
        armed.trial.spec_side = side;
        if (side >= 0) armed.trial.staging_side = -1;
        // validate() takes a draft beside a sampling chain, but the plan arms one only where the session
        // decodes greedily, as it did while validate() refused the pair: a draft under a chain is the
        // caller's choice (--spec), and the plan's choice stays what it was.
        if (armed.spec.enabled() && (armed.sampling.temp > 0.0f || armed.sampling.penalized())) {
            refused = "the session samples, and the plan arms a draft only for greedy decoding (--spec arms one)";
            return false;
        }
        const ValidationResult v = validate(armed);
        if (!v.ok) {
            refused = v.error;
            return false;
        }
        // Made again with the draft model armed: that plan's placement and its account are the run's.
        if (a.replanned) p = *a.replanned;
        c = armed;
        if (a.lent > 0) note_cache_lent(p, a.lent, "the draft, which opens beside the target");
        return true;
    };
    const auto note = [&](std::string value, Source src, std::string brief, const std::string & reason) {
        Decision d;
        d.knob = knob;
        d.value = std::move(value);
        d.source = src;
        d.brief = std::move(brief);
        d.reason = held + "; " + reason;
        p.decisions.push_back(std::move(d));
    };
    const auto without = [&](Source src, const std::string & brief, const std::string & reason) {
        note("off", src, brief, reason);
    };
    double armed_tps = 0.0; // what the armed draft decodes at: its measurement, or its price
    const auto with_draft = [&](const ArmedDraft & a, Source src, const std::string & brief, const std::string & reason,
                                int side) {
        if (arm(a, side)) {
            armed_tps = a.o.tps > 0.0 ? a.o.tps : a.priced;
            note(c.spec.source_name(), src, brief,
                 reason + "; " + u64s((uint64_t) a.draft) + " tokens drafted per verify, with " + a.o.words +
                     (a.lent > 0 ? "; the device expert cache gives the draft " + mib_text(a.lent) +
                                       " (its weights, KV, compute and the layer input it reads), " +
                                       u64s((uint64_t) c.moe.device_cache_mb) + " MiB left"
                                 : std::string()));
        } else
            without(Source::Derived, "No draft: this configuration cannot draft.",
                    "the draft could not be armed here: " + refused);
    };

    // dt:plan.spec.sides
    // A draft whose loads failed here as often as a plan allows is out; with none left, no draft.
    std::vector<const ArmedDraft *> alive;
    for (const ArmedDraft & a : options)
        if (!lost(a.o.unviable)) alive.push_back(&a);
    if (alive.empty()) {
        without(Source::Measured, "No draft: loads that drafted failed here.",
                "loads of this model with each of its drafts failed on this machine");
        return armed_tps;
    }
    // A draft not yet timed: this load serves it and times it, one draft a load, and the decode without
    // one in windows between its own; its failure to open reopens without it (the server's other side), and
    // counts.
    const std::string windows = "the decode without a draft is timed in windows of the same answers that skip "
                                "the draft, and the plan after keeps the fastest draft only where it decodes "
                                "faster than none by the " +
                                margin + " margin";
    for (const ArmedDraft * a : alive)
        if (a->o.tps <= 0.0) {
            with_draft(*a, Source::Derived, "This load drafts, and times it against no draft.",
                       "no load has timed this draft on this machine (" + measured +
                           "); every draft is timed, one a load, and " + windows,
                       a->o.side);
            return armed_tps;
        }
    // Every side is weighed on a request of this machine's mix (request_costs): its decoded tokens, and
    // its prompt where loads here served prompts on each side (MeasuredKnobs::spec_prompt_tps). A draft
    // computes every prompt again in a context of its own, so it can decode faster and serve a request
    // slower: on a rented pair of 16 GB cards holding a 35B MoE model whole the head decoded 107 tok/s
    // against 83 and computed a 4612-token prompt at 1390 tok/s against 3208.
    const RequestMix mix = request_mix(mk, pol, 0);
    const double per_token = mix.prompt_per_token();
    // The drafts are ranked with their prompts only where every one has a prompt rate measured at a
    // length alike to the others' (prompt_lengths_alike); otherwise on the decode alone.
    bool all_prompts = per_token > 0.0;
    for (const ArmedDraft * a : alive)
        for (const ArmedDraft * b : alive)
            all_prompts = all_prompts && a->o.prompt_tps > 0.0 &&
                          prompt_lengths_alike(side_rates(a->o.tps, a->o.prompt_tps, a->o.prompt_at),
                                               side_rates(b->o.tps, b->o.prompt_tps, b->o.prompt_at)) &&
                          prompt_rate_answers(side_rates(a->o.tps, a->o.prompt_tps, a->o.prompt_at), mix.prompt);
    const auto request_s = [&](const ArmedDraft * a) {
        return request_seconds(side_rates(a->o.tps, a->o.prompt_tps, a->o.prompt_at), per_token, all_prompts);
    };
    const ArmedDraft * best = alive.front();
    for (const ArmedDraft * a : alive)
        if (request_s(a) < request_s(best)) best = a;
    if (off > 0.0) {
        const RequestCosts rc =
            request_costs(side_rates(off, mk.no_spec_prompt_tps, mk.no_spec_prompt_at),
                          side_rates(best->o.tps, best->o.prompt_tps, best->o.prompt_at), per_token, mix.prompt);
        const std::string with = std::string("with ") + best->o.words;
        const std::string weighed = measured + weighed_words(rc, mix, "without a draft", mk.no_spec_prompt_tps,
                                                             with.c_str(), best->o.prompt_tps);
        if (challenger_wins({rc.in_force_s, false}, {rc.challenger_s, false}, margin_f))
            with_draft(*best, Source::Measured,
                       rc.prompts ? "The model drafts, which serves a request faster here."
                                  : "The model drafts, which decodes faster here.",
                       weighed + "; the fastest draft is past the " + margin + " margin", -1);
        else
            without(Source::Measured,
                    rc.prompts ? "No draft: drafting does not serve a request faster here."
                               : "No draft: drafting does not decode faster here.",
                    weighed + "; the fastest draft is inside the " + margin + " margin");
        return armed_tps;
    }
    if (lost(mk.no_spec_unviable)) {
        with_draft(*best, Source::Measured, "The model drafts: loads without a draft failed here.",
                   measured + "; loads of this model without a draft failed on this machine", -1);
        return armed_tps;
    }
    // Every draft timed and the decode without one not (a record kept before loads timed it in windows, or
    // a load whose answers ended before its windows did): the fastest draft is served and timed again, and
    // its windows time the decode without it. A load of its own without a draft would serve every answer on
    // the side the drafts' own numbers expect to lose.
    // dt:plan.spec.off-windows
    with_draft(*best, Source::Derived, "This load drafts, and times it against no draft.",
               measured + "; the decode without a draft is untimed, so this load serves the fastest draft and " +
                   windows,
               best->o.side);
    return armed_tps;
}

} // namespace

double
drafting_rate(const RunConfig & c, const HardwareProfile & hw, const ModelProfile & m, const PlannerPolicy & pol) {
    if (!c.spec.uses_driver() || c.spec.draft_max <= 0) return 0.0;
    const StepRates at = step_rates(c, hw, m);
    if (!at.ok) return 0.0;
    const int d = c.spec.draft_max;
    const uint64_t cache = at.held_whole ? 0 : at.cache;
    const double verify_s = step_seconds(at, m, (uint32_t) (1 + d), cache);
    if (verify_s <= 0.0) return 0.0;
    const bool head = c.spec.is_mtp();
    const double draft_s = head ? head_pass_seconds(at, m, d, cache) : (double) m.drafter.bytes * at.dense_s_per_byte;
    return tokens_per_verify(draft_alpha(m.knobs, head, pol), d) / (verify_s + draft_s);
}

double tier_side_tps(const RunConfig & c, const PlanRequest & req, const MeasuredKnobs & mk, bool cache) {
    if (req.is_pinned("spec") && c.spec.uses_driver())
        return cache ? mk.device_cache_draft_tps : mk.no_device_cache_draft_tps;
    return cache ? mk.device_cache_tps : mk.no_device_cache_tps;
}

void choose_ngram_resident(Plan & p,
                           const HardwareProfile & hw,
                           const ModelProfile & m,
                           const PlanRequest & req) {
    // dt:plan.spec.ngram
    RunConfig & c = p.config;
    if (req.is_pinned("spec") || req.is_pinned("trial-spec")) return;
    if (c.spec.enabled() || c.moe.enabled) return;
    // Whole model on a device that reads this computer's memory (shared host memory, e.g. HTP0):
    // the weights sit in memory the device can read, a verify batch costs no extra weight reads,
    // and the lookup costs nothing where the text does not repeat. Held on the cores, or streamed,
    // leave it off: there it costs on prose and widens the streamer's reads (docs/ngram.md).
    if (c.device_split.empty() || !devices_share_host_memory(hw)) return;
    const uint64_t budget = budget_bytes(hw);
    if (budget == 0 || m.file_bytes > budget) return;
    const KnobTrialConfig & t = c.trial;
    if (t.device_tier >= 0 || t.width_side >= 0 || t.shared_device_side >= 0 || t.spec_side >= 0 ||
        t.staging_side >= 0)
        return; // a timed trial disables rate timing on a drafting load, so the draft waits for it
    // An untimed answer check (answer_device alone) is not a timed trial and runs raw decodes; it
    // is left to proceed beside the draft.
    std::string devices;
    for (const auto & e : c.device_split)
        if (e.second > 0) devices += (devices.empty() ? "" : ", ") + e.first;
    if (devices.empty()) return;
    c.spec.source = DraftSource::ngram;
    if (!req.is_pinned("draft") && c.spec.draft_max < 8) c.spec.draft_max = 8;
    Decision d;
    d.knob = "spec";
    d.value = c.spec.source_name();
    d.source = Source::Derived;
    d.brief = "n-gram lookup";
    d.reason = "the model is held whole on " + devices +
               ", a device that reads this computer's own memory, so a verify batch reads no more of the model "
               "than one token does; the text so far drafts up to " +
               std::to_string(c.spec.draft_max) +
               " tokens and the answer is unchanged (measured on a resident Qwen3-8B: 12.9 -> 43.0 tok/s, "
               "docs/ngram.md); set --spec off to leave it off";
    p.decisions.push_back(std::move(d));
}

} // namespace plan_rules

} // namespace bmoe
