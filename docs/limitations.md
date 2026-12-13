# Limitations and prior art

## Prior art

BigMoeOnEdge is an engineering package, not a new technique. The ideas it combines:

- **AirLLM** — layer-by-layer streaming of >RAM models from disk.
- **Apple, "LLM in a flash"** — flash-aware weight streaming, windowing, sparsity-driven
  loading.
- **FlexGen** — offloading and I/O-bound throughput scheduling for large models.
- **PowerInfer / EdgeMoE** — hot/cold expert locality and expert-granularity residency on
  the edge.

The contribution here is a clean, modular, llama.cpp-native implementation of
expert-selective streaming that stays lossless and runs on the public API — no fork for the
serial path, and only a single ~25-line hook (with an explicit sunset) for the optional
`--overlap` feature. See [seam.md § 3](seam.md).

## Limitations

- **Two settings make output non-reproducible.** Every other knob is deterministic given a
  configuration: `--n-expert-used` changes the output, but changes it the same way on every run.
  [`--drop-cold-experts`](expert-dropping.md) and
  [`--expert-substitute`](cache-aware-substitution.md) decide per routing from live cache state,
  so the same prompt and the same flags can decode differently run to run, and the byte-identity
  gates cannot cover their output — only their machinery. Both off by default in the CLI, and
  neither can be priced by a wide scoring batch: use `--ppl --ppl-step`.
- **One sequence, and sparsity that is widest at one token.** The expert sparsity is a property of
  single-token decode: a batch routes the union of its tokens' experts. Decode serves one sequence
  at a time. Speculative decoding ([`--mtp`](mtp.md), [`--ngram`](ngram.md)) works over streamed
  experts, but every verify batch widens a layer's read set toward the union of its positions'
  experts, so on a flash-bound device a draft pays only where enough of it is accepted, and neither is
  on by default. Prefill streams the union of the prompt's
  routed experts (still far below the full bank, but larger than one token's).
- **The streamer's buffers live in host memory.** The rebind targets host memory, so the streamer
  itself reads and holds experts on the host. A device computes them through llama.cpp's
  device-side expert cache ([backends.md](backends.md#experts-computed-on-a-device-from-a-cache-in-its-memory)),
  which keeps the experts used most in its own memory and uploads a miss from the host copy, where
  the plan measured the device faster; a device with no memory of its own (an integrated GPU on
  shared memory) gains nothing from it, and there the experts are computed on the cores.
- **Shared experts stay resident.** Architectures with an always-on shared expert (e.g.
  `gemma4`, `deepseek4`, `nemotron_h_moe`) stream the routed experts but keep the shared expert — and any dense layers —
  resident (in the page cache, or in the engine's own buffers under `--dense-weights anon`),
  so the streamed fraction (and the memory saving) is smaller than for a purely routed model
  like `qwen3moe`. The same applies to architectures whose first blocks are dense by design
  (`lfm2moe` has a `leading_dense_block_count`): those blocks name no expert tensors, so they
  are never streamed.
- **The forward expert predictors assume adjacent MoE blocks.** `--predict-log`'s stale predictor,
  `--predict-prefetch` and `--route-ahead` predict layer `il+1` from layer `il`. On a model whose
  graph runs a core of blocks more than once (`inkling2_loop`) the layer after `il` is not always
  `il+1`, so at the loop's edges they predict for a layer that does not come next: the prefetch
  stays byte-identical and wastes those reads, and route-ahead, lossy by design, has not been
  measured there. `nemotron_h_moe`
  never puts two MoE blocks next to each other (every one sits between Mamba2 or attention
  blocks), so on it they have nothing to target: they stay byte-identical and harmless, and do
  nothing. Where the router adds a per-expert selection bias after its gating function (the
  `exp_probs_b` of DeepSeek V3 and its kin: `lfm2moe`, `deepseek4`, `bailingmoe3`, `nemotron_h_moe`,
  `hy_v4_flash`), or one on the logits before it (`gpt-oss`'s router bias, `bienenelfe1`'s (formerly `kolibri1`) selection
  bias), the predictors rank as the router does: they read each bias and the gating function off the
  graph's own nodes that add them. An architecture that masks whole groups of experts before
  the top-k is still ranked without the mask, so there the numbers approximate the routing rather
  than reproduce it, and the probe's fresh-gate control shows by how much.
- **A resident tensor can be larger than RAM, and then it is only ever mmap'd.** `qwen4exp`
  (Qwen3.8-Flash-Next) carries a 51B n-gram embedding table (`per_layer_token_embd`, ~28.8 GB at
  IQ4_NL) that the graph reads sixteen rows at a time through `get_rows`. It is not indexed by
  expert, so the streamer does not bind it, and it is bigger than any phone's memory, so no dense
  policy can make it resident: such a tensor stays mmap'd whatever `--dense-weights` asks, and
  the engine says so at load. The streamed fraction of this architecture is therefore unusually
  low, and its per-token cost on that table is page faults on kilobyte reads rather than
  streamed expert bytes. That cost has not been measured on a device yet.
- **Streaming does not help a model that fits.** The engine's reason to exist is a model
  larger than RAM. A byte-identity gate for an expert layout says the layout streams losslessly,
  not that streaming is the fast way to run every model using it — a small MoE that fits in memory
  is faster loaded resident, and the gates are about correctness, not a recommendation.
- **Repack must stay off.** Loading uses `use_extra_bufts=false`; you cannot combine
  streaming with weight repacking.
- **macOS reads uncached, and `o_direct` says so — but it is not `O_DIRECT`.** A direct request on
  Apple is served by `fcntl(F_NOCACHE)` on each descriptor: the kernel stops caching that file's
  pages, which is the property the design wants. It is a caching hint, not an I/O mode — no
  alignment contract, no DMA promise — so reads keep ordinary `pread` semantics and the raw-read
  ceiling can sit below Linux `O_DIRECT`'s. Measured on one 16 GB Apple-silicon Mac with the model
  on an external volume (256-token protocol, buffered vs `F_NOCACHE`, interleaved A B B A A B):
  decode 0.94 vs 0.61 tok/s (+56 %, arm ranges non-overlapping), with the byte stream
  bit-identical between arms (40 822.8 MiB read by both) and cache-hit equal — the gain is not
  fewer reads but the buffered arm's page-cache pollution doubling the compute residual
  (1.22 → 0.60 s/tok) while stall stays flat (0.43 → 0.46 s/tok). The `o_direct` field records
  the open's real outcome on every platform, so a refused or downgraded run reports `0`.
  On an internal SSD the gap is small: a 16 GB Apple-silicon laptop, Qwen3.6-35B-A3B Q4_K_M
  (20.7 GiB), a 4691 MiB cache and 8 threads, same protocol, arms A B B A: 6.66 and 6.97 tok/s
  against 6.54 and 6.46 buffered, with 23 077 MiB read and an 81.4 % cache hit in all four and
  the same generated text. Two runs an arm is a direction, not a figure.
- **iOS is experimental, built from source and run by one contributor.** `examples/ios` builds the
  app (the five screens over the same server, linked in-process since iOS does not run command-line
  binaries) and the measuring harness; CI compiles both for the simulator only. A contributor has
  run both on one 12 GB iPhone, signed with a free Personal Team ([benchmarks.md](benchmarks.md#iphone),
  #235): there is no App Store or TestFlight build, and a few chat turns are not a pressure-stability
  guarantee. The app's memory share is iOS's per-app limit, well below the device's RAM, so the
  expert cache is smaller and more of each token is read from flash than on an Android phone with
  the same memory. Devices are probed in-process there, with no second process to isolate a driver in.
- **Windows throughput.** The cache's reserve-then-commit-per-slice path is heavier on
  Windows than the POSIX lazy-commit path. The gates run on Windows; the throughput
  targets are stated for Android/Linux.
- **Depends on a ggml scheduling behaviour** (documented in [seam.md](seam.md)) that is
  not a stability-guaranteed contract. Re-verified by the gates on each submodule bump.

## Not goals

- Distributing a model across devices (a different axis).
- Beating a model that already fits in RAM — if it fits, run it resident.
