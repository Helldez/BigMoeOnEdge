# Hardware planning (`--auto`)

The engine exposes a lot of knobs, and almost every one of them has a right answer that depends on
the machine rather than on taste. `--auto` derives them instead of asking, and prints the fact
behind each choice so a run can still be explained afterwards.

```
bmoe-cli -m model.gguf --auto                   # measures, plans, runs. Nothing else to do
bmoe-cli -m model.gguf --auto --plan-explain    # ...and print why it chose what it chose
bmoe-cli -m model.gguf --plan-only              # print the plan and exit, without loading the model
bmoe-cli -m model.gguf --auto --no-probe-io     # plan from free facts only, touching no storage
bmoe-cli -m model.gguf --auto --probe-mem      # ...and measure what this machine will let us KEEP
```

It is opt-in. Without it nothing changes.

## What runs where, so the rest of this document is not misread

A machine with an accelerator uses it. The first stage is llama.cpp's own capacity fitter, and
whatever it places on a device is placed, computed there, and none of the rules below touch it: the
plan carries its `n_gpu_layers` and its override patterns straight into the load. On a box with
24 GB of VRAM and a 150 GB model, the attention, the dense set and the experts of every layer that
fits are on the GPU. Nothing on the host side touches them either: the streamer serves only
experts the load left on the host, and the dense policy re-homes only tensors whose buffer names
no device other than the CPU (a device layer's weights live in that device's buffer, and
rebinding them onto host memory left a Metal run printing garbage).

What this planner owns is the residue - the expert tensors the fitter left on the host because
there was no room - and those are the ones it streams from flash. **Those** cannot be computed on a
discrete GPU, and the `extra-offload` line in every plan is about them and only them, never about
the fitter's placement. The reason is in "Why the obvious route is closed" below, and it is not a
choice: a streamed expert exists by having its `data` pointer rebound onto memory this engine
reserved, and a discrete device cannot read that memory through anything the public API offers
today. Upstream is stuck on the same step - its own expert-streaming PR has been open since July,
and the neighbouring issue says the fix needs a change inside `ggml_backend_sched_compute_splits`,
which is a fork.

One public route has since appeared beside it: llama.cpp's experimental device-side expert cache
(`moe_cache_size`), which keeps hot experts of host-resident layers in device memory and computes
them there. The planner arms it as the device tier of the expert cache, where every layer's dense
part is on a card and the card computes the experts faster than the host (`choose_device_tier`,
below, and [measured-planning.md](measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)).

## Two stages, one composer

Placing tensors across compute devices is a capacity problem, exactly solvable from tensor sizes,
and llama.cpp already solves it: `common_fit_params` loads the model with `no_alloc`, measures the
projected memory per device, and if it does not fit first shrinks the context, then moves weights
from device memory into system memory — per class inside each layer, attention first and the
sparse expert tensors last. It sees every backend through ggml. The comment above it reads
*"assumes system memory is unlimited"*, and that line is where this planner begins.

So `--auto` runs in two stages. The **first** is the fitter, called behind one adapter
(`core/src/plan/placement_probe.cpp`, the only file that touches llama.cpp's `common/`), which
answers: which layers keep their experts on the host, and what the placed model reserves there for
context and compute. The **second** is this planner, sizing the flash tier on what is left. The
session then loads with the fitter's `n_gpu_layers` and override patterns rather than a hard-coded
zero.

Three of the fitter's answers are read rather than trusted. Left at 0 it picks the model's full
training context, so our context is always the pin. Where the context checkpoints and the context
leave the expert cache under a token cycle and the person set neither, they give way, in that order:
the checkpoints halve down to one (the end of the last prompt, where a follow-up most often
diverges), then the context halves, the fitter placing again at each length, down to
`PlannerPolicy::ctx_min_auto` (4096, the fitter's own `--fit-ctx` default) and never under
`RunConfig::ctx_for_clients` (16384), what the server offers the clients it serves: a coding agent's
first request alone can be 10k tokens, so the server's own context stays and only a longer one
nobody set gives way. The first plan whose cache
clears its floor is kept; where none does, nothing changes. A value the person set is never moved,
only named as the lever. The probe opens its
context as the session does, with sliding-window layers holding their window rather than the whole
context (llama.cpp's own default is the whole context; its server and CLI turn that off too). On a
machine with no GPU it leaves
`n_gpu_layers` at its default, which means "all", so devices are counted instead: the placement is
applied only when every device the fitter gave bytes to was measured to have memory of its own and
states its size. Where one reads the host's memory, the fitter has counted one pool twice, and the
placement is quoted under `placement-declined` and not applied. Asking the machine instead of those
devices let an NPU on a phone vouch for the GPU beside it, and 2106 MiB went "on devices" that the
plan's ledger never held. Because one such device sets the whole placement aside, the fitter is not
asked of it where a device with memory of its own is there: on a desktop with a 32 GB card and the
processor's integrated GPU, the integrated GPU took a share, and the card's placement went with it,
leaving a model that fit the card decoding on the CPU. And its host
`model` term is neither the file nor the dense set, so dense bytes come from the gguf profile and
only the context and compute reservations come from the fitter — the one thing it knows that the
profile does not, and 605 MiB the earlier budget had overcommitted on the desktop.

**Every backend goes through the same steps, in the same order.** Listing the devices
(`probe_hardware`) reads only what each one declares (`ggml_backend_dev_get_props`): it opens nothing
and asks no buffer type anything, because it runs in every process that looks at the machine, the
server's included, outside the isolation below, and what is safe to ask a backend before it is opened
differs from backend to backend. In 0.51.0 the largest-buffer question was asked there, and OpenCL
answers it from a context that only opening the device creates: the server crashed on every Adreno
phone. Everything that needs the device is in `probe_device_memory`, the first step of the device
probes (in the isolated child where there is one): open the device, ask its own API the two memory
questions (`native_memory`: whether its memory is the host's, and the heaps it calls its own; each
backend's line answers both, `Unknown` or nothing where its API has no answer), then its buffer types
(the largest buffer, the host buffer), then close it. A device that will not open (no backend, or
a backend that throws) is unusable, and no probe after it asks it anything, whether the probes run
in a child or in the process itself.

The memory-topology fact can come directly from a device API, rather than from an allocation's
effect on the host's available-memory counter. The Apple adapter reads `hasUnifiedMemory` from
`MTLCreateSystemDefaultDevice()`, but applies the answer only to a ggml `MTL` device whose public
description exactly matches that native device's name. The pinned Metal backend uses that default
physical device. A virtual device with a suffix, a different description, or an unavailable API
does not establish that identity and leaves the native fact `Unknown`; the existing differential
probe can still supply an answer. This is an identity check in the adapter, not a rule that guesses
a memory topology from a model name.

The same holds for every backend whose ggml device type does not say it (`native_memory_probe`, one
answer per API). Vulkan, CUDA and SYCL report an integrated device as `IGPU`, which is read as shared
before anything is measured. Their `GPU` is not the opposite claim, but Vulkan's driver makes that
claim in a type of its own: `VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU` answers "its own memory" for the
device whose `deviceName` is ggml's description, `INTEGRATED_GPU` answers "the host's", and any other
type nothing (read through the loader the backend loaded, as below). Without it, a discrete card on
Vulkan was settled by the allocation delta alone, which in a container reads figures that move with
everything else; read as shared, the card's memory was charged to the host and the model streamed
(#775). A native answer is not measured again: the delta decides only what no API answered. Metal and
OpenCL report every device as `GPU`: Metal is asked as above,
and OpenCL answers `CL_DEVICE_HOST_UNIFIED_MEMORY` for the device whose `CL_DEVICE_NAME` is ggml's
description, through the OpenCL library the backend itself loaded (nothing is linked or loaded for
it, so a system without OpenCL is unaffected). The allocation delta is what is left where no API
answers. It reads the host's available-memory figure, which on a phone moves by hundreds of
megabytes while the system reclaims, and it gave the same integrated GPU of a 12 GB phone both
answers on consecutive loads: as memory of its own, the capacity fitter's placement of the output
head there was applied, and its one layer on a device ruled out the NPU prefill.

A direct shared-memory answer takes precedence over a later allocation-delta estimate: available
memory may rise while the kernel reclaims other pages, so that difference cannot turn a known
shared pool into separate memory. A native separate-memory answer is not changed into `Unknown`,
and other backends retain their existing differential probe. The pure planning rules still read
the same tri-state property: only a known separate pool adds capacity; the bandwidth measurements
still decide whether moving compute is worthwhile. This topology correction does not establish
that an entire automatic run fits or completes under memory pressure.

**A device that shares the host's memory can still have some of its own.** The firmware of a machine
with an integrated GPU may set memory aside for it before the system boots (a UMA frame buffer, from
a few hundred MB to tens of GB on some APUs). The system never counts that memory: it is in neither
`memory_total` nor the residency budget. ggml's figure for the device cannot recover it either: for
an integrated device the Vulkan backend reports the sum of every heap the device can map, the host's
among them, so the difference between that and anything the host reports is not the reserved part.
The profile carries it as a fact of its own (`ComputeDevice::private_memory_total` / `_free`), from
two readings: the device's local heaps through its own API (`native_memory`; Vulkan's
`DEVICE_LOCAL` heaps through the loader the backend already loaded, with the budget the driver
states for what is free), and the memory installed as the firmware reports it
(`HardwareProfile::memory_installed`: on Windows `GetPhysicallyInstalledSystemMemory`; on Linux the
firmware's memory map the kernel keeps, `/sys/firmware/memmap`, its "System RAM" and "Reserved"
ranges summed by `pio::firmware_map_bytes`, readable by any process where the platform has one, x86;
elsewhere 0). The Linux figure is an upper bound: a reserved range can be one a device decodes
rather than memory, which widens the gap by that much. A driver that reports the host's own pool as
device-local reports gigabytes, well past such a widening, and a firmware that leaves its reserve out
of the map instead of marking it narrows the gap and leaves the device the host's memory. The local heaps count as the device's own only where all of
them fit in the gap between installed and counted memory (`detail::private_memory`). A driver that
reports the host's own pool as device-local, as some integrated GPUs' drivers do, reports more than
the gap holds and gets nothing; so does every machine where the installed size is unknown, and
unified memory the system counts whole has no gap at all. On a 16 GB laptop whose firmware set 1 GiB
aside (the system counts 14.83 GiB), the two device-local heaps read 768 + 256 MiB: 1024 MiB of its
own.

What a rule may credit of it is less: the part the backend's buffers can actually use. A buffer is
placed whole in one heap, and where no heap takes it the backend puts it in the host's memory. On
that laptop a 4.8 GB model held on the GPU raised the reserved memory in use by 38 MiB and the shared
by 5.1 GB, because ggml's Vulkan buffers are 1 GiB (its largest buffer of the device's type,
`ggml_backend_buft_get_max_size`) and neither heap holds one. So `private_memory_free` is the whole
buffers the largest device-local heap takes: 0 there, and on a machine whose firmware gave the GPU
96 GiB as one heap, 95 of the 95.6 free.

This is not the opposite of `shares_host_memory`, which stays `Yes`: the device reads the host's
memory for everything that memory is read through (host buffers, rebinding, the prefill), and the
capacity fitter is still set aside on it. The private part is extra room for what the device keeps in
buffers of its own, and the one rule that reads it is the move of a whole model onto that device
(below).

What the host holds of a placement is read off llama.cpp's own assignment, not a share of the dense
set by layer count (`layer_slots`, `host_dense_of`): `n_gpu_layers` counts slots from the top, the
output first, then a multi-token-prediction head's blocks, then the blocks downwards, and the input
layer, which holds the embedding tables, never leaves the host. The head's blocks are slots whether
the run loads the head or not, and llama.cpp's fitter puts them on the output's device, so a split
the plan redraws over several cards hands them back to that card: one drawn over the blocks and the
output alone placed one slot fewer than `n_gpu_layers` asked for, and the load was refused. So the host figure is the blocks below the first device slot (each block's own
bytes), the tables whole, the output head where it was not moved, and the little outside the blocks
(the final norm and the like). A share by layer count counted a table the host always holds at the
fraction of blocks left there: with every slot on a card, none of a 27 GB per-layer table; split,
part of a table the run leaves mapped, which the ledger then charged and the cache lost. It also put
one block too many on the device, since the output takes the first slot. With the tables in the host
figure, the ones the run leaves mapped come out of the dense reservation as they do without a
placement.

Two outcomes of the first stage end the plan early, and both are stated: if the host residual
fits in RAM the experts stay resident and nothing streams (the classic `-ot exps=CPU` offload);
if every layer's experts land on a device, nothing is left for the streamer. A model with no
experts ends it too, before any rule weighs memory, but the fitter's placement is applied first: it
is what puts a dense model on a card, and the plan used to stop before it, leaving the model on
the CPU at a fifth of the card's speed. Where the card takes only a part of a dense model, its graph
may be narrowed, as below ([the widest graph](#the-widest-graph)).

The placement is loaded as the fitter projected it, split included: `--device-split` names each
device it put layers on, in its order, with its own count. Without it llama.cpp divides the layers
by free memory, which is not the division the fitter sized each device's share for; on two 16 GB
cards that handed one of them a 17 GB allocation (#321). Two other things follow from a placement.
No prefill device is armed over it, because that device loads as the model's only one and every
placed layer would land on it. And under `--overlap` the session turns off llama.cpp's offload of
host-weight matmuls in wide graphs: a streamed expert is waited for inside the CPU's matmul, and an
offloaded one is copied to the device before its read has landed (a Metal run printed blank lines).
Serial streaming keeps the offload, since its experts are in place before the matmul starts.
So where layers are placed and no device expert cache is armed, `--auto` turns a front-end's default
overlap off (the server's), with a `[derived]` line that says so: kept, every host-held weight of a
prompt runs on the cores. On a laptop with a discrete GPU and 25 of 41 layers placed that cost 2.1x
of the prefill on a 2.7k-token prompt and 4.5x on a 20.7k one, and bought no decode (#645). A
caller who sets `--overlap` keeps it, and the plan line says the prompts stay on the cores.

A layer's experts are never split between the two. The fitter's partial layer can overflow a share
of its FFN to the host (`ffn_down` here, `ffn_gate` and `ffn_up` on the device), and the streamer
cannot serve half a layer: it loads a layer's experts as a set. So any pattern that moves part of a
layer's FFN brings all of that layer's experts to the host with it, where they are streamed. A split
given by hand is refused at load, by name.

## The unit everything is priced in

Most knobs in a plan are decided by **one fact**: the lane count by the storage curve, `o-direct` by
whether uncached reads return correct bytes, the thread count by a sweep. For those, a rule that
reads the fact is the right shape and nothing below applies.

Four decisions are not like that, because they are **trades**. RAM given to the dense set is RAM
taken from the expert cache. A group moved to a device frees host memory and adds graph crossings. A
narrower prefill hands its reservation to the weights. These compete, so they have to be priced
against each other in one unit, and that unit is **seconds per byte of weights**.

It is available because batch-1 decode is bandwidth-bound: every weight is read once and multiplied
once, so a GEMV's cost tracks the bytes it sweeps exactly as a read's does. Flash, RAM and device
memory become directly comparable — which is what lets the flash tier enter the objective function
at all, and is the one thing no other placement solver does. `--fit` upstream does static memory
accounting and disables itself under `-ot`; ATSInfer solves the same knapsack with a 15k-line fork,
CUDA only, RAM↔VRAM only.

`core/src/plan/allocate.cpp` prices every legal lane for every group, ranks the candidates by
**seconds saved per byte of RAM**, and spends the budget down that list. The expert cache is one
more candidate on the same list — a fractional one, above its own model-derived floor — rather than
a special case that receives whatever is left over. That matters in two directions: the old residual
handed the cache more than a hit was worth on a machine with room, and handed the dense set memory
that would have bought more hits on a pressured one.

The model is decomposed by **access shape**, not by role, because that is what decides residency:
a 30B MoE reads every byte of its attention weights per token and one row of its embedding table,
and pricing both as "dense weights" prices things three orders of magnitude apart identically.

Three rules keep the cost model from becoming an oracle, and they are load-bearing:

1. **An unmeasured number may never justify a move.** A missing fact makes a candidate ineligible,
   never cheap. Every decline names the measurement it was owed.
2. **A device must win by a margin, not merely win.** Half the plausible levers this engine has
   tried lost on measurement; a planner built to believe its own model would rediscover every one of
   them with confidence.
3. **The plan that streams nothing stays reachable**, because residency beats streaming whenever
   residency is available.

A token's compute is priced per group from the host's probed rate on the model's own format and
layer (`bytes_per_token / rate`), and the cache's hits from the model's routing replay or the linear
credit. Neither is the whole of what a one-token decode pays: per-op and thread-synchronisation
costs do not show in a matmul probe, and a cache can serve less than a few hundred replayed tokens
did. On a 12 GB phone a plan said 0.037 s/token and the run measured 0.107, compute alone ~64 ms.
So every load records what its decode cost (`MeasuredKnobs::decode_*`: compute per token at its
thread count, hits at its cache budget, under its placement), and the next plan of the same
configuration scales every group's compute by the measured-to-predicted ratio and the credited hits
to the measured ones, never above the replay, and says so in a `decode-cost` decision
([measured-planning.md](measured-planning.md#step-5-the-decodes-own-cost-the-coefficient-a-runs-counters-correct)).
A figure measured at another thread count or placement is not used.

### The term a bandwidth ratio cannot see

The device decision is where a cost model earns its keep or discredits itself. Bandwidth alone would
have recommended an offload **measured at 0.53x**: the probe read that device at 20 GiB/s against the
host's 12. What it could not see is the graph crossings. Dense and expert halves alternate per layer,
so a split placement crosses the host/device boundary twice per layer; the contiguous-block shape
that should have put the boundary in one place was swept 0/2/4/8 and went **2.398 to 0.587 tok/s**,
with N=4 and N=8 faulting — while the I/O half of the trade did exactly what this cost model predicts
(cache hits 48% → 73%, re-reads 84.5 → 5.2 per token). Merely *registering* a device cost 61
crossings per token with nothing placed on it.

So crossings are a priced term (`ComputeDevice::split_seconds`, measured as one token's hidden state
copied to the device, one op run there, and copied back), and **while their price is unmeasured no
group is placed on a device** and the plan says which measurement it was owed. Two
further costs a single-GEMV probe structurally cannot see were also paid on that machine: the offload
disabled Flash Attention, and quantized kernel quality is not uniform — the fast path was name-gated
on the expert tensors, so dense weights at 2–4 bit fell to generic kernels while the CPU had
hand-written dotprod.

Correctness gates speed: a device that does not reproduce the CPU's answer on the probe graph is
excluded before its rate is looked at, and a device that advertises host pointers must honour one
when handed it.

### The plan is a value

`--probe` measures, `--plan` says what it would do and exits, `--plan-run` does it (`--auto` is an
alias). `--plan` prints the exact `bmoe-cli` line that reproduces the plan, because a plan that can
only be executed is an oracle and an oracle cannot be falsified — everything this repository knows
about performance was learned by A/B-ing one lever at a time. Any flag typed by hand is a pin the
planner may not touch.

A pin is also priced. A `--cache-mb` typed by hand is the cache the run gets, so the plan's
`predicted` is the allocation at that budget (its rate, its credited hits, its worst case), not the
one the planner would have chosen; and `--moe-stream` pinned off is the mapping reading the whole
file, priced as such, with the plan declining streaming because the caller turned it off. That is
what lets a front-end try a value before keeping it (`POST /api/plan/try`, docs/server-api.md): the
rules run again on the facts already measured with the value pinned, and the price they give is the
price the run would have.

At the end of a run the plan's prediction is compared against what happened, with the credited cache
hit rate beside the measured one (`plan: predicted P s/token, measured M (E%); cache hits credited
C% from this model's routing, measured D% in decode (A% with the prompt)`; without a curve the
"from this model's routing" is absent). Both hit figures are for decode, which is what a token is
priced at.

### The cache priced on the model's own routing

What a cache hits is decided by routing, and routing is a property of the model and of the kind of
prompt, not of the machine. So the plan prices the cache on the model's own **hit curve** when it has
one ([measured-planning.md](measured-planning.md#step-1-the-cache-sized-from-the-models-own-routing)):

- **The record.** A streamed session keeps the experts each MoE layer asked the cache for during its
  first tokens (`--routing-record`, default 256 decoded tokens and the last 256 of the prompt). It
  asks the graph for nothing and stops by itself. `Session::routing_record()` returns it as a value
  (`bmoe/routing.h`).
- **Where it lives** is the same for every front-end (`ModelRecords`): the per-user data folder under
  `routing/` (`bmoe-cli --routing-dir DIR` names another, `""` none), one file per model named by
  `model_fingerprint()` (a hash of the
  file's size and of bytes sampled across its content, so a copied or renamed file keeps its record
  and two models of one shape do not share one).
- **The curve.** The next `--auto` hands the record back (`AutoPlanOptions::routing`); `attach_routing`
  checks it is this model at this top-k (same experts, same blocks, same expert bytes, at least
  `k_routing_min_decode_tokens` decoded) and replays it through the engine's own LRU at
  `k_hit_curve_points` sizes from nothing to the whole expert set. The result is
  `ModelProfile::hit_curve`, a monotone `hit_share(bytes)` over the whole set. The replay is the
  engine's accounting, checked two ways: on the archived phone traces it matches
  `scripts/route-replay.py` to the third decimal, and in the gates (`G2r`) it reproduces the hit rate
  a real streamed session measured.
- **The ranking.** With a curve, the cache enters the ranking as pieces of the curve's upper concave
  hull, densest first, so it walks the curve from the floor as far as each next byte is worth more
  than a resident group; the credited hit rate is the curve at the size it gets, tagged
  `[measured on this model]`, with a `cache-hits` decision saying what it was replayed from. A host
  cache that serves only part of the set (the fitter placed some layers' experts on a device) is read
  at the whole-set size it stands for.
- **Without a record** (the first load of a model, or one that does not fit: another model, another
  top-k), hits are credited linearly in the fraction of the expert set held, as before, and the plan
  is byte for byte the one it was before the curve existed (a rejected record adds one `cache-hits`
  line saying why).

### Lossless knobs measured on the first answer

The decode thread count and `--overlap` change no output, and which setting decodes faster is this
machine's answer for this model, not a rule's: the thread rule from core classes was withdrawn in a
day (below), and overlap measured faster on two machines with nothing in the plan able to say where
it stops paying (#294). So when the front-end has a place to keep the verdict, the plan arms a
measurement instead of a guess ([measured-planning.md](measured-planning.md#step-2-lossless-knobs-settled-on-the-first-real-request)):

- **The trial.** `--trial-threads N[,M]` names one or two decode thread counts to try against
  `--threads`; the plan picks the ones nearest the incumbent among the running sums of the core
  classes (where a barrier starts waiting on a slower class), every core, and one thread per physical
  core where all are alike (the cores over the hardware threads each one runs, as the kernel's
  topology reports them; half the cores where it reports nothing), less a count above the incumbent that the plan's own thread sweep measured short of the
  margin over it: the sweep ran it with every core to itself, a decode runs it beside the expert
  reads, so a count that could not win alone cannot win there (on a phone, eight threads against
  four, every core, decoded each token about twenty times slower). A count below the incumbent is
  still tried: what the reads take from the cores is what the sweep cannot see. `--trial-overlap` tries the other overlap setting. Once the cache's hit rate has
  settled (two windows in a row within two points), decode windows of `--trial-window` tokens
  (default 8) alternate incumbent, candidate, incumbent, every candidate window between two of the
  incumbent's, three rounds a candidate, on the user's own answer. A candidate wins only if it
  decodes faster by `min_backend_win` (10%, the device rule's margin) in the median of its rounds'
  ratios against the mean of the two incumbent windows around it, so a drift linear over a round
  cancels and one stalled window does not decide. A candidate stops early once the median can no
  longer make it a winner, or after one window that ran apart from the incumbent: every token of it
  slower than the incumbent's slowest by more than the incumbent's own range and the margin. That
  window is cut before its end once more than half of its tokens are past that bar and its seconds
  exceed what the whole window may spend inside it: its mean and its median are then past the bar
  whatever the rest would take, while a stall elsewhere in the machine, which slows some tokens of a
  window and not most, still runs to the median of the rounds. The
  thread count is measured first, then overlap
  starting from its verdict. Both together take about 200 decoded tokens after the cache settles
  (fewer with one thread candidate), spread over as many turns of the session as that needs: a
  request that ends inside a window drops it, and the next takes up where the trial stood. A
  one-shot `bmoe-cli` run shorter than that keeps what it finished (the thread count's verdict, or
  nothing), and the next plan measures the rest. The policy is `KnobTrial` (`core/src/engine/knob_trial.h`), fed per-step
  timings and unit-tested on synthetic ones (`knob_trial` test).
- **What switches live.** The thread count through `llama_set_n_threads` (prefill keeps its own
  count). Overlap by giving the streamer's first read lane a worker of its own or taking it back,
  with the expert-ready hook registered or not, between two decodes; it needs streaming, the hook,
  and every layer on the host, since with one on a device overlap also changes how the context
  offloads, which is fixed when it is created. `--io-threads` is left out: it is already measured on
  the model's own file by the storage probe, and changing it would reopen every reader.
- **Lossless, checked.** Gate `G24` decodes a 120-token answer while the trial switches threads
  (2, 1, 4) and overlap, and across four turns that each end inside a window, and every answer is the
  resident one.
- **The verdict** stays for the rest of the session and is returned as a value
  (`Session::measured_knobs()`, `bmoe/measured_knobs.h`). The front-end keeps it beside the model's
  routing (`ModelRecords`, the per-user data folder under `routing/` for every front-end): one file per model, a line
  per machine and engine, keyed by `hardware_fingerprint()` (core count and classes, total memory,
  each device's name and own memory; never a rate or a free-memory figure) and the engine version.
- **The next plan** of that model on that machine and engine (`AutoPlanOptions::knobs`) starts from
  it, states `--threads` and `--overlap` as `[measured]` with "measured on this model" and the gain,
  and measures nothing. A measured count keeps prefill at the count it would have had
  (`--threads-batch`). A verdict on overlap is not applied where layers sit on a device.
- **Off** (no place to keep a verdict, `PlanRequest::measure_knobs` false) and with nothing stored,
  the plan is byte for byte the one before this existed.

## Backends this build can even see

The planner enumerates what ggml registers. A backend the build did not compile in, and did not find
beside the executable, is a device no rule can consider — so the plan reports "no accelerator" on any
hardware, forever, and that is a property of the build printed as a property of the room.

Every release is built with the backends as modules (`BMOE_BACKEND_MODULES`, the top-level
CMakeLists): `register_backends()` loads them from the executable's own directory before
enumeration, and from there only - a lone binary copied without its libraries reports a machine
with no accelerator, and a module left in the working directory is not picked up. Which modules a
release carries is decided by the build host's toolchain, not by a list per OS: Vulkan, OpenCL and
Hexagon in the APK, Vulkan in the Linux and Windows archives, Metal in the macOS one; a module a
user builds with another toolchain and drops beside the binary is loaded like the shipped ones.
`--overlap` survives the move because the fork's hook is reached through the CPU backend's registry
rather than linked ([seam.md](seam.md)).

The profile records how many backends came linked, how many were loaded at run time, and whether
anyone looked at all, so the plan keeps three answers apart: *this machine has no accelerator*,
*this build carries none*, and *nobody went to look*.

None of this writes a backend or forks one. Every backend comes from ggml; the planning rules ask
about **properties** — `shares_host_memory`, `host_buffer`, `host_ptr_buffers`, `needs_repack`,
`runs_expert_op`, `runs_expert_view`, `addresses_one_expert`, `identity_ok` — and never infer hardware from a name. An adapter may match a
backend's public device description to a native API's device identity before recording a property,
as the Metal memory-topology probe does above. That is how an NPU with two native quant formats
excludes itself without a line in the rules written for it.

## The two invariants

**Decline instead of guessing.** Every probed fact is a tri-state, and `Unknown` is an input rather
than a defect: a knob whose deciding fact is missing keeps its default and is reported as
`[unprobed]`. A plan full of `unprobed` lines is a list of the measurements the project still owes
itself, which is worth more than a plan that invented values for them.

**Nothing lossy arms itself.** Expert dropping, substitution and route-ahead change the output and
make a run irreproducible. They are never turned on by a plan, at any quality budget, on any
machine. A caller that arms one keeps it, attributed to `[operator]`. The KV cache's type is the one
lossy default, and it is the engine's, not the plan's: `q8_0` unless the caller says otherwise.

Inside a lossy lever the caller armed, the planner still settles what is only a matter of cost.
Route-ahead's prediction ranks experts with one gate GEMV per layer per token, over the gate's own
float weights or over an int8 mirror of them: a quarter of the bytes, plus a quantization of the
activation per call. Which is faster is bytes against arithmetic, and the two machines it was
measured on answered in opposite directions, so it used to be an instruction-set `#ifdef` that was
right on one of them. Now the probe times both on the run's own kernels (`core/src/moe/gate_gemv.cpp`)
over a gate of the model's shape, layer after layer, and `--gate-mirror` takes the faster, a tie
to the mirror (the probe runs alone, and a decode beside it only makes bytes dearer). Both kernels
are portable C, so every target has both and only the timing decides. Without `--auto` the session
runs the same timing at load when the knob is `auto`.

A third rule falls out of the first two: **a knob you passed by hand is never overwritten.** Flags
and `BMOE_*` env overrides both count as the caller speaking.

## The flow

1. **Probe** the model from its gguf metadata (nothing loaded, no tensor data read) and the machine
   from what it reports for free.
2. **Classify the regime** — a ratio of the two, never a property of either. The whole model inside
   the residency budget is `fits`; only the dense set is `experts-stream`; not even that is
   `dense-oversized`. Both are weighed on what the run has to hold: the embedding tables the graph
   gathers by row are left out, since the run can always leave them mapped (step 4 decides whether it
   does when the experts stream; held whole, llama.cpp reads a large table's rows as a token asks,
   and one it reads whole at load is small enough for the margin below the budget). A list the caller
   pinned (`dense-mapped`) leaves them out only where it names every one. Weighed with the tables, a
   model whose per-layer table alone is larger than the machine was called `dense-oversized`, and its
   plan said "not even the dense weights fit", while its dense set held in a quarter of the memory
   (#664); and a model held whole beside its table streamed for the table's sake.
3. `fits` **declines streaming and says so**: on that machine reading experts from flash only adds
   reads that resident weights do not need.
4. **Dense policy**, from what a reclaim costs here. The tables the allocation priced as left
   mapped (the embedding group, where the graph gathers rows from it and a copy would buy bytes
   nothing reads) are handed to the run by name (`dense-mapped`), so the `anon`/`pinned` policy
   holds them back as it holds back a tensor too large: measured why on a 12 GB card, where a
   28.8 GB per-layer table that "fits" by the kernel's count was copied beside the cache and the
   control group ended the run. A table the ranking does call resident is still held back unless its
   bytes are in the dense reservation or fit beside what the ledger charged, since the copy is made
   either way; and a table left mapped keeps the file's mapping, so `release-mmap` stays off. Nor is a
   table left mapped charged in the ledger's dense row: the reservation is what the policy copies, and
   left in it held a 96 GB host's cache to 92% of an expert set that fit whole beside a 27 GB per-layer
   table (#462). A row-
   gathered table competes for residency against the cache at the cache's linear credit, not at the
   tail of a short routing record's curve, which is flat past the experts the record touched:
   measured why on DeepSeek V4.1, where a 194 GB Engram table outranked the cache for 0.1 ms a token.
   A group read whole every token is priced as the run holds it: the `anon`/`pinned` policy copies
   every dense tensor but the tables handed back above, so a group the ranking found no room for is
   held all the same, past the budget, and priced at its compute (`dense-held`), not at the refault
   of a mapping the run does not keep. Priced as mapped, a 12 GB phone's plan for Gemma 4 26B-A4B
   predicted 10-44 s a token where the run decoded at 0.45-0.55.
5. **The memory ledger**: one account for everything the run holds — context and compute buffers,
   a chat run's context checkpoints, an armed device, the dense set, the expert cache — against two ceilings, what can be held and
   what can be held reclaim-exempt. The cache is what is left under both, capped at the experts'
   own size and floored at the model's token cycle. See [The memory ledger](#the-memory-ledger).
6. **I/O policy** from the storage facts.
7. **Emit the plan with its rationale.** A decline is a plan too: the config it carries still runs.
   A budget under the token cycle is not one of them: it turns the cache off and the experts
   stream uncached (see [The token cycle](#the-token-cycle)), unless the drive's read rate was never
   measured and the stream has no price. A plan that does decline for want of room streams nothing
   and holds nothing, so its cost is restated
   as the file left mapped with nothing resident - the bound, which is then the prediction - and
   its ledger keeps only the context and compute buffers. Before, it printed the cost of the
   allocation it had just refused: 0.23 s/token predicted where the run took 1.46 and the bound
   said 1.69.

## One sequence, every front-end

Steps 1 to 7 are one call, `probe_and_plan` (`core/include/bmoe/auto_plan.h`), and every front-end
that plans makes it: `bmoe-cli --auto` and the server's `/api/plan` alike. Its order is a
measurement, not a preference - backends registered before anything looks at a device, each device
asked in its own process before this one uses any, the bandwidth and device-cost probes before the
storage probe reads gigabytes, the headroom probe last because its active mode leaves the kernel
busy - and an order written out once per front-end is an order that can drift until one of them
measures the other's recovery. What a front-end decides is in its options: whether the storage is
read (`--no-probe-io`), whether memory is measured by holding it (`--probe-mem`, never from the
server), and how it starts itself again to probe a device. The composition lives with the adapters,
because it starts llama.cpp's backends; it decides nothing, and the rules it ends in stay pure.
Nothing in it opens the model to try a side of a decision: what a load cannot switch is decided by
calculation and timed by the load that serves it
([measured-planning.md](measured-planning.md#decisions-fixed-at-load-priced-served-then-measured)).

Inside, `plan_run` is a list of named stages over one planning state - the widest graph, the regime,
the placement, the accelerator axis, the dense policy, the ledger and the prefill device, the cache
floor, the I/O knobs, the devices the run lists - and `allocate` a list of named steps, in the order
this page describes them. A reason that tells a person what to type spells the flag through the
parameter table, so a renamed flag cannot leave the rationale advising one that no longer parses.

Every decision says itself twice. Its `reason` is the full account `--plan` prints, written for
whoever is checking the arithmetic; its `brief` is one plain sentence for a person, carrying the
number that decided it ("1024 tokens per pass; wider would take 2.1 GB from the cache"), with no
flag names and none of this page's vocabulary. `note()` takes both, so no rule can add a decision
only an engineer can read. Neither cites one machine's story on every other: what a line says about
the machine is what its profile says. The cost model's own notes (`Allocation::notes`) are
structured the same way, each under a stable kebab-case `topic` that becomes the decision's knob -
`storage-rate`, `storage-spread`, `cache-floor`, `cache-off`, `cache-lock`, `cache-unpriced`, `cache-raised`, `cache-ceil-mb`,
`dense-pin`, `shared-memory`, `device-crossing`, `device-unapplied`, `device-excluded`,
`device-host-pointer`, `unmeasured-compute`, `unmeasured-refault`, `unmeasured-storage` - with the
number it turns on as its value ("6.3 GB/s", "581 MiB") or `-`.

`cache-off` and `cache-unpriced` are different answers and never both given. `cache-unpriced` is the
cache of a lane nobody could price (no measured read rate): it takes what is left after the dense
policy. `cache-off` is the ranking's own verdict on a cache it did price: the groups ranked ahead of
it took the budget and less than one token cycle was left at its turn. The bound that follows keeps
that verdict (the cache has the ranking's remainder and nothing else), so the cache and the groups
held whole never take more than the budget between them. The one thing it adds is what a locked or
offered cache raises the holdable ceiling by, since that raise exists for the cache alone; where the
two together reach one token cycle the cache is on after all, and `cache-raised` replaces the
ranking's `cache-off`, so a plan never holds a cache it says is off.

## The facts, and which knob each one decides

| fact | decides |
|---|---|
| residency budget: how much this process may hold | the regime, and the cache budget |
| headroom: how much of it can be KEPT | the same two, when it has been measured rather than reported |
| core classes, fastest first | `--threads`: a barrier waits for its slowest participant |
| hardware threads per physical core | the thread trial's one-thread-per-core candidate on cores that are alike |
| the decode itself, timed in alternating windows of the first answer (kept as a verdict) | `--threads` and `--overlap` on the next load; the candidates `--trial-threads` tries |
| whether a device executes over a host buffer | whether streamed experts could be computed on it |
| host memory bandwidth, and a device's | whether moving that compute is worth anything |
| what happens to anonymous memory under pressure | the dense policy, and the margin |
| whether a reclaim-exempt allocation exists | whether the dense set can be pinned |
| how much may be held reclaim-exempt in total, net of what already is | whether the dense set fits there whole, and what is left for the cache |
| how much may be locked where it already sits | whether the cache is sized to what can be locked or to what can be held |
| whether memory can be offered for the kernel to drop (`discardable_memory`) | whether the cache is offered instead of locked: not sized to the lock at all, and outside the margin, which is room for a reclaim that writes (all but its last pass, which stays ordinary) |
| whether a device's buffers are held reclaim-exempt | whether arming it is charged to that total too |
| one real layer of the model, its expert block and its dense matrices, at one token, on the host and on every device, with the result compared | the device tier's and the cost model's compute prices; a device that disagrees is refused |
| the same layer 512 tokens wide, the narrowest graph a plan computes a long prompt in (`PlannerPolicy::ubatch_min`), with the result compared | `--prefill-device`: which device, if any, runs the prefill |
| a crossing: one token's hidden state to a device and back | whether the layers the fitter split stay split (`device-layers`) |
| model: the largest layer's experts, and its other weights | what a prefill device costs in memory |
| compute buffers at the widest graph, and what a token of width adds | `--ubatch`: how wide a prompt is computed |
| whether uncached reads work on this path | `--no-odirect` |
| whether a live mapping serialises concurrent reads | `--release-mmap`, where no card with memory of its own holds part of the model |
| read rate by request size and lane count | `--io-threads` |
| model: expert slice size | which point of that rate curve applies |
| model: token cycle | the cache floor, below which the cache is off and the experts stream uncached |
| the router-gate GEMV timed over the float gate and over an int8 mirror, on the model's gate shape (only when `--route-ahead` is set) | `--gate-mirror`: which one route-ahead's prediction reads |

There are no platform names in the rules — Windows, Android, iOS, CUDA and Metal appear only in
`core/src/plan/hardware_probe.cpp`, the adapter that fills the profile, and in `core/src/io/`, where
each kernel is asked in its own words. That is what lets the rules be unit-tested against machines
nobody here owns (`tests/planner_test.cpp`), and it is why the same rule that picks anonymous
buffers on a desktop picks a pinned allocation on a phone: one rule, different facts, no branch.

What happens to anonymous memory under pressure is read, not assumed: whether this process has a
share of its own that it is ended for exceeding (Kill: an app's share where the platform keeps one,
or a memory control group with a finite limit, as a container sets), whether the kernel compresses anonymous
memory first (Compress), whether a swap exists (Swap) - a syscall or a counter each
(`pio::reclaim_facts`), microseconds in all. A fatal limit widens the margin; it does not leave the
dense set mapped. That used to be a branch of its own (clean file pages are not charged to the
limit, so a mapping looked free), and on a phone it cost 25581 major faults a token: every decoded
token reads the whole dense set, and the kernel owes a mapping nothing.

## The token cycle

The cache floor is the model's own arithmetic: for every MoE layer, one expert's bytes across that
layer's expert tensors, times the routing width. Under it the cache evicts what the same token
still needs, so it costs its memory and returns no hits at all — the cliff `docs/cache-sizing.md`
documents.

It is summed over the tensors the file carries rather than multiplied out, because the factors are
not uniform: a fused `gate_up` projection is twice the stride of a split one, an architecture with
leading dense blocks has layers that demand nothing, and a trailing multi-token-prediction block
names expert tensors that llama.cpp never loads. On Qwen3.6-35B-A3B-Q4_K_M this derivation returns
581 MiB against the 582 MiB the engine computes at load from the tensors it actually bound — an
independent check that the metadata-only path sees the same model.

It is counted per layer the graph runs, not per block the file carries. A model that runs some of
its blocks more than once per token routes again at every run, so its token asks for more than one
set per block. The planner reads the number of layers from llama.cpp's own loader, on a load that
reads no weight (`probe_engine_layers`), and the number of blocks from the file; where they differ
every per-token demand of a block (its attention, its dense feed-forward, its routed experts, a
gate product, a boundary crossing) is multiplied by their ratio, as an average over the blocks,
since which blocks repeat is the graph's business and no key of the format says it. The plan's
model line then reads "over 24 of 24 blocks, run as 48 layers per token". A placement is expressed
in the same count, the one llama.cpp places layers by: the layers past the last block carry no
weights of their own. Before this the plan of such a model priced half its token (35 ms predicted
against 94 measured on a 16 GB laptop, 75 after), and its cache floor was half the real one. Gate
G2v holds the count against a run's routing record.

Because the floor is per-model, it also overrides the generic `cache_min_mb` guard: a budget above
this model's cycle is not pathological however small it looks, and the plan says so when it forces
past it.

The floor takes the cache away, not the stream. A budget under the cycle used to decline streaming
altogether and leave the file mapped, which is the machine where a mapped file is at its worst: the
memory a cache lacks is the memory the page cache lacks too. The plan now sets `--cache-mb 0` and
keeps `--moe-stream`, on the ledger's own price for the uncached stream against the mapping; where
the drive's read rate was never measured there is no such price, and it declines as before.
Measured on a 16 GB Apple-silicon laptop with Qwen3.6-35B-A3B Q4_K_M at a 16384 context and about
3 GB reported available, which leaves the cache under its 581 MiB cycle: declined and mapped, 0.26
tok/s over 182 tokens; streamed with no cache, 7.4 tok/s on the same request, and 7.3 tok/s over 160
tokens from `--auto` alone (95 ms/token predicted, 138 measured). The floor itself holds: with more
memory free, the same model with a 536 MiB cache forced on returned 0.0% hits at 6.3 tok/s against
8.6 with none. What it costs to be under the floor is the cache: 17.8 tok/s at 81% hits with the
5.9 GB cache the plan takes when 8.9 GB is reported available. One machine, one model.

## The headroom probe

`MemAvailable` and its equivalents answer "how much could be allocated right now". Every sizing
rule here is asking something else: how much can be held and *kept*. On a machine whose reclaim
compresses, the two differ in both directions at once. The reported figure is a floor, because the
kernel will compress other processes' idle pages to make room — the test phone held 3.8 GB of
pinned dense set plus cache while reporting 3.6 GB available, and reported 5.6 GB afterwards. And
it is an over-promise, because that same cheap reclaim takes our pages back just as readily, which
is why a model that merely fits is not a model that survives.

Two answers, and the caller chooses what to spend. The **estimate** is free: what the machine's own
compressor is currently achieving, applied to the set the kernel would compress first. Both numbers
are read from this machine's accounting; neither is a constant, and where the accounting is not
readable — an unprivileged process may not read the compressor's statistics on some systems — the
fact stays unknown and every rule falls back to the reported budget and says which one it used. The
**measurement** is `--probe-mem`: hold memory in steps and watch for the moment the kernel takes the
first of it back. It is the real answer and it is intrusive by nature, so it never runs unasked; it
grows in steps and stops at the first sign of loss, so it usually never reaches its ceiling, and it
releases everything on every path out.

The estimate is one rule over two facts, and each adapter that can read them supplies them: the
compressor's ratio, and the anonymous memory nobody has touched lately. One machine publishes them
as a compressed block device's statistics and an inactive-anonymous line; another as its host page
accounting, which does not split the inactive list by what backs it, so the idle anonymous share is
taken from below - the inactive pages left over if every file-backed page were among them - and is
zero while the file cache is larger than the inactive list. It applies only where a reclaim
compresses: where pressure ends the process, what its neighbours could be squeezed down to is not
room it may take. Measured on a 16 GB Apple-silicon laptop with Qwen3.6-35B-A3B Q4_K_M at a 16384
context, while another process held 9.5 GB of idle anonymous memory: 2.7 GB reported available and
4.8 GB estimated holdable, which is the difference between no cache and a 2 GB one - 8.1 tok/s
streamed uncached, 12.0 tok/s at 68% hits with the plan sized from the estimate. The idle process
paid for it: swap in use went from 1.2 to 2.8 GB across the runs. On the same machine with nothing
else running the two plans are the same within noise (19.3 and 19.5 tok/s over 300 tokens, twice
each). A synthetic neighbour on one machine; real applications are owed.

## The memory ledger

Everything the run holds for its whole length is a row in one account, and the account has two
ceilings. The first is what the process may **hold**: the headroom above, less the margin. The
second is what it may hold **reclaim-exempt** — memory the kernel may neither swap nor compress —
and it is the smaller wherever it exists. They are different totals, and sizing against the first
alone is how a plan comes to ask for locks the machine stops granting part way.

| row | from | charged to |
|---|---|---|
| context and compute buffers | llama.cpp's own projection for this model and context | holdable |
| projector (a run with an `mmproj` file) | the file's size: llama.cpp's library holds it whole to read images, on a device where the run uses one and on the host otherwise. On a device with memory of its own the capacity fitter is told to leave that room before it places a layer, so the layer count and the spare it reports already account for it (a placement with no such reservation charges it off the device cache instead); on a device whose memory is the host's it is the host's row | holdable |
| LoRA adapter (a run with `--lora`) | the file's size: its weights are held whole beside the weights they change, so it is charged where the projector is, the same way | holdable |
| context checkpoints (a chat run) | `--ctx-checkpoints` copies of the context's fixed part: llama.cpp's projection at the context and at half of it, twice the half less the whole (a recurrent state; nothing for a context that is all attention). A sliding window is the window's cells, from the file, at what a cell costs, read off the projections at two graph widths: the fixed part would also count the ubatch of cells the window's cache holds beyond itself, which a checkpoint does not copy (106 MiB measured on Gemma 4 26B-A4B, where the fixed part at an 8192-wide graph was 744) | holdable |
| a device armed for prefill | two of the model's largest expert layer, plus the compute buffer llama.cpp projects for that device, or, for one it never places layers on (such as an NPU), the host's own at the same width, since the session hands it the same graph (charged nothing, a phone's NPU reserved 450 MiB the plan never saw and the load did not finish) | holdable; lockable too where its buffers are |
| dense set | the gguf | holdable; lockable if it is pinned |
| expert cache | what is left | holdable; lockable for the part that can be locked in place |

The order is the order of what a byte is worth. The fixed rows come off the top because nothing
chooses them. The dense set is next because it is read whole on every token, and it is pinned
**whole or not at all**: a set pinned part way is reclaimed from the part that was refused, on
every token. Where it does not fit the lockable total it is held as ordinary memory and the plan
says how far short it fell. A platform that publishes no total can still refuse during the load; the
engine then gives back what it had pinned and copies the set whole. The cache takes the rest, and where it can be locked in place it is
sized to what can be locked rather than to what can be held — a byte past that is one the machine
is free to take back.

The lockable total is two facts, not one, because the two mechanisms are not the same store
everywhere. One machine offers a reclaim-exempt allocation with no published total and will lock
almost nothing in place: its dense set can be protected and its cache cannot, so the cache there is
ordinary memory bounded by what can be held, exactly as before. Another grants any process a lock
up to a system-wide total, the same store either way. No rule names either machine; each adapter
answers the two questions, and a machine that grants no lock answers zero to both.

A failed or denied ceiling query is a separate fact from a ceiling of zero. It preserves every
independently known upper bound, including zero, but does not establish a reclaim-exempt dense
store. Where the lock-in-place ceiling is unmeasured and no known bound rules out a token cycle,
the planner leaves cache pinning enabled and arms `--cache-pin-fit` for an automatically sized
cache. Its size still comes from the ordinary process budget with the full memory-pressure
margin: an unverified lock never creates more memory. The ledger marks the ceiling as unmeasured
and the cache's lock as a runtime request, rather than counting that cache as a granted lock.
An explicit caller choice of cache size, pinning, or fitting keeps its existing authority.

That total is **net of what is already locked, by anyone it counts**. On the laptop this was
measured on it is system-wide and counts the kernel's own wired memory: locking in 32 MiB steps
until the kernel refused granted 10336 MiB where the limit less the system's wired count stood at
10368, against a limit of 12451. So it is read when the plan is made rather than derived from the
limit, and it carries a margin of its own (`lock_margin`), because another process — or a device
that wires its buffers — can take from it between the plan and the load.

A plan can still be overtaken, so **a refusal is data, not an error**. If the platform stops
locking the cache part way, the cache budget steps down to what is granted and the pinning goes
on, never under one token cycle. That is `--cache-pin-fit`, which the plan arms exactly when it
sized the cache to the lock and which is off otherwise: the engine cannot tell what a reclaim costs,
so a budget set by hand is never shrunk unasked, and without the flag a part-way refusal ends
pinning and leaves the budget alone. Likewise if the pinned store runs out during load, the remaining dense
tensors are ordinary buffers and the run continues, and the log says how much of each was refused. A platform that refuses the very first
lock is not in this case, and neither is one whose total is smaller than a token cycle - a
per-process limit of a few MiB grants the first slices and then nothing: both grant no lock worth
having, and the cache there is ordinary memory at its full budget.

Giving up at the first part-way refusal is what the ledger was written to stop, and the mechanism
is worth stating because it is not the obvious one. The refused slices are a small part of the
cache; what does the damage is that every slice committed *afterwards* is ordinary memory too, so
a cache that turns over replaces its locked slices with unlocked ones until none are left. On a
16 GB laptop, a 91 GB model at 2 bits per weight with its 6.7 GB dense set pinned and a 4.1 GB
cache asked for: 0.27 tok/s. The same request with the budget stepping down instead settled at
3.2 GB and ran at 2.48, which is also what `--auto` now reaches by asking for 3.2 GB in the first
place. A model whose cache barely turns over - 92% hits - took the same refusal without loss,
which is how this stayed hidden.

The margin on the lockable total is not there to absorb a misreading, since a refusal is
survivable. It is there because the platform's limit is not a place to run: what is locked is
taken from everything that is not, this process's own context and compute buffers included. Same
laptop, a 35B model at Q4_K_M, same cache hit rate: 23.1, 23.2 and 23.5 tok/s asking for 95% of the
total, 7.4 and 14.6 asking for 98%.

What the ledger does not do yet: where not even one token cycle of cache can be locked after the
dense set, it does not ask whether un-pinning the dense set to protect the cache would have been
the better trade — it reports the cache as ordinary memory and stops there. And a device's cost is
the model's arithmetic plus llama.cpp's projection of its compute buffer, not a measurement of
what the device held.

## The prefill plan

Prefill and decode want opposite hardware, so they are two placements and the plan decides them
separately. A decode graph is one token wide: every weight is read once and multiplied once, and
what bounds it is how fast weights can be *read*. A prefill graph is hundreds of tokens wide: every
weight is multiplied by a whole batch, and what bounds it is how fast the engine can *compute*. The
two rank devices in opposite orders, and a decision about one read off the other's figure is made
on the wrong axis.

So the bandwidth probe runs its matmul twice, in this model's own quantized type (on a mixed quant,
the type carrying the most expert bytes; the device-support question is asked of every expert type
the file carries, since a device runs all of them): one token wide,
which is the figure everything about decode reads, and 128 wide, which nothing but this rule
reads. On the laptop this was measured on the cores read 109 GiB/s on the first against the GPU's
64 to 71, and compute 198 on the second against the GPU's 1512 to 1558: a device that loses the
decode by a third wins the prefill 7.6 times over. That ratio is the one a real prefill had already
shown on the same machine and model - a 1473-token prompt in 3.4 s against 25.4 on the cores
(`docs/npu-prefill.md`) - which is what entitles a 9 MB probe to speak for it.

A device is armed when four things hold, each a fact and none a name:

1. **It was measured at prefill width.** An unmeasured device is not armed; a device that will not
   run the wide graph keeps its zero, and zero is "unmeasured", never "slow". The plan names it
   with the reason, so a device that cannot run this model's format (an NPU and a 2-bit file) does
   not read as a device that is not there.
2. **It gave the host's answer at that width.** Asked separately from the one-token check, because
   a backend's batched kernel is not the kernel its one-token path runs.
3. **It wins by the margin** every other device decision uses (`min_backend_win`).
4. **It fits the ledger.** Under streaming a prefill device carries a layer's experts and a layer's
   other weights through slots - the layer being computed and the one being loaded behind it -
   plus its compute buffer. That is charged as a row, and the run must not lose what decode had
   without it: a cache of at least one token cycle where it had one, the protection of the dense
   set and of the cache, and a ledger that closes (or, where a forced pin left it open, holds no
   more than it did). Those are paid on every decoded token, and a prefill is paid once. Each is
   measured against the run without the device: a cache already under a token cycle, and so off,
   is not something the device takes away, and is no reason to refuse it. A device with memory of its own
   costs this pool nothing and is checked against its own free memory instead.

   **Where the cache is all it takes, that is a price, not a refusal.** A device whose row leaves the
   cache under one token cycle (its lock goes with it), and fails no other check, speeds every long
   prompt and slows every decoded token; which is worth more is how the machine is used, not what
   it is. Measured on a 12 GB phone with a 125B model streamed at Q2_K: the plan kept a 988 MiB cache
   over an NPU it measured at 3.0x the cores, and a 1054-token prompt then prefilled on the cores in
   122 s, decoding at 1.39 tok/s; the same phone prefilled another model's 1525-token prompt in
   120-132 s on the cores and 16 s on the NPU. So a request of this machine's own
   (`MeasuredKnobs::mix_*`, recorded on every load, [measured-planning.md](measured-planning.md)) is
   priced both ways: its prompt tokens a device would take at the host's measured prefill rate, or
   at that rate times the device's wide ratio, plus its tokens decoded at the decode each allocation
   predicts (with the device's row, and so no cache, or without it). The device is armed where the
   request is cheaper with it by `min_backend_win`, and the decision, `[measured]`, gives both
   costs. With no requests recorded, or no host prefill measured, the cache is kept, as before, and
   the decision says the trade is unpriced and what would price it. The same rule serves a device on
   the host's memory and one with its own: the pool is whichever the device takes its memory from.

**One expert slot or two.** The experts are the large part of that row and the part with a choice
in it. Two slots read a layer while the one before it computes; one slot reads each layer at its
own routing node, with the device waiting, and holds a layer less. The result is the same - the
gates score both bit for bit - so it is a trade of prefill time for memory, and the ledger makes
it: two where they fit, one where only one does, and the plan says which (`--prefill-slots`, which
a caller can also fix). Measured on the laptop above, the same 1461-token prompt: 3.43 s with two
slots, 3.94 and 4.19 s with one, the same generated text, and 498 MiB less held on a model whose
layer of experts is that size. On the phone's NPU, the same prompt and the model at Q4_0: 10.2 s
with two slots, 11.7 s with one, the same generated text, 448 MiB less. One slot also reads less in routed mode, since every read is made
with the routing already known and none from a prediction.

Anything else in the run that cannot share a session with a device prefill - layers the fitter
placed on devices, row streaming, a speculative verify as wide as the device's narrowest piece, a
kept prefix state - declines it with the
reason, instead of producing a
configuration that does not start. A device the caller named, or turned off, is left alone.

Every refusal says which of these it was and quotes the figures, and `--plan` prints one line per
device with both measurements so the decision can be checked against them. A device the plan armed
is also marked optional (`--prefill-best-effort`): if it cannot be set up at load, the prefill
runs on the host and the model loads. A device the caller named keeps the old behaviour and fails
the load, because someone who asked for a device wants to know it is not being used.

Measured end to end on that laptop, Qwen3.6-35B-A3B Q4_K_M, `--auto` and no other flag: the plan
arms the GPU, a 1461-token prompt prefills in 3.37 and 3.48 s (433 and 420 tok/s), and the same
configuration with the prefill left on the cores takes 21.2 s, so time to first token goes from
28.8 s to 13.4. It is not free. The device's row took 1.55 GB from the expert cache, and decode
on a short prompt - 26 tokens, under the narrowest graph a device is handed, so the device did
nothing for it - ran at 20.9 tok/s against 23.1 to 23.5 without the device. The plan cannot know
how long the prompts will be; it arms the device because a prefill gain of that size outweighs a
tenth of the decode rate on any prompt long enough to reach it, and says how to turn it off. On
the 91 GB model the same rule refuses in under four seconds: two layers and the compute buffer
are 6.1 GB there, and the cache would fall under one token cycle.

**Memory in turns.** The expert slots and the expert cache are never busy at once. A device
prefill reads from flash into the slots and does not go through the cache; a decode goes through
the cache and does not touch the slots. Held side by side for the whole session, the slots charge
decode, on every token, for memory only a prefill uses - which is what the 20.9 against 23.3 tok/s
above is - and they raise how much a machine must have free before the device can be armed at all.

So the slots a plan arms are held only while a prefill runs (`--prefill-slots-on-demand`). Before
the first device graph of a prompt the cache gives up as much as the slots take, its coldest
entries first, and the slots are built; after the last one they are given back and the cache has
its budget again. In the ledger they are a row *in turn with the cache*, not in the total: they
fit if the cache can yield that much, or if what is left over still fits both ceilings. What stays
for the session is the rest of the device's row, the layer's other weights and the compute buffer.

The lock ceiling is one of the two only where it exists. It is there to keep what this process locks
from being outbid by a device that wires the same pool; on a platform that publishes no wire limit
nothing can be locked (the store reads 0), so there is nothing to outbid, and the device is charged
to what the process may hold alone. Charging it to a store of 0 refused a 12 GB phone's GPU, measured
at 17.8x its cores on a wide prefill, "on memory" with the memory there.

It costs the re-read of what was evicted and one setup of the slots per prompt. Same laptop, same
model, `--auto` alone: the 1461-token prefill takes 3.52 and 3.64 s against 3.43 with the slots
held, the generated text is the same, and decode on the short prompt is back to 21.9 tok/s with a
7.6 GB cache where holding the slots left it 6.4 GB and 20.9. What it still gives up against no
device at all is the part that stays, 556 MiB there. If the device has no room when its turn comes,
that prefill runs on the host and the next one tries again.

The same rule on a phone, with nothing written for it: a 12 GB phone with a Hexagon v81 NPU, the
same model at Q4_0 and at Q4_K_M. The NPU is found, measured 128 tokens wide at 40x the cores (1480
to 1520 GiB/s against 27 to 38) with the same result, and reads no faster than they do one token
wide (28 against 26 to 33) - the two axes again, further apart than on the laptop. Whether it is
then armed is the ledger's answer and depends on the day. With the phone in ordinary use, 2.9 GB
reported available, it is refused: the dense set takes 1.6 to 1.8 GB of the 2.6 the plan may
hold, the cache needs its token cycle, and one expert slot with the compute buffer is another
1.0. That is the reported figure being a floor on a machine that compresses (see the headroom
probe): the same phone runs that prefill when asked by hand, 1461 tokens in 10.2 s, because the
system makes the room. The plan does not count on room it has not measured.

With the slots in turn the same phone, awake and reporting 4.6 GB available, armed the NPU from
`--auto` alone: two expert slots in turn with a 1.8 GB cache, the 1461-token prompt prefilled in
10.9 s (134 tok/s) on the NPU and decoded at 3.13 tok/s on the cores, one run. Slots built per
prefill were also checked there by hand against slots held for the session: the same generated
text, 10.6 s against 10.2.

A device can also be wrong about whose memory it uses, and the ledger does not take its word. The
NPU measures as not drawing on the host when it allocates, and reports no memory of its own: its
buffers come from a kernel allocator this process cannot see being charged. Read as "its own
memory", that armed it at a cost of 0 MiB. A pool with no stated size cannot be budgeted against,
so a device that claims one and gives no size is charged to the host.

**The output is not the host's to the last bit.** No weight is dropped or approximated - this is
not one of the lossy levers, which never arm themselves - but a device's arithmetic is its own, and
greedy decoding amplifies a difference at a near tie. In the run above the text after the device
prefill matched the text after the host prefill for the first 369 of 541 generated characters and
then chose a different word; two device runs matched each other exactly. A caller who needs the
host's answer byte for byte passes an empty `--prefill-device`, which the plan leaves alone.

On agreement. The check is not bit equality, and it is not ours: it is the normalized mean
squared error llama.cpp's `test-backend-ops` applies to a matmul, `sum((a-b)^2) / sum(a^2)` under
5e-4. What precision a backend's kernels should have is upstream's call, made for every backend it
ships; a stricter private bound only refuses devices its tests accept. Ours was stricter, and did:
a laptop iGPU's Vulkan prefill accumulates in half precision and differs from the host by 4.4e-4
(2.1% of the answer), the bound was then 1e-4 in this unit, and the device was reported as wrong -
while the model's perplexity over a 1070-token text with its prefill on that device was 32.58
against the host's 32.46. Correct kernels on full-precision paths sit far below, at 1.6e-9 to
1.6e-7; a wrong kernel is off by the size of the answer, an NMSE near 1.

Passing the check means a device computes what llama.cpp considers the same matmul, not the same
bytes, and a greedy decode can choose a different word after a near tie, as the run above shows.
It does not mean the device computes the model: a synthetic matmul cannot see a fault that only the
model's own activations trigger. A phone GPU's Vulkan prefill, half precision too, took the same
text's perplexity from 32.4 to 711 445 - no next token right in 1070.

So the session confirms the device on the model before keeping it (`--prefill-verify`, on by
default). After the load it prefills a fixed text on the host and on the device - 64 tokens, or the
device's narrowest graph (`--prefill-min-tokens`) where that is wider - and keeps the device only
if the top next token agrees in at least 80% of 31 positions spread across it (90% until 0.52.2:
Hexagon 2.0's NPU, coherent and with the host's answers on long prompts, agreed on 87-94% and was
refused at random from load to load; a broken device lands far below either). Not all of them: each
compared position is a row of the output head, the model's largest matrix, and from 32 rows up
ggml's BLAS backend unpacks it into float32 and keeps that copy - 1940 MiB on a 248k vocabulary, at
load, which ended the run on a phone. Compared this way, a 16 GB Mac's peak footprint at load fell
from 7.58 to 5.66 GiB with the same 97% agreement. A device that falls short is handed back
exactly as one that failed to open, and with `--prefill-best-effort`, which a plan that armed the
device sets, the prefill stays on the CPU. A check that cannot run - a text the vocabulary does not
tokenize, no graph as wide as the device's narrowest within what one graph may return - leaves the
device as set and says so: not confirming is no evidence against it. Measured: the laptop iGPU agrees in 98%
(logit NMSE 1.3e-3). The check costs three short prefills at load. It judges correctness only:
it times both passes and prints the times, but at 64 tokens cold expert reads dominate, and that
iGPU, faster there (6.5 s against 7.5), prefilled a real 1015-token prompt 8% slower than the host.
Whether a device is faster stays the plan's estimate, which does not yet charge the expert arena's
reads: it put the same iGPU at 1.5x.

## The widest graph

A prompt is computed in graphs `--ubatch` tokens wide, and llama.cpp reserves its compute buffers
for the widest of them. Left alone the width follows the context, up to 8192 tokens
(`RunConfig::ubatch_auto_max`): one graph per prompt that fits in it, which is the fastest prefill
there is. Past it the buffers stop following the context alone. The attention mask is a row of the
whole context per token of width, so a graph as wide as a 32768 context made a CPU host reserve
past what it could allocate, and an allocation inside llama.cpp aborted the process before the
reservation could say so (#566: 2945 MiB at 16384, 4801 MiB refused at 24576). That default is
the width of a run nothing planned, and the width the planner's probe measures at, so the probe
itself never reserves a graph that wide. The buffers grow with the width, a row of activations per
token, and they are memory the expert cache does not get - for a pass that happens once per prompt,
against a cache that is read on every token.

Where a projector is loaded with a cap on an image's tokens (`--image-max-tokens`), neither the
default nor the plan goes narrower than that cap (`RunConfig::graph_width_floor`): some projectors'
image tokens attend to each other both ways, and llama.cpp then takes the whole image in one pass. A
width set by hand is the caller's; an image wider than it is refused before anything is encoded, with
the two numbers and the settings to change.

Two things were wrong at once. The ledger read the buffers from the capacity fitter, which projects
them at llama.cpp's own default of 512 tokens whatever the session is about to open with; and the
fitter projects a vocabulary-wide logit row for every position, where a prompt reads one. So at a
2048 context the two errors roughly cancelled, and at a 16384 context the ledger charged 1.2 GB for
buffers that were 8 GB: on a 16 GB laptop the cache lock was refused part way, the cache settled at
half its budget, and decode ran at 14.6 and 16.7 tok/s where the same model does 23.

The projection is now made at the width the session opens with, with the row cap the session sets
when a device computes its prefill (what is held is what is touched, and a prompt touches one row),
and at half that width as well. The two points give what a token of width costs on this model,
context and set of backends, so any narrower graph can be priced without asking again
(`Placement::at_width`). Checked against what a session then reserved, same laptop, 16384 context:
486 MiB projected on the GPU for a 2048-wide graph against 474 reserved, 972 against 980 at 4096,
3888 against 3920 at 16384. The host's share is projected high, by up to a factor of two, which is
the side that cannot overcommit.

The rule is the widest graph whose buffers stay inside a share of what the process may hold
(`PlannerPolicy::compute_share_max`, a tenth), found by halving from the context and never below
`ubatch_min` (or the image floor above): where the next half would fall under that floor, the floor
itself is taken, so a context that is not a power of two times it (4092 tokens) still reaches it. The plan starts from the whole context even where the probe
measured a narrower default: the probe projects the buffers at its width and at half of it, both at
the run's context, so the slope it reads already carries what the attention mask costs a token of
width at that context, and a wider graph at the same context is priced by extending that line
(`Placement::at_width`). The plan's notes say when a width was priced that way. Where a device's part
of the buffers was not measured, nothing wider than the probe is priced, and the plan stays at the
probe's width. So a host with room gets a prompt as long as the context in one pass, and the #566
host, whose buffers at a 32768-token graph would be about 6.9 GB, narrows to what fits its share.
Whatever width the plan picks is the one the session opens with. Where a device with
memory of its own computes the graph, the width is also bounded by `ubatch_max_device` (8192): a
device's expert matmul can keep a whole pass's tokens in a per-block scratch of a size the backend
fixes, and past it the pass aborts the process (#533, `GGML_ASSERT(nbytes_shared <= smpbo)` at
~25k tokens on 24-32 GB cards, ~16k where the scratch is 64 KB). On a 32 GB card at a 32768-token
graph, a 28.6k-token prompt aborted the server. The bound is an evidence boundary: half of the
smallest of those limits. A longer prompt takes more passes. The two bounds are kept apart on
purpose: `ubatch_auto_max` is the width of a run nothing planned, whatever computes it, and the
width the probe places the layers at; `ubatch_max_device` is what stops a planned graph short of
the context on a device. It is no wider than the default, so a device's graph is never planned past
the width the fitter placed against. A device computes the graph where it holds layers, where a
device expert cache computes the experts there, or where a prefill device takes the prompts; a
prefill device the plan arms itself is chosen after the width, so the width is held to the bound
again once it is armed, and the device is weighed, and the ledger made, with that bounded graph's
buffers (`fit_prefill_device`): the plan that arms a device and the caller who names the same one
get the same ledger. The image floor does not lift this bound: a cap on an image's tokens past
8192 would widen every prompt's pass on the device, which is the abort the bound exists for. There
the bound wins, and an image whose tokens attend both ways and do not fit the pass is refused with
the error that names `--ubatch` and `--image-max-tokens`; the plan's note says so. A device's buffers
count in this pool where its memory is the host's. A device with memory of its own pays for its width
in that memory. Where the fitter left whole layers on the host beside it, a byte of buffer there is a
byte of some layer's dense part: there its buffers are held to the same share of the device's memory,
each card against its own (two cards of different sizes each reserve their part, and the smaller runs
short first). A card the fitter placed no layer on at all is the shortest case, not an exception: the
wide buffers took the room the first layer needed. On a 24 GB card with 12 GiB left free,
Qwen3.6-35B Q4_K_M at a 40960 context reserved 11.8 GiB of device buffers at the full width, the
fitter placed 0 of 41 layers and the decode ran on the host at 12.5 tok/s; narrowed to 10240 tokens,
it placed all 41 with a 5.2 GiB expert cache and decoded at 75-81 tok/s, and a 28.6k-token prompt's
first token came after 8.4 s rather than 13 minutes. Because the fitter placed the layers around buffers as wide as the graph it was given,
a plan that narrows the graph on a device places again at the narrower width (`probe_and_plan`), and
the rules run on that placement. Where every layer is on the device, the graph stays as wide as the
host's share allows. There a narrower graph would trade prefill for a larger device cache, and that
trade is not priced yet. On a 24 GB card (RTX 3090 class) where every layer fit, narrowing to 4096
tokens grew the cache from 12.4 to 17.6 GB and decode by 7-12%, and cost a 9756-token prompt's prefill
24-28% (1560-1668 to 1189-1201 tok/s). The exception is a narrower graph after which the whole model
fits the device: that wins prefill and decode alike, since every expert is then read from device
memory and a prompt gathers nothing into a cache. Only a placement can say it, so `probe_and_plan`
asks the fitter at halves of the probed width, widest first, down to the floor, and keeps the first
width at which every expert is placed on the devices. The search ends early where a halving moves
no layer's experts onto the device, since a model that comes no closer will not fit narrower, so a
model far larger than the card costs one extra fit. On the same card, Qwen3.6-35B Q4_K_M at a
16384 context: 8192 tokens wide, the whole model fit, and decode went from 137-139 to 155-156 tok/s
and a 9714-token prefill from 4789 to 5594 tok/s. The device's share of its memory
(`device_share_width`) was the one width asked before 0.45.1. It is a policy fraction and says
nothing of what the model leaves free: Strata's UD-Q4_K_XL of the same model, one layer's experts
larger with its MTP block, left one layer behind the cache at 8192, which was also its share, and fit
whole at 4096 (decode 133.6 to 147.3 tok/s, a 4.6k prefill 5277 to 6190 tok/s,
[bench-data](bench-data/2026-11-18-rented-0.45/README.md)).

A dense model split between a card and the host has the same trade, without a cache in it
(`dense_split_seconds`): a narrower graph leaves the card room for more layers, and copies the layers
left on the host once more for every pass a prompt takes. The fitter is asked at each halving of the
width and each placement is priced on the request mix from the probed rates; the widest one no other
beats by the usual 10% is taken. A model that nearly fits wins many layers and is narrowed; one far
larger than the card wins two or three and keeps the wide graph. Measured on an 8 GB card (RTX 5060
class) behind PCIe 3 x8, a 4-core desktop processor, a 12B dense model in UD-Q4_K_XL (6.9 GiB, 48
layers), widths set by hand:

| Context | Width | Layers on the card | 4.4k-token prompt | 23.9k-token prompt | Decode after each (tok/s) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 131072 | 8192 | 10 | 5.4 s | 28.7 s | 3.1 / 2.2 |
| 131072 | 2048 | 29 | 4.9 s | 24.4 s | 6.2 / 5.7 |
| 131072 | 1024 | 32 | 5.3 s | 27.4 s | 7.6 / 7.1 |
| 131072 | 512 | 34 | 6.4 s | 34.3 s | 8.7 / 8.1 |
| 16384 | 8192 | 25 | 4.4 s | | 4.8 |
| 16384 | 1024 | 41 | 3.9 s | | 13.4 |

The plan's own choice against 0.60.0 on another 8 GB card (RTX 3070 class, 10 cores of a server
processor, Linux), the same 12B model and a 30B dense one in UD-Q4_K_XL (14.6 GiB, 52 layers). The
choice then was the narrowest width that won by 10%, not the widest within it, so 512 below may now be
1024:

| Model | Context | Width | Layers on the card | 4.4k-token prompt | 24k-token prompt | Decode after each (tok/s) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 12B | 16384 | 8192 | 26 | 4.4 s | | 3.8 |
| 12B | 16384 | 512 | 43 | 4.3 s | | 13.0 |
| 12B | 131072 | 8192 | 10 | 5.4 s | 24.3 s | 2.4 / 1.9 |
| 12B | 131072 | 512 | 35 | 6.3 s | 31.4 s | 6.8 / 6.5 |
| 30B | 16384 | 8192 | 13 | 10.7 s | | 1.3 |
| 30B | 16384 | 4096 | 18 | 11.2 s | | 1.5 |
| 30B | 131072 | 8192 | 6 | 10.6 s | 38.6 s | 1.4 / 1.4 |
| 30B | 131072 | 4096 | 14 | 11.0 s | 39.4 s | 1.7 / 1.6 |

A narrower graph can read a long prompt later, as the 12B one does at 512, and is taken for what the
answer wins back. A dense model whole on the card keeps its width: it has no layer to win. A model several
times the card's size was only simulated: it keeps the wide graph.

Where the whole model fits, the fitter leaves llama.cpp's own "every layer" (`n_gpu_layers = -1`) in
the placement, and every rule reads that as layers on a device, as it reads a count. Until 0.45.1
the width rules read it as none: on a 24 GB card that Qwen3.6-35B Q4_K_M fills, the device bound
did not apply, the graph went as wide as the 16384 context, its 3.8 GiB of buffers did not fit the
card and the context could not be made. The session now narrows the graph by halves where the
context's buffers do not fit (down to llama.cpp's own physical batch, or an image's tokens), says so
in its log, and the server says why a load failed in its log and in `/health`.

Where every layer is on a card, the experts do not all fit and the card's buffers are past its share,
the width is a trade between the answer and the prompt: a narrower graph leaves the experts more of
the card (a larger cache, or more of them placed there), so every decoded token is faster, and it
prefills a long prompt in more passes, each gathering onto the device the experts that are not held
there. The plan takes the width whose request is shorter (`width_across_loads`):

    t(w) = prompt tokens x prefill seconds a token + passes(w) x gather seconds a pass
           + decoded tokens x decode seconds a token (w)

The decode at each width is priced from the probed rates on what that width leaves the experts
(`device_cache_decode_seconds` with a cache, `fitter_decode_ceiling` without), the prompt's token from
the device's rate on a prompt-wide layer, and a pass's gather as the experts off the device over the
upload rate (`prompt_gather_seconds`). That last term is what three rented cards measured between
one pass and three 2048-token passes of a 4.6k-token prompt: 1.3 s a pass on an 8 GB card with 13 GB
of the experts off it, 0.44 s on a 12 GB card with 9.5 GB, 25 s on two 16 GB cards with some 50 GB of
a 284B model's. The request is this machine's own (`MeasuredKnobs::mix_*`, recorded on every load
that answers one), weighed with `mix_prompt_tokens_default` prompt tokens against
`mix_gen_tokens_default` decoded (4096 and 300) as `mix_prior_requests` requests more, so a handful
of requests does not swing the width; its passes are counted from the tokens of its prompts longer
than the narrow width, about l / w + 1/2 for a prompt of l tokens, which their mean would hide. The load serves the width priced faster and times
its decode and its prefill of the prompts longer than the narrow width
(`MeasuredKnobs::width_narrow`); a side's measurement corrects both prices, both sides' replace
them, and the width in force gives way only past `min_backend_win`. Decided on the decode alone, as
it was, the narrow graph won wherever it decoded faster: +40% decode and -40% prefill of a
4.6k-token prompt on an 8 GB card, -28% on a 12 GB one, -47% on two 16 GB cards. Measured on two
24 GB cards with GLM-4.5-Air: 14.2 tok/s decoded at 16384 tokens wide against 19.4 at 512, where the
wide graph prefilled a 9.5k-token prompt at 610 tok/s and a 512-wide one, in llama.cpp, at 104. A
width set by hand is left alone and charged in full; a rate that was not measured decides nothing,
and the widest graph inside the bounds above stands
([measured-planning.md](measured-planning.md#decisions-fixed-at-load-priced-served-then-measured)).

Measured on a 12 GB card (RTX 3060 class, 120 GiB of host memory) with Qwen3.8-Flash-Next Q2_0 at a
16384 context. The graph as wide as the context reserved 6644 MiB of the card for compute buffers.
The fitter then left two layers on the host, and with them the dense parts the device tier needs, so
no device cache was armed and the server decoded at 13 tok/s. At 2048 tokens the buffers were 727 MiB,
every layer went on the card with a 6.1 GB cache of experts (86% hits), and the decode was 36.8 tok/s.
With the rule, the same server at the same 16384 context picked 2048 tokens (634 MiB), placed all 49
layers on the card with a 6.1 GB cache, and decoded at 32.9-36.1 tok/s over two rounds of three
prompts. Prefill on those short prompts went from 50-63 to 82-97 tok/s.

The share is policy, and the plan prints it as such. What is measured is the trade it stands in
for, on that laptop at a 16384 context, a 10850-token prompt and then a short one:

| width | buffers reserved | prefill | decode |
|---|---|---|---|
| 512 | 0.4 GB | 61.7 s | 22.5 and 23.4 tok/s |
| 1024 (what the rule picks) | 0.6 GB | 31.8 s | 22.4 and 22.3 tok/s |
| 2048 | 1.0 GB | 19.8 s | 23.2 and 22.6 tok/s |
| 4096 | 2.0 GB | 17.3 s | 23.4 and 23.5 tok/s |
| 16384 (the context) | 8.0 GB | 20.4 s | 14.6 and 16.7 tok/s |

Narrower is not free here the way it is for an engine whose weights are resident: every piece of
a prompt routes its experts again and reads from flash the ones the piece before did not leave in
the slots, so a prefill is a pass over the experts per piece. That is why the fixed 512 other
engines use costs three times the prefill on this one, and why the width is a decision rather
than a constant. The rule lands one step narrower than the table's best row, 1024 rather than
2048, because the host's projection is high; that costs twelve seconds of prefill on that prompt
and is the price of a figure that cannot overcommit.

What it does not do: the capacity fitter still places weights on a device with memory of its own at
the full width, so on such a machine a narrower graph leaves device memory the fitter thought was
spoken for. The logit rows are capped at the projection's 128 on every session, with a prefill
device or without one, so the run reserves what the plan charged: a CPU-only run of a 35B-A3B at
2048 tokens reserved 2028 MiB of compute buffer against 436 projected, and reserves 312 now.

## A device is probed in a process of its own

Every probe that touches a device does so by using it, and a device is only as sound as its
driver. The planner is meant to be handed a binary that carries every backend and to find out for
itself what the machine has - which only works if finding out cannot end the program.

It could. On a phone from 2020, a build carrying the Vulkan backend loaded it, listed the GPU, and
died at the first allocation: the backend calls a function that driver does not have, without
checking, and there is no error to catch. The OpenCL backend could not be linked for the same phone
at all, for two functions its driver lacks - which is why the APK ships the Khronos ICD loader as
the library the backend imports, so the binary starts on any phone, while the app links the
vendor's own where there is one ([npu-prefill.md](npu-prefill.md)). Neither is a property the
profile could have carried in advance; both are the driver's.

So each device beyond the host is asked in a second process first: this same executable, started
again with the device's name, which runs everything that touches that device and prints its facts
as one line. If the line comes back the facts are taken; if the child dies, or does not answer in
its time, the device is marked unusable with the reason. Either way the probes in this process
leave it alone. An unusable device is weighed by nothing and kept out of the run - the fitter is
not asked about it, no layer is placed on it, and the run names the devices that survived so
llama.cpp's default list does not hand it back - because what ended the probe would end the load the
same way. The devices that survived keep what the fitter placed on them; with none left, the host
carries the run (`surviving_devices`, #606).

The same phone, the same build: the plan now completes in 23 s, prints
`device Vulkan0: UNUSABLE - its probe ended the process that ran it (signal 11)`, keeps it out, and
the run decodes at 1.87 and 2.02 tok/s on the cores with the backend's library still beside the
executable. On the laptop, where the device works, the plan is the same as before and the second
process costs about 3.5 s, most of it the child measuring the host again as its own reference.

Starting a second process is the front-end's business, so the probe takes a runner, built from the
arguments each front-end hands `probe_and_plan` to start itself again (`AutoPlanOptions`); `bmoe-cli`
and `bmoe-server` each give them (`--probe-device` is the child's mode in both, and the child's whole
side is one call, `probe_device_child`; `--no-isolated-probes` turns it off). Where a platform has no way to start one the runner is empty and the probes run
here, as they always did: that is the case on iOS. Windows has its own implementation of the child,
run on a laptop's integrated GPU through Vulkan: the plan read `device Vulkan0: ... probed in a
process of its own` and the run went on (see [A planner run on Windows](#a-planner-run-on-windows)). The time limit is two minutes, and it has not been
seen to fire.

What this does not do: it measures a matmul, not a prefill. The loaders that fill the device's
slots from flash, and the storage under them, are not in the probe, so on a machine whose storage
is the bottleneck the real gain is smaller than the ratio. And it does not arm a device where the whole
model fits and nothing streams: there the question is where the whole model runs, which the capacity
fitter answers on a device with memory of its own, and a timed decision answers on one that shares this
memory ([A model held in memory, on a device that shares it](#a-model-held-in-memory-on-a-device-that-shares-it)).

## The storage probe

**Nothing to run beforehand.** The probe is part of `--auto`, happens once inside the load, and
asks the caller nothing. It costs about a second of a load already measured in seconds - 6.3 to 6.9
on the desktop it was validated on - against a lane count worth 12% of every token afterwards.
`--no-probe-io` opts out for a caller that must not touch the drive at all.

On a phone with slow storage it costs far more, so the server keeps what it measured on a model file
while it runs, and an auto load of that file plans from it (`AutoPlanOptions::known_storage`). A plan
a person asks for always measures.

It reads the file the experts are in (`ModelProfile::expert_file`), which on a model split into
shards is not the file the caller names: the first shard can be metadata alone. Read there, an 85
GB model in three files answered 101906 MiB/s from a 5 MB file the drive had in its own cache, and
the plan priced a token of expert reads at 38 ms. Read where the weights are, the same drive
answers 6843 MiB/s.

It measures the rate curve around the model's own expert slice, at one, two and four lanes, taking
the median of three samples at the size that decides anything, and picks the **largest** lane count
that reaches within 5% of the best rate. It also measures the price of a **refault** — page-sized
scattered reads, one lane — because that is what a group left mapped costs once pressure has dropped
its pages, and it is not a fraction of the sequential rate but a different order of magnitude: 24
MiB/s against 2800 on this desktop, **116x**. Without that term, leaving a group mapped looks nearly
free and the plan under-spends on residency by two orders of magnitude.

Both are read the way the engine reads, at granules the machine states rather than at 4096. The
reader asks the file it opened for its direct-read alignment (`pio::direct_alignment`: the kernel's
`statx` answer on Linux and Android where there is one, the filesystem's block size otherwise, the
volume's sector sizes on Windows) and cuts its windows to that; the probe reports it as
`storage.align`, or `0` where the platform did not say and the reader fell back to 4096. A refault
is read one VM page at a time, because that is what the kernel faults in: 16 KiB on Apple silicon,
4 KiB on most Linux and Android kernels.

### The decisive sample is sized in bytes, not in requests

The sample at the point that decides something used to be a fixed **request count**, which makes its
duration shrink as the storage gets faster: 160 requests of 664 KiB is 106 MiB, about 40 ms on this
NVMe, and a 40 ms measurement on a general-purpose OS reports scheduling noise. Three consecutive
runs on the same machine answered **1116, 1526 and 2583 MiB/s**, and the plan's predicted ms/token
moved with them by more than 2x — which would have poisoned the prediction-versus-measurement loop
before it could correct anything.

Sized by bytes instead (512 MiB per sample), the same three runs read **2832, 2845 and 2861 MiB/s**
and predicted 202, 206 and 197 ms/token. The probe now also records its own spread across repeats,
and the plan quotes it when it is wide: a rate that is not repeatable makes every number downstream
of it unrepeatable too, and a reader comparing two runs deserves to know that before concluding
anything from them.

Largest, not smallest, and that is a correction the machine forced. The rule used to take the
cheapest count inside the tolerance, on the reasoning that where two lane counts deliver the same
throughput the cheaper one is strictly better: fewer threads, less queueing, less contention with
the compute the reads are meant to overlap. Sound, and wrong. On the desktop SSD here the probe
cannot separate two lanes from four - repeated runs pick either, medians and all - while the engine
is not ambiguous at all: three interleaved 64-token runs give **4.648 tok/s at two lanes against
5.261 at four**, +13%, with no overlap between the groups.

So a lane buys something this probe does not measure. What it reads is aggregate throughput; what a
streamed decode also spends is **latency**, waiting for the slice the next expert needs, and a queue
that drains sooner ends the stall sooner even when the bytes per second come out the same. Until
that is measured directly, the tie-break follows the evidence rather than the principle: inside the
probe's own resolution, more lanes. With that, the pick is stable across runs.

### What it will not tell you

The same probe tries to answer whether a live mapping of the model serialises concurrent uncached
reads, by reading with a mapping alive and again after releasing it. **It reports `Yes` or nothing,
never `No`**, and that is a deliberate limitation rather than an oversight.

On the desktop where the engine gains 24% of decode from `--release-mmap` — its own read rate goes
from 871 to 1680 MiB/s — this probe sees the two arms within 2% of each other. Whatever it is
failing to reproduce (most likely the access pattern: it reads uniformly at random where the engine
walks expert slices layer by layer against a warm cache), its fidelity is established in the
positive direction only. A negative from an instrument that missed a known positive is not evidence
of absence, and printing one as `measured` would be exactly the confident wrong answer this design
exists to avoid. So the plan prints the two rates, says the probe saw nothing, and tells you to
measure `--release-mmap` yourself.

## A rule that a machine took back

**Threads from core classes: proposed, shipped, refuted, withdrawn — in a day.** The rule set the
count to the fast class, because every thread meets the same barrier and one on a slower core sets
the pace rather than adding to it. The first heterogeneous machine it met disagreed: a phone
reporting two prime cores and six others got two threads instead of four, decode compute went
0.127 → 0.195 s/token and throughput 4.24 → 2.68 tok/s. Half the threads cost more than the
imbalance saved, and nothing in this planner knows where that trade turns over.

What survives is the fact. The classes are measured, they are printed, and the knob keeps its
default — because a count derived from them would need a thread sweep on the machine itself, which
is a probe this does not have. The same reasoning retired the prefill count at the same time: it is
*plausibly* helped by every core there is, and plausibly is precisely what does not ship here.

It is worth writing down that this is the second principle in two days to be overturned by a
measurement rather than by an argument — the lane tie-break was the first. Both were sound. Neither
was true.

The probe it lacked now exists, twice over: a GEMV sweep in the model's own format sets the count on
a first load, and where a front-end keeps the verdict the first answer measures the class boundaries
against it on the model itself ([Lossless knobs measured on the first answer](#lossless-knobs-measured-on-the-first-answer)).

## Where a rule is still cruder than the fact it stands in for

**The "fits" exit asks for air, and the ratio is still policy.** The case is the phone, and it is
the common one rather than the exotic one: an 8B-class MoE that fits in 12 GB *just barely*. It
fits on paper. In practice the system, the app and the kernel's own page cache sit on top of it,
and what the last few hundred MiB go to is decided by whoever touched memory last — so a resident
model is reclaimed from underneath every few tokens and refaults its dense set from flash a page at
a time. Streamed, the same model holds a pinned dense set and a cache that *chooses* what to keep,
and decodes faster than the "fully resident" version that keeps losing itself. The measured case is
stark: the 35B fully resident through mmap decoded at 0.1 tok/s where streaming it decoded at 5.0.
Fitting is not the same as being left alone.

So the exit now asks a second question. Where a reclaim is **cheap for the kernel** — it compresses
the page, or drops a clean one — residency must leave room beyond the model itself, `fits_air_ratio`
of what it would hold, or the experts stream and the plan says why. Where a reclaim has to write to
a disk the kernel is far more reluctant and the classic host offload stands; where the allocation is
exempt nothing can take it; where the limit is a hard per-process cap nothing is taken at all, and
the margin for that case is already the largest of the three. An unprofiled machine keeps the old
behaviour, like every other missing fact: the evidence is specific to cheap reclaim and does not
entitle a rule to generalise past it.

That ratio is policy, not measurement, and it is deliberately crude because the error it guards is
asymmetric by two orders of magnitude — streaming a model that would have fitted costs some reads,
residency on one that does not costs fifty times the throughput. What narrows it is the headroom
probe above, which the air test already reads through the budget: where the headroom is measured,
the air being counted is real spare capacity rather than an accounting figure, and only the
multiplier is still policy. The same measurement is what stops the budget being read as a floor
on a compressing machine, which is why the two were one piece of work rather than two.

The multiplier is a fifth. It was 1.0, "leave as much as you take", and a bar that grows with the
model is the wrong shape for a risk that grows with what the rest of the machine may take back: a
model that fits with almost nothing beside it is the case, and a fifth of it beyond the margin
already separates that case, while 1.0 streamed any model holding more than half of what the process
may hold: a 21 GB model on a 31 GB Linux laptop streamed with an expert cache nearly as large as its
experts ([field-reports.md](field-reports.md)).

## What is not probed yet

- **A machine with a device to try it on.** The bandwidth probe runs on every backend that
  registers, and the routing that acts on its answer is in the session. Neither has met an
  accelerator: this machine registers only the CPU, so the probe measures the host's figure, the
  rule finds nothing to compare it against, and the plan says so. The mechanism is complete and
  unverified, which is a different thing from missing, and the plan distinguishes them.
- **The width rule on any machine but one.** The widest graph is now chosen (see "The widest
  graph" above), and every figure behind the rule comes from one 16 GB laptop with a GPU that shares
  its memory. Owed, each on its own hardware: a phone with an NPU, where each prefill piece re-reads
  its experts through a slower store and the holdable figure is a quarter of the laptop's, so the
  rule will choose a narrower graph than the one a prefill was measured at there; a machine with no
  accelerator at all, where the prefill is the cores' and its cost per piece is not the device's; a
  discrete GPU, whose buffers are not this pool's and are left out of the share.

The residency budget is `MemAvailable` on every platform that reports it, capped by what this
process's memory control group still lets it take (`pio::cgroup_memory_left`: the tightest limit of
its group and every ancestor it can see, less what each holds, crediting its file pages on both LRU lists as
`MemAvailable` does: a model file the last load read twice sits on the active list, and crediting only the
inactive one read a rented box's 30 GiB group as 10 GiB on the second load).
A rented GPU box reported 103 GB available inside an 85 GiB group; a plan sized from the first
figure would be ended by the second. The cores are read the same way (`usable_cores` in the hardware probe):
the CPUs the process may be scheduled on (its affinity mask, which a phone narrows for an app it
keeps in the background and `taskset` or a cpuset narrows anywhere) and no more than a CPU control
group's quota lets it run at once (`pio::cgroup_cpu_limit`: `cpu.max` in v2, `cpu.cfs_quota_us`
over `cpu.cfs_period_us` in v1, the tightest of the group and its ancestors, rounded up). Either
one leaves every core of the machine visible to `hardware_concurrency`: a rented box showed 128
cores under a quota of 30.7 CPUs, swept its threads over all 128, and measured its host expert
rate at 77 GiB/s in bursts shorter than the quota's period, against 56 when the same probe was
pinned to 32 CPUs. The count is now 31 there. A burst of a few milliseconds still runs on more
cores than the quota sustains, so the rates measured under a quota stay an upper bound. On a machine whose
reclaim *compresses* that is a floor rather than a cap: the phone held 3.8 GB of pinned dense set
plus cache with 3.6 GB "available", because the kernel compressed other processes' idle memory to
make room, and reported 5.6 GB available afterwards. The honest budget there is the compressible
headroom, which is estimated where the machine publishes the two facts behind it (see
[The headroom probe](#the-headroom-probe)). Where it does not - the compressor's statistics are
not readable to an unprivileged process on some phones - the reported figure stands: an unpinned
plan under pressure there streams with the cache off and says why, and a pinned `--cache-mb` wins
over the floor.

One caveat on the budget itself: it is a reading of a quantity that moves. The same machine and
model planned twice minutes apart produced 4.3 GB and 8.2 GB of available memory, and therefore two
different cache budgets. The plan quotes the number it used, which is what makes the difference
visible rather than mysterious.

The reading is taken once memory has stopped coming back (`io/memory_settle.h`,
`plan.facts.settle`). A process that just ended returns its pages as its exit runs, and a driver
may free a device's buffers from a worker of its own after the call that released them, so a plan
made right after a run that held a large model can read gigabytes too few. Before the probes,
available memory is read every 150 ms while it still gains more than the larger of 64 MiB and 0.5%
of the machine's memory, for at most 4 s; a reading that falls is taken as it is. A settled machine
pays one more reading. Where the figure rose, the log says from what to what and how long it took.
In a published run on a 31 GB laptop with integrated graphics, two `--auto` loads of eight streamed
a 21 GB model holding 1 to 2.5 GiB the system could not take back, where the other six held it whole on the GPU at three
times the decode rate. The reading is the input that can move that far between two loads of the same
model; whether it was the cause there is still to be confirmed on that machine.

### A planner run on Windows

`--auto` on a 16 GB Windows laptop (14.8 GiB visible, NVMe, an integrated GPU), Qwen3.6-35B-A3B
Q4_K_M (20.7 GiB, larger than the machine's memory), 12 prompt tokens and 128 generated. Runs 1
and 2 are a CPU-only build, back to back; run 3 is the 0.40.3 release archive, which carries the
Vulkan module:

| Run | Available at plan time | Cache planned | Threads | Decode | Hits in decode | Predicted / measured |
|---|---|---|---|---|---|---|
| 1 | 6.9 GB | 4437 MiB | 16 | 3.39 tok/s | 78.9% | 0.351 / 0.295 s/token |
| 2 | 9.3 GB | 6776 MiB | 8 | 4.78 tok/s | 88.4% | 0.287 / 0.209 s/token |
| 3 | 9.1 GB | 7066 MiB | 4 | 5.01 tok/s | 88.9% | 0.199 / 0.199 s/token |

All three plans completed and all three runs streamed the experts with unbuffered reads and the dense
weights in anonymous memory, The first two came in faster than predicted: the plan credited the cache with the linear share (24%
and 36%) where this routing gave 79% and 88%. The budget is the one-shot reading above at work, the
same machine minutes apart. In run 3 the integrated GPU was probed in a process of its own
(`device Vulkan0: one token 20 GiB/s ... probed in a process of its own`, against 27 GiB/s for the
host) and kept out: it reads the host's own memory, so it frees nothing, and it computes a
128-token matmul at 0.4x the host's rate. What no run here covers is the process's own memory
figures, which Windows does not report yet (`rss_mib=-1` in the phase lines).

Compute devices are enumerated through `ggml_backend_dev_*` and measured, and two rules read them:
the choice of the prefill device, and the device tier of the expert cache. A device whose memory is
host memory frees nothing when a tensor moves off it, which is why the capacity tier is nearly inert
on an integrated GPU and only the bandwidth tier is left.

The device tier (`choose_device_tier`, [measured-planning.md](measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)):
the experts used most live next to the fastest processor, as RAM holds what flash would read. Where
every layer's dense part is on devices with memory of their own (`n_gpu_layers` past `n_layer`:
llama.cpp counts `n_layer + 1` slots, the output last, so `n_layer` of them still leaves the first
block on the host) and a device computes the model's
experts faster than the host by `min_backend_win`, the card's free memory past its dense part holds
a cache of the experts used most, from every layer, computed on the device: every layer's experts
are kept on the host (resident or streamed, as the regime then says) and the bytes become
`--device-cache-mb`. Those bytes are what the capacity fitter gave whole layers' experts plus what it
left free under one more whole layer (`Placement::device_spare`, read off the free figure the fitter
planned against, less its margin): the fitter fills a card by the layer, a cache by the expert, so a
small card whose dense part fits and no whole layer does still gets its cache. With several cards
the budget is one figure llama.cpp splits as it splits the layers, so it is the largest whose every
card's share fits that card. The floor is the RAM cache's, one token cycle: under it a cache evicts
an expert before the same token needs it again, and the fitter's placement stands. It needs no
record of the routing, since the cache fills from use; with one, the plan says how much of a token
it serves. The fitter measured a graph without the cache, and with it a wide graph gathers a layer's
experts into the device's compute buffers, so the session treats the planned size as a ceiling: where
the context cannot be created beside the cache, the cache gives up a quarter at a time down to one
token cycle (measured why on a 24 GB card with DeepSeek V4.1, where a 15.3 GB cache left 2.4 GB of
prefill buffers nowhere to go). The cache is only one of three reasons a context can be refused
(a quantized V cache on a backend without flash attention, and a graph too wide for the memory
left, are the others), and none can be told from the others before asking, so each remedy is first
asked for with the cache as planned and the cache shrinks only where it did stand in the way
(`core/src/engine/context_fallback.h`); the session records and reports the size that opened. A draft
opens in the same ask as the target, its context and the room its driver takes on the card for the
target's rows it reads. Made after the ask, it found the card the ask had filled. On a rented 16 GB card
a `--device-cache-mb 8192` the context fell back to 1093 MiB beside left no 17 MiB for the MTP head's KV,
and the open failed. So a draft that does not fit is one more refused ask, and at the floors the open
fails saying so instead of running out of memory later. Where the device is not faster, a fact is missing, or not every dense part fits, the
fitter's placement stands and the plan says which. On a shared pool, or with the caller's own
placement, it says nothing and changes nothing.

Whether the cache is served is decided by calculation, because a device faster at the experts is
not enough: every miss crosses the link first. Both sides are priced from the probed rates, the
cache with its misses uploaded at the hit share its size reaches (`device_cache_decode_seconds`) and
the fitter's placement from its ceiling (`fitter_decode_ceiling`: the bytes it computes on the host at
the host's probed expert rate, the rest at the fastest device's, nothing for crossings or overheads),
at the half of it such placements were measured to reach (`fitter_ceiling_realized`).
The load serves the side priced faster and times its own decode; a side measured stands at its
measurement, and the fitter's placement takes over only where it is past the cache by
`min_backend_win` ([measured-planning.md](measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)).
No load is opened to try a side, and a side that cannot be opened twice loses
([measured-planning.md](measured-planning.md#decisions-fixed-at-load-priced-served-then-measured)).

### Who computes the device cache's misses

`--device-cache-cpu-share` hands part of a device cache's misses to the host instead of uploading
them ([backends.md](backends.md)). It is a person's setting: the plan uploads every miss
(`choose_device_cache_cpu_share`) and names the flag. The share is fixed when the context is created,
so its two sides cannot be switched within a load, and no price of it held, because the price cannot
see whether the cache fills: a cache that never fills computes no miss on the host and pays a host
hop on every MoE layer anyway. Measured on a rented 32 GB card (RTX 5090 class, PCIe 4, 48 cores)
with Qwen3.8-Flash-Next Q2_0: a share priced at 0.89 decoded at 70.9 tok/s against the cache's 103.
On a 12 GB card with a 6-core host (RTX 3060 class, Flash-Next IQ3_S), a share of 0.76-0.78 took the
decode from 18.5 to 21.1-21.2 tok/s (#519), which is the case it is for. Deciding it took a load of
its own for each side, timed before the first answer, and that timing is gone
([measured-planning.md](measured-planning.md#decisions-fixed-at-load-priced-served-then-measured)).
Over streamed experts the pair is not gated.

The layers the fitter split (`price_layers_home`, [measured-planning.md](measured-planning.md#step-3-the-cost-of-a-device-measured-on-a-real-layer)):
where the capacity fitter put the dense part of some layers on a device and left their experts on
the host, each crosses twice a token. Those layers' dense matmuls on the device plus their crossings
are priced against the same matmuls on the host, on the device's rate on this model's own dense
matrices and its measured crossing. Where the host wins by `min_backend_win`, bringing those layers
home whole is one more candidate in the ranking, its RAM their dense part and (bounded by all of it)
the context, against the cache; funded, the plan is made again with the device keeping as many whole
layers, at the top, and the rest on the host. A device that cannot be shown to hold them (the file's
largest layer, as many times, in its free memory) keeps the fitter's placement.

The compute facts come from one real layer of the model (`core/src/plan/layer_probe.cpp`): the
block's expert matrices as `mul_mat_id`, top-k per token, and its other matrices as matmuls, from
the file's own bytes, on the host and on every device. A host and a device are always compared on the
same experiment: the real layer where both ran it, the synthetic GEMV (which also sweeps the thread
count) otherwise.

### A device expert cache warmed at load

A device expert cache starts empty and fills on its misses, so a short session pays every expert it
will hold as a miss inside a decode step. A load timed on such a session times those first touches. On
a rented 32 GB card with Qwen3.8-Flash-Next Q2_0, a cold 26 GB cache served 91.5% of its first 256
tokens' experts at about 11.0 ms a step, where the same cache warm served 97.8% at 8.8 ms. On a 24 GB
card the hit was the same at a 19 GB cache, so those misses were first touches, not a cache too small.
On a 12 GB card an earlier warm bought nothing for its load time: there the misses were the cache's
size. Strata, on the same card, starts from a routing profile that fills 76% of the experts.

So `--auto` warms the cache at load (`device-cache-warm`, `choose_cache_warm`) with what the model's own
routing record decoded most often (`hottest_experts`), hottest first, up to the cache's slots, on the
path its misses take: an upload to a card, the file into the slots where the host writes them in place.
It does so where the record says the cold misses are first touches and the fill costs no more than
they would:
- **what a warm holds:** the hottest whole experts the cache's bytes take;
- **what it saves:** those bytes on the miss path, never priced below the fill's own measured rate per
  byte, at the share of the record's cold misses at this cache that are first touches. That share is the record's decoded experts' bytes over its missed
  bytes, capped at 1, and is an upper bound, since some were first seen in the prompt;
- **what it costs:** the same bytes at the rate the last warm here filled them (`MeasuredKnobs::warm_experts`,
  `warm_s`), or on the miss path itself before any warm. They are the same bytes on the same path, so a
  fill priced inside the margin of what it saves is taken: it moves them out of the steps.

A miss inside a step moves the same bytes from the same place as the fill, a layer at a time with the
step waiting, so it costs at least what the fill measured per byte. A fill measured slower than the
probed miss path says the path was slower on that load, not that the fill costs more than the misses.
On the 32 GB card, one load filled the same 10844 experts in 1.60 s where three before had taken
0.76-0.92 s. The rule then turned the warm off for every load after it.
The warm now depends on the share of first touches, and on the fill only where it was measured cheaper
than the misses.

The cache is not warmed where it is lent to a prompt's wide passes, which empty it before the first
answer, and not without a record: there is nothing to warm with. A load that serves the device cache
records the routing only when it times nothing (`record-unstreamed`, above), so the first loads run
cold, and the next plan warms. The load that times the cache's side is warmed like any other. And on
every side the rate a load is kept at leaves out the probe's settling window, so a cold cache's first
touches are not weighed against a placement that has none. Before this, a warm fitter's placement at
96-108 tok/s was compared with a cold cache at 88-91, and the fitter's placement was kept. The host
call stays its own decision across loads, on that side (`plan.host-call`), timed only by a load that
does not draft: a load with a draft serves the lookup a plain load serves.

### A streamed model on a device that shares memory

EXPERIMENTAL (`shared_device_cache`, `plan.shared-cache` in [decision-tree.md](decision-tree.md)).
On a machine whose accelerator reads the host's own memory, a model too large for it streams its
experts and computes them on the cores. A cache of experts on the device is then no second copy: the
streaming plan's expert cache, in the same pool, becomes the device's, its misses read from the file
straight into its slots (`--device-cache-fill-lanes`, at the storage's best lane count for the
expert slice) and the next layer's experts read ahead (`--device-cache-read-ahead`, the model's
top-k), and every layer computes on the device. Both sides are priced, the stream at its own
allocation and the device from its measured dense and expert rates, the model's hit curve at that
cache size and the storage rate; the device takes over past the stream by the margin once a side is
measured, and on two prices alone the faster price serves (the margin guards a measured incumbent
against noise, and between two prices there is none), and the side a load serves is timed as it serves (`device_cache_tps`, `no_device_cache_tps`). The load compares the
device's answers with the cores' once the cache is armed (`open.answer-check-cache`) and reopens as
the stream where they differ or where the device cannot open the model.

Where the device also has memory the firmware reserved for it (`private_memory_free`, the whole
buffers its local heaps take; see the topology section), the cache grows by that much: it is a buffer
of the device's own, so the reserve holds part of it and the host's pool holds what the stream's cache
held, no more. The stream behind it keeps its own cache. On a machine whose firmware gave the GPU
96 GiB as one heap and whose system counts about 32, the cache is the stream's plus 95 GiB.

The device has a bound of its own besides the host's pool: what its backend says it can still take
(`memory_free`, as `ggml_backend_dev_memory` reports it, less the room the fitter leaves on every
device: `device_bound`). Every layer computes there, so the weights the experts leave, the whole
context and the compute buffer sit beside the cache, and the cache gets what is left of that bound
beside them (`held_with_every_layer`). On a 16 GB unified-memory desktop the driver keeps a working set
of 12.1 GiB; a cache sized from the host's 12.9 GiB available alone came to 8.8 GiB, the device then held
70 MiB past its working set, every allocation was accepted and the first command buffer failed (#860).
The bound is each backend's own figure, read the same way for all of them: a live working set or heap
budget where the backend has one, a fixed total where it has only that, and nothing where it reports 0
(such a device is held to the host's figures alone). Where what is left falls short of a token cycle,
the stream stays and the plan says why.

Measured on a 16 GB unified-memory laptop with Qwen3.8-Flash-Next Q2_0 (62 GB file, 32 GB of
experts): the stream decoded at 3.6-6.3 tok/s and the device from a 5 GB cache at 13.6-13.9, the text
identical; priced at 15.1.

A request is its prompt too. Where loads timed a prompt on both sides, a request's whole time decides.
Before that the decode decides, less what the device's prompt lags by: the probe applies a real layer of
the model as wide as a prompt on every processor, and a device slower there than what computes the
stream's prompts (the prefill device, else the cores) costs a request the difference, for the prompt
tokens this machine's requests bring (`add_prompt_lag`). That price is of the compute alone, the least a
prompt can take, so it only rules a device out. On a 12 GB phone one GPU was priced at 15.8 tok/s against
10.4 on the cores and probed at 0.04x of them on a prompt. Weighed on the decode, it was served: a
48-token prompt took 40 s, and a 733-token one lost the device.

A prompt wider than the cache serves (32 tokens) reads most of a layer's experts each pass; the ones
the cache does not hold are filled into the graph's copy on the same lanes, from the file, instead of
being copied from the mapping one range at a time. On the same laptop, a 3022-token prompt: Qwen3.6-35B
prefilled at 268 tok/s (59 before that fill, 538 streamed with the prefill device), Flash-Next at 123
(202 streamed), its first token as soon as the stream's (44.9 s against 46.5) since the load is
shorter, then decoding twice as fast.

Each such pass re-reads every expert the cache does not hold, so a pass fewer is that read fewer, and
the policy that holds compute buffers to their share of memory (a prompt paid once, the cache every
token) does not fit this side: its passes are not cheap. The cache is therefore lent to the prompt
(`--device-cache-lend`): its slots live in the device's compute buffer past what the small batches
use, a wide pass takes that memory while it runs (the cache empties before it and refills from the
misses after), and the pass is as wide as the cache and the small batches' buffers hold together, up
to the context. The cache the answer decodes from keeps its size. On the same laptop, Qwen3.6-35B
Q4_K_M at an 8192-token context, a 2959-token prompt: 215 tok/s in 1024-token passes (64 thousand
experts filled, 7.5 s), 367 in one pass (25 thousand, 3.1 s), first token 21.4 -> 15.8 s, the decode
unchanged (25.0 / 25.1 tok/s, hit rate 94.7%) and the text identical. Giving the wide pass its own
buffers instead took the memory from the cache: the same prefill, the decode 10% slower. The plan arms
lending on this side only where the cache and the small batches' buffers fit in one buffer the device's
backend allocates (`buffer_max_bytes`, its buffer type's largest size, read by the hardware probe): a
backend that allocates its compute buffer in smaller pieces cannot bind the cache inside it, keeps the
cache in memory of its own beside it, and a pass widened on the lend would then hold both. On a 12 GB
phone, 0.52.0 widened the NPU's passes to 4096 tokens on a 2.2 GiB cache the backend could not hold in
its 512 MiB buffers: a 2.8 GiB compute buffer beside the cache, with 2.7 GiB available, froze the
phone. A size not read is not one the lend can be shown to fit, so it stays off there too; the mechanism itself serves any device, the misses written in place where the host
writes the device's memory and uploaded on the backend's queue elsewhere (gate G25g runs it on a device
of the second kind, G25h on one of the first where the build has one: misses filled in place, read ahead
in the background, every background fill held back so that a lookup that reads a slot before its fill
lands fails the gate, each run against the same cache filled by copies).

How the misses reach the slots is a fact of the device, `miss_fill`, asked of its backend where the
devices are listed: the function the backend's registry exports for it
(`ggml_backend_buffer_get_host_base`), the same one llama.cpp's cache asks for. Where it exports one the
fill lanes read straight into the slots (InPlace). Where it exports none (the Snapdragon NPU's, whose
buffers the host can write but whose weights it lays out its own way as they arrive) the cache is
filled staged (#877): the lanes read each miss into host staging, and llama.cpp uploads it through the
backend's own write. The plan prices that miss at the lanes' rate and the upload's one after the other
(`ComputeDevice::upload_rate_gibs`, from the device's own host memory where it offers one: the
device probe measures the upload for such a device even when it shares the host's memory, since the
backend's write is the cost), arms no read-ahead (llama.cpp reads ahead only into slots the host
writes in place), and the session's log says `staged`. A staged read bypasses the system's file cache
as the lanes always do, so a miss the file cache used to serve to the mapping's copy now reads flash:
the load times its decode, and the measured side decides.

Without the fill (no lanes, typed by hand, or a session whose install was refused) the cache copies
each miss out of the model's mapping, whose expert pages were handed back at load, so the copying
thread faults the miss in alone. Before the staged fill, that was every miss on such a device. The
storage probe times that path
itself, `mapped_copy_mibs`: it maps the expert file, hands the pages of a few expert slices back with
the engine's own calls (out of the mapping and out of the system's cache of the file), and copies
each slice on one thread, at most 64 slices or one second (offsets drawn across the experts' spans,
past what the mapped read arm warmed). The plan prices a copied miss at that rate, and where it was
not measured at the storage's one-lane rate at the expert slice, saying it is unmeasured. A system
that cannot drop a file's cache (Darwin, Windows) leaves it unmeasured: the copy would time memory,
and a second plan what the first read in. On a 16 GB laptop, before that rule, the first run copied
at 850 MiB/s against 2843 for one lane at the slice, and the second at 16855. On a 12 GB phone
with a Snapdragon NPU the cache side was priced on the best lanes at about 22 tok/s and decoded at 5.5
to 8.4, each token's time 67 ms plus 270 us per major fault (#876), which the staged fill above
replaces (its phone run is owed).

What a decode here measured comes first. The probe counts the major faults its copies took
(`mapped_copy_fault_bytes`, the bytes one fault moves on that path: a page, or a page and what the
kernel read ahead), and a load that timed its decode fits the seconds a step spent per fault
(`MeasuredKnobs::decode_fault_s`, [measured-planning.md](measured-planning.md#step-5-the-decodes-own-cost-the-coefficient-a-runs-counters-correct)).
A copied miss is priced at the decode's rate (bytes per fault over seconds per fault) where both are
known, else at the probe's copy, else at the one-lane rate (`miss_read`, the one place a miss's rate is
chosen, its words saying which). A platform that counts no faults leaves the decode's figure unmeasured.
The rate the lanes read at during a decode scales the whole storage curve down the same way
(`StorageFacts::rate_scale`, the `read-rate` line).

### A model held in memory, on a device that shares it

On a machine whose accelerator reads the host's own memory (an integrated GPU, Apple's unified
memory), the capacity fitter's placement is set aside, because its arithmetic counts that one pool
twice (`placement-declined`). That settles capacity and nothing else: where the whole model is held
in memory (`fits`, or any model with no experts, which the cores hold whole on every plan), running it
on the device frees nothing and costs only its compute buffer, and what is left is which engine runs
it faster. That is decided by the first load, on the model itself. Until a load has timed both
sides, `choose_shared_device` opens the device (every layer and the output head, named in
`device_split` so no second backend that drives the same silicon takes a share) and asks the load to
keep the faster: the load compares the model's answers on the device with the cores' before it serves
(below), which decodes the model on both, so it also times the two there, one token at a time as an
answer is decoded and once as wide as the session computes a prompt, and keeps the side a request of
this machine's is shorter on (`KnobTrialConfig::answer_prompt_per_token`, the prompt tokens a request
brings per decoded token: `MeasuredKnobs::mix_*`, or the default mix on a first load). The prompt is
not timed at the width the answers are compared at, because the two sides' prompt rates move apart
with the width: a processor with wide parallel units pays a graph's fixed cost once per graph and gets
faster per token as the graph widens, and the cores reach their rate a few dozen tokens wide. One
integrated GPU ran a prompt at 0.56x its cores' rate 64 tokens wide and at 1.42x 512 wide (1.70x at
2048), so a timing at the comparison's width sent a model to the cores, which ran its prompt 31%
slower (#714). The session's own graph width is the one that speaks for a prompt, but a whole graph of
it on each side costs a first load seconds (19 s on the cores alone for a 4B dense model 512 wide), so
the widths are climbed instead (`answer_prompt_widths`): from the comparison's width, doubling, up to
the session's own, and the climb stops once the side ahead is not losing ground by more than the margin
(`prompt_ranking_settled`), since a wider graph then only widens its lead. A model the GPU leads from
the first width stops at the second; that integrated GPU's MoE, behind up to 128 tokens and ahead past
them, stopped at 256. The reference on the cores is widened only as the climb reaches a width. The
device is the side opened because the comparison needs the placement open; the cores take the model,
reopened on them once, where a request is shorter there by `min_backend_win`. Both sides' rates are
kept, the decode's and the prompt's (`MeasuredKnobs::shared_device_tps`, `no_shared_device_tps`,
`shared_device_prompt_tps`, `no_shared_device_prompt_tps`), so every plan after that load reads a
measurement and opens the faster side at once, by the same rule (`bmoe/serving_side.h`): the device
unless the cores are faster by the margin. A record with no prompt rates (an earlier engine's) weighs
the prompt on the probes' wide matmul as before. A served load then keeps its own side at what it decoded at
(`KnobTrialConfig::shared_device_side`). No other load is opened to try a side
([measured-planning.md](measured-planning.md#decisions-fixed-at-load-priced-served-then-measured)).

### A model held in memory, drafting with its own head

A model that carries its own MTP block can draft the next tokens and verify them in one decode
([mtp.md](mtp.md)). Whether that pays depends on the machine, and no probe can tell. A verify computes
several positions at once, and on a mixture of experts each position routes on its own, so a verify
reads the union of their experts:
- **Streamed from the file:** a token's reads went from 32 to 51 MiB on a 16 GB laptop, and the draft
  lost. The plan does not offer a draft to a model it streams on the cores.
- **Held whole on a GPU:** a step costs little more for a few extra positions, and the head paid about
  18% on a rented 24 GB card with the model resident (75.5 → 89.4 tok/s), and about 40% split between
  a card and the host.
- **Served from a device expert cache that holds a verify:** on a 16 GB unified-memory laptop serving
  Qwen3.6-35B Q4_K_M from the device cache (experimental, [above](#a-streamed-model-on-a-device-that-shares-memory)),
  the decode went from 24.2 to 34.6 tok/s with the head drafting 3 tokens, and to 37.7 with a separate
  drafter. 8 tokens was slower than 3.
- **Held whole on the cores alone:** the step reads that union at the memory's own rate, and nobody
  has measured it.

So the draft is a decision across loads (`choose_spec`), among the drafts the model has and none. It
is asked on the plan as it will serve, after every other rule, and only where:
- the model has a draft (`draft_options`): its own head, inside the file or in a file of its own the
  front-end paired with it (`ModelProfile::mtp_head_file`: an `--mtp-head` typed with `--auto` and without
  `--mtp`, `plan.facts.head-file`), and a draft model the front-end paired with it
  (`ModelProfile::drafter`). The server pairs either file of the model's folder from the headers
  (`companion_for`); with the CLI, a `--drafter-file` typed with `--auto` and without `--drafter` is the
  pairing (`plan.facts.drafter`). A head's file is placed by the plan made again with it armed
  (`place_draft_file`). The engine never looks for a file;
- the side keeps a verify's reads in memory (`verify_reads_held`): the model held whole, or a device
  expert cache that holds `1 + draft` token cycles (`token_cycle_bytes`), the most a verify's union can
  read, on a device that shares the host's memory or on a card with memory of its own;
- the front-end keeps records, the session decodes greedily (`temp` 0, no penalty), and `spec` and
  `trial-spec` are not pinned.

**A draft's gain is the cache's.** A verify reads the union of its positions' experts, so what a draft
buys depends on whether the cache holds that union. On a 16 GB laptop a draft model paid +56% on
Qwen3.6-35B, whose cache holds much of the model, and +15% on Flash-Next, whose hit fell from 90.6% to
84.9% at a draft of 3 (71.4% at 8); on a 24 GB card with a 15 GB cache it paid +70% on Flash-Next. So
each draft is priced at the cache this plan leaves it (`step_rates`, `step_seconds`):
- **the verify step** of `1 + draft` positions, from the model's routing record replayed as verifies
  (`verify_trace`: every `1 + draft` decoded tokens one step, per layer the union of their experts, kept
  as `ModelProfile::verify_curves`): its bytes and the share the cache serves; hits at the device's expert
  rate, misses through the miss path (the file into a shared device's slots, the link to a card's);
- **the draft's own pass:** one block per drafted token for the head, its weights once a step for a draft
  model;
- **the tokens a verify yields**, `1 + α + … + α^draft`, at the acceptance the draft's own timed load
  measured (`spec_accept`, `drafter_accept`, with the width it drafted at) or the prior
  (`PlannerPolicy::draft_accept_prior`, 60% at a draft of 3, inside the 54-71% measured);
- against the decode without a draft priced the same way.

Each draft runs at the width priced faster: `PlannerPolicy::draft_tokens` (3) or `draft_tokens_wide` (5,
measured on the card), or a `--draft` typed by hand, or the width its load was measured at. An untimed
draft priced inside the margin over none is not timed at all. A measured rate overrides the price. **No
record, no price:** the union is set by how consecutive tokens' routing overlaps, which only a record
says, and a bound from the model alone (positions routed independently) put a verify of 4 at nearly 4
tokens' bytes and priced out drafts measured to pay. There the coarse bound decides (`verify_reads_held`)
and the loads time it. The trial rides the loads the person makes anyway, one side a load, so going
without a price costs no model load of its own.

**A side that streams nothing records its routing.** Only the streamer observes the routing by itself, so
a model served from a device expert cache, or held whole, never got a record: Flash-Next on the 16 GB
laptop ran from the device cache on every load, and its drafts were never priced. Where the front-end
keeps records and the model has none of its own, such a load records unstreamed
(`choose_record_unstreamed`, `record-unstreamed`): one barrier per MoE layer per token until the
record's 256 tokens are in, then nothing. The next plan prices on it. It records only on a load that
times nothing, so no measured rate carries those barriers: until then the loads that time a side decide
unpriced, and the record comes with the first load that times none.

Then, one draft a load:
- **A draft not timed:** the load arms it and times its decode: the head first (`--trial-spec 1`),
  then the draft model (`--trial-spec 2`, `spec = drafter` with the paired file, on the device that
  computes it fastest, [below](#where-a-draft-file-is-computed)).
- **The decode without a draft** is timed by that same load, never by one of its own: once the cache has
  settled, windows of the answer alternate drafting and skipping the draft, A B A B like the thread
  count's ([measured-planning.md](measured-planning.md)), and the decode without one is kept at the
  drafting side's rate times what those windows measured between them, its prompt rate at the prompts
  less the draft's walk of them (`RunSummary::prefill_draft_seconds`). A skipped step is one token, the
  draft context still catching up, so nothing reopens. A load of its own without a draft served every
  answer on the slower side: on a rented 32 GB card holding Qwen4-35B whole the head decoded 341 and
  279 tok/s, and the load after, timing no draft, 204 on both prompts (#887). Where every draft is timed
  and the decode without one is not (a record from before, or answers that ended before the windows),
  the fastest draft is timed again.
- **All timed:** the fastest draft stays only where it serves a request faster than none by
  `PlannerPolicy::min_draft_win` (10%). A draft is not free when it does not win: its context holds
  memory beside the model.

**A request is its prompt too.** A draft computes every prompt again in a context of its own, narrower
than the target's, so a draft that decodes faster can serve a request slower. On a rented pair of 16 GB
cards holding Qwen3.6-35B whole the head took the decode from 83 to 107 tok/s and a 4612-token prompt
from 3208 to 1390 tok/s; on one 16 GB card with a device expert cache, from 1251 to about 1250 (the
cache's own wide pass set it). Every load records the prompt rate of the draft side it ran
(`spec_prompt_tps`, `drafter_prompt_tps`, `no_spec_prompt_tps`, over the prompts as wide as a device
computes one), and once the fastest draft and the decode without one both have one, a request of this
machine's mix decides (`request_mix`: its prompt tokens per decoded token, the default 4096 against 300
until the machine's own requests replace it), weighed by the same rule as every decision fixed at load
(`request_costs`, `challenger_wins` in `bmoe/serving_side.h`). The prompts are weighed only where the
two rates were measured on prompts alike in length, within a doubling of each other
(`prompt_lengths_alike`; each rate keeps its length as `*_prompt_at`), and within a doubling of the
prompt a request brings (`prompt_rate_answers`, against `request_mix`'s prompt), since a prompt's rate
grows with its length; otherwise, and where one side's prompt is not timed, the decode decides, and no
load is opened only to time a prompt. On a rented 32 GB card holding Qwen4-35B whole both prompts were
timed on 44-token prompts while the default mix priced a request at 2857 prompt tokens, and the head,
306 tok/s against 168, was turned off as a request 0.96x as long with it (#887). A drafting load's decode rate counts the draft's own passes
(`RunSummary::mtp_draft_s_per_token`), which the decode's wall clock leaves out: read without them, the
head on that pair of cards was kept at 153 tok/s instead of 107.

A load whose draft fails to open counts against that draft (`spec_unviable`, `drafter_unviable`), and
the server reopens without it; twice, and that draft is out for that model on that machine. The rates
are kept as `MeasuredKnobs::spec_tps` (the head), `drafter_tps` and `no_spec_tps`, one set per model and
machine, whichever side served them. Only one decision is timed per load: a load that times the shared-memory device, the device
cache or the graph width, or checks the device's answers, leaves the draft for a later load. On the
device-cache side the first load that drafts is the second at the soonest: the first times the cache
and checks its answers. The stream kept behind a device cache as its fallback never drafts.

**The draft's bytes on a card.** A draft opens as a context of its own after the target, so none of it
is in the fitter's placement. On a rented 24 GB card, a 15.2-15.6 GB device expert cache left no room
for a draft of 3, and the session ran out of device memory reserving it (about 800 MiB of the target's
layer input for the drafter, and 500 MiB more compute). Where the device's memory is its own, the draft
is charged against the device expert cache (`draft_device_bytes`):
- **weights:** the head's block inside the file (`ModelProfile::mtp_block_bytes`, which the probe sums
  over the block's tensors), or the draft model's file. A draft file the run names is placed by its own
  rule ([where a draft file is computed](#where-a-draft-file-is-computed)), which charges it there;
- **context:** what the front-end that opens the draft states (`ModelProfile::draft_context_bytes`), or
  else derived from the placement and the headers: a share of the target's KV on the devices per draft
  block (one for the head, the draft model's `block_count`), the draft's own compute at its width
  (`1 + draft`, at least the width a draft context is reserved at) from the fitter's measured slope per
  token, and for a draft model the buffer the target keeps of the input of the layers it reads,
  on its output device: F32, `target_layers × n_embd × n_batch` (llama.cpp's `layer_inp_dev`), where
  the session's batch is its context. That buffer is the ~800 MiB the 24 GB card ran out on. An MTP
  head reads the target's hidden states the same way: llama.cpp keeps their rows on the target's output
  device, F32, `n_embd × (n_batch + 1)` (`h_nextn_dev_alloc`), wherever the head is computed. On a rented
  16 GB card Qwen3.6-35B at a 16k context armed its head beside a 9842 MiB cache that left none of those
  128 MiB. llama.cpp fell back to host rows, and the next allocation on the card aborted the decode
  inside the CUDA backend. Both the fallback and the abort are upstream's, so the plan leaves the room.
  The draft's own compute is at least two rows of logits per position (`n_vocab`): the target's slope
  per token priced the head's at ~8 MiB at 32 positions, where llama.cpp reserved 36-62. Where a load
  measured the draft's context on the device (`MeasuredKnobs::head_context_mb`, `drafter_context_mb`,
  read as the device's free memory before and after it opened), that replaces its KV and compute.

**What the device keeps after a context.** The backend's allocation pool grows with the decodes a
context runs and keeps what it took after the context is freed. On a rented 16 GB card the session's
first context (the device answer check's) left ~300 MiB missing, and a cache sized from the fitter's free
memory then left a draft's 17 MiB of KV short. The session reads the device's free memory before its
first context and again once that context is freed, and keeps the difference
(`MeasuredKnobs::device_pool_residue_mb`, the most any load found). The plan leaves that much free beside
the cache (`device-cache-headroom-mb`), and on top of it what a pass takes while it is computed.
On the load that measures it first, the cache it opens leaves the part of it the plan did not.

**What a pass takes while it is computed.** A backend allocates memory of its own in the middle of a
graph: the input converted to the weights' format, the rows sorted by expert. It grows to the widest
pass run, no context accounts for it, and llama.cpp has no failure to return there, so a device without
the room ends the process. How much is a property of the backend, the model's shapes and formats and the
width, so it is measured: the device probe multiplies the matrices of one of the model's own layers at the
widest pass a plan gives a device and at half of it, and reads the device's free memory each time with its
own buffers freed (`ComputeDevice::pass_work_bytes`, `pass_work_half_bytes`). The plan takes it at the
graph's width, for each card that holds layers. Only a device with memory of its own is charged; elsewhere
the host's ledger holds it. On a rented 12 GB card with a 35B-A3B model at Q4 the probe read 190 MiB at
8192 tokens and 118 at 4096. A cache that left only the 60 MiB kept after a context, with the model's MTP
head beside it, ended the process on the first 11.8k-token prompt.
The compute
  is the slope times the width, without the target's intercept: that intercept belongs to the target's
  graph of every layer. On that card the target reserved 3035 MiB at 8192 positions and its DFlash
  drafter 32 MiB at 32.

Where a draft file is computed decides what of it is on the card. On the host, its weights and its KV
stay on the host, and the card still holds the draft context's compute buffer and the target's layer
input: the scheduler offloads the draft's ops, and the draft reads that input from the device whatever
its home. A rented 16 GB card with a DFlash drafter on the host had 24 MiB of the draft's KV on the CPU
and its 31 MiB compute buffer and the 800 MiB layer input on the card. So the cache is charged that much
before it is sized, and the weights and the KV only where the draft goes on the device. That card's
plan charged the cache for all of it and put the drafter on the host: the cache shrank from 6830 to 5226
MiB, and drafting there cost 16-24 ms a token.

A draft typed by hand is charged before the cache is sized. One the plan arms takes its bytes from the
cache, and is not armed where what is left would not hold a verify. The side timed without a draft keeps
the whole cache, so the two rates compare what each side really serves. Where the device's memory is the
host's, the host's ledger holds the draft, as before. On a card without a device expert cache the
fitter's placement does not charge a draft the plan arms yet: where it does not fit, the load fails to
open and counts. A draft model the plan places on such a card is charged whole, below.

### Where a draft file is computed

A draft model runs once every verify step beside the target, so the processor that computes it is in
every step. On a rented 32 GB card serving Qwen3.8-Flash-Next from the fitter's placement, the plan put
a draft model on the devices only beside a device expert cache, so there it drafted on the host. That
cost 10-15 ms against a 5.9 ms target step, and drafting took the decode from 85.7 to 56.2 tok/s on
code and from 98.7 to 41.9 on prose. So a draft file the run names, an MTP head file or a draft model
(`place_draft_file`, `plan.draft-home`), goes on the device that computes dense weights fastest,
whatever side serves. "Fastest" is that device's measured rate against the host's from the same
experiment (`dense_rates`), never a backend's name. It stays on the host only where no device has room.

A device's room is what it has free beyond the plan's own allocations. A device with that room takes
the draft, the fastest such device first, unpriced: the host is the fallback where no device holds it.
Where the room must be taken from the plan, it is taken by the price: the draft's pass on the host
against on the device, once a verify step each, less what the bytes it takes would have served.

**The draft's pass** (`draft_pass_seconds`) is what a load that drafted with the draft model measured on
that home, at that width (`MeasuredKnobs::drafter_pass_device_s` / `drafter_pass_host_s`, each with the
draft it was measured at). Any load that drafts with a draft model keeps its pass per verify step on the
home it ran on, since the pass is the draft's own whatever side the load times; a load that did not draft
keeps nothing. Until a home is measured, its pass is priced as the slower of reading the weights once, at
the rate that processor applies weights one token wide, and computing them once per position of the
block it drafts (`1 + draft`), at the rate it applies them many tokens wide (`wide_matmul_gibs`,
`host_wide_matmul_gibs`). The weights alone are no price for the host. On a rented 16 GB card the plan
priced a 345 MiB DFlash drafter's host pass at 1.47 ms more than the device's, against the 4.86 ms a
verify would lose at the cache that is left. So it kept the drafter on the host, where drafting took
16-24 ms a token; on a 24 GB card's device the same drafter took 1-2 ms. A host pass with neither a
measurement nor a wide rate to be priced by is not weighed at all: the drafter goes on the fastest
device that holds it, beside the plan or in room the cache or the layers give. The host is then a
measured choice only, made once a load has timed it there.
- **Beside a device expert cache.** The cache gives the weights and the draft's KV; on several cards it gives them by that
  card's share of it, since llama.cpp splits the cache by layers. With a routing record, the verify of
  `1 + draft` positions is replayed at the cache with and without those bytes. Where it costs more than
  the faster pass saves, the draft drafts on the host and the cache stays whole. Without a record there
  is no price, and the draft goes on the device wherever the cache keeps one token cycle beside it.
- **Beside the fitter's layers, or a model held whole there.** First, the room the plan leaves free on
  the device (`Placement::device_spare`). Short of it, whole layers' experts on that device move to the
  host, lowest first, never a layer's dense part, which the target reads its hidden states through. The
  price: a verify then reads that share of its experts at the host's rate, and from flash where the host
  would hold more than it may. Without a record, a verify's reads are bounded by its positions' tokens.
  The charge is the draft's weights, its blocks' KV and the target's rows it reads (`target_rows_bytes`:
  the target allocates them after both contexts, so no measurement holds them) where the fitter measured
  the draft beside the model, and all of it from the file and its header (`draft_device_bytes`: those and
  the compute at its width) where the fitter never saw it or could not measure it. The fitter does not
  say when it could not: it catches its own failure to measure the extra model and fits the main one
  alone. On a 32 GB card it gave 28.9 GB to the model's layers, and a DFlash drafter, whose context needs
  the target's and could not be measured then, ran out of memory on the card. So the
  placement probe measures a draft file first, the way the fitter does since the 0.60 base (no_alloc,
  beside the target's context), and a measurement that fails
  leaves the draft out of the fit (`Placement::fitted_with_draft` false, said in the placement's
  outcome).
- **Several devices.** The one with the cheapest pass and room is taken, and `draft-device` names it.
  Otherwise llama.cpp would spread the draft over every card by free memory.

A caller who placed it keeps theirs: `drafter-on-devices` or `mtp-head-on-devices`, either way, and
`draft-device`. Where every device reads the host's memory, the question does not arise: there is one
pool, and the host's ledger holds the draft wherever it is computed. A draft model the draft decision
arms (`plan.spec`) is placed by the same rule. Beside a card's device expert cache both homes are
priced there. Elsewhere the plan is made again with the draft model armed, and where that plan put it
on a device, that plan serves.

**A model the plan streams is offered to the device too, where the device can hold it whole.**
llama.cpp would hold such a model on the device, and where that fits it can be the faster run by
far, so the stream has to earn its place against it. After the plan that streams is made
(`plan_from`), the model is planned once more as held whole, and a device that passes every test
above may take it where the whole model and its compute buffer stay inside what the streaming plan
itself may hold of this pool (its ledger's ceiling, the margin already off it): then holding it whole
asks no more of the machine than the plan it replaces. The load decides as above, with one
difference: the configuration carries the streaming plan as its other part (`RunConfig::fallback`),
and where the device does not keep the model (its answers differ, the cores are faster by the
margin, or it cannot be opened) the session reopens as that plan, not as the model held whole on the
cores. The cores' rate the device is timed against is the model held whole on them, the most a
stream on the same cores can reach, so a device the cores do not beat is one the stream does not
beat. The plan says both parts (`held-whole`). A machine where the whole model is past that ceiling
(a model larger than what the process may hold) streams as before, with nothing asked of the load,
and the plan says why in a `held-whole off` line: the memory it read, the ceiling of the streaming
plan, the reason the whole-model pass gave, and the rates earlier loads here measured on each side.
The two sides can be several times apart, so a load that streams where others held the model whole
names the input that moved.

What the move takes from this pool is the model and its compute buffer, less what lands in the
device's own memory (`device_private_share`): the private part described above, as much of it as is
free, and only what the device keeps in buffers of its own. That is its compute buffer, and the
weights where the backend copies them; weights the device reads in place stay the file's pages in
the host's memory and take nothing there. The same deduction applies to the room `shared-device`
weighs a model the host already holds, and to the margin left beside it. With no private memory the
deduction is 0 and every test is the one above. On a machine whose firmware gave the GPU 96 GB of
128, the system counts about 32 and the move is no longer weighed against those 32 alone, which is
why a model a large-carve-out APU runs well under llama.cpp's Vulkan backend streamed from the drive
on its cores before.

What the move takes from this pool is the model and its compute buffer, less what lands in the
device's own memory (`device_private_share`): the private part described above, as much of it as is
free, and only what the device keeps in buffers of its own. That is its compute buffer, and the
weights where the backend copies them; weights the device reads in place stay the file's pages in
the host's memory and take nothing there. The same deduction applies to the room `shared-device`
weighs a model the host already holds, and to the margin left beside it. With no private memory the
deduction is 0 and every test is the one above. On a machine whose firmware gave the GPU 96 GB of
128, the system counts about 32 and the move is no longer weighed against those 32 alone, which is
why a model a large-carve-out APU runs well under llama.cpp's Vulkan backend streamed from the drive
on its cores before.

**Every move of a whole model onto such a device has the cores behind it.** Sharing the host's
memory does not mean the device may allocate all of it: a driver can keep a ceiling of its own
(an integrated GPU allowed 7.8 GiB of a 16 GB laptop's memory refused a 9.3 GiB model the plan held
whole, and the load ended there). Where the backend states that ceiling, the plan reads it first: a
device whose backend says it can take less than the model whole, its context and compute buffer, past
the fitter's margin, is not a candidate (`device_bound`). A ceiling the backend does not state is met
only by a load. So a plan that moves a model onto the device, compared or already
confirmed, carries the same configuration on the cores as its other part (`back_with_cores`, one
definition shared with the session: `held_on_cores`), unless it carries the streaming plan already.
Where the device cannot open the model the session opens that part in the same load and keeps the
failure with what the device reported free at that moment (`MeasuredKnobs::shared_device_unviable`,
`shared_device_unviable_free_mib`). The plans after it keep the cores until the device reports more
free than that by `min_backend_win`; then it is named again, the cores still behind it. A failure
costs that load the attempt (about 12 s on that laptop) and no later load pays it again for the same
room.

The probes are not asked, because a probe of one layer does not predict the whole model's decode.
On a laptop with integrated graphics they read the cores 74% ahead (143 GiB/s against 82) of a GPU
that decoded a 21 GB model at 40 tok/s, more than twice the cores' rate. On a 16 GB unified-memory
laptop the one-token probe read the cores 60% ahead of the GPU (109 GiB/s against 67), while a
64-expert cut of Qwen3.6-35B-A3B held in memory decoded 54 tok/s on the GPU against 40 on the
cores, and Granite-3.1-3B-A800M 165-170 against 121-124 (#380). An AMD laptop APU through Vulkan
decoded a 1.7B model 28% faster on its iGPU than on its cores and prefilled it 1.7-3x faster (#602);
published runs of other machines go from an older Intel iGPU through OpenCL 37% slower than its
cores to Max-class unified memory several times faster, where the cores cannot reach the bus the
GPU does. Timing both sides as loads of their own caught those and cost every first load the model's
reopening; priced, a machine whose probe reads the cores ahead on the decode keeps them unless its
prompts decide it, and a device served once is measured from then on.

A device is a candidate only where each of these is a fact: it computed the host's results in the
probes, one token wide and as wide as a prompt (`identity_ok`, `wide_identity_ok`: the prompt runs
there too, and on a phone a GPU matched the host one token wide and wrote garbage on a prompt), its
answers for this model have not differed from the cores' on this machine (below), it runs the model's
expert matmul in the file's own
format, it takes the mapped weights without a repack (the invariant above), and the compute buffer
the fitter projected for it fits beside the model in the same pool. Where the system takes pages back
cheaply, the room left must also clear `fits_air_ratio`, measured against what the move is weighed
against: for a model whose experts could stream, the whole model, as the `fits` exit asks, since
holding it whole is the choice that bar guards; for a model with nothing to stream, what the move adds
to the pool, its compute buffer and, where the backend copies the weights into buffers of its own, the
weights too, since the cores hold the model whole on every plan. Measured on a 16 GB laptop with 5.7
GB usable: a 2B dense model holding 2670 MiB was kept on the cores because the 1638 MiB left beside
it and the GPU's 1364 MiB buffer fell short of the 2670 the model holds, which the cores held all the
same; against what the move adds it is a candidate, and a 4B model with 406 MiB left beside a 524 MiB
buffer is still refused, now with the figures. A device that fails any of them is never served, and
the plan names which one failed, whatever the regime. Where the
backend can wrap the file's mapping (`host_ptr_verified`, Metal does) the weights stay the mapping
and the device reads them in place; where it cannot (Vulkan and OpenCL advertise no such buffer),
llama.cpp copies them into the device's own buffers, which are this same memory, and leaves the
mapping's pages for the system to reclaim. Either way the model occupies the pool once, and the
plan says which. A load that cannot open the model on the device opens it on the cores instead and
the failure is counted against the device, as for every other decision fixed at load.

The probes are a filter, not the guarantee: each computes a part of a model in isolation (a
synthetic matmul; one layer's matrices where the model has experts; nothing of the model at all where
it has none), and none of them is the model's output. So the load that moves a model onto the device
compares the two before it serves (`KnobTrialConfig::answer_device`, `--trial-device-answer`,
`core/src/engine/device_answer.h`): one fixed text through the model's own tokenizer, decoded on the
placement as opened and on a reference on the cores, and the next-token rows of both side by side.
The reference is the configuration the load would reopen with where the device does not keep the
model (`RunConfig::fallback`, else the same configuration on the cores), opened the way it serves and
freed before the session serves: a model it holds is a second, temporary model loaded mapped with no
layer on any device; a model it streams is opened as the stream, with no expert cache of its own and
its dense weights left mapped, so it takes none of the memory the placement holds. Through the mapping,
a model larger than the memory had its experts faulted in a page at a time: on a 16 GB laptop the
reference of Qwen3.6-35B-A3B Q4_K_M took 31.7 s that way and 12.4 s as the stream, with the same
verdict, since the stream computes the same bytes. Either way the reference has a context no wider
than the sequence. The sequence goes through at every
graph width from one token to eight and then once 64 wide, since a backend picks its kernels by
width; the criterion is the prefill device's confirmation's
([measured-planning.md](measured-planning.md#a-prefill-device-that-did-not-hold-up-for-a-model)): the
device picks the cores' next token in at least nine rows in ten, with the logit NMSE and the KL
divergence logged beside it. What comes of it is kept per model, machine and engine
(`MeasuredKnobs::device_answers`, `device_answer=<device>:<confirmed|differs>`):

- **confirmed**: the model stays on the device, and no later load compares again.
- **differs**: the session frees the device's model and reopens on the cores inside the same load,
  with a warning that carries the figures, and serves from there; a plan made on the record keeps this
  model on the cores (`shared-device = cpu`, measured) and asks for nothing.
- **could not be compared** (the reference would not open, a decode failed): nothing is recorded and
  the load serves from the cores all the same, since a device whose answers were never compared is
  what the check exists to keep from serving. The next load asks again.

It costs one short decode on each side and a second open of the file's mapping, at the first load
that moves the model, once per model, machine and engine: measured on a 16 GB Apple-silicon laptop,
0.16 s for a 256M model, 0.9 s for a 1.7B one and 2.1 s for a 4B one. A placement a person pinned is
not compared, and a device with memory of its own is the fitter's, with its own gates.

What it does not see: a device whose error depends on the input. One text is one sample of what a
model is asked, and the comparison answers for that sample. Measured on the same laptop, SmolVLM-256M
Q8_0 with every layer on the GPU agrees with the cores on the check's text (the top token in 36 rows
of 39, logit NMSE 8.5e-4) and on its own chat template (the same 40 tokens as the cores), and on a
raw prompt that opens with one particular word it does not (the top token in 59% of the rows, NMSE
1e-1), where the cores' own output is not sensible text either. The check passes that model.

Out of its scope: a model that streams. Its experts live in memory the streamer reserved, which no
device is handed (`note_expert_compute`), so there the device keeps the prompt alone (the prefill
plan above) and the decode stays on the cores. A device with memory of its own goes through the
fitter as before.

### A device named by hand

"Writing the answer" (`--devices NAME`) is a wish the plan follows where it can, not only a
permission. On a device that reads the host's memory, the two rules above then weigh the named devices
alone and skip the price: the model goes there if the device can hold it whole, or compute a streamed
model from a cache, even where the cores are faster. What guards the result stays: a device whose
answers differed, that failed its check, or whose loads failed here gets nothing, and the load still
compares its answers and reopens on the cores where they differ. A device with memory of its own keeps
the layers the capacity fitter gives it.

Layers on a device and another device for the prompt exclude each other (`--prefill-device` loads as
the model's only device). The same device named for both is one placement, which reads the prompt too;
a different one for the prompt keeps its place, and the cores write the answer.

Where a named device gets no layer, the `devices` line of the plan is marked `unmet` and carries the
first fact that kept it out, recorded by the rule that refused it, with what runs instead. Every form
shows that sentence on the setting.

## Architecture

The logical flow, as implemented. Diamonds are decisions.

```
 INPUT
   model.gguf              machine                  caller
   (never loaded)          (as it is right now)     (flags typed by hand = PINS)
        |                      |                         |
        v                      v                         |
 +--------------+   +--------------------+               |
 | MODEL PROBE  |   | MACHINE PROBE      |               |
 | experts/layer|   | available memory   |               |
 | slice, token |   | overflow: compress |               |
 | cycle, dense,|   |  / swap / kill     |               |
 | MTP, tied    |   | reclaim-exempt     |               |
 | head         |   | core classes       |               |
 |              |   | host bandwidth     |               |
 |              |   | devices: host buf? |               |
 |              |   |  runs our layout?  |               |
 +------+-------+   +---------+----------+               |
        |                     |                          |
        |           +---------v----------+               |
        |           | HEADROOM PROBE     |               |
        |           | free: compressor   |               |
        |           |  ratio x reclaimable                |
        |           | --probe-mem: hold  |               |
        |           |  until pages go    |               |
        |           +---------+----------+               |
        |                     |                          |
        |           +---------v----------+               |
        |           | BANDWIDTH PROBE    |               |
        |           | one GEMV, every     |               |
        |           |  backend: host vs   |               |
        |           |  device, same units |               |
        |           +---------+----------+               |
        |                     |                          |
        |           +---------v----------+               |
        |           | STORAGE PROBE ~0.6s|               |
        |           | rate(size, lanes)  |               |
        |           | O_DIRECT ok?       |               |
        |           | mapping serialises?|  <- Yes or Unknown, never No
        |           +---------+----------+               |
        v                     v                          v
 ==================================================================
 | STAGE 1 . llama.cpp CAPACITY FITTER        (VRAM -> RAM)       |
 | per layer: attention -> up -> gate -> sparse experts last      |
 | on every backend ggml sees                                     |
 | in:  context pinned by us (never 0 -> "model max")             |
 | out: n_gpu_layers . split . overrides . KV+compute reservation |
 ================================+=================================
                                | Placement:
                                |  which layers keep experts on the HOST
                                |  what stays resident on the host
                                v
        <> everything on devices?  -- yes --> done: nothing to stream
        | no
        v
        <> host residual FITS in RAM? -- yes --> experts resident,
        | no                                      no streaming
        v                                         (= -ot exps=CPU)
 ==================================================================
 | STAGE 2 . PURE PLANNER                     (RAM -> flash)      |
 | 0 llama.cpp symbols . 0 platform names                         |
 |                                                                |
 |  DENSE policy  <-- overflow + reclaim-exempt store + ledger    |
 |      compress & dma-buf         -> pinned                      |
 |      otherwise                  -> anon                        |
 |      (kill -> a wider margin, not a mapping)                   |
 |                                                                |
 |  CACHE budget = usable - host dense - fitter reservations      |
 |      cap: only the expert share left on the host               |
 |      <> >= token cycle?  no -> cache OFF, stream uncached      |
 |                            (no read rate measured -> DECLINE)   |
 |                            (caller pin -> proceed + warning)    |
 |                                                                |
 |  I/O   <-- curve: smallest lane count within 5% of peak        |
 |        <-- O_DIRECT verified on the path                       |
 |        <-- mapping release: only if measured Yes AND the shape |
 |            is safe (head not tied, MTP not in use)             |
 |                                                                |
 |  LOSSY = off. Always. Unless the caller armed it.              |
 ================================+=================================
                                | Plan = RunConfig + rationale
                                | every line: [measured|derived|policy|operator|unprobed]
                                v
 +----------------------------------------------------------------+
 | SESSION                                                        |
 | loads with the fitter's n_gpu_layers + overrides               |
 | dense -> anon | dma-buf | mmap                                 |
 | host experts -> streamer: cache (decayed-frequency eviction),  |
 |   lanes, mul_mat_id overlap                                    |
 | device tier -> llama.cpp's device expert cache on a card, its  |
 |   misses uploaded from the mapping or a pinned host copy       |
 | prefill device -> a shared-memory GPU or NPU computes prompts  |
 |   over the streamed experts, through slots lent by the cache   |
 +--------------------------------+-------------------------------+
                                  v
 +----------------------------------------------------------------+
 | llama.cpp + ggml (upstream + the fork commits of docs/seam.md)  |
 | CPU . CUDA . Metal . Vulkan . ROCm . SYCL . OpenCL             |
 +----------------------------------------------------------------+

 OUTPUT: tok/s + the printed plan (--plan-explain) + the plan in the CSV header
```

Three things to read off it. One knowledge boundary: above the probes there is no platform name;
below them, public API plus `common/fit.h` in one file. Two stages in sequence, not merged: the
fitter answers *how much fits where* (exact, computed), the planner answers *how to read what does
not fit* (measured, or declared unknown). Four early exits, and every one of them is a plan: a
dense model, everything on devices, a host residual that fits, a budget under the token cycle on
a drive whose read rate was never measured. None is an error; each says why.

## Levers llama.cpp already has that this planner does not use yet

Each row is a gap here paired with the public facility that closes it. None needs a fork.

| gap | facility | what it would allow |
|---|---|---|
| ~~hot experts of host-resident layers kept and computed in device memory~~ — **in**, as the device tier (`choose_device_tier`) | `llama_context_params.moe_cache_size` (experimental upstream) | a device-memory tier above the RAM cache, as RAM is above flash ([measured-planning.md](measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)) |
| part of a device cache's misses computed on the host rather than uploaded — **a person's setting** (`--device-cache-cpu-share`); the plan uploads every miss and names the flag | `llama_context_params.moe_cache_cpu_share` (experimental upstream) | a knob only, resident experts only: why the plan leaves it to the person is in [Who computes the device cache's misses](#who-computes-the-device-caches-misses) |
| streamed experts computed on a device rather than on the CPU cores | **not** a buffer-type override — that route is closed, see below. The open one is `ggml_backend_dev_buffer_from_host_ptr` | on a backend that can wrap memory the caller already owns, the streamer's reservations could be handed over and the device could execute out of them. Who implements it is **not** what `caps.buffer_from_host_ptr` says — see "A capability that lies by omission" below |
| ~~prefill on the device over streamed experts~~ — **in**: `--prefill-device`, armed by the plan where it wins and fits ([The prefill plan](#the-prefill-plan), [npu-prefill.md](npu-prefill.md)) | `cparams.op_offload`, `offload_kqv`, the scheduler's batch threshold (`ggml_backend_dev_offload_op`) | per-op copy of host weights to the device above a batch size: the "batch amortises bytes over link bandwidth" rule |
| ~~no thread rule~~ — **in**, from core classes rather than a core count | `n_threads_batch` distinct from `n_threads`, `llama_numa_init` | still open: different counts for decode and prefill, and NUMA on workstations |
| KV and flash attention undecided — the KV is now a budget line (`kv-budget`), and `type_k` / `type_v` are **in** as `--cache-type-k` / `--cache-type-v`, `q8_0` by default (lossy, so never planned); the fitter projects the KV at the type the run allocates | `flash_attn_type` (auto), `type_k` / `type_v`, `kv_unified`, `swa_full` | still open: the plan choosing the context length and a cache type behind a measured quality bound |
| device selection | `mparams.devices[]`, `split_mode`, `main_gpu` | tell the fitter which devices to use, e.g. exclude one that demands a repack |
| ~~a unified-memory device looks discrete~~ — **accounted for** | native memory-topology facts, or the allocation-delta probe where no direct fact is available | a shared pool is not added to host capacity; the separate bandwidth measurement decides whether moving compute is worthwhile |
| ~~the budget under a compressing reclaim~~ — **in** (`--probe-mem`, and a free estimate always) | nothing in llama.cpp: a kernel fact | the headroom probe stays ours, and is the one measurement no other engine takes |

### DGX Spark, as a worked case

128 GB of unified LPDDR5x at roughly 273 GB/s, twenty ARM cores, a Blackwell GPU, models
streamed from NVMe: exactly the `experts-stream` regime, and the machine upstream's own expert
streaming PR benchmarked on. This planner used to misread it twice over: ggml reports the GB10 as a GPU
with memory of its own, because the CUDA backend's `integrated` flag is disabled, and the profile
called a weight rebindable only where the memory was the host's — so every expert matmul went to the
ARM cores with the GPU idle. The reading is fixed: rebindability is asked of the device, and the
`integrated` flag is not needed for anything any more, because what it would have hinted at is now
measured directly — the same GEMV on every backend, and the rule compares the rates.

**But the route everyone reaches for first is closed, and the evidence is in the pinned submodule
rather than inferred.** Binding the expert overrides to a device's *host buffer type*:

- `src/llama-model-loader.cpp` carries the comment *"avoid using a host buffer when using mmap"* and
  substitutes the CPU's buffer type for any device host buffer whenever the model is mapped. This
  engine always maps it — load-bearing, not a setting — so such an override is undone at load and
  nothing downstream ever sees it.
- `ggml/src/ggml-cuda/ggml-cuda.cu`'s `supports_buft` accepts the CUDA host buffer **only on an
  `integrated` device**. On a discrete one no device claims the buffer and the op lands on the CPU.
  With `integrated` disabled upstream, a unified-memory GB10 answers as discrete: the machine where
  this would pay is the machine that refuses it.

And a third reason that is ours alone: the streamer rebinds `data` onto memory it reserved itself,
so the bytes a device would read were never allocated by it or registered with it.

**The route that is actually open** is `ggml_backend_dev_buffer_from_host_ptr`, which wraps memory
the caller already owns in a buffer of the device's own; CPU, BLAS and **Metal** advertise it, and
llama.cpp uses it itself to hand Metal the mapped model region. Who else implements it is a longer
story — see the next section. For us it would mean the streamer's per-layer
reservations being wrapped that way, which trades against the lazy commit they exist for: a
wrapped or page-locked range needs its pages present, and a full-size reservation with pages
committed on a miss and released on eviction is exactly what lets a 150 GB model have valid
addresses everywhere while holding two. CUDA's nearest equivalent, `cudaHostRegister` via
`ggml_backend_cuda_register_host_buffer`, is behind an environment variable upstream and accelerates
transfers rather than moving where an op runs.

So the axis, stated honestly: **on Apple-style unified memory a path exists and is unbuilt; on
discrete CUDA there is no path through today's public API; on a unified CUDA device the path exists
in principle and upstream reports the device in a way that refuses it.** The planner says as much,
names the device that would qualify, and arms nothing.

## A capability that lies by omission

`caps.buffer_from_host_ptr` is the field this planner used to read as the answer to "can this device
wrap memory we own". It is not that answer, and reading it as one produced a wrong fact about the
backends that matter most here.

In the pinned submodule, **Vulkan and SYCL each report the capability `false` while wiring a
complete implementation into their device interface, and OpenCL wires one that declines.** Vulkan's
is not a stub: it imports host memory
through `VK_EXT_external_memory_host`, refusing only when the extension is absent or when the pointer
and size are not multiples of the device's `minImportedHostPointerAlignment`. That is precisely why
the capability is false — it is a blanket promise, and a backend whose support is conditional per
device and per call has nothing blanket to promise, so it promises nothing. CUDA, by contrast, leaves
the interface pointer `NULL`: there the false is a genuine absence.

Two consequences, and the second is why this is not simply fixed.

**A false is not evidence of absence**, so the probe no longer records one. `true` maps to `Yes` and
everything else to `Unknown`, which is the same asymmetry the mapping-serialisation probe already
carries and for the same reason: an instrument that returns a negative on a case known to be positive
has fidelity in one direction only. The plan prints the unknown and says the advertisement decided
nothing.

**And it cannot be settled by trying.** `ggml_backend_dev_buffer_from_host_ptr` calls straight
through to the interface pointer, unlike its neighbour `ggml_backend_dev_host_buffer_type`, which
null-checks and returns nothing. So an attempt on a device that truly lacks it dereferences null
rather than declining, and there is no way from outside to tell the two cases apart first. The
instrument that would close this is a three-line null guard upstream, matching the function directly
above it — a contribution, not a fork, and the one thing that would turn this `Unknown` into a
measurement.

This matters beyond tidiness: Vulkan and OpenCL are the GPU APIs on the phones this project targets.
The route we described as open only on Apple may be open on an Adreno or a Mali too, and the old
reading of this field would have reported it closed without ever asking.

The measurement to beat is public: on the same GB10, llama.cpp's own expert-streaming PR reports
0.87 tok/s of decode with the experts on the CPU against 2.20 with them on the GPU, and 1.06
against 5.69 in prefill. The counter-argument — that shared memory means both are bound by the same
DRAM, so the move buys nothing — has no measurement behind it anywhere, and the Apple evidence runs
the other way: token generation there peaks at about six CPU threads and gets slower with more,
which is what saturating below the fabric's limit looks like.
