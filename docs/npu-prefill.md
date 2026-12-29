# Prefill on the NPU (`--prefill-device`)

Prefill and decode want opposite hardware. A prefill graph is hundreds or thousands of tokens wide,
so a matrix engine runs it many times faster than the CPU cores. A decode graph is one token wide,
and on a phone's unified memory the cost of crossing to an accelerator and back eats what it saves:
measured on a Hexagon NPU, the decode token got slower (see "Why not decode" below).

`--prefill-device D` gives each phase its hardware. Wide prefill graphs run on ggml device `D` (the
Hexagon NPU is `HTP0`); decode stays on the CPU, exactly as without the flag. With `--moe-stream` it
works on a model larger than RAM: the NPU never holds the model, only two layers of it at a time.

## Measured

Qwen3.6-35B-A3B, Q4_0 gguf (20.8 GB) on a 12 GB phone with a Hexagon v81 NPU and UFS 4 storage,
streamed (`--moe-stream --overlap --dense-weights pinned --cache-mb 1500 -t 4`), ubatch 2048 on the
NPU, 512 on the CPU. The Q4_K_M row is the same model in the quantisation the app's catalog ships,
on the 2026-09-26 llama.cpp base, with 8 loaders:

| prompt | CPU prefill | NPU prefill | |
|---|---:|---:|---:|
| 121 tokens | 9.95 s (12.2 tok/s) | 9.5 s (12.7 tok/s) | parity: flash bound |
| 1418 tokens, prose | 63.8 s (22.2 tok/s) | 8.2 s (172 tok/s) | 7.8x |
| 1921 tokens | 106.5 s (18.0 tok/s) | 11.2 s (171 tok/s) | 9.5x |
| 1418 tokens, prose, **Q4_K_M** | 80.6 s (17.6 tok/s) | 10.0 s (141 tok/s) | 8.1x |

Decode after the 1418-token prompt: 3.41 tok/s on the CPU-only run, 3.25 tok/s with the NPU
prefill (both decode on the CPU; the difference is the memory the NPU's slots hold).

Gemma 4 26B-A4B-it Q4_K_M (17 GB), same phone and settings but `--cache-mb 2000`, a 238-token
prompt, a 2048-token context:

| | prefill | decode |
|---|---:|---:|
| CPU | 16.2 s (14.7 tok/s) | 3.60 tok/s (8192-token context) |
| NPU | 5.85 s (40.7 tok/s) | 3.30 tok/s |

### Chosen by the plan

`--auto` decides the prefill device on its own: it measures this model's matmul 128 tokens wide on
the host and on every device, and arms the fastest one that gave the host's answer and whose two
layer slots still fit the memory ledger. Where the only thing the device's row takes is the expert
cache - under one token cycle with it, where without it the cache streamed - that is a trade the plan
prices on this machine's own requests (prompt tokens and tokens decoded per request, and the host's
prefill rate, recorded on every load): a chat of long prompts and short answers arms the device, a
long answer from a short prompt keeps the cache, and with nothing recorded yet the cache is kept.
A device it armed is optional - if it cannot be set up the
prefill runs on the host - while one named with `--prefill-device` still fails the load when it
cannot be used. See "The prefill plan" in [hardware-planning.md](hardware-planning.md).

`--prefill-slots 1` halves the experts the device holds, at the price of the device waiting for
each layer's read instead of having it read behind the previous layer's compute; the plan falls
back to it on its own when two slots do not fit.

`--prefill-slots-on-demand` holds the expert slots only while a prefill runs on the device and
gives their memory to the expert cache the rest of the time: the two are never busy at once. The
plan arms a device this way. Each prefill then evicts what the slots need from the cache and
builds them, which costs a few tenths of a second and the re-read of what was evicted.

The text that follows a device prefill is not guaranteed to be the text that follows a host one:
the arithmetic differs in the last bits and greedy decoding can turn that into a different word at
a near tie. An empty `--prefill-device` keeps `--auto` from arming one.

### On a GPU (Metal)

Nothing in the path is specific to an NPU: the device is a ggml device name, and on macOS that is
`MTL0`. Measured on a 16 GB Apple-silicon laptop with the model on its internal SSD,
Qwen3.6-35B-A3B Q4_K_M (20.7 GiB) streamed with `--moe-stream --cache-mb 4691 -t 8 -c 4096`,
ubatch 2048 on the GPU and 512 on the CPU, the expert cache pinned (the default there), two runs of
each:

| prompt | CPU prefill | GPU prefill | |
|---|---:|---:|---:|
| 37 tokens | 2.49 and 2.35 s (14.8 and 15.7 tok/s) | 1.24 and 1.21 s (29.9 and 30.7 tok/s) | 2.0x |
| 1473 tokens, prose | 25.4 and 25.8 s (58.1 and 57.0 tok/s) | 3.40 and 3.38 s (434 and 436 tok/s) | 7.6x |

The text generated after the long prompt is the same on both, and decode over the next 128 tokens
runs at 15.3 to 15.9 tok/s either way: decode stays on the CPU here as on the phone, because the
same one-token GEMV measured on both gives the GPU 64 GiB/s against the cores' 109. The GPU runs
read 16.3 GiB of experts through the arena and waited 1.4 to 1.5 s of the prefill on its loaders.

With the cache left unpinned (`--no-cache-pin`) the CPU prefill of the same prompt took 81 to 82 s
and the GPU's was unchanged at 3.3 to 3.4 s: the kernel was compressing the cache underneath the
CPU path ([cache-sizing.md](cache-sizing.md)), and the arena does not go through the cache.

### On the phone's GPU (Vulkan, OpenCL)

The release APK carries the Vulkan and OpenCL backends beside Hexagon, so on a phone the planner
measures the GPU too, through whichever of the two its driver offers, and weighs it by the same
rule. Measured on a Snapdragon-class phone with an Adreno GPU (12 GB class, Hexagon v81), Nemotron
3.5 30B-A3B Q4_0, the probe's matmul against the cores' 36 GiB/s:

| device | one token wide | 128 tokens wide | the host's result at 128 |
|---|---:|---:|---|
| OpenCL (Adreno kernels) | 29 GiB/s | 344 GiB/s | no |
| Vulkan, fp16 (the default) | 44 GiB/s | 37 GiB/s | no |
| Vulkan, fp32 (`GGML_VK_DISABLE_F16=1`) | 44 GiB/s | 36 GiB/s | yes |
| Hexagon NPU | - | 57.9x the cores | yes |

So the plan refuses OpenCL on correctness whatever its speed, finds Vulkan no faster than the
cores, and arms the NPU where the ledger has room: it did at a 4096 context with 4.3 GB
available, and refused it on memory at a 20000 context. Forced by hand, a 1727-token prompt
prefilled in 85 s on Vulkan in fp32 against 65 s on four cores, and the fp16 Vulkan prefill
produced text that was not text. OpenCL used to be refused by the arena because its padded SOA
allocations do not fit standalone single-expert tensors; the fork commit in [seam.md](seam.md#3e-opencl-partial-expert-writes-fork-commit)
adds `nb[2]`-aligned partial `set_tensor` writes so the arena writes directly into the whole slot
tensor (#936). On-device Adreno validation of that path is still owed. What the
GPU buys on this phone is nothing yet; what the run bought is that the rule said so before a user
did. The load with the NPU armed then ended in the allocator, twice, before the first token
([#264](https://github.com/Helldez/BigMoeOnEdge/issues/264), since fixed): the NPU figure above is
the probe's. The release APK's own run, with the Hexagon backend at its defaults, is under
[What else had to move](#what-else-had-to-move).

**Memory is the limit on a model with a large KV cache.** The device path holds the two expert slots
(1.1 GB on this model), the device's compute buffers (0.8 GB at ubatch 2048) and the model state in
the device's host buffer. On a 12 GB phone Gemma 4 at an 8192-token context and a 2000 MiB expert
cache already leaves about 330 MB free on the CPU alone; with the device path on top it thrashes. At
2048 it fits. A smaller `--cache-mb` or context makes the room.

**Short prompts are flash bound.** The table above was measured reading the whole expert set from
flash once per graph (17.4 GB here), whatever the prompt length. Past roughly a thousand tokens that
read hides behind the NPU's compute; under a few hundred it is the whole cost. The arena now reads
only the experts a graph routes to (below), which on short prompts is about half of them.

## How it works

### Moving the weights per graph, not per model

llama.cpp's scheduler runs each op on the backend that holds its weight, and it decides that again
for every graph it builds. Where a weight lives is three public fields of its `ggml_tensor`:
`buffer`, `data`, `extra`. So before a wide prefill graph the engine rebinds the layer weights onto
the NPU's buffers, and afterwards back onto the CPU's. Nothing in llama.cpp is patched. The device
joins the scheduler at load as the model's only non-CPU device, with no layer assigned to it, and
`op_offload` is off, so the device runs nothing it was not handed.

The one hazard is graph reuse: llama.cpp skips re-scheduling a graph shaped like the previous one.
The rule that makes the rebind safe is about widths. The prompt goes in one ubatch per decode;
pieces at least `--prefill-min-tokens` wide (default 32) run on the device and a shorter tail runs
on the CPU, so a device graph and a CPU graph never share a shape. Speculative decoding works beside
it under the same rule: a verify batch is a CPU graph `--draft` + 1 positions wide, so it has to be
narrower than `--prefill-min-tokens`, and `validate()` refuses the pair otherwise. The MTP draft is a
second context over the same weights, on the CPU's backends: after each chunk the device ran, the
weights go home for the draft's walk of that chunk (the slots taken on demand are kept) and go out
again for the next one. Gate G16d holds a device prefill with n-gram speculation byte-identical to
the CPU's run. The device's prefill is not bit-identical to the CPU's on a real backend (the load
confirmation measures it), and the MTP draft asks the target's prompt graph for its hidden states
too, so a device that compiles that graph differently can flip a near-tie token: on a 16 GB
laptop with Metal, a 35B-A3B's answer with `--mtp` diverged a few lines in, where `--ngram`, which
leaves the graph alone, was identical.

### The arena: two layers of the model at a time

A model larger than RAM cannot give the NPU a copy of itself. The NPU gets two layer-sized slots
instead, and every layer's weights are bound to one of them, alternating. While the NPU computes
layer k out of one slot, loader threads fill the other with the layer the graph runs next. That is
layer k+1 on every model whose blocks run once; a graph that comes back to a block (a looped core)
is followed in its own order, read off the capture graph, and a block the slots still hold is not
read again. Where the next layer's slot is the one being computed from, it is read at its own
routing node instead, as with one slot:

- **experts** are read from the gguf with `O_DIRECT`, one expert at a time, or copied from the expert
  cache when it holds them (below), and handed to the backend with `ggml_backend_tensor_set` on a
  per-expert view. That call is where the Hexagon backend repacks them into its matrix-engine tiles,
  so the repack runs in parallel across the loaders. Upstream moved the repack to graph time in the
  backend the 0.43 bump brought, a whole tensor at once on the graph's thread, and made every write
  wait on the DSP's queue; the fork commit described in [seam.md](seam.md) tiles a weight again as it
  is written, and a weight write no longer touches the queue (two loader threads flushing it while the
  NPU computed ended the process);
- **the other layer weights** (attention, norms, shared experts) are already resident on the host,
  so filling them is a copy, not a read.

Pacing uses points the graph already offers. The experts wait at the layer's routing node, which the
streamer knows how to isolate; there the arena reads the routed ids and loads what is missing (below). The other weights are needed before the routing, so
they wait at the last node of the previous layer, which the capture pass learns per layer because no
node name is common to every architecture. A graph that skips a pacing point fails the decode rather
than compute on a slot that never filled. Measured: the slots cost about 900 MB for the model above,
instead of the 21 GB the model is.

### Reading only the routed experts (default; `--no-prefill-routed` reads whole layers)

Loading every expert assumes a wide graph routes to nearly all of them. A phone agent's prompt does
not: measured with `--decide-probe` on the same model with top-4 routing, a 130 to 480-token prompt
routes to about 128 of each layer's 256 experts, and a 55-token one to about 64.

A layer is read in two parts. Ahead of its routing, while the NPU computes
the layer before, the loaders read the experts the previous graph routed at that layer: consecutive
decisions of an agent route much alike. At the layer's routing node the arena reads the routed ids
(`ggml_backend_tensor_get`, wherever the tensor lives) and queues what the prediction missed ahead of
everything else, then waits for it. The expert matmul reads only routed experts, so what the slot
holds for the others never reaches the result: the output is the same bit for bit. A layer that
routes to more than `--prefill-routed-full` of its experts (0.85 by default) gets the next layer
read whole, as `--no-prefill-routed` does everywhere, so a long prompt, which routes to everything,
does not pay for a prediction it cannot use. The first graph of a session has no prediction and reads whole layers.

Measured on the phone above, Qwen3.6-35B-A3B Q4_0 streamed with the settings of an on-device
Android UI agent (`--overlap --io-threads 4 --dense-weights pinned -t 6 -c 2048 --n-expert-used 4`, ubatch 2048), 35
decisions: 31 over Android screens (129 to 476 tokens) and 4 short questions. Same session, same
build, whole layers and routed:

| | whole layers | routed |
|---|---:|---:|
| prefill, median | 7.68 s | 4.16 s |
| arena reads, median | 17.0 GiB | 9.2 GiB |
| graph waiting on the arena, median | 6.4 s | 2.9 s |
| `choice_logp` identical | | 35 of 35 |

The prediction missed 11% of the routed experts. It misses more when the prompt changes domain (the
short questions after the screens: about 40%), and those prompts still ran in 2.6 to 2.9 s.

Other models on the same phone, same settings, 18 of the screen decisions each, every answer
identical between the two:

| model | experts routed per layer | whole layers | routed | |
|---|---:|---:|---:|---:|
| Qwen3.6-35B-A3B Q4_K_M | ~50% of 256 | 9.95 s | 5.37 s | 1.85x |
| Gemma 4 26B-A4B Q4_K_M | ~58% of 128 | 6.69 s | 3.70 s | 1.81x |
| Nemotron 3.5 30B-A3B Q4_0 | ~79% of 128 | 7.42 s | 6.81 s | 1.09x |

### Filling from the expert cache (default; `--no-prefill-from-cache` reads everything from flash)

Between prompts the expert cache holds what the conversation has been routing to, and a device graph
never admits into it or evicts from it. So before a loader reads an expert from flash it asks the
cache: one that is resident is copied from RAM instead, the same bytes in the same layout, and the
device receives exactly what the read would have given it. `prefill_dev_cache_mib` counts what came
that way. It works with whole layers and with routed reads alike, on any device.

Measured on a 16 GB Mac (M5), Qwen3.6-35B-A3B Q4_K_M, prefill on Metal (`--prefill-device MTL0`,
ubatch 1024, a 7000 MiB cache), a session of four 3.6 - 4.3k-token documents with a short question
after each, two runs of each in alternation, same text in all four:

| | flash only | from the cache |
|---|---:|---:|
| the four documents' prefill | 73.7 s, 50.4 s | 33.2 s, 31.9 s |
| arena reads from flash | 297 GiB | 178 GiB |
| copied from the cache | 0 | 119 GiB (36 - 44 % per document) |
| graph waiting on the arena | 24.4 s, 28.6 s | 9.8 s, 10.5 s |

The share copied is about the share of the expert set the cache holds; a follow-up that stays on
the topic finds more of its experts there than a new document does.

The gain is what each layer leaves unrouted: Nemotron's prompts route to most of its experts, many
of its layers cross the 0.85 fallback, and it barely gains. The figures are for top-4 routing; with
a model's own top-8 a prompt routes to more experts and the gain is smaller (not measured).
Per-decision numbers: `bench-data/2026-09-29-prefill-routed/`.

### What else had to move

- **The KV cache and recurrent state** move once, at load, into the device's host buffer type where it
  offers one: memory the CPU reads directly and the device addresses too, so decode and prefill share
  one cache, and a device graph's attention runs on the device. The Hexagon backend offers one only
  with `GGML_HEXAGON_HOSTBUF=1`, which upstream made its default in the backend the 0.43 bump brought
  and every front-end sets back to `0` ([backends.md](backends.md)): on a 12 GB phone it bought no prefill
  (Qwen3.6-35B-A3B, a 1906-token prompt at 137-138 tok/s with it, 137-140 without), cost decode 7-13%
  (an op of every decoded token went to the DSP, #544), and with Gemma 4 26B-A4B the load never
  finished, the DSP never returning from the first layer. Without it the state stays in CPU memory and
  the attention of a device graph runs on the CPU. Where it does move, the buffers llama.cpp first
  allocated the state in stay allocated, since only llama.cpp can free them, but nothing reads them
  after the move, so their pages are handed back to the kernel, for good: a drop of the memory forgets
  its cells and rewrites no buffer, neither these nor the moved state
  ([session.md](session.md#independent-prompts-vs-multi-turn-chat)). Kept resident they would double
  the KV cache: 1760 MiB on Gemma 4 26B-A4B at an 8192-token context when its windowed layers held
  the whole context (they now hold their window), where Qwen3.6, mostly linear attention, has 143 MiB.
- **Weights that are not a matmul's matrix.** A backend may hold a `WEIGHTS` buffer in a form only its
  matmul kernels address: with DMA64 on (the default above Hexagon v79), the Hexagon backend maps
  such a buffer for DMA only, and most of its other kernels refuse it at run time, which aborts the
  graph. Gemma 4 met it first: it broadcasts a per-expert scale with `REPEAT`. The capture pass records every layer weight some op reads other than as the matrix of a
  `MUL_MAT`/`MUL_MAT_ID` (through views too), and those go to plain device memory, in their own type.
  The matrices keep the `WEIGHTS` slots. No op moves: the scheduler still runs each on the device, now
  on memory every kernel can read. They are not streamed: every layer's are written once at load and
  stay (4.4 MiB for Qwen3.6-35B-A3B, norms, biases and convolution kernels). Until 0.44.1 they took
  turns in two slots like the matrices, and the Hexagon backend of the 0.43 bump flushes its DSP queue
  on a write to plain memory: the loaders' writes, made while the NPU computed, raced the graph's
  thread on that queue and ended the process.
- **Weight types the device refuses.** A "Q4_0" gguf is a mix: the one above keeps its shared experts
  in Q5_0 and four attention projections in Q6_K, which the Hexagon matmul does not take. Left alone
  they ran on the CPU inside every device graph (65 matmuls, 111 splits, 17.6 s instead of 11.2 s).
  Such a weight is carried to the device in the nearest type it takes (Q8_0 for a quantised grid,
  F16 or F32 for a float one), converted once at load. The file and the CPU decode are untouched.
  Which type is asked of the device with a probe matmul, not read off a list.
  is the expert tensors: those are 3-D and routed through `MUL_MAT_ID`, which the 2-D conversion above
  does not cover, so a type the matmul refuses leaves them on the CPU. That is not free. Qwen3.6-35B-A3B
  IQ2_M (375 `IQ2_S` + 16 `IQ3_S` of 733 tensors, 53%) prefilled at 16.0 tok/s on the NPU against 8.8 on
  the CPU and 70.0 on the Adreno GPU, on the same 316-token prompt, because half of every graph was
  split back to the CPU. The tensor table at the head of the file says which types a gguf carries, so
  the question is settled before the weights are taken: `scripts/gguf-npu-coverage.py` reads that table
  alone, over a partial file if that is all there is, and reports what the matmul refuses.
- **Compute buffers.** llama.cpp reserves compute memory at load for the widest graph with every
  weight on the CPU, a graph this session never runs there, and it reserves a logit row per token of
  the ubatch, each the width of the vocabulary: 2.2 GB at ubatch 2048, which pushed decode into
  thrashing (0.5 tok/s). The reservation is redone with the weights on the device, and the logit rows
  are capped at 128, which brought the CPU's buffer to 154 MB.

## Requirements

- A model whose expert tensors the NPU's `MUL_MAT_ID` takes: Q4_0, Q4_1, Q8_0, IQ4_NL, MXFP4, and since
  the 2026-09-26 llama.cpp base the K-quants Q4_K, Q5_K and Q6_K, which is what a Q4_K_M is made of.
  A dense weight in any other type is converted for the device (see above); Q3_K and below are not
  taken for experts. gpt-oss is natively MXFP4.
- The Hexagon backend in the build: `scripts/build-hexagon-android.sh` builds the CLI, the backend and
  one DSP-side skel per NPU generation ggml-hexagon declares (`bmoe-htp-skels`,
  `cmake/llama_targets.cmake`), inside the Snapdragon toolchain container llama.cpp's own release
  uses (`scripts/llama-targets.py`),
  and `scripts/stage-hexagon-jnilibs.ps1` stages them into the app. The release APK is built the same
  way by CI, so it carries all of them, and a llama.cpp bump that adds a generation adds its skel.
- The GPU backends ride in the same APK, as modules ([backends.md](backends.md)). Vulkan needs
  nothing set. The OpenCL module imports `libOpenCL.so`, the phone's own, and the Hexagon backend
  opens `libcdsprpc.so`; both live in `/vendor/lib64`. A process the app starts links in the
  linker's default namespace, which opens a vendor library only from a directory named on
  `LD_LIBRARY_PATH` (a symlink to it from elsewhere is refused, and the module then fails to load
  without a word), so the app's path is `<native lib dir>:/system/lib64:/vendor/lib64`: vendor
  last, where it shadows no system library. A phone without the library simply does not load the
  module. (It must be the phone's library and not a loader in the APK: opened through the Khronos
  loader, the vendor library binds its own `cl*` calls to the loader's exports and the two
  deadlock at the first platform query, measured on a Snapdragon phone.) Of the Hexagon variables
  below, the front-ends set one, the host buffer, back to off; polling is left at the backend's default.
- `--prefill-loaders N` (default 8) sets the threads that fill the slots, apart from `--io-threads`,
  which stays the decode's read lanes. Each loader reads and repacks, and a K-quant repack is
  CPU-heavy: on a Q4_K_M, 4 loaders left the NPU waiting 10.3 s of a 15.1 s prefill, 8 left it 5.0 of
  10.0.
- On device: `ADSP_LIBRARY_PATH` pointing at the directory with the `libggml-htp-v*.so` skels (fastrpc
  resolves the one for the phone's NPU through it). `GGML_HEXAGON_HOSTBUF` is set to `0` (above).
  `GGML_HEXAGON_OPPOLL` is left off too. It makes the host poll for the DSP instead of waiting on an
  interrupt, and on Android the backend's zero-timeout poll goes to the blocking queue read, which
  logs an error for every empty poll (#512). Measured on a 12 GB phone with Qwen3.6-35B-A3B Q4_K_M:
  polled, 1.1 to 3.4 million log rows per load and a 1525-token prefill in 16.7 s; waiting on the
  interrupt, a dozen to a thousand rows and 15.9 s. It once halved each crossing; it no longer pays.

When the device is not there the run does not fail: a name the registry does not know (no backend in
the build, or a phone without the fastrpc driver, where Hexagon registers nothing) and a device that
does not open (a Snapdragon older than v73, which registers and then refuses a session) both leave the
whole run on the CPU, with a `bmoe:` line on stderr saying which, and `prefill_dev_tokens` stays 0.
The device is opened once before the load to find out, and the context reuses that session.

Without `--prefill-device` a Hexagon build keeps the NPU out of the run altogether. llama.cpp, given
no devices, lists every GPU-type device and opens a backend on each, and Hexagon reports itself as
one; the engine drops any such device that can reach neither a host buffer type nor host pointers,
since with no layer assigned it could do nothing but open a DSP session. See `docs/seam.md`.

## Correctness

Gates G16 and G17 run the whole path against a loopback `rpc-server` fronting the CPU: the same
kernels, so placement is the only difference, and output, perplexity and the bytes the arena reads
must all match an all-CPU run bit for bit, with and without a cache, with a slowed loader, and across
several generates in one session. Removing either wait in the arena fails them (checked). G17f runs
the routed arena the same way (fallback disabled, so every layer after the first graph is read from
a prediction plus the routing node) and requires fewer bytes read; G17g skips the routing-node reads
and requires the perplexity to change, so G17f cannot pass by luck. The RPC
backend is only that test fixture: it is built with the tests alone, on 127.0.0.1, and neither the
CLI nor the app accepts an RPC endpoint.

On the NPU itself the matrix engine computes in fp16, so the output is not bit-identical to the CPU's.
Price it with `--ppl` on the same Q4_0 model with and without the flag before relying on it.

## Telemetry

`BMOE_DONE` and the CSV trailer carry `prefill_dev_tokens`, `prefill_dev_nodes` (nodes the device
actually computed), `prefill_dev_read_mib`, `prefill_dev_stall_s` and `prefill_dev_cache_mib` (what
the arena copied from the expert cache instead of reading); `BMOE_DECIDE` carries the same
device counters plus, in routed mode, `prefill_dev_routed` and `prefill_dev_demand` (experts routed,
and those read at the routing node). See [telemetry.md](telemetry.md).

## Why not decode

Measured before this feature: the NPU runs the isolated q4_0 matmul 2.4x faster than the CPU at
batch 1 and 20x at 512, and still made the decode token slower, 11% over adb and 31% in the app. With
experts streamed on the CPU, a token crosses to the device and back about twice per layer, 91 times
on a 40-layer model, at 0.3 to 0.5 ms each. Putting whole layers on the NPU removes the crossings,
but on unified memory those layers take RAM from the expert cache one for one, and it lands at
parity. A prefill graph crosses the same boundaries once per thousands of tokens instead.
