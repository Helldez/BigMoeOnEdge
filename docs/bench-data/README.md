# Benchmark data archive

Raw per-run CSVs and the session notes written alongside them, one directory per measurement
session. Each directory is a **historical record of the build it was captured on**, kept for
provenance so the tables in [../benchmarks.md](../benchmarks.md) can be traced back to data.

**These files are not maintained.** They are not corrected when the code moves on, and a
recommendation inside one is only valid for the build it was measured against. Read the
maintained docs for current guidance; read these to check where a number came from.

| Session | Captured against | Note |
|---|---|---|
| `2026-07-12/` | baseline cache/lane sweep | Feeds the cache-and-lanes tables in `benchmarks.md`. |
| `2026-07-12-pr23/` | temporal prefetch + speculative gating | **Speculative gating no longer exists** — it was removed to restore the modular seam. The `--spec-gate` rows and the advice about it describe a flag the CLI no longer accepts. |
| `2026-07-13/` | adaptive cache budget | Source of the capped-auto recipe numbers. |
| `2026-07-14/` | per-token warm-up | Feeds `warmup-analysis.md`. |
| `2026-07-14-warmup/` | dense warm-up A/B | Feeds `cache-sizing.md` and `warmup-analysis.md`. |
| `2026-07-15-route-trace/` | first `--route-trace` capture (Qwen / Gemma / gpt-oss) | Routing data, not throughput: every run had the trace **on**, so its `tok/s` are not comparable with `benchmarks.md` and must not feed those tables. |
| `2026-07-17/` | all-O_DIRECT dense weights (`--dense-weights anon`) | Source of the gpt-oss steady-state numbers. **Several cells are contaminated by run order** (a fixed cooldown does not reach baseline) — `NOTES.md` marks exactly which, and which claims survive. Do not read a top-k or lane claim out of it. |
| `2026-07-20-cache-replay/` | offline replay of the route traces through hypothetical cache policies | Answers whether a low hit rate is the policy or the working set; feeds `cache-sizing.md` and `prefetch.md`. No device time. |
| `2026-07-20-sidecar/` | contiguous per-expert sidecar file | **Refuted** at engine level; the implementation survives at tag `expert-sidecar-refuted`. |
| `2026-07-21-pinned-dense-ab/` | `--dense-weights ahwb` vs `anon` | Source of the pinned-dense numbers in `settings.md` and `android-memory.md`. |
| `2026-07-21-pinned-memory/` | bandwidth of a locked `AHardwareBuffer` | A gate, not a win: pinned memory reads at anonymous-memory speed. |
| `2026-07-22-drop-cold-experts/` | `--drop-cold-experts` throughput A/B | Source of the throughput tables in `expert-dropping.md`. |
| `2026-07-22-drop-quality/` | `--drop-cold-experts` on GSM8K | 15 questions: rules out a large quality regression, not a small one. |
| `2026-07-24-desktop-qwen36/` | desktop (x86 laptop) streaming, Qwen3.6-35B at ~1.5× RAM | Source of the README Desktop table. Decode is DRAM-bandwidth-bound there, the opposite of the phone; round 1 carries a documented `--cache-mb auto` confound that round 2 (fixed cache) resolves. |
| `2026-08-26-cache-aware-substitution/` | desktop streaming, Qwen3.6-35B, `--expert-substitute` at 0 / 0.15 / 0.30 / 0.60 | Source of the tables in `cache-aware-substitution.md`. Perplexity is token-by-token (`--ppl-step`); the one-batch cells are kept as the record of why that mode exists, and must not be read as the policy's cost. |
| `2026-08-29-mmap-serialisation/` | the model file's mapping serialising reads (desktop) | Source of `--release-mmap` in `settings.md`. |
| `2026-09-29-prefill-routed/` | routed expert arena with the NPU prefill (phone) | Source of `npu-prefill.md`. |
| `2026-10-26-rented-gpu/` | 0.37.0-0.37.1 on rented 24 GB and 12 GB cards | The measured-planning stack on a discrete card: whole layers against the device cache of the experts, and the regimes it was written for. Linked from `benchmarks.md`. |
| `2026-10-27-rented-16gb/` | a rented 16 GB card with 30 GiB of RAM, the same file through bmoe, llama.cpp and Strata | The class of a home PC with a mid-range card: experts streamed from the drive, the card holding the dense part and a cache of experts. |
| `2026-10-28-rented-96gb/` | DeepSeek V4.1 Flash with its native MXFP4 experts on a rented 96 GB card | A model that fits neither the card nor the RAM. |
| `2026-10-28-rented-rocm/` | 0.38.0 built with `GGML_HIP` on a rented 192 GB AMD card, Qwen3.8-Flash-Next resident, against llama.cpp's `llama-completion` | The first ROCm run, and what the engine costs over llama.cpp when nothing streams. |
| `2026-11-07-agent-pagoda/` | 0.40.1 release archive, `bmoe-server` + opencode, one prompt, 16 GB Apple-silicon laptop | An end-to-end agent session (KV reuse across turns, the plan, the knob trial), not a decode benchmark. Source of the agent paragraph in `benchmarks.md`. |
| `2026-11-09-graph-width/` | #523 on rented 12, 16 and 24 GB cards, `bmoe-server` at a 16384 context; #505 beside it on the 16 GB card | The graph width priced against device memory: the 12 GB card's missing device cache (13 to 33-36 tok/s), no regression and a whole-model fit on the 24 GB card, and #505 + #523 merged on a streamed 16 GB card. Its page-cache note is why a back-to-back A/B there drops the file's cache first (#418). |
| `2026-11-09-rented-12gb-cuda-pack/` | 0.40.2 release archive, 12 GB card (RTX 3060 class), Qwen3.8-Flash-Next IQ3_S, with and without the CUDA pack | Why a user saw 3 tok/s: CUDA not loaded. The pack extracted next to the archive's folder is not loaded. Source of the 12 GB IQ3_S paragraph in `benchmarks.md`. |
| `2026-11-10-glm-two-cards/` | #524, #525, #526 on two rented 24 GB cards, GLM-4.5-Air and GLM-4.7 | The device tier and the graph width decided across loads, and a device judged against the exact result: GLM-4.7 3.15 to 6.2 tok/s, GLM-4.5-Air 14.2 to 20.7. Raw plans, records and client timings. |
| `2026-11-10-zero-layer-width/` | #531 on a rented 24 GB card with 12 GiB free, Qwen3.6-35B-A3B Q4_K_M, `bmoe-server` at a 40960 context | A graph as wide as the context left no layer on the card (12.5 tok/s, 13 min to the first token of a 28.6k prompt); narrowed to 10240, all 41 layers and a 5.2 GiB cache: 75-81 tok/s, 8.4 s. |
| `2026-11-10-same-card-lucebox/` | 0.41.0 release candidate and Lucebox on one rented 24 GB card, the same GGUF, client and prompts | Qwen3.6-35B-A3B whole card 135 against 108 tok/s, at 12 GiB free 75-81 against 51-76; Gemma 4 26B-A4B prose 107-115 against 106-109. Source of the "Same machine, same file" section of `comparison.md`. |
| `2026-11-11-same-card-lucebox/` | 0.41.2 and Lucebox on one rented 24 GB card | The same comparison as `2026-11-10-same-card-lucebox/`, on the 0.41.2 release. |
| `2026-11-13-same-card-strata-12gb/` | 0.42.0 and Strata on one rented 12 GB card | Both engines on the same machine, file and prompts. |
| `2026-11-14-rented-0.43/` | the 0.43.0 release archive and its CUDA pack on a rented 8 GB card and on two 16 GB cards | Release runs on the two machine shapes the planner's load-2 fixes came from. |
| `2026-11-18-rented-0.45/` | 0.45.0 release and #646 on rented 8, 12 and 24 GB cards against Strata 0.2.15, Qwen3.6-35B-A3B (UD-Q4_K_M and UD-Q4_K_XL) and Qwen3.8-Flash-Next Q2_0 | Qwen3.6 ahead of Strata on every card (24 GB: 151 against 121 tok/s, 197-224 with `--mtp`); Flash-Next behind (24 GB: 70 against 102). The faults #646 fixes: a model filling a 24 GB card did not load, a whole fit one halving away was missed, the experts' host copy was refused. Also the #631 CUDA pack against the release's. |
| `2026-11-25-release-0.50/` | 0.47.2 and 0.50.0 release archives with their CUDA packs on a rented 12 GB and 24 GB card, `bmoe-server --auto` | The release check: no regression. Qwen3.6-35B-A3B 99-101 tok/s with a GPU cache on 12 GB and 155 whole on 24 GB; Flash-Next 44-50 from RAM on 12 GB and 16-18 streamed on 24 GB with 23 GB of RAM. Source of the README's 0.50 rows. |
| `2026-11-29-gb10-strata/` | v0.51.0-exp.1 aarch64 CLI + CUDA pack and Strata 0.2.23 on one rented GB10 box (DGX Spark class, 128 GB shared memory), Qwen3.8-Flash-Next Q2_0, `bmoe-server --auto` at a 16384 context | The first GB10 run: the model held whole on CUDA0, 37-40 tok/s and 1,205 prefill (4.7k prompt) against Strata's 46-50 and 2,059. Source of the GB10 rows in `comparison.md`. |
| `2026-11-30-ngram-resident/` | the 0.50.1 debug build on a 16 GB v85 phone, Qwen3-8B Q4_K_M resident on the NPU | `--ngram` where its cost is absent: nothing is streamed, so the widened verify batch is DSP work rather than flash reads. Copy prompt 12.9 to 43.0 tok/s at draft 8 (19/19 accepted), prose 13.5 against 14.3 and drafting on 3 of 42 steps. Fills in the resident half of the verdict in `ngram.md`. |
| `2026-12-06-rented-qwen4/` | 0.52.0, 0.52.3 (built from its tag) and the 0.53.0 archive on rented NVIDIA boxes (GTX 1650 to RTX 5090, one or two cards), Qwen4-35B-A3B UD-IQ3_XXS and Inkling 2 Mini IQ4_NL, `bmoe-server --auto`; Strata on five of them | Source of the README's Qwen4 and Inkling rows and the Qwen4 same-machine table in `comparison.md`: Strata ahead on every card (5090: 239-307 against 297-328). |
