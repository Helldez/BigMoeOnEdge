// How the server plans and loads a model (App's load half): the plan made first on a quiet machine
// in auto mode, the settings it leaves, the config the load opens, and the other side a plan in two
// parts falls back to.
#include "app.h"

#include "model_files.h"
#include "param_keys.h"

#include "bmoe/measured_knobs.h"
#include "bmoe/params.h"
#include "bmoe/version.h"

#include <algorithm>
#include <filesystem>
#include <limits>

namespace bmoe::server {

// Only inputs available without re-running the expensive placement, compute and storage probes.
// File stamps cover split models and every paired file, not just the path written in settings.
struct PlanApplyStamp {
    bool model_resident = false;
    std::vector<std::string> pinned;
    std::map<std::string, std::vector<FileStamp>> files;
};

namespace {

std::map<std::string, std::string> planning_values(const RunConfig & cfg) {
    std::map<std::string, std::string> out;
    for (const ParamDesc & d : params())
        out[d.key] = d.get(cfg);
    return out;
}

std::map<std::string, std::vector<FileStamp>> planning_files(const RunConfig & cfg) {
    std::map<std::string, std::vector<FileStamp>> out;
    for (const std::string * f :
         {&cfg.model_path, &cfg.mmproj, &cfg.lora.file, &cfg.spec.drafter_file, &cfg.spec.mtp_head}) {
        // dt:srv.load.apply-files
        if (f->empty()) continue;
        ShardName shard;
        if (parse_shard_name(std::filesystem::u8path(*f).filename().u8string(), shard))
            out[*f] = model_set_stamp(*f);
        else
            out[*f] = {file_stamp(*f)};
    }
    return out;
}

bool free_changed(uint64_t before, uint64_t now, uint64_t total) {
    // Available memory fluctuates with ordinary bookkeeping. Use the same scale as the
    // settling probe (64 MiB / 0.5%), capped to the smaller allowance for plan reuse.
    constexpr uint64_t noise_max = 64ull << 20;
    constexpr uint64_t noise_divisor = 200;
    // dt:srv.load.apply-budget
    return before == 0 || now == 0 || total == 0 ||
           (before > now ? before - now : now - before) > std::min(noise_max, total / noise_divisor);
}

bool lock_budget_changed(uint64_t before, uint64_t now) {
    // A zero grant and an unbounded grant are not fluctuating counters. Positive finite
    // wired-memory budgets can move a little, too, but compare noise to that budget, not
    // the whole machine's RAM: a small grant must not lose most of itself under the tolerance.
    if (before == now) return false;
    const uint64_t unbounded = std::numeric_limits<uint64_t>::max();
    return before == unbounded || now == unbounded || free_changed(before, now, std::min(before, now));
}

} // namespace

HardwareProfile App::plan_hardware() {
    if (plan_hardware_fn) return plan_hardware_fn();
    // No backend is opened and no model or storage rate is measured here (probe_hardware).
    return host.on_engine([] {
        HardwareProfile hw = probe_hardware(nullptr);
        // The regular server plan uses the non-allocating estimate for compressible memory.
        probe_headroom(hw, /*allow_active*/ false, 0);
        return hw;
    });
}

std::string App::why_remeasure(const PlanOutcome & p) {
    // dt:srv.load.apply-valid
    if (!p.apply_stamp || !p.basis) return "the plan has no live measurement to reuse";
    const PlanApplyStamp & old = *p.apply_stamp;
    const HardwareProfile & measured = p.basis->facts.hw;
    if (old.model_resident) return "the plan was measured with a model loaded";
    if (host.loaded_or_loading()) return "a model has been loaded since the measurement";
    RunConfig cfg = store.planning_config();
    pair_files(cfg, /*weigh*/ true);
    if (planning_values(p.basis->cfg) != planning_values(cfg) || old.pinned != store.operator_keys())
        return "the settings changed since the measurement";
    const auto files = planning_files(cfg);
    if (old.files != files) return "the model or a companion file changed since the measurement";
    for (const auto & [path, stamps] : files) {
        (void) path;
        for (const FileStamp & f : stamps)
            if (f.size == 0 || f.mtime == 0) return "a model or companion file could not be checked";
    }
    const HardwareProfile now = plan_hardware();
    if (measured.devices.size() != now.devices.size() || hardware_fingerprint(measured) != hardware_fingerprint(now))
        return "the hardware changed since the measurement";
    const uint64_t measured_holdable = measured.holdable_bytes ? measured.holdable_bytes : measured.residency_budget;
    const uint64_t now_holdable = now.holdable_bytes ? now.holdable_bytes : now.residency_budget;
    if (free_changed(measured.residency_budget, now.residency_budget, now.memory_total) ||
        free_changed(measured_holdable, now_holdable, now.memory_total) ||
        measured.holdable_from != now.holdable_from || measured.anon_overflow != now.anon_overflow ||
        measured.reclaim_exempt_max != now.reclaim_exempt_max ||
        lock_budget_changed(measured.lockable_bytes, now.lockable_bytes) ||
        measured.lockable_bytes_known != now.lockable_bytes_known ||
        lock_budget_changed(measured.lock_in_place_bytes, now.lock_in_place_bytes) ||
        measured.lock_in_place_bytes_known != now.lock_in_place_bytes_known)
        return "the available host memory changed since the measurement";
    // The CPU's memory is already checked above. The fingerprint also checks device order and
    // capacity, so each remaining entry is compared with the same registered device.
    for (size_t i = 0; i < now.devices.size(); ++i) {
        const ComputeDevice & before = measured.devices[i];
        const ComputeDevice & dev = now.devices[i];
        if (before.name != dev.name || before.backend != dev.backend || before.physical_id != dev.physical_id ||
            before.is_cpu != dev.is_cpu || before.memory_total != dev.memory_total)
            return "the hardware changed since the measurement";
        // The backend's cheap memory property does not report a device's firmware-reserved
        // carve-out separately. Where a plan relies on that private budget it must re-measure it.
        if (before.private_memory_total > 0)
            return "the private device memory could not be checked without measuring again";
        if (!dev.is_cpu && free_changed(before.memory_free, dev.memory_free, dev.memory_total))
            return "the available memory of " + dev.name + " changed since the measurement";
    }
    return {};
}

PlanOutcome App::plan_to_change() {
    const std::string model = store.config().model_path;
    std::lock_guard<std::mutex> lk(plan_m);
    const bool runs_load = load_plan.ok && (last_plan.seq == 0 || last_plan.seq == load_plan.seq);
    const PlanOutcome & p = runs_load ? load_plan : last_plan;
    if (p.ok && p.basis && p.body.value("model", "") == model) return p;
    if (last_plan.ok && last_plan.basis && last_plan.body.value("model", "") == model) return last_plan;
    return {};
}

App::Planning::~Planning() {
    // dt:srv.plan.scope
    if (job) host.end_planning(job);
}

PlanOutcome App::measure_plan(const EngineHost::LoadJob & job, const std::string & reason) {
    RunConfig cfg = store.planning_config();
    // The files the load pairs (settle, below) are priced by the plan, so they are paired here first: a
    // plan made without the projector would size the cache into its bytes.
    pair_files(cfg, /*weigh*/ true);
    auto stamp = std::make_shared<PlanApplyStamp>();
    stamp->model_resident = host.loaded_or_loading();
    stamp->pinned = store.operator_keys();
    stamp->files = planning_files(cfg);
    RoutingTrace kept;
    const bool have = routing.load(cfg.model_path, kept);
    // The knob verdicts kept for this model; a plan here always lets the first answer measure
    // what they do not cover, since the verdict has a place to be kept.
    std::vector<MeasuredKnobs> knobs;
    const bool have_knobs = routing.load_knobs(cfg.model_path, knobs);
    // The probes compute: on the engine's thread, as everything that computes (engine_thread.h).
    PlanOutcome p = plan_fn ? plan_fn(cfg) : host.on_engine([&] {
        return make_plan(
            cfg, stamp->pinned, opt.isolated_probes,
            [this, &reason](const std::string & step, const std::string & label, int index, int count) {
                const std::string text =
                    reason.empty() || index != 0 ? label : "Measuring again: " + reason + ". " + label;
                bus.publish("plan_progress", json{{"step", step}, {"label", text}, {"index", index}, {"count", count}});
            },
            have ? &kept : nullptr, have_knobs ? &knobs : nullptr, /*measure_knobs*/ true, job.get(), opt.data_dir);
    });
    bus.publish("plan_progress", json{{"step", "done"}});
    p.seq = ++plan_seq;
    // The basis already holds the settings and memory actually priced after memory settling.
    if (p.basis) p.apply_stamp = std::move(stamp);
    return p;
}

std::string App::load_current() {
    std::lock_guard<std::mutex> load(load_m);
    return load_current_locked();
}

std::string App::load_applied_plan(const PlanOutcome & given, std::string & replan_reason) {
    std::lock_guard<std::mutex> load(load_m);
    return load_current_locked(auto_plan() ? &given : nullptr, &replan_reason);
}

std::string App::model_for_request() {
    // dt:srv.request.model
    if (host.model_coming()) return "";
    if (!opt.autoload) return "no model is loaded: load one from the Models page";
    if (store.config().model_path.empty()) return "no model is selected: choose one from the Models page";
    std::lock_guard<std::mutex> load(load_m);
    if (host.model_coming()) return "";
    return load_current_locked();
}

std::string App::load_current_locked(const PlanOutcome * given, std::string * replan_reason) {
    if (store.config().model_path.empty()) return "no model selected";
    // What the run being replaced measured last, before its session goes.
    runs.measured(host.model_path(), host.last_turn(), RunLog::Keep::at_end);
    // Hold through the handoff: no standalone measurement may reset the admitted load's flag.
    // Cancellation/unload never takes this mutex, so it can signal the active job immediately.
    std::unique_lock<std::mutex> measuring(measure_m);
    Planning planning{host, nullptr};
    // Unlike Load again for an old run, Apply promises the plan still fits the machine it measured.
    // Check under the same locks as the load, and let the regular Auto path re-measure if not.
    // dt:srv.load.apply
    if (given && replan_reason) {
        // An empty host needs no unload. Admit this Apply before the potentially slow check,
        // and retain the same job if it turns into a measurement. Stop must not let a late
        // successful check start a fresh load.
        if (!host.loaded_or_loading()) {
            planning.job = host.begin_planning(store.config().model_path);
            if (!planning.job) return "a model is already loading or being measured";
        }
        *replan_reason = given->body.value("model", "") != store.config().model_path
                             ? "the selected model changed since the measurement"
                             : why_remeasure(*given);
        if (planning.job && planning.job->load()) return k_load_stopped;
        if (!replan_reason->empty()) {
            log_printf(LogLevel::Info, "plan: measuring again on Apply: %s", replan_reason->c_str());
            given = nullptr;
        }
    }
    // The plan as made is what the load opens: no load is opened to try a side first. Where the
    // plan names a side of a decision across loads (the side it priced best, which this load
    // times as it serves), the other side is what opens if that one does not (fallback_for).
    PlanOutcome named, other;
    // dt:srv.load.given
    if (given) {
        // The plan as it was made, measured nothing again: the plan layer and the plan that made it in one
        // step, as an auto load's are. In auto mode it is the plan the loaded model runs with.
        PlanOutcome p = *given;
        if (p.ok && p.names_side()) {
            other = plan_other_side(p);
            if (other.ok) named = p;
        }
        const auto accept = [&] {
            std::lock_guard<std::mutex> lk(plan_m);
            if (p.ok) {
                p.seq = ++plan_seq;
                store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
                // A plan read back from the runs' file has no basis (plan_record): the machine facts of
                // the plan it replaces are kept, so the model list goes on pricing from this machine.
                if (!p.basis) {
                    if (last_plan.basis)
                        machine_basis = last_plan.basis;
                    else if (load_plan.basis)
                        machine_basis = load_plan.basis;
                }
                load_plan = auto_plan() ? p : PlanOutcome{};
                if (auto_plan()) last_plan = p;
                applied_plan = std::move(p);
            } else {
                store.clear_plan();
                load_plan = PlanOutcome{};
                applied_plan = PlanOutcome{};
            }
        };
        if (planning.job) {
            if (!host.accept_plan(planning.job, accept)) return k_load_stopped;
        } else {
            accept();
        }
        publish_config();
        // dt:srv.load.auto
    } else if (auto_plan()) {
        if (!planning.job) {
            host.unload();
            planning.job = host.begin_planning(store.config().model_path);
        }
        // dt:srv.load.plan-admitted
        if (!planning.job) return "a model is already loading or being measured";
        PlanOutcome p = measure_plan(planning.job, replan_reason ? *replan_reason : std::string{});
        // dt:srv.load.plan-stopped
        if (planning.job->load()) return k_load_stopped;
        // Rule evaluation can re-fit a placement: do it outside the acceptance lock, so a
        // cancel does not wait for that work. Only its result is committed under the lock.
        // dt:srv.load.other-side
        if (p.ok && p.names_side()) {
            other = plan_other_side(p);
            if (other.ok) named = p;
        }
        const bool accepted = host.accept_plan(planning.job, [&] {
            // The plan layer and the plan that made it change in one step, so a load never reads
            // one without the other (carry_plan_lists).
            std::lock_guard<std::mutex> lk(plan_m);
            // dt:srv.load.plan-ok
            if (p.ok) {
                store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
                load_plan = p;
                applied_plan = p;
                last_plan = std::move(p);
            } else {
                // No plan for this load: an earlier one, possibly another model's, must not
                // open under its name (#718).
                store.clear_plan();
                load_plan = PlanOutcome{};
                applied_plan = PlanOutcome{};
            }
        });
        // dt:srv.load.plan-current
        if (!accepted) return k_load_stopped;
        publish_config();
    } else {
        // A load on the settings as they are runs no plan: an earlier auto load's must not be
        // answered as the one this session runs with. A plan layer the person applied stays
        // under their settings only for the model it was made for (SettingsStore::apply_plan).
        std::lock_guard<std::mutex> lk(plan_m);
        load_plan = PlanOutcome{};
    }
    const RunConfig requested = store.config();
    RunConfig effective = effective_config(requested);
    // A plan in two parts (RunConfig::fallback): the settings hold the part the load opens, and the
    // other is rebuilt from the plan's own values, as that part would be applied, and goes with it
    // to the session, which reopens as it where the device does not keep the model.
    {
        std::lock_guard<std::mutex> lk(plan_m);
        carry_plan_lists(effective, applied_plan, LoadPart::opened);
        // dt:srv.load.fallback
        if (load_plan.ok && load_plan.has_fallback && !effective.trial.answer_device.empty()) {
            RunConfig f = effective_config(store.config_with_plan(load_plan.fallback_values));
            carry_plan_lists(f, load_plan, LoadPart::fallback_half);
            effective.fallback = std::make_shared<const RunConfig>(std::move(f));
        }
    }
    // A cancel after the result was accepted must still prevent record writes and the load.
    // load() checks the same job atomically at admission, closing the check/start gap.
    // dt:srv.load.record-current
    const auto records = [&] {
        mark_prefill_unconfirmed(effective);
        log_run_start(requested);
    };
    if (planning.job) {
        if (!host.accept_plan(planning.job, records)) return k_load_stopped;
    } else {
        records();
    }
    // dt:srv.load.with-other
    if (!other.ok) return host.load(effective, requested, std::nullopt, planning.job);
    return host.load(effective, requested, fallback_for(named, other), planning.job);
}

void App::mark_prefill_unconfirmed(const RunConfig & c) {
    // dt:srv.load.prefill-unconfirmed
    if (c.prefill.device.empty()) return;
    MeasuredKnobs here;
    {
        std::lock_guard<std::mutex> lk(plan_m);
        if (!load_plan.ok || load_plan.body.value("model", "") != c.model_path) return;
        here.hardware = load_plan.hardware;
    }
    here.engine = version();
    std::vector<MeasuredKnobs> kept;
    if (routing.load_knobs(c.model_path, kept))
        if (const MeasuredKnobs * k = find_measured_knobs(kept, here.hardware, here.engine)) here = *k;
    routing.keep_knobs(c.model_path, here.armed_unconfirmed(c.prefill.device));
}

EngineHost::OpenFallback App::fallback_for(const PlanOutcome & named, const PlanOutcome & other) {
    EngineHost::OpenFallback fb;
    fb.requested = store.config_with_plan(other.values);
    fb.effective = effective_config(fb.requested);
    carry_plan_lists(fb.effective, other, LoadPart::other_side);
    fb.taken = [this, other, named](const std::string & error) {
        log_printf(LogLevel::Warn, "the plan's side could not be opened (%s); its other side was loaded instead",
                   error.c_str());
        const std::string model = named.body.value("model", "");
        // dt:srv.loader.taken
        if (named.names_side() && !model.empty() && !named.hardware.empty()) {
            std::vector<MeasuredKnobs> kept;
            MeasuredKnobs rec;
            if (routing.load_knobs(model, kept))
                if (const MeasuredKnobs * k = find_measured_knobs(kept, named.hardware, version())) rec = *k;
            record_side_unviable(named.basis->facts.plan.config.trial, rec);
            rec.hardware = named.hardware;
            rec.engine = version();
            routing.keep_knobs(model, rec);
        }
        PlanOutcome p = other;
        p.seq = ++plan_seq;
        {
            std::lock_guard<std::mutex> lk(plan_m);
            store.apply_plan(p.values, p.decisions, p.body.value("model", ""));
            load_plan = p;
            applied_plan = p;
            last_plan = std::move(p);
        }
        publish_config();
    };
    return fb;
}

void App::carry_plan_lists(RunConfig & to, const PlanOutcome & made, LoadPart part) {
    const RunConfig * plan = made.ok && made.basis ? &made.basis->facts.plan.config : nullptr;
    if (plan && part == LoadPart::fallback_half) plan = plan->fallback.get();
    // dt:srv.load.warm-lists
    if (plan && to.model_path == plan->model_path && to.moe.device_cache_warm)
        to.moe.device_cache_warm_experts = plan->moe.device_cache_warm_experts;
    // A warm that would read nothing (the session's own condition, open.cache-warm), said once a load and
    // only for the config it opens: the other parts are built with it and may never open.
    // dt:srv.load.warm-unlisted
    if (part == LoadPart::opened && to.moe.device_cache_mb > 0 && to.moe.device_cache_warm &&
        (!to.moe.device_cache_warm_experts || to.moe.device_cache_warm_experts->empty()))
        log_printf(LogLevel::Warn, "device-cache-warm is on, but no plan of this model lists the experts to "
                                   "warm with: the device cache starts cold");
}

void App::pair_files(RunConfig & cfg, bool weigh) {
    // dt:srv.load.projector
    cfg.mmproj = lib.companion_used(CompanionKind::Projector, cfg.model_path, cfg.mmproj);
    // dt:srv.load.lora
    cfg.lora.file = lib.companion_used(CompanionKind::Adapter, cfg.model_path, cfg.lora.file);
    SpecConfig & s = cfg.spec;
    const bool open = weigh && !s.enabled();
    const auto file = [&](CompanionKind kind, const std::string & named, bool drafts) -> std::string {
        // dt:srv.load.draft-file
        if (!drafts && !open) return "";
        const std::string used = lib.companion_used(kind, cfg.model_path, named);
        // dt:srv.load.draft-file-kept
        return used.empty() && drafts ? named : used;
    };
    s.drafter_file = file(CompanionKind::Drafter, s.drafter_file, s.is_drafter());
    s.mtp_head = file(CompanionKind::DraftHead, s.mtp_head, s.is_mtp());
}

void App::drop_moot_trial(RunConfig & cfg) {
    // dt:srv.load.moot-trial
    if (validate(cfg).ok) return;
    RunConfig untimed = cfg;
    untimed.trial = store.planning_config().trial;
    if (validate(untimed).ok) cfg = std::move(untimed);
}

void App::settle(RunConfig & cfg) {
    settle_prompt_device(cfg);
    pair_files(cfg, /*weigh*/ false);
    drop_moot_trial(cfg);
}

RunConfig App::effective_config(const RunConfig & requested) {
    RunConfig effective = requested;
    const std::vector<std::string> ops = store.operator_keys();
    const bool pinned = std::find(ops.begin(), ops.end(), param_key::moe_stream) != ops.end();
    // A readable file with no routed experts this engine streams runs as plain mmap, unless the
    // operator pinned streaming on, in which case the engine refuses the load with its reason.
    const ModelLibrary::ModelFacts facts = lib.probe(requested.model_path);
    // dt:srv.load.streamable
    if (effective.moe.enabled && !pinned && !facts.arch.empty() && !facts.streamable) effective.moe.enabled = false;
    if (!effective.moe.enabled) disable_streaming_only(effective);
    settle(effective);
    return effective;
}

} // namespace bmoe::server
