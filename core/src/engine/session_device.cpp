// What a session holds on a device: the device expert cache and its commit charge, the experts
// staged in a backend's host buffer, and the prefill device.
#include "session_impl.h"
#include "../util/backend_procs.h"

namespace bmoe {

namespace {

// What a system with a commit limit keeps uncommitted beside what the session allocates to open: a run
// allocates after it opens (a driver's own buffers, the decode's), and a session that opened with
// 509 MiB to spare failed its first request (#759).
constexpr uint64_t k_commit_room_kept = 1ull << 30;
// The device allocation that asks whether the commit limit pays for device memory: large enough that
// the answer is not a matter of degree, read at half of it (as the planner's shared-memory probe is).
constexpr size_t k_commit_probe_bytes = 128ull << 20;
// A device had the room for an ask where its free memory covered what the ask needs there by this
// share more (1/16): an allocation is refused short of the last free byte.
constexpr uint64_t k_device_room_slack_div = 16;

} // namespace

// The streamed experts computed on the layers' device: the context is made again with llama.cpp's
// device-side expert cache, which uploads each routed expert from the host tensor the streamer has
// just filled. The tensors and the streamer are the model's and outlive the first context; the
// warm-up's KV went with it. Serial streaming only: the overlap hook waits inside the CPU's matmul,
// which no longer runs the experts.
bool Session::Impl::arm_device_cache(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    // dt:open.device-cache
    if (cfg.moe.overlap)
        return o.fail("{device-cache-mb} does not combine with {overlap}: the cache computes the experts on the "
                      "device, and {overlap} waits for them on the CPU. Turn one of them off.");
    if (prefill)
        return o.fail("{device-cache-mb} does not combine with {prefill-device}: the cache keeps the layers on "
                      "their device, and a prefill device moves them. Turn one of them off.");
    if (cfg.n_gpu_layers == 0) return o.fail("{device-cache-mb} needs layers on a device: set {gpu-layers} above 0");
    // The speculative driver holds both contexts, and both are made again: it goes first, and is
    // made again over the new ones.
    const bool had_driver = draft_driver != nullptr;
    draft_driver.reset();
    if (leave_lost_contexts())
        return o.fail("a compute backend stopped answering while the model opened: start the engine again");
    backend_sampler.detach();
    ctx_dft.reset();
    cache_fill.reset();
    ctx.reset();
    // What the first context left on the device once it is gone: the backend's pool, grown by the decodes
    // it ran (the device answer check's), keeps what it took. Read here, where nothing the session made
    // is on the device beyond the model, and kept for the plans after; this load's cache leaves it too.
    if (trials.pool_base_free >= 0)
        if (ggml_backend_dev_t dev = draft_rows_device(cfg)) {
            size_t free_b = 0, total_b = 0;
            ggml_backend_dev_memory(dev, &free_b, &total_b);
            trials.pool_residue = std::max<int64_t>(0, trials.pool_base_free - (int64_t) free_b);
            trials.result.device_pool_residue_mb = units::to_mib((double) trials.pool_residue);
            log_printf(LogLevel::Info, "device memory: %s kept %.0f MiB after the first context was freed",
                       ggml_backend_dev_name(dev), trials.result.device_pool_residue_mb);
        }
    device_cache_armed = true;
    if (!create_contexts(o)) return false;
    install_abort_callback();
    return !had_driver || init_draft_driver(o);
}

// Does the system's commit limit pay for this device's memory? Some drivers keep a backing store in
// system memory for every device allocation, so it counts against the commit limit while the
// system's free memory does not move: on Windows (WDDM) a cudaMalloc failed with 7 GB of the card
// free once the host had committed the rest (#759). Measured once, by allocating on the device and
// reading the commit left, never assumed from the platform; 0 where there is no commit limit.
double Session::Impl::commit_charge_of(ggml_backend_dev_t dev) {
    if (device_commit_charge >= 0.0) return device_commit_charge;
    device_commit_charge = 0.0;
    if (!dev) return 0.0;
    ggml_backend_buffer_type_t buft = ggml_backend_dev_buffer_type(dev);
    const uint64_t before = pio::mem_commit_left_bytes();
    if (!buft || before == 0) return 0.0;
    ggml_backend_buffer_t buf = ggml_backend_buft_alloc_buffer(buft, k_commit_probe_bytes);
    if (!buf) return 0.0;
    ggml_backend_buffer_clear(buf, 0); // a reservation the driver has not backed yet costs nothing
    const uint64_t after = pio::mem_commit_left_bytes();
    ggml_backend_buffer_free(buf);
    const uint64_t lost = before > after ? before - after : 0;
    device_commit_charge = lost >= k_commit_probe_bytes / 2 ? 1.0 : 0.0;
    log_printf(LogLevel::Info, "memory: %.0f MiB on %s took %.0f MiB of what the system can commit%s",
               units::to_mib((double) k_commit_probe_bytes), ggml_backend_dev_name(dev), units::to_mib((double) lost),
               device_commit_charge > 0.0 ? ": the device's memory counts against the commit limit" : "");
    return device_commit_charge;
}

// Which memory refused the ask just made, as far as the session can tell (llama.cpp says only that
// the context did not open). The host, only where both hold: the system refuses what it cannot
// commit, and the device had the room the ask needed there before it was made, what the first
// context took plus the cache. Everywhere else the device, the answer the retries were built for.
detail::ContextRefusal
Session::Impl::refusal_after(ggml_backend_dev_t dev, size_t device_free_before, size_t cache_bytes) {
    using detail::ContextRefusal;
    if (!dev || context_device_bytes == 0 || device_free_before == 0) return ContextRefusal::Device;
    if (pio::mem_commit_left_bytes() == 0) return ContextRefusal::Device;
    const uint64_t need = context_device_bytes + (uint64_t) cache_bytes;
    return (uint64_t) device_free_before >= need + need / k_device_room_slack_div ? ContextRefusal::Host
                                                                                  : ContextRefusal::Device;
}

// Lets go of the experts' host copy while the session opens, where the host refused the context:
// the expert tensors point at the file's mapping again (its pages read back from the file as they
// are touched), and the cache uploads from it as it does with no copy. False where there is none.
bool Session::Impl::release_expert_host_copy(const char * why) {
    if (expert_host_mapped.empty() || (!expert_host_buf && !expert_host_registered)) return false;
    size_t bytes = 0;
    for (const auto & [t, mapped] : expert_host_mapped) {
        bytes += ggml_nbytes(t);
        t->data = mapped;
    }
    expert_host_mapped.clear();
    expert_host_buf.reset();
    expert_host_registered.reset();
    if (cfg.trial.staging_side == 1) cfg.trial.staging_side = -1;
    log_printf(LogLevel::Warn,
               "expert host buffer: the %.0f MiB copy let go of (%s); the cache uploads from the "
               "file's mapping",
               units::to_mib((double) bytes), why);
    return true;
}

// The experts a device cache uploads from, copied into a buffer of the device backend's own host
// type (MoeStreamConfig::expert_host_buffer): the same bytes in the same layout, and the expert
// tensors pointed at the copy, as the streamer points them at its slots. The device is the one the
// plan named. A device with no host type of its own, or a copy that cannot be allocated, leaves the
// mapping where it is: the copy changes how fast a miss arrives, never what. It runs before the
// device cache is armed, whose context is made again without the callback the capture needs.
bool Session::Impl::stage_experts_in_host_buffer(Opening & o) {
    // The hook holds a slot per layer from the start; a capture is what binds them.
    const std::vector<LayerExperts> & seen = hook->captured();
    const bool captured_here = std::none_of(seen.begin(), seen.end(), [](const LayerExperts & L) { return L.bound; });
    if (captured_here && !capture_warmup(o)) return false;
    // No copy made: the cache uploads from the mapping, and a load timing the copy's side does not
    // time it (it would record the mapping's rate as the copy's).
    const auto without_copy = [&] {
        if (cfg.trial.staging_side == 1) cfg.trial.staging_side = -1;
        return true;
    };
    ggml_backend_dev_t dev = ggml_backend_dev_by_name(o.cfg.moe.expert_host_buffer.c_str());
    ggml_backend_buffer_type_t buft = dev ? ggml_backend_dev_host_buffer_type(dev) : nullptr;
    std::vector<ggml_tensor *> experts;
    for (const LayerExperts & L : hook->captured())
        for (const ExpertTensorRef & p : L.proj)
            if (p.tensor && std::find(experts.begin(), experts.end(), p.tensor) == experts.end())
                experts.push_back(p.tensor);
    if (!buft || experts.empty()) {
        log_printf(LogLevel::Warn, "expert host buffer: %s; the cache uploads from the file's mapping",
                   !dev    ? "no device of that name"
                   : !buft ? "the device's backend has no host memory of its own"
                           : "no expert tensor was found");
        return without_copy();
    }
    const size_t align = ggml_backend_buft_get_alignment(buft);
    size_t total = 0;
    for (ggml_tensor * t : experts)
        total += GGML_PAD(ggml_nbytes(t), align);
    // The copy goes onto every core the plan computes a prompt on: one thread copying out of the
    // mapping is bound by its own page faults (pio::copy_spans).
    const int copy_threads = std::max(o.cfg.n_threads, o.cfg.n_threads_batch);
    const auto spans_at = [&](uint8_t * base) {
        std::vector<pio::CopySpan> spans;
        size_t off = 0;
        for (ggml_tensor * t : experts) {
            spans.push_back({base + off, t->data, ggml_nbytes(t)});
            off += GGML_PAD(ggml_nbytes(t), align);
        }
        return spans;
    };
    // Each tensor's pages are handed back as soon as its copy is made, from the mapping and from the
    // system's cache of the file: the plan charged the experts once (choose_expert_staging), and that
    // has to hold while the copy is being made, not only after it. Copied whole first, the copy grew
    // at memory speed beside the pages it was read from; and unmapped alone, those pages stayed the
    // cache's, counted against a container's limit until the kernel reclaimed them, which it did not
    // do as fast as the copy grew. On a 62 GB model under a 42 GB limit the process was killed 7 GB
    // into the copy, three loads in four. Nothing reads those pages again, and a second copy (below)
    // only reads them back from the file. Aligned inward to whole pages, so a page shared with a
    // tensor still read through the mapping is never dropped (as dense_weights does for its copy).
    const GgufOffsets & file = o.meta().offsets;
    size_t handed_back = 0;
    const auto copy_handing_back = [&](const std::vector<pio::CopySpan> & spans) {
        const uintptr_t page = (uintptr_t) pio::vm_page();
        handed_back = 0;
        for (size_t i = 0; i < spans.size(); ++i) {
            const pio::CopySpan & span = spans[i];
            pio::copy_spans({span}, copy_threads);
            const uintptr_t a0 = ((uintptr_t) span.src + page - 1) & ~(page - 1);
            const uintptr_t a1 = ((uintptr_t) span.src + span.bytes) & ~(page - 1);
            if (a1 <= a0) continue;
            pio::vm_drop_file_pages((void *) a0, (size_t) (a1 - a0));
            handed_back += (size_t) (a1 - a0);
            const char * name = ggml_get_name(experts[i]);
            const auto off = file.off_by_name.find(name);
            const auto shard = file.file_by_name.find(name);
            if (off == file.off_by_name.end() || shard == file.file_by_name.end()) continue;
            if (shard->second < 0 || (size_t) shard->second >= file.shard_paths.size()) continue;
            pio::drop_file_cache_range(file.shard_paths[(size_t) shard->second].c_str(),
                                       off->second + (uint64_t) (a0 - (uintptr_t) span.src), (uint64_t) (a1 - a0));
        }
    };
    const auto point_at = [&](const std::vector<pio::CopySpan> & spans) {
        expert_host_mapped.clear();
        for (size_t i = 0; i < experts.size(); ++i) {
            expert_host_mapped.emplace_back(experts[i], experts[i]->data);
            experts[i]->data = spans[i].dst;
        }
    };
    const auto mib = [](size_t b) { return units::to_mib((double) b); };

    // Memory the session allocates itself, copied into on every core and then pinned by the device's
    // backend, where the backend offers that (ggml's generic "ggml_backend_register_host_buffer"
    // entry point; the front-ends enable it, frontend/backend_env.h). A backend allocating pinned
    // memory of its own does it a page at a time on one thread: on a rented 3090, 117 GB of
    // GLM-4.7's experts took 97 s to allocate and 2 s to copy, where touching ordinary memory on 16
    // threads and pinning it took 6 s every 32 GB. Where the backend has no such entry point, or
    // declines, the backend's own host memory below, as before.
    ggml_backend_reg_t reg = ggml_backend_dev_backend_reg(dev);
    using RegisterFn = bool (*)(void *, size_t);
    using UnregisterFn = void (*)(void *);
    const auto do_register =
        reg ? (RegisterFn) ggml_backend_reg_get_proc_address(reg, bmoe::procs::k_register_host_buffer) : nullptr;
    const auto do_unregister =
        reg ? (UnregisterFn) ggml_backend_reg_get_proc_address(reg, bmoe::procs::k_unregister_host_buffer) : nullptr;
    // Asked first on one page, so a backend that declines (its entry point off, as ggml's CUDA backend
    // is unless its environment enables it) costs no copy of the experts made for nothing.
    const auto pins = [&] {
        const size_t page = pio::vm_page();
        void * p = pio::vm_reserve(page);
        const bool ok = p && pio::vm_commit(p, page) && do_register(p, page);
        if (ok) do_unregister(p);
        if (p) pio::vm_release(p, page);
        return ok;
    };
    // A copy larger than the system can still give, or than a container still lets this process take,
    // is not made, whoever would allocate it: memory allocated here is committed only as the copy
    // writes it (pio::vm_reserve) and ends in the out-of-memory killer, and a backend's own allocation
    // is pinned as it is made, which a system short of memory answers no more gracefully. The cache
    // then uploads from the mapping, as it does with no copy. Where the room cannot be read, the
    // backend's own allocation answers, which fails rather than overcommits.
    const auto room = [] {
        uint64_t r = pio::mem_available_bytes();
        const uint64_t contained = pio::cgroup_memory_left();
        if (contained > 0 && (r == 0 || contained < r)) r = contained;
        return r;
    }();
    // dt:open.host-buffer.room
    if (room > 0 && (uint64_t) total > room) {
        log_printf(LogLevel::Warn,
                   "expert host buffer: %.0f MiB is more than the %.0f MiB the system can give; the cache uploads "
                   "from the file's mapping",
                   mib(total), mib((size_t) room));
        return without_copy();
    }
    // Where the system refuses what it cannot back (a commit limit), the copy is charged against it
    // as it is allocated, and so is the device cache the context allocates next, wherever the device's
    // driver keeps a backing store for its memory (measured: commit_charge_of). On a 32 GB laptop the
    // 9.7 GB copy left the cache's 5.8 GB and a 1.15 GB host buffer nothing to commit, with 7 GB of the
    // card free, and the session opened at the edge and crashed on its first request (#759). The
    // context already open is in what is left; the one made next replaces it.
    // dt:open.host-buffer.commit
    if (const uint64_t commit_left = pio::mem_commit_left_bytes()) {
        const uint64_t cache = (uint64_t) std::max(0, o.cfg.moe.device_cache_mb) << 20;
        const double charge = commit_charge_of(draft_rows_device(o.cfg));
        const uint64_t charged = (uint64_t) (charge * (double) cache);
        const uint64_t need = (uint64_t) total + charged + k_commit_room_kept;
        if (need > commit_left) {
            log_printf(LogLevel::Warn,
                       "expert host buffer: %.0f MiB, with the %.0f MiB the device cache commits beside it and "
                       "%.0f MiB kept for the run, is more than the %.0f MiB the system can still commit; the "
                       "cache uploads from the file's mapping",
                       mib(total), mib((size_t) charged), mib((size_t) k_commit_room_kept), mib((size_t) commit_left));
            return without_copy();
        }
    }
    const bool fits = room > 0;
    // Both entry points or neither: memory pinned that could not be unpinned would stay pinned once freed.
    // dt:open.host-buffer.register
    if (fits && do_register && do_unregister && pins()) {
        const size_t page = pio::vm_page();
        const size_t size = (total + page - 1) / page * page;
        // Said before it starts: a copy and a pin of this size take minutes on some drivers, and a log
        // that only reports them once done cannot tell a slow pin from a stuck one (#775).
        log_printf(LogLevel::Info, "expert host buffer: copying %.0f MiB of experts and pinning them for %s",
                   mib(total), ggml_backend_dev_name(dev));
        const auto t0 = clock_t_::now();
        void * p = pio::vm_reserve(size);
        if (p && pio::vm_commit(p, size)) {
            const std::vector<pio::CopySpan> spans = spans_at((uint8_t *) p);
            copy_handing_back(spans);
            const auto t_copied = clock_t_::now();
            if (do_register(p, size)) {
                auto held = std::make_unique<RegisteredHostMemory>();
                held->p = p;
                held->size = size;
                held->unregister = do_unregister;
                expert_host_registered = std::move(held);
                point_at(spans);
                log_printf(LogLevel::Info,
                           "expert host buffer: %zu expert tensors, %.0f MiB, copied and pinned for %s (%.1f s "
                           "copying, %.1f s pinning); %.0f MiB of the mapping handed back",
                           experts.size(), mib(total), ggml_backend_dev_name(dev), secs(t0, t_copied),
                           clock::seconds_since(t_copied), mib(handed_back));
                return true;
            }
        }
        // Pinning a page and not the whole copy is a driver's limit met only now; the copy is made again
        // into the backend's own memory, a few seconds against the minutes that allocation takes.
        if (p) pio::vm_release(p, size);
        log_printf(LogLevel::Warn,
                   "expert host buffer: %s did not pin the %.0f MiB allocated here; it allocates its own",
                   ggml_backend_dev_name(dev), mib(total));
    }

    log_printf(LogLevel::Info, "expert host buffer: allocating %.0f MiB of %s", mib(total),
               ggml_backend_buft_name(buft));
    const auto t_alloc = clock_t_::now();
    ggml_backend_buffer_t buf = ggml_backend_buft_alloc_buffer(buft, total);
    const auto t_copy = clock_t_::now();
    if (!buf) {
        log_printf(LogLevel::Warn,
                   "expert host buffer: %s could not allocate %.0f MiB; the cache uploads from the "
                   "file's mapping",
                   ggml_backend_buft_name(buft), mib(total));
        return without_copy();
    }
    const std::vector<pio::CopySpan> spans = spans_at((uint8_t *) ggml_backend_buffer_get_base(buf));
    copy_handing_back(spans);
    point_at(spans);
    expert_host_buf.reset(buf);
    log_printf(LogLevel::Info,
               "expert host buffer: %zu expert tensors, %.0f MiB, copied into %s (%.1f s allocating, %.1f s "
               "copying); %.0f MiB of the mapping handed back",
               experts.size(), mib(total), ggml_backend_buft_name(buft), secs(t_alloc, t_copy),
               clock::seconds_since(t_copy), mib(handed_back));
    return true;
}

// Open the prefill device on the loaded session; a best-effort device that will not open is undone.
bool Session::Impl::open_prefill_device(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    std::string perr;
    if (prefill->open(ctx.get(), vocab, *hook, cfg.prefill, cfg.moe, o.n_layer_streamed, perr)) return true;
    // dt:open.prefill.open
    if (!cfg.prefill.best_effort) return o.fail(perr);
    hand_back_prefill(perr);
    return true;
}

// Asked for as a speed-up, not as a condition: undo it and run on the CPU. Destroying the path
// hands every weight and the model state back to where the load put them, so what is left is the
// session a run without the flag would have had.
void Session::Impl::hand_back_prefill(const std::string & why) {
    log_printf(LogLevel::Warn, "%s; prefill stays on the CPU", why.c_str());
    hook->set_device_arena(nullptr);
    hook->count_device_nodes(false);
    prefill.reset();
    cfg.prefill.device.clear();
    clear_memory(ctx.get());
}

// Confirm the device on this model (PrefillDeviceConfig::verify): the same short prefill on the
// host and on the device, compared row by row. A device that fails is handed back exactly as one
// that failed to open. The two are timed and the times printed, but not judged: at this width the
// cold expert reads dominate, and a laptop iGPU measured faster here (6.5 s against 7.5) prefilled
// a 1015-token prompt 8% slower than the host.
bool Session::Impl::confirm_prefill_device(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    llama_context * c = ctx.get();
    std::string why;
    // At least as wide as the narrowest graph the device is handed, so what is confirmed is a
    // placement the device will actually see; bounded by what one graph may return.
    const int want = std::min({std::max(PrefillDeviceConfig::verify_tokens, cfg.prefill.min_tokens),
                               PrefillDeviceConfig::max_outputs, prefill_piece(this->cfg), cfg.n_ctx - 1});
    const int rows = std::min(want, PrefillDeviceConfig::verify_rows);
    double host_s = 0.0, dev_s = 0.0;
    detail::LogitAgreement cmp;
    // The sequence the whole-model answer check decodes too (device_answer.h): one text, one criterion.
    const std::vector<llama_token> probe = detail::answer_probe_tokens(vocab, want);
    // A check that cannot run is not a verdict: the device stays as the plan or the caller set it,
    // and the line below says it was not confirmed.
    std::string unchecked;
    if (probe.empty()) {
        unchecked = "the confirmation text does not tokenize";
    } else if (want < cfg.prefill.min_tokens) {
        unchecked = "no graph as wide as the narrowest the device is handed fits a confirmation";
    } else {
        llama_batch b = llama_batch_init(want, 0, 1);
        // The device computes every position; verify_rows spread positions come back to compare,
        // which keeps the output head's product narrow on the host (see verify_rows): all 64 rows
        // made a phone end the process at load.
        std::vector<int> at((size_t) rows);
        for (int r = 0; r < rows; ++r)
            at[(size_t) r] = (int) ((int64_t) (r + 1) * want / rows) - 1; // the last position included
        std::vector<float> host_logits((size_t) rows * (size_t) n_vocab);
        // 0 ran, 1 the device had no room, -1 the decode failed.
        auto pass = [&](bool device, bool keep, double & secs) -> int {
            // Two wide graphs of one shape in a row would let llama.cpp reuse the first for the
            // second although the weights moved between them, which crashes (the reason min_tokens
            // keeps the two placements' shapes apart). A one-token host graph between them breaks
            // the shape at the cost of one token.
            clear_memory(c);
            batch_fill(b, probe.data(), 1, 0, /*all_logits*/ false);
            if (decode_placed(c, b) != 0) return -1;
            clear_memory(c);
            const bool placed = place_prefill(device);
            if (device && !placed) return 1;
            batch_fill(b, probe.data(), want, 0, /*all_logits*/ false);
            for (int j : at)
                b.logits[j] = 1;
            hook->set_batch_phase(0);
            const auto t0 = std::chrono::steady_clock::now();
            const int rc = decode_placed(c, b);
            llama_synchronize(c);
            secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            place_prefill(false);
            if (rc != 0) return -1;
            if (keep)
                for (int r = 0; r < rows; ++r)
                    std::memcpy(host_logits.data() + (size_t) r * n_vocab, llama_get_logits_ith(c, at[(size_t) r]),
                                sizeof(float) * (size_t) n_vocab);
            return 0;
        };
        // The device first and untimed: its first graph pays for kernel compilation and the arena's
        // first fill, which a timed pass would charge to every prefill after it.
        double warm = 0.0;
        int rc = pass(true, false, warm);
        if (rc == 0) rc = pass(false, true, host_s);
        if (rc == 0) rc = pass(true, false, dev_s);
        if (rc == 1) {
            why = "the device had no room for the confirmation prefill";
        } else if (rc != 0) {
            why = "the confirmation prefill failed";
        } else {
            // Judged as every device check is (logit_agreement.h): the top token's agreement decides,
            // the distances are logged beside it.
            for (int r = 0; r < rows; ++r)
                cmp.add(host_logits.data() + (size_t) r * n_vocab, llama_get_logits_ith(c, at[(size_t) r]), n_vocab);
            if (!cmp.matches())
                why = "it picked the host's next token in " + std::to_string(cmp.same) + " of " + std::to_string(rows) +
                      " positions of a " + std::to_string(want) + "-token prefill: it does not compute this model";
        }
        llama_batch_free(b);
        clear_memory(c);
    }
    // dt:open.prefill.confirm
    if (!unchecked.empty()) {
        log_printf(LogLevel::Warn, "prefill-device %s not confirmed: %s; kept as set", cfg.prefill.device.c_str(),
                   unchecked.c_str());
        return true;
    }
    log_printf(LogLevel::Info,
               "prefill-device %s confirmation: %d tokens, %d compared, top token agrees %.0f%%, logit NMSE %.2e, "
               "KL mean %.4f max %.4f, host %.2f s, device %.2f s%s%s",
               cfg.prefill.device.c_str(), want, rows, cmp.agree() * 100.0, cmp.nmse(), cmp.kld, cmp.kld_max, host_s,
               dev_s, why.empty() ? "" : " - ", why.c_str());
    if (!why.empty()) {
        prefill_check_refused = true;
        const std::string perr = cfg.prefill.device + " is not kept as the prefill device: " + why;
        if (!cfg.prefill.best_effort) return o.fail(perr);
        hand_back_prefill(perr);
    }
    return true;
}

} // namespace bmoe
