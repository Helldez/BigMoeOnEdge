// The contexts a session decodes in: the target (and the device cache it asks for), the draft
// context and the speculative driver, the sampler and the abort callback.
#include "session_impl.h"

namespace bmoe {

// The target context, and the MTP draft context beside it when speculation drafts from the head.
// create_contexts' asks of llama.cpp: the target, and the draft beside it, with every fallback the
// first refusal leads to. What opened is recorded in this->cfg (the cache, the V type, the width).
Session::Impl::AskedContexts Session::Impl::ask_contexts(Opening & o, llama_context_params & cparams) {
    const SessionConfig & cfg = o.cfg;
    AskedContexts asked;
    // llama.cpp is asked, and where it refuses, asked again with one thing changed at a time
    // (context_fallback.h says in which order, and why none of the three is settled before asking).
    //
    // The device cache is sized from what the capacity fitter left free, and the fitter measured a
    // graph without the cache; with it, a wide graph gathers a layer's experts into the device's own
    // compute buffers, which no estimate made before the context exists has counted. Measured on a
    // 24 GB card with a large MoE model: a 15.3 GB cache left 2.4 GB of prefill buffers nowhere to go, and
    // the run could not start. The context is the instrument: the cache gives up a quarter at a time
    // until it fits, never below one token cycle, under which it would return no hits.
    //
    // A quantized V cache needs flash attention, and whether a backend has it is only known by asking
    // llama.cpp for the context. The default is quantized, so a backend without it must not lose the
    // run: V goes back to F16 (K stays, it needs nothing). The fitter charged the smaller V, which is
    // why the fallback is said out loud.
    //
    // The graph's compute buffers are reserved with the context, and their size is an estimate until
    // then: priced off a slope the probe measured, on a device whose free memory others share. Where
    // the reservation fails, the graph halves until it fits, down to llama.cpp's own physical batch,
    // or the most tokens one image takes in a pass where the run has images. A narrower graph changes
    // how many passes a prompt takes, never what it computes.
    const ggml_type v_planned = cparams.type_v;
    detail::ContextAsk first;
    first.cache_bytes = device_cache_armed ? cparams.moe_cache_size : 0;
    first.v_quantized = ggml_is_quantized(v_planned);
    first.width = cparams.n_ubatch;
    detail::ContextFloors floors;
    floors.cache_bytes = n_expert_used > 0 ? source.worst_cycle_bytes(n_expert_used) : 0;
    const uint32_t image_floor = !cfg.mmproj.empty() && cfg.image_max_tokens > 0 ? (uint32_t) cfg.image_max_tokens : 0;
    floors.width = std::max(llama_context_default_params().n_ubatch, image_floor);
    //
    // A draft opens in the same ask, beside the target: its context, and the room the speculative driver
    // then takes on the target's output device for the target's rows it reads (the MTP head's hidden
    // states, a draft model's layer input). Made after the ask, it found the card the ask had filled: on
    // a rented 16 GB card a cache the context fell back to 1093 MiB beside left no 17 MiB for the head's
    // KV, and the open failed; where the driver's own buffer found no room, llama.cpp moved it to the
    // host and the next allocation on the card aborted the decode. Asked with the target, a draft that
    // does not fit is one more reason the cache gives a quarter, or the graph narrows.
    llama_context *& c = asked.target;
    llama_context *& dc = asked.draft;
    bool & draft_refused = asked.draft_refused;
    const uint64_t driver_rows = draft_driver_device_bytes(o, cparams.n_batch);
    ggml_backend_dev_t rows_dev = driver_rows > 0 ? draft_rows_device(cfg) : nullptr;
    // The device's free memory before the session's first context (arm_device_cache reads what the
    // context, freed, left missing from it); the cache leaves what this load measured missing beyond the
    // headroom its plan already left.
    ggml_backend_dev_t cache_dev = draft_rows_device(cfg);
    if (trials.pool_base_free < 0 && cache_dev && !ctx) {
        size_t free_b = 0, total_b = 0;
        ggml_backend_dev_memory(cache_dev, &free_b, &total_b);
        trials.pool_base_free = (int64_t) free_b;
    }
    if (device_cache_armed && trials.pool_residue > 0) {
        const uint64_t planned = (uint64_t) std::max(0, cfg.moe.device_cache_headroom_mb) << 20;
        const uint64_t extra = (uint64_t) trials.pool_residue > planned ? (uint64_t) trials.pool_residue - planned : 0;
        if (extra > 0 && first.cache_bytes > floors.cache_bytes) {
            const size_t was = first.cache_bytes;
            first.cache_bytes =
                std::max<size_t>(floors.cache_bytes, first.cache_bytes - std::min<size_t>(first.cache_bytes, extra));
            log_printf(LogLevel::Info,
                       "device expert cache: %zu MiB, %zu MiB less than planned for what the device kept after "
                       "the first context",
                       first.cache_bytes >> 20, (was - first.cache_bytes) >> 20);
        }
    }
    // What the device had free before the last ask, and the cache it asked for: what refusal_after
    // reads to tell a refusal of the host's from one of the device's.
    size_t free_before_ask = 0, cache_asked = 0;
    const detail::ContextOpened opened = detail::open_with_fallbacks(
        first, floors,
        [&](const detail::ContextAsk & a) {
            // Asked again after an ask that opened (the cache climbing back). The draft reads the target's
            // context: it goes first.
            detail::close_contexts({dc, c});
            dc = c = nullptr;
            if (device_cache_armed) cparams.moe_cache_size = a.cache_bytes;
            cparams.type_v = a.v_quantized ? v_planned : GGML_TYPE_F16;
            cparams.n_ubatch = a.width;
            free_before_ask = 0;
            cache_asked = a.cache_bytes;
            if (cache_dev) {
                size_t total_b = 0;
                ggml_backend_dev_memory(cache_dev, &free_before_ask, &total_b);
            }
            c = llama_init_from_model(model.get(), cparams);
            draft_refused = false;
            // dt:open.ctx.mtp
            if (!c || !cfg.spec.uses_driver()) return c != nullptr;
            size_t before_b = 0, free_b = 0, total_b = 0;
            if (rows_dev) ggml_backend_dev_memory(rows_dev, &before_b, &total_b);
            dc = open_draft_context(c, cparams);
            if (dc && rows_dev) ggml_backend_dev_memory(rows_dev, &free_b, &total_b);
            if (dc && (!rows_dev || free_b >= driver_rows)) {
                // What the draft's context took there, where its blocks are: what the plan charges next.
                const bool blocks_on_device = cfg.spec.head_in_model() || cfg.spec.draft_file_on_devices();
                if (rows_dev && blocks_on_device && before_b > free_b)
                    (cfg.spec.is_mtp() ? trials.result.head_context_mb : trials.result.drafter_context_mb) =
                        units::to_mib((double) (before_b - free_b));
                return true;
            }
            log_printf(LogLevel::Warn, "the %s draft did not fit beside the context%s", draft_kind.name().c_str(),
                       dc ? (": " + std::to_string(free_b >> 20) + " MiB free on " + ggml_backend_dev_name(rows_dev) +
                             " for the " + std::to_string(driver_rows >> 20) + " MiB of the target's rows it reads")
                                .c_str()
                          : "");
            detail::close_contexts({dc, c});
            dc = c = nullptr;
            draft_refused = true;
            return false;
        },
        [&](const detail::ContextAsk & from, const detail::ContextAsk & to, detail::ContextRetry why) {
            // Beside which cache the ask is made, where one is armed: a remedy is first tried with
            // the cache as planned, and the log is what tells the two asks apart.
            const std::string beside =
                device_cache_armed ? " beside a " + std::to_string(to.cache_bytes >> 20) + " MiB device expert cache"
                                   : std::string();
            switch (why) {
            case detail::ContextRetry::SmallerCache:
                log_printf(LogLevel::Warn,
                           "the %zu MiB device expert cache did not fit beside the context; retrying at %zu MiB",
                           from.cache_bytes >> 20, to.cache_bytes >> 20);
                break;
            case detail::ContextRetry::UnquantizedV:
                log_printf(LogLevel::Warn,
                           "the context did not open with a %s V cache, which needs flash attention; retrying "
                           "with V at f16%s",
                           kv_cache_type_name(cfg.cache_type_v), beside.c_str());
                break;
            case detail::ContextRetry::NarrowerGraph:
                log_printf(LogLevel::Warn,
                           "the context's compute buffers did not fit; retrying with a graph %u tokens wide%s",
                           to.width, beside.c_str());
                break;
            case detail::ContextRetry::FreedHost:
                log_printf(LogLevel::Warn, "retrying the context as planned%s, without the experts' host copy",
                           beside.c_str());
                break;
            }
        },
        // Only with the cache armed: what the first context took on the device is then known, and the
        // experts' copy, the host memory the session can serve without, has been made.
        // dt:open.ctx.refused-by
        [&] {
            if (!device_cache_armed) return detail::ContextRefusal::Device;
            const detail::ContextRefusal r = refusal_after(cache_dev, free_before_ask, cache_asked);
            if (r == detail::ContextRefusal::Host)
                log_printf(LogLevel::Warn,
                           "the context did not open with %zu MiB free on %s for the %llu MiB it needs there: the "
                           "host's memory refused it, so the device cache is kept",
                           free_before_ask >> 20, ggml_backend_dev_name(cache_dev),
                           (unsigned long long) ((context_device_bytes + cache_asked) >> 20));
            return r;
        },
        [&] { return release_expert_host_copy("the host's memory refused the context beside it"); });
    // What the device holds for a context without the cache: the yardstick refusal_after reads on the
    // next creation, the one with the cache.
    if (opened.ok && !device_cache_armed && cache_dev && trials.pool_base_free > 0) {
        size_t free_b = 0, total_b = 0;
        ggml_backend_dev_memory(cache_dev, &free_b, &total_b);
        if ((int64_t) free_b < trials.pool_base_free) context_device_bytes = (uint64_t) trials.pool_base_free - free_b;
    }
    // What opened is what this session has, and what it reports and records: the next plan prices
    // a rate against the cache this run held, not the one it asked for.
    if (opened.ok) {
        if (device_cache_armed) this->cfg.moe.device_cache_mb = (int) (opened.ask.cache_bytes >> 20);
        if (first.v_quantized && !opened.ask.v_quantized) this->cfg.cache_type_v = KvCacheType::F16;
        if (opened.ask.width != first.width) this->cfg.n_ubatch = (int) opened.ask.width;
        if (device_cache_armed && cache_dev) {
            size_t free_b = 0, total_b = 0;
            ggml_backend_dev_memory(cache_dev, &free_b, &total_b);
            const uint64_t rows = rows_dev == cache_dev ? driver_rows : 0; // taken next, by the draft's driver
            log_printf(LogLevel::Info, "device memory: %llu MiB free on %s beside the cache",
                       (unsigned long long) ((free_b > rows ? free_b - rows : 0) >> 20),
                       ggml_backend_dev_name(cache_dev));
        }
        if (opened.attempts > 1)
            log_printf(LogLevel::Warn,
                       "the context opened on attempt %d: %u tokens per pass, V %s, device expert cache %zu MiB",
                       opened.attempts, opened.ask.width,
                       opened.ask.v_quantized ? kv_cache_type_name(cfg.cache_type_v) : "f16",
                       opened.ask.cache_bytes >> 20);
    }
    return asked;
}

bool Session::Impl::create_contexts(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    llama_context_params cparams = llama_context_default_params();
    cparams.n_ctx = cfg.n_ctx;
    cparams.n_batch = cfg.n_batch;
    // The graph is reserved for the widest ubatch, so this is what sets the resident compute
    // buffers — the memory this engine is always short of. 0 keeps the historical behaviour
    // (one graph as wide as the batch); a smaller value chunks prefill to buy that memory back.
    // The width and the V cache's type are this session's own: an earlier creation (the one the
    // capture warm-up runs on) may have settled them below, and the one that arms the device cache
    // starts from what opened rather than asking again for what was refused.
    const int ubatch = this->cfg.n_ubatch;
    cparams.n_ubatch = ubatch > 0 ? (uint32_t) ubatch : (uint32_t) cfg.n_batch;
    cparams.type_k = detail::to_ggml_type(cfg.cache_type_k);
    cparams.type_v = detail::to_ggml_type(this->cfg.cache_type_v);
    // A sliding-window layer keeps its window, not the whole context. llama.cpp's own default is a
    // full-size cache on those layers too (common/, which its server and CLI use, turns it off), and
    // on a model whose layers are mostly windowed that is most of the context's memory spent on cells
    // no token reads: a mostly-windowed MoE model at a 16384 context held ~2 GiB for its context on a
    // 12 GB phone, where that was the memory the expert cache and the prefill device were refused. A
    // cut further back than the window is served from a checkpoint instead (keep_kv_prefix). The
    // placement probe opens its context the same way, so the plan prices the cache the run holds.
    cparams.swa_full = false;
    // The streamer needs the callback to see routing; the compute trace needs it to time nodes.
    // Installing it for the trace alone is what lets a NON-streamed run be measured — the dense
    // mmap baseline the streamed numbers are argued against.
    // The prefill device needs it once, for the capture that finds the layer weights, and so does
    // the copy of the experts into a device's host memory.
    // The copy captures on the context the device cache then makes again, which needs no callback.
    const bool copy_capture = !cfg.moe.expert_host_buffer.empty() && !device_cache_armed;
    // dt:open.ctx.callback
    if (cfg.moe.enabled || o.compute_trace || prefill || records_unstreamed(cfg) || copy_capture) {
        cparams.cb_eval = &RouterHook::c_eval;
        cparams.cb_eval_user_data = hook.get();
    }
    // Placement is decided here, by moving weights; a backend's own offload heuristic would move
    // ops of CPU-resident weights to the device on its own (GPU backends do for wide batches).
    // The rule, and the runs that showed why, is offloads_wide_matmuls (config.h): a front-end says
    // where a prompt runs by the same function. The prefill device is this session's own, armed.
    // dt:open.ctx.op-offload
    if (!offloads_wide_matmuls(cfg.moe, cfg.n_gpu_layers, prefill != nullptr)) cparams.op_offload = false;
    // A device holding layers that cannot write the cache's rows in these types (an NPU with no
    // q4_0 SET_ROWS) would make the scheduler abort at the first reservation (#831). The cache and
    // the attention over it stay on the host then; the layers stay where they were placed.
    std::string kv_refused_by;
    // dt:open.ctx.kv-host
    if (!detail::kv_offload_writable(layer_devices, cparams.type_k, cparams.type_v, &kv_refused_by)) {
        cparams.offload_kqv = false;
        if (!kv_host_logged) {
            log_printf(LogLevel::Info, "KV cache on the host: %s cannot write %s/%s rows", kv_refused_by.c_str(),
                       kv_cache_type_name(cfg.cache_type_k), kv_cache_type_name(this->cfg.cache_type_v));
            kv_host_logged = true;
        }
    }
    // Logit rows are reserved for as many outputs as a graph may return, and left at llama.cpp's
    // default that is the whole ubatch. A row is the whole vocabulary, and the reservation goes where
    // the output layer is: on a CPU-only run of a 35B-A3B at 2048 tokens it was 1.7 GiB of compute
    // buffer for rows a prompt never reads, and on a 24 GB card holding a 125B model's layers it was
    // the 2.1 GiB that no longer fit, so the context could not be created. The planner projects
    // every run at this cap, and leaving it to the prefill device made the run reserve 2028 MiB where
    // the ledger had 436.
    cparams.n_outputs_max = (uint32_t) PrefillDeviceConfig::max_outputs;
    // Backend sampling writes one token per output row in a speculative verify batch; size the
    // per-sequence output cap to fit 1 + draft_max rows when speculation is enabled.
    if (cfg.spec.enabled()) {
        const uint32_t need_out = (uint32_t) std::max(1, 1 + cfg.spec.draft_max);
        cparams.n_outputs_max = std::max(cparams.n_outputs_max, need_out);
        cparams.n_outputs_max_per_seq = std::max<uint32_t>(1, need_out);
    }
    // Rejecting a draft means rewinding the KV to the last accepted position. With recurrent-state
    // snapshots the rewind is a cheap restore; without them llama.cpp has to fall back to replaying
    // the sequence, which would hand back exactly the decode the speculation just saved.
    if (cfg.spec.enabled()) cparams.n_rs_seq = (uint32_t) cfg.spec.draft_max;
    // The device-side expert cache is armed only on the second creation (see open()): with it on,
    // the expert matmuls read its slots rather than the host tensors, so the capture warm-up, which
    // finds those tensors by the nodes that read them, runs on a context without it.
    if (device_cache_armed) cparams.moe_cache_size = (size_t) cfg.moe.device_cache_mb << 20;
    // Part of the misses computed on the host from the expert's host copy rather than uploaded: the
    // same tensors the streamer serves, so the CPU half reads what the slots would have been filled
    // from (docs/seam.md).
    if (device_cache_armed) cparams.moe_cache_cpu_share = cfg.moe.device_cache_cpu_share;
    // How the misses are served: all lossless, each compared with the plain upload by the gates.
    if (device_cache_armed) {
        cparams.moe_cache_read_ahead = cfg.moe.device_cache_read_ahead;
        cparams.moe_cache_lend = cfg.moe.device_cache_lend;
    }
    // Keep upstream v1.3.0 defaults explicit: the host RAM tier and BF16 activations are not armed here.
    cparams.type_act = GGML_TYPE_F32;
    cparams.moe_cache_host_size = 0;
    // llama.cpp fills a new cache with the first layers' experts, read where their tensors point. Here that
    // is the streamer's memory, which holds an expert only once it is routed: the slots would serve bytes
    // never read. It would also leave no free slot to the experts this model's own record names, which are
    // what the session warms it with once the experts can be read (Session::open, dt:open.cache-warm).
    cparams.moe_cache_warmup = false;

    const AskedContexts asked = ask_contexts(o, cparams);
    llama_context * c = asked.target;
    llama_context * dc = asked.draft;
    const bool draft_refused = asked.draft_refused;
    if (!c)
        return o.fail(draft_refused
                          ? "failed to create the context beside its " + draft_kind.name() +
                                " draft, with the device expert cache, the V cache and the graph at their floors: "
                                "run without the draft, or with a shorter context"
                          : std::string("failed to create context")); // llama.cpp's own log says why
    ctx.reset(c);
    ctx_dft.reset(dc);
    // Every context over the model's weights, its own prediction head's too. A draft file is another
    // model: what it guesses is checked against this one, so it needs no adapter.
    detail::apply_lora_adapter(c, lora, cfg.lora.scale);
    if (!model_dft) detail::apply_lora_adapter(dc, lora, cfg.lora.scale);
    // Decode and prefill get their own counts. They are different workloads: prefill is compute-bound
    // and scales with cores, a streamed decode waits on flash. 0 means "the same", which is what
    // every caller got before this existed.
    const int n_threads_batch = cfg.n_threads_batch > 0 ? cfg.n_threads_batch : cfg.n_threads;
    llama_set_n_threads(c, cfg.n_threads, n_threads_batch);
    // The device cache's misses read from the file on the fill lanes (moe/cache_fill.h): straight into
    // its slots where the host writes the device's memory, elsewhere into host staging that llama.cpp
    // uploads (staged). Refused only where there is no cache to fill, and the misses are copied out of
    // the mapping as before.
    if (device_cache_armed && cfg.moe.device_cache_fill_lanes > 0) {
        cache_fill =
            CacheFill::install(c, cfg.model_path, cfg.moe.device_cache_fill_lanes, cfg.moe.device_cache_fill_delay_us);
        if (!cache_fill)
            log_printf(LogLevel::Info,
                       "device expert cache: fill from the file refused (%d lanes asked), misses copied\n",
                       cfg.moe.device_cache_fill_lanes);
        else
            log_printf(LogLevel::Info, "device expert cache filled from the file on %d lanes, %s\n",
                       cfg.moe.device_cache_fill_lanes,
                       llama_moe_cache_fill_staged(c) ? "staged (read into host memory, then uploaded)" : "in place");
    }

    // The draft context opened with the target above (open_draft_context).
    if (ctx_dft) llama_set_n_threads(ctx_dft.get(), cfg.n_threads, n_threads_batch);
    return true;
}

// The draft context. For the model's own head: the same model and the same eval callback, in a context
// of the kind llama.cpp builds the head's graph in. For a draft file: that file's model. Either way it
// keeps its own narrow graph and KV (detail::draft_context_params). Null where llama.cpp refuses it.
llama_context * Session::Impl::open_draft_context(llama_context * target, const llama_context_params & cparams) {
    llama_context_params dparams = detail::draft_context_params(draft_kind, cfg.spec, cparams);
    if (model_dft) {
        // Weights of its own: not the streamer's, and they read the target's hidden states (and
        // whatever of the target's weights the draft shares) through the context they draft for.
        dparams.cb_eval = nullptr;
        dparams.cb_eval_user_data = nullptr;
        dparams.ctx_other = target;
    }
    return llama_init_from_model(model_dft ? model_dft.get() : model.get(), dparams);
}

// What the speculative driver allocates on the target's output device when it starts, beside the two
// contexts: F32 rows of the target's it reads, one per batch row. The MTP head reads the hidden states,
// llama_model_n_embd_nextn x (n_batch + n_seq_max) (llama.cpp's h_nextn_dev_alloc): the model's width, or
// the wider residual a model with several residual streams hands its head, which the loaded model says;
// a draft model its target layers' input, n_target_layers x n_embd x n_batch (layer_inp_dev_alloc). Both
// are moved to the host by llama.cpp where they do not fit, which leaves the card with nothing to spare.
// 0 without a driver.
uint64_t Session::Impl::draft_driver_device_bytes(Opening & o, uint32_t n_batch) {
    if (!cfg.spec.uses_driver()) return 0;
    if (draft_kind.is_head()) {
        const int32_t width = model ? llama_model_n_embd_nextn(model.get()) : 0;
        return width > 0 ? sizeof(float) * (uint64_t) width * ((uint64_t) n_batch + 1) : 0;
    }
    const GgufModelInfo & info = o.gguf();
    if (!info.ok || info.n_embd <= 0) return 0;
    const uint64_t row = sizeof(float) * (uint64_t) info.n_embd;
    if (!cfg.spec.has_draft_file()) return 0;
    const GgufModelInfo d = read_gguf_model_info(cfg.spec.draft_file().c_str());
    return d.ok && d.n_target_layers > 0 ? row * (uint64_t) d.n_target_layers * n_batch : 0;
}

// The device llama.cpp puts the model's output on: the last of the plan's split, or the one device a
// single-card build has. Null where neither says, and then the rows are not checked.
ggml_backend_dev_t Session::Impl::draft_rows_device(const SessionConfig & c) {
    if (c.n_gpu_layers == 0) return nullptr;
    if (!c.device_split.empty()) {
        ggml_backend_dev_t d = ggml_backend_dev_by_name(c.device_split.back().first.c_str());
        return d && !ggml_backend_buft_is_host(ggml_backend_dev_buffer_type(d)) ? d : nullptr;
    }
    ggml_backend_dev_t one = nullptr;
    for (size_t i = 0; i < ggml_backend_dev_count(); ++i) {
        ggml_backend_dev_t d = ggml_backend_dev_get(i);
        if (ggml_backend_dev_type(d) != GGML_BACKEND_DEVICE_TYPE_GPU) continue;
        if (one) return nullptr; // several: which holds the output is the split's to say
        one = d;
    }
    // Memory that is the host's is the host's ledger, as the plan charges it (draft_device_bytes).
    return one && !ggml_backend_buft_is_host(ggml_backend_dev_buffer_type(one)) ? one : nullptr;
}

// Opt-in sampling. temp <= 0 leaves smpl null and the decode loop on argmax — the deterministic
// default the byte-identity gates rely on. temp > 0 builds the standard chain, using only the
// public llama_sampler_* API (hard rule 1): common_sampler lives in the non-stable common layer.
void Session::Impl::build_sampler(const SessionConfig & c) {
    static_assert(SamplingConfig{}.seed == LLAMA_DEFAULT_SEED,
                  "SamplingConfig::seed default must mirror LLAMA_DEFAULT_SEED");
    // dt:open.sampler
    if (c.sampling.temp > 0.0f) {
        smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
        llama_sampler_chain_add(smpl, llama_sampler_init_top_k(c.sampling.top_k));
        llama_sampler_chain_add(smpl, llama_sampler_init_top_p(c.sampling.top_p, /*min_keep*/ 1));
        llama_sampler_chain_add(smpl, llama_sampler_init_temp(c.sampling.temp));
        llama_sampler_chain_add(smpl, llama_sampler_init_dist(c.sampling.seed));
    }
}

// One abort callback for the session's whole life, checking two independent predicates:
// an explicit cancel() or the current caller's stop, and a fatal streaming I/O error (overlap only).
// Installing it unconditionally is what lets cancel() interrupt a serial decode too.
void Session::Impl::install_abort_callback() {
    llama_set_abort_callback(
        ctx.get(),
        [](void * ud) -> bool {
            auto * p = static_cast<Impl *>(ud);
            // dt:req.abort
            if (p->cancelled()) {
                // The decode this aborts is about to be logged by llama.cpp as a failure; it is a
                // request honoured. Opened once per cancelled call (the callback is asked many
                // times), closed by end_cancel_quiet() when that call returns. A fatal streaming
                // error below is a real failure and opens nothing.
                if (!p->cancel_quieted.exchange(true, std::memory_order_relaxed)) detail::llama_log_cancel_begin();
                return true;
            }
            return p->source.fatal();
        },
        this);
}

// The speculative driver over the two contexts as they are now: it holds both, so a context made
// again (the device cache's, arm_device_cache) needs a driver made again.
bool Session::Impl::init_draft_driver(Opening & o) {
    try {
        draft_driver.reset(detail::make_draft_driver(draft_kind, o.cfg.spec, ctx.get(), ctx_dft.get()));
    } catch (const std::exception & e) {
        return o.fail("failed to initialise speculative decoding (" + draft_kind.name() + "): " + e.what());
    }
    if (!draft_driver) return o.fail("failed to initialise speculative decoding (" + draft_kind.name() + ")");
    return true;
}

// The speculative driver (a head or a drafter) and the verify batch every speculation source shares.
bool Session::Impl::init_speculation(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    // Built before the capture warm-up on purpose: the driver's constructor turns on the extraction
    // of the hidden states its draft reads, which is what the target graph looks like for the rest of
    // the session. Capturing the graph it actually runs beats capturing the one it briefly had.
    // dt:open.spec
    if (cfg.spec.uses_driver() && !init_draft_driver(o)) return false;

    // The wide verify batch belongs to the loop, not to a source: whoever drafted, the target is
    // handed 1 + draft_max positions in one decode. Allocated for any speculation, which is what
    // lets the n-gram source reuse the whole verify half without a draft context.
    if (cfg.spec.enabled()) {
        // One batch for the session, wide enough for the larger of its two roles.
        mtp_batch = llama_batch_init(std::max(cfg.n_batch, cfg.spec.draft_max + 1), /*embd*/ 0, /*n_seq_max*/ 1);
        mtp_batch_owned = true;
        draft_buf.reserve((size_t) cfg.spec.draft_max);
    }
    // The window a checkpoint is judged against is the attention's, and a memory with a recurrent
    // part reports that part's one position as its minimum, never the window's start: such a model
    // is judged as one without a window, as llama.cpp's server judges it. A windowed model with a
    // recurrent state otherwise never found a checkpoint it could restore.
    const bool recurrent_state = llama_model_is_recurrent(model.get()) || llama_model_is_hybrid(model.get());
    checkpoints.configure(cfg.ctx_checkpoints, cfg.checkpoint_min_step,
                          recurrent_state ? 0 : llama_model_n_swa(model.get()));
    checkpoints.set_position_map([this](int64_t n) { return kv.pos_at((size_t) n); });
    if (media) {
        media_batch = llama_batch_init(cfg.n_batch, /*embd*/ 0, /*n_seq_max*/ 1);
        media_batch_owned = true;
    }
    return true;
}

} // namespace bmoe
