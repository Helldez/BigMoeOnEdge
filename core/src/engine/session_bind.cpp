// Binding the streamer to the loaded model: expert offsets, dense weights, the mapping released,
// the traces armed, and the run described.
#include "session_impl.h"

namespace bmoe {

namespace {

// The names of the expert weight tensors the streamer rebinds. "Dense" is defined by subtraction —
// everything the model has that is NOT one of these — so both consumers below start by asking this
// same question, and used to answer it with their own copy of the same triple loop.
std::unordered_set<std::string> expert_tensor_names(const std::vector<LayerExperts> & layers) {
    std::unordered_set<std::string> names;
    for (const LayerExperts & L : layers) {
        if (!L.bound) continue;
        for (int p = 0; p < ExpertLayout::max_slots; ++p)
            if (L.proj[p].tensor) names.insert(L.proj[p].tensor->name);
    }
    return names;
}

// Each layer's bytes that the streamer does NOT manage: everything under blk.<il>. except the
// expert weight tensors it rebinds — attention, norms, the router, and any per-expert scale left
// mmap-resident. This is what the layer costs to page in, and it is a static property of the
// file: nothing about decoding changes it, which is why the route trace states it once in the
// static block instead of pretending to measure it per step.
std::vector<uint64_t>
dense_bytes_per_layer(const GgufOffsets & offs, const std::vector<LayerExperts> & layers, int n_layer) {
    const std::unordered_set<std::string> streamed = expert_tensor_names(layers);
    std::vector<uint64_t> out((size_t) std::max(0, n_layer), 0);
    for (const auto & kv : offs.size_by_name) {
        const int il = tensor_names::block_layer(kv.first.c_str());
        if (il < 0 || il >= n_layer || streamed.count(kv.first)) continue;
        out[(size_t) il] += kv.second;
    }
    return out;
}

} // namespace

// Give every captured expert tensor its place in the file, and check the layers agree on how many
// experts there are.
bool Session::Impl::bind_expert_offsets(Opening & o,
                                        const GgufOffsets & offs,
                                        std::vector<LayerExperts> & layers,
                                        int & n_expert) {
    int n_bound = 0;
    for (size_t il = 0; il < layers.size(); ++il) {
        LayerExperts & L = layers[il];
        // dt:open.stream.bind
        if (!L.bound) continue;
        // Half a layer on a device. The planner never places one (a pattern that moves part of a
        // layer's FFN brings all its experts to the host), so this is a placement given by hand, and
        // the streamer cannot serve it: the projections it would load with the host half are on the
        // device. Said in those terms, rather than as the missing tensor it would otherwise trip on.
        if (L.on_device)
            return o.fail("MoE layer " + std::to_string(il) +
                          " has its experts split between a device and the host, which streaming cannot "
                          "serve: in {tensor-overrides}, place all of blk." +
                          std::to_string(il) + "'s experts on one side (" +
                          tensor_names::expert_override_pattern((int) il) + " keeps them on the host)");
        ++n_bound;
        for (int p = 0; p < o.layout.n_slots; ++p) {
            ggml_tensor * t = L.proj[p].tensor;
            if (!t) return o.fail("captured MoE layer is missing expert tensor '" + o.layout.suffix[p] + "'");
            auto it = offs.off_by_name.find(t->name);
            if (it == offs.off_by_name.end()) return o.fail(std::string("no gguf offset for tensor ") + t->name);
            L.proj[p].file_off = it->second;
            L.proj[p].file_idx = offs.file_by_name.at(t->name); // same parse as the offset, so present
            const int ne2 = (int) t->ne[2];
            if (n_expert == 0)
                n_expert = ne2;
            else if (ne2 != n_expert)
                return o.fail(std::string("inconsistent expert count: tensor ") + t->name + " has " +
                              std::to_string(ne2) + ", expected " + std::to_string(n_expert));
        }
    }
    if (n_bound == 0) return o.fail("no MoE expert tensors captured — is this a MoE model?");
    return true;
}

// Hand the streamer the dense (non-expert) model weights: every captured weight leaf that IS
// a gguf tensor (dropping graph inputs and KV, which share the leaf shape) and is NOT one of
// the streamed experts. Called before init consumes `layers`. Anonymous/Pinned read these into
// their own buffers; every mode needs the list to hold back a tensor too large to be
// resident at all (qwen4exp's n-gram table), which must also leave the warm sweep and the
// residency sensor — see DenseWeights::hold_back_oversized.
//
// `unaccounted` receives the file tensors no policy owns, which decides release-mmap later.
void Session::Impl::hand_over_dense_weights(const SessionConfig & cfg,
                                            const GgufOffsets & offs,
                                            const std::vector<LayerExperts> & layers,
                                            std::vector<std::string> & unaccounted) {
    const std::unordered_set<std::string> expert_names = expert_tensor_names(layers);
    // The subset the graph only row-gathers, when the run asked for the row policy. Their
    // membership is the hook's verdict on what the graph did, and this is a filter over the
    // dense list rather than a second list, so a table cannot be both resident and streamed.
    // dt:open.stream.rows
    const std::unordered_set<std::string> row_names =
        cfg.moe.row_stream ? hook->row_gathered_weights() : std::unordered_set<std::string>();
    // Walk the captured OBJECTS, not the name map: a tied output head gives two tensors
    // one name over one file range, and a name-keyed walk would rebind only one of them
    // and leave the other reading the mmap for the life of the run. Twins are folded into
    // one entry's alias list so the bytes are still read and allocated exactly once.
    std::vector<DenseTensorRef> dense, rows;
    std::unordered_map<uint64_t, size_t> dense_at; // (shard, file offset) -> index in `dense`
    for (ggml_tensor * t : hook->captured_weight_objects()) {
        if (!t) continue;
        // A weight a device owns is not ours to move, for the reason the capture gives for experts:
        // the device computes from its own buffer, so a tensor pointed at host bytes it cannot see
        // reads nothing (Metal said "buffer is nil" and the run decoded '!'). Left out, it is also
        // unowned below, which keeps release-mmap from dropping a mapping a device may still read.
        if (tensor_place::in_device_memory(t)) continue;
        const std::string name = t->name;
        if (expert_names.count(name)) continue;
        // Only a weight the load left on the host is ours to re-home. A layer the first stage put
        // on a device keeps its dense tensors in that device's buffer - its own memory, or the file
        // mapping wrapped for it - and rebinding `data` onto a host allocation leaves the device
        // reading an address it never registered: garbage output on a unified-memory GPU, worse on
        // a discrete one. Asked of the buffer's device, so no backend is named.
        if (tensor_place::on_other_device(t)) continue;
        auto off = offs.off_by_name.find(name);
        auto sz = offs.size_by_name.find(name);
        if (off == offs.off_by_name.end() || sz == offs.size_by_name.end()) continue; // not a file tensor
        const int file_idx = offs.file_by_name.at(name);
        const uint64_t key = ((uint64_t) (uint32_t) file_idx << 48) ^ off->second;
        auto seen = dense_at.find(key);
        if (seen != dense_at.end()) {
            dense[seen->second].aliases.push_back(t);
            continue;
        }
        DenseTensorRef d;
        d.tensor = t;
        d.file_off = off->second;
        d.size = sz->second;
        d.file_idx = file_idx;
        dense_at.emplace(key, dense.size());
        dense.push_back(d);
        // A table with a twin is by definition also read some other way, so it cannot have
        // qualified as row-gathered; the guard costs nothing and keeps that coupling explicit.
        if (row_names.count(name)) rows.push_back(d);
    }
    for (const DenseTensorRef & d : dense)
        if (!d.aliases.empty())
            log_printf(LogLevel::Info, "'%s' is bound %zu times over one range (tied head) — all rebound",
                       d.tensor->name, d.aliases.size() + 1);
    // Every gguf tensor that is neither streamed nor in the dense list is one the capture
    // decode never touched. With speculation off that is a tensor llama.cpp did not even load
    // (load_mtp is off, so the MTP block stays in the file): nothing in this session can
    // reach it. With the MTP draft on, a second context builds a second graph, and a tensor
    // the capture missed may be one that graph reads, so the list then blocks release-mmap.
    // Only release-mmap reads this list, so only a run that asked for it pays to build it.
    if (cfg.moe.release_mmap) {
        std::unordered_set<std::string> owned;
        owned.reserve(dense.size());
        for (const DenseTensorRef & d : dense)
            if (d.tensor) owned.insert(d.tensor->name);
        for (const auto & kv : offs.off_by_name)
            if (!expert_names.count(kv.first) && !owned.count(kv.first)) unaccounted.push_back(kv.first);
    }
    const uint64_t row_budget = units::mib_to_bytes((uint64_t) std::max(0, cfg.moe.row_stream_mb));
    source.set_dense_tensors(std::move(dense));
    source.set_row_tensors(std::move(rows), row_budget);
}

// Drop the model file's mapping once nothing reads through it (core/src/io/mapping_release.h).
// Safety is decided here, not in the module, and it is decided by looking rather than by
// reasoning: the release is correct only while nothing still dereferences the mapping, so the
// engine asks the OS whether any weight the graph read still points inside it. That covers
// every residency policy at once — a dense set left mmap'd, a table held back as oversized,
// and the twin a tied output head creates, which carries the same name as the embedding table
// and which no name-based accounting can see.
//
// It is a check over the pointers the capture pass observed, not a proof about the ones it
// did not: a graph shape this session never built could hold another. That residue, plus the
// gguf tensors no policy owns once the MTP draft adds a second graph, is why the flag is
// opt-in rather than on by default.
void Session::Impl::release_mapping(const SessionConfig & cfg,
                                    const GgufOffsets & offs,
                                    const std::vector<std::string> & unaccounted) {
    // dt:open.stream.release
    if (!cfg.moe.release_mmap) return;
    std::vector<const void *> weight_addrs;
    weight_addrs.reserve(hook->captured_weight_objects().size());
    for (const ggml_tensor * t : hook->captured_weight_objects())
        if (t && t->data) weight_addrs.push_back(t->data);
    const size_t still_mapped = pio::addresses_in_file_mappings(offs.shard_paths, weight_addrs);
    if (still_mapped) {
        log_printf(LogLevel::Info, "release-mmap skipped: %zu weight(s) still read the model's mapping", still_mapped);
    } else if (!unaccounted.empty() && cfg.spec.is_mtp()) {
        log_printf(LogLevel::Info, "release-mmap skipped: %zu file tensor(s) no policy owns (first: %s)",
                   unaccounted.size(), unaccounted.front().c_str());
    } else {
        const pio::MappingReleaseReport r = pio::release_file_mappings(offs.shard_paths, &mapping_placeholders);
        // Lanes opened while the section was alive stay serialised against it even once it
        // is gone (measured: iobench S3 vs S4), so the readers are reopened after the release.
        if (r.supported && (r.views_unmapped || r.sections_closed) && !source.reopen_readers())
            log_printf(LogLevel::Warn, "release-mmap: reader reopen failed; reads stay serialised");
        if (r.supported) // POSIX has nothing to undo and says nothing
            log_printf(LogLevel::Info, "release-mmap: %d view(s) unmapped (%llu MiB), %d section(s) closed%s%s%s",
                       r.views_unmapped, (unsigned long long) (r.bytes >> 20), r.sections_closed,
                       r.plugs_missed ? ", handle slot not reclaimed" : "", r.error.empty() ? "" : "; ",
                       r.error.c_str());
    }
}

// The route trace's static block: the streamed span, its experts, and each layer's bytes.
void Session::Impl::arm_route_trace(Opening & o, int n_expert, std::vector<uint64_t> dense_bytes) {
    const SessionConfig & cfg = o.cfg;
    route_trace = o.route_trace;
    hook->set_trace(true);

    RouteTraceStatic st;
    st.model = cfg.model_path;
    st.arch = arch;
    // The streamed span, not the trunk: with speculation on, the MTP block is a layer the
    // streamer manages like any other, and a trace that stopped at the trunk would drop it.
    st.n_layer = o.n_layer_streamed;
    st.n_expert = n_expert;
    // The effective top-k: an override IS the applied width, otherwise the model's own.
    st.n_expert_used = cfg.n_expert_used;
    if (st.n_expert_used <= 0) {
        const GgufModelInfo & info = o.gguf();
        st.n_expert_used = info.ok ? info.n_expert_used : 0;
    }
    st.dense_bytes_per_layer = std::move(dense_bytes);
    st.expert_bytes_per_layer.resize((size_t) o.n_layer_streamed);
    for (int il = 0; il < o.n_layer_streamed; ++il)
        st.expert_bytes_per_layer[(size_t) il] = source.expert_bytes(il);
    o.route_trace->on_static(st);
}

// The routing record's static facts, in the streamer's own units: what the cache charges per expert of
// each block, and the top-k the routing runs at. The record itself fills during the first tokens.
void Session::Impl::arm_routing_record(Opening & o, int n_expert) {
    const SessionConfig & cfg = o.cfg;
    RoutingTrace shape;
    shape.n_layer = (uint32_t) o.n_layer_streamed;
    shape.n_expert = (uint32_t) n_expert;
    int k = cfg.n_expert_used;
    if (k <= 0) {
        const GgufModelInfo & info = o.gguf();
        k = info.ok ? info.n_expert_used : 0;
    }
    shape.n_expert_used = (uint32_t) std::max(0, k);
    // Sized from the file, not the streamer: the hook records every MoE layer's routing, and the
    // streamer knows only the layers it streams. A record sized by the streamer named no bytes for a
    // layer the plan put on a device, the reader refused the whole record, and the next load planned
    // with no hit curve.
    const GgufOffsets & offs = o.meta().offsets;
    shape.expert_bytes = expert_bytes_per_layer(o.layout, offs.extents, offs.size_by_name, o.n_layer_streamed);
    hook->set_routing_record(cfg.moe.routing_record_tokens, std::move(shape));
}

// The routing record of a run with no streamer: the hook records the routing nodes it sees until
// the record is full, each layer sized from the file as a streamed run's record is. Nothing is
// rebound and nothing is read.
bool Session::Impl::arm_unstreamed_record(Opening & o) {
    if (!capture_warmup(o)) return false;
    RoutingTrace shape;
    shape.n_layer = (uint32_t) o.n_layer_streamed;
    int k = o.cfg.n_expert_used;
    if (k <= 0) k = o.gguf().ok ? o.gguf().n_expert_used : 0;
    shape.n_expert_used = (uint32_t) std::max(0, k);
    shape.n_expert = o.gguf().ok ? (uint32_t) o.gguf().n_expert : 0;
    const GgufOffsets & offs = o.meta().offsets;
    const ExpertLayout layout = o.layout.ok ? o.layout : discover_expert_layout(offs.extents, o.gguf().n_expert);
    shape.expert_bytes = expert_bytes_per_layer(layout, offs.extents, offs.size_by_name, o.n_layer_streamed);
    hook->set_routing_record(o.cfg.moe.routing_record_tokens, std::move(shape));
    return true;
}

// Everything streaming adds to a loaded model: capture the expert tensors, place them in the file,
// hand the dense weights and the row tables to their policies, start the expert source, and arm
// what watches it. Ends with the warm-up's KV discarded.
bool Session::Impl::bind_streaming(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    if (!capture_warmup(o)) return false;

    const GgufOffsets & offs = o.meta().offsets;
    if (!offs.ok) return o.fail("cannot read gguf offsets: " + cfg.model_path);

    std::vector<LayerExperts> layers = hook->captured();
    int n_expert = 0;
    if (!bind_expert_offsets(o, offs, layers, n_expert)) return false;

    // Computed before init consumes `layers`: the dense split needs the captured expert
    // tensor names and the gguf sizes together.
    std::vector<uint64_t> dense_bytes;
    if (o.route_trace) dense_bytes = dense_bytes_per_layer(offs, layers, o.n_layer_streamed);

    std::vector<std::string> unaccounted; // file tensors no policy owns; decides release-mmap below
    hand_over_dense_weights(cfg, offs, layers, unaccounted);

    if (prefill) prefill->keep_stream_layout(layers, offs.shard_paths);
    if (prefill && cfg.prefill.slots_on_demand) prefill->share_memory_with(&source);
    if (prefill) prefill->read_experts_from(&source);
    if (!source.init(offs.shard_paths, n_expert, std::move(layers), cfg.moe))
        return o.fail("expert stream source init failed");
    source.set_pin_floor(source.worst_cycle_bytes(n_expert_used));
    source.set_top_k(n_expert_used);
    hook->set_source(&source);
    // The row policy exists only once dense_.init has taken the tables over; null means nothing
    // qualified or the takeover declined, and the hook then costs exactly nothing per node.
    hook->set_row_source(source.row_source());

    release_mapping(cfg, offs, unaccounted);
    // llama.cpp asks for the whole mapping to be read ahead at load (init_mappings prefetches every
    // non-lazy range), so the model files fill the system's page cache with bytes this run reads
    // otherwise: the experts through the streamer's direct reads, the dense set from its own copy, the
    // tables row by row. Left there, the kernel under pressure swapped the expert cache out beside
    // them, and the cache brake then halved it twice (a 30 GiB box with swap, a two-shard model:
    // 23 GB of one shard and 21 GB of the other cached at load). Only where the dense set is held
    // apart from the mapping; under `mmap` the page cache IS the dense set.
    // dt:open.stream.drop-page-cache
    if (cfg.moe.dense_weights == DenseWeightsMode::Anonymous || cfg.moe.dense_weights == DenseWeightsMode::Pinned) {
        for (const std::string & path : offs.shard_paths)
            pio::drop_file_cache(path.c_str());
        log_printf(LogLevel::Info, "page cache: the model files' read-ahead handed back (%zu file(s))",
                   offs.shard_paths.size());
    }

    if (o.route_trace) arm_route_trace(o, n_expert, std::move(dense_bytes));
    arm_routing_record(o, n_expert);

    if (o.io_trace) {
        io_trace = o.io_trace;
        source.set_io_trace(true);
    }

    // dt:open.stream.overlap-hook
    if (cfg.moe.overlap && !source.enable_overlap_hook())
        return o.fail("{overlap} needs the expert-ready hook of the bmoe llama.cpp fork, and the CPU backend "
                      "loaded here does not expose it: turn {overlap} off (docs/seam.md)");

    return true;
}

// Decode traces. Outside the streaming step on purpose: the compute trace measures the graph,
// which exists with or without the streamer, so a dense mmap baseline can be traced and
// compared. The I/O trace was armed by bind_streaming (it needs the source) and only reports here.
void Session::Impl::arm_decode_traces(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    if (!o.compute_trace && !io_trace) return;
    DecodeTraceStatic st;
    st.model = cfg.model_path;
    st.arch = arch;
    st.n_layer = n_layer;
    st.n_threads = cfg.n_threads;
    st.io_threads = cfg.moe.enabled ? cfg.moe.io_threads : 0;
    st.o_direct = cfg.moe.enabled && source.stats().o_direct; // the open's outcome, not the request
    st.overlap = cfg.moe.enabled && cfg.moe.overlap;
    if (o.compute_trace) {
        compute_trace = o.compute_trace;
        hook->set_compute_trace(true, compute_trace->layers_only());
        o.compute_trace->on_static(st);
    }
    if (io_trace) io_trace->on_static(st);
}

// What this session IS, for any metrics sink that will describe what it DOES. Built here, where
// every fact is resolved: cache_mb in particular is what the streamer settled on, which under
// auto-sizing is a number no flag ever mentioned. Then the effective routing width.
void Session::Impl::describe_run(Opening & o) {
    const SessionConfig & cfg = o.cfg;
    {
        RunInfo & ri = info;
        const std::string & p = cfg.model_path;
        const size_t slash = p.find_last_of("/\\");
        ri.model = slash == std::string::npos ? p : p.substr(slash + 1);
        ri.arch = arch;
        ri.n_layer = n_layer;
        ri.engine_version = version();
        ri.n_threads = cfg.n_threads;
        ri.n_ctx = cfg.n_ctx;
        // The width the context was opened with, never the 0 that left it to the default.
        ri.n_ubatch = ctx ? (int) llama_n_ubatch(ctx.get()) : cfg.n_ubatch;
        ri.cache_type_k = kv_cache_type_name(this->cfg.cache_type_k); // what was allocated, after any fallback
        ri.cache_type_v = kv_cache_type_name(this->cfg.cache_type_v);
        ri.chatml = cfg.chatml;
        ri.compute_trace_layers = compute_trace && compute_trace->layers_only();
        ri.spec = cfg.spec.source_name();
        ri.spec_draft_max = cfg.spec.enabled() ? cfg.spec.draft_max : 0;
        ri.mtp_p_min = cfg.spec.uses_driver() ? cfg.spec.draft_p_min : 0.0f;
        ri.ngram_min_match = cfg.spec.is_ngram() ? cfg.spec.ngram_min_match : 0;
        ri.temp = cfg.sampling.temp;
        ri.top_k = cfg.sampling.top_k;
        ri.top_p = cfg.sampling.top_p;
        ri.seed = cfg.sampling.seed;
        ri.repeat_penalty = cfg.sampling.repeat_penalty;
        ri.frequency_penalty = cfg.sampling.frequency_penalty;
        ri.presence_penalty = cfg.sampling.presence_penalty;
        ri.repeat_last_n = cfg.sampling.penalty_last_n;
        ri.moe_stream = cfg.moe.enabled;
        ri.cache_auto = cfg.moe.cache_auto;
        ri.cache_floor_mb = cfg.moe.cache_floor_mb;
        ri.cache_ceil_mb = cfg.moe.cache_ceil_mb;
        ri.force_cache = cfg.moe.force_cache;
        ri.load_all = cfg.moe.enabled && cfg.moe.load_all;
        ri.io_threads = cfg.moe.enabled ? cfg.moe.io_threads : 0;
        ri.overlap = cfg.moe.enabled && cfg.moe.overlap;
        ri.io_two_wave = cfg.moe.enabled && cfg.moe.io_two_wave;
        ri.prefetch_layers = cfg.moe.enabled ? cfg.moe.prefetch_layers : 0;
        ri.route_ahead = cfg.moe.enabled ? cfg.moe.route_ahead : 0;
        ri.predict_prefetch = cfg.moe.enabled && cfg.moe.predict_prefetch;
        ri.predict_log = cfg.moe.enabled && cfg.moe.predict_log;
        ri.predict_spec_max = cfg.moe.enabled ? cfg.moe.predict_spec_max : 0;
        ri.prefetch_sync = cfg.moe.enabled && cfg.moe.prefetch_sync;
        ri.drop_cold_frac = cfg.moe.enabled ? cfg.moe.drop_cold_frac : 0.0f;
        ri.drop_renorm = cfg.moe.drop_renorm;
        ri.drop_prefill = cfg.moe.drop_prefill;
        ri.substitute_lambda = cfg.moe.enabled ? cfg.moe.substitute_lambda : 0.0f;
        // What the load ended up with, not what was asked: a refused pin leaves the set copied.
        ri.dense_weights =
            dense_weights_mode_name(cfg.moe.enabled ? source.dense_weights_mode() : cfg.moe.dense_weights);
        if (cfg.moe.enabled) {
            const IExpertSource::Stats st = source.stats();
            ri.cache_mb = (int) units::bytes_to_mib(st.cache_budget_bytes);
            // o_direct from the same sample: whether the shard readers actually got cache bypass
            // (O_DIRECT honoured, or F_NOCACHE applied on Apple), never what the flag asked for.
            ri.o_direct = st.o_direct;
        }
        // The EFFECTIVE top-k: an override IS the applied width, otherwise the model's own. Same
        // resolution the route trace does, and worth a header read — a run whose top-k is unknown
        // cannot be compared against one whose top-k differs, which is most of the point.
        ri.n_expert_used = n_expert_used;
        const GgufModelInfo & mi = o.gguf();
        if (mi.ok) ri.n_expert = mi.n_expert;
        // Last, because it needs both numbers above: the budget the streamer settled on and the
        // width that was actually applied. Rounded UP — a cycle reported as smaller than it is
        // would put a budget on the wrong side of the cliff in exactly the borderline case.
        ri.cache_cycle_mb = (int) ((source.worst_cycle_bytes(ri.n_expert_used) + units::kMiB - 1) / units::kMiB);
    }
}

} // namespace bmoe
