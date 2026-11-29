# BigMoeOnEdge 0.51.0-exp.1 and Strata on one GB10 box (2026-11-29)

The first run of this engine on a GB10 (DGX Spark class) box, and the first run of the aarch64 CUDA
pack. One rented machine for both engines:
- an NVIDIA GB10, CUDA 13.0 driver;
- 20 Arm cores;
- 128 GB of memory shared by the CPU and the GPU, about 119 GB of it available to a process;
- a local NVMe drive;
- Ubuntu 24.04.

Both engines used the same GGUF, the same OpenAI-compatible client and the same prompts:
- **Model:** Qwen3.8-Flash-Next **Q2_0** (ISTA-DASLab's `Qwen3.8-Flash-Next-GSQ-RCO-GGUF`, 62 GB in
  two files).
- **Client:** `/v1/chat/completions`, streamed, greedy, a 16384 context.
- **Prompts:** two short ones ("a", 92 tokens, and "code", 72) answered with 256 tokens, and one
  4663-token prompt answered with up to 256.

The page cache was dropped before every load. Decode is timed from the first streamed token to the
last; prefill is the prompt's tokens over the time to the first token. One repetition per row.

- **BigMoeOnEdge**: the v0.51.0-exp.1 pre-release, its `linux-aarch64` CLI archive with the
  `linux-aarch64` CUDA pack extracted into it, `bmoe-server --auto --ctx-size 16384 -m <model>`.
  There were two loads on one data dir: the second plans from the first's record.
- **Strata**: 0.2.23 (engine 0.1.70) through its own launcher,
  `strata launch --family qwen --model q2_0 --model-path <dir> --context 16384 --vision off`. It ran
  twice:
  - lossless, with `--mtp off --drafting off`;
  - its default, where its plan also left drafting off on this box.

Decode and prefill in tokens per second, in the order run:

| Engine | "a" decode | "code" decode | 4663-token prompt: prefill, first token | then decode |
|---|---:|---:|---:|---:|
| BigMoeOnEdge, load 1 | 40.4 | 40.2 | | |
| BigMoeOnEdge, load 2 | 36.8 | 38.5 | 1,205, 3.87 s | 37.2 |
| Strata, lossless | **48.5** | **45.6** | **2,059, 2.26 s** | **50.1** |
| Strata, default | 48.4 | 45.6 | 2,071, 2.25 s | 49.6 |

Strata's own figure for DGX Spark on this model is 48.7 tok/s decode and 2,229 prefill
([its benchmark page](https://www.stratat.com/en/benchmarks/dgx), snapshot 2026-10-07, the quant not
stated). On this box and this file it reproduces. Strata decodes 20-30% faster than this engine here,
and it reads a 4.7k-token prompt 1.7 times faster.

## What `--auto` chose

The plan is in `fn-bmoe-1-plan.json` and `fn-bmoe-2-plan.json`.

- **Regime `fits`:** the 62 GB model is held whole, and streaming is declined.
- **Shared-device placement:** every layer runs on CUDA0. The GPU reads this same memory, so the
  capacity fitter's answer is set aside and a measurement decides the side. The first load timed it:
  40.9 tok/s with every layer on CUDA0, the median of 7 windows.
- **Threads:** 16. The knob trial on load 1 tried 10, which brought no win (25 ms/token against 24),
  and kept 16.
- **Batch width:** 16384 tokens, so a prompt as long as the context runs in one pass.
- **No drafter armed:** no MTP head and no draft model, on either load.

## Notes

- **Load 2 decoded 5-9% slower than load 1** (36.8-38.5 against 40.2-40.4), with the same placement
  and thread count. The only difference in the plan is that load 1 ran the knob trial. With one
  repetition per row, this is not resolved. Read the two loads as a range.
- **A `bmoe-cli --auto --plan` run that saw only the CPU is not in this directory.** It ran 10 s before
  the CUDA pack had finished extracting into the CLI's folder, a race in the harness: the archive's
  first extraction had found the pack still downloading. So the folder held only the CPU modules, and
  the plan was right for what it found ("0 layers on devices"). Every load after it, the server's and
  others, loaded `libggml-cuda.so` from the same folder and placed every layer on CUDA0. The CLI and
  the server load backends through the same function, from the executable's folder.
- The GPU's memory reads "N/A" in `nvidia-smi` on GB10, so the per-row device memory is not recorded.

## Not tried here

- **A model larger than this box's memory**, for example GLM-4.7 UD-Q2_K_XL at 135 GB.
- **Contexts beyond 16384.**
- **A draft model for Flash-Next.**
- **The 0.50.1 release on the same box.**

## Files

- **Client timings, BigMoeOnEdge:** `fn-bmoe-*-r1.json` and `fn-bmoe-2-4k.json`.
- **Client timings, Strata:** `st-fn-*-r1.json` and `st-fn-*-4k.json`.
- **All rows, one line each:** `summary.txt`.
- **BigMoeOnEdge's plan per load:** `fn-bmoe-*-plan.json`, from `GET /api/plan`.
- **Strata's launch plans:** `st-fn-*-plan.txt`.
