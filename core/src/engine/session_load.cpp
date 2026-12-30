// Loading the model: the load itself, what the file says, the router hook and the warm-up capture.
#include "session_impl.h"

namespace bmoe {

// Load with the layout the streamer requires: file-backed mmap, no repack (a repacked
// q4_K buffer would break the rebind), and every expert the streamer serves in host memory.
//
// Layers on devices are the first stage's decision (llama.cpp's capacity fitter, via the
// planner), carried in as n_gpu_layers plus the override patterns it wrote. With nothing
// planned this is the historical behaviour, everything on the host.
//
// Every pattern is routed to the CPU buffer type. That is what the fitter itself does for the
// experts it leaves on the host, and it is the one placement the streamer can serve: it rebinds
// `data` onto bytes it read itself, and only a host address can be rebound.
//
// Routing them to a DEVICE's host buffer type instead - the obvious way to let an accelerator
// compute a streamed expert - does not work, and the two reasons are both in this submodule.
// `llama-model-loader.cpp` ("avoid using a host buffer when using mmap") replaces any host
// buffer type with the CPU's whenever the model is mmap'd, which this engine always is; and
// `ggml-cuda.cu`'s `supports_buft` accepts the CUDA host buffer only on an `integrated` device,
// so on a discrete one the op falls back to the CPU regardless. See docs/hardware-planning.md
// for what a working version would have to do instead - wrap our own reservation with
// `ggml_backend_dev_buffer_from_host_ptr`, which CUDA does not implement and Metal does.
//
// With `reference`, the model is handed to the caller rather than kept, and nothing of the session
// is touched: the host-only twin a device's answers are compared with (compare_device_answer), loaded
// by the same rules as the model it stands beside.
bool Session::Impl::load_model(Opening & o, llama_model ** reference) {
    const SessionConfig & cfg = o.cfg;
    // dt:open.load.admit
    if (o.stopped()) return false;
    llama_model_params mparams = llama_model_default_params();
    // A device we are not using should not be in the room. Left registered, the scheduler hands it
    // every node it can execute - the weightless ones especially - purely because it is there, and
    // each one is a boundary the graph crosses twice. Handing llama.cpp an empty device list is the
    // only way to say "not this run" that the scheduler cannot talk itself out of.
    //
    // Empty, not the CPU: the list names the devices llama.cpp offloads to, and the context adds its
    // own CPU backend after them whatever the list holds. A CPU named here becomes a second CPU
    // backend that the scheduler places the graph on, and a "first device" whose host buffer type
    // the context would take for the CPU's intermediate state. Empty is what a build without a GPU
    // backend gets from llama.cpp's own selection.
    //
    // Unless told otherwise that is decided by what was placed: a layer on a device means the
    // devices are wanted, none means they are not. So a build that carries a GPU backend runs a
    // host-only plan exactly as a build without it does, instead of slower and rounded differently.
    // dt:open.load.cpu-only
    const bool cpu_only =
        cfg.device_use == DeviceUse::CpuOnly || (cfg.device_use == DeviceUse::Auto && cfg.n_gpu_layers == 0);
    ggml_backend_dev_t no_devices[1] = {nullptr};
    if (cpu_only) mparams.devices = no_devices;
    mparams.load_mode = LLAMA_LOAD_MODE_MMAP;
    mparams.use_extra_bufts = false;
    mparams.n_gpu_layers = cfg.n_gpu_layers;
    // llama.cpp reads the rows of arch-marked tensors on demand, and its default turns that on by
    // itself for anything over 4 GiB. The tensors it marks - the per-layer embedding tables of
    // gemma4 and qwen4exp - are exactly the ones `--row-stream` gathers rows from, so the two
    // mechanisms would be paging the same bytes by two different routes, each unaware of the
    // other's residency. Whichever is doing it, only one may: ours when it is asked for, theirs
    // otherwise. Inheriting the default silently is the one option that is never right.
    // A table the plan leaves mapped (dense_mapped) is priced as rows faulted in as the graph asks,
    // and llama.cpp's lazy mode would prefetch the whole of it at load into pages the plan did not
    // charge: off for that case too.
    // dt:open.load.lazy
    mparams.lazy_mode =
        cfg.moe.row_stream || !cfg.moe.dense_mapped.empty() ? LLAMA_LAZY_MODE_OFF : LLAMA_LAZY_MODE_AUTO;
    std::vector<llama_model_tensor_buft_override> buft_overrides;
    // dt:open.load.overrides
    if (!cfg.buft_overrides.empty()) {
        buft_overrides.reserve(cfg.buft_overrides.size() + 1);
        for (const std::string & pat : cfg.buft_overrides)
            buft_overrides.push_back({pat.c_str(), ggml_backend_cpu_buffer_type()});
        buft_overrides.push_back({nullptr, nullptr}); // terminator
        mparams.tensor_buft_overrides = buft_overrides.data();
    }
    // The nextn/MTP block is skipped at load unless asked for: llama.cpp marks its tensors
    // TENSOR_SKIP by default, and only --mtp builds a graph over them. n_layer_nextn comes from
    // the gguf metadata either way, so the "this model has no trained head" check below is
    // unaffected by this flag.
    mparams.load_mtp = cfg.spec.head_in_model();

    // The prefill device joins the scheduler as the model's only non-CPU device, with no layer
    // assigned to it: every weight still loads from the mmap, and the device runs nothing until
    // PrefillDevice moves the layer weights onto it for a wide graph.
    // A device that is missing or does not open leaves the whole run on the CPU, exactly as without
    // the flag: the prefill is slower, the output is the CPU's, and the load does not fail over it.
    std::vector<ggml_backend_dev_t> auto_devices;
    // dt:open.load.prefill-device
    if (cfg.prefill.enabled()) {
        std::string derr;
        if (ggml_backend_dev_t dev = detail::PrefillPath::find_device(cfg.prefill.device, derr)) {
            prefill = std::make_unique<detail::PrefillPath>(dev);
            mparams.devices = prefill->model_devices();
            // With a device listed, llama.cpp would put CPU weights in the device's host buffer type,
            // which is an allocation and a copy, not the file mapping. The mapping is load-bearing.
            mparams.no_host = true;
        } else {
            log_printf(LogLevel::Warn, "%s; prefill stays on the CPU", derr.c_str());
            this->cfg.prefill.device.clear();
        }
    }
    // dt:open.load.drop-unmappable
    if (!prefill && !cpu_only) {
        if (const ggml_backend_dev_t * devs = detail::PrefillPath::devices_without_prefill(auto_devices)) {
            mparams.devices = const_cast<ggml_backend_dev_t *>(devs);
        }
    }
    // The backends the plan chose, one per card: a name this build does not have is a plan for
    // another machine.
    std::vector<ggml_backend_dev_t> listed_devices;
    // dt:open.load.device-list
    if (!prefill && !cpu_only && !cfg.device_list.empty()) {
        for (const std::string & n : cfg.device_list) {
            ggml_backend_dev_t dev = ggml_backend_dev_by_name(n.c_str());
            if (!dev)
                return o.fail("{device-list} names device '" + n +
                              "', which this build does not have: plan again on this machine");
            listed_devices.push_back(dev);
        }
        listed_devices.push_back(nullptr);
        mparams.devices = listed_devices.data();
    }
    // The fitter's split, applied as it was projected: the devices it put layers on, in its order,
    // each with its own count. Left to llama.cpp the layers are divided by free memory, which is not
    // the division the fitter sized each device's share for - on two cards it handed one of them
    // 17 GB of a placement planned across both (#321). A device the plan names that is not here is
    // a plan for another machine, and loading it anyway would place layers nobody budgeted.
    std::vector<ggml_backend_dev_t> split_devices;
    std::vector<float> split_layers;
    if (!prefill && !cpu_only && !cfg.device_split.empty()) {
        for (const auto & d : cfg.device_split) {
            ggml_backend_dev_t dev = ggml_backend_dev_by_name(d.first.c_str());
            if (!dev)
                return o.fail("{device-split} names device '" + d.first +
                              "', which this build does not have: plan again on this machine");
            split_devices.push_back(dev);
        }
        split_layers.assign(llama_max_devices(), 0.0f);
        for (size_t i = 0; i < cfg.device_split.size() && i < split_layers.size(); ++i)
            split_layers[i] = (float) cfg.device_split[i].second;
        split_devices.push_back(nullptr);
        mparams.devices = split_devices.data();
        mparams.tensor_split = split_layers.data();
    }

    // Optional active-expert override: reduce the model's top-k routing (e.g. 8 -> 6) to cut
    // per-token compute and — under streaming — flash I/O, at a quality cost. Applied purely
    // through llama.cpp's public kv_overrides on the arch-prefixed expert_used_count key: the
    // graph then routes to fewer experts and the whole streaming path adapts automatically
    // (the router hook reads the top-k width from the graph). The array must outlive the load
    // call below. No llama.cpp patch, no per-arch constants.
    llama_model_kv_override kv_overrides[2];
    std::memset(kv_overrides, 0, sizeof(kv_overrides)); // second entry stays the key[0]==0 terminator
    // dt:open.load.top-k
    if (cfg.n_expert_used > 0) {
        const GgufModelInfo & info = o.gguf();
        if (!info.ok) return o.fail("cannot read the model file's metadata: " + cfg.model_path);
        if (info.arch.empty())
            return o.fail("{n-expert-used} cannot be applied: the model file declares no architecture "
                          "(general.architecture), so it is incomplete or not a model");
        if (info.n_expert <= 0)
            return o.fail("{n-expert-used} was set, but this model has no experts (the file declares no expert "
                          "count): leave it at 0");
        if (cfg.n_expert_used > info.n_expert)
            return o.fail("{n-expert-used} (" + std::to_string(cfg.n_expert_used) +
                          ") is more than the model's experts (" + std::to_string(info.n_expert) + ")");
        const std::string key = info.arch + ".expert_used_count";
        kv_overrides[0].tag = LLAMA_KV_OVERRIDE_TYPE_INT;
        std::snprintf(kv_overrides[0].key, sizeof(kv_overrides[0].key), "%s", key.c_str());
        kv_overrides[0].val_i64 = cfg.n_expert_used;
        mparams.kv_overrides = kv_overrides;
    }

    // The weights' copy is the longest step of a load that a person cannot see: llama.cpp's own progress
    // is a row of dots with no line end until the copy is done, which a log that keeps whole lines (a
    // container's, a service's, the server's file) shows as nothing at all, so a load that is slow looks
    // like one that hangs (#775). A line where the copy starts and where it ends, and one at each tenth
    // reached a second or more after the last, with the time taken, says which of the two it is and how
    // fast the weights reach their memory; a copy that takes no time (a model left mapped) says two
    // lines.
    //
    // It is also where a load a person stopped ends: llama.cpp asks progress_callback as it reads the
    // file in, and a false answer ends the open there instead of reading gigabytes nobody wants any
    // more. The flag is the caller's (EngineHost raises it on cancel and unload), borrowed for the
    // call. A lambda with no capture is a function pointer, so the boundary stays llama.cpp's public one.
    struct LoadProgress {
        const std::atomic<bool> * stop = nullptr;
        clock_t_::time_point t0 = clock_t_::now();
        clock_t_::time_point last = t0;
        int next = 0; // the next tenth to report
    } progress;
    progress.stop = cfg.stop;
    // dt:open.load.stop
    mparams.progress_callback = [](float done, void * ud) -> bool {
        auto * p = static_cast<LoadProgress *>(ud);
        if (p->stop && p->stop->load(std::memory_order_relaxed)) return false;
        const int tenth = (int) (done * 10.0f);
        if (tenth < p->next) return true;
        const auto now = clock_t_::now();
        if (p->next > 0 && tenth < 10 && secs(p->last, now) < 1.0) return true;
        log_printf(LogLevel::Info, "model load: weights %d%% copied (%.1f s, %.1f s since the last line)", tenth * 10,
                   secs(p->t0, now), secs(p->last, now));
        p->last = now;
        p->next = tenth + 1;
        return true;
    };
    mparams.progress_callback_user_data = &progress;
    // Where a layer may land, its KV cache lands too. None on the cores alone, or where the prefill
    // device holds no layer of its own; otherwise the devices handed over, or llama.cpp's default.
    layer_devices.clear();
    if (!cpu_only && !prefill && cfg.n_gpu_layers != 0) {
        if (mparams.devices) {
            for (ggml_backend_dev_t * d = mparams.devices; *d; ++d)
                layer_devices.push_back(*d);
        } else {
            layer_devices = detail::default_layer_devices();
        }
    }
    // llama.cpp answers a model it cannot load with a null pointer and says why only in its log: the
    // first error line is kept and handed on with the failure, so every front-end shows the cause.
    detail::LlamaErrorCapture load_errors;
    llama_model * m = llama_model_load_from_file(cfg.model_path.c_str(), mparams);
    // dt:open.load.failed
    if (!m) {
        if (o.stopped()) return false;
        const std::string why = load_errors.first();
        return o.fail("could not load the model: " + cfg.model_path + (why.empty() ? "" : " (" + why + ")"));
    }
    // dt:open.load.completed
    if (o.stopped()) {
        llama_model_free(m);
        return false;
    }
    if (reference) {
        *reference = m;
        return true;
    }
    model.reset(m);
    std::string lora_error;
    if (!detail::load_lora_adapter(m, cfg.lora, lora, lora_error)) return o.fail(lora_error);
    // dt:open.load.mtp-head
    draft_kind = detail::draft_kind(cfg.spec);
    if (cfg.spec.has_draft_file()) {
        const std::string & file = cfg.spec.draft_file();
        // A drafter is whatever its header says, read by the driver that will draft with it.
        if (!draft_kind.known())
            return o.fail("{drafter-file} names a file llama.cpp's speculative driver has no draft for (its header "
                          "is neither a draft model's nor an MTP head's): " +
                          file);
        // The draft weights whole and resident, where the plan put them: on the device that computes
        // them fastest, or the devices the target's layers are on, or the host. Weights the streamer
        // does not serve, small beside the model, computed for a draft step at a time.
        if (cfg.spec.draft_file_on_devices() && !cfg.spec.draft_device.empty() &&
            !ggml_backend_dev_by_name(cfg.spec.draft_device.c_str()))
            return o.fail("{draft-device} names no device this build has: " + cfg.spec.draft_device);
        std::vector<ggml_backend_dev_t> draft_devices;
        llama_model_params hp = detail::draft_file_model_params(draft_kind, cfg.spec, mparams.devices, draft_devices);
        // The same stop as the model's own load (dt:open.load.stop); its log lines were said already.
        hp.progress_callback = mparams.progress_callback;
        hp.progress_callback_user_data = mparams.progress_callback_user_data;
        detail::LlamaErrorCapture head_errors;
        llama_model * h = llama_model_load_from_file(file.c_str(), hp);
        // dt:open.load.mtp-head.failed
        if (!h) {
            if (o.stopped()) return false;
            const std::string why = head_errors.first();
            return o.fail(std::string("could not load ") + (cfg.spec.is_mtp() ? "{mtp-head}" : "{drafter-file}") +
                          ": " + file + (why.empty() ? "" : " (" + why + ")"));
        }
        model_dft.reset(h);
        if (!draft_kind.is_head() && !common_speculative_are_compatible(m, h))
            return o.fail("{drafter-file} was not made for this model: its vocabulary differs from the model's "
                          "(a drafter is trained for one model and converted with that model's tokenizer): " +
                          file);
        // Where it was loaded, as the plan placed it: a draft computed on the host costs every verify step
        // its pass there, so the log says which home this load has.
        const std::string home = !cfg.spec.draft_file_on_devices() ? "on the host"
                                 : cfg.spec.draft_device.empty()   ? "on the model's devices"
                                                                   : "on " + cfg.spec.draft_device;
        log_printf(LogLevel::Info, "draft file: %s (%s), %s", file.c_str(), draft_kind.name().c_str(), home.c_str());
    }
    return !o.stopped();
}

// The loaded model's own facts, the expert layout read from its tensors, and its chat template.
bool Session::Impl::read_model(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    llama_model * m = model.get();
    vocab = llama_model_get_vocab(m);
    n_vocab = llama_vocab_n_tokens(vocab);
    n_layer = llama_model_n_layer(m);
    // Excluded from n_layer by llama.cpp, so ask for it separately. Zero on every model without a
    // trained MTP head — which is most ggufs, including quants of MTP-capable models that were
    // converted without the nextn tensors.
    n_layer_nextn = llama_model_n_layer_nextn(m);
    if (cfg.spec.is_mtp() && model_dft && llama_model_n_layer_nextn(model_dft.get()) <= 0)
        return o.fail("{mtp-head} names a file with no MTP head in it (its nextn_predict_layers is absent or zero): " +
                      cfg.spec.mtp_head);
    if (cfg.spec.head_in_model() && n_layer_nextn <= 0)
        return o.fail("{spec=mtp} needs a model with a trained MTP head, and this model has none (no nextn block "
                      "in the file): give a head file in {mtp-head}, or use {spec=ngram}, which works with "
                      "any model since it drafts from the text rather than from the weights.");

    char arch_buf[128] = {0};
    llama_model_meta_val_str(m, "general.architecture", arch_buf, sizeof(arch_buf));
    arch = arch_buf;

    // Startup prefills already load experts, so their pin-fit floor needs the same effective
    // routing width as generation before any streamed graph runs, even without a metrics sink.
    n_expert_used = cfg.n_expert_used;
    if (n_expert_used <= 0) {
        const GgufModelInfo & mi = o.gguf();
        n_expert_used = mi.ok ? mi.n_expert_used : 0;
    }

    // dt:open.read.layout
    if (cfg.moe.enabled) {
        // Which tensors are the routed experts, read off the file's shapes. A dense model, or a MoE
        // laid out in a way this engine has not proved byte-identical, is refused here with the reason
        // rather than streamed by a guess.
        o.layout = discover_expert_layout(o.meta().offsets.extents, o.gguf().n_expert);
        if (!o.layout.ok)
            return o.fail("not a MoE this engine streams: " + o.layout.error +
                          ". Turn {moe-stream} off to run it from the mapped file (docs/which-models-stream.md).");
    } else if (!cfg.moe.expert_host_buffer.empty()) {
        // The copy into a device's host memory needs only to know which tensors are experts; a file
        // it cannot read that way is simply not copied.
        o.layout = discover_expert_layout(o.meta().offsets.extents, o.gguf().n_expert);
    }

    // Chat templates are model-bound: initialise once here, apply per prompt in generate().
    // dt:open.read.chat
    if (cfg.chatml) {
        try {
            chat_tmpls = common_chat_templates_init(m, "");
            chat_on = true;
            // Which "thinking off" mechanism this template supports is a property of the model, so
            // it is settled once here rather than re-derived on every turn.
            think_ctl = detail::probe_think_control(chat_tmpls.get());
            parallel_tool_calls = detail::template_parallel_tool_calls(chat_tmpls.get());
            effort_levels = detail::template_effort_levels(chat_tmpls.get());
        } catch (const std::exception & e) {
            log_printf(LogLevel::Warn, "chat template unavailable (%s); using raw prompts", e.what());
            chat_on = false;
        }
    }

    // The projector beside the model: a session opened with one reads images. A projector that
    // does not match the model is refused here, with the reason, not at the first image.
    // dt:open.read.vision
    if (!cfg.mmproj.empty()) {
        std::string merr;
        // On the devices by the rule the model's own placement follows (load_model): a layer placed
        // on one means they are wanted, and -1 is every layer, which is what the fitter leaves where
        // the model fits a device whole. The planner prices the projector by the same rule, and the
        // fitter reserved its room there.
        const bool devices_wanted =
            cfg.device_use == DeviceUse::All || (cfg.device_use == DeviceUse::Auto && cfg.n_gpu_layers != 0);
        media = detail::MediaInput::open(cfg.mmproj, m, cfg.n_threads, devices_wanted, cfg.image_max_tokens,
                                         &cancel_requested, merr);
        if (!media) return o.fail(merr);
        if (!media->vision()) {
            media.reset();
            return o.fail("the projector in " + cfg.mmproj + " has no vision encoder: this engine reads images only");
        }
        log_printf(LogLevel::Info, "projector: %s loaded, images are read", cfg.mmproj.c_str());
    }
    return true;
}

// Route-ahead's gate format. A plan that timed it has already said on or off; left at auto, the same
// timing runs here, on the same kernels and this model's gate shape (gate_gemv::measure), so a run
// without --auto gets the faster path rather than one read off the compiler's target. A tie goes to
// the mirror, because the timing runs alone and a decode beside it only makes bytes dearer.
bool Session::Impl::resolve_gate_mirror(GateMirror m, Opening & o) {
    // dt:open.hook.gate-mirror.auto
    if (m != GateMirror::Auto) return m == GateMirror::On;
    // Every layer that carries a gate, so the working set is the run's own gate set (see measure()).
    const uint32_t gated = o.layout.layers.empty() ? (uint32_t) n_layer : (uint32_t) o.layout.layers.size();
    const gate_gemv::Timing t =
        gate_gemv::measure((uint32_t) llama_model_n_embd(model.get()), (uint32_t) o.gguf().n_expert, gated);
    if (!t.measured()) {
        log_printf(LogLevel::Info, "gate-mirror: auto -> off (the gate shape is unknown, nothing was timed)");
        return false;
    }
    const bool mirror = t.int8_us <= t.f32_us;
    log_printf(LogLevel::Info, "gate-mirror: auto -> %s (int8 %.1f us vs float %.1f us per layer, %u layers timed)",
               mirror ? "on" : "off", t.int8_us, t.f32_us, t.layers);
    return mirror;
}

// The router hook, configured for every job this session asked of it, and the decide probe.
bool Session::Impl::build_hook(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    // The MTP block lives at layer index n_layer and routes experts of its own, so with speculation
    // on the hook and the streamer must span the trunk PLUS the head. The index space is contiguous
    // and the tensor naming identical, so this bound is the only thing standing between the streamer
    // and the MTP experts — left at n_layer they are silently skipped and stay mmap-resident.
    o.n_layer_streamed = n_layer + (cfg.spec.head_in_model() ? n_layer_nextn : 0);
    hook = std::make_unique<RouterHook>(o.layout, o.n_layer_streamed);
    hook->set_prefetch_layers(cfg.moe.prefetch_layers);
    hook->set_drop_policy(cfg.moe.drop_cold_frac, cfg.moe.drop_renorm, cfg.moe.drop_prefill);
    hook->set_expert_substitute(cfg.moe.substitute_lambda);
    hook->set_predict_log(cfg.moe.predict_log);
    hook->set_predict_prefetch(cfg.moe.predict_prefetch, cfg.moe.predict_spec_max);
    // dt:open.hook.gate-mirror
    if (cfg.moe.route_ahead > 0) hook->set_gate_mirror(resolve_gate_mirror(cfg.moe.gate_mirror, o));
    hook->set_route_ahead(cfg.moe.route_ahead);
    // dt:open.hook.decide-probe
    if (cfg.decide.enabled && !cfg.decide.probe_path.empty()) {
        decide_probe = std::make_unique<DecideProbe>(cfg.model_path, n_layer, o.gguf().n_expert,
                                                     llama_model_n_embd(model.get()), cfg.decide.probe_path);
        if (!decide_probe->ok()) return o.fail("decide probe: " + decide_probe->error());
        hook->set_probe(decide_probe.get());
    }
    return true;
}

// Capture warm-up: one mmap-resident decode so the eval-callback can harvest the expert
// tensor pointers from the graph. Any valid token builds the same graph (the expert
// tensor structure is prompt-independent), so use BOS; KV is wiped afterwards.
bool Session::Impl::capture_warmup(Opening & o) {
    llama_context * c = ctx.get();
    hook->begin_capture();
    llama_token warm_tok = llama_vocab_bos(vocab);
    if (warm_tok < 0) warm_tok = 0;
    if (o.cfg.spec.uses_driver()) {
        batch_fill(mtp_batch, &warm_tok, 1, /*pos0*/ 0, /*all_logits*/ true);
        if (llama_decode(c, mtp_batch) != 0) return o.fail("capture warm-up decode failed");
        // The draft graph is built only by a decode on the draft context, and process() is what
        // issues it. Without this pass the model's own head never reaches the eval callback, so its
        // expert layer would stay unbound and silently mmap-resident — the one thing streaming
        // exists to avoid on a model that does not fit. A draft file has nothing to bind, and takes
        // the same pass so a pair that cannot draft fails here, at load, rather than on a turn.
        if (!common_speculative_process(draft_driver.get(), to_common_batch(mtp_batch)))
            return o.fail("draft capture warm-up failed: the draft context could not process the batch");
    } else {
        llama_batch warm = llama_batch_get_one(&warm_tok, 1);
        if (llama_decode(c, warm) != 0) return o.fail("capture warm-up decode failed");
    }
    hook->end_capture();
    // What a capture keeps is the tensors the hook saw, never what it decoded: its position 0 is
    // dropped from both contexts here, once, rather than by every caller. A draft context left holding
    // it refused the first prefill, which starts at 0 again; the first turn of a conversation does not
    // rewind the draft context (there is no earlier turn to rewind to), so that turn failed.
    clear_memory(c);
    if (ctx_dft) llama_memory_clear(llama_get_memory(ctx_dft.get()), /*data=*/true);
    return true;
}

} // namespace bmoe
