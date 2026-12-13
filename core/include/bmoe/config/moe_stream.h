// The expert streamer's knobs: the cache, its reads, the dense weights' policy and the lossy
// opt-ins (bmoe/config.h is the umbrella).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bmoe {

// How the dense (non-expert) model weights are kept resident. See MoeStreamConfig::dense_weights and
// core/src/moe/dense_weights.h. Ordered cheapest-effort first.
enum class DenseWeightsMode {
    Mmap,      // leave mmap'd, no help (the A/B baseline)
    Warmed,    // mmap'd, but page-cached once at load
    Anonymous, // read via O_DIRECT into our own anon buffers and rebind (swaps to zram, not flash)
    Pinned,    // as Anonymous, but into reclaim-exempt memory the kernel may not take back
               // (pio::pinned_alloc: a dma-buf on Android, wired memory on Darwin). Init fails where
               // the platform has no such store, so an A/B against Anonymous can never silently
               // compare a mode to itself; a store that runs out part way falls back per tensor
               // and says how much, loudly.
};

// Stable lowercase spelling ("mmap", "warm", "anon", "pinned"), shared by the flag, the plan and the
// telemetry.
const char * dense_weights_mode_name(DenseWeightsMode m);

// Whether route-ahead's prediction scores against an int8 mirror of the router gates or their own
// float weights (MoeStreamConfig::gate_mirror). Both rank the same experts to within an int8 step;
// they differ in cost, and which is cheaper is a property of the machine, so neither is a default.
enum class GateMirror {
    Auto, // timed at load (or by --auto's probe) on the model's own gate shape; the faster path wins
    On,   // the int8 mirror: a quarter of the bytes, plus quantizing the activation per call
    Off,  // the gate's own weights
};

// MoE expert-selective streaming knobs.
struct MoeStreamConfig {
    bool enabled = false; // turn streaming on; init fails fast if the model is not MoE

    // LRU expert cache budget, in MiB. 0 disables the cache (experts are re-read from
    // flash every token via three shared slots). Measured pathology: a budget below one
    // token's working set thrashes (evict + re-read, zero hits) and is SLOWER than off,
    // so validate() rejects the 1..cache_min_mb-1 band unless force_cache is set.
    int cache_mb = 0;

    // Size the cache from the device instead of a fixed cache_mb: once at init the budget is set to
    // (available RAM − cache_floor_mb), clamped to [cache_min_mb, total expert bytes], and then held
    // for the whole run. One shot, not a control loop — it spares the caller a hand-tuned number on a
    // device whose free RAM it cannot know in advance; it does not chase memory pressure afterwards.
    // Mutually exclusive with an explicit cache_mb > 0. See docs/cache-sizing.md.
    bool cache_auto = false;

    // Experts COMPUTED on a device, from a cache of them in its memory, in MiB; 0 is off. The
    // layers go to the device and their experts stay in this streamer's host memory, and llama.cpp's
    // device-side expert cache (llama_context_params::moe_cache_size) uploads a routed expert into
    // its slots from where the streamer put it. On a device that shares the host's memory the upload
    // is a copy within one pool; elsewhere it crosses the device's link. See docs/backends.md.
    int device_cache_mb = 0;
    // What that cache leaves free on its device beyond every buffer a context accounts for, in MiB: the
    // memory the backend keeps after a context is freed (its allocation pool), which a later allocation
    // of the run then finds missing. Set by the plan from what an earlier load measured
    // (MeasuredKnobs::device_pool_residue_mb); where the session measures more on this load it leaves
    // the difference too. 0 leaves nothing beyond the accounted buffers.
    int device_cache_headroom_mb = 0;
    // Where that cache's misses are uploaded FROM, for experts resident on the host: a copy of them in
    // a buffer of the device's own host buffer type (ggml_backend_dev_host_buffer_type) instead of the
    // file's mapping, the same bytes in the same layout, the expert tensors pointed at it as the
    // streamer points them at its slots. The backend's host memory reaches its device faster where it
    // can be locked; a device with no such type keeps the mapping. The device's name (as
    // ggml_backend_dev_name gives it), empty for off: the planner names the device it measured the
    // gain on, where the host holds the copy.
    std::string expert_host_buffer;
    // The share of that cache's misses COMPUTED ON THE HOST, from the host's copy of the expert, instead
    // of uploaded to the device, once the cache is full (llama_context_params::moe_cache_cpu_share). 0
    // uploads every miss. Above it the device and the host each compute part of a layer's experts and
    // llama.cpp adds the two halves, so the link carries fewer experts while the cores, idle otherwise
    // with every expert on the device, compute the rest; below 1, the misses still uploaded keep the
    // cache learning which experts are hot. The planner prices it from the measured rates
    // (docs/hardware-planning.md). Needs device_cache_mb.
    float device_cache_cpu_share = 0.0f;
    // How that cache's misses reach it, all lossless (the gates compare each with the plain upload):
    // - fill lanes: where the host writes the device's memory in place (unified memory: the backend
    //   exports ggml_backend_buffer_get_host_base), the misses are read from the file straight into
    //   the cache's slots by this many reader lanes, instead of copied from the mapping. 0 copies
    //   from the mapping.
    int device_cache_fill_lanes = 0;
    // - debug: every fill started in the background (the read-ahead) first fills its slot with
    //   ones and waits this long before it reads, so a lookup that reads a slot before its fill
    //   lands computes garbage, and the gates catch it (G25h). 0 is off; never for a real run.
    int device_cache_fill_delay_us = 0;
    static constexpr int device_cache_fill_delay_us_max = 1000000;
    // - read-ahead: the next layer's router, applied to this layer's input, names this many experts
    //   per token that are filled while this layer computes. 0 is off.
    int device_cache_read_ahead = 0;
    // EXPERIMENTAL: the device cache lives in the compute buffer past what small batches use, and a prompt's
    // wide passes take that memory while they run; the cache empties before each and refills from the
    // misses after (llama_context_params::moe_cache_lend). One reservation serves the prompt and the
    // answer. Needs device_cache_mb and no CPU share.
    bool device_cache_lend = false;
    // - warm: at load the cache is filled with the experts the model's own routing record decoded most
    //   often, hottest first, up to its slots, on the same path its misses take (uploaded to a card,
    //   read from the file into the slots where the host writes them in place). A short session's
    //   misses are then the experts the record never decoded, not first touches. The plan sets it where
    //   the record says the cold misses are first touches and the fill costs no more than they would
    //   (choose_cache_warm); without the record's list there is nothing to warm with.
    bool device_cache_warm = false;
    // The experts it warms with, (layer << 16) | expert, hottest first: the plan's, from the record
    // (ModelProfile::hottest), never a parameter.
    std::shared_ptr<const std::vector<uint32_t>> device_cache_warm_experts;
    int cache_floor_mb = 1536; // RAM to leave free for the rest of the system when auto-sizing
    int cache_ceil_mb = 0;     // upper bound on the auto budget in MiB (0 = cap only at the full
                               // expert-set size); useful to keep the cache from taking all the
                               // headroom when the marginal hit-rate gain no longer justifies the RAM

    // Parallel expert-slice read lanes (incl. the calling thread). 1 = serial baseline.
    // Clamped to [1, io_threads_max]. 4 is the measured sweet spot on UFS4 phones.
    int io_threads = 4;

    bool o_direct = true;     // bypass the page cache (O_DIRECT / FILE_FLAG_NO_BUFFERING)
    bool load_all = false;    // debug/A-B: load ALL experts each token (full-sweep baseline)
    bool force_cache = false; // allow a cache_mb in the pathological band (tests/experiments)

    // Keep cached experts in RAM where the platform lets a process say so (pio::vm_pin). Quantized
    // weights barely compress, so a kernel that answers pressure by compressing anonymous memory
    // spends RAM holding the cache badly and every hit then pays a decompression: on a 16 GB
    // unified-memory desktop that was 2 GB/s of compression during decode and a third of the
    // decode rate. Where pinning is refused the cache is ordinary memory, as it always was.
    bool cache_pin = true;

    // What a lock refused PART WAY does. Off, pinning ends there and the cache keeps its budget as
    // ordinary memory - right wherever losing a page is cheap to recover, and the only safe
    // default, since the engine cannot tell what a reclaim costs here. On, the budget steps down
    // to what the platform grants and pinning continues: right where reclaim compresses, because
    // there a cache that turns over replaces its locked slices with ones the machine squeezes
    // (measured in docs/hardware-planning.md). The planner arms it exactly when it sized the cache to
    // the lockable total; a hand-set budget is never shrunk unasked.
    bool cache_pin_fit = false;

    // Let the system DROP cached experts under memory pressure instead of writing anything to the
    // drive. Anonymous memory that pressure reaches is swapped (a write to flash), and a pinned
    // cache makes the kernel swap every other process instead (docs/cache-sizing.md). An entry no
    // layer used in the last pass is offered to the kernel (purgeable / MADV_FREE / Offer), which
    // reclaims it before it compresses or swaps anything; a hit on a dropped entry reads it again,
    // from flash, which reads only. Supersedes cache_pin where the platform supports it: a locked
    // page cannot be dropped, and locking is what pushed everything else out.
    bool cache_discard = true;
    // Debug: drop an offered entry just before a lookup takes it back, as if pressure had taken it,
    // so every such lookup pays the re-read on zeroed memory. What the byte-identity gate runs.
    bool cache_discard_drop = false;

    // Halve the expert cache when the system takes it back mid-run: a token whose compute stalls
    // against this machine's own reference, confirmed by a sample of the cache's pages that are no
    // longer in RAM. Shrinks only, never under one token's cycle, and never grows back within the run
    // (docs/pressure.md is why). Inert wherever nothing presses on memory.
    bool cache_brake = true;

    // Which cached expert the budget evicts. 0: the least recently used (LRU). Above 0: the one
    // with the least decayed frequency, every use counting half as much after this many tokens
    // (ties go to the least recently used). Below one token's working set (the plan's
    // token_cycle_bytes) LRU is a cyclic scan that evicts exactly what the next token needs and hits
    // 0%; a short half-life keeps the experts the recent tokens shared instead. Half-life 8 read fewer
    // bytes than LRU on every replayed routing but at exactly one cycle, and longer ones lost to it
    // above the cycle (docs/cache-sizing.md has the replays and the engine's runs). Lossless: only what
    // stays in RAM changes. The planner's replay (bmoe/routing.h) uses the same policy.
    static constexpr int cache_freq_half_life_default = 8;
    int cache_freq_half_life = cache_freq_half_life_default;

    // Admit a prefill's misses at the cold end of the cache instead of the hot one. A wide graph
    // touches nearly every expert of a layer, so admitting its misses hot is a cyclic scan: each
    // ubatch evicts what the next one needs (prefill hit 1-5%). Entered cold, a miss is still
    // resident for its own layer but is the first victim, and what the cache held before the prompt
    // survives to serve the next ubatch: half the bytes read over a CPU prefill, the decode unchanged
    // (docs/cache-sizing.md). A graph is wide from `prefill_cold_min_tokens` tokens; a speculative
    // verify window is far narrower and admits hot. Lossless: only what stays in RAM changes.
    bool cache_prefill_cold = true;
    static constexpr int prefill_cold_min_tokens = 32;

    // Overlap async expert reads with FFN compute instead of blocking on them: load_layer()
    // publishes the reads and returns immediately, and the CPU mul_mat_id kernel blocks per
    // expert (via the fork's expert-ready hook) only if that expert's slice is not yet in.
    // Requires the Helldez/llama.cpp fork submodule (the hook); run() fails fast otherwise.
    bool overlap = false;

    // Two-wave batch publish (#118). A layer's read batch normally becomes visible to the I/O
    // lanes only after ALL of its staging finished — up to three page-commit syscalls per cold
    // expert sitting in front of the first byte of I/O, on the latency-to-first-slice path the
    // sidecar refutation identified as the binding constraint. With this on, the jobs of the
    // first projection (the one mul_mat_id blocks on first) are committed and published
    // immediately, and the remaining projections are committed and appended while the lanes
    // already read. Overlap + LRU cache only. Default off pending the on-device A/B.
    bool io_two_wave = false;

    // Temporal prefetch: while a token computes layer l, speculatively read on the idle I/O
    // lanes the experts the PREVIOUS token routed at layers l+1..l+prefetch_layers, betting on
    // the strong temporal locality of routing. A correct guess turns the next layer's read into
    // a cache hit; a wrong guess only wastes a read. 0 disables it. Needs the LRU cache on —
    // a fixed cache_mb or cache_auto (speculative slices land in the per-layer cache buffers),
    // so validate() rejects it when both are off. See docs/prefetch.md.
    int prefetch_layers = 0;

    // How many tokens of this model's routing the session keeps for the planner: the experts each
    // MoE layer asks the cache for, for the first N decoded tokens and the last N of the prompt
    // before them (Session::routing_record). A front-end that keeps the record hands it to the next
    // --auto plan of the same file, which then prices the cache on the hit rate this model's routing
    // actually gets at every size instead of a linear credit (bmoe/routing.h). It asks the graph for
    // nothing - the ids are gathered on every routing anyway - and stops by itself; 0 records nothing.
    // Lossless: it changes no output.
    int routing_record_tokens = 256;
    // Record the routing on a run that does not stream as well. With no streamer the routing nodes
    // are not otherwise observed, so recording them costs one barrier per MoE layer per token until
    // the record is full, and nothing after. The planner sets it where the run does not stream, the
    // front-end keeps records and the model has none of its own yet (choose_record_unstreamed): the
    // record prices the cache and a draft's verify; off, an unstreamed run records nothing.
    bool record_unstreamed = false;

    // How the dense (non-expert) weights are treated. The streamer only rebinds experts; the rest —
    // gguf header/metadata, embeddings, attention, norms, lm_head — is handled by one of three
    // policies (see core/src/moe/dense_weights.h):
    //   Mmap      leave them mmap'd; the kernel serves and reclaims them (a >RAM model then demand-
    //             faults them 4 KiB at a time inside the first decodes — the slow-start this exists
    //             to address). The A/B baseline.
    //   Warmed    leave them mmap'd, but page-cache them once at load with a sequential sweep, so the
    //             first decodes do not fault them in. Moves the cost into load_seconds. Best when the
    //             model fits in RAM.
    //   Anonymous (default) read them once via O_DIRECT into our own anon buffers and rebind the
    //             tensors, so a reclaim swaps them to zram (fast) instead of dropping them to a 4 KiB
    //             flash refault. The measured win on a model actively losing its dense set to reclaim,
    //             and the policy the Android app ships by default — the CLI matches it here.
    DenseWeightsMode dense_weights = DenseWeightsMode::Anonymous;

    // ── row-gathered dense tables served from flash (see bmoe/row_source.h) ──────────
    // A dense weight the graph only ever GATHERS ROWS from — a token embedding table is the pure
    // case — is resident for nothing: one row of it is read per decoded token and the rest of the
    // hundreds of MiB sits in RAM the expert cache is competing for. With this on, such a table is
    // bound to reserved address space and only the rows the graph asks for are pulled from flash,
    // inside a bounded window.
    //
    // WHICH tables qualify is decided by the graph at capture time and by nothing else: every
    // reference to the tensor must be a row gather with a readable index. No architecture, tensor
    // name or size threshold appears in the rule, so a model whose embeddings are also used as the
    // output head simply never qualifies, on any architecture, without a special case for it.
    //
    // Off by default: it trades residency for a read per gather miss, and which way that trade goes
    // is a measurement per device class, not a foregone conclusion.
    bool row_stream = false;
    int row_stream_mb = 64; // resident window across all row-streamed tables, in MiB

    // ── tables the plan leaves mapped ─────────────────────────────────────────────────
    // Tensor names the hardware planner priced as left mapped: the graph gathers rows from them,
    // so a resident copy buys bytes nothing reads. Under Anonymous/Pinned they stay mapped, as a
    // tensor too large to hold does; every other mode is unchanged. The names are read off the
    // file by the planner's own grouping, never written here. Why it matters: a per-layer table that
    // "fits" by the kernel's count was copied beside the expert cache and the run was killed
    // (docs/hardware-planning.md).
    std::vector<std::string> dense_mapped;

    // ── release the model file's mapping after load (Windows) ─────────────────────────
    // llama.cpp keeps the gguf mapped for the model's lifetime, and on Windows a live section of
    // the file serialises the streamer's concurrent unbuffered reads: four lanes deliver one
    // lane's throughput (measured; see core/src/io/mapping_release.h). With this on, once nothing
    // reads through the mapping any more (dense weights copied out under anon/pinned, every file
    // tensor either streamed, copied or row-served) the engine unmaps the file and closes its
    // section. On POSIX the mapping is munmap'd the same way; Android was measured not to serialise
    // reads, so there the gain is smaller and of a different kind (see docs/moe-streaming.md).
    //
    // Opt-in, and it must stay opt-in until the safety question has a positive answer rather than a
    // blacklist. The release is correct only while nothing still dereferences the mapping, and
    // llama.cpp exposes no way to enumerate a loaded model's tensors and prove that. The session
    // declines on every shape where a surviving pointer is KNOWN — a dense policy that keeps the
    // weights mmap'd, a tied output head, an unowned tensor under the MTP draft — but a future
    // architecture can invent another one. See Session::open.
    bool release_mmap = false;

    // ── cache-aware expert dropping (lossy; opt-in) ──────────────────────────────────
    // Skip a routed expert when it is a cache MISS *and* the router weighted it below
    // drop_cold_frac × (1 / n_expert_used) — i.e. below that fraction of the uniform share a
    // top-k routing would give each expert. 0 (the default) disables it and the engine is
    // bit-exact as before.
    //
    // The asymmetry is the whole idea: an expert already resident costs no flash read, so it
    // always runs however small its weight. Quality is spent only where it buys I/O. Because
    // the largest weight in a routing is always >= the uniform share, a frac of 1.0 can never
    // empty a routing; validate() rejects anything above it, and the implementation additionally pins the
    // top-weighted expert so no cell is ever left with nothing to compute.
    //
    // This changes the output — it is a quality/throughput trade like n_expert_used, not an
    // optimisation. Unlike n_expert_used it is *state-dependent*: the same prompt can decode
    // differently depending on what the cache happened to hold, so a run is no longer
    // reproducible token-for-token. See docs/expert-dropping.md.
    float drop_cold_frac = 0.0f;

    // Rescale the surviving weights so the routing still sums to what it did before the drop.
    // Without it the layer's expert output is systematically scaled down by the discarded mass
    // (~10% at frac 1.0), which perturbs the residual stream more than the missing expert does.
    bool drop_renorm = true;

    // Apply dropping during prefill too. Off by default and deliberately so: the cache is cold
    // there, so nearly every expert is a miss and the same threshold discards ~4x the weight
    // mass it does in decode (measured; see docs/expert-dropping.md). Prefill is also
    // compute-bound, so there is little to win.
    bool drop_prefill = false;

    // ── cache-aware substitution (lossy; opt-in) ─────────────────────────────────────
    // Dropping decides whether to PAY for a missing expert. This decides whether to NEED one:
    // before a routing is committed, every expert's router score is raised by
    // substitute_lambda × (this token's score range) if that expert is already resident, and the
    // top-k is taken again. A resident expert therefore wins a slot only when it was within that
    // margin of the one it displaces — a confident routing is untouched, a near-tie resolves
    // toward RAM.
    //
    // The margin is a fraction of the RANGE, so one value means the same thing whatever scale a
    // model's router scores live on: no per-model constant, and no calibration state. The weights
    // are not touched: the graph applies whatever the router itself gives the selected experts.
    //
    // It runs the same NUMBER of experts, just cheaper ones. It is still lossy — they are not the
    // experts the router asked for — and, like dropping, state-dependent. 0 (the default) disables
    // it and the engine is bit-exact as before. Decode only; needs a live cache to report
    // residency. See docs/cache-aware-substitution.md.
    float substitute_lambda = 0.0f;

    // Diagnostics: measure how predictable the routing is, without acting on it. For every decoded
    // token the engine ranks each layer's experts a layer early — running the NEXT layer's gate
    // matrix on the CURRENT layer's gate input, which the residual stream keeps nearly unchanged —
    // and reports what fraction of the routing that would have had in flight. Scored alongside it:
    // the previous-token bet --prefetch already makes, and a zero-staleness control that says how
    // much of any gap is the ranking's own approximation rather than the staleness.
    //
    // Nothing it computes reaches the loading path: a probed run reads exactly the bytes an
    // unprobed one does. It is not free, though — one isolated node and one gate GEMV per MoE layer
    // per token, on the eval thread — so a probed run is not a benchmark run. Requires streaming.
    // See docs/expert-prediction.md.
    bool predict_log = false;

    // Predictive prefetch: act on the stale-gate prediction instead of just logging it. While
    // layer l computes, the NEXT layer's router matrix is run on l's gate input (the same one
    // GEMV predict_log measures) and the predicted experts are handed to the same speculative
    // read path --prefetch uses — same cache buffers, same accounting, same settle. Two things
    // separate it from the temporal prefetch it replaces:
    //   - the prediction is about THIS token (measured ~89% of routed slots on a 128-expert
    //     model, vs ~43% for the previous-token bet), so far fewer speculated bytes are wasted;
    //   - it is drop-aware: with drop_cold_frac armed, predicted experts whose predicted routing
    //     weight falls below the drop threshold are not prefetched — if they miss they would be
    //     dropped unread anyway, so reading them ahead would spend the exact I/O the drop policy
    //     exists to save.
    // Decode only. Needs the LRU cache (speculative slices land in the per-layer cache buffers)
    // and is mutually exclusive with prefetch_layers — one speculative predictor at a time, or
    // the lanes fill with two guesses about the same future. Costs one gate GEMV per MoE layer
    // per token on the eval thread. Byte-identity: like --prefetch, it only warms the cache, so
    // output is unchanged — except under drop_cold_frac, where residency is an input to the
    // routing policy and a correct guess un-drops an expert (same caveat as --prefetch, see
    // docs/expert-dropping.md).
    bool predict_prefetch = false;

    // How many predicted MISSES per layer the predictive prefetch may speculate. The rest of the
    // prediction still works at any value: predicted experts already resident are retained
    // (LRU-protected) whatever this says, because that costs zero bytes. 0 is the retention-only
    // mode — the prediction spends no flash at all and only protects; the measured sweet spot for
    // speculation, if any, is small (the stall a prefetch can remove is head-of-line only).
    int predict_spec_max = 2;

    // ── route-ahead: commit to the prediction (lossy; opt-in; experimental) ───────────
    // With N > 0, decode routing at MoE layer L is REPLACED by the ranking layer L's own gate
    // matrix produced on the hidden state N layers earlier in the same forward pass — the
    // stale-gate prediction predict_log measures, acted on as the routing itself instead of as a
    // prefetch hint. The router still computes: its logits give the substituted experts their
    // true renormalized weights, and each layer's gate input feeds the prediction for layer L+N.
    // Layers 0..N-1, prefill, the first decode token and any unreadable layer route normally.
    //
    // Why anyone would do this: a prediction that IS the routing cannot miss, and it is known a
    // full N layers of compute early — the perfect-prefetch regime no honest predictor reaches
    // (measured here: one layer of staleness costs ~3.5-4pp of slot agreement, and the union of
    // four stale horizons still covers only 81-89% of misses). With the LRU cache on, the engine
    // acts on that: the committed selection of layer L+N is handed to the speculative read path
    // the moment it is fixed (at layer L's load), uncapped — those reads can never be wasted —
    // so by the time layer L+N runs its experts are resident or already in flight. Without the
    // cache the selection still commits but nothing is read early. The price is a quality
    // perturbation: ~15-20% of slots route to a different expert than the router chose at N=1,
    // and the error compounds through the residual stream. LOSSY by construction; changes the
    // output. See docs/route-ahead.md.
    //
    // Mutually exclusive with the probe and both prefetchers: the probe would score a predictor
    // against a routing this policy rewrote from that same predictor (a tautology), and a
    // speculative prefetch would bet lanes on a future this policy has already fixed. Also
    // mutually exclusive with self-speculation, for a measured reason rather than a conceptual
    // one: a verify decode is several positions wide and this policy declines to commit on every
    // one of them, so the pair pays the prediction and the early reads and commits nothing.
    int route_ahead = 0;

    // What route-ahead's prediction GEMV reads (see GateMirror). Inert unless route_ahead > 0. The
    // committed selection is a ranking, and the int8 mirror changes a score by far less than the
    // margins between experts, so the choice is about cost: measured on device the mirror took the
    // prediction from 19 to 6 ms/token at 74.5% agreement with the router against 74.7% for the
    // exact weights, while on an x86 host with bandwidth to spare the float path was faster. Like
    // route-ahead itself the choice can change which expert a near-tie commits to; it is lossy only
    // where route-ahead already is.
    GateMirror gate_mirror = GateMirror::Auto;

    // Test/debug only: complete each prefetch's speculative reads synchronously, on the eval
    // thread, before returning. This defeats the latency-hiding purpose (the reads no longer
    // overlap compute) but makes speculative integration deterministic, so the byte-identity
    // gates can exercise the integrate-then-hit path that a timing race otherwise seldom reaches
    // on a fast host. Serial mode only. Never set in production.
    bool prefetch_sync = false;

    // Top-k at or below which drop_cold_frac gets a warning. This is an EVIDENCE boundary, not a
    // physical one: the policy is measured at top-k 8, where the uniform share is 12.5% and the
    // threshold trims a long tail. At top-k 4 that share is 25% and at top-k 2 it is 50%, so the
    // same fraction removes a far larger part of the routing — a different regime, unmeasured.
    // Nothing in the streaming path reads this; it only decides whether the caller is told.
    static constexpr int drop_low_topk_warn = 4;

    static constexpr int cache_min_mb = 1500; // smallest non-pathological cache (see above)
    static constexpr int io_threads_max = 8;
    static constexpr int prefetch_layers_max = 8;
    static constexpr int cache_freq_half_life_max = 4096; // tokens; far beyond it is plain frequency

    // TEST ONLY: the width from which a graph's misses are admitted cold, in tokens (0 keeps
    // prefill_cold_min_tokens). Lets a gate reach the cold path whatever its prompt's length.
    int test_prefill_cold_min_tokens = 0;
    // A record's memory is a few ints per layer per token; this keeps the longest one in single MiB.
    static constexpr int routing_record_tokens_max = 4096;
    static constexpr int route_ahead_max = 8; // beyond this the staleness has no measured meaning
    static constexpr int predict_spec_max_limit = 8;
    static constexpr float drop_cold_frac_max = 1.0f;         // the uniform share: never empties a routing
    static constexpr float substitute_lambda_max = 1.0f;      // the whole score range: residency always wins
    static constexpr float device_cache_cpu_share_max = 1.0f; // every miss on the host: the cache stops learning
    static constexpr int device_cache_read_ahead_max = 64; // a layer's worth of experts on the widest routers measured
};

} // namespace bmoe
