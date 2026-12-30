# How BigMoeOnEdge compares

The engines below all run mixture-of-experts models larger than a GPU's memory on hardware people
own. They make different trade-offs: some write their own kernels for a few models on a few GPUs and
are faster there; this one builds on llama.cpp's public API and plans itself for whatever machine it
finds. This page puts both sides next to each other: what each engine runs on, and the speeds each
reports.

Last checked on 2026-12-09 against each project's own pages and the sources linked below. Corrections
are welcome as a pull request or an issue.

## What each engine runs on

| Engine | Runs on | Accelerators | Models | Experts beyond RAM | Configures itself |
|---|---|---|---|---|---|
| **BigMoeOnEdge** | Android, iOS, macOS, Windows, Linux | CPU, Metal, CUDA, HIP, Vulkan, OpenCL, Hexagon NPU | any MoE GGUF llama.cpp loads | streamed from flash, behind a RAM cache and a GPU cache | `--auto`: measures the machine and the model's own layers and routing, sets every knob and gives the reason for each ([hardware-planning.md](hardware-planning.md)) |
| [llama.cpp](https://github.com/ggml-org/llama.cpp) | Android, iOS, macOS, Windows, Linux | CPU, Metal, CUDA, HIP, Vulkan, SYCL, OpenCL | any GGUF | left to the OS page cache (memory-mapped file); with the GPU expert cache on (`--moe-cache-mib`), experts that exceed RAM are read from disk with direct I/O since b13024 ([#33698](https://github.com/ggml-org/llama.cpp/pull/33698)) | `--fit` places layers by device memory; `moe-cache` keeps experts held in RAM in a GPU cache |
| [Strata](https://github.com/Niko1221/Strata) | Windows, Linux, macOS (desktop app and terminal) | NVIDIA RTX 20-50 and DGX Spark, AMD Radeon RX 7000/9000 (RX 6800/6900 experimental) and Strix Halo, Intel Arc (Linux), Apple silicon | Qwen4-35B-A3B, Qwen3.8-Flash-Next, Qwen3.6-35B-A3B, Ornith-1.5-35B-A3B, Hy4-Flash, Inkling 2 Mini, Ling-3.2-Air (0.2.29); files of your own since 0.2.23, any family listed as "your own build" since 0.2.29. DeepSeek V4.1 Flash dropped after 0.2.13 | since 0.2.20 a planner spreads Flash-Next, Hy4-Flash and Inkling 2 Mini across GPU, RAM, CPU and SSD, with a CPU + SSD mode | model choice by memory; `strata launch` |
| [ds4](https://github.com/antirez/ds4) | macOS, Linux | Metal, CUDA, ROCm (Strix Halo) | DeepSeek V4 and V4.1 Flash, V4 PRO, GLM 5.2/5.3, GLM 5.3 Flash, Qwen3.8-Flash-Next, Qwen4-35B-A3B, from its own GGUFs | streamed from SSD (`--ssd-streaming`): DeepSeek, GLM and Qwen3.8 on Metal, GLM on ROCm | automatic expert-cache budget |
| [colibri](https://github.com/JustVugg/colibri) | Linux (x86_64, aarch64), macOS, Windows, FreeBSD from source | CPU, Vulkan, CUDA, Metal | its own container, one engine per family (GLM, DeepSeek, Kimi, MiMo, Qwen, Inkling, ...); GGUF read through `coli import` since 2.1 | streamed from disk, behind a learned cache | `coli setup` measures the machine and recommends a model; `coli plan`, `coli tune` |
| [Lucebox](https://github.com/Luce-Org/lucebox) | Linux (Docker images for CUDA and ROCm) | HIP (Radeon AI PRO R9700, Ryzen AI MAX+, RX 7900 by a build flag), CUDA (Volta onward, DGX Spark) | listed GGUF models with launch profiles (Qwen3.8 27B and Flash-Next, DeepSeek V4 and V4.1 Flash, Inkling 2 Mini, MOSS-Image) | the busiest experts on the R9700 and, for DeepSeek V4.1 Flash on 128 GB, the rest streamed from the SSD | a launch profile per model, picked from the GPUs it finds; `--target-device auto` |
| [KTransformers](https://github.com/kvcache-ai/ktransformers) | Linux, Windows | CPU (AVX2, AVX-512, AMX), NVIDIA, AMD ROCm, Intel Arc, Ascend | listed families (DeepSeek, Kimi, GLM, Qwen3, MiniMax, Mixtral, ...) | held in RAM (hot experts on the GPU, the rest on the CPU), not streamed | not documented |

[Basalt](https://github.com/jesdga95/basalt), a Strata fork, runs its own `.basalt` packs (NVFP4, MXFP4,
F8) on NVIDIA Blackwell only, with a drafter on by default for each model; experts that do not fit the
card go to RAM, none to the SSD. It is in the speed tables below, not in this one.

## Speeds each reports

Single stream, decode and prefill in tokens per second. The figures come from different quantizations,
contexts, prompts and settings (speculative decoding on or off), and most are self-reported, so they
show orders of magnitude rather than a ranking. BigMoeOnEdge's are the README's, measured as
[benchmarks.md](benchmarks.md) describes.

### Qwen3.6-35B-A3B (21 GB at Q4_K_M)

| Engine | Hardware | Quant | Decode | Prefill | Source |
|---|---|---|---:|---:|---|
| BigMoeOnEdge 0.50 | 24 GB desktop GPU, the whole model on it | Q4_K_M | 156 | 7,492 (4.6k-token prompt) | [bench-data](bench-data/2026-11-25-release-0.50/README.md) |
| colibri 2.2 | RTX PRO 4000 Blackwell 24 GB | UD-Q4_K_M | 104-106 | | [colibri 2.2.0 release](https://github.com/JustVugg/colibri/releases) |
| BigMoeOnEdge 0.50 | 12 GB desktop GPU, 61 GB RAM | Q4_K_M | 99-102 | 3,571 (4.6k) | [bench-data](bench-data/2026-11-25-release-0.50/README.md) |
| colibri 2.2 | Ryzen 7 PRO 8700GE, CPU only | UD-IQ2_XXS | 26-27 | | [colibri 2.2.0 release](https://github.com/JustVugg/colibri/releases) |

The same-machine runs against Strata and Lucebox on this model are [below](#same-machine-same-file).

### Qwen3.8-Flash-Next 125B (larger than the GPU, smaller than GPU + RAM)

| Engine | Hardware | Quant | Decode | Prefill | Source |
|---|---|---|---:|---:|---|
| Basalt (a Strata fork for Blackwell) | RTX 5090 32 GB | Q2_0 | 377-400 | 8,573 (42k-token prompt) | [review, 2026-10-27](https://akitaonrails.com/en/2026/10/27/llm-benchmark-best-open-source-llms-for-home-hardware/) |
| Strata | RTX 5090 32 GB | Q2_0 | 223-259 | 6,158 (42k-token prompt) | same review |
| Strata 0.2.19 | RTX 5090 32 GB | IQ3_S | 162 | | [release notes](https://github.com/Niko1221/Strata/releases) |
| Strata | RTX 4090 24 GB | IQ1_M | 89-106 | ~3,500 (4k-token prompt) | [community report](https://github.com/Niko1221/Strata/issues/2263) |
| Strata | Strix Halo (AMD, ROCm) | Q2_0 | 55-65 | 371 | [review, 2026-10-27](https://akitaonrails.com/en/2026/10/27/llm-benchmark-best-open-source-llms-for-home-hardware/) |
| colibri 2.2 | RTX PRO 4000 Blackwell 24 GB, 62 GB RAM | UD-IQ2_XS / UD-IQ3_XXS | 56-57 / 42 | | [colibri 2.2.0 release](https://github.com/JustVugg/colibri/releases) |
| Strata | DGX Spark 128 GB | not stated | 48.7 | 2,229 | [Strata benchmarks](https://www.stratat.com/en/benchmarks/dgx) |
| BigMoeOnEdge | 24 GB desktop GPU, 96 GB RAM | Q2_0 | 70 | | [README](../README.md#performance) |
| BigMoeOnEdge 0.51.0-exp.1 | GB10 box (DGX Spark class) 128 GB, the model held whole | Q2_0 | 37-40 | 1,205 (4.7k-token prompt) | [bench-data](bench-data/2026-11-29-gb10-strata/README.md); Strata 46-50 and 2,059 on the same box |
| BigMoeOnEdge 0.50 | 12 GB desktop GPU, 61 GB RAM | Q2_0 | 45-51 | 1,372 (4.6k-token prompt) | [bench-data](bench-data/2026-11-25-release-0.50/README.md) |
| BigMoeOnEdge 0.50 | 24 GB desktop GPU, 23 GB RAM (streamed) | Q2_0 | 16-19 | 767 (4.6k) | [bench-data](bench-data/2026-11-25-release-0.50/README.md) |
| BigMoeOnEdge | 16 GB desktop GPU, 32 GB RAM | Q2_0 | 19-21 | | [README](../README.md#performance); Strata 50-66 and llama.cpp 17-19 on the same box ([bench-data](bench-data/2026-10-27-rented-16gb/README.md)) |
| BigMoeOnEdge | two 16 GB desktop GPUs, 60 GB RAM | Q2_0 | 41-48 | | [README](../README.md#performance) |
| BigMoeOnEdge | 8 GB desktop GPU, 31 GB RAM (streamed) | Q2_0 | 16 | | [README](../README.md#performance) |
| BigMoeOnEdge 0.51 | 16 GB Apple-silicon laptop, experts in a cache on the GPU | Q2_0 | 13.6-13.9 | | [CHANGELOG](../CHANGELOG.md#0510---2026-11-30); 7-9 before, streamed to the cores |
| BigMoeOnEdge | 12 GB Android phone | | 2-4 | | [README](../README.md#performance) |

### DeepSeek V4 and V4.1 Flash

| Engine | Hardware | Model | Decode | Prefill | Source |
|---|---|---|---:|---:|---|
| KTransformers + SGLang | 2x RTX 5070 Ti 16 GB, 512 GB RAM (every expert in RAM) | V4.1 Flash, MXFP4 experts | 35-46 | 1,750-1,870 (35k-131k tokens) | [setup repository](https://github.com/05yuki/deepseek-v4.1-flash-1017-ktransformers) |
| KTransformers + SGLang | 1x RTX 5070 Ti 16 GB, 512 GB RAM | V4.1 Flash, MXFP4 experts | 28-32 | 1,050-1,280 | same |
| Lucebox | Radeon AI PRO R9700 + Strix Halo, an SSD (three expert tiers) | V4.1 Flash, ROCmFP2 | 25-26 (code), 17-18 after a 4k prompt | 118-121 (4k) | [Lucebox README](https://github.com/Luce-Org/lucebox) |
| Lucebox | Strix Halo 128 GB, its DSpark drafter | V4 Flash, ROCmFPX mix | 42 (8k), 39 (code, math), 25 (prose) | 320 (8k) | same |
| ds4 | Apple M5 Max 128 GB | V4 Flash, Q2 | 26 | | [overview](https://insiderllm.com/guides/ssd-streaming-moe-engines/) |
| ds4 | DGX Spark 128 GB | V4 Flash, Q2 | 14-18 | ~825 | [ds4 performance notes](https://github.com/antirez/ds4/blob/main/docs/PERFORMANCE.md) |
| Strata (0.2.13 or earlier: V4.1 Flash dropped since) | RTX 5090 32 GB | V4.1 Flash, 2-bit | ~17 | | [review, 2026-10-27](https://akitaonrails.com/en/2026/10/27/llm-benchmark-best-open-source-llms-for-home-hardware/) |
| llama.cpp fork with expert streaming | RTX 5090 32 GB, 126 GB RAM | V4.1 Flash, MXFP4 experts | 5.1 new content, 21 cached | | [discussion #28766](https://github.com/ggml-org/llama.cpp/discussions/28766) |
| Lucebox | Radeon AI PRO R9700 + Ryzen AI MAX+, 192 GB | V4.1 Flash | 54 | | [Lucebox README](https://github.com/Luce-Org/lucebox) |
| colibri 2.2 | RTX PRO 4000 Blackwell 24 GB, 62 GB RAM | V4 Flash UD-IQ1_S | 6 (CUDA), 6.4-6.5 (Vulkan) | | [colibri 2.2.0 release](https://github.com/JustVugg/colibri/releases) |
| colibri | RTX 5080 16 GB, 32 GB RAM, two NVMe | V4 Flash | 1.5-1.6 | | [colibri](https://github.com/JustVugg/colibri) |
| FreeToken-EXL3 ([dsv41-flash-offload](https://github.com/sybil-solutions/dsv41-flash-offload)) | RTX 3090 24 GB, 503 GB RAM (every expert in RAM), 24-core CPU | V4.1 Flash, EXL3 3.0 bpw | 16-21 (one stream) | 690-790 (8k-261k) | [its README](https://github.com/sybil-solutions/dsv41-flash-offload) |
| BigMoeOnEdge 0.57 | RTX 4090 24 GB, 342 GB RAM, 62 threads (every expert in RAM, one layer's on the card) | V4.1 Flash, UD-Q2_K_XL | 17 | 634 (3k), 1,020 (12k) | [README](../README.md#performance); same file and machine: llama.cpp `--fit` 17 decode, 277-324 prefill; `-ngl 999 -cmoe` 19-21 decode, 244-277 prefill |
| BigMoeOnEdge | two 16 GB desktop GPUs, 60 GB RAM (streamed) | V4 Flash, UD-IQ2_M | 5 | | [README](../README.md#performance) |
| BigMoeOnEdge | 12 GB Android phone | V4 Flash | 1 | | [README](../README.md#performance) |

### Larger still (GLM-5.2 744B and up)

| Engine | Hardware | Model | Decode | Source |
|---|---|---|---:|---|
| pulsar | two 16 GB GPUs | GLM-5.2 / Hy3 295B | ~2 / ~7 | [project listing](https://trendshift.io/repositories/82195) |
| llama.cpp PR with expert streaming | | GLM-5.2 | 1.8-2.2 | [PR #25294](https://github.com/ggml-org/llama.cpp/pull/25294) |
| colibri | six RTX 5090 (every expert in VRAM) / a 25 GB laptop | GLM-5.2 | 6-9 / 0.05-0.1 | [colibri](https://github.com/JustVugg/colibri) |
| pulsar | DGX Spark 128 GB (streamed from its NVMe) | GLM-5.2 UD-IQ2_XXS 211 GB / Kimi K3 UD-IQ1_S 635 GB | 2.1 / 0.7 | [review, Classmethod](https://dev.classmethod.jp/en/articles/dgx-spark-pulsar-ssd-expert-streaming/) |

## Same machine, same file

### Qwen4-35B-A3B against Strata, five NVIDIA cards (2026-12-04)

The same Unsloth UD-IQ3_XXS file (28.7 GB) on each rented box, the same client and prompts, decode in
tokens per second, prose / code ([bench-data](bench-data/2026-12-06-rented-qwen4/README.md)).
BigMoeOnEdge 0.52.0 with `--auto`; Strata through `strata launch` on the same file, whose GGUF path
drafts with n-grams even with drafting off.

| Card | BigMoeOnEdge | Strata |
|---|---:|---:|
| RTX 5090 32 GB | 239 / 307 | **297 / 328** |
| RTX 4090 24 GB | 168 / 225 | **225 / 256** |
| RTX 3090 24 GB | 126 / 166 | **166 / 188** |
| RTX 5070 Ti 16 GB | 114 / 111 | **169 / 191** |
| RTX 3060 12 GB | 55 / 55 | **78 / 87** |

On the 3060 and the 5070 Ti the plan left this engine's multi-token-prediction head off; pinned
`--mtp` gave 66 / 85 and 113 / 150.

### Earlier runs

Measured here, both engines on one rented 24 GB card (RTX 3090 class, 62 GB of RAM), the same GGUF,
client and prompts, decode in tokens per second
([bench-data](bench-data/2026-11-11-same-card-lucebox/README.md)). BigMoeOnEdge is the 0.41.2
release with `--auto`, its second load. Lucebox gets two rows per model: lossless (`--spark`, PFlash
off, no drafter) and its published RTX 3090 recipe; the better of the two is shown.

| Model, card | BigMoeOnEdge | Lucebox |
|---|---|---|
| Qwen3.6-35B-A3B Q4_K_M, whole card | **154**; 28.6k-token prompt: first token in **4.7 s**, then **124** | 123; 37 s, then 102 |
| same, 12 GiB of the card free | 67 prose, **59** code; **9.2 s**, then 56 | **69** prose, 42 code; 74 s, then **77** |
| Laguna XS 2.1 33B Q4_K_M, whole card | **93**; 28.6k prompt **17 s**, then 40 | 84-86 (its README: ~100); 28.6k prompt refused |
| Gemma 4 26B-A4B Q4_K_M, whole card | 114; 28.6k prompt **8.8 s**, then 66 | **131**; **288** code with its DFlash drafter; 28.6k prompt refused |

Lucebox decodes Gemma 4 faster without a drafter, and its drafters are trained per model and
verified by the target, so on a model it ships one for the decode of predictable text (code) is more
than twice this engine's. This engine's draft-model support (#534) is not released yet. An earlier
run on another 3090 box with the 0.41.0 release candidate is in
[bench-data/2026-11-10-same-card-lucebox](bench-data/2026-11-10-same-card-lucebox/README.md).

On a 12 GB card (RTX 3060 class, a 15-core quota of a Zen 2 server CPU, 47 GB of RAM), with Strata,
the same file (Qwen3.6-35B-A3B UD-Q4_K_XL with its MTP head), client and prompts, 256 tokens
([bench-data](bench-data/2026-11-13-same-card-strata-12gb/README.md)). BigMoeOnEdge is the 0.42.0
release with `--auto`; Strata 0.2.13.1 through its own launcher, its default and lossless.

| Model, card | BigMoeOnEdge | Strata |
|---|---|---|
| Qwen3.6-35B-A3B UD-Q4_K_XL, 12 GB card | **40-44**; **57-65** with `--mtp`; first token 0.6-0.9 s | 28-36 (default), 34-35 (lossless); first token **0.33-0.56 s** |

Strata publishes 58.5-59.7 tok/s for this card and file, on a 20-thread machine; it computes most of
these experts on the CPU, which this box's 15-core Zen 2 quota and DDR4 hold back.

On a GB10 box (DGX Spark class, 20 Arm cores, 128 GB of memory the CPU and the GPU share), with
Strata, the same file (Qwen3.8-Flash-Next Q2_0, 62 GB, held whole), a 16384 context, the same client
and prompts, 256 tokens ([bench-data](bench-data/2026-11-29-gb10-strata/README.md)). BigMoeOnEdge is
the v0.51.0-exp.1 pre-release (aarch64 CLI and CUDA pack) with `--auto`, which placed every layer on
the GPU; Strata 0.2.23, lossless and its default (drafting off on this box in both).

| Model, box | BigMoeOnEdge | Strata |
|---|---|---|
| Qwen3.8-Flash-Next Q2_0, GB10 128 GB | 37-40; 4.7k-token prompt: first token in 3.9 s (1,205 tok/s), then 37 | **46-50**; **2.3 s (2,059 tok/s)**, then **50** |

On an 8 GB card (RTX 3070 class, a 6-core desktop CPU, 31 GB of RAM), with Strata and colibri, a
16384 context, the same client and prompts, 512 tokens
([bench-data](bench-data/2026-11-14-rented-0.43/README.md)). BigMoeOnEdge is the 0.43.0 release with
`--auto`; Strata 0.2.13.1, lossless, on its own file (UD-Q4_K_XL with its MTP layer); colibri with
`--gpu auto` on the UD-Q4_K_M.

| Model, card | BigMoeOnEdge | Strata | colibri |
|---|---|---|---|
| Qwen3.6-35B-A3B, 8 GB card | **33-37** at a 16k context; 4.7k-token prompt: first token in **5.3 s** (873 tok/s), then 33 | did not start at 16k (buffers past the card's free memory); at 8k 35, first token 14.5 s (319 tok/s), then 31 | 21-25; first token 113 s, then 28 |

## Reading the tables

- Where the model fits between the GPU and RAM, the engines written for a few GPUs lead on
  Qwen3.8-Flash-Next: Strata and Basalt decode two to four times faster than BigMoeOnEdge on a 4090 or
  5090, and prefill long prompts several times faster. Where it fits whole in the memory a GB10 box's CPU and GPU
  share, Strata decodes it 20-30% faster on one box and reads a 4.7k-token prompt 1.7 times faster. On Qwen3.6-35B-A3B on a 12 GB card the order is
  the other way on one box: 40-44 tok/s (57-65 with `--mtp`) against Strata's 28-36, measured on a
  server CPU that holds back Strata's CPU-side experts. They compute the experts the GPU does not hold on the CPU, in parallel with
  the GPU; this engine uploads them to the GPU's cache instead. Closing that gap is on the
  [roadmap](roadmap.md).
- Where the model has to stream from flash, every engine is in the single digits and the drive sets
  the pace. KTransformers' tens of tokens per second on DeepSeek V4.1 come from holding every expert
  in 512 GB of RAM.
- Of these engines, BigMoeOnEdge and llama.cpp are the ones that run on phones, and only
  BigMoeOnEdge streams a model larger than the phone's memory with an expert cache there. It is also
  the one that sets every setting from measurements of the machine and of the model's own layers and
  routing, and says why for each.
