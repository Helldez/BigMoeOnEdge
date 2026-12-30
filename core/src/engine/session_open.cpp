// Session::open: the load's steps in order, the placement checked against the host (the answer
// check), and the cache fitted to what is free.
#include "session_impl.h"

namespace bmoe {

// The model's answers on the devices its layers were opened on, against the side that would serve it
// instead (KnobTrialConfig::answer_device; the comparison is device_answer.h's). Run on the context as
// created, before anything is armed on it: nothing is recorded, traced or timed yet, so the sequence
// leaves no mark on what the session measures.
//
// The reference is the configuration this load reopens with where the device does not keep the model
// (SessionConfig::fallback, else the same one on the cores: open()), opened as that configuration
// serves. A model it holds is loaded whole on the cores, as before. A model it streams is opened as the
// stream, because the cores reading a model larger than the memory through its mapping fault its
// experts in a page at a time: on a 16 GB laptop the reference's 100 tokens of a 21 GB model took
// 15 s that way against 4.5 s through the streamer's own reads. It computes the same bytes either way
// (the streamer's rebinding is what the byte-identity gates prove), so the verdict is the same.
detail::DeviceAnswer Session::Impl::compare_device_answer(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    // On the cores either way: a fallback that keeps dense layers on the device would compute the
    // reference's attention there too, so a device bug in those ops would agree with itself, and its
    // buffers would take memory the placement holds.
    const SessionConfig host = detail::on_cores(cfg.fallback ? *cfg.fallback : cfg);
    // The types the context was created with, after any fallback (create_contexts).
    const KvCacheType type_k = this->cfg.cache_type_k, type_v = this->cfg.cache_type_v;
    std::string load_error;
    detail::AnswerReference ref;
    // dt:open.answer.reference
    if (host.moe.enabled) {
        auto child = std::make_shared<std::unique_ptr<Session>>();
        ref.open = [&host, &load_error, child, type_k, type_v](int n_ctx, int width) -> llama_context * {
            if (*child) {
                llama_context * c = (*child)->impl_->ctx.get();
                if (c && (int) llama_n_ctx(c) >= n_ctx && (int) llama_n_ubatch(c) >= width) return c;
                child->reset();
            }
            const SessionConfig rc = detail::answer_reference_config(host, n_ctx, width, type_k, type_v);
            *child = Session::open_placed(rc, load_error, nullptr, nullptr, nullptr, nullptr);
            return *child ? (*child)->impl_->ctx.get() : nullptr;
        };
        ref.close = [child] { child->reset(); };
        ref.open_widest_first = true;
    } else {
        // The reference runs the same adapter, or the two sides would differ by it.
        auto ref_lora = std::make_shared<llama_adapter_lora *>(nullptr);
        ref = detail::held_answer_reference(
            [this, &host, &load_error, ref_lora]() -> llama_model * {
                Opening ho{host, load_error, nullptr, nullptr, nullptr};
                llama_model * m = nullptr;
                if (!load_model(ho, &m)) return nullptr;
                if (detail::load_lora_adapter(m, host.lora, *ref_lora, load_error)) return m;
                llama_model_free(m);
                return nullptr;
            },
            [&host, ref_lora](llama_context * c) { detail::apply_lora_adapter(c, *ref_lora, host.lora.scale); },
            detail::to_ggml_type(type_k), detail::to_ggml_type(type_v), host.n_threads,
            host.n_threads_batch > 0 ? host.n_threads_batch : host.n_threads);
    }
    const auto t0 = clock_t_::now();
    const bool timed = cfg.trial.answer_prompt_per_token >= 0.0f;
    const detail::DeviceAnswer a = detail::check_device_answer(ctx.get(), ref, cfg.trial.test_answer_differs, timed);
    const double check_s = clock::seconds_since(t0);
    const char * dev = cfg.trial.answer_device.c_str();
    if (a.verdict == detail::DeviceAnswer::Verdict::Unchecked) {
        log_printf(LogLevel::Warn,
                   "device answer: %s's answers for this model were not compared with the CPU's (%s%s%s); the "
                   "model is reopened on the CPU",
                   dev, a.unchecked.c_str(), load_error.empty() ? "" : ": ", load_error.c_str());
        return a;
    }
    const bool ok = a.verdict == detail::DeviceAnswer::Verdict::Confirmed;
    log_printf(ok ? LogLevel::Info : LogLevel::Warn,
               "device answer: %s against the CPU on %d tokens in %d graphs from 1 to %d wide, %d rows compared, "
               "top token agrees %.0f%%, logit NMSE %.2e, KL mean %.4f max %.4f, device %.2f s, CPU reference "
               "%.2f s, %.2f s in all - %s",
               dev, a.tokens, a.pieces, a.wide, a.agreement.rows, a.agreement.agree() * 100.0, a.agreement.nmse(),
               a.agreement.kld, a.agreement.kld_max, a.device_s, a.host_s, check_s,
               ok ? "confirmed" : "it does not compute this model: the model is reopened on the CPU");
    if (ok && timed) {
        const detail::AnswerWeighing w = weigh_device_answer(a);
        if (w.side == detail::AnswerSide::Unweighed)
            log_printf(LogLevel::Warn, "device answer: the two sides could not be timed on this model; %s keeps it",
                       dev);
        else {
            const SideRates on = detail::answer_device_rates(a), off = detail::answer_host_rates(a);
            log_printf(
                LogLevel::Info,
                "device answer: this model one token at a time takes %.1f ms on %s and %.1f ms on the CPU "
                "(%.1f against %.1f tok/s), a %d-token prompt graph %.0f ms against %.0f (%.1f against %.1f "
                "tok/s, the widest of %d widths climbed); with %.1f prompt tokens a decoded token a request takes "
                "%.2fx the CPU's time on %s - %s",
                a.device_token_s * 1e3, dev, a.host_token_s * 1e3, on.decode_tps, off.decode_tps, a.prompt_width,
                a.device_prompt_s * 1e3, a.host_prompt_s * 1e3, on.prompt_tps, off.prompt_tps, a.prompt_steps,
                (double) cfg.trial.answer_prompt_per_token, w.device_request_s / w.cores_request_s, dev,
                w.side == detail::AnswerSide::Cores ? "the CPU is faster by the margin: the model is reopened on it"
                                                    : "the device keeps the model");
        }
    }
    return a;
}

// The check's timing, weighed as this load was asked to weigh it (KnobTrialConfig::answer_prompt_per_token)
// by the margin every decision between two measured sides here uses (KnobTrialPolicy::min_win).
detail::AnswerWeighing Session::Impl::weigh_device_answer(const detail::DeviceAnswer & a) const {
    if (cfg.trial.answer_prompt_per_token < 0.0f) return {};
    return detail::weigh_answer_sides(a, (double) cfg.trial.answer_prompt_per_token, KnobTrialPolicy{}.min_win);
}

namespace {
// The two sides as the check timed them, kept where a plan reads a side's rates: both at once, from
// one load, so the plan after this one decides on the model's own measurement, by the rule this load
// decided by (weigh_sides), and does not undo its choice on a different instrument.
void keep_answer_rates(const detail::DeviceAnswer & a, MeasuredKnobs & rec) {
    const SideRates on = detail::answer_device_rates(a), off = detail::answer_host_rates(a);
    if (on.decode_tps > 0.0) rec.shared_device_tps = on.decode_tps;
    if (off.decode_tps > 0.0) rec.no_shared_device_tps = off.decode_tps;
    if (on.prompt_tps > 0.0) rec.shared_device_prompt_tps = on.prompt_tps;
    if (off.prompt_tps > 0.0) rec.no_shared_device_prompt_tps = off.prompt_tps;
}

// The memory the device named `name` reports free, in MiB, as the hardware probe reads it
// (ggml_backend_dev_props::memory_free), so a plan compares the two figures in the same terms. 0 where
// no device has that name.
uint64_t device_free_mib(const std::string & name) {
    ggml_backend_dev_t dev = ggml_backend_dev_by_name(name.c_str());
    if (!dev) return 0;
    ggml_backend_dev_props props{};
    ggml_backend_dev_get_props(dev, &props);
    return (uint64_t) props.memory_free >> 20;
}

} // namespace

std::unique_ptr<Session> Session::open(const SessionConfig & cfg,
                                       std::string & error,
                                       IRouteTraceSink * route_trace,
                                       IComputeTraceSink * compute_trace,
                                       IIoTraceSink * io_trace) {
    using Verdict = detail::DeviceAnswer::Verdict;
    const std::string & device = cfg.trial.answer_device;
    const auto t0 = clock_t_::now();
    AnswerCheck check;
    // Every placement attempt borrows the outer call's stop flag, even an explicit fallback that
    // was constructed before the caller supplied it. The lambda owns no stop state beyond open().
    const auto place = [&](const SessionConfig & attempt, AnswerCheck * answer) {
        return detail::open_attempt(cfg, attempt, error, [&](const SessionConfig & c) {
            return open_placed(c, error, route_trace, compute_trace, io_trace, answer);
        });
    };
    std::unique_ptr<Session> self = place(cfg, &check);
    // dt:open.entry.stopped
    if (opening_stopped(cfg, error)) return nullptr;
    // dt:open.entry
    if (!check.ran) {
        // A plan that moved the model onto a device gives the configuration its other part
        // (RunConfig::fallback), whether or not the load compares answers there: a device the plan
        // already confirmed can still refuse the allocation (a driver's own ceiling, memory another
        // program holds).
        // dt:open.unopened
        if (self || !cfg.fallback || cfg.device_split.empty()) return self;
        const std::string placed_on = device.empty() ? cfg.device_split.front().first : device;
        // The model could not be opened on the device at all, most likely for memory: the plan's other
        // part serves, and the device has lost this model here (a second try at a load that does not
        // fit is a second failure on a machine already short of room) until it reports more room than
        // it has now (MeasuredKnobs::shared_device_unviable_free_mib).
        const uint64_t free_mib = device_free_mib(placed_on);
        log_printf(LogLevel::Warn,
                   "the model could not be opened on %s (%s, %llu MiB free there); the plan's other configuration "
                   "is opened instead",
                   placed_on.c_str(), error.c_str(), (unsigned long long) free_mib);
        const double first_s = clock::seconds_since(t0);
        const std::string first_error = error;
        self = place(*cfg.fallback, nullptr);
        // dt:open.unopened.stopped
        if (opening_stopped(cfg, error)) return nullptr;
        if (!self) {
            error = "the model could not be opened on " + placed_on + " (" + first_error +
                    "), nor as the plan's other configuration: " + error;
            return nullptr;
        }
        self->impl_->trials.result.shared_device_unviable = MeasuredKnobs::unviable_max;
        self->impl_->trials.result.shared_device_unviable_free_mib = free_mib;
        self->impl_->load_seconds += first_s;
        return self;
    }
    // dt:open.verdict
    if (check.result.verdict == Verdict::Confirmed && !check.cores_faster) {
        if (self) {
            self->impl_->trials.result.set_device_answer(device, 1);
            keep_answer_rates(check.result, self->impl_->trials.result);
        }
        return self;
    }
    // Not confirmed, and the placement is already freed (open_placed returned nothing): the session
    // serves from the cores. A sequence that differed is a verdict, and is kept. A check that could
    // not run is not one, and nothing is kept, but the model does not stay on the device either: a
    // device whose answers for this model were never compared with the cores' is exactly what the
    // check exists to keep from serving, and "could not compare" has not compared them. The next load
    // asks again.
    const double first_s = clock::seconds_since(t0);
    // The plan's own other part where it has one (SessionConfig::fallback), else this same
    // configuration on the cores.
    // dt:open.reopen
    self = place(cfg.fallback ? *cfg.fallback : detail::on_cores(cfg), nullptr);
    // dt:open.reopen.stopped
    if (opening_stopped(cfg, error)) return nullptr;
    if (!self) {
        error = "the model was not kept on " + device +
                (check.cores_faster                         ? ", which the CPU decodes it faster than"
                 : check.result.verdict == Verdict::Differs ? ", whose answers for it differed from the CPU's"
                                                            : ", whose answers for it could not be compared with the "
                                                              "CPU's") +
                ", and it could not be opened on the CPU either: " + error;
        return nullptr;
    }
    if (check.result.verdict == Verdict::Differs) self->impl_->trials.result.set_device_answer(device, -1);
    // A device expert cache whose sequence could not be decoded at all is not a comparison that failed
    // for a moment (memory another program held): the cache cannot serve this model here, every load
    // would ask again and reopen. That side is kept as lost (MeasuredKnobs::unviable_max), and only a
    // rate measured since clears it.
    // A reference that failed is the cores' failure, and says nothing against the device's cache.
    if (check.result.verdict == Verdict::Unchecked && !check.result.reference_failed && cfg.moe.device_cache_mb > 0 &&
        (cfg.trial.device_tier == 1 || cfg.trial.spec_side > 0))
        self->impl_->trials.result.device_cache_unviable = MeasuredKnobs::unviable_max;
    // The device computes the model and the cores are faster: its answers are confirmed all the same,
    // and both rates are kept, so the next plan opens the cores without opening the device first.
    if (check.cores_faster) {
        self->impl_->trials.result.set_device_answer(device, 1);
        keep_answer_rates(check.result, self->impl_->trials.result);
    }
    self->impl_->load_seconds += first_s; // the load the caller waited for is both
    return self;
}

// One opening of `cfg` as it stands. Where it asks for the device's answers to be compared
// (KnobTrialConfig::answer_device) and `check` is given, the comparison runs once the context exists,
// and an answer that is not confirmed ends this opening with nothing: the caller opens the cores.
std::unique_ptr<Session> Session::open_placed(const SessionConfig & cfg,
                                              std::string & error,
                                              IRouteTraceSink * route_trace,
                                              IComputeTraceSink * compute_trace,
                                              IIoTraceSink * io_trace,
                                              AnswerCheck * check) {
    // dt:open.placed.admit
    if (opening_stopped(cfg, error)) return nullptr;
    // Create the session first so its Impl destructor owns backend teardown from this point
    // on: any failure below returns nullptr, destroying `self`, which frees the backend once.
    std::unique_ptr<Session> self(new Session());
    Impl & im = *self->impl_;
    im.cfg = cfg;

    // Before anything reaches llama.cpp: a session opened without the planner (a gate, an embedder)
    // still gets llama.cpp's DEBUG lines dropped and a cancel not reported as a decode failure.
    detail::install_llama_log();
    detail::set_llama_log_debug(cfg.llama_debug_log);
    // llama_backend_init/free is process-global and reference counted; init here, free in ~Impl.
    llama_backend_init();
    im.backend_inited = true;

    const auto t_load0 = clock_t_::now();
    Impl::Opening o{cfg, error, route_trace, compute_trace, io_trace};

    // The order is load-bearing; each step's comment says what it needs from the ones before.
    // dt:open.steps
    if (o.stopped() || !im.load_model(o)) return nullptr;
    detail::log_memory_snapshot("model-loaded");
    if (o.stopped() || !im.read_model(o)) return nullptr;
    if (o.stopped() || !im.build_hook(o)) return nullptr;
    if (o.stopped() || !im.create_contexts(o)) return nullptr;
    if (o.stopped()) return nullptr;
    // With a device expert cache the answers are compared once it is armed (below), so what is checked
    // is the device computing the experts from it, not the context before it.
    const bool check_after_cache = cfg.moe.device_cache_mb > 0;
    const auto run_answer_check = [&]() -> bool {
        check->ran = true;
        check->result = im.compare_device_answer(o);
        if (o.stopped()) return false;
        if (check->result.verdict != detail::DeviceAnswer::Verdict::Confirmed) {
            error = "the device's answers for this model were not confirmed";
            return false;
        }
        if (im.weigh_device_answer(check->result).side == detail::AnswerSide::Cores) {
            check->cores_faster = true;
            error = "the cores serve this model's requests faster than the device";
            return false;
        }
        detail::log_memory_snapshot("device-answer-checked");
        return true;
    };
    // dt:open.answer-check
    if (check && !cfg.trial.answer_device.empty() && !check_after_cache && !run_answer_check()) return nullptr;
    im.build_sampler(cfg);
    im.install_abort_callback();
    // dt:open.steps.spec
    if (o.stopped() || !im.init_speculation(o)) return nullptr;
    // dt:open.stream
    if (cfg.moe.enabled && (o.stopped() || !im.bind_streaming(o))) return nullptr;
    // dt:open.unstreamed-record
    if (records_unstreamed(cfg) && (o.stopped() || !im.arm_unstreamed_record(o))) return nullptr;
    // dt:open.host-buffer
    if (!cfg.moe.expert_host_buffer.empty() && (o.stopped() || !im.stage_experts_in_host_buffer(o))) return nullptr;
    // dt:open.steps.device-cache
    if (cfg.moe.device_cache_mb > 0 && (o.stopped() || !im.arm_device_cache(o))) return nullptr;
    // The cache starts filled with what this model decoded most often, from its own routing record
    // (MoeStreamConfig::device_cache_warm): the experts a short session would otherwise upload on their
    // first touch. Nothing is evicted, so the slots past the record's experts stay free. What it cost
    // goes in the record (MeasuredKnobs::warm_experts, warm_s), for the next plan to price it at.
    // dt:open.cache-warm
    if (cfg.moe.device_cache_mb > 0 && cfg.moe.device_cache_warm && cfg.moe.device_cache_warm_experts &&
        !cfg.moe.device_cache_warm_experts->empty()) {
        const auto t0 = clock_t_::now();
        const std::vector<uint32_t> & hot = *cfg.moe.device_cache_warm_experts;
        const size_t n = llama_moe_cache_warm(im.ctx.get(), hot.data(), hot.size());
        const double s = clock::seconds_since(t0);
        if (n > 0) {
            im.trials.result.warm_experts = (int) n;
            im.trials.result.warm_s = s;
        }
        log_printf(LogLevel::Info,
                   "device expert cache: %zu of the %zu experts this model decoded most often filled at load, %.2f s",
                   n, hot.size(), s);
    }
    // dt:open.answer-check-cache
    if (check && !cfg.trial.answer_device.empty() && check_after_cache) {
        if (o.stopped() || !run_answer_check()) return nullptr;
        // Here no context is made again after the check: its sequence leaves the KV and the recurrent
        // state as it decoded them. The data is cleared too, not only the cells: a recurrent state left
        // in its buffer changed the first request's text.
        llama_memory_clear(llama_get_memory(im.ctx.get()), /*data=*/true);
    }
    // dt:open.steps.prefill
    if (im.prefill && (o.stopped() || !im.open_prefill_device(o))) return nullptr;
    // dt:open.steps.prefill-check
    if (im.prefill && cfg.prefill.verify && (o.stopped() || !im.confirm_prefill_device(o))) return nullptr;
    // dt:open.steps.ready
    if (o.stopped()) return nullptr;
    im.arm_decode_traces(o);
    im.arm_trials();
    // What came of the prefill device asked for, for the record of this model (MeasuredKnobs::prefill):
    // kept; refused where its check on this model refused it; or not kept, without a verdict on the
    // device, where it would not open (an allocation another program's memory can fail for a moment):
    // that counts as one more load that did not keep it, not as a refusal.
    // dt:open.prefill-record
    if (!cfg.prefill.device.empty())
        im.trials.result.set_prefill_word({cfg.prefill.device, im.prefill ? 1 : im.prefill_check_refused ? -1 : 0, 0});
    im.describe_run(o);
    im.warn_about_load(cfg);

    im.fit_cache_to_free(cfg.moe);

    im.load_seconds = clock::seconds_since(t_load0);
    detail::log_memory_snapshot("session-ready");
    return self;
}

// The cache must fit in what is free once the session is open (CacheBrake::fitted): the first prompt
// fills it before any decoded token exists for the brake to read. This holds whether or not the
// kernel may drop the cache's entries: dropping them under pressure is the kernel's last resort, and
// how a system behaves on the way there (a stall, a reclaim storm, a killed system process) is not
// something the engine can count on (#817, #830).
void Session::Impl::fit_cache_to_free(const MoeStreamConfig & moe) {
    // dt:open.cache-fit
    if (!moe.enabled || !moe.cache_brake || source.cache_budget() == 0) return;
    const size_t budget = source.cache_budget();
    const size_t next = CacheBrake::fitted(budget, source.cache_resident(), pio::mem_available_bytes(),
                                           PlannerPolicy{}.margin_min_bytes, source.cache_floor());
    if (next >= budget) return;
    source.set_cache_budget(next);
    log_printf(LogLevel::Info,
               "cache fit: %zu MiB of the cache would not fit in what is free now; cache %zu -> %zu MiB",
               (budget - next) >> 20, budget >> 20, next >> 20);
}

} // namespace bmoe
