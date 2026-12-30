// The probe-and-plan sequence (bmoe/auto_plan.h): the adapters of bmoe/probe.h in the one order a
// plan is measured in, then the rules. Composition only - every fact comes from an adapter and
// every decision from plan_run().

#include "bmoe/auto_plan.h"
#include "bmoe/backend_choice.h"

#include "bmoe/log.h"
#include "bmoe/planner.h"
#include "bmoe/params.h"
#include "bmoe/probe.h"
#include "bmoe/routing.h"
#include "bmoe/measured_knobs.h"
#include "bmoe/version.h"
#include "../metrics/memory_snapshot.h"
#include "../io/memory_settle.h"
#include "../io/platform_io.h"
#include "planning.h"

#include "../engine/llama_log.h"

#include "llama.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

namespace bmoe {

namespace {

// The verify widths a draft may run at, for the routing record to be replayed at (draft pricing): the
// plan's two widths, and the run's own where it names one.
std::vector<uint32_t> draft_verify_widths(const RunConfig & cfg) {
    const PlannerPolicy pol = PlannerPolicy::defaults();
    std::vector<uint32_t> w = {(uint32_t) (1 + pol.draft_tokens), (uint32_t) (1 + pol.draft_tokens_wide)};
    const uint32_t typed = (uint32_t) (1 + std::max(0, cfg.spec.draft_max));
    if (std::find(w.begin(), w.end(), typed) == w.end()) w.push_back(typed);
    std::sort(w.begin(), w.end());
    return w;
}

// The capacity fitter's placement of the facts' model at `width` tokens wide, asked of the fitter the
// first time and kept with the facts (AutoPlan::placement_at_width). `snapshot` names the memory
// snapshot taken after a fit that ran.
const Placement & fitted_at(
    const AutoPlan & facts, const RunConfig & cfg, const ModelProfile & model, uint32_t width, const char * snapshot) {
    AutoPlan::FitKey key;
    key.width = width;
    key.n_ctx = (uint32_t) cfg.n_ctx;
    key.type_k = cfg.cache_type_k;
    key.type_v = cfg.cache_type_v;
    if (cfg.spec.enabled())
        key.draft = std::to_string((int) cfg.spec.source) + "|" + std::to_string(cfg.spec.draft_max) + "|" +
                    cfg.spec.mtp_head + "|" + std::to_string(cfg.spec.mtp_head_on_devices);
    auto at = facts.placement_at_width.find(key);
    if (at == facts.placement_at_width.end()) {
        at = facts.placement_at_width
                 .emplace(key, probe_placement(cfg.model_path.c_str(), model, facts.hw, (uint32_t) cfg.n_ctx, width,
                                               cfg.cache_type_k, cfg.cache_type_v, facts.backends, &cfg.spec,
                                               facts.fit_host_only))
                 .first;
        detail::log_memory_snapshot(snapshot);
    }
    return at->second;
}

// The rules on the facts a probe gathered (probe_and_plan's planning half): plan_run on the first
// stage's placement, and the capacity fitter asked again where the plan narrows the graph. `model`
// is the facts' own, or the same with another record of measurements (replan).
Plan plan_layout(const AutoPlan & facts, const RunConfig & cfg, const PlanRequest & req, const ModelProfile & model) {
    const HardwareProfile & hw = facts.hw;
    const Placement & placement = facts.placement;
    Plan plan = plan_run(cfg, hw, model, placement, req);
    // The fitter placed layers around compute buffers as wide as the graph it was given. Where the plan
    // narrowed the graph and a device took buffers of it, the room the narrower buffers leave is the
    // fitter's to give (the dense part of every layer before any cache), so it places again at that
    // width and the rules run on what it places. That includes a device the wide buffers left with no
    // layer at all, where placing again is the whole point. The width stays the first plan's decision:
    // it was made against the wide placement, which is what it narrowed. One pass. A plan may also
    // choose a graph wider than the probe's (the whole context, priced from the probe's slope), but
    // only where no device's placement depends on it: a device that computes the graph is bounded at
    // PlannerPolicy::ubatch_max_device, no wider than the probed default, and one short of room at
    // its share of the probed width.
    const uint32_t width = (uint32_t) plan.config.n_ubatch;
    // dt:plan.layout.narrow
    if (!req.is_pinned("ubatch") && placement.fitted && !placement.shared_memory_placement &&
        (placement.n_gpu_layers != 0 || placement.device_compute_per_token > 0) && width > 0 &&
        width < placement.compute_width) {
        RunConfig narrow = cfg;
        narrow.n_ubatch = (int) width;
        const Placement & at_width = fitted_at(facts, cfg, model, width, "auto-probe-narrow");
        if (at_width.fitted) {
            const Decision * first = nullptr;
            for (const Decision & d : plan.decisions)
                if (d.knob == "ubatch") first = &d;
            const Decision kept = first ? *first : Decision{};
            const KnobTrialConfig trial = plan.config.trial;
            plan = plan_run(narrow, hw, model, at_width, req);
            // Narrowed again on the new placement: that decision stands, it is the narrower one. So does
            // a width trial the first plan set, and the narrow width its requests are recorded against:
            // the second sees its narrow width as the full one. Where the second armed a side of its own
            // that is timed before the width's (the device tier's), or that it already settled against
            // (a shared-memory device, a draft), the width's waits; the experts' copy yields to it
            // (one_trial_a_load, which settles the plan this sequence hands over).
            if (plan.config.n_ubatch == (int) width) {
                for (Decision & d : plan.decisions)
                    if (d.knob == "ubatch" && !kept.knob.empty()) d = kept;
                KnobTrialConfig & now = plan.config.trial;
                if ((trial.width_side >= 0 || trial.width_narrow > 0) && now.device_tier < 0 &&
                    now.shared_device_side < 0 && now.spec_side < 0) {
                    now.width_side = trial.width_side;
                    now.width_narrow = trial.width_narrow;
                }
            }
        }
    }
    // A dense model the cards hold a part of: the graph's buffers there take the room of whole blocks, so
    // the fitter is asked at each halving of the width and each is priced on a request
    // (dense_split_seconds). Taken is the widest one no other beats by the margin every side has to win
    // by: of widths a request takes about as long on, the widest reads a long prompt soonest. A model far
    // larger than the card, which wins a block or two and copies the rest once more for each pass, keeps
    // the wide graph. Measured on an 8 GB card behind PCIe 3 x8 with a 12B model at a 131072
    // context: 8192 tokens wide placed 10 of 48 layers, read a 23.9k-token prompt in 28.7 s and decoded at
    // 2.2 tok/s; 1024 placed 32, 27.4 s and 7.1 tok/s.
    // dt:plan.layout.dense
    else if (plan.regime == Regime::NotMoe && !req.is_pinned("ubatch") && placement.fitted &&
             !placement.shared_memory_placement && layer_slots(placement.n_gpu_layers, model).host_blocks() > 0) {
        const PlannerPolicy pol = PlannerPolicy::defaults();
        const plan_rules::RequestMix mix = plan_rules::request_mix(model.knobs, pol, 0);
        const uint32_t floor_w = std::max(pol.ubatch_min, (uint32_t) cfg.graph_width_floor());
        const double wide_s = plan_rules::dense_split_seconds(placement, hw, model, mix);
        std::vector<std::pair<const Placement *, double>> asked = {{&placement, wide_s}}; // widest first
        double least_s = wide_s;
        for (uint32_t w = placement.compute_width / 2; wide_s > 0.0 && w >= floor_w; w /= 2) {
            const Placement & at = fitted_at(facts, cfg, model, w, "auto-probe-dense");
            if (!at.fitted) break;
            asked.emplace_back(&at, plan_rules::dense_split_seconds(at, hw, model, mix));
            least_s = std::min(least_s, asked.back().second);
        }
        const Placement * best = &placement;
        double best_s = wide_s;
        for (const auto & [at, seconds] : asked)
            if (!challenger_wins(SideCost{seconds}, SideCost{least_s}, (double) pol.min_backend_win)) {
                best = at;
                best_s = seconds;
                break;
            }
        if (best != &placement) {
            RunConfig narrow = cfg;
            narrow.n_ubatch = (int) best->compute_width;
            plan = plan_run(narrow, hw, model, *best, req);
            const auto layers = [&](const Placement & at) {
                const LayerSlots slots = layer_slots(at.n_gpu_layers, model);
                return std::to_string(slots.n_layer - slots.host_blocks());
            };
            const std::string w = std::to_string(best->compute_width);
            char priced[160];
            std::snprintf(priced, sizeof priced,
                          "a request of %.0f prompt tokens and %.0f decoded is priced at %.0f s against %.0f",
                          mix.prompt, mix.gen, best_s, wide_s);
            plan_rules::restate(plan, "ubatch", w, Source::Derived,
                                w + " tokens per pass: more of the model fits on the device than with a wider one.",
                                "the devices hold a part of this model: " + layers(*best) + " of " +
                                    std::to_string(model.n_layer) + " layers at this width and " + layers(placement) +
                                    " at " + std::to_string(placement.compute_width) +
                                    ", whose buffers take their room; " + priced + " (" + mix.words() + "). " +
                                    flag_spelling("ubatch") + " sets it by hand");
        }
    }
    // Every layer on a device of its own and the experts still on the host, behind a device cache: a
    // narrower graph may leave room for the whole model on the device, which serves every expert from
    // device memory and computes a prompt without gathering experts into a cache, so it wins prefill
    // and decode alike. Only a placement can say whether it fits, so the fitter is asked, and the
    // narrower graph is kept only where it places everything there. Where it does not fit whole at any
    // width, the wide graph stands (that trade is not priced).
    //
    // The widths asked: halves of the probed width, widest first, down to the floor, and the first at
    // which the fitter places the whole model is taken. The device's share of its memory (a policy
    // fraction, device_share_width) was the one width asked before, and says nothing of what the model
    // leaves free: where it equalled the probed width, a fit one halving away was never asked. Measured on 24 GB
    // cards with a 35B MoE model at a 16384 context: Q4_K_M fit whole at 8192 tokens (decode 137-139 ->
    // 155-156 tok/s, a 9714-token prefill 4789 -> 5594 tok/s); UD-Q4_K_XL, one layer's experts larger
    // with its MTP block, left one layer behind the cache at 8192, which was also its share, and fit
    // whole at 4096 (decode 133.6 -> 147.3 tok/s, a 4.6k prefill 5277 -> 6190). The search stops where
    // a halving moves no layer's experts onto the device: a model that does not come closer to
    // fitting will not fit narrower, and each width is one fitter call (kept with the facts).
    // dt:plan.layout.whole
    else if (!req.is_pinned("ubatch") && placement.fitted && !placement.shared_memory_placement &&
             placement.n_gpu_layers != 0 && !placement.host_expert_layers.empty() &&
             (plan.config.n_ubatch == 0 || (uint32_t) plan.config.n_ubatch >= placement.compute_width)) {
        const uint32_t floor_w = std::max(PlannerPolicy::defaults().ubatch_min, (uint32_t) cfg.graph_width_floor());
        uint32_t width = placement.compute_width / 2;
        size_t left = placement.host_expert_layers.size();
        const Placement * whole = nullptr;
        for (; width > 0 && width >= floor_w; width /= 2) {
            const Placement & at = fitted_at(facts, cfg, model, width, "auto-probe-whole");
            if (!at.fitted || at.n_gpu_layers == 0) break;
            if (at.host_expert_layers.empty()) {
                whole = &at;
                break;
            }
            if (at.host_expert_layers.size() >= left) break; // no closer: narrower will not fit either
            left = at.host_expert_layers.size();
        }
        if (whole) {
            RunConfig narrow = cfg;
            narrow.n_ubatch = (int) width;
            plan = plan_run(narrow, hw, model, *whole, req);
            const std::string w = std::to_string(width);
            plan_rules::restate(plan, "ubatch", w, Source::Measured,
                                w + " tokens per pass: at this width the whole model fits on the device.",
                                "a wider graph left the experts on the host behind a device cache; at " + w +
                                    " tokens the capacity fitter places every layer and every expert on the devices, "
                                    "which serves every expert from device memory and computes a prompt without "
                                    "gathering experts into a cache. " +
                                    flag_spelling("ubatch") + " sets it by hand");
        }
    }
    // A draft the rules armed (choose_spec) opens beside a target the fitter placed without it: its
    // block, its context and the rows of the target's hidden states it reads were in no figure the
    // placement and the host's ledger were made from. Placed again with the draft armed, as a draft
    // typed for the run is placed, the fitter gives it room on every device and the rules charge it
    // wherever the memory is (a card's cache, a model held whole, memory the host shares). On a rented
    // 16 GB card a cache sized without the head's whole block left no room for a long prompt's matmul.
    // The draft and its trial stay the first plan's: the second only places them. A draft the fitter
    // cannot place beside the target is not armed.
    // dt:plan.layout.draft
    if (!cfg.spec.enabled() && plan.config.spec.enabled() && placement.fitted) {
        RunConfig armed = cfg;
        armed.spec = plan.config.spec;
        armed.n_ubatch = plan.config.n_ubatch;
        const uint32_t at_width = plan.config.n_ubatch > 0 ? (uint32_t) plan.config.n_ubatch : placement.compute_width;
        const Placement & with = fitted_at(facts, armed, model, at_width, "auto-probe-draft");
        std::vector<Decision> spec_decisions;
        for (const Decision & d : plan.decisions)
            if (d.knob == "spec" || d.knob == "draft" || d.knob == "drafter-on-devices") spec_decisions.push_back(d);
        if (with.fitted) {
            Plan q = plan_run(armed, hw, model, with, req);
            q.config.spec = plan.config.spec;
            q.config.trial = plan.config.trial;
            for (const Decision & d : spec_decisions) {
                bool have = false;
                for (Decision & x : q.decisions)
                    if (x.knob == d.knob) {
                        x = d;
                        have = true;
                    }
                if (!have) q.decisions.push_back(d);
            }
            plan = std::move(q);
        } else {
            plan.config.spec = cfg.spec;
            plan.config.trial.spec_side = -1;
            for (Decision & d : plan.decisions)
                if (d.knob == "spec") {
                    d.value = "none";
                    d.source = Source::Derived;
                    d.brief = "No draft: the capacity fitter cannot place one beside the model here.";
                    d.reason = "placed again with the draft armed, the capacity fitter found no placement for "
                               "the model and the draft together";
                }
        }
    }
    return plan;
}

// What gives way to the expert cache. The context checkpoints and the context's KV are held for the
// whole run beside the cache, and where the person set neither, an amount that leaves the cache under
// one token cycle (an eviction per read, no hits) has bought insurance and history with every decoded
// token's speed. Measured on a 12 GB phone: a 26B MoE model at the server's 16384 context kept no
// expert cache and no NPU prefill, and decoded at 0.5 s a token. So, in this order, while the cache is
// under its floor: the checkpoints halve, down to one (the end of the last prompt, where a follow-up
// most often diverges), then the context halves, the fitter placing again at each length, down to
// PlannerPolicy::ctx_min_auto. The first plan whose cache clears the floor is the run's; where none
// does, the plan stays as it was, since giving them up bought nothing. A value the person set is
// theirs and never moves (the plan still names the lever).
// The context step places the model again at each length, which reads the machine as it is now. The
// context is never shortened under RunConfig::ctx_for_clients, what the server offers the clients it
// serves (a coding agent's first request alone can be 10k tokens): on a server that is the context it
// was given, so there the step stops at the checkpoints too, and only a longer context nobody set
// gives way.
Plan give_way(
    const AutoPlan & facts, const RunConfig & cfg, const PlanRequest & req, const ModelProfile & model, Plan plan) {
    const uint64_t cycle = plan.token_cycle_bytes;
    // dt:plan.give-way
    if (plan.streaming_declined || !plan.config.moe.enabled || cycle == 0 || plan.cache_budget_bytes >= cycle)
        return plan;
    const auto clears = [&](const Plan & q) { return !q.streaming_declined && q.cache_budget_bytes >= cycle; };
    const auto mib = [](uint64_t b) { return std::to_string(b >> 20); };
    RunConfig base = cfg;
    const int kept = cfg.ctx_checkpoints;
    // dt:plan.give-way.checkpoints
    if (!req.is_pinned("ctx-checkpoints") && cfg.chatml && kept > 1) {
        for (int n = kept / 2; n >= 1; n /= 2) {
            base.ctx_checkpoints = n;
            Plan q = plan_layout(facts, base, req, model);
            if (!clears(q)) continue;
            plan_rules::restate(
                q, "ctx-checkpoints", std::to_string(n), Source::Derived,
                std::to_string(n) + " context checkpoints, not " + std::to_string(kept) +
                    ": the cache needed the room.",
                "no count was set, and " + std::to_string(kept) +
                    " checkpoints left the expert cache under one token cycle (" + mib(cycle) +
                    " MiB), which returns no hits; with " + std::to_string(n) + " the cache is " +
                    mib(q.cache_budget_bytes) +
                    " MiB. A follow-up that diverges before the oldest one kept is prefilled from there. " +
                    flag_spelling("ctx-checkpoints") + " sets it by hand");
            return q;
        }
        base.ctx_checkpoints = 1;
    }
    const uint32_t floor =
        std::max<uint32_t>(PlannerPolicy::defaults().ctx_min_auto, (uint32_t) RunConfig::ctx_for_clients);
    const int given = cfg.n_ctx;
    // dt:plan.give-way.ctx
    if (req.is_pinned("ctx-size") || given / 2 < (int) floor) return plan;
    for (uint32_t n_ctx = (uint32_t) given / 2; n_ctx >= floor; n_ctx /= 2) {
        RunConfig shorter = base;
        shorter.n_ctx = (int) n_ctx;
        AutoPlan at = facts;
        at.placement =
            probe_placement(cfg.model_path.c_str(), model, facts.hw, n_ctx, (uint32_t) shorter.graph_width(),
                            cfg.cache_type_k, cfg.cache_type_v, facts.backends, &cfg.spec, facts.fit_host_only);
        detail::log_memory_snapshot("auto-probe-context");
        if (!at.placement.fitted && facts.placement.fitted) break;
        Plan q = plan_layout(at, shorter, req, model);
        if (!clears(q)) continue;
        const std::string n = std::to_string(n_ctx);
        plan_rules::restate(q, "ctx-size", n, Source::Derived,
                            n + " tokens of context: at " + std::to_string(given) + " no expert cache fit.",
                            "no context was set, and at " + std::to_string(given) +
                                " tokens its memory left the expert cache under one token cycle (" + mib(cycle) +
                                " MiB), which returns no hits; at " + n + " tokens the cache is " +
                                mib(q.cache_budget_bytes) + " MiB. A longer conversation does not fit. " +
                                flag_spelling("ctx-size") + " sets it by hand, and a context set is never shortened");
        if (shorter.ctx_checkpoints != kept)
            plan_rules::restate(
                q, "ctx-checkpoints", std::to_string(shorter.ctx_checkpoints), Source::Derived,
                "1 context checkpoint, not " + std::to_string(kept) + ": the cache needed the room.",
                "no count was set, and fewer checkpoints alone did not leave the expert cache a token cycle, so "
                "they went down to one before the context was shortened. " +
                    flag_spelling("ctx-checkpoints") + " sets it by hand");
        return q;
    }
    return plan;
}

Plan plan_on_facts(const AutoPlan & facts, const RunConfig & cfg, const PlanRequest & req, const ModelProfile & model) {
    // A draft model named without spec=drafter is the one the front-end paired with this model
    // (ModelProfile::drafter): a side of the draft decision, not a draft the run makes. The plan names
    // it again only where it arms it, so the configuration it starts from carries none.
    // dt:plan.facts.drafter
    // An MTP head's file named without spec=mtp is paired the same way (ModelProfile::mtp_head_file).
    // dt:plan.facts.head-file
    const bool paired_drafter = !cfg.spec.drafter_file.empty() && !cfg.spec.is_drafter();
    const bool paired_head = !cfg.spec.mtp_head.empty() && !cfg.spec.is_mtp();
    if (paired_drafter || paired_head) {
        RunConfig unpaired = cfg;
        if (paired_drafter) unpaired.spec.drafter_file.clear();
        if (paired_head) unpaired.spec.mtp_head.clear();
        Plan p = give_way(facts, unpaired, req, model, plan_layout(facts, unpaired, req, model));
        one_trial_a_load(p.config);
        return p;
    }
    // Planned more than once (a narrower graph or a draft placed again, a context given way), with sides
    // carried from one plan into the next: what the load gets times one.
    Plan p = give_way(facts, cfg, req, model, plan_layout(facts, cfg, req, model));
    one_trial_a_load(p.config);
    return p;
}

// The stages of one probe_and_plan, as a caller watching it sees them: each says what it took as the
// next starts, so a plan's time before a load can be told apart, and a measurement a person stopped
// stops asking the machine between two of them.
struct PlanStages {
    const RunConfig & cfg;
    const AutoPlanOptions & opt;
    AutoPlan & r;
    int step = 0;
    std::chrono::steady_clock::time_point t_step = std::chrono::steady_clock::now();

    void took() {
        const auto now = std::chrono::steady_clock::now();
        if (step > 0 && step <= k_plan_step_count)
            log_printf(LogLevel::Info, "plan: the %s stage took %.1f s", k_plan_steps[step - 1],
                       std::chrono::duration<double>(now - t_step).count());
        t_step = now;
    }
    // dt:plan.facts.stop
    // A measurement a person stopped stops asking the machine. Asked between two stages rather than
    // inside one: the stage that was running has ended, and nothing is left half-read. The plan it
    // returns declined and says why, which is the shape a caller already handles for a machine that
    // cannot be read. The caller must not continue an auto-load with a cancelled measurement.
    bool stopped() {
        if (!opt.stop || !opt.stop->load(std::memory_order_relaxed)) return false;
        // A refusal is still a plan: the config it carries stays runnable, unchanged from the request,
        // and the reason stops a caller concluding the engine is broken. A stopped measurement decided
        // nothing, so every knob keeps the value it was given.
        r.plan = Plan{};
        r.plan.config = cfg;
        r.plan.streaming_declined = true;
        r.plan.decline_reason = "the measurement was stopped";
        return true;
    }
    bool starting() {
        took();
        if (opt.on_step && step < k_plan_step_count) opt.on_step(k_plan_steps[step], step, k_plan_step_count);
        ++step;
        return !stopped();
    }
};

void settle_memory() {
    // Every figure below is read once memory has stopped coming back (io/memory_settle.h): a plan made
    // while a process that just ended, or a driver freeing a device's buffers, is still returning
    // memory sizes the run to the part that has arrived.
    const SettledReading avail = settle_available(
        [] { return pio::mem_available_bytes(); },
        [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }, pio::mem_total_bytes());
    if (avail.settled > avail.first)
        log_printf(LogLevel::Info, "plan: available memory rose from %llu to %llu MiB in %.1f s before the probes%s",
                   (unsigned long long) (avail.first >> 20), (unsigned long long) (avail.settled >> 20),
                   avail.waited_ms / 1000.0, avail.capped ? ", and was still rising" : "");
}

// The files the run pairs with the model, by their sizes: what placing each costs.
void probe_paired_files(const RunConfig & cfg, ModelProfile & model) {
    // A draft file (the head's, or a drafter) is a file like the model: its size is what placing it costs.
    if (cfg.spec.has_draft_file()) {
        std::error_code ec;
        const auto draft_size = std::filesystem::file_size(cfg.spec.draft_file(), ec);
        if (!ec) model.draft_file_bytes = (uint64_t) draft_size;
    }
    // A draft model the run names, drafting or paired: what its header says it costs beside the model,
    // its blocks and the model's layers whose input it reads (draft_device_bytes).
    if (!cfg.spec.drafter_file.empty()) {
        const GgufHeaderFacts h = probe_gguf_header(cfg.spec.drafter_file.c_str());
        std::error_code ec;
        const auto size = std::filesystem::file_size(cfg.spec.drafter_file, ec);
        if (h.ok && h.reads_target) {
            model.drafter.path = cfg.spec.drafter_file;
            model.drafter.bytes = ec ? 0 : (uint64_t) size;
            model.drafter.n_block = (uint32_t) std::max(0, h.n_block);
            model.drafter.target_layers = (uint32_t) std::max(0, h.n_target_layers);
        }
    }
    // An MTP head's file paired with the model: its size is what placing it costs, should the plan arm it.
    if (!cfg.spec.mtp_head.empty() && !cfg.spec.is_mtp()) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(cfg.spec.mtp_head, ec);
        if (!ec) model.mtp_head_file = {cfg.spec.mtp_head, (uint64_t) size};
    }
    // The projector the same: held whole for the run, so its size is what it costs where it goes.
    if (!cfg.mmproj.empty()) {
        std::error_code ec;
        const auto proj_size = std::filesystem::file_size(cfg.mmproj, ec);
        if (!ec) model.projector_bytes = (uint64_t) proj_size;
    }
    if (cfg.lora.enabled()) {
        std::error_code ec;
        const auto lora_size = std::filesystem::file_size(cfg.lora.file, ec);
        if (!ec) model.adapter_bytes = (uint64_t) lora_size;
    }
}

// The machine and the model, stage by stage: devices, the model, compute, storage and memory. False
// where a person stopped the measurement between two of them.
bool probe_facts(PlanStages & st, const RunConfig & cfg, const AutoPlanOptions & opt) {
    AutoPlan & r = st.r;
    const char * path = cfg.model_path.c_str();
    if (!st.starting()) return false; // devices
    register_backends();
    // The probes load the model too; asked for, their DEBUG lines are wanted as much as the run's.
    detail::set_llama_log_debug(cfg.llama_debug_log);
    r.hw = probe_hardware(path);
    detail::log_memory_snapshot("auto-hardware");
    // Every device beyond the host is asked in a process of its own first. A device is only as sound
    // as its driver, and a driver that ends the process it is used from would otherwise end this plan
    // - seen on a phone whose graphics driver lacks a function a backend calls without checking. What
    // comes back is that device's facts, or the reason it has none; the probes below then leave it
    // alone either way. Where a second process cannot be started the runner is empty and they run
    // here.
    // dt:plan.facts.isolated
    if (opt.isolated_probe_args)
        probe_devices_isolated(r.hw, self_process_runner(opt.isolated_probe_args, opt.isolated_probe_seconds));
    if (!st.starting()) return false; // model
    r.model = probe_model(path, probe_engine_layers(path));
    probe_paired_files(cfg, r.model);
    // The model's own routing, from an earlier run the front-end kept: what its cache will hit.
    // dt:plan.facts.routing
    if (opt.routing)
        attach_routing(r.model, *opt.routing,
                       cfg.n_expert_used > 0 ? (uint32_t) cfg.n_expert_used : r.model.n_expert_used,
                       cfg.moe.cache_freq_half_life, draft_verify_widths(cfg));
    // What an earlier load measured about the lossless knobs, when it was this machine and engine.
    if (opt.knobs)
        // dt:plan.facts.knobs
        if (const MeasuredKnobs * k = find_measured_knobs(*opt.knobs, hardware_fingerprint(r.hw), version()))
            r.model.knobs = *k;
    probe_device_memory(r.hw);
    probe_device_support(r.hw, r.model);
    detail::log_memory_snapshot("auto-device-support");
    llama_backend_init();
    if (!st.starting()) return false; // compute
    probe_bandwidth(r.hw, r.model);
    detail::log_memory_snapshot("auto-bandwidth");
    // Only route-ahead reads this fact, and route-ahead arms only when the caller sets it, so a plan
    // without it does not pay the timing or the working set.
    // dt:plan.facts.gate
    if (cfg.moe.route_ahead > 0) probe_gate_gemv(r.hw, r.model);
    probe_device_costs(r.hw, r.model);
    detail::log_memory_snapshot("auto-device-costs");
    if (!st.starting()) return false; // storage
    // Where the expert reads land, which on a split model is not the file the caller named.
    // dt:plan.facts.storage
    if (opt.probe_io) {
        const std::string file = r.model.expert_file.empty() ? cfg.model_path : r.model.expert_file;
        StorageFacts known;
        // dt:plan.facts.storage.known
        if (opt.known_storage && opt.known_storage(file, known))
            r.hw.storage = known;
        else
            probe_storage(r.hw, file.c_str(), r.model.expert_slice_bytes, r.model.expert_file_spans);
    }
    detail::log_memory_snapshot("auto-storage");
    // What the run must at least hold: the dense set and the cache FLOOR the engine will enforce,
    // which is the larger of one token cycle and the generic guard - not one token cycle alone.
    if (!st.starting()) return false; // memory
    const uint64_t guard = (uint64_t) MoeStreamConfig::cache_min_mb << 20;
    probe_headroom(r.hw, opt.probe_mem, r.model.dense_bytes + (std::max)(r.model.token_cycle_bytes, guard));
    detail::log_memory_snapshot("auto-headroom");
    return true;
}

// Where the fitter puts the model on the backends the plan will choose, then the rules over all of it.
void place_and_plan(PlanStages & st, const RunConfig & cfg, const PlanRequest & req) {
    AutoPlan & r = st.r;
    const char * path = cfg.model_path.c_str();
    if (!st.starting()) return; // placement
    // The fitter places on the backends the plan will choose, one per card, or on the caller's list:
    // left empty there, it would place on llama.cpp's default list and the split would name devices
    // the caller left out.
    // dt:plan.facts.backends
    const BackendChoice backends = req.is_pinned("device-list") || req.is_pinned("devices")
                                       ? BackendChoice{}
                                       : choose_backends(r.hw, (double) PlannerPolicy::defaults().min_backend_win);
    // Devices named in "Writing the answer" are a list as much as the list's own row is.
    const bool listed = req.is_pinned("device-list") ||
                        (req.is_pinned("devices") && cfg.device_use == DeviceUse::All && !cfg.device_list.empty());
    const std::vector<std::string> & fitter_devices = listed ? cfg.device_list : backends.keep;
    r.fit_host_only = req.is_pinned("devices") && cfg.device_use == DeviceUse::CpuOnly;
    r.placement = probe_placement(path, r.model, r.hw, (uint32_t) cfg.n_ctx, (uint32_t) cfg.graph_width(),
                                  cfg.cache_type_k, cfg.cache_type_v, fitter_devices, &cfg.spec, r.fit_host_only);
    r.backends = fitter_devices;
    detail::log_memory_snapshot("auto-probe-end");
    if (!st.starting()) return; // rules
    r.plan = plan_on_facts(r, cfg, req, r.model);
    st.stopped(); // also discard a result cancelled while the rules or their re-fits ran
    st.took();
}

} // namespace

AutoPlan probe_and_plan(const RunConfig & cfg, const PlanRequest & req, const AutoPlanOptions & opt) {
    AutoPlan r;
    PlanStages st{cfg, opt, r};
    settle_memory();
    detail::log_memory_snapshot("auto-probe-begin");
    if (probe_facts(st, cfg, opt)) place_and_plan(st, cfg, req);
    return r;
}

Plan replan(const AutoPlan & facts, const RunConfig & cfg, const PlanRequest & req, const MeasuredKnobs & knobs) {
    ModelProfile model = facts.model;
    model.knobs = knobs;
    return plan_on_facts(facts, cfg, req, model);
}

bool probe_device_child(const char * model_path, const std::string & device, std::string & line) {
    register_backends();
    llama_backend_init();
    std::string facts;
    if (!probe_one_device(model_path, device, facts)) return false;
    line = std::string(device_facts_marker) + " " + facts;
    return true;
}

} // namespace bmoe
