# Hardware simulation: planning for a machine nobody has at hand

`bmoe-planlab simulate` makes the plan `--auto` would make on a machine that is not in front of
you: two 16 GB cards, an 8 GB laptop part with 32 GB of RAM, a card nobody on the project owns. It
is the step after [plan records](plan-records.md): a record replays a machine that was measured; a
simulation composes one out of measured parts and asks the real capacity fitter to place a real
model on it.

It is a developer's instrument, built with `-DBMOE_BUILD_TOOLS=ON` into `bmoe-planlab` and into
nothing a release carries.

## What is real and what is not

| Part | Where it comes from | How far to trust it |
| --- | --- | --- |
| The rules (`core/src/plan`) | the build at hand | exactly the plan `--auto` would make on those facts; `simulate` plans as bmoe-server does, through the loads to the plan they settle on ([planned as the server](#planned-as-the-server)) |
| The placement (layers per card, experts left on the host, KV, compute buffers) | llama.cpp's own capacity fitter, run on simulated cards that report the memory the spec gives them | see [the check against real fits](#the-check-against-real-fits) |
| The model's shapes | the real gguf's header: a *shell* of the file (its header at its own offsets, the rest a hole) | exact |
| The host: memory, cores, thread sweep, matmul rates, storage | its parts' specifications through the model of parts fitted on every measured machine ([any machine from its parts](#any-machine-from-its-parts)); or, composed, a record measured on a real machine | memory-bound quantizations: plateau within 0.91-1.11 of a host left out of the fit, its expert rate 0.66-1.25 (a Xeon given 8 cores of 16: 0.49); under 4 bits a weight, 0.39-1.92 (see below) |
| A card's rates: memory bandwidth, expert and dense matmul, uploads, a crossing | the same model of parts from its published bandwidth, FP32 and link; or a record of a real card | within 0.73-1.24 of a card left out of the fit whose class was measured (pinned uploads 0.52-1.12); a class never measured is off by its class (a Pascal card: 0.32-0.61) |
| The cache's hit rate | the model's own routing from a record of it or a `.routing` trace bmoe-cli kept (`routing=`), or hit rates real runs measured at given cache sizes (`hitcurve=`) | a replay of the model's routing is the planner's own source; measured points are a second best; with neither the plan credits the share of the experts the cache holds, which is far below what a cache of a skewed router serves |
| The decode speed | a sum of the measured rates over the parts a token goes through ([sim_speed.h](../tools/planlab/sim_speed.h)) | see [the speed estimate against measured runs](#the-speed-estimate-against-measured-runs) |

What it cannot tell: whether the driver crashes, whether the kernel kills the process, whether a side
of a decision across loads measures as the plan priced it, what a card's thermals do over a long
answer. Those are the machine's to answer. A simulation removes the trips to a machine that were only
made to learn what the planner would decide, and gives every other trip a prediction to be checked
against.

## Any machine from its parts

A machine is written as what it is made of, and nothing else:

```
parts=parts.txt
ram=32G                      # available=29G: what the engine may hold (default: ram less 3 GB)
cpu=ryzen7-7700              # or cpu=custom cores=16 ghz=4.8 membw=83.2 core=zen4 simd=avx512
storage=3.5                  # GB/s, the drive's sequential read
gpu=rtx4060 slot=pcie4x8     # one line per card, any number; or gpu=custom vram=8G bw=272 fp32=15.1 link=pcie4x8 class=ada
gpu=rtx3060 in_use=2G       # in_use: memory something else holds on that card (a display, another process)
```

[parts.txt](bench-data/hardware-sim/parts.txt) is data: published specifications under short names,
and one `rig` line per measured machine saying which parts it had. Every simulation fits the model of
parts on the rigs' records first (`bmoe-planlab parts parts.txt` prints the fit), so a record added
to the data set, with its rig line, moves every simulation with no code changed. The model:

| Rate | Model | Fit on the measured machines |
| --- | --- | --- |
| A card's expert and dense matmul | time a layer = its bytes / (efficiency x published bandwidth) + a latency, at the simulated model's own layer size, x the card class's factor where a card of that class was measured (`class=` in the catalog: a generation's kernels move the rate as much as its memory) | experts 0.60 of the bandwidth and 0.2 us; dense 0.83 and 48 us. Experts / dense by class: Ampere 1.08 / 1.03, Ada 1.22 / 0.97 (one machine), Blackwell 0.92 / 1.09, Pascal 0.36 / 0.51 (one machine) |
| A card's uploads | from the backend's host memory: efficiency x the link (the slower of the card's and the slot's); from the file's mapping: a share of that (the copy through the driver's staging buffer) | 0.74 of the link; 0.53 of that |
| A card's memory | the published size x what cards report of it | 0.970 |
| A crossing, a host hop | the measured median | 11 us a split |
| The host on 4 bits a weight or more | 0.80 x the memory's published bandwidth: every host measured on Q4 and Q8 sat at 0.73-0.88 of it | |
| The host under 4 bits a weight | threads x one thread's rate: the cores dequantize slower than the memory feeds them (2-bit plateaus at 0.24-0.46 of the memory) | one thread's rate per GHz for that core class and quantization where measured; where each was measured but not together, a core class factor times a quantization factor fitted over every host; else the median of the hosts measured under 4 bits with the same SIMD. The same product sets one thread on 4 bits or more, which bounds a host the engine is given few cores of |
| The host's experts, dense, wide matmul | ratios of the plateau | 0.78, 0.88 |
| Storage | a measured drive's curve by request size and lanes, scaled to the drive's sequential rate | |

How far it misses a machine it was not fitted on (each record against the model fitted without its
machine, `bmoe-planlab parts`):

| Left out | Host plateau | Host experts | Card experts | Card dense | Upload pinned / pageable | Card memory |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 GB card, 14-core Xeon (Q2_0) | 1.16 | 1.16 | 1.14 | 0.97 | 0.97 / 0.98 | 0.98 |
| 24 GB card, 8-core desktop (Q4_K) | 1.11 | 1.08 | 0.73 | 1.20 | 1.03 / 0.99 | 1.01 |
| 12 GB card, 28-core Xeon (IQ2) | 0.39 | 0.51 | 1.15 | 1.01 | 1.08 / 1.14 | 0.99 |
| 32 GB card, Zen 2 EPYC (Q2_0) | 1.72 | 1.47 | 0.90 | 1.10 | 1.00 / 1.02 | 1.01 |
| 32 GB card, Zen 5 EPYC (Q2_0) | 1.49 | 1.62 | 0.89 | 1.12 | 1.12 / 1.38 | 1.01 |
| Two 16 GB cards, 8-core Zen 5 desktop (IQ2, Q2_0) | 0.43-0.88 | 0.33-0.61 | 1.16-1.20 | 0.99-1.21 | 0.79-1.11 / 0.77-1.03 | 0.99 |
| 8 GB card, 6-core Alder Lake (Q4_K) | 0.93-0.97 | 0.66-0.71 | 1.10 | 1.22-1.24 | 0.53 / 0.79-0.81 | 0.99 |
| 8 GB card, 6-core Alder Lake (Q2_0) | 1.55-1.57 | 1.36-1.37 | 0.95-0.97 | 1.00-1.01 | 0.52-0.53 / 0.76-0.77 | 0.99 |
| 8 GB card (3050 class), 10-core Haswell Xeon (Q2_0 / Q4_K) | 0.57 / 1.05 | 0.70 / 1.07 | 0.98 / 1.10 | 0.87 / 1.06 | 1.05-1.06 / 1.11-1.25 | 0.98 |
| 12 GB card (3060 class), 6 cores of a 12-core Zen 2 workstation (Q2_0 / Q4_K) | 1.92 / 1.11 | 1.88 / 1.12 | 0.84 / 0.92 | 0.86 / 1.08 | 0.99-1.02 / 1.17-1.18 | 1.01 |
| 16 GB Pascal card (P100), 8 cores of a 16-core Skylake Xeon (Q2_0 / Q4_K) | 0.53 / 0.49 | 0.61 / 0.39 | 0.32 / 0.38 | 0.38 / 0.61 | 0.52 / 0.43-0.64 | 1.03 |
| 12 GB card (3060 class), Zen 2 workstation, 0.44.0 round (Q4_K) | 1.05 | 1.06 | 1.02 | 1.13 | 1.02 / 1.70 | 1.01 |
| 12 GB card (3060 class), 12-core Zen 1 Threadripper, 0.44.1 round (Q2_0 / Q4_K) | 0.85 / 0.78 | 1.00 / 0.72 | 0.91 / 0.97 | 0.87 / 1.10 | 1.08-1.10 / 0.88-0.99 | 1.00 |
| 8 GB card (3070 class), 20-core Broadwell Xeon, 0.44.0 round (Q2_0 / Q4_K) | 1.17 / 0.95 | 1.14 / 0.73 | 0.93 / 1.09 | 0.95 / 1.15 | 0.93 / 0.68-0.75 | 0.99 |
| 8 GB card (3070 class), 14-core Broadwell Xeon, 0.44.1 round (Q2_0 / Q4_K) | 1.60 / 2.39 | 2.02 / 1.82 | 0.91 / 1.06 | 0.90 / 1.11 | 0.95-0.97 / 0.68-0.74 | 0.99 |
| Two 16 GB cards (A4000 class) on PCIe 3 x4, Raptor Lake desktop, 0.44.0 and 0.44.1 rounds (Q2_0, IQ2) | 1.71-2.90 | 2.03-2.57 | 0.72-0.82 | 0.89-1.00 | 1.15-1.16 / 1.59-1.82 | 1.01 |
| Apple silicon laptop, Q4_0 / Q4_K / Q8_0 | 0.91-1.06 | 0.95-1.25 | | | | |
| Apple silicon laptop, Q2_K | 1.86-1.88 | 1.90 | | | | |
| Apple silicon laptop, Q2_0 | 1.26 | 1.48 | | | | |

The two 16 GB cards and the 8 GB Alder Lake box were added after blind predictions of them
([blind-0.43-rented.md](bench-data/hardware-sim/blind-0.43-rented.md)); their records moved the
model. An upload from the file's mapping is a share of the same link's pinned upload (it was also
capped at the host's copy, 7-9 GiB/s on every box then; the newer boxes removed that cap); a card
reports about 3% less memory than its published size; and each term is the median over machines of
each machine's own median, so a box recorded on six models counts once.

Three more rented cards (3050, 3060 and P100 class, each on Qwen3.6 and Flash-Next) and five more runs
on the laptop moved it again. A card's rate now carries its architecture's factor (`class=`): the
bandwidth fit alone took the Pascal card for one of the others and pulled every card's estimate
toward it, and with the factor the cards of a measured class land within 0.73-1.24; a Pascal card is
a class one machine measured, so left out it is priced as the median class and misses by its class
(0.32-0.61), which is what the next card of a new class will do until one is measured. One thread's
rate came from the plateau shared over the cores, which reads a host the engine gets a few cores of
(6 of a 12-core workstation with eight memory channels) as fast as its memory; the core class and
quantization factors, fitted apart over every host, now price it where both were measured (that
workstation's Q4_K plateau 0.30 -> 1.11).

The two rented rounds that validated 0.44.0 and 0.44.1 (a 3060, a 3070 and two A4000 class cards,
each on Qwen3.6 and Flash-Next or DeepSeek V4, and four runs on a 16 GB laptop, three of them dense
models) add fifteen records and three hosts. The cards hold: every card of a measured class now lands within 0.72-1.42 of
a card left out of the fit on its experts and 0.87-1.22 on its dense matmuls. The hosts do not all: a
host of a core class never measured (Raptor Lake, Zen 1) is priced as the median class, and the
Raptor Lake desktop decodes 1.7-2.9x faster than that on both quantizations; a rented Xeon given 14
cores also outran its parts by 1.6-2.4x, which the catalog's figures for it do not explain. The two
A4000 cards upload at 3 GiB/s, which is a PCIe 3 x4 link: the catalog says so for that box, read from
its measured upload, as a riser's link is not in any published figure.

The release rounds of 0.47.1, 0.49.0 and 0.50.0 (a 3070, two 5070, two 3090 and two 5060 Ti class
cards on Qwen3.6: whole on the 24 GB and 2x16 GB cards, part of the experts and a device cache on the
8 and 12 GB ones) and nine runs on the laptop add fifteen records and four hosts (Zen 2 and Zen 3
servers and workstations, a Rocket Lake desktop). The cards hold again: left out of the fit, their
experts land within 0.77-1.21 and their dense matmuls within 1.10-1.22. Two terms did not. An upload
from the file's mapping ran 1.6-2.7x faster than the cap in GiB/s the older boxes had set, while on
every one of 22 hosts it stayed about half of the same link's pinned upload (0.36-0.67): the cap is
gone, the share alone prices it (left out of the fit, the median miss went from 1.37x to 1.25x, the
worst from 2.67x to 2.10x). And on the laptop a model whose experts are small (LFM2.5-8B-A1B,
Qwen3-30B-A3B) matmuls at 0.16-0.75 of what its quantization predicts, where per-layer costs
outweigh the bytes; that one is still open. A plan the capacity fitter places is not priced by the
cost model, so `errors` leaves these rented records out; `replay`'s decode estimate covers them
([below](#the-speed-estimate-against-measured-runs)). One record of the 0.47.1 round is not kept:
its probe placed nothing on the card, against the run on the same box that held the model there.

The cards and a memory-bound host carry over to parts nobody measured. A host on a quantization
under 4 bits does not yet: how fast one core dequantizes 2 bits differs by generation (0.7 GiB/s a
GHz on a 2016 Xeon, 1.4 on Zen 2, 1.8 on Alder Lake, 2.1 on Zen 5, 3.5 on Apple silicon), and eight
processors are too few to predict a ninth. Until more are measured, a simulated host on a 2-bit model
is a range of -65%..+135% (the plan says so), or one thread's measured rate can be given (`cpu=... thread=GiB/s`).

The other way to describe a machine, `host=RECORD` and `device=RECORD memory=... bandwidth=...`,
composes it from measured machines directly; the machines rebuilt from their own records
(`self-*.machine`) use it.

## How it works

1. **A machine spec** (`.machine`, one `key=value` a line) gives the machine's parts (`ram=`, `cpu=`,
   `storage=`, `gpu=` lines, [above](#any-machine-from-its-parts)), or composes it from records
   (`host=RECORD`, `device=RECORD[#INDEX] memory=16G bandwidth=0.479 compute=0.54 link=1`); and the
   routing or hit rates of the model, and any fact to change (`set=hw.memory_total=...`, any key of a
   record).
2. **The simulated cards** are ggml backend devices registered by the tool
   ([sim_device.h](../tools/planlab/sim_device.h)). They report the spec's memory, give a quantized
   tensor the row padding and alignment a CUDA buffer gives it, and take ops off the host from the
   same batch size CUDA does; everything else is the CPU's. They never compute: a plan never runs a
   graph on them. They implement ggml's backend interface (`ggml-backend-impl.h`), which is not
   llama.cpp's public API: acceptable for a developer's tool, and a llama.cpp bump that moves the
   interface breaks this file, never the engine.
3. **The model** is a shell made by [gguf_shell.py](../tools/planlab/gguf_shell.py): its header
   fetched with HTTP range requests into a sparse file of the model's full size. A 125 GB model costs
   about 11 MB of download and of disk. It also fetches the bytes the engine's model fingerprint
   samples (the first MiB and four 64 KiB windows), so a shell has the real file's fingerprint and
   a simulated record finds the routing and knob records kept under it. Never load a shell to run
   it: its other weights are zeros.
4. **The plan** is the rules on the composed facts, through the same `replan()` a front-end
   plans with; every re-fit the rules ask for (a narrower graph, a context giving way) asks the
   real fitter again on the simulated cards.
5. **The result** is a plan record marked `env.simulated=true`, so `replay`, `--sweep`, `--set`,
   `table` and the rest read it like any other, and the decode estimate printed beside the cost
   model's own prediction.

```bash
# the shells (once per model)
python3 tools/planlab/gguf_shell.py URL [URL...] -o shells/flashnext-q2_0
# a build for simulating: no BLAS, no Metal (see "Build" below)
cmake -S . -B build-sim -G Ninja -DBMOE_BUILD_TOOLS=ON -DGGML_BLAS=OFF -DGGML_METAL=OFF && ninja -C build-sim bmoe-planlab
# the model of parts, and how far it misses each measured machine left out of it
build-sim/bin/bmoe-planlab parts docs/bench-data/hardware-sim/parts.txt
# a machine
build-sim/bin/bmoe-planlab simulate docs/bench-data/hardware-sim/two-16gb-62gb-flashnext.machine \
    -m shells/flashnext-q2_0/Qwen3.8-Flash-Next-GSQ-RCO-Q2_0-00001-of-00002.gguf -o two-16gb.planrec
# and what-ifs on it, with no fitter
build-sim/bin/bmoe-planlab replay two-16gb.planrec --sweep cache-mb=8000,16000,32000
# a recorded machine as the server plans it, load by load
build-sim/bin/bmoe-planlab replay docs/bench-data/plan-records/rtx-16gb-4070tis-qwen3.6-35b-a3b-q4km-2026-11-30.planrec --as-server
# the speed estimate against every measured run
build-sim/bin/bmoe-planlab speed docs/bench-data/plan-records
```

### Build

Simulate from a build without BLAS and without Metal (`-DGGML_BLAS=OFF -DGGML_METAL=OFF`). llama.cpp
creates a backend for every accelerator device it finds (BLAS is one) beside the CPU's, and each
reserves a host compute buffer of its own: on a macOS build the fitter then projected exactly twice
the host compute a CUDA load reports. A Linux build without BLAS needs nothing.

## The check against real fits

Every rented machine with a record is rebuilt from its own record (`self-*.machine` in
[bench-data/hardware-sim](bench-data/hardware-sim/)) and the simulated fit is compared with the one
the real card made:

| Machine, model | Plan | Placement against the real fit |
| --- | --- | --- |
| 8 GB card, Flash-Next 125B Q2_0 | same, device cache 2053 MiB against 2256 | 1024 tokens wide: identical to the byte. 2048 wide: card +203 MiB, card compute −25 MiB, one tensor group of one layer placed differently |
| 24 GB card, Qwen3.6-35B UD-Q4_K_M | identical | card −128 MiB (compute buffers) |
| 32 GB card, Flash-Next Q2_0 (PCIe 5 and PCIe 4) | identical but the device cache, +55 MiB | card −55 MiB (compute buffers) |
| 12 GB card, DeepSeek V4.1 UD-IQ2_XXS | 23 layers on the card against 33 | host compute +2.6 GB, see below |

The cards' compute buffers come out 25-130 MiB smaller than CUDA's, which is what a CUDA build adds
to some ops' buffers (flash attention's own workspace among them): a plan made here may leave that
much less room than the real one, and so arm a slightly larger device cache.

DeepSeek V4 is the case it gets wrong. llama.cpp turns a fused op off where its node lands on
another device than its layer; on the simulated cards that happens at the boundary between the
card's layers and the host's, on the real card it did not, and the unfused path projects gigabytes
more host compute, so the fitter keeps fewer layers on the card. The simulator counts the fused ops
the fit turned off and says so with the plan: where it does, the real card places more layers than
the simulation shows.

## The speed estimate against measured runs

The cost model predicts a token's time only where the experts stream. Where llama.cpp's placement is
the whole plan (a card holds the layers, a device cache holds experts) it predicts nothing, which is
most of what a rented card runs. The tool's estimate covers both. Against every record with a run
(`bmoe-planlab speed DIR`: the settled median of a token's wall time over the estimate):

| Plan | Records | Measured / estimate |
| --- | ---: | --- |
| The model whole on the card (24 GB, 2x16 GB: Qwen3.6-35B, Qwen4-35B, Inkling 2 Mini) | 9 | 1.03-1.50, median 1.11 |
| A device cache of experts, the rest on the card (8-32 GB cards: Qwen3.6, Qwen4, Flash-Next, DeepSeek V4) | 64 | 0.79-2.32, median 1.23 |
| The experts on the host beside a card (12 GB card Inkling 2 Mini, 128 GB unified box Flash-Next) | 2 | 1.01-1.12 |
| DeepSeek V4 on two A4000 class cards behind a PCIe 3 x4 riser | 2 | 4.6-5.0 |
| Streamed from flash (12 GB card DeepSeek V4.1, 8 GB card Flash-Next learned) | 2 | 2.0-3.6 |
| 16 GB Apple silicon, every model (streamed or held in memory) | 25 | 0.41-2.61, median 1.68 |

A device cache's hit rate is the term everything else waits on. The planner credits a model with no
routing record of its own the prior in token cycles that five models' routing agrees on
(`prior_hit_curve`, [bmoe/routing.h](../core/include/bmoe/routing.h)); the estimate used to credit
the share of the experts the cache holds instead, which on an 8 or 12 GB card is 6-45% where the
prior says 70-92%, and put those 44 records at 0.29-1.79 of their runs (median 0.54, median miss
1.9x). It now credits the same prior as the planner: 0.79-2.32, median 1.25, median miss 1.26x (64
records since: median 1.23, miss 1.25x). What
is left leans one way, and more the smaller the card (the estimate is short by 90-120 us a layer on
24-32 GB cards and by 300-1600 us on 8 GB ones). That is the shape of hits credited that the decode
does not get, so the prior is likely too generous for a device cache's misses, the planner's own
price included. A record does not observe a device cache's hits (llama.cpp's cache reports none to
the engine), so this is inferred, not measured. On the laptop the estimate is a sum of rates over a
shared pool and reads 1.7x fast at the median; that is not modelled yet.

Read a simulated speed on a card as a range: measured / estimated has run from 0.79 to 2.32 outside
the riser box and the streamed runs, so a simulated 10 tok/s is 4-13 tok/s on the machine, before
the parts' own spread.

## Planned as the server

bmoe-cli `--auto` plans once. bmoe-server, behind the desktop app and the phone apps, plans every load
with `measure_knobs` ([server/http_server.cpp](../server/http_server.cpp)): the plan arms what no load
has measured yet (the decode thread count, overlap, and one decision fixed at load: the device tier,
the graph width, the shared-memory device, the experts' copy, the draft), the load times it as it
serves and keeps the verdict beside the model, and the next load is planned on it. What a person using
the app gets is the plan those loads settle on, and every record of a bench holds the first, CLI one.

So `simulate` runs those loads ([serve.h](../tools/planlab/serve.h)), and `replay --as-server` does
the same on a record: plan, time the side the plan armed with the decode estimate, record it with the
engine's own writers (`record_side_rate` and the rest, [bmoe/measured_knobs.h](../core/include/bmoe/measured_knobs.h))
as the session does after a load, plan again, until no trial is left. What a real load measures and
this takes as given is printed with the plan (`assumed:`): a thread-count or overlap trial holds its
incumbent, since the estimate does not tell them apart; a draft is accepted at the planner's prior
share (60% at a draft of 3); a device's answer check passes, and times the cores as the estimate
prices them. `simulate --as-cli` plans once, as before.

The estimate prices a draft the plan arms as the planner does: a verify of 1 + draft positions, whose
experts are the union their tokens route to (the model's routing replayed at that width, or bounded by
that many tokens without a record), and the draft's own pass (a block a drafted token for the model's
MTP head; a draft model's pass as a load measured it, or its weights read once or computed once a
position, the slower), over the tokens a verify yields.

On the 0.51.2 planner and 107 records, 104 settled within 0-5 loads. 13 settled on a different plan
than the CLI's, 12 of them because the server arms the model's MTP head: Qwen3.6-35B on the 16 GB
laptop from 34-48 to 54-67 tok/s estimated (+38-57%; a load there measured +43%, 24.2 to 34.6), on a
pair of 16 GB cards from 100 to 150 (+50%; measured +29%, 83 to 107). Two did not settle because a
drafting plan kept the experts' copy trial armed on every load, which the planner has fixed since
(#809). On the 0.55.1 planner and 118 records, 117 settle within 0-5 loads; the one that does not is a
record whose card has no measured upload rate, which the estimate needs to time a device cache.

On the 0.60 planner, 57 of the 118 records replay to the plan they recorded, as many as on 0.55.1, and
the decode estimate stays at a median 1.27 of measured over 117 runs. The loads as the server plans
them were not run again on it. A dense model was checked too: a 4B one on a rented 12 GB card
(2048-token context) is placed within 4 MiB of the 3349 MiB the real fitter projected there; at a
32768-token context and 8192-token passes the simulated compute buffer is 2291 MiB where CUDA
reserved 1954.

The simulation follows the planner's own rules where they moved: a card's layers are the slots
llama.cpp assigns from the top (the output, then an MTP head's blocks, then the blocks downwards,
`layer_slots`), so the estimate counts the blocks on a card the way a split does; the fitter is asked
of the devices `--auto` asks it of (a typed device list, none on a run pinned to the cores); and the
files a run names beside the model (a draft, a paired MTP head or draft model, a projector) are read as
`--auto` reads them (`probe_paired_files`).

## The two machines of the 0.43 validation

Described by their parts only ([bench-data/hardware-sim](bench-data/hardware-sim/)): an 8 GB card
(4060 or 3070) with 32 GB of RAM on an 8-core desktop with DDR5, and two 16 GB A4000-class cards with
62 GB on a 16-core desktop, both with a 3.5 GB/s NVMe. Flash-Next and DeepSeek priced with hit rates
measured on rented runs (`hitcurve=`), Qwen3.6 with its own routing replayed. Engine 0.43.0's rules,
`--auto` with no flag. The range is the estimate over the measured / estimated span above.

| Machine, model | Plan | Cost model | Estimate (range) | Measured elsewhere |
| --- | --- | ---: | ---: | --- |
| 8 GB (4060), 32 GB, Flash-Next 125B Q2_0 | streamed; dense on the card, 2917 MiB device cache (64%), 26 GB RAM cache | 23.2 | 15.8 (10-23) | 8 GB desktop card on a 2016 Xeon: 13-14 (0.41.2), Strata 28-32; 8 GB laptop card: 10.9-14.5 (0.38), Strata 38-61 |
| 8 GB (3070), 32 GB, Flash-Next 125B Q2_0 | the same plan | 26.8 | 25.4 (16-37) | |
| 8 GB (4060), 32 GB, Qwen3.6-35B Q4_K_M | fits; 42 layers on the card, a 4795 MiB device cache (85%) over experts in RAM | - | 39.6 (24-57) | 8 GB desktop card, 2.8-3.8 GB device cache: 19-33 |
| 8 GB (3070), 32 GB, Qwen3.6-35B Q4_K_M | the same plan | - | 67.5 (42-98) | |
| Two 16 GB (A4000), 62 GB, DeepSeek V4 Flash UD-IQ2_M | streamed; 44 layers split 7 + 37, 18675 MiB device cache (80%), 52 GB RAM cache | 9.2 | 9.3 (6-13) | two 16 GB 5080s, 60 GB (#321, 0.33.3): 8.72; colibri publishes 1.5-1.6 on one 16 GB card with 32 GB |
| Two 16 GB (A4000), 62 GB, Flash-Next 125B Q2_0 | fits; 49 layers split 20 + 29, 24984 MiB device cache (96%) | - | 63.9 (39-93) | one A4000 with 23 GB: 10-29; one 16 GB card with 32 GB: 19-21, Strata 50-66 |

The host is the widest part of these ranges for Flash-Next and DeepSeek, both under 4 bits a weight:
a desktop Zen 4 or Zen 5 was never measured on them (the nearest is a Zen 5 server).

What a simulation points at before anyone rents the machine:

- **On an 8 GB card the device cache's uploads are most of the token.** Computing part of the
  misses on the CPU while the card computes the rest (`--device-cache-cpu-share`) is what the
  estimate says is worth most there, and the plan does not weigh it on a streamed model ("not
  gated"): the first thing to time on that machine (`replay ... --sweep device-cache-cpu-share=...`).
- **DeepSeek V4 on two equal cards is split 7 + 37 layers.** The device cache is divided among the
  cards as the layers are, so the first card holds a sixth of it. Part of that may be the fused-op
  difference above (the simulated fit turned one off): worth reading the real fitter's split first.
- **Every plan streams or fits with the card's dense part whole on the card**, and none uses a
  prefill device: the device cache keeps the layers where they are.

The competitors' numbers are theirs or ours from other machines ([comparison.md](comparison.md)),
not simulated: what Strata or colibri would do on these exact machines is not something a
simulation of our planner can say.
