# Documentation

Start with [architecture.md](architecture.md) for the layer map, or [moe-streaming.md](moe-streaming.md)
for the idea the project is built on.

## Understanding the design

| Doc | What it answers |
|---|---|
| [architecture.md](architecture.md) | How the layers fit together, and why llama.cpp is not forked. |
| [moe-streaming.md](moe-streaming.md) | Why streaming experts from flash makes a >RAM model run at all. |
| [seam.md](seam.md) | The exact contract with llama.cpp's public API, and how to upgrade the submodule. |
| [platforms.md](platforms.md) | What runs on each operating system and backend, how far each has been taken, and what each still owes. |
| [backends.md](backends.md) | Every compute backend the pinned llama.cpp carries, which of them this engine has actually run on, and what each use of a device asks of one. |
| [limitations.md](limitations.md) | What this does not do, what it cannot do, and the prior art it builds on. |
| [model-architecture-trends.md](model-architecture-trends.md) | Where MoE model architecture is going (small experts, light attention, token-addressed tables, routers that run early), what the literature measured against this engine, and what to build next. |
| [roadmap.md](roadmap.md) | Where the project is going as a product, in order; then the research themes, with what was measured and what was refuted. |

## Using and extending it

| Doc | What it answers |
|---|---|
| [application-framework.md](application-framework.md) | Why `bmoe-server` is the application framework every UI is a client of, and what a client may and may not do. |
| [field-reports.md](field-reports.md) | Problems people reported from their own machines: how to recognise each, its cause, the version that fixes it, and what to do before it. |
| [screens.md](screens.md) | The screens every UI shows (conversations, models, plan, skills, tasks, connected apps, settings, metrics, first run), specified once. |
| [design.md](design.md) | The one visual language every UI uses. |
| [which-models-stream.md](which-models-stream.md) | Which models stream: the rule read from the file, what is refused and why, what stays resident. |
| [telemetry.md](telemetry.md) | The `BMOE_*` line protocol and CSV schema — the integration contract. |
| [server-api.md](server-api.md) | The desktop server's HTTP API: settings from the parameter table, OpenAI-compatible chat, live events, models and the plan. |
| [decision-tree.md](decision-tree.md) | Every decision the code makes, from the command line to one MoE layer of one token, as a tree held to the code; the node a change touches, and how to keep it true. |
| [session.md](session.md) | Session lifecycle, KV prefix reuse, cancellation. |
| [decide.md](decide.md) | `--decide`: picking one of a list of choices from a single prefill, with no decode, and keeping the state after a shared prefix between calls. |
| [settings.md](settings.md) | Every streaming setting: the flag, its values and what it does. |
| [hardware-planning.md](hardware-planning.md) | `--auto`: how the engine sizes a run to this machine and this model, the fact behind each choice, and what is still unmeasured. |
| [measured-planning.md](measured-planning.md) | Where `--auto` goes next: safety stays accounted, speed is measured on the model's own routing and tensors, and what that removes. A design, not yet built. |
| [cache-sizing.md](cache-sizing.md) | `--cache-mb auto`, the cache ceiling, and dense warm-up. |
| [prefetch.md](prefetch.md) | `--prefetch K`: the design and why it cannot change output (with the lossy knobs off). |
| [expert-dropping.md](expert-dropping.md) | `--drop-cold-experts F`: spending quality only where it buys a flash read, and why a cache-dependent setting's output is not reproducible. |
| [row-gathered-tables.md](row-gathered-tables.md) | `--row-stream`: serving a dense table the graph only gathers rows from out of flash, and how the engine decides which tables those are without naming one. |
| [cache-aware-substitution.md](cache-aware-substitution.md) | `--expert-substitute L`: re-ranking a routing toward the experts already in the cache, the paper it comes from, and why a wide scoring batch cannot price it. |
| [mtp.md](mtp.md) | `--mtp`: drafting with the model's own MTP head and verifying a whole group per decode — lossless by construction, and why a wider decode can lose in the streamed regime. |
| [ngram.md](ngram.md) | `--ngram`: drafting from text that repeats, with no head and no draft decode — and why a source that abstains costs exactly an unspeculated step. |
| [drafter.md](drafter.md) | `--drafter`: drafting with a draft model trained for this one (a block-diffusion drafter proposes a whole block per pass), its kind read from the file's header by llama.cpp's own driver, so the engine names none. |
| [expert-prediction.md](expert-prediction.md) | `--predict-log`: how much of a routing can be known a layer early, measured against the predictor `--prefetch` already bets on — and why a good score still would not mean a faster decode. |
| [route-ahead.md](route-ahead.md) | `--route-ahead N`: committing the routing to the N-layers-early prediction, so a prefetch of it can never miss — and what that costs in quality (experimental, lossy). |
| [npu-windows.md](npu-windows.md) | The Hexagon NPU on a Snapdragon laptop: the `-npu` Windows ARM64 archive, the one-time setup it needs (test-signing, trusting the release's certificate), what that changes and how to undo it. |
| [npu-prefill.md](npu-prefill.md) | `--prefill-device`: prefill on the NPU and decode on the CPU, a model larger than RAM fed to the NPU two layers at a time, and why decode stays on the CPU. |
| [android-memory.md](android-memory.md) | What reclaims the engine's memory on a phone, which levers exist (almost none), and why the cache hit rate is what the kernel judges you by. |
| [pressure.md](pressure.md) | Cache policy under memory pressure: why an unaffordable budget starts a reclaim war, why the adaptive governor was retired, and what the fixed `--cache-mb` / `--dense-weights` levers do. |

## Measurements

| Doc | What it answers |
|---|---|
| [benchmarks.md](benchmarks.md) | Measured results per model on Android, with device-pressure numbers. |
| [benchmarks-gpt-oss.md](benchmarks-gpt-oss.md) | gpt-oss-120b: a 58 GB model at 5.2× device RAM, and what it costs. |
| [benchmark-method.md](benchmark-method.md) | How to measure this engine on any machine: what each knob does, when to move it, and the rules that keep a matrix honest. |
| [comparison.md](comparison.md) | Other engines that run MoE models larger than a GPU: what each runs on, and the speeds each reports, with sources. |
| [releasing.md](releasing.md) | How a release goes out: tag, CI builds into a draft, a person publishes it whole; the GPU-module cache check before tagging. |
| [community-benchmarks.md](community-benchmarks.md) | Results on hardware we do not own, the one-command protocol (`scripts/bench-report.sh`), and how to submit a row. |
| [warmup-analysis.md](warmup-analysis.md) | Why first tokens are slow, and the two regimes behind it. |
| [bench-data/](bench-data/) | Raw per-run CSVs and session notes. A dated archive — see its README. |

Every benchmark figure in these docs is measured on the hardware named beside it. If you
re-measure, update [benchmark-method.md](benchmark-method.md) and the affected table together.
