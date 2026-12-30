// The measurements a session runs while it serves: knob trials, rate and cost steps, the request
// mix, and the load warnings.
#include "session_impl.h"

namespace bmoe {

// ── the knob trial (KnobTrialConfig, knob_trial.h) ──────────────────────────────────────────
// Which knobs this session measures, decided once it is open: a knob whose switch this build or
// this run cannot make is left out and said so, and the trial measures what is left.
void Session::Impl::arm_trials() {
    const KnobTrialConfig & t = cfg.trial;
    threads_now = cfg.n_threads;
    {
        // The decode's cost, timed as the rate probe times a side: the trial's windows, once the cache
        // has settled. Where a trial runs first it has already waited for the cache; a device expert
        // cache fills out of this session's counters, so the probe then waits as long as the trial
        // ever does.
        KnobTrialPolicy pol;
        pol.window_tokens = t.window_tokens;
        const bool device_cache = cfg.moe.device_cache_mb > 0;
        trials.cost_probe =
            std::make_unique<RateProbe>(!t.enabled() || device_cache, /*hits_visible*/ !device_cache, pol);
        trials.cost_io_s = 0.0;
        trials.cost_read_bytes = 0;
        trials.cost_faults = FaultCost{};
    }
    // The requests are recorded against the narrow width on every load whose plan has the width's
    // trade, a side timed or not (note_width_turn).
    if (t.width_narrow > 0) trials.result.width_narrow = t.width_narrow;
    // dt:open.trials
    if (!t.enabled()) return;
    if (!t.threads.empty()) {
        trials.threads.push_back(cfg.n_threads);
        trials.threads.insert(trials.threads.end(), t.threads.begin(), t.threads.end());
    }
    if (t.overlap) {
        if (!cfg.moe.enabled)
            log_printf(LogLevel::Warn, "knob trial: overlap is not measured without expert streaming");
        else if (!cfg.moe.overlap && !expert_ready_hook_available())
            log_printf(LogLevel::Warn, "knob trial: overlap is not measured: the CPU backend loaded here has no "
                                       "expert-ready hook");
        else
            trials.overlap = {cfg.moe.overlap ? 1 : 0, cfg.moe.overlap ? 0 : 1};
    }
    trials.rate =
        t.device_tier >= 0 || t.width_side >= 0 || t.shared_device_side >= 0 || t.spec_side >= 0 || t.staging_side >= 0;
    // A drafting load's rate counts the accepted drafts: it compares with no side timed without them
    // (record_side_rate), so it times the draft's own, or the device tier's, whose two sides keep a rate
    // for the loads that draft with a draft the plan knows (an n-gram's gain is the prompt's, not the side's).
    const bool tier_drafting = t.device_tier >= 0 && cfg.spec.uses_driver();
    if (trials.rate && cfg.spec.enabled() && t.spec_side < 0 && !tier_drafting) {
        log_printf(LogLevel::Info, "knob trial: this load drafts, so its decode rate is not timed for a side");
        trials.rate = false;
    }
    // A load that times a draft times the decode without one too, between its drafting windows: switching
    // the draft off for a window costs nothing to set up, where a load of its own without a draft served a
    // whole load of answers on the slower side to learn what one load's windows measure. On a rented 32 GB
    // card holding a 35B model whole, its head decoded 341 and 279 tok/s, and the load after, timing no
    // draft, served both prompts at 204. A draft a decision weighs only (the head or a draft model): the
    // n-gram lookup is no side.
    // dt:open.trials.draft-off
    trials.draft_off = trials.rate && t.spec_side > 0 && cfg.spec.uses_driver();
    trials.stage = stage_done;
    next_trial_stage(/*settled*/ false);
}

// The next stage after the current one, started: a knob trial, the rate probe, or done. `settled`:
// a stage before it already waited for the cache.
void Session::Impl::next_trial_stage(bool settled) {
    const int from = trials.stage == stage_done ? -1 : trials.stage;
    trials.cur.reset();
    trials.rate_probe.reset();
    if (from < stage_threads && !trials.threads.empty())
        trials.stage = stage_threads;
    else if (from < stage_overlap && !trials.overlap.empty())
        trials.stage = stage_overlap;
    else if (from < stage_draft_off && trials.draft_off)
        trials.stage = stage_draft_off;
    else if (from < stage_rate && trials.rate)
        trials.stage = stage_rate;
    else {
        trials.stage = stage_done;
        return;
    }
    if (trials.stage == stage_rate) {
        KnobTrialPolicy pol;
        pol.window_tokens = cfg.trial.window_tokens;
        // A device expert cache fills inside llama.cpp, out of this session's counters: where it is
        // armed, the probe waits as long as the trial ever waits for a cache.
        const bool device_cache = cfg.moe.device_cache_mb > 0;
        trials.rate_probe = std::make_unique<RateProbe>(!settled || device_cache, /*hits_visible*/ !device_cache, pol);
        return;
    }
    start_trial_stage(/*settle*/ !settled);
}

void Session::Impl::start_trial_stage(bool settle) {
    KnobTrialPolicy pol;
    pol.window_tokens = cfg.trial.window_tokens;
    const size_t arms = trials.stage == stage_threads   ? trials.threads.size()
                        : trials.stage == stage_overlap ? trials.overlap.size()
                                                        : 2; // stage_draft_off: drafting, then without
    trials.cur = std::make_unique<KnobTrial>((int) arms - 1, settle, pol);
}

void Session::Impl::set_decode_threads(int n) {
    if (n == threads_now) return;
    // Prefill keeps the count it had: the trial measures decode, and a prompt is a different load.
    const int n_batch = cfg.n_threads_batch > 0 ? cfg.n_threads_batch : cfg.n_threads;
    llama_set_n_threads(ctx.get(), n, n_batch);
    if (ctx_dft) llama_set_n_threads(ctx_dft.get(), n, n_batch);
    threads_now = n;
}

// False when the switch could not be made; the stage is then abandoned on its incumbent.
bool Session::Impl::apply_trial_arm(int arm) {
    if (trials.stage == stage_threads) {
        set_decode_threads(trials.threads[(size_t) arm]);
        return true;
    }
    if (trials.stage == stage_overlap) {
        const bool on = trials.overlap[(size_t) arm] != 0;
        // dt:req.trial.overlap-flip
        if (source.overlap() == on || source.set_overlap(on)) return true;
        log_printf(LogLevel::Warn, "knob trial: overlap could not be switched %s; it is not measured",
                   on ? "on" : "off");
        source.set_overlap(cfg.moe.overlap);
        next_trial_stage(/*settled*/ true);
        return false;
    }
    // The draft's windows are switched by the decode, which asks draft_paused(); the rate probe switches
    // nothing.
    return true;
}

void Session::Impl::snapshot_trial_counters() {
    if (!cfg.moe.enabled) return;
    const IExpertSource::Stats st = source.stats();
    trials.lookups_seen = (uint64_t) st.cache_lookups;
    trials.hits_seen = (uint64_t) st.cache_hits;
}

void Session::Impl::resume_trial() {
    const bool costing = trials.cost_probe && !trials.cost_probe->done();
    // dt:req.trial.resume
    if (trials.stage == stage_done && !costing) return;
    snapshot_trial_counters(); // the prompt's lookups are not the first window's
    if (trials.stage == stage_done) return;
    if (trials.stage == stage_rate) return;
    apply_trial_arm(trials.cur->arm());
}

void Session::Impl::pause_trial() {
    if (trials.stage == stage_done) {
        if (trials.cost_probe) trials.cost_probe->interrupt();
        return;
    }
    if (trials.stage == stage_rate) {
        trials.rate_probe->interrupt();
        return;
    }
    trials.cur->interrupt();
    apply_trial_arm(0);
}

// The side of a decision across loads this load runs (the device tier, the graph width, the device
// cache's CPU share, the shared-memory device or the draft head), timed; its rate goes in the result, which the
// front-end keeps, and the plan of a later load reads it against the other side's.
void Session::Impl::rate_step(double seconds, int tokens, uint64_t lookups, uint64_t hits) {
    RateProbe & r = *trials.rate_probe;
    const bool settling = r.settling();
    if (settling && tokens > 0 && seconds > 0.0) {
        trials.settle_tokens += tokens;
        trials.settle_seconds += seconds;
    }
    r.record(seconds, tokens, lookups, hits);
    const bool tier = cfg.trial.device_tier >= 0;
    char what[96];
    if (tier)
        std::snprintf(what, sizeof(what), "%s a device expert cache", cfg.trial.device_tier == 1 ? "with" : "without");
    else if (cfg.trial.spec_side >= 0)
        std::snprintf(what, sizeof(what), "%s",
                      cfg.trial.spec_side == KnobTrialConfig::spec_side_head      ? "with the model's draft head"
                      : cfg.trial.spec_side == KnobTrialConfig::spec_side_drafter ? "with the draft model"
                                                                                  : "without a draft");
    else if (cfg.trial.shared_device_side >= 0)
        std::snprintf(what, sizeof(what), "with every layer on %s",
                      cfg.trial.shared_device_side == 1 && !cfg.device_split.empty()
                          ? cfg.device_split.front().first.c_str()
                          : "the CPU");
    else if (cfg.trial.staging_side >= 0)
        std::snprintf(what, sizeof(what), "%s the experts copied into the device's host memory",
                      cfg.trial.staging_side == 1 ? "with" : "without");
    else
        std::snprintf(what, sizeof(what), "with the graph %s (%d tokens wide)",
                      cfg.trial.width_side == 1 ? "at the plan's width" : "narrowed",
                      cfg.trial.width_side == 1 ? (int) llama_n_ubatch(ctx.get()) : cfg.trial.width_narrow);
    if (settling && !r.settling()) log_printf(LogLevel::Info, "knob trial: timing the decode %s", what);
    if (!r.done()) return;
    const double tps = r.tokens_per_second();
    record_side_rate(cfg.trial, tps, trials.result, cfg.spec.enabled());
    if (mtp_drafted > 0)
        record_side_accept(cfg.trial, (double) mtp_accepted / (double) mtp_drafted, cfg.spec.draft_max, trials.result);
    log_printf(LogLevel::Info, "knob trial: %.2f tok/s %s, the median of %d windows", tps, what, r.windows());
    trials.rate_timed = true;
    next_trial_stage(/*settled*/ true);
}

// A turn of a load whose plan has the width's trade (KnobTrialConfig::width_narrow): what it asked of
// the model, for the plan that weighs the two widths, and, where the load times a side, the prefill of
// a prompt the width changes on that side. Recorded with no side timed too: a width decided on the
// decode alone, before any request was seen, is weighed again on the requests (planner.cpp,
// width_across_loads).
void Session::Impl::note_width_turn(int n_prompt, double prefill_seconds, int n_generated) {
    const KnobTrialConfig & t = cfg.trial;
    if (t.width_narrow <= 0) return;
    ++trials.width_requests;
    trials.width_gen += n_generated;
    if (n_prompt > t.width_narrow && prefill_seconds > 0.0) {
        trials.width_long_tokens += n_prompt;
        trials.width_long_seconds += prefill_seconds;
    }
    MeasuredKnobs & r = trials.result;
    r.width_narrow = t.width_narrow;
    // A load that times no side runs the width its plan decided: the one a later decision's margin
    // guards (MeasuredKnobs::width_held). A side timed is a trial, not a decision, and holds nothing.
    if (t.width_side < 0) r.width_held = (int) llama_n_ubatch(ctx.get()) <= t.width_narrow ? 0 : 1;
    r.usage_requests = trials.width_requests;
    r.usage_gen_tokens = trials.width_gen / trials.width_requests;
    r.usage_long_prompt_tokens = trials.width_long_tokens / trials.width_requests;
    if (t.width_side >= 0 && trials.width_long_seconds > 0.0)
        (t.width_side == 1 ? r.wide_prefill_tps : r.narrow_prefill_tps) =
            trials.width_long_tokens / trials.width_long_seconds;
}

// A turn, as this machine's use: what a later plan prices a trade between the prompt and the answer
// by (MeasuredKnobs::mix_*). Recorded on every load, since the trade is decided before one is made.
// The side of each decision that weighs prompts this load runs, from the configuration it opened with,
// in a trial's terms (record_prompt_rate). The device tier: a device expert cache (1); or the experts on
// the host without one (0), streamed, or placed there by the fitter beside layers on a device; a model
// held whole is neither. The draft: the model's head, a draft model, or none (0); a draft no decision
// weighs (n-gram lookup) is no side.
KnobTrialConfig Session::Impl::served_sides() const {
    KnobTrialConfig s;
    if (cfg.moe.device_cache_mb > 0)
        s.device_tier = 1;
    else if (cfg.moe.enabled || (cfg.n_gpu_layers > 0 && !cfg.buft_overrides.empty()))
        s.device_tier = 0;
    if (cfg.spec.is_mtp())
        s.spec_side = KnobTrialConfig::spec_side_head;
    else if (cfg.spec.is_drafter())
        s.spec_side = KnobTrialConfig::spec_side_drafter;
    else if (!cfg.spec.enabled())
        s.spec_side = 0;
    return s;
}

void Session::Impl::note_request_mix(const RunSummary & sum) {
    ++trials.mix_requests;
    trials.mix_gen += sum.n_generated;
    // A prompt narrower than the narrowest graph a device is handed runs on the host either way, so
    // it is no part of the trade.
    if (sum.n_prompt >= cfg.prefill.min_tokens) {
        trials.mix_wide += sum.n_prompt;
        if (sum.prefill_device_tokens == 0 && sum.prefill_seconds > 0.0) {
            trials.host_wide_tokens += sum.n_prompt;
            trials.host_wide_seconds += sum.prefill_seconds;
        }
        // Filed under the sides this load opened with (served_sides), so only a turn that ran as they
        // say: not one whose conversation turned the draft off (an image), nor one on a width trial's
        // narrowed graph, which computes every side's prompt slower.
        const bool draft_off_here = cfg.spec.enabled() && media_in_conversation;
        if (sum.prefill_seconds > 0.0 && !draft_off_here && cfg.trial.width_side != 0) {
            trials.served_wide_tokens += sum.n_prompt;
            trials.served_wide_seconds += sum.prefill_seconds;
            trials.served_wide_sq += (double) sum.n_prompt * (double) sum.n_prompt;
            // The same prompt without the draft's walk of it (RunSummary::prefill_draft_seconds): what a load
            // without a draft computes, on a load whose windows time the decode without one.
            const double target_s = sum.prefill_seconds - sum.prefill_draft_seconds;
            if (trials.draft_off && sum.prefill_draft_seconds > 0.0 && target_s > 0.0) {
                trials.undrafted_prompt_tokens += sum.n_prompt;
                trials.undrafted_prompt_seconds += target_s;
                trials.undrafted_prompt_sq += (double) sum.n_prompt * (double) sum.n_prompt;
            }
        }
    }
    MeasuredKnobs & r = trials.result;
    // The prompt rate of the sides this load runs (record_prompt_rate): what a later plan weighs a
    // request by, on every decision whose sides compute a prompt differently.
    if (trials.served_wide_seconds > 0.0)
        record_prompt_rate(served_sides(), trials.served_wide_tokens / trials.served_wide_seconds,
                           trials.served_wide_sq / trials.served_wide_tokens, r);
    r.mix_requests = trials.mix_requests;
    r.mix_gen_tokens = trials.mix_gen / trials.mix_requests;
    r.mix_wide_prompt_tokens = trials.mix_wide / trials.mix_requests;
    if (trials.host_wide_seconds > 0.0) r.host_prefill_tps = trials.host_wide_tokens / trials.host_wide_seconds;
    // A draft model's pass per verify step, where it was computed: what a later plan places it by
    // (MeasuredKnobs::drafter_pass_*). The pass is the draft's own whatever side this load times, so any
    // load that drafted with one keeps it; a load that did not draft has nothing to say.
    if (cfg.spec.is_drafter() && sum.mtp_decodes > 0 && sum.mtp_draft_s_per_token > 0.0 && sum.n_generated > 0) {
        trials.draft_pass_seconds += sum.mtp_draft_s_per_token * (double) sum.n_generated;
        trials.draft_pass_steps += (double) sum.mtp_decodes;
        record_drafter_pass(cfg.spec.drafter_on_devices, cfg.spec.draft_max,
                            trials.draft_pass_seconds / trials.draft_pass_steps, r);
    }
    // What the head's context spends rebuilding its graph in a round, and the round: what a later plan weighs
    // one graph per width by. Only from a load that rebuilds it, since with the graphs kept there is nothing
    // left to measure and the record must not say the rebuild is free.
    if (cfg.spec.is_mtp() && !cfg.spec.draft_graphs && sum.mtp_decodes > 0 && sum.mtp_graph_s_per_token > 0.0) {
        trials.head_graph_seconds += sum.mtp_graph_s_per_token * (double) sum.n_generated;
        trials.head_round_seconds += sum.gen_seconds + sum.mtp_draft_s_per_token * (double) sum.n_generated;
        trials.head_rounds += (double) sum.mtp_decodes;
        record_head_round(trials.head_graph_seconds / trials.head_rounds,
                          trials.head_round_seconds / trials.head_rounds, r);
    }
    // The side this load serves is kept at what the load decoded at, over every turn so far, in place
    // of the probe's windows. The probe times a few dozen tokens early in the first answer, which is
    // where a load happens to be then: after a knob trial on one load and from the first token on the
    // next, with the host's cache cold. Measured on two 16 GB cards with a 284B model: the fitter's
    // placement was timed at 2.27 tok/s on a load whose answers decoded at 4.1 and 6.5, against a
    // device cache timed at 3.17 on a load that decoded at 2.8 and 3.6, and the plan after kept the
    // slower side. Both sides are a whole load's rate, so they are compared like for like.
    // The probe's settling window is left out, on every side alike: what a side is judged by is what it
    // decodes once its cache is warm, not the first touches of a cache that started empty.
    trials.served_tokens += sum.n_generated;
    // A drafting load's tokens cost the draft's passes too, which the decode's wall clock leaves out
    // (RunSummary::mtp_draft_s_per_token), as the trial's windows do not: read without them, a head that
    // decoded 107 tok/s on a rented pair of 16 GB cards was kept at 153, against 83 without a draft.
    trials.served_seconds += sum.gen_seconds + sum.mtp_draft_s_per_token * (double) sum.n_generated;
    // The steps the draft-off windows ran without drafting are no part of the drafting side's rate.
    const double served_tokens = trials.served_tokens - trials.settle_tokens - trials.undrafted_tokens;
    const double served_seconds = trials.served_seconds - trials.settle_seconds - trials.undrafted_seconds;
    if (trials.rate && trials.rate_timed && served_seconds > 0.0 && served_tokens > 0.0) {
        const double tps = served_tokens / served_seconds;
        record_side_rate(cfg.trial, tps, r, cfg.spec.enabled());
        // The decode without a draft at the drafting side's rate times what the matched windows measured
        // between them, so the two sides are a whole load's rate alike; its prompt is this load's prompts
        // without the draft's walk. A side recorded so, and the plan after needs no load without a draft.
        // dt:req.trial.draft-off
        if (trials.draft_off_ratio > 0.0) {
            KnobTrialConfig off;
            off.spec_side = 0;
            record_side_rate(off, tps * trials.draft_off_ratio, r, /*drafted*/ false);
            if (trials.undrafted_prompt_seconds > 0.0)
                record_prompt_rate(off, trials.undrafted_prompt_tokens / trials.undrafted_prompt_seconds,
                                   trials.undrafted_prompt_sq / trials.undrafted_prompt_tokens, r);
        }
        if (!trials.served_rate_said) {
            trials.served_rate_said = true;
            log_printf(LogLevel::Info,
                       "knob trial: this load's side is kept at what it decoded at past the cache's settling, %.2f "
                       "tok/s over %.0f tokens so far",
                       tps, served_tokens);
        }
    }
}

void Session::Impl::trial_step(double seconds, int tokens) {
    if (trials.stage == stage_done) return;
    uint64_t lookups = 0, hits = 0;
    if (cfg.moe.enabled) {
        const uint64_t l0 = trials.lookups_seen, h0 = trials.hits_seen;
        snapshot_trial_counters();
        lookups = trials.lookups_seen - l0;
        hits = trials.hits_seen - h0;
    }
    if (trials.stage == stage_rate) {
        rate_step(seconds, tokens, lookups, hits);
        return;
    }
    KnobTrial & k = *trials.cur;
    const bool settling = k.settling();
    k.record(seconds, tokens, lookups, hits);
    if (settling && !k.settling())
        log_printf(LogLevel::Info, "knob trial: the cache has settled; measuring %s",
                   trials.stage == stage_threads   ? "the decode thread count"
                   : trials.stage == stage_overlap ? "overlap"
                                                   : "the decode without the draft, in windows that skip it");
    if (const int dead = k.last_abandoned()) {
        const std::vector<double> & w = k.window_seconds_per_token();
        const size_t n = w.size();
        const std::string what =
            trials.stage == stage_threads   ? std::to_string(trials.threads[(size_t) dead]) + " decode threads"
            : trials.stage == stage_overlap ? std::string("overlap ") + (trials.overlap[(size_t) dead] ? "on" : "off")
                                            : std::string("the decode without the draft");
        if (k.last_abandoned_cut()) {
            // Cut inside its window: the candidate's window is the last one closed, and the bar it
            // passed is the incumbent's, measured in this trial.
            log_printf(LogLevel::Info,
                       "knob trial: %s settled as no win inside its first window: %.0f ms/token, where the "
                       "window could spend %.0f a token and still stand inside the incumbent's range",
                       what.c_str(), 1e3 * w[n - 1], 1e3 * k.apart_bar());
        } else {
            const int r = k.rounds(dead);
            // Apart: every token of its window past the incumbent's whole range, so one round decided it.
            const char * why = k.last_abandoned_apart() ? ", every token past the incumbent's range" : "";
            log_printf(LogLevel::Info,
                       "knob trial: %s settled as no win after %d round%s%s: %.0f ms/token against %.0f", what.c_str(),
                       r, r == 1 ? "" : "s", why, 1e3 * w[n - 2], 1e3 * w[n - 1]);
        }
    }
    if (k.done()) {
        if (trials.stage == stage_draft_off)
            finish_draft_off_stage();
        else
            finish_trial_stage();
        return;
    }
    apply_trial_arm(k.arm());
}

// The decode without the draft against the drafting windows around it, as a speed ratio (below 1: slower
// without). Kept, not served: the load goes on drafting, since the draft is the side it times, and the plan
// after weighs the two (record_side_rate, note_request_mix). A window without the draft that ran so far past
// the drafting ones that the trial gave it up inside its first window has no round: its own seconds per token
// against the mean of the drafting windows timed before it is the ratio then.
void Session::Impl::finish_draft_off_stage() {
    KnobTrial & k = *trials.cur;
    double ratio = k.rounds(1) > 0 ? k.gain(1) : 0.0;
    if (!(ratio > 0.0)) {
        const std::vector<int> & arm = k.schedule();
        const std::vector<double> & spt = k.window_seconds_per_token();
        double on = 0.0, off = 0.0;
        int n_on = 0;
        for (size_t i = 0; i < spt.size() && i < arm.size(); ++i)
            if (arm[i] == 0) {
                on += spt[i];
                ++n_on;
            } else {
                off = spt[i];
            }
        if (n_on > 0 && off > 0.0) ratio = (on / n_on) / off;
    }
    trials.draft_off_ratio = ratio > 0.0 ? ratio : 0.0;
    if (trials.draft_off_ratio > 0.0)
        log_printf(LogLevel::Info,
                   "knob trial: the decode without the draft ran at %.2fx the drafting windows' rate%s; the load "
                   "goes on drafting",
                   trials.draft_off_ratio, k.rounds(1) > 0 ? "" : ", in the one window it ran");
    else
        log_printf(LogLevel::Info, "knob trial: the decode without the draft was not timed; the load goes on drafting");
    next_trial_stage(/*settled*/ true);
}

// A decode step once the trial is done, timed for the decode's own cost: its compute (the CSV's
// compute_ms: the wall less the flash waits and the cache's management) and the cache's hits, and the
// flash it waited on: the lanes' reads (`io_seconds`, `read_bytes`) and the major faults it took, whose
// time is inside its compute. The result carries it with the configuration it ran under, for the next
// plan (MeasuredKnobs).
void Session::Impl::cost_step(
    double compute_seconds, int tokens, double io_seconds, uint64_t read_bytes, uint64_t faults) {
    RateProbe * r = trials.cost_probe.get();
    if (!r || r->done()) return;
    // Only the steps the probe times, not the ones it waits out while the cache settles.
    if (!r->settling()) {
        trials.cost_io_s += io_seconds;
        trials.cost_read_bytes += read_bytes;
        if (pio::major_faults_counted()) trials.cost_faults.add(faults, compute_seconds);
    }
    uint64_t lookups = 0, hits = 0;
    if (cfg.moe.enabled) {
        const uint64_t l0 = trials.lookups_seen, h0 = trials.hits_seen;
        snapshot_trial_counters();
        lookups = trials.lookups_seen - l0;
        hits = trials.hits_seen - h0;
    }
    r->record(compute_seconds, tokens, lookups, hits);
    if (!r->done()) return;
    const double tps = r->tokens_per_second();
    if (!(tps > 0.0)) return;
    MeasuredKnobs & k = trials.result;
    k.decode_compute_s = 1.0 / tps;
    k.decode_threads = threads_now;
    k.decode_hit = cfg.moe.enabled ? r->hit_rate() : -1.0;
    k.decode_cache_mib = cfg.moe.enabled ? units::to_mib((double) source.cache_budget()) : 0.0;
    k.decode_gpu_layers = cfg.n_gpu_layers;
    k.decode_device_cache_mb = cfg.moe.device_cache_mb;
    // The reads' rate: the bytes over the time the lanes took to read them. Serially a token's read time is
    // the wait the lanes read in together; under overlap it is each lane's busy time summed, so over the lane
    // count it is at most the time they took, and the rate at least what they delivered: never under the
    // truth, which the plan only ever lowers a rate to (calibrate_storage).
    const int lanes = std::max(1, std::min(MoeStreamConfig::io_threads_max, cfg.moe.io_threads));
    const double read_s = source.overlap() ? trials.cost_io_s / (double) lanes : trials.cost_io_s;
    k.decode_read_mibs = cfg.moe.enabled && read_s > 0.0 && trials.cost_read_bytes > 0
                             ? (double) trials.cost_read_bytes / (1024.0 * 1024.0) / read_s
                             : 0.0;
    k.decode_io_lanes = k.decode_read_mibs > 0.0 ? lanes : 0;
    k.decode_fault_s = trials.cost_faults.seconds_per_fault();
    if (k.decode_hit >= 0.0)
        log_printf(LogLevel::Info,
                   "decode cost: %.1f ms/token of compute at %d thread(s), %.0f%% cache hits at %.0f MiB, the median "
                   "of %d windows",
                   1e3 * k.decode_compute_s, k.decode_threads, 100.0 * k.decode_hit, k.decode_cache_mib, r->windows());
    else
        log_printf(LogLevel::Info, "decode cost: %.1f ms/token of compute at %d thread(s), the median of %d windows",
                   1e3 * k.decode_compute_s, k.decode_threads, r->windows());
    if (k.decode_read_mibs > 0.0)
        log_printf(LogLevel::Info, "decode cost: flash read at %.1f MiB/s on %d lane(s), %.1f MiB over the same steps",
                   k.decode_read_mibs, k.decode_io_lanes, (double) trials.cost_read_bytes / (1024.0 * 1024.0));
    if (k.decode_fault_s > 0.0)
        log_printf(LogLevel::Info, "decode cost: %.0f us per major fault, fitted over %d steps", 1e6 * k.decode_fault_s,
                   trials.cost_faults.steps());
    else if (!pio::major_faults_counted())
        log_printf(LogLevel::Info, "decode cost: a fault's cost unmeasured, this platform counts no major faults");
}

// A stage's verdict: the winner is applied and stays, the result records it, and the next knob
// starts on the cache this one already settled.
void Session::Impl::finish_trial_stage() {
    KnobTrial & k = *trials.cur;
    const int w = k.winner();
    const int arms = trials.stage == stage_threads ? (int) trials.threads.size() : (int) trials.overlap.size();
    int best = 1;
    for (int c = 2; c < arms; ++c)
        if (k.gain(c) > k.gain(best)) best = c;
    const double gain = k.gain(w ? w : best);
    if (!apply_trial_arm(w)) return;
    char verdict[160];
    if (w)
        std::snprintf(verdict, sizeof(verdict), "decoded %.1f%% faster in the median of %d rounds",
                      100.0 * (gain - 1.0), k.rounds(w));
    else
        std::snprintf(verdict, sizeof(verdict),
                      "held: the best candidate was %+.1f%% in the median of %d rounds, "
                      "inside the %.0f%% margin",
                      100.0 * (gain - 1.0), k.rounds(best), 100.0 * KnobTrialPolicy{}.min_win);
    trials.result.rounds = k.rounds(w ? w : best);
    if (trials.stage == stage_threads) {
        trials.result.threads = trials.threads[(size_t) w];
        trials.result.threads_tried = trials.threads;
        trials.result.threads_gain = gain;
        log_printf(LogLevel::Info, "knob trial: %d decode threads (against %d): %s", trials.threads[(size_t) w],
                   trials.threads[0], verdict);
    } else {
        trials.result.overlap = trials.overlap[(size_t) w];
        trials.result.overlap_incumbent = trials.overlap[0];
        trials.result.overlap_gain = gain;
        log_printf(LogLevel::Info, "knob trial: overlap %s (against %s): %s", trials.result.overlap ? "on" : "off",
                   trials.overlap[0] ? "on" : "off", verdict);
    }
    next_trial_stage(/*settled*/ true);
}

// The two configurations that are legal and still worth a word at load, said once.
void Session::Impl::warn_about_load(const SessionConfig & cfg) {
    // Cache-aware dropping on a narrow routing.
    //
    // The threshold is a fraction of the uniform share 1/top-k, so what it removes scales with how
    // wide the routing is. At top-k 8 (where it was measured) it trims a long tail; at top-k 2 the
    // same fraction can discard the whole minority expert on every miss, which is closer to halving
    // the routing than to trimming it. The engine has no way to know whether that is acceptable for
    // a given model, so it states the fact rather than clamping the flag — a silent adjustment
    // would be worse than a loud caveat.
    if (cfg.moe.enabled && cfg.moe.drop_cold_frac > 0.0f) {
        const int k = n_expert_used;
        if (k > 0 && k <= MoeStreamConfig::drop_low_topk_warn)
            log_printf(LogLevel::Warn,
                       "WARNING drop-cold-experts=%.2f with top-k %d — the threshold is %.1f%% of the "
                       "routing here, against 12.5%% at the top-k 8 this was measured on. Expect it to discard "
                       "much more, and check output quality on your own task.",
                       (double) cfg.moe.drop_cold_frac, k, 100.0 * cfg.moe.drop_cold_frac / k);
    }

    // A cache budget below one token's worst-case cycle.
    //
    // The number is computable from the model's shape alone, so this costs nothing and is available
    // at the only moment it can still be acted on. It is a warning, not a rejection: the budget is
    // legal, the run is byte-correct, and cache_min_mb already rejects the band it was drawn for.
    // What this catches is the case that number cannot see — a budget comfortably above the fixed
    // floor and still under THIS model's cycle, which --n-expert-used widens without touching the
    // budget. Below the cycle LRU keeps no entry to the next token, so it pays management and RAM
    // for a cache that cannot hit; decayed-frequency eviction (the default) keeps what recent tokens
    // shared and still hits, but well under what one more cycle of budget would give. The engine
    // states the fact; what to do about it is docs/cache-sizing.md's business.
    if (info.cache_mb > 0 && info.cache_cycle_mb > 0 && info.cache_mb < info.cache_cycle_mb) {
        if (cfg.moe.cache_freq_half_life > 0)
            log_printf(LogLevel::Warn,
                       "WARNING expert cache %d MiB is below this model's worst-case token cycle of %d MiB "
                       "at top-k %d — a token's experts cannot all stay, so expect a low hit rate.",
                       info.cache_mb, info.cache_cycle_mb, info.n_expert_used);
        else
            log_printf(LogLevel::Warn,
                       "WARNING expert cache %d MiB is below this model's worst-case token cycle of %d MiB "
                       "at top-k %d — no entry can survive to the next token, so expect a hit rate near zero.",
                       info.cache_mb, info.cache_cycle_mb, info.n_expert_used);
    }
}

} // namespace bmoe
