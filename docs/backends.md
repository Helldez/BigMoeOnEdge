# Compute backends: what llama.cpp carries, and what this engine has run on

The engine does not implement a compute backend. Every device it can use is one llama.cpp
registers, reached through the public `ggml_backend_dev_*` registry, so the list of what is
possible is llama.cpp's and the list of what is known to work is much shorter. This page keeps
the two apart.

The same facts cut by operating system, next to the rest of what each platform has, are in
[platforms.md](platforms.md).

## What the pinned llama.cpp carries

Read from `ggml/src/` and `ggml/CMakeLists.txt` of the pinned submodule (`d66b31e`, read again at that bump: same backends, same columns). A bump can
add or remove rows; redo the reading rather than trusting this table.

The last three columns come from reading the sources, not from running them: the type each backend
registers its devices as, whether its sources name `GGML_OP_MUL_MAT_ID` (the op every routed expert
goes through, so a backend without it sends the experts back to the CPU), and whether it can wrap
memory the caller already owns (`buffer_from_host_ptr`: the capability it advertises, and whether
the function is actually wired in). A backend naming an op is not proof it accepts every weight type
for it.

| backend | build flag | hardware | registers as | names the expert op | wraps host memory (advertised / wired) |
|---|---|---|---|---|---|
| CPU | `GGML_CPU` (on) | every machine | CPU | yes | yes / yes |
| BLAS | `GGML_BLAS` | a host BLAS library (Accelerate, OpenBLAS, ...) | accelerator | no | yes / yes |
| Metal | `GGML_METAL` | Apple GPUs | GPU | yes | yes / yes |
| CUDA | `GGML_CUDA` | NVIDIA GPUs | GPU, or integrated GPU | yes | no / no |
| HIP | `GGML_HIP` | AMD GPUs through ROCm; compiles the CUDA sources | as CUDA | as CUDA | as CUDA |
| MUSA | `GGML_MUSA` | Moore Threads GPUs; compiles the CUDA sources | as CUDA | as CUDA | as CUDA |
| Vulkan | `GGML_VULKAN` | any GPU with a Vulkan driver | GPU, or integrated GPU | yes | no / yes |
| OpenCL | `GGML_OPENCL` | Adreno first, other OpenCL GPUs | GPU | yes | no / a function that declines |
| SYCL | `GGML_SYCL` | Intel GPUs through oneAPI | GPU, or integrated GPU | yes | no / yes |
| WebGPU | `GGML_WEBGPU` | browsers and native WebGPU | GPU | yes | no / no |
| Hexagon | `GGML_HEXAGON` | Qualcomm NPU (HTP) | GPU | yes | no / no |
| CANN | `GGML_CANN` | Huawei Ascend NPU | GPU | yes | no / no |
| OpenVINO | `GGML_OPENVINO` | Intel CPU, GPU and NPU through OpenVINO | GPU | yes | no / no |
| ET | `GGML_ET` | Esperanto ET-SoC | GPU | yes | no / no |
| zDNN | `GGML_ZDNN` | IBM Z | accelerator | no | no / no |
| ZenDNN | `GGML_ZENDNN` | AMD CPUs through ZenDNN | accelerator | yes | yes / yes |
| VirtGPU | `GGML_VIRTGPU` | a host GPU remoted into a virtual machine | (the remoted device's) | (the remoted device's) | no / yes |
| RPC | `GGML_RPC` | another machine, or a loopback server | GPU | (the remote's) | no / no |

Three things in that table decide what this engine can do with a backend.

- **The registered type is not a description of the hardware.** NPUs register as `GPU`, and Metal
  registers as `GPU` on unified memory. Nothing here reads the type as "has memory of its own";
  that is measured ([hardware-planning.md](hardware-planning.md)).
- **The advertised capability and the wired function disagree on three backends.** Vulkan, SYCL
  and VirtGPU report `buffer_from_host_ptr` false and implement it. OpenCL reports it false and
  wires a function that returns nothing, so there the false holds in effect, and the call is safe
  to make. The planner therefore records `true` as yes and anything else as unknown.
- **There is no backend for the Apple Neural Engine, for MediaTek or Samsung NPUs, or for an Intel
  NPU outside OpenVINO.** On those the engine has the CPU and whatever GPU backend the platform has.

## What this engine has run on

| backend | where | state | what it does today |
|---|---|---|---|
| CPU | Android, Windows, macOS, Linux | measured on phones and desktops; gates run in CI on Linux, macOS and Windows | decode, prefill, expert streaming |
| Hexagon | Android, Snapdragon with Hexagon v73 or later | measured on a phone; in the release APK (`scripts/build-hexagon-android.sh`). On Windows on Snapdragon, built into its own ARM64 archive (`-npu`), its DSP libraries in a catalog signed in CI: the driver runs them only after the user turns test-signing on and trusts that certificate, by hand ([npu-windows.md](npu-windows.md)); never run on a laptop | prefill on the NPU, decode on the CPU ([npu-prefill.md](npu-prefill.md)) |
| Metal | macOS | measured on one 16 GB Apple-silicon laptop; on in every macOS build | prefill on the GPU, decode on the CPU ([npu-prefill.md](npu-prefill.md)) |
| RPC | host test builds | a test fixture only: a loopback server fronting the CPU, so the prefill-device gates have a second device | nothing a front-end can select |
| BLAS | macOS, where llama.cpp turns it on by default | linked, never given a weight; the planner does not list it as a device, since it registers as an accelerator, part of the host | nothing placed on it |
| OpenCL | Android, Windows on ARM | built, in the Windows ARM64 archive with the Adreno kernels (never run on a Snapdragon laptop; the driver's own loader is used, none is shipped) and in the release APK beside Hexagon (`scripts/build-hexagon-android.sh`), with Qualcomm's Adreno kernels for prefill on Adreno 840/850 and their licence since 0.58.0, importing the Khronos ICD loader so a phone without OpenCL still starts the engine, and the vendor's own library where there is one; in July the dense set on a phone's integrated GPU was measured and lost 27 % | run on a Snapdragon-class phone with an Adreno GPU: 344 GiB/s at prefill width against the cores' 36, and it did not reproduce the host's result, so the plan refuses it on correctness and the prefill stays where the decode is; named by hand it is refused by the arena, whose per-expert placement its padded allocations do not fit ([npu-prefill.md](npu-prefill.md)) |
| Vulkan | Android, Linux, Windows | built, in the release APK and in the Linux and Windows archives, as a module that loads only where a Vulkan driver is present. One 2020 phone ran it and its driver ended the probe, which is what the isolated probe contains | run on the same phone: 44 GiB/s one token wide against the cores' 36, and 36 at prefill width, so no prefill win; its fp16 path did not reproduce the host's result and its fp32 one did. Forced by hand, a 1727-token prompt prefilled in 85 s against 65 on the cores ([npu-prefill.md](npu-prefill.md)) |
| CUDA, HIP | Linux, Windows | shipped as packs beside the archives ([platforms.md](platforms.md)), built by `.github/workflows/gpu-modules.yml` once per llama.cpp version; the GPUs they have code for are llama.cpp's: CUDA's from ggml's own build (`cmake/llama_targets.cmake`), HIP's from llama.cpp's release workflow (`scripts/llama-targets.py`), none written in this repository; measured on rented NVIDIA cards and one AMD datacenter card | every role a device with memory of its own takes |
| SYCL | Linux, Windows | not in any archive: a module built where the toolchain is (`-DGGML_SYCL=ON`) and dropped beside the binary is loaded like the shipped ones; never run here | unknown |
| MUSA, WebGPU, CANN, OpenVINO, ET, zDNN, ZenDNN, VirtGPU | - | never built here | unknown |

Five backends, then, with a measurement behind them, out of eighteen.

Two decisions behind the archives, written down so they are not re-made by accident. CUDA and HIP
stay out of the default archives: their runtime libraries weigh more than the rest of the archive,
and Vulkan reaches the same GPUs; a module built where the toolchain is loads from beside the
binary like the shipped ones. And a module that is present and never given a weight is not known
to be free: on one laptop with an integrated GPU, a build with Vulkan linked in loaded the model
five times slower than one without, cause not found. The modules build owes that measurement, on
the same machine, before the load time with an idle GPU module is called a non-event.

## What each role asks of a backend

The engine uses a device in one of four ways, and each asks for something different.

| role | what the backend must do | where it stands |
|---|---|---|
| decode on the host | be the CPU backend, with the expert-ready hook for the overlap | every platform |
| prefill device (`--prefill-device`) | run wide graphs, accept weights through `ggml_backend_tensor_set`, and take the model's weight types or a type the engine can convert to | Hexagon and Metal measured; the mechanism names no backend, so the others are untested, not excluded |
| layers on a device (`--gpu-layers`, from llama.cpp's capacity fitter) | have memory of its own, or the placement frees nothing | applied by the planner where a device has its own memory; never run on such a machine here. On unified memory the fitter's answer is set aside, and forcing it on the 16 GB laptop ended in the GPU's out-of-memory error |
| experts computed on a device from a cache in its memory | have memory of its own, and execute the model's expert matmul on its own layout: llama.cpp's device-side expert cache, fed from where the host holds the experts | planned by `--auto` where the device computes the experts faster than the host (below); measured on a 24 GB discrete card and on Metal |

## Experts computed on a device, from a cache in its memory

`--device-cache-mb N` puts llama.cpp's device-side expert cache (`moe_cache_size`) in front of the
experts the host holds. The layers go to the device (`--gpu-layers`) with their experts kept on the
host (`--tensor-overrides`), resident or served by the streamer as always, and the cache keeps the
experts used most in `N` MiB of the device's memory, computes them there, and uploads a routed
expert it does not hold from the host tensor that holds it. It needs no fork and names no backend:
any device llama.cpp's cache accepts can take it. The capture warm-up runs on a context without the
cache, because with it on the expert matmuls read its slots instead of the host tensors the capture
looks for; the context is then made again with it. It is refused with `--overlap` (whose wait sits
inside the CPU's expert matmul, which no longer runs) and with a prefill device (which moves the
layers); speculation works beside it, with the draft's own head served from the host. Gates G25a-d
(`tests/moe_gates.cpp`) prove the cached runs give the resident placement's bytes, the experts
resident, streamed, and streamed under n-gram speculation, on a device with memory of its own (the
loopback RPC device).

**Planned.** `--auto` arms it where a device has memory of its own and the fitter has given whole
layers' experts some of it: the same bytes become a cache of the experts used most, from every
layer, wherever the device computes the model's experts faster than the host
(`choose_device_tier` in `core/src/plan/rule_device_tier.cpp`, and
[measured-planning.md](measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)):
the experts used most live next to the fastest processor, as RAM holds what flash would read. The
cache fills from use, so the first load arms it; a recorded routing says in the plan how much of a
token it serves.

**Where a miss is uploaded from.** A resident expert is a page of the file's mapping, ordinary
memory, and a device's backend copies ordinary memory through a staging buffer of its own. Every
backend may offer a host buffer type of its own (`ggml_backend_dev_host_buffer_type`: page-locked
memory on CUDA, Vulkan and SYCL; none on Metal, OpenCL or RPC), and a copy from it can go straight to
the device. The isolated device probe times the same upload from both (`upload_gibs`,
`upload_host_buffer_gibs`, the median of three rounds taken in turns). Where the mapping does not win
by the planner's margin and the host holds the model, the plan names the device in
`--expert-host-buffer`. That probe only picks the first side: the loads time both, and the faster one
serves from then on ([measured-planning.md](measured-planning.md)). At load the experts are copied into that
buffer type, byte for byte in the file's layout, and the expert tensors pointed at the copy as the
streamer points them at its slots. The copy takes the place of the experts' pages in the file's
mapping, which are handed back once the tensors point at the copy, so the plan charges the experts
once. Charged twice (until 0.45.1), the copy was refused on every 64 GB machine a 32 GB expert set
ran on, and misses arrived at half the rate.
That has to hold while the copy is made, so each tensor's pages are handed back as soon as its copy
is, from the mapping and, where the system has the call, from its cache of the file: unmapped
alone they still count against a container's limit, and under one the copy outran the kernel's
reclaim (0.45.1 to 0.46.1, [field-reports.md](field-reports.md)). A copy larger than the system can
give is not made: the cache uploads from the mapping.
The capture that finds them runs on the context the device cache then makes again, so the decode
context carries no callback. Experts streamed from flash live in the streamer's slots, which this
does not move.

Measured on a 24 GB card in a rented container (31 CPUs, 241 GiB RAM), Qwen3.8-Flash-Next 125B Q2_0,
`--auto`, 256 greedy tokens: a miss reached the card at 9.9 GiB/s from the mapping and 20.6 from the
backend's host memory; decode went 63.5 → 72.6 tok/s, and with `--mtp --mtp-head` 75.5 → 89.4. The
cost is at load: copying 32 GB into page-locked memory took the load from 4.4 to 36 s. Two greedy
runs on that card differ after a few hundred characters with or without the copy (the device
cache's order of computation), so that card cannot show the copy changes no output, and no gate
does yet: the loopback RPC device the gates run on has no host buffer type of its own. The bytes
are copied unchanged and the tensors' shapes and strides untouched, which is the argument until a
gate runs on a device that has one.

**Misses computed on the host.** With every expert on the device, the cores compute none of them,
and each miss crosses the link before the device can compute it. `--device-cache-cpu-share F` hands
a share `F` of the misses to the host, once the cache is full (`moe_cache_cpu_share` in
`llama_context_params`): llama.cpp builds the layer's experts on the device from the cache and on
the CPU from the host's copy, each half weighted only for the experts it computes, and adds the two;
the CPU half does not wait for the device's. A miss computed on the host is not admitted, so below
1 the cache keeps learning from the misses still uploaded. It needs the experts resident
(`--moe-stream` off): over streamed experts the host half would read the streamer's slots, and no
gate covers that yet. Gate G25d proves half the misses on the host give the resident placement's
bytes. `--auto` arms no share: it is set by hand ([why](hardware-planning.md#who-computes-the-device-caches-misses)). Measured on a
12 GB card (RTX 3060 class) with Qwen3.8-Flash-Next IQ3_S, every expert resident, a 5.3 GB cache, 256
greedy tokens: 18.5 tok/s uploading every miss, 19.9 with half of them on the host, 20.8 with seven
in ten, and 17.5 with all of them on the host, where the cache stops learning; a price of it picked
0.76-0.78 there and decoded at 21.1-21.2. On a 32 GB card (RTX 5090 class) with Q2_0 the same price
picked 0.89 and lost 40% (114 to 68 tok/s over 2048 tokens) with no miss reaching the host: a share
above 0 gives every MoE layer a CPU half, a fixed cost the card pays either way. That is why `--auto`
leaves every miss uploaded: a short timed decode on that card gave 70.9 tok/s with the share against
103 without.

Measured on a 24 GB discrete card (PCIe at about 26 GB/s, 48 host cores, 85 GiB of host memory),
Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0, every layer on the card, greedy:

| experts | tok/s |
|---|---|
| all computed on the cores | 18.9 |
| whole layers on the card, the host's 24 of 48 layers on the cores (the fitter's kind of split, the best of two) | 31.9 |
| resident on the host, behind a 16 GB device cache, 256 tokens (91.5% device hits) | 61.8, 62.8 |
| the same, 1024 tokens (97% hits once settled) | 77.9 overall, 84-88 from the 256th token |
| streamed from flash behind a 16 GB device cache, the host cache cold | 26.2 |

The route that would have avoided a second cache, handing the device the streamer's own memory with
`buffer_from_host_ptr`, does not work on Metal: the device holds the whole wrapped range in memory
at once. Twelve 144 MiB reservations, mostly untouched, wired 1729 MiB, so the full expert set of a
streamed model would be wired.

On a 16 GB unified-memory laptop, 64 greedy tokens:

| | tok/s |
|---|---|
| a 6 GB 64-expert cut of Qwen3.6-35B-A3B, resident, every layer on the GPU | 54 |
| the same, experts on the host behind the device cache, no streaming (77-88% hits) | 19 |
| the same, streamed through the device cache | 18.6 |
| the same, streamed and computed on the cores (today's path) | 27.1 |
| Qwen3.6-35B-A3B Q4_K_M (22 GB) streamed through the device cache, 2.5 GB of it | 6.7-7.0 |

The cost is the cache's, not the streamer's: without the streamer it holds at 19 tok/s from 77% to
88% device hits, about 33 ms a token over the resident run, or 0.8 ms for each of the 40 layers.
The cache reads every layer's selection on the host before it can upload, which synchronizes the
device once per layer; on this machine that is the whole gap. Uploads are cheap by comparison
(409 MB a token at 13.4 tok/s, 62 MB at 18.9). Two further costs are known. The streamer still reads
every routed expert from flash, including ones the device already holds, because the live slot map
is not public: the graph shows only the device's copy of it, which a later layer's evictions can
make stale, and skipping a read on its word would upload bytes nobody wrote. And the host cache and
the device cache hold many of the same experts. The teacher-forced perplexity of the three GPU paths
agrees to 0.07% (13.3613 resident, 13.3520 cached, 13.3599 streamed; the cores read 13.3427 resident
and streamed alike), the spread of a different reduction order: the GPU paths are not byte-identical
to each other the way the host's streamed and resident runs are.

So on unified memory it does not pay, and the plan never arms it there: a shared pool has no second
tier to fill. On the discrete card above the same synchronization is cheap and the cache is the
fastest placement measured.

## What the front-ends tell a backend before it loads

Some of a ggml backend's behaviour can be chosen only through its environment, which it reads when it
loads. `core/` reads no environment (AGENTS.md, rule 3); the front-ends do it, from one table every one
of them applies before any backend loads (`frontend/backend_env.h`): bmoe-cli, bmoe-server and the apps
that run it start the backends alike. An entry only fills a variable the environment left unset, so a
value a person set stays, and ggml's own default stands unless a measurement said otherwise. A
variable is read only by its own backend, so an entry costs nothing where that backend is not loaded,
and no entry is tied to a platform: wherever the backend runs, it reads the same value.

| Backend | Variable | Value | Why |
|---|---|---|---|
| OpenCL | `GGML_OPENCL_KERNEL_CACHE_DIR` | `<data>/backend-cache` | compiled kernels kept between runs, in a folder an app can write (the default is a temporary folder) |
| Hexagon | `GGML_HEXAGON_HOSTBUF` | `0` | no host buffer, so the KV cache stays in CPU memory and a decoded token sends no op to the DSP. Upstream documents it as a debugging aid and made it the default in the backend the 0.43 bump brought; on a 12 GB phone it cost 7-13% of the decode, bought no prefill, and hung Gemma 4's load on the NPU (#512, #544, [npu-prefill.md](npu-prefill.md)) |
| CUDA, ROCm | `GGML_CUDA_REGISTER_HOST` | `1` | enables the backend's generic entry point for pinning memory a process allocated (`ggml_backend_register_host_buffer`), which the engine asks for by name for the experts' host copy behind a device cache ([measured-planning.md](measured-planning.md)): on a rented 3090, 117 GB of GLM-4.7's experts took 97 s to allocate as the backend's own pinned memory, where touching ordinary memory on 16 threads and pinning it took 6 s every 32 GB |

ROCm is ggml's CUDA backend built with HIP, so it reads the same variable and gets the same entry.
**Only CUDA has been measured**: pinning on ROCm goes through `hipHostRegister`, whose speed on an AMD
card is not known here. A backend without the entry point, or one that declines, gets its own host memory as
before, at the speed it allocates it. Metal has no host buffer type of its own, so there is no copy
to make on a Mac, whether its GPU shares the memory or not.

**Still at ggml's default, and touching this engine's paths.** Each needs a measurement on the
hardware it is for before it gets an entry:

- CUDA, ROCm: CUDA graphs on the decode (`GGML_CUDA_DISABLE_GRAPHS`, `GGML_CUDA_GRAPH_OPT`), with the
  router hook between a layer's nodes.
- Vulkan: where the experts' host copy and the uploads live (`GGML_VK_PREFER_HOST_MEMORY`,
  `GGML_VK_DISABLE_HOST_VISIBLE_VIDMEM`) and whether uploads go through the transfer queue
  (`GGML_VK_ASYNC_USE_TRANSFER_QUEUE`). Vulkan has no pinning entry point, and how fast it allocates
  its host buffer is not measured.
- Metal: how long a model's buffers stay resident after a load ends (`GGML_METAL_RESIDENCY_KEEP_ALIVE_S`,
  `GGML_METAL_NO_RESIDENCY`), which back-to-back loads on a Mac depend on.
- Hexagon: polling (`GGML_HEXAGON_OPPOLL`), off by default: on, it logged over a million error rows a
  load on a phone for under 1 s of a 16 s prefill (#512).
- CPU: KleidiAI's SME kernels on Arm (`GGML_KLEIDIAI_SME`).

The rest of the backends' variables (around three hundred in the pinned llama.cpp, most of them
OpenCL's kernel choices per quantization) select kernels, debug, or turn a feature off around a
driver's fault; they stay ggml's to decide.

**Known regression: Vulkan decode on integrated GPUs since 0.60.0** (#968). The llama.cpp base of 0.60.0
computes an expert's gate and up matrices in one fused kernel (`MOE_GATE_UP`, upstream #33745), and on
some integrated GPUs it is slower than the two products it replaces. On a laptop with an AMD Vega (GCN)
integrated GPU, on Windows, LFM2-8B-A1B Q4_K_M decoded at 21.0 tok/s against 25.8 with 0.59.0 (median of 4
alternated runs); the text is correct, and decode on the CPU and prompts read on Vulkan are not slower.
Setting `GGML_VK_DISABLE_FUSION=1` before the engine starts brought it to 28.0. It is not an entry of the
table above: it turns off every Vulkan fusion, and upstream measured these as a gain on NVIDIA cards. The
fix is awaited [upstream](https://github.com/ggml-org/llama.cpp/issues/35715); this note goes with the bump
that brings it.

## How a backend reaches the planner

No rule names a backend. A device that registers is enumerated, asked for its memory, and
measured: one layer of the model itself, its expert block and its dense matrices from the file's
own bytes, run as the host runs it and checked against the host's result, and the cost of one
host/device crossing. A device that does not reproduce the
host's result is excluded on correctness, whatever its speed.

So a backend llama.cpp adds needs no code here to be seen. It does need a module beside the
executable, and a machine to run it on. Every release is built that way (`BMOE_BACKEND_MODULES`,
the top-level CMakeLists): the engine knows no backend at compile time, each backend is a library
ggml loads from the executable's directory at start-up, the CPU one comes in one library per
instruction-set tier with the best picked on the machine, and a module whose driver library is
missing fails to load and is simply not there, instead of keeping the binary from starting. The
plan then reports what registered, and keeps "this machine has no accelerator" apart from "this
build carries none". The Metal backend, the first one tried on a desktop, surfaced three
faults no test had (one memory pool counted twice, an idle device taking graph nodes, a cache the
kernel compressed). The honest reading of "unknown" above is that the same should be expected of
each of the others.

**Backends installed after the program.** A backend that needs a vendor's runtime (CUDA with the
NVIDIA runtime and cuBLAS, HIP against ROCm) is not in the installers but a pack of its own, which
the desktop app installs where it applies ([desktop-app.md](desktop-app.md)). The server installs
it into `<data>/backends/<id>/`, and at start-up the engine loads modules from each folder under
`<data>/backends/` after the executable's own (the folder of the executable's file, every link to
it resolved, so a link on PATH such as `install.sh` makes still finds them: #605). `core/` does not know the data folder, so
`register_backends()` takes the folders from its front-end (the server and the CLI pass the same ones,
`frontend/installed_packs.h`). A folder adds a module only for a backend no folder before it
had, the executable's first, so no device registers twice; within a folder the module named after
its backend alone is taken over a variant, and a file named like one beside the executable
(ggml's own base library) is never loaded twice (`extra_backend_modules`, `bmoe/probe.h`). On
Windows a module loaded by its path does not look in its own folder for the libraries it links, so
the server loads each pack module first with that folder searched
(`platform::prepare_backend_modules`); elsewhere the module's run path (`$ORIGIN`) finds them. A
pack's module is then a module like the others: if its driver library is missing it fails to load
and is not there.

**One card, several backends.** A card can be driven by more than one backend, and each registers a
device of its own for it: CUDA and Vulkan on an NVIDIA board, HIP (AMD's ROCm) and Vulkan on an AMD
one, SYCL and Vulkan on an Intel one. llama.cpp recognises them as one card by the PCI id the backend
reports (`ggml_backend_dev_props::device_id`) and keeps the first registered, which is an order,
not a measurement. The plan reads the same id (`ComputeDevice::physical_id`) and compares the
backends of one card on the same measured rate: this model's expert block where the real-layer
probe ran on all of them, the GEMV otherwise, never one of each. Another backend replaces the first
only where it is faster by the planner's margin; the plan then names the devices in
`--device-list`, the capacity fitter places on that list, and every rule after the choice sees one
device per card (`core/src/plan/backend_choice.cpp`). An integrated GPU is a card of its own and stays
in the list, but the fitter is not asked of it where a listed device has memory of its own
(`capacity_devices`): it adds no capacity, the fitter would still put layers on it, and a placement
that touches the host's memory is set aside whole. llama.cpp's own default list leaves an integrated
GPU out beside a discrete one for the same reason; the list the plan hands it has to as well. A device whose id the backend does not report
is never taken for another one's card. Nothing here knows which backend is usually faster where:
the release archives carry the modules, and the machine answers.

`scripts/rented-box.sh` is there for that: one session on a machine nobody here owns, which
builds, plans, measures, and writes down what the plan predicted next to what the engine did.

## Which NVIDIA drivers the CUDA pack runs on

The pack is built with CUDA 12.9 and carries its runtime and cuBLAS, so the machine needs only the
NVIDIA driver: **R525 or later**, CUDA 12's floor under its minor-version compatibility (not yet run
on an older driver: the reporter of #694 ran a CUDA 12.4 build on R550), on every card of ggml's
default architecture list, Maxwell (GTX 900) to Blackwell and GB10. That holds because the module
carries machine code for each architecture of the list. ggml's own list ships Maxwell, Pascal,
Volta, Turing, A100 and H100 as PTX only, which the driver compiles when the module loads, and a
driver can compile only PTX from a toolkit no newer than itself: R575 for 12.9. Built that way, a
Turing card on Debian 13's R550 ended its probe in "PTX compiled with an unsupported toolchain" and
ran on Vulkan, a third slower (#694). So each PTX-only architecture also ships as machine code
(`cmake/llama_targets.cmake`, which takes the list from ggml's own build), and the
PTX stays for a card newer than the list. One architecture is added to ggml's list: the P100's
(sm_60), which no entry of it runs as machine code (machine code runs only on its own major
architecture at the same or a later minor, and ggml ships Pascal as sm_61), so a P100 ran Maxwell's
PTX, needed R575 and missed sm_60's FP16 instructions. A source build for sm_60 ran Qwen3.6-35B-A3B
Q4_K_M at 42-47 tok/s on a rented P100, where the 0.43.1 pack's probe aborted.

## When a backend module never finishes loading

On a host with loadable backends, the server and CLI check a new non-CPU module in a child
process before loading it themselves. The child opens one file, reports that the call returned
and exits. A variant's exports and its registration are checked separately. An installed pack's
check includes its preload. A normal refusal to register still goes through the usual loader
diagnostics. The bundled CPU keeps its score-based selection and its place in the load order.
Linked backends need no check.

If the child hangs for 120 seconds or crashes, that module is skipped. Other modules can still
register. The server answers `503` with `code: "starting"` while checking modules. The desktop
shows the module name. After startup the log and the app show the reason for each skip.

**To retry after fixing a driver**, remove the single `backend-probes/<number>.state` file named
in the warning from the data folder, then restart. The key includes the module's absolute path,
size, modification time, the operation and the engine's version. Replacing the module normally
changes the key, and so does a new release: every recorded result, a skip included, is checked again
once on the first start of the next version.
An unchanged module with a recorded result needs no child on the next start.

A driver can change while the module stays the same. The parent records `loading` before entering
the loader and replaces it with `ready` when the call returns. If the parent hangs during that
call, stop it and start it again. The unfinished marker sends that module back through the child.
The 120-second bound applies to the child. The parent's own driver call cannot be interrupted.

The startup log names the module before each step and gives the registration result and time.
A port genuinely in use still triggers the next free port under `--port-fallback` or an error
at bind time.

The known case is the AMD driver's `VK_LAYER_AMD_switchable_graphics` implicit Vulkan layer, on a
laptop with an AMD integrated GPU beside an NVIDIA discrete card. On that combination the layer
hangs the Vulkan loader's physical-device enumeration — a silent stall in one run, a tight
`Trimming device count from 2 to 1` loop in another — with the NVIDIA layers
(`VK_LAYER_NV_optimus`, `VK_LAYER_NV_present`) exonerated by test and both cards' devices
enumerable once the AMD layer is off (#862). The switch is the layer's own, documented in its
manifest, and `setx` sets it once for the user:

```text
setx DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1 1
```

The environment a process reads is the one it was started with, and `setx` writes only the user's
master environment: a terminal already open keeps the old value, and so does the desktop app,
whose child server inherits it. Start the server again from a new terminal, or quit and reopen
the app. A start that carries the switch answers HTTP in milliseconds, the Vulkan module loads
beside the CPU ones, and the NVIDIA card works through Vulkan as before. The CUDA pack is a second
route to the same card that does not go through Vulkan at all. Renaming a module (`ggml-vulkan.dll`
to `ggml-vulkan.dll.off`) is the heavier escape: it disables the backend rather than the driver's
fault, on every machine the folder is copied to, and the next install puts it back.

On older releases a module could leave the port bound and every request waiting. From 0.57.0
the last startup line identifies the module. An explicit `GGML_BACKEND_PATH` still registers after
the bundled modules and before installed packs.
