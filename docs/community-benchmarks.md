# Community benchmarks

Every number in the README came from two machines: one phone, one Windows laptop. The engine runs
unmodified on any Linux or macOS box with a fast drive, and this page exists to answer one
question: **what does expert streaming do on hardware we do not own?**

Ten minutes and a machine is all it takes. Run the protocol, open a
[benchmark report](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml),
and the row lands in the [table below](#results) with your GitHub handle. You do not need to know
the code, and you do not pick any settings: the protocol is `--auto`, so the engine picks them for
your machine and rows compare.

## Start here

**Which model?** Any model llama.cpp loads, any quantization. The table is about expert streaming, so a MoE
([which-models-stream.md](which-models-stream.md)) larger than your RAM is the interesting case; one that fits,
or a dense model, is measured the same way, and there `--auto` runs it without streaming (on your GPU, with a
backend for it). No model yet? The [catalog table](#models-that-line-up-with-the-readme) lists what the app ships.

**Two ways to measure,** one script. It needs Python 3.8 or newer and nothing else, on Linux, macOS and Windows.

| | Command | Use it for |
|---|---|---|
| The protocol | `scripts/bench-report.py model.gguf` | a row for the table: `bmoe-cli --auto`, no settings |
| What the app does | `scripts/bench-report.py --app` | an issue about the speed you see: the model you have open, with your settings |

### PC or laptop: Linux, macOS, Windows

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
scripts/bench-report.sh /path/to/model.gguf
```

On Windows, from PowerShell or a command prompt: `py scripts\bench-report.py C:\path\to\model.gguf`
(`bench-report.sh` is the same script, for a shell).

It records your CPU, RAM, drive and devices, runs the model with `--auto` (see [the protocol](#the-protocol)) and
prints the tables, the plan each run chose and what it predicted against what it measured. Paste all of it; the
same text is saved in `.bench-report/`. Done.

- **Which `bmoe-cli`?** The one `BMOE_CLI` names, else the checkout's build, else an installed one, else, on Linux
  and macOS, it builds one. Every release attaches prebuilt ones; the script says which it used.
- **A GPU in the box?** `--auto` uses it only if the binary has its backend. The release
  archives carry Vulkan on Linux and Windows and Metal on macOS. For an NVIDIA card, the CUDA pack the app
  installed is used by a `bmoe-cli` of the same release. Without the app, download
  `bmoe-pack-cuda-<tag>-<target>` from the same release and extract it **inside** the archive's folder, next to
  `bmoe-cli`. Extracted next to that folder, it is not loaded and the run stays on another backend or the CPU. A
  build of your own with `-DGGML_CUDA=ON` puts the module there by itself. The report names the devices found.
- **Binary will not start?** The archives carry one CPU module per instruction-set tier and pick the
  best one this machine runs, so no particular CPU is assumed. The Linux aarch64 archive needs
  glibc 2.38 or newer (Ubuntu 24.04); the x86_64 one runs from Ubuntu 22.04. Remove the archive's
  `bmoe-cli` from `BMOE_CLI` and PATH, and the script builds from source.

### The app, or a server, as you set it

Load the model the way you want it measured, then:

```bash
scripts/bench-report.py --app                                    # the desktop app or bmoe-server on this computer
scripts/bench-report.py --app http://192.168.1.20:8765 --api-key KEY   # one on another device
```

It changes no setting and loads nothing. It sends three messages, two short and one of about 3000 tokens, and
reports the speeds the app shows, the settings you set by hand and the plan the model was loaded with. The messages
do not appear in your chats, but they take the model's context: the next message in an open chat reads it from the
start once. Anything else using the server meanwhile slows the numbers.

The app must be listening where the script looks: `http://127.0.0.1:8765` unless you changed the port. For a
phone, turn on **Serve on the network** in its settings and pass the address and key it shows. An address on the
network is not encrypted, so use it on one you trust.

### Android phone

- **Easy path:** install the release APK, load a model from its catalog, and either measure it from a computer
  ([above](#the-app-or-a-server-as-you-set-it)) or generate at least 256
  tokens and screenshot the telemetry panel. Check two settings first, or the row is measuring
  something else: **Auto-plan On** (the Plan screen; on by default where the planner is built in)
  and **cold-expert dropping Off** (it defaults to 75 %, which is a lossy speedup).
- **Exact path** (comparable with the PC rows): push `bmoe-cli` and run it over adb, see
  [On a phone](#on-a-phone).

Either way the app cannot measure your drive's raw read rate, so a phone row leaves that column
empty unless you run the storage probe yourself.

### Apple hardware

| | Status |
|---|---|
| **Mac**, Apple silicon or Intel | Works. A direct request is served with `F_NOCACHE` (Apple's uncached-descriptor mode — a caching hint, not Linux `O_DIRECT`: no alignment, no DMA promise), and `o_direct` reports what the open actually achieved. Uncached reads can sit below the buffered rate on the same drive, so a Mac row's flash column may read slower than the storage probe suggests; that is the honest number, not a malfunction. A 64 or 128 GB Mac is still a row we want. |
| **iPhone, iPad** | iOS does not run command-line binaries, so [`examples/ios`](../examples/ios) builds `bmoe-cli` into a harness app you sign and sideload yourself. It has run a 35B on a real iPhone ([#235](https://github.com/Helldez/BigMoeOnEdge/issues/235)); a row from yours is welcome, run with `--auto --plan-explain` and with the plan it printed. |

### What happens to your row

- It lands in the [results table](#results) with your handle.
- Phone rows name the device *class*, never the model, so nothing identifying gets published.
- A slow number is as useful as a fast one. A DRAM-less SSD or a PCIe x1 slot is a result, often
  the most informative kind.

## The protocol

`--auto` and nothing else, 256 greedy tokens, the same prompt as every README table
(`--plan-explain` only prints the plan it runs). That is what the engine does on *this* machine:
the planner hands what fits to the GPUs the build carries, keeps a model that fits in RAM resident
without streaming, and streams only the experts left over. It is the row to compare with other
engines on the same hardware.

The context is 16384 tokens, the one the server opens a model with. `bmoe-cli` alone defaults to 2048, and rows
measured before this was set (0.61.0 and earlier) used that: the smaller context leaves more memory for the cache or
for layers on a card. The report has it as a column.

The script loads the model up to four times. Twice because the planner learns between the two
([measured-planning.md](measured-planning.md)). The first load records what the model routed and
measures the lossless knobs (threads, `--overlap`) on its first answer; the second plans on that
record: the cache priced on the model's own hit curve, the knobs at their measured verdict. The
second is the plan the app and the server run from their second load on, so **the second run is the
row for the table**; the first says what a cold planner predicted, and the `plan: predicted ...
measured ...` line under each run is the planner's error on your machine, which is the other thing a
row is for. The third run is the second with `--overlap` pinned: overlap changes no output, the
planner arms it only when its trial measured it 10% faster, and this row says what that margin left
on your machine; it sits beside the table row, labelled, like any lossless-knob row. It is skipped where nothing
streams, since overlap acts on streamed reads. The fourth is the second again on a prompt of about 3000 tokens: the
protocol's own prompt is some 30 tokens, too short to time how fast a prompt is read. The record lives
under the script's output folder (`--routing-dir`) and is cleared at each invocation, so a first
load is always a first load. The script waits between the runs: the
kernel returns a process's locked memory in the seconds after it exits, and a plan made before that
sees a machine with gigabytes less than it has (on a 16 GB laptop, 3.4 GB available against 11 GB a
minute later) and sizes a cache half the right one. When the second plan still saw much less memory
than the first, the output says so under the table: run again with a longer `BENCH_SETTLE`.

Settings are not part of the protocol: `--auto` chooses threads, cache, read lanes and device
placement from what it measures, and the plan in the report says what it chose. A row with
settings forced by hand measures those settings, not the machine, and does not go in the table.

Override with an environment variable, and say so in the issue:

| Variable | Default | Change it if |
|---|---|---|
| `N_PREDICT` | 256 | never below 256, the cache is still warming |
| `BENCH_RUNS` | 4 | 3 skips the long prompt; 2 also the `--overlap` row; 1 reports the first load alone (a model so large that one run is what the machine affords) |
| `BENCH_SETTLE` | 30 | seconds between the runs; raise it when the note under the table says the second plan saw less memory than the first |

Flags after the model path reach `bmoe-cli` verbatim, and the report names them. For a row, only the ones that
change the model, not the engine (`--think` to measure a reasoning run, `--n-expert-used 6` for a turbo top-k row,
which is lossy and sits *next to* the default row). For an issue about settings, pass those settings, for example
a long context with a smaller cache type:

```bash
scripts/bench-report.sh model.gguf -c 131072 -ctk q4_0 -ctv q4_0 --ubatch 1024
```

To understand what the plan chose, see
[benchmark-method.md](benchmark-method.md) and [hardware-planning.md](hardware-planning.md).

Check the `mode:` line before reporting a number. It says `expert streaming` when
`--auto` streamed, and the plan says why when it did not: a model that fits runs resident, which is
the right answer on that machine, not a missing flag.

### On a phone

The script does not run on a phone. It measures the phone's app from a computer
([above](#the-app-or-a-server-as-you-set-it)); for the protocol itself, push `bmoe-cli` (from
`scripts/build-android.ps1`) and run it over adb:

```bash
adb push MODEL.gguf /data/local/tmp/
adb shell /data/local/tmp/bmoe-cli -m /data/local/tmp/MODEL.gguf --chatml -n 256 -c 16384 \
  --auto --plan-explain --csv /data/local/tmp/run.csv \
  -p "Write a long detailed essay about the history of computing including its origins its key milestones the people involved and the future directions of the field"
```

This command is already the protocol; paste the `plan:` lines with the result. Things to get right
around it:

- Stage the model on `/data/local/tmp` or `/sdcard/Download`. **Not** the app's external files dir
  under `/storage/emulated`: it is FUSE-backed and `O_DIRECT` silently falls back to buffered.
- Check `o_direct=1` in the telemetry before trusting the number.
- Phones throttle: run twice, report the second, say if the two differ by more than a few percent.
- The shell runs under a lower CPU frequency cap than a foreground app on some devices, so an adb
  row can read a little slower than the same configuration in the app. Say which one you used.

### Models that line up with the README

Any MoE in any quant is valid, and a different quant of the same model is its own row: expert bytes
per token change with the quant, so the flash column does too. That comparison is one of the things
the table is for. What the app catalog ships (`catalog/models.json`), the MoE models only: the
small dense one beside them has nothing to stream, so it makes no row here.

| Model | Catalog quant | Size | Download | Notes |
|---|---|---:|---|---|
| Gemma-4-26B-A4B-it | Q4_0 | 14.6 GB | [ggml-org/gemma-4-26B-A4B-it-GGUF](https://huggingface.co/ggml-org/gemma-4-26B-A4B-it-GGUF) | |
| Qwen3.6-35B-A3B | Q4_K_M | 20.4 GB | [ggml-org/Qwen3.6-35B-A3B-GGUF](https://huggingface.co/ggml-org/Qwen3.6-35B-A3B-GGUF) | the README's reference row |
| Ornith-1.5-35B-A3B | Q4_K_M | 21.7 GB | [ornith-ai/Ornith-1.5-35B-A3B-GGUF](https://huggingface.co/ornith-ai/Ornith-1.5-35B-A3B-GGUF) | |
| Qwen3.8-Flash-Next | Q2_K | 83.1 GB | [ggml-org/Qwen3.8-Flash-Next-GGUF](https://huggingface.co/ggml-org/Qwen3.8-Flash-Next-GGUF) | pass the first shard |
| DeepSeek-V4.1-Flash-1017 | Q2_K_S | 298.0 GB | [ggml-org/DeepSeek-V4.1-Flash-1017-GGUF](https://huggingface.co/ggml-org/DeepSeek-V4.1-Flash-1017-GGUF) | pass the first shard |

Rows from earlier runs used other builds (Qwen3-30B-A3B, gpt-oss-120b, DeepSeek V4 Flash, the
Unsloth and DevQuasar quants of Qwen3.8-Flash-Next); they stay valid rows, a quant being its own row.

### What makes a row comparable

The script fills these from the engine's telemetry ([telemetry.md](telemetry.md)). A bare tok/s
without them cannot be placed in the table.

| Column | Meaning | Why it matters |
|---|---|---|
| Decode tok/s, Prefill tok/s | generation and prompt throughput | the headline, and the two are limited by different things |
| Stall s/tok | time per token compute waited on flash | the flash bottleneck, isolated; what NVMe should shrink |
| Compute s/tok | time per token in expert math and cache management | the CPU bottleneck, isolated |
| Flash/token | MiB read from the drive per generated token | whether the cache is working |
| Cache hit | share of expert reads served from RAM | the same, from the other side |
| majflt/tok | major page faults per token | non-zero means the dense weights were being evicted mid-run: the OS, not the engine, is in charge |
| Storage read | the drive's rate as the engine's own probe reads it, one lane at the request size nearest 512 KiB, past the page cache. Rows up to 0.61.0 measured it with `dd` on Linux | the ceiling. Stall far above `Flash/token` over that rate means a request-size or queue problem, not bandwidth |

On a phone, the app's telemetry panel and the CSV from `scripts/bench-run.sh` carry the same fields.

### Doing it honestly

- Nothing else heavy running. A browser with fifty tabs is heavy.
- Passive-cooled boards throttle: run twice, report the second, say if they differ.
- If the storage probe reads far below the drive's rating, say so. That is a result in itself.
- The first run after a download has the file's head in the page cache. The probe skips a quarter
  into the file for exactly that reason; the engine run uses O_DIRECT and is unaffected.
- A storage column reading `n/a` means the probe refused its own number: the filesystem accepted
  `iflag=direct` but served the page cache anyway (network and overlay filesystems do this), so
  the measured rate was not a physical read. The engine columns are still valid.

## Results

Ordered by hardware class. "maintainer" rows are the README's, measured over `adb` on the reference
phone and on the Windows laptop with the fixed streaming settings the protocol used before
`--auto` replaced it, so they measure the streamer rather than what `--auto` picks. Phone rows name the device class on purpose.

| Hardware | Storage (512 KiB rate) | Model, quant | k | Cache | Decode tok/s | Prefill tok/s | Stall s/tok | Flash/token | Cache hit | Engine | By |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|---|
| Phone, 12 GB RAM, Snapdragon class | UFS 4.x (~2300 MiB/s) | Qwen3.6-35B-A3B Q4_K_M | 8 | 3000 MiB | 5.0 | n/a | n/a | 144 MiB | 65% | 0.21.0 | maintainer |
| Phone, 12 GB RAM, Snapdragon class | UFS 4.x (~2300 MiB/s) | Qwen3-30B-A3B Q4_K_M | 8 | auto, cap 4000 | 5.2 | n/a | n/a | 225 MiB | 76% | 0.21.0 | maintainer |
| Phone, 12 GB RAM, Snapdragon class | UFS 4.x (~2300 MiB/s) | Gemma-4-26B-A4B Q4_K_M | 8 | 4000 MiB | 4.1 | n/a | n/a | 144 MiB | 82% | 0.21.0 | maintainer |
| Phone, 12 GB RAM, Snapdragon class | UFS 4.x (~2300 MiB/s) | gpt-oss-120b Q4_K_M | 2 | 2000 MiB | 2.2 | n/a | n/a | 590 MiB | 32% | 0.21.0 | maintainer |
| Laptop, x86 8 cores, 16 GB DDR4 | NVMe | Qwen3.6-35B-A3B Q4_K_M | 8 | auto | 7.3 | n/a | n/a | 24 MiB | 92% | 0.21.0 | maintainer (`--drop-cold-experts 0.75`) |
| Desktop, x86 16 cores, 60 GB DDR5, two 16 GB discrete GPUs | PCIe NVMe (4273-4392 MiB/s) | DeepSeek V4 Flash 0731 UD-IQ2_M (85 GiB, 1.4x RAM) | 6 | 41892 MiB, memlock raised | 8.7 | 5.1 | 0.000 | 87 MiB | 91.1% | 0.33.3 | [jordimarsal](https://github.com/Helldez/BigMoeOnEdge/issues/321) (layers split over the two cards, experts streamed) |
| Desktop, x86 16 cores, 60 GB DDR5, two 16 GB discrete GPUs | PCIe NVMe (4273-4392 MiB/s) | DeepSeek V4 Flash 0731 UD-IQ2_M | 6 | 7342 MiB, default memlock | 4.4 | n/a | n/a | n/a | 72.7% | 0.33.3 | [jordimarsal](https://github.com/Helldez/BigMoeOnEdge/issues/321) (same box: the cache bounded by `RLIMIT_MEMLOCK`) |
| Desktop, x86 16 cores, 60 GB DDR5, two 16 GB discrete GPUs | PCIe NVMe (4273-4392 MiB/s) | DeepSeek V4 Flash 0731 UD-IQ2_M | 6 | 41092 MiB | 1.0 | 1.4 | 0.036 | 120 MiB | 90.0% | 0.32.0 | [jordimarsal](https://github.com/Helldez/BigMoeOnEdge/issues/321) (CPU only, the protocol before `--auto`; 7284 majflt/tok) |
| Desktop, x86 16 cores, 60 GB DDR5, two 16 GB discrete GPUs | PCIe NVMe (4273-4392 MiB/s) | Qwen3-30B-A3B Q4_K_M | 8 | resident on the cards | 245.8 | 242.9 | 0.000 | 0 MiB | n/a | 0.33.3 | [jordimarsal](https://github.com/Helldez/BigMoeOnEdge/issues/321) |
| Desktop, x86 16 cores, 60 GB DDR5, two 16 GB discrete GPUs | PCIe NVMe (4273-4392 MiB/s) | MiniCPM-V-4.7-35B-A3B Q4_K_M | 8 | resident on the cards | 220.5 | 201.3 | 0.000 | 0 MiB | n/a | 0.33.1 | [jordimarsal](https://github.com/Helldez/BigMoeOnEdge/issues/321) |
| Desktop, 31 usable x86 cores, 89 GiB control group, 24 GB discrete GPU | PCIe NVMe (1.0 GB/s direct) | Qwen3.6-35B-A3B Q4_K_M | 8 | resident on the card | 217.4 | 288.6 | 0.000 | 0 MiB | n/a | 0.37.0 | maintainer (rented card, `--auto`) |
| Desktop, 31 usable x86 cores, 89 GiB control group, 24 GB discrete GPU | PCIe NVMe (1.0 GB/s direct) | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | 18225 MiB on the card, experts in RAM | 70.7 | 56.2 | 0.000 | 0 MiB | n/a | 0.37.0 | maintainer (rented card, `--auto`, second load) |
| Desktop, 31 usable x86 cores, 89 GiB control group, 24 GB discrete GPU | PCIe NVMe (1.0 GB/s direct) | DeepSeek V4 Flash 0731 UD-IQ2_M (85 GB of experts) | 6 | 66034 MiB in RAM + 13020 MiB on the card | 9.3 | 4.5 | 0.000 | 87 MiB | 93.9% | 0.37.1 | maintainer (rented card, `--auto`; llama.cpp `--n-cpu-moe` 18.5 on the same file, #419) |
| Desktop, 7.7 usable x86 cores, 42.6 GiB control group, 12 GB discrete GPU | PCIe NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | resident: 6 GB of experts on the card, the rest in RAM | 15.5 | 30.6 | 0.000 | 0 MiB | n/a | 0.37.1 + #420 | maintainer (rented card, `--auto --device-cache-mb 0`: the plain `--auto` run was killed by the control group, #424) |
| Desktop, 6-core x86, 120 GiB control group, 12 GB discrete GPU (RTX 3060 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO IQ3_S (84 GB) | 8 | none: the 0.40.2 archive without its CUDA pack, every expert on the cores | 2.9 | 5.1 (25-token prompt) | n/a | 0 MiB | n/a | 0.40.2 | maintainer (`--auto`; with the pack extracted next to the archive's folder rather than in it, 1.6) |
| Desktop, 6-core x86, 120 GiB control group, 12 GB discrete GPU (RTX 3060 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO IQ3_S | 8 | 5.3 GB on the card, experts in RAM | 16.0-17.5 | 19.8-21.1 (25-token prompt) | n/a | 0 MiB | 68% (card) | 0.40.2 + CUDA pack | maintainer (`--auto`; 21.1-21.2 with #519's CPU share of the misses set by hand) |
| Desktop, 6-core x86, 120 GiB control group, 12 GB discrete GPU (RTX 3060 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 (66 GB) | 8 | none: a 16384-wide graph took 6.6 GB of the card | 12.9-13.1 | 50-63 (short prompts) | n/a | 0 MiB | n/a | main 9cd9d23 | maintainer (`bmoe-server`; the CLI at a 2048 context: 36.8 with a 6.1 GB cache, 86% hits) |
| Desktop, 6-core x86, 120 GiB control group, 12 GB discrete GPU (RTX 3060 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | 6.1 GB on the card, experts in RAM | 32.9-36.1 | 82-97 (short prompts) | n/a | 0 MiB | n/a | #523 | maintainer (`bmoe-server`, 16384 context, the graph 2048 wide) |
| Desktop, 6-core x86, 23 GB RAM, 16 GB discrete GPU (RTX A4000) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 (streamed) | 8 | 4.1 GB on the card + 20.8 GB in RAM | 18.0-29.1 | 374-445 (9.7k prompt) | n/a | n/a | n/a | main, #505, #523 | maintainer (`bmoe-server`; #505's cache policy 441-445 prefill against 374, alone or with #523; [bench-data](bench-data/2026-11-09-graph-width/README.md)) |
| Desktop, 8-core x86, 120 GiB control group, 24 GB discrete GPU (RTX 3090 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | 12.4 GB on the card, experts in RAM | 61-73 | 1560-1734 (9.7k prompt) | n/a | 0 MiB | n/a | main, #523 | maintainer (`bmoe-server`) |
| Desktop, 8-core x86, 120 GiB control group, 24 GB discrete GPU (RTX 3090 class) | NVMe | Qwen3.6-35B-A3B UD-Q4_K_M | 8 | resident on the card (the graph 8192 wide) | 156.3-156.7 | 5604 (9.7k prompt) | 0.000 | 0 MiB | n/a | #523 | maintainer (`bmoe-server`; main, a 16384-wide graph and a 16.8 GB device cache: 129-139 and 4789) |
| Desktop, 46 usable x86 cores, 104 GiB control group, 32 GB discrete GPU (RTX 5090 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | 26 GB on the card, experts in RAM | 100.5 (256 tokens), 114.2 (1987 tokens) | n/a | n/a | 0 MiB | 95% (card) | main | maintainer (`--auto`; #519's CPU share priced on, 64-68: why #521) |
| Workstation, 40-core x86, 180 GiB control group, two 24 GB discrete GPUs over PCIe 3 (RTX 3090 class) | NVMe | GLM-4.7 355B-A32B UD-Q2_K_XL (135 GB) | 8 | 13.5 GB on the cards, experts in RAM | 1.6 | n/a | n/a | 0 MiB | n/a | main | maintainer (`bmoe-server`; the fitter's placement, no device cache: 3.9) |
| Workstation, 40-core x86, 180 GiB control group, two 24 GB discrete GPUs over PCIe 3 (RTX 3090 class) | NVMe | GLM-4.5-Air 106B-A12B UD-Q4_K_XL (68 GB) | 8 | the fitter's: 18 of 45 layers' experts on the cards | 10.4 | 603-613 (9.5k prompt) | n/a | 0 MiB | n/a | main | maintainer (`bmoe-server`; llama.cpp's own server on the same box 15.7 decode, 104 prefill) |
| Workstation, 24-core x86, 241 GiB control group, two 24 GB discrete GPUs over PCIe 4 (RTX 3090 class) | NVMe | GLM-4.7 355B-A32B UD-Q2_K_XL | 8 | the fitter's (the device cache measured slower and dropped) | 6.2 | 108-121 (45-token prompt) | n/a | 0 MiB | n/a | #524 | maintainer (`bmoe-server`, third load: the cache was timed at 3.18, the fitter's placement at 6.23; main 3.15) |
| Workstation, 24-core x86, 241 GiB control group, two 24 GB discrete GPUs over PCIe 4 (RTX 3090 class) | NVMe | GLM-4.5-Air 106B-A12B UD-Q4_K_XL | 8 | 34.9 GB on the cards, the graph 4096 wide | 20.1-20.7 | 132 (45-token prompt) | n/a | 0 MiB | n/a | #525 + #526 | maintainer (`bmoe-server`, fifth load: the device cache and the width each decided by measurement; main 14.2, llama.cpp's server 23.8-24.0; [bench-data](bench-data/2026-11-10-glm-two-cards/README.md)) |
| Desktop, 6-core x86 (12 threads), 31 GB RAM, 8 GB discrete GPU (RTX 3070 class) | NVMe | Qwen3.6-35B-A3B UD-Q4_K_M | 8 | experts in RAM, a device cache of the ones used most | 36.6 (server), 39.9-43.9 (CLI) | 873 (4.7k prompt) | n/a | 0 MiB | n/a | 0.43.0 | maintainer (`bmoe-server --auto`, rented card, [bench-data](bench-data/2026-11-14-rented-0.43/README.md)) |
| Desktop, 6-core x86 (12 threads), 31 GB RAM, 8 GB discrete GPU (RTX 3070 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 (66 GB, streamed) | 8 | RAM cache + device cache | 16.3 | n/a | n/a | n/a | n/a | 0.43.0 | maintainer (`bmoe-server --auto`, rented card) |
| Desktop, 8-core x86 (16 threads), 60 GB RAM, two 16 GB discrete GPUs (RTX 5060 Ti class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | every layer on the cards, 18.5 GB device cache, experts in RAM | 41.4-48.0 | 811 (4.7k prompt) | n/a | 0 MiB | n/a | 0.43.0 | maintainer (`bmoe-server --auto`, rented cards) |
| Desktop, 8-core x86 (16 threads), 60 GB RAM, two 16 GB discrete GPUs (RTX 5060 Ti class) | NVMe | DeepSeek V4 Flash UD-IQ2_M (91 GB, streamed) | 6 | 50 GB in RAM + 13 GB on the cards | 5.4-5.5 | n/a | n/a | n/a | n/a | 0.43.0 | maintainer (`bmoe-server --auto`, rented cards) |
| Server, 14-core x86, 43 GB this process may hold, 8 GB discrete GPU (RTX 3060 Ti class) | NVMe | Qwen3.6-35B-A3B UD-Q4_K_M | 8 | experts in RAM, a device cache of the ones used most | 20.1-22.2 | 1212 (4.6k prompt) | n/a | 0 MiB | n/a | 0.45.0 | maintainer (`bmoe-server --auto`, rented card; Strata did not start at a 16384 context, [bench-data](bench-data/2026-11-18-rented-0.45/README.md)) |
| Server, 14-core x86, 43 GB this process may hold, 8 GB discrete GPU (RTX 3060 Ti class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 (66 GB) | 8 | RAM, a 2.0 GB device cache | 13.4-15.3 | 193 (4.6k prompt) | n/a | 0 MiB | n/a | 0.45.0 | maintainer (`bmoe-server --auto`, rented card; Strata 47.8-50.9 lossless) |
| Workstation, 6-core x86, 85 GB control group, 12 GB discrete GPU (RTX 3060 class) | NVMe | Qwen3.6-35B-A3B UD-Q4_K_M | 8 | experts in RAM, a device cache of the ones used most | 50.5-54.9 | 1778 (4.6k prompt) | n/a | 0 MiB | n/a | 0.45.0 | maintainer (`bmoe-server --auto`, rented card; UD-Q4_K_XL with `--mtp` 58.9-60.1, Strata on that file 36.5-40.4, [bench-data](bench-data/2026-11-18-rented-0.45/README.md)) |
| Workstation, 6-core x86, 85 GB control group, 12 GB discrete GPU (RTX 3060 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | RAM, a 3.3 GB device cache, the experts' pinned copy for its misses | 22.0-25.8 | 687 (4.6k prompt) | n/a | 0 MiB | n/a | 0.45.0 + #646 | maintainer (`bmoe-server --auto`; 0.45.0 without the copy 19.5-22.8 and 599; Strata 38.2-43.6 lossless) |
| Desktop, 6-core x86, 63 GB RAM, 24 GB discrete GPU over PCIe 4 (RTX 3090 class) | NVMe | Qwen3.6-35B-A3B UD-Q4_K_M | 8 | resident on the card (the graph 8192 wide) | 150.8-151.0 | 6615 (4.6k prompt) | 0.000 | 0 MiB | n/a | 0.45.0 + #646 | maintainer (`bmoe-server --auto`; 0.45.0 did not load the model here, #646; UD-Q4_K_XL 147.3, with `--mtp` 196.8-223.6, Strata on that file 120.2-120.7, [bench-data](bench-data/2026-11-18-rented-0.45/README.md)) |
| Desktop, 6-core x86, 63 GB RAM, 24 GB discrete GPU over PCIe 4 (RTX 3090 class) | NVMe | Qwen3.8-Flash-Next 125B GSQ-RCO Q2_0 | 8 | RAM, a 15.7 GB device cache, the experts' pinned copy for its misses | 66.9-70.1 | 1701 (4.6k prompt) | n/a | 0 MiB | n/a | 0.45.0 + #646 | maintainer (`bmoe-server --auto`; 0.45.0 62.0-68.5 and 1582; Strata 93.3-102.3 lossless) |
| Laptop, Apple silicon 10 cores, 16 GB unified | NVMe (6358 MiB/s, F_NOCACHE) | Qwen3.6-35B-A3B Q4_K_M | 8 | 4713 MiB | 17.4 | 24.5 | 0.000 | 91 MiB | 81.3% | 0.36.0 | maintainer (`--auto`; prefill on Metal, decode on the cores; the 30-token protocol prompt makes the prefill column mostly load) |
| Mini-PC, x86 16 threads, 90 GiB usable DDR5, integrated GPU (Vulkan build) | PCIe NVMe (1191 MiB/s) | Qwen3.8-Flash-Next 125B Q2_K (75.4 GiB) | 10 | 43195 MiB | 8.8 | 9.1 | 0.000 | 50 MiB | 90.8% | 0.39.0 | [rustysixslinger](https://github.com/Helldez/BigMoeOnEdge/issues/462) (`--auto`, second load; the integrated GPU measured 0.6x the cores and was left off; the same box then served a coding agent for 24 hours on one prompt at 6-7 tok/s) |
| Mini-PC, x86 16 threads, 90 GiB usable DDR5 (CPU-only build) | PCIe NVMe (1230 MiB/s) | Qwen3.8-Flash-Next 125B Q2_K (75.4 GiB) | 10 | 42672 MiB | 5.7 | 3.5 | 0.000 | 53 MiB | 90.5% | 0.39.0 | [rustysixslinger](https://github.com/Helldez/BigMoeOnEdge/issues/460) (`--auto`, second load) |
| Phone, 12 GB RAM, Snapdragon 6 Gen 1 class | UFS | flint 40B-A2.5B UD-IQ1_M | n/a | auto | 3.0 | n/a | n/a | n/a | n/a | 0.35.1 | [finnuen](https://github.com/Helldez/BigMoeOnEdge/issues/177) (the app, default settings; Q2_K_XL 2.8, IQ3_XXS 2.2, Q3_K_XL 1.9, Q4_K_XL 1.1) |
| Phone, 18 GB RAM | UFS | Qwen3.5-397B Q3_K_M | n/a | n/a | 0.5 | n/a | n/a | n/a | n/a | app, 2026-09 | [suomiT](https://github.com/Helldez/BigMoeOnEdge/issues/177) (the app, before `--auto`) |

Columns the README rows never recorded are `n/a`; rows from `bench-report.sh` fill all of them. A
resident row (the model fit on the cards) has no cache and no flash column: it measures the engine's
compute ceiling on that machine, which is the number a streamed row on the same box is short of.
The maintainer rows predate `--ubatch 512` in the protocol, so their compute-buffer reservation was
wider than a fresh row's.
Per-token CSVs for the maintainer rows are under `docs/bench-data/`. The rows of 2026-11-09/10 were measured on rented cards through
`bmoe-server` with one client and a 16384 context (the server's default), not `bench-report.sh`. Their
Engine column names the build: a release, `main`, or the pull request whose change the row measures.
Where a row names a pull request, the number is that change's and is not on `main` until it lands.

## Open questions

Any hardware is a useful row, including a laptop that looks like every other laptop. These are
just the questions we cannot answer ourselves:

| Question | Hardware that answers it |
|---|---|
| Does a real NVMe queue remove the flash stall the phone shows? | Any mini PC or laptop, PCIe 3.0 x4 drive, 16 GB |
| Where does the >RAM regime start on a fast CPU with plenty of memory? | 32-64 GB DDR5 desktops and mini PCs |
| Is ARM Linux with a drive faster than UFS a different picture? | RK3588, Qualcomm Dragonwing, Raspberry Pi 5 (x1 lane, expected slow, still informative) |
| What happens where a 284B model is only 2x memory? | Unified-memory desktops: Ryzen AI Max, Mac Studio, 64-128 GB |
| Does the phone number hold outside one device? | Any recent Snapdragon, Dimensity or Tensor phone |
| What does the macOS page-cache path actually cost? | Any Mac, see the caveat above |
