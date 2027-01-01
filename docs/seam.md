# The seam: how we hook llama.cpp without forking it

The serial expert streamer connects to llama.cpp through two public mechanisms.
This file documents the exact contract so it can be re-verified when the submodule is
updated.

## 1. The eval-callback

`llama_context_params.cb_eval` / `cb_eval_user_data` (public) install a function called by
`ggml_backend_sched` for every graph node:

- `callback(node, ask=true, ud)` is called for each node. Returning true isolates that
  node: the scheduler computes it alone, `ggml_backend_synchronize`s, then calls
  `callback(node, ask=false, ud)`.
- Returning false groups the node with its neighbours for normal computation (no non-ask
  callback).

We use both phases:

**Capture phase** (one warm-up decode). `ask` is called for every node, so we scan each
node's `src[]` for expert weight tensors (`blk.<il>.<suffix>.weight`, where the suffixes are
the file's own: its 3-D block weights indexed by its expert count, read before the load —
`ffn_{gate,up,down}_exps` in the split layout, a fused `ffn_gate_up_exps` in others) and record
the live `ggml_tensor*`. We return false
throughout — capture observes, it does not isolate. `ggml_tensor` is a public struct, so
reading `->name`, `->ne`, `->nb` and writing `->data` is public API surface.

**Stream phase** (real generation). We return true for `ffn_moe_topk-<il>`. The
non-ask callback then hands us that node with the selected expert ids materialized; we
gather them (stride-aware) and trigger the slice reads.

Materialized does not mean readable in place. On a layer placed on a device with memory of its own
(a discrete GPU) the routing node lives in that memory and `->data` is the device's address, so
the ids are copied out with `ggml_backend_tensor_get`, which is valid there because the scheduler
synchronizes the split's backend before the observing callback. Whether to copy is asked of the
node's buffer (`ggml_backend_buffer_is_host`), never of the backend's name; unified memory reads
as host and takes the direct read. The jobs below that read the router's inputs or rewrite its
output act only on a node in host memory, and a device layer keeps the router's own choice.
Gate G20 holds this path: the loopback RPC device, whose buffers are not host memory, takes every
layer's dense part while the experts stream, serial and under `--overlap`. Before the copy existed
the overlap half hung on every run, waiting for an expert the hook had never been asked for.

Two optional jobs ask for more: the route trace and
[cache-aware dropping](expert-dropping.md) also want each layer's `ffn_moe_weights*-<il>` chain,
which is another barrier per node but no new kind of access — same public struct, same read of
`->data`.

The two lossy routing policies go one step further, and they are the only places the engine
**writes into** a graph tensor's contents rather than repointing `->data` at its own buffer.
Dropping, at the terminal node of the weight chain, zeroes a dropped slot's weight and repoints
that slot's expert id; [substitution](cache-aware-substitution.md), at the `ffn_moe_topk` node,
rewrites the selected ids toward resident experts. In both cases the tensors are scratch the graph
produced and has not yet consumed, so this alters the values flowing through the run —
deliberately, that is what a lossy policy *is* — and never llama.cpp's own state, its weights, or
its control flow. It stays inside the same callback contract; nothing is patched.

## 2. gguf offsets

`gguf_init_from_file(..., no_alloc=true)` + `gguf_get_data_offset` +
`gguf_get_tensor_offset` (all public) give each tensor's absolute byte offset in the file,
without loading any tensor data. We match these to the captured tensors by name.

## Model-load cancellation (public API)

`llama_model_params.progress_callback` and `progress_callback_user_data` borrow the opening
caller's atomic stop flag (`SessionConfig::stop`). The callback returns false after cancellation,
so llama.cpp aborts the weight load and owns cleanup of that failed load. The main model, the
answer-check reference and a separate MTP head use the same flag. Native placement fallbacks
inherit the outer open's flag, not an unrelated flag from the fallback configuration.

The engine also checks between opening stages and before accepting a placement. A cancelled open
returns no session with "the load was stopped", without treating it as a device-failure verdict.
The callback does not interrupt metadata parsing, context allocation, driver calls, warm-ups or
dense copies in the middle of their work; these can finish before the next cooperative check.
No llama.cpp patch or submodule change is needed for this contract.

## Backend sampling (public API)

On eligible greedy turns (`temp <= 0`, no grammar, no `n_probs`, no `logit_bias`, and no
penalties), `BackendSampler` attaches a greedy `llama_sampler` chain to sequence 0 with
`llama_set_sampler` and reads the selected token with `llama_get_sampled_token_ith` on both plain
decode and speculative verify batches. When speculation is enabled,
`llama_context_params.n_outputs_max_per_seq` is sized for `1 + draft_max` rows so verify batches
keep every sampled token. If the backend rejects the sampler or returns `LLAMA_TOKEN_NULL`, the
session falls back to `llama_get_logits_ith` on the host. No llama.cpp patch or submodule change is
needed for this contract.

## 3. The expert-ready hook (fork extension)

Sections 1 and 2 are enough for the *serial* streamer: block on the expert reads, then let
the layer compute. Overlapping the two — reading a token's experts while the same token's
expert matmuls are running — needs a wait point that no public API exposes. That is the one
place where BigMoeOnEdge carries a llama.cpp extension.

**What it is.** A single optional hook, ~25 lines, living on the fork branch
`bmoe/expert-ready-hook` of `Helldez/llama.cpp` as one commit on top of the upstream
pin. It adds nothing to the model files and changes no data layout; it is a callback the
CPU MoE kernel invokes.

**Exact API and call site.**

```c
// ggml-cpu.h
void ggml_cpu_set_expert_ready_hook(ggml_cpu_expert_ready_hook_t hook, void * user_data);
// and the same setter from the CPU backend's registry, by name:
ggml_backend_reg_get_proc_address(cpu_reg,
                                  "ggml_cpu_set_expert_ready_hook");
```

The engine never links the symbol: it asks the CPU backend's registry for it at run time, the
way ggml exposes every other backend-specific function (threads, NUMA, the abort callback). That
is what lets the CPU backend be a module loaded from beside the executable, which is how every
release is built (`BMOE_BACKEND_MODULES`), and what lets a build on stock upstream run: the
registry answers null, `expert_ready_hook_available()` says so, and `--overlap` is refused with
the reason instead of failing to link. The gates that prove `--overlap` byte-identical (G4, G5b,
S2) skip themselves on such a build, and the build whose job is to prove it passes
`-DBMOE_GATES_REQUIRE_HOOK=ON`, under which a missing hook is a failure: whether the CPU module a
build loads carries the hook is decided at run time now, and a bump or a stripped module must not
be able to retire those gates quietly.

`ggml_compute_forward_mul_mat_id` calls the hook at the top of its per-expert loop, right
after the "expert not routed this token" skip, before it consumes that expert's weight
slice. Every compute thread calls it for every routed expert; the hook may block. There is
**no barrier inside the expert loop**, so a thread blocking on one expert cannot deadlock
the threadpool — other threads proceed to the experts whose slices are already resident.
The streamer's hook blocks until the requested expert slice has been read in, then returns.
When no hook is registered (stock upstream, or `--overlap` off) the call is a single null
check — zero cost.

**Why it exists.** The topk eval-callback (section 1) is the only public hook near routing,
and it can only fire *before* the expert matmuls of a layer run — it cannot pause partway
through them. Overlapping expert reads with expert compute requires a per-expert wait point
*inside* the kernel, which the public API does not provide. Hence the extension.

**Graceful degradation.** Nothing is detected at configure time. Built against stock upstream
the whole project compiles and runs - the serial streaming path is unchanged; only `--overlap`
is affected, and it fails with a clear runtime error instead of silently falling back. The
server's default for overlap and the `overlap_available` it reports are read from the backend
that loaded, not from a build flag.

**Sunset condition.** This commit exists *solely* for this one hook. The moment upstream
ships an equivalent per-expert readiness/residency callback, it is dropped, and once section 3b's
commit is dropped too, the submodule bumps straight back to `ggml-org/llama.cpp`. It is a tide-me-over until the wait
point is public, not a divergence we intend to maintain.

## 3b. Hexagon weight writes (fork fix)

The device prefill's expert arena (`core/src/moe/device_arena.cpp`, [npu-prefill.md](npu-prefill.md))
refills two weight slots from loader threads while the NPU computes. It does that through the public
`ggml_backend_tensor_set`, and until the 0.43 bump that call was all the Hexagon backend needed: it
tiled the written bytes on the writer's thread. Upstream's runtime repack (llama.cpp #31744) changed
two things under it, and the fork branch carries one more commit, on top of the hook, that puts them
back for weights only:

- **Tiling at write.** Upstream tiles a weight at graph time, the whole tensor at once on the graph's
  thread, and remembers it in the tensor. A refilled slot was either read as raw bytes (wrong numbers)
  or, re-tiled per graph, serialized the refill behind the NPU. The commit tiles a write that covers
  whole 2-D slices (a whole weight, or one expert) on the writer's thread, as before; any other write
  is a plain copy and the graph tiles it as upstream does.
- **No queue flush on a weight write.** Every `set_tensor` began with a flush of the DSP session, which
  is not thread-safe. Loader threads flushing it while the graph's thread ran the NPU ended the process
  (`rsp.seq == batch_rsp_seq + 1` asserted, or `dspqueue_read` failed). No op writes a weight, so a
  weight write has nothing to wait for; other buffers still flush.

- **Every tiled format at its own slot.** Formats that joined the tilers at later bumps (Q5_0, Q5_1, IQ2_XXS,
  NVFP4, F8_E4M3, IQ4_XS) kept a call that tiles from position 0, so an expert written on its own landed on the
  first one. They take the written range like the others. `tests/hexagon_repack_test.cpp` builds the
  backend's tilers on the host and compares slice writes with a whole one for every format the backend lists:
  a format a bump brings without its slot fails there.
- **A matmul over the leading slots of a weight.** The device expert cache (section 3c) binds each layer to a
  view of the leading 2-D slices of one large bank, and the backend refused any quantized weight that is a
  view, so on the NPU the cache was allocated and never read (#904). Such a view reads its owner's storage as it
  is: it is accepted, and what describes the storage (the tiled flag) is kept on the owner and read through the
  view (`htp_weight_storage`). Any other view is refused as before. Where a device still refuses, the MoE cache
  says so once in the log.

Over upstream's Hexagon 2.0 (the 0.52 base), a weight the backend stores lowered to F16 (its internal
F32 lowering) is packed as upstream packs it, ahead of the tiling: the tiling applies only to the weights
the lowering leaves alone. The `set_tensor_2d` and `set_tensor_n` entries still flush and do not tile, as
before; upstream calls them only from a tensor-split backend and a session-state restore, and the engine
writes weights through `ggml_backend_tensor_set` alone.

Hexagon 2.0 also fuses ops after the fact: an `rms_norm`+`mul` folded into the matmul that reads it, a matmul's
GLU, the GDN state, the SSM concat. Each pass drops the folded producer's output once no other node of the
graph it was handed reads it. Here that graph is a view: the scheduler computes a split in parts wherever the
eval callback asks to see a node, and the arena's pacing asks at every layer's routing. The expert matmuls
after the routing read the ffn norm that the part before it had fused into the router's matmul and never
written, so the device prefill matched the host on 0 of 31 positions (0.52.0 to 0.52.2) and was refused at
every load. A second fork commit makes the passes check the whole graph's use counts, which a view shares, and
keep an output read in a later part. The 0.56 base adds one more such pass, an `rms_norm`+`mul` folded into a
GLU, and the commit holds it to the same check. The 0.58 base (`76559a2`) reworked the passes (a norm, GLU and
matmul fused as one, the SSM conv with its L2 norm, #34467, #34506), so the commit was rewritten around them: it
finds once the outputs a node outside the given graph reads (`htp_reads_outside_graph`, from the use counts the
view shares) and counts each such read as a use in the maps every pass consults, and the SSM concat pass, which
counts its readers itself, asks that list directly. A graph computed whole fuses as before. Sunset: when upstream's passes
weigh a view's outside readers, which is a fix for any eval-callback user and is to be proposed there.

The same base builds the backend's host side without the SDK, against a stubbed NPU (`GGML_HEXAGON_STUB`,
#34516). CI's `hexagon-stub` job builds the pinned fork that way and runs every suite upstream's own CI runs
(`scripts/snapdragon/test-hexagon-stub.py`), on the runner upstream uses, since the script's time limits are set
for it. The host side of these commits is checked on every PR; the DSP side is still proved only on a phone.

Nothing changes off Hexagon: the commits touch only `ggml/src/ggml-hexagon`. Sunset: when upstream
tiles on a weight write and leaves the session alone there, or gives a streamer another public way to
refill a weight buffer between graphs, this commit is dropped at the next bump.

## 3c. Device expert cache levers (experimental fork branch)

The fork branch the 0.52.0 release pins, `bmoe/rc-0.52.0-qwen4` of `Helldez/llama.cpp`, carries it as one commit on
top of the hook and the Hexagon fix: the squash of the experimental branches it grew on
(`bmoe/moe-cache-exp-2611`, then `bmoe/lossless-cache-2811` for the cache lent to a prompt and the read-ahead of
verify batches, `bmoe/footprint-cut-2811` which moves the host-writable memory out of ggml's interfaces,
`bmoe/cache-warm-2811` for the cache warmed at load, and `bmoe/wide-read-warm-2811` which counts what a large
batch's expert copies cost), moved onto upstream `b9073e5` and then, unchanged, onto `dd6b0fa`. At the first of those bases upstream's own cache gained a
bank of scale rows per expert tensor for FP8 and NVFP4 experts (#28898), which only its uploads wrote: the
commit's in-place fills, the warm and the read-ahead write the scale rows of the slots they fill too, and
lending is refused for a cache that holds scales, which live in the cache's own buffer. A model with no
scaled experts allocates no scale rows, and nothing in its path changed. The read-ahead also takes the
tokens of the batch from the ids' size, as upstream's lookup now does (#33133): a copy of the ids made by
the scheduler, where the experts are selected on another backend (a looped model's later passes on a
layer split), has no source to read the shape from. A last commit makes an RPC alloc-size query send its
sources' shape and not their memory: upstream's server now checks every tensor it is sent against its buffer,
and a cache bank parked while its graphs are reserved points past the small buffer it is parked in (the gates'
device is RPC). It is not proposed upstream yet, and it touches llama.cpp more than this project's rule allows
(hard rule 1 asks for a single small commit): it ships by decision since 0.51.0, and the levers below are each
a candidate to upstream or to shrink, so the pin can return to the hook branch alone.

- **Host-writable device memory**: a backend whose device works on the host's own memory exports
  `ggml_backend_buffer_get_host_base` through its registry's public `ggml_backend_reg_get_proc_address`
  (Metal shared buffers, Vulkan host-coherent memory on integrated GPUs, CUDA managed memory on
  integrated devices); no ggml interface or header changes. llama.cpp asks each cache device's registry for
  that function once, when the MoE cache is built (`llama_moe_cache::host_ptr`), takes host
  buffers as they are, and uploads wherever the answer is none. The MoE cache writes its slots, slot
  maps and read-ahead with stores there, and names no backend. (`ggml_backend_dev_buffer_from_host_ptr`
  would not do: it covers only memory llama.cpp allocates itself, not the scheduler's compute buffers a
  lent cache, a wide pass's expert copies and the lookup's results live in, and among the device
  backends only Metal reports it.)
- **MoE cache**: `llama_set_moe_cache_fill` (misses written by a caller: in place where the host writes the
  cache's memory, elsewhere staged, read into a host staging buffer per device and uploaded from it with the
  same coalesced upload the mapping takes; `llama_moe_cache_fill_staged` says which, #877), `llama_moe_cache_warm`
  (free slots filled at load with given experts, hottest first, on the path the misses take; nothing
  evicted, stops where the cache is full: 58 lines), and
  `llama_context_params::moe_cache_read_ahead`
  (for every batch the cache serves, predicted and filled ahead only where the host writes the cache in
  place: elsewhere no prediction is built) and `moe_cache_lend` (the cache in the compute buffer, lent to a large batch; where the
  host does not write that memory in place the misses are uploaded into it on the backend's queue).
- **What a large batch's expert copies cost** (`bmoe/wide-read-2811`, diagnostics only): a pass wider than
  the cache serves builds with the host's expert tensors, and the copy callback reads the pass's ids once per
  layer, copies the experts the cache holds from its banks and uploads the others. When the context is freed,
  llama.cpp logs the expert weights copied, the ids reads and the time they waited on the device, the uploads
  (calls and MiB), the copies from the cache and the callback's host time
  (`llama_context: large batches: ...`), with or without a cache, so the cache's side and the fitter's
  placement compare on the same line.
- **Compute buffer room for a lent cache**: `ggml_gallocr_set_min_buffer_size` /
  `ggml_backend_sched_set_min_buffer_size` (a buffer reserved larger than its graphs need),
  `ggml_gallocr_get_buffer` / `ggml_backend_sched_get_buffer`, and `ggml_backend_buffer_alias` (a
  weights-usage view of the compute buffer the banks are bound through, which keeps the viewed buffer's
  interface, since backends compare it to recognise their own buffers, and frees none of its memory).

At the 0.56 base (`e43fe3b`) upstream's cache gained three things of its own, and the commit meets each:

- **Misses read from the file with direct I/O** (#33698, #34038, #34226): where the mapped, unpinned host
  experts are more than 1.2 times the free memory, its uploads read them with `O_DIRECT`, unbuffered
  overlapped reads or, on Apple platforms, `F_NOCACHE`, on 8 threads into a ring of staging slots. A
  device whose slots the host writes in place never uploads (its misses are filled), so the commit builds
  no reader for it: the `shared_device_cache` plan of a Mac leaves the experts in the mapping, and
  with a model larger than memory would otherwise have armed it beside the fill lanes. Elsewhere a large batch's uploads go
  through the reader first, and fall back to a plain
  upload. Where the streamer serves the experts they are outside the mapping and the reader stays off, as
  its log line (`direct I/O off`) says. Upstream switches it with `LLAMA_MOE_CACHE_DIRECT_IO`, which the
  engine never sets.
- **The lookup inside the graph** (#33963): on CUDA, for ubatches of up to 8 tokens, the device keeps the
  cache's lists itself and copies its misses from pinned host memory, with no stop at the host per layer.
  It needs no eval callback and a CPU share of 0. The commit keeps it off where the host's lists serve
  the misses: slots the host writes in place, a read-ahead, a lent cache, and layers that run another
  layer's experts. A warm first takes the device's lists back, then hands the warm ones over. The plan
  arms none of it yet.
- **Pinned host experts** (#33612, #33966) apply to llama.cpp's `-lm auto` load only; the engine loads
  memory-mapped (hard rule 2), so nothing is pinned behind its back.

At the 0.58 base (`76559a2`) the cache's four commits are squashed into one again, and the CUDA change that rode
in them (a short row of a float matrix-vector product is one warp's, 0.51.0) is its own commit, touching only
`mmvf.cu`. Upstream's cache moved under the commit in five places:

- **Layers that share their experts** are upstream's physical layers (`phys_il`, #33130), with bindings kept per
  device (#34911): the commit's own aliases and their slot maps are gone, and the fills, the warm and the
  read-ahead reach a layer's slots through its physical layer.
- **Borrowed banks** (#33473): a context may lend its idle cache banks to a wide pass. A lending context never
  borrows, a warm and a read-ahead never write a borrowed group, and a graph run without the banks empties the
  lent slots as it drops the borrowed ones.
- **A draft context shares the target's compute buffers** (#34202); one that lends its cache does not, since
  the lent banks live there.
- **The gate/up/swiglu fusion** (#34973) orders the gate and up views next to each other; the commit orders the
  view of every cached expert tensor with the lookup, so none lands between the expert matmuls.
- **Experts in a CPU buffer that is not host memory** (#34635) are uploaded through the buffer's own read, and
  filled in place only where a fill function is set. The lookup inside the graph no longer stays off for
  looped layers, only where the host's lists serve the misses.

At the 0.60 base (`d5805a3`) the commit moved over unchanged, and upstream's cache gained one thing the engine must
not have:

- **A cache filled when the context is created** (#35301): whole layers, the first ones, uploaded before the first
  graph. The bytes come from where the expert tensors point, and with the streamer that is memory an expert is in
  only once it is routed: the slots then serve bytes nobody read. The gates showed it, on every expert layout, as
  different text and as a cache of which the engine's own warm filled no slot. A fork commit adds
  `llama_context_params::moe_cache_warmup` (true, upstream's behaviour), the engine sets it false and warms the
  cache itself with the experts the model's record names, once they can be read; a lending cache, whose banks are
  not bound yet at that point, is never filled there. Sunset: a public switch upstream.

bmoe drives them through `RunConfig::moe.device_cache_fill_lanes`, `device_cache_read_ahead`,
`device_cache_lend` and `device_cache_warm`, and fills misses from the file with
`core/src/moe/cache_fill.cpp`. Sunset: dropped with the branch if the levers do not earn a place.

## 3d. A model larger than memory is not prefetched whole

The model loader asks the kernel to read every file it maps without lazy ranges ahead of use (a
whole-file `WILLNEED`). For a model larger than the memory that read fills the page cache with pages
that are dropped before they are used, and the load waits for it: on a phone with 22.9 GiB of RAM a
larger model was ready after 46 s instead of 10-14 s, reading ~66 GiB instead of 8-11, and lmkd killed
the server; on a 16 GB Mac the same whole-file advice cost ~90 s against 3-5 s without it
(#627, #777). The fork commit (by @intel00000, brought by @pt7777, `Helldez/llama.cpp#3`) adds the
files' sizes before prefetching and skips the prefetch where they exceed the free memory the CPU
backend device reports, with an INFO line; a model that fits is prefetched as before. One rule for
every platform: the free memory is the backend's own query, no `#ifdef`, no environment variable. On
Linux, Android and macOS that query reports all RAM as free, so the check sees a model larger than the
RAM, not memory other processes hold. Sunset: dropped at the bump where upstream checks the size itself.

A model smaller than the RAM is still prefetched, and on Linux that prefetch maps every page into the
process (`MAP_POPULATE`), where page-cache advice cannot drop it while the mapping lives. The streamer
does not rely on the check for that case: once it has rebound the experts it hands their pages back from
the mapping itself (`ExpertStreamSource::hand_back_mapped`, #837).

## The chat glue: llama.cpp `common` (not the streaming seam)

Separate from the two streaming hooks above, the session (`core/src/engine/session*.cpp`, `turn_*.cpp`) links llama.cpp's `common`
library for rendering the model's own chat template and parsing reasoning output, driving
speculative decoding (with `--mtp`), and applying request-level JSON schemas through the
chat template.
`common_chat_templates_init` / `common_chat_templates_apply` run the real Jinja template the
gguf ships (so Gemma's channel format, Qwen ChatML, etc. all format correctly, driven by the
model rather than hardcoded), and `common_chat_parse` extracts a reasoning model's thinking so
it can be reported apart from the answer. The parser-params wiring lives in its own translation
unit, `chat_parse.cpp` — the PEG parser arena has to be copied across explicitly, or `common_chat_parse`
falls back to a content-only parser (it threw on the first token before the 2026-10-18 base), which is how issue #49 stayed invisible; keeping it separate makes
that seam unit-testable without a model.

A second translation unit, `thinking_control.cpp`, crosses the same boundary for "thinking off".

**Images: llama.cpp's `mtmd`.** `media_input.cpp` is the one file that includes `tools/mtmd`'s
public headers (`mtmd.h`, `mtmd-helper.h`), the library behind `llama-mtmd-cli` and the upstream
server's image input. It opens the projector (`mtmd_init_from_file`, on a device of the registry
when there is one), tokenizes a prompt with its images into text and image chunks
(`mtmd_tokenize`), encodes an image (`mtmd_encode_chunk`) and hands its embeddings back as
`llama_batch_ext` batches with the positions the projector gives them (2-D under M-RoPE), which the
session decodes through its own placed decode, so the arena, the prefill device and the route trace
see an image's graphs as they see a text batch's. The library is built through upstream's own
`LLAMA_BUILD_MTMD` hook, as a library of its own (`libmtmd`), and nothing in it is patched. Like
`common`, it is not a stable API: a submodule bump re-reads these calls. One of them is read before any
load: `mtmd_get_cap_from_file` (marked experimental upstream, the call llama-server makes for the same
question) says which encoders a projector carries, from its header alone, so a projector with none the
engine reads is never paired with a model.

**A LoRA adapter: `llama_adapter_lora_init` and `llama_set_adapters_lora`.** `lora_adapter.cpp` is the one
file that calls them, before the contexts are created as upstream asks. llama.cpp then adds each delta
beside the multiplication it changes: `mul_mat_id(W, x, ids)` stays a node of its own over the base
experts, which is what the streamer serves, and the adapter's tensors are never among those it rebinds.
The gate is `lora_session` (`tests/lora_session_test.cpp`), on every expert layout the fixtures have.

Cancellation uses the existing public `llama_set_abort_callback` for decode and `mtmd`'s `cb_eval`
for image encoding. Each reads the session latch or the current `GenerateRequest::stop` atomic;
the caller owns that flag and the engine borrows it only until generation returns. The encoder
checks the same combined state before reading an interrupted graph's output. This adds no upstream
API or vendor patch.
`enable_thinking` is only a *request* to the template, and many templates never read it, so the
engine renders the template to find out (three renders at open, no model names involved) and, where
the flag is inert *and* reasoning is a structural section of the format, asks for a **continuation**
instead: the `continue_final_message` field of `common_chat_templates_inputs`, plus a synthetic
trailing assistant message, makes llama.cpp's own per-template handler emit that family's "reasoning
is over" span into the prompt. This is why no `<think>` or harmony channel marker appears anywhere in
`core/` — the markers stay upstream, where a submodule bump keeps them current.

Whether the continuation is *binding* is read off `common_chat_params::thinking_start_tag`/
`thinking_end_tag`: a model that declares a reasoning span owns it, so a pre-closed empty one is a
suggestion it can decline (LFM2.5 does), while a model that declares none separates reasoning
structurally and cannot. Both facts come from the loaded model, never from its name.
`tests/think_control_test.cpp` pins all of it against the vendored templates, again with no model.

When neither the flag nor the continuation works, Thinking off uses the existing reasoning-budget
sampler with the first close the handler declares. It keeps an explicit budget or defaults to zero.
The template caps give levels in ascending order, so the engine can prefer a supported off value
or the lowest level without keeping a table. `tests/chat_messages_test.cpp` checks the forced close.

How *hard* a model reasons crosses the same two places. A reasoning effort (`--reasoning-effort`, a
request's `reasoning_effort`) is handed to the template as its `reasoning_effort` variable through
`common_chat_templates_inputs::chat_template_kwargs`, as llama-server hands it; what the engine knows of
a template's levels it reads from `common_chat_templates_get_caps` (`reasoning_effort_levels`,
`reasoning_effort_rejected`), so `core/` holds no list of levels. A reasoning budget
(`--reasoning-budget`, a request's `reasoning_budget_tokens`) is `common/reasoning-budget.h`'s sampler
(`common_reasoning_budget_init`, `_get_state`), built in `chat_parse.cpp` over the span the applied
template declares (`thinking_start_tag`, `thinking_end_tags`) and applied in the session's own
sampling step beside the tool grammar, since the session does not use `common_sampler`. Both are
`common`, re-read on every bump; `think_control_test` and `chat_messages_test` cover them.

### Request-local output constraints

The server maps `response_format` and the top-level `json_schema` field to a serialized schema
on the generation request. The turn's prompt step (`turn_prompt.cpp`) passes it to
`common_chat_templates_inputs::json_schema`. `common_chat_templates_apply` builds the grammar
and parser rule together, including the template's reasoning structure. The returned
`common_chat_params::grammar` is applied by the existing `detail::ToolGrammar` in
`chat_parse.cpp`; non-lazy grammars receive the generation prompt before the first generated
token. The grammar a template ships with its tools is, since the llama.cpp base of 2026-11-25, one
of those: on from the first token, over free text up to the call's opening (the opening token
itself where the vocabulary has one), rather than a lazy grammar waiting on a trigger. Prose in the
reasoning span stays free under it; a call the model opens inside the span is held to it, as the
template's parser ends the reasoning there and reads a call. Speculative acceptance also checks that grammar before accepting a drafted token.

This shares the template and sampling path used for tools. No code calls the JSON-to-grammar
converter directly, no second grammar sampler competes with the template's grammar, and the
request does not change the session's sampling configuration. Each turn creates its own
constraint state, so a following ordinary request is unaffected. The completed answer is
validated after chat parsing, with reasoning kept separate; schema compilation and supported
keywords belong to the pinned upstream implementation. Final validation checks JSON syntax,
not the full schema. Length limits and cancellation preserve partial output and their finish
reason. The integration changes neither upstream code nor the streamed-weight layout.

### Context checkpoints

`context_checkpoints.cpp` keeps its checkpoints in `common_prompt_checkpoint`, the type llama.cpp's
server keeps them in, and copies them with its `update_tgt` / `load_tgt` helpers, which call the public
`llama_state_seq_*_ext` functions with `LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY`. Where they are taken is
the server's rule too, over the user messages `common` finds with the template's message delimiters
(`common_chat_msg_delimiters::split`); the server's loop itself is not a library, so the rule is
written again in `ContextCheckpoints::next_stop`. The restore rule (how far
back a checkpoint may reach under a sliding window) is the server's, and the MTP driver's own state is
saved beside it with `common_speculative_get_state`, as the server does. See [session.md](session.md).

### Speculative decoding

Only the two sources that draft with weights cross into `common`: the model's head (`--mtp`) and a
draft model in a file of its own (`--drafter`, [drafter.md](drafter.md)), and they cross in one
place, `core/src/engine/draft_driver`. That module asks `common_speculative_types_from_gguf` what a
draft file is and builds the driver for it, so no other file of the engine names a kind of drafter. The verify half of the loop — the wide batch, the
acceptance against the argmax or a draw, the KV rollback — is written against public `llama.h` alone,
and so is the n-gram draft source, which is why `--ngram` needs nothing from `common` at all. `core/include/bmoe/ngram_draft.h`
does not even include `llama.h`: it is written over `int32_t` token ids, which is what `llama_token`
is, so the drafting policy stays on the pure-policy side of the seam and is unit-tested with no model
and no native backend (`tests/ngram_test.cpp`). See [ngram.md](ngram.md).

`--mtp` reaches `common/speculative.h`, which is a header of the same `common` library and
includes only `llama.h` and `common.h`. The draft/verify orchestration — running the trained MTP
head, moving hidden states from the target to it, seeding the next draft from the accepted position
— is entirely upstream's; the engine supplies the loop around it and the two contexts it works on.
The driver reads its own mirror of a batch's entries (`common_batch`), not the `llama_batch` the
engine decodes, so the engine copies each batch it hands to `common_speculative_process` into one
(`to_common_batch` in `session_impl.h`): the decode itself stays on the public API.
Worth stating explicitly because the internals it needs (`llama_set_embeddings_nextn` and the
`nextn` hidden-state getters) live in `src/llama-ext.h`, a *staging* header: they are used **inside**
`speculative.cpp`, which is already compiled into the `llama-common` the engine links, so nothing in
`core/` includes a private header and no in-tree patch is involved.

What the engine does own is the pair of contexts. Self-speculation is one model with two contexts
over it — the target, and a draft created with `ctx_type = LLAMA_CONTEXT_TYPE_MTP` — and the engine
builds the draft one itself rather than through `common_speculative_init_from_params`, for a reason
that belongs to this project: **the eval callback is per-context**. The streamer only sees the MTP
block's expert layer if the draft context carries the same `cb_eval`, and `init_from_params` derives
its context parameters from a full `common_params` with no way to inject one. See
[mtp.md](mtp.md).

Unlike the public-C-API streaming seam, `common` is **not a stable API** — it can change
between upstream versions. So a submodule bump may require updating this chat glue in
`session.cpp` / `turn_prompt.cpp` / `chat_parse.cpp` / `thinking_control.cpp`; the build and gates catch a break at
compile time rather than at runtime (`tests/chat_parse_test.cpp` and
`tests/think_control_test.cpp` cover these seams directly). A break that compiles is caught by
`tests/chat_turn_parse_test.cpp`: for every family llama.cpp vendors both a template and a
vocabulary for (`models/templates`, `models/ggml-vocab-*.gguf`), a turn is rendered over the
vocabulary and the model's output read back with the id of each token, as the session holds it.
A template's parser may match its markers by token id: v0.51.0 handed it text alone, and Gemma 4's
turn header showed in every answer. A new family is one fixture row. This
trade-off is deliberate and is also noted at the link site in the root `CMakeLists.txt`. The
gates themselves run with the template off (raw prompt), so they stay deterministic and are
unaffected by this dependency.

### The capacity fitter: `common/fit.h`

Another consumer of `common` is the hardware planner's first stage. `--auto` calls
`common_fit_params` — llama.cpp's own capacity fitter, the one behind its `--fit` flag — to place
weights across the registered devices by projected memory, and reads back which layers kept their
routed experts on the host and what the placed model reserves there for context and compute. That
is everything the second stage (the flash tier) needs, and it is the only thing taken from the
fitter: its host `model` term is not our dense set and is not used for it.

The call lives in exactly one file, `core/src/plan/placement_probe.cpp`, and returns a pure-policy
struct (`bmoe/placement.h`) with no llama.cpp types in it. The planner accepts `fitted = false` and
then plans as if there were no devices at all, so if a submodule bump moves the fitter's signature
the blast radius is that one file and the device axis declines rather than the build failing.
Note that the fitter refuses to run when `tensor_buft_overrides` is already set, so the
experts-on-host constraint is not passed in: it is read out of the overrides the fitter writes, and
enforced by the session, which routes every pattern to the CPU buffer type at load.

## The one ggml behaviour we depend on

That a node marked "needed" is computed and synchronized **before** the non-ask callback,
and that the batch containing the dependent expert matmul runs **after** the callback
returns. This is how `ggml_backend_sched` implements the eval-callback today
(`ggml/src/ggml-backend.cpp`). It is not a stability-guaranteed contract, so:

- the [byte-identity gates](../tests/moe_gates.cpp) assert lossless output, which fails
  loudly if the ordering ever changes;
- CI runs the gates on every submodule bump.

## Per-graph placement (`--prefill-device`)

The prefill device ([npu-prefill.md](npu-prefill.md)) adds no llama.cpp change, but it leans on these
behaviours of the public surface and two naming conventions. All are exercised by gates G16 and G17,
except where noted:

- **The scheduler assigns a backend per graph, from the weight's buffer.** `ggml_backend_sched` looks
  at each weight's `tensor->buffer` every time it splits a graph, so rebinding `buffer`, `data` and
  `extra` (and, for a weight carried to the device in another type, `type` and `nb`) between graphs
  moves the weight's ops. The rebind happens only between `llama_decode` calls.
- **Graph reuse skips that decision.** A graph shaped like the previous one is reused without being
  re-scheduled, so device graphs and CPU graphs are kept to different widths (`--prefill-min-tokens`).
  A llama.cpp change that reused graphs across shapes would break this; G16 would show it.
- **`ggml_backend_tensor_set` is where a backend lays weights out its own way.** The arena writes each
  expert through a per-expert view, and writes each slot tensor once whole at load so the backend
  records its layout for the tensor the op actually reads.
- **A buffer's usage is what a backend reads to decide how to hold it.** `ggml_backend_buffer_set_usage`
  marks a buffer `WEIGHTS` or not, and a backend may lay out and map a `WEIGHTS` buffer for its
  matmul alone (Hexagon with DMA64 maps it for DMA only, and most of its other kernels then refuse it
  at run time). So the engine marks only the matmul matrices `WEIGHTS` and puts every other layer weight
  (norms, biases, scales), as found from the ops the capture graph applies to it, in plain device
  memory.
- **Two context knobs.** `n_outputs_max` bounds the logit rows the context reserves, and a change of
  `llama_set_embeddings`, put back before the next decode, makes that decode redo the compute-buffer
  reservation (`core/src/engine/compute_reservation`). The engine asks once, with the weights on the
  device, so the CPU does not keep a reservation for a graph it never runs. Which setter llama.cpp
  answers with a new reservation is its behaviour, not its API: `llama_set_causal_attn` was the one
  used until upstream #28751 stopped re-reserving on it, and from the bump of #278 the CPU kept its
  all-CPU reservation with every output unchanged (#657). The gate `compute_reservation` counts the
  reservations the request yields, so a bump that changes this fails it.
- **Concurrent uploads into one buffer.** The arena's loader threads call `ggml_backend_tensor_set`
  on different views of the same slot buffer at once. ggml does not document this as thread-safe; it
  holds for the CPU, RPC and Hexagon backends today because each write touches only its own bytes.
  The gates cover the CPU (through RPC); on the NPU only a device run does.
- **Layer weights are named `blk.N.`** The engine selects the weights it moves by that prefix. It is
  the GGUF tensor naming every architecture in llama.cpp uses, not an API: a model that named its
  layers otherwise would keep them on the CPU, correct but not faster.
- **Model state tensors are named `cache_`.** The capture tells the KV and recurrent state apart from
  weights by the `cache_` prefix llama.cpp's memory modules give them, so the prefill can place the
  state where both sides can address it. That prefix is internal naming: if upstream renamed it the
  state would stay in CPU memory, again correct but slower, and `prefill_dev_nodes` in the telemetry
  would drop. Check it on each bump.
- **With no devices given, llama.cpp picks them.** `llama_model_params::devices` left null lists every
  GPU-type device (integrated ones only when no discrete one is found), and the context opens a
  backend on each, layers or not. The engine keeps that choice only when a layer is placed on a
  device (`--devices auto`, the default) or when told to (`--devices all`); with nothing placed it
  passes the CPU alone, because a backend that is merely present takes nodes and rounds wide graphs
  differently. Where it does keep the choice and there is no `--prefill-device`, it drops a device
  whose capabilities (`host_buffer`, `buffer_from_host_ptr`) say it cannot reach
  host memory, and then passes the rest explicitly, repeating that integrated-device rule. If upstream
  changed its selection, only a build carrying such a device (Hexagon) would see the difference. Not
  gated: the host build has no such device.
- **A device that fails to open throws.** Hexagon opens its DSP session in `ggml_backend_dev_init`
  and throws when it cannot. The engine calls it once before the load, catches that, and keeps the run
  on the CPU; the backend caches the session, so the context's own init reuses it.

## Upgrading llama.cpp

Compare the bundled-backend pass in `core/src/plan/hardware_probe.cpp` with
`ggml_backend_load_all_from_path` and `ggml_backend_load_best` in
`ggml/src/ggml-backend-reg.cpp` at every pin change. Keep the module families, registration order
and variant scoring in step, since an omitted family will not load and a different registry
order changes the planner's hardware fingerprint.

Because the submodule pins the `bmoe/expert-ready-hook` fork branch (section 3), a bump
rebases that branch's commits (the hook, and the Hexagon weight writes of section 3b) onto the new
upstream tag, pushes it as a new branch, and re-pins:

```bash
# in a Helldez/llama.cpp checkout: rebase the fork's commits onto the new tag, as a new branch
git fetch upstream && git checkout -b bmoe/expert-ready-hook-<ddmm> <current-pin>
git rebase <newer-upstream-tag> && git push origin bmoe/expert-ready-hook-<ddmm>

# in this repo: move the submodule to the rebased commit, rebuild, run the gates
cd third_party/llama.cpp && git fetch origin && git checkout <rebased-commit>
cd ../.. && git add third_party/llama.cpp && scripts/build-host.sh
cd build && ctest --output-on-failure     # gates must stay green, chat_turn_parse included
```

Three checks hold a bump to what the engine takes from llama.cpp beyond its headers:

- **Entry points asked for by name.** What is specific to one backend is reached through
  `ggml_backend_reg_get_proc_address`, which returns null for a name nobody exports, and the engine then goes on
  without the feature. Every such name is in `core/src/util/backend_procs.h`, and the `llama_contract` test
  (`tests/llama_contract.cmake`) finds each in ggml's sources: a rename fails `ctest`, not a run.
- **Licences.** llama.cpp registers the licence of every third-party library it builds in (`license_add_file`),
  and a bump can add one, as the 0.58 base did with Wuffs and the Vulkan backend's shader compiler. The configure
  (`cmake/llama_licenses.cmake`) fails until `THIRD_PARTY_LICENSES` has a section for each, and names every
  `licenses/LICENSE-*` file upstream keeps.
- **Libraries a backend downloads.** A backend may fetch a vendor's library at configure and ship it beside its
  module (the OpenCL backend's Adreno kernels). `cmake/llama_targets.cmake` lists them in
  `build/bundled-libs.txt` and fails a build that was to fetch one and has none, so a release never goes out
  without it by chance; the release workflows ship each as published, with the licence it came with, and check
  that both are in the archive and the APK.

The chat glue reads `common`, which a bump may change without a compile error. `ctest` runs
`chat_turn_parse` with the rest; on a bump, read its lines too, and add a row when the new
upstream vendors a template and vocabulary for a family it did not have.

When the sunset condition lands (upstream ships the readiness callback) this collapses back
to a plain `git checkout <newer-tag>` against `ggml-org/llama.cpp` with no branch to carry.
Either way the gates are the enforcement. The fragility is not the public
API but the *internal naming conventions* the seam attaches to — the tensor suffixes and
the `ffn_moe_topk` node name are how llama.cpp happens to build MoE graphs today, not a
guaranteed contract, so upstream can rename or restructure them (Gemma 4's fused
`ffn_gate_up_exps` is one such evolution, absorbed with no change since the layout is read off
the file's shapes). The gates are the enforcement: a rename breaks byte-identity before merge
instead of silently corrupting output. Each expert layout has a gate to keep green across a bump.

If a future release moves the two hooks (a stable expert-residency API, say) upstream,
this seam shrinks further or disappears — `core/` does not change.

### A layer of the graph is not always a block of the file

The seam reads a layer's index off its node names (`ffn_moe_topk-<il>`) and a tensor's block off
its name (`blk.<il>.`), and for every architecture before this base the two were one number. A
model that runs a core of its blocks more than once per token breaks that: llama.cpp numbers each
later pass as layers of its own, past the last block, computing from the first pass's tensors. On
the model this base adds, 24 blocks run as 48 layers.

Nothing in the engine names such a model. At capture the hook reads, for every layer of the graph,
which block's weights its nodes take as sources (`RouterHook::block_of`: the first block weight a
layer reads, with the matrix of its indexed matmul, the expert tensor itself, having the last word)
and the order the graph finishes its layers in (`layer_order`, by each layer's last node: a graph
may compute a few of a later layer's nodes ahead of everything, as Hy4 Flash does with its n-gram
lookups, and the order its layers start in would then put that layer first). The streamer then loads a routing
node's experts for the block, the device arena walks its slots in the graph's order instead of
counting up (`DeviceExpertArena::set_graph_order`), and the planner counts a token's demand over
the layers the engine numbers (`ModelProfile::n_layer` against `n_block`,
[hardware-planning.md](hardware-planning.md)). Before this, streaming such a model loaded a later
pass's experts for a block that does not exist and computed on whatever the tensor held: plausible
text, different at every start, and no error. The tiny model `scripts/make-tiny-moe.py --arch
inkling2_loop` is its gate.

Pinned submodule at the time of writing: `Helldez/llama.cpp` branch `bmoe/rc-0.62.0-bump`, commit `2d0a902`: the ten
fork commits rebased onto upstream `ggml-org/llama.cpp` tag `v1.3.0` (`f1abd29`, 2026-12-31, `ggml` 1.4.0), 182 commits
past `d5805a3`. Commits 1-6 and 8 applied cleanly; commits 7, 9 and 10 resolved conflicts against the host MoE cache
tier (`#33248`), BF16 activations (`#33975`), and DFly2 (`#35929`). What moved under the engine at this base:

- **Disk-backed host MoE cache tier (`#33248`)**: adds `llama_context_params::moe_cache_host_size` (a 512 MiB-chunked
  pinned LRU tier between device VRAM and the mapped files). The engine keeps it off (`cparams.moe_cache_host_size = 0`)
  for now, and the fork keeps it isolated from the engine's own paths: a lending cache skips allocating it, `direct`
  in-place writes bypass it only when no host tier is active (or a `fill_fn` is installed), and `prepare_host_cache` /
  `upload_experts` return false when `direct` or `fill_fn` is active so upstream's host-tier tests stay intact on
  unified memory too.
- **Opt-in BF16 activations (`#33975`)**: adds `llama_context_params::type_act`. Upstream disables it whenever
  `cb_eval`, `moe_cache_size > 0`, CPU layers, or LoRA are present, so it does not cover streaming or expert-cached
  runs; the engine leaves it at `GGML_TYPE_F32`.
- **Startup mmap prefetch (`#35518`)**: skips whole-file prefetch in `llama-model.cpp` when host-resident experts exist
  and `act_gpu_layers > 0`. CPU-only runs (`act_gpu_layers == 0`) still skip prefetch only through the fork commit of
  section 3d (`0497868`), which stays.
- **Placement layer count for looped models (`#35707`, `GLM_LOOP`)**: upstream distinguishes logical layers
  (`llama_model_n_layer`) from weight-bearing placement slots (`llama_model_n_layer_offload`, excluding reused trailing
  KV slots). The placement probe reads that count through `common/fit.h` (`hp_ngl + hp_ngl_skip` minus NextN layers)
  into `Placement::n_offload_layers` / `ModelProfile::n_offload_layer`, and `layer_slots` / `host_dense_of` and the
  placement rules count slots in it without naming any architecture.
- **New `HGGC` backend (`#34899`)**: added to `ggml/src/ggml-backend-reg.cpp` between `"musa"` and `"openvino"`,
  matched in `core/src/plan/hardware_probe.cpp`'s `pass_order[]`.
- **DFly2 drafting (`#35929`) and DFlash reserve sizing (`#33537`)**: `common_speculative_init` does not catch
  exceptions thrown by DFly2/DFlash constructors (e.g. non-greedy sampling); `Session::Impl::init_draft_driver` now
  catches `std::exception` and fails the load cleanly.
- **Scheduler re-reserve after device embeddings (`#36083`)**: `llama_decode` sets `sched_need_reserve = true` after
  decoding device embeddings; with `moe_cache_lend`, the next `sched_reserve()` parks and rebinds the lent banks.
- **Chat checkpoints and templates**: LFM2/LFM2.5 (`#36220`) and Ministral 3 (`#35511`) gained message delimiters;
  EXAONE 4.0 / Deep, Spark2.6, and Phonon TTS templates were added. `mtmd.h` / `mtmd-helper.h` and `common/chat.h`
  kept source compatibility.
- **ggml 1.4.0 ABI**: backend modules (`BMOE_BACKEND_MODULES`) built against `ggml 1.3.0` must be rebuilt before
  release (`scripts/gpu-cache-check.sh`).

The 0.60 pin was `Helldez/llama.cpp` branch `bmoe/rc-0.60.0-bump`, commit `2b8a2ec`: ten
commits on upstream `ggml-org/llama.cpp` commit `d5805a3` of 2026-12-23 (b13683), 182 commits past `76559a2`. Nine
are the previous pin's, moved over with one conflict, in the list of a context's default parameters; the tenth is the
cache fill switch of section 3c. What moved under the engine at this base:

- **A lost Vulkan device fails the graph** (#27183) where it used to throw: `llama_decode` returns -3. A lost device
  is recorded from either, a returned error only once the device cannot compute an addition ([measured-planning.md](measured-planning.md)). A loss the backend notices only as
  it synchronizes is reported by the next graph, so what was read in between is checked before it is believed.
- **The fitter measures a drafter that needs its target's context** (#35189). The placement probe measures it the
  same way (`placement_probe.cpp`), so a DFlash drafter is fitted beside the model instead of being charged from its
  file. Its measuring call takes one more argument, the one compile error of this bump.
- **Hints about the tool choice** (#33394): a request with `tool_choice` `none` gets a sentence appended to its last
  user message by default. The engine turns them off (`add_tools`): the sentence is not in the history the client
  sends back, so the next turn would not match the cached prefix from there on.
- **Reasoning levels per dialect** (#35332): llama.cpp states the levels more families take, from their dialect or from
  what their template raises on (gpt-oss among them). A level the request asks is refused as before; a saved one is left
  out of the turn, also where the template raises on a level llama.cpp did not try (`render_with_effort`).
- **CUDA computes several products of one input as a group** (#34307). The planner's layer probe gives each copy of a
  dense matrix an input of its own, so what it times is still one product.
- **The Hexagon toolchain is a manifest** (`ggml/src/ggml-hexagon/toolchain.json`, #34965), checked at configure.
  `scripts/llama-targets.py snapdragon-image` reads the Android image from it, pinned by digest, where it read a
  tag from the release workflow.
- **OpenCL programs are cached on disk** (#31484, #35535, #35699), in the folder the front-ends already give the backend. Entries are
  written once each.
- **Not taken**: `kv_offload_dir` (#34174) keeps the KV of sparse attention layers in a file written while the model
  generates. It is off by default and the engine has no setting for it: nothing here writes to flash at run time.

The 0.58 pin was `Helldez/llama.cpp` branch `bmoe/rc-0.58.0-bump`, commit `2cde998`: nine
commits on upstream `ggml-org/llama.cpp` commit `76559a2` of 2026-12-19, 311 commits past `e43fe3b`. They are the
expert-ready hook (section 3), the three Hexagon commits (section 3b), the RPC shape query, the prefetch of section
3d, the device expert cache squashed into one (section 3c), the CUDA matrix-vector change, and a test fix. The hook,
the Hexagon weight writes and leading slots, the RPC commit and the prefetch moved over unchanged; the fused-output fix
and the cache commit were rewritten as sections 3b and 3c say. The test fix is for upstream's `test-llama-archs`,
which CI's `hexagon-stub` job runs. Its non-host MoE cache config runs where a device accepts a matmul over a view of a
cache bank. Since the leading-slots commit, the Hexagon backend accepts that view and still refuses the fixture's
24-wide F32 down experts, as it refuses any F32 weight whose rows are not a multiple of 32. The context then refuses
the config and the test stopped with exit code 255; that config is now skipped, as on a device that runs no lookup.
What else moved at that base:

- **`llama_model_n_embd_nextn`** (#34462): the width of a model's MTP hidden row, wider than `n_embd` on a model
  with hyper-connections (Qwen 4, DeepSeek V4). The engine sizes its own MTP head's device rows from it
  (`draft_driver_device_bytes`), and since the 0.60 base the planner prices them from it too: the placement
  probe asks the model it measures (`Placement::head_row_width`).
- **Images are decoded by Wuffs**, not stb, which upstream no longer vendors. The engine reads an image's size
  through mtmd's own `mtmd_helper_get_media_meta`, the decoder the encoder runs, so what is refused before
  decoding and what is encoded agree.
- **The Vulkan backend builds its shader compiler** (shaderc, glslang, SPIRV-Tools and SPIRV-Headers, pinned by
  hash) at configure and compiles its shaders on the device: the Android build no longer fetches SPIRV-Headers or
  looks for glslc (`scripts/android-gpu-deps.sh`).
- **Qualcomm's binary kernels for Adreno.** The OpenCL backend calls them for dense Q4_0, Q4_K, Q5_K and Q6_K
  matmuls at prefill width and for flash attention at prefill, on Snapdragon X2 and on Adreno 840/850; decode is
  unchanged. The library is downloaded at configure, under Qualcomm's licence. It stays on, as upstream ships it:
  the Windows ARM64 archive and the APK carry it with that licence (`LICENSE-adreno-opencl-kernels.txt`). 0.57.1's
  Windows ARM64 archive carried the library without the licence.
- **ggml 1.3.0**: a ternary type (`PTQ1_0`, id 143, which leaves a gap in the type ids that every loop over
  them skips by its zero block size), a BF16 compute type, and child schedulers that share their parent's buffers.
  A backend module built against an earlier base must not be loaded by this one.
- **NemoChonk** (Mistral, #35028) loads, with no byte-identity gate yet.

The previous pin (0.56 to 0.57) was `Helldez/llama.cpp` branch `bmoe/cached-expert-views`, commit `135fff3`: two
commits for the device expert cache on the Hexagon NPU (section 3b, #904) on `bmoe/rc-0.56.0` (`a2924f4`): the
device expert cache without its twins (below, #888), on the staged cache fill (section 3c's cache, #877: a device whose buffers the host cannot write in place, such as one whose
backend lays the weights out as they arrive, has its misses read into host staging and uploaded; the staging is
written only once the device's backend is synchronized, it holds one token's misses in a layer (`n_expert_used`
experts) and a batch that misses more is staged in parts of that many, its start aligned to what the fill's reader
reads into without a bounce (`llama_set_moe_cache_fill`'s `dst_align`, the reader's `buffer_align()`), and the
read-ahead and a wide pass's expert fill stay in place only; `7584468`) on `bmoe/rc-0.56.0-bump` (`8248629`). Where no fill
function is set, a miss uploaded from the host experts still goes through upstream's direct I/O reader when the
expert is not pinned, as on the bump alone. Below it, the six fork commits (the expert-ready hook of section 3, the Hexagon weight writes and fused-output fix of
section 3b, the device expert cache of section 3c, the RPC shape query, the prefetch of section 3d) on top of
upstream `ggml-org/llama.cpp` commit `e43fe3b` of 2026-12-11 (214 commits past the previous base, `dd6b0fa` of
2026-12-04). The hook, the Hexagon weight writes, the RPC commit and the prefetch moved over unchanged. The
cache commit met upstream's direct I/O reads, its lookup inside the graph and a bias flag on the layer it is
handed, resolved as section 3c says; the fused-output fix met a rewrite of the SSM concat pass and one new
pass, resolved as section 3b says. `llama.h` only gained `llama_model_n_layer_swa`, and `llama_decode` returns
-1 instead of aborting on a batch past `n_batch`. The scheduler now gives a host weight read by several splits
a copy in each (#33256). The cache commit used to do that for looped layers itself, with a second tensor over the
same bytes (a twin) for each layer that runs another's experts. The twins are gone: upstream's copies also cover a
run without the cache, and a weight's scale (NVFP4, FP8) is registered under the weight, so a twin had none and the
graph asserted (#888). The looped gates hold it, one of them with NVFP4 experts.

The previous base (`dd6b0fa`, 0.52 to 0.55) brought **Qwen 4** (#33626). Its files are the `qwen4exp` architecture Qwen3.8-Flash-Next already
streams on, with three additions the engine takes as they come: a tokenizer pre-type `qwen4` (Qwen 3.5's
split, tiktoken-encoded), the 40-layer 35B-A3B, and blocks with a dense feed-forward where a file declares no
experts. The template's compact `<think></think>` layout and its `tool` role are parsed by `common`'s
Qwen3-Coder parser, which the engine already calls. Four other things moved under the engine at this base.

- **Matmuls of FP8 and NVFP4 weights take a scale** (#28898). A weight whose type keeps its scale outside its
  blocks (`ggml_needs_scale`) is multiplied through `ggml_mul_mat_ext` / `ggml_mul_mat_id_ext` with its scale
  tensor, and ggml aborts on a plain `ggml_mul_mat` / `ggml_mul_mat_id` of one. The engine's own matmuls (the
  probes, the arena's support question) build theirs through `core/src/moe/weight_matmul.h`, with a unit
  scale. `bandwidth_probe_test` runs every such type, and it aborted before.
- **Old FP8/NVFP4 files are refused.** A model file of these types without its `.scale` tensors no longer
  loads ("re-convert the model"). A `MUL_MAT_ID` node may now carry the scale as `src[3]` and an activation
  scale as `src[4]`. The engine reads only `src[0]`-`src[2]` of it, and the expert-ready hook still fires
  before the CPU applies the scale.
- **Recurrent states are read in place** (#28841). The gated delta net and the SSM kernels read a view of
  the cache's state instead of a gathered copy wherever a ubatch needs no rollback snapshot, no zeroed state and
  no cell moved: every context without speculation, the drafter's included, takes the new path on most
  ubatches, and a context that keeps rollback slots (MTP, the speculative verify) keeps the gather. The graph
  differs between the two (a gather or none), so it is rebuilt when a ubatch changes side; the router hook
  finds the state by the cache's base name through either.
- **Metal's iPhone default goes back to one command buffer per graph** (#33050 reverts #31815), where the
  previous base split a graph into eight there. iOS may stop a command buffer that runs too long, so a
  long prefill on an iPhone is the case to watch.

The base also brings MiniCPM5 MoE, Apertus v1.5, RAON-1-mini and Amazon Ergo, which load but have no
byte-identity gate yet, and fixes upstream's MoE cache on a looped model across two devices (#33101).
`ggml_op` gained internal ops (`GGML_OP_CUSTOM` with no function, #33000) and ggml's version moved to 1.2.0;
a backend module built against the previous base must not be loaded by this one. `llama_batch` and
`llama_decode` are still deprecated for `llama_batch_ext` and `llama_process`: the engine's decode path is
still written on the first two, which work as before, and the build keeps a deprecation a warning where it
treats warnings as errors. Moving to the new batch is owed before upstream removes the old one.
The hook still fires ahead of upstream's tiled `mul_mat_id` path, which G4 proves. Each bump gets
its own fork branch and the
previous ones stay, so every commit an old pin names remains reachable (see `.gitmodules` /
`git submodule status` for the current pin).
