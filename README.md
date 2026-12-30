<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/logo/horizontal-ink.svg">
    <img src="docs/assets/logo/horizontal.svg" width="320" alt="BigMoeOnEdge">
  </picture>
</p>

<p align="center">
  <a href="https://trendshift.io/repositories/85652?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-85652" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/85652/daily?language=C%2B%2B" alt="Helldez%2FBigMoeOnEdge | Trendshift" width="250" height="55"/></a>
</p>

<p align="center">
  <a href="https://github.com/Helldez/BigMoeOnEdge/releases/latest"><img src="https://img.shields.io/github/v/release/Helldez/BigMoeOnEdge" alt="Latest release"></a>
  <a href="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml"><img src="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Helldez/BigMoeOnEdge" alt="License"></a>
</p>

<p align="center"><a href="README.md">English</a> · <a href="README_zh.md">中文</a> · <a href="README_ja.md">日本語</a> · <a href="README_es.md">Español</a> · <a href="README_fr.md">Français</a> · <a href="README_it.md">Italiano</a></p>

Run Mixture-of-Experts models larger than your device's memory. The engine keeps the weights every
token needs and the experts used most in memory, and reads the rest from flash when the model asks for
them. It runs on the hardware you already have, from a phone to a datacenter GPU: the CPU alone, an
integrated GPU, an NPU, or one or more graphics cards from any vendor, on Android, iOS, macOS, Windows
and Linux. It is built on llama.cpp.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/how-it-works-dark.gif">
    <img src="docs/assets/screens/how-it-works-light.gif" width="800" alt="A silent drawing in four scenes. A 36 GB model and 16 GB of memory: the experts used most stay in memory, the rest is read from the drive. The plan for a 16 GB laptop: storage, memory, GPU for the prompt, CPU for the answer, 20 tokens a second. The same plan on a phone, a PC with a card and several cards. Any MoE model, any quantization, on Android, iPhone, Mac, Windows and Linux.">
  </picture>
</p>

<p align="center">▶ <a href="https://helldez.github.io/BigMoeOnEdge/#video">Watch the full video, with a voice</a> (2:50)</p>

<table align="center">
<tr>
<td align="center" width="25%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/phone-dark.png">
    <img src="docs/assets/screens/phone-light.png" width="190" alt="The plan on a 12 GB Android phone with Qwen3.6-35B-A3B: experts stream from flash with a 4.2 GiB cache, the Hexagon NPU reads the prompt and the CPU writes the answer.">
  </picture>
</td>
<td align="center" width="75%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/machine-dark.png">
    <img src="docs/assets/screens/machine-light.png" width="600" alt="This machine on a 16 GB Apple-silicon laptop with Qwen3.6-35B-A3B Q4_K_M: experts stream from flash with a 6.5 GiB cache, the prompt on the GPU and the tokens on the CPU.">
  </picture>
</td>
</tr>
<tr>
<td align="center">12 GB Android phone, Qwen3.6-35B-A3B</td>
<td align="center">16 GB Apple-silicon laptop, Qwen3.6-35B-A3B</td>
</tr>
</table>

<table align="center">
<tr>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/desktop-gpu-dark.png">
    <img src="docs/assets/screens/desktop-gpu-light.png" width="400" alt="This machine on a desktop with a 12 GB NVIDIA card and an 8-core CPU, Qwen3.6-35B-A3B: the card holds 14 layers and reads the prompt, the CPU computes the rest with the expert cache, experts stream from the drive.">
  </picture>
</td>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/two-gpus-dark.png">
    <img src="docs/assets/screens/two-gpus-light.png" width="400" alt="This machine on a desktop with two 16 GB NVIDIA cards and 64 GB of RAM, Qwen3.8-Flash-Next 125B: each card holds half the layers and the experts used most, the CPU computes the experts the cards miss from the cache in RAM.">
  </picture>
</td>
</tr>
<tr>
<td align="center">One 12 GB card, Qwen3.6-35B-A3B</td>
<td align="center">Two 16 GB cards, Qwen3.8-Flash-Next 125B</td>
</tr>
</table>

<p align="center"><sub>The plan the engine draws for each machine. The laptop is a capture; the phone and the desktops are
design previews with example figures. Measured speeds are under <a href="#performance">Performance</a>.</sub></p>

## What it does

You can load any MoE GGUF that llama.cpp loads, in any quantization; the engine has no code per model.
Its answers match the model held whole in memory, and the tests compare the two byte for byte.

You run it as a desktop or phone app, or as `bmoe-server`, which speaks the OpenAI and Anthropic APIs
so coding agents can connect to it. The app also has an agent of its own. It reads images with a model
that has a projector, downloaded with it, and applies a LoRA adapter you choose.

## Platforms

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| Engine and CLI | arm64 | arm64 (in the app) | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| App | native app (APK) | native app, TestFlight beta | desktop app (`.dmg`) | desktop app (installer) | desktop app (AppImage) |
| Accelerators | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan; OpenCL and Hexagon NPU on arm64 | CUDA, HIP (AMD ROCm), Vulkan |
| Run on | a 12 GB phone | 12 GB iPhones | a 16 GB laptop | a 16 GB laptop; NVIDIA laptops and desktops in field reports | rented NVIDIA cards from 4 to 96 GB, one or two at a time, a GB10 box (aarch64), a 192 GB AMD card (ROCm) |

What is measured, shipped or still owed on each: [docs/platforms.md](docs/platforms.md).

## How it compares

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Android phone (NPU too) | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| CPU only | ✅ | ✅ | CPU + SSD mode | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm, MI300X too | ✅ | Radeon RX, Strix Halo | R9700, Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| Models | any MoE GGUF | any GGUF | a list; your own files since 0.2.23 | a list | its own GGUFs | its own format; GGUF by import | listed families |
| Experts beyond RAM | streamed from flash, cached in RAM and VRAM | OS page cache; read from disk behind its GPU expert cache | spread to SSD by its planner | streamed from SSD (DeepSeek V4.1) | streamed from SSD | streamed from disk | held in RAM |
| Configures itself | ✅ `--auto`, from measurements | `--fit` | picks the model by memory | a profile per set of GPUs | expert-cache budget | `coli setup`, `coli tune` | ❌ |

Checked on 2026-12-09 against each project's own pages. What each runs on, the speeds each reports and
the same-machine runs: [docs/comparison.md](docs/comparison.md).

## Install

From the [latest release](https://github.com/Helldez/BigMoeOnEdge/releases/latest):

- **macOS** (Apple silicon): open the `.dmg` and drag the app to Applications. It is not notarised
  yet; the dmg's README.txt has the one step for the first start.
- **Windows**: run the `-setup.exe`. No administrator rights.
- **Linux**: make the `.AppImage` executable and run it. The window needs WebKitGTK 4.1;
  `--server` runs the server alone.
- **Android**: install `app-dev-release.apk`. Each release installs over the previous one.
- **iOS**: join the [TestFlight beta](https://testflight.apple.com/join/fKks3qjJ), built from release
  tags by a contributor, or build it with Xcode from [examples/ios](examples/ios/README.md).
  Experimental.

Open the app and pick a model under **Models**. An NVIDIA or AMD card gets its backend from
**Settings › Graphics and updates** ([desktop-app.md](docs/desktop-app.md)).

Command-line tools only (`bmoe-cli`, `bmoe-server`):

```bash
curl -fsSL https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.sh | sh
```

```powershell
irm https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.ps1 | iex
```

## Use

```bash
bmoe-cli -m model.gguf --auto -p "Explain MoE routing."   # plan and run
bmoe-cli -m model.gguf --plan                              # print the plan
bmoe-server -m model.gguf -c 32768                         # the server and its web UI, port 8765
```

The server speaks the OpenAI API (`/v1/chat/completions`, `/v1/responses`) and the Anthropic one
(`/v1/messages`), with streaming, tool calls, reasoning and images. `--host 0.0.0.0 --api-key KEY`
serves other machines; `bmoe-server service install` keeps it running as a service of your login
([server-api.md](docs/server-api.md)).

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

To use a coding agent, open **Server & apps** and press **Connect**: it sets up Claude Code, Codex
CLI, OpenCode, Pi, Oh My Pi, Cline, Hermes Agent or OpenClaw for this engine and leaves the agent's
default model alone. **Disconnect** puts its settings back. On a server with no screen,
`bmoe-server connect <agent>` does the same ([agent.md](docs/agent.md#connecting-other-apps)). Agents
need a large context: 32768 is enough for OpenCode, 65536 for Claude Code.

The app's own agent works in a folder you choose: it reads and edits files and runs commands, and
asks before it changes anything unless you allow it ([agent.md](docs/agent.md)).

## How it works

For each token, the router of each layer picks a few experts. The engine looks for them in up to three
tiers, each a cache for the one below:

- VRAM, on a GPU with memory of its own: the weights every token reads, and the experts used most.
- RAM: a cache of experts, and the weights every token reads when there is no such GPU.
- Flash: the whole model, read in place. The engine never writes to it, so it does not wear the drive.

An integrated GPU shares the RAM with the CPU, so there are two tiers; a model that fits a GPU's own
memory runs on it whole. The engine uses llama.cpp's public API, so its quantizations, tokenizers and
chat templates work unchanged, and which tensors are experts is read from the file
([which-models-stream.md](docs/which-models-stream.md), [architecture.md](docs/architecture.md)).

## The planner

With `--auto` the planner reads the model's header and measures the machine: memory, storage speed,
each CPU, GPU and NPU. From those it decides where each weight lives, which device reads the prompt and
which writes the answer, the cache sizes and the threads. It times the first answer and keeps what ran
faster for the next load. Its rules name no device or platform, so a phone and a desktop get different
plans from the same code, and it keeps any value you set yourself. The **Wizard** shows each
choice and the reason for it ([hardware-planning.md](docs/hardware-planning.md)).

## Performance

Decode in tokens per second, `--auto`, one stream; a range spans prose to code, or runs.

| Machine | Memory | Model | On disk | Experts from | Decode tok/s |
|---|---|---|---:|---|---:|
| **Android phone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5-6 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | flash | 2-4 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash | 1 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 6 |
| **Apple-silicon laptop** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 18-24 |
|  |  | Qwen3.8-Flash-Next 125B | 62 GB | flash, GPU cache | 14 |
| **Windows laptop** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5 |
| **RTX 5090** | 32 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 239-307 |
| **RTX 4090** | 24 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 168-225 |
|  | 24 GB + 342 GB RAM | DeepSeek V4.1 Flash | 312 GB | RAM | 17 |
| **RTX 3090** | 24 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 126-172 |
|  |  | Inkling 2 Mini | 18 GB | GPU | 87 |
| **RTX 5070 Ti** | 16 GB + 125 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, GPU cache | 111-114 |
| **RTX 5070** | 12 GB + 126 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, GPU cache | 91-92 |
| **RTX 3060** | 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, GPU cache | 55 |
| **2 × RTX 3060** | 2 × 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 76-100 |
| **2 × RTX 3070** | 2 × 8 GB + 503 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, GPU cache | 59-60 |
| **GTX 1650** | 4 GB + 62 GB RAM | Qwen4-35B-A3B 3-bit | 25 GB | RAM | 9-13 |
| **NVIDIA, 24 GB** | 24 GB + 96 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, GPU cache | 70 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  | 24 GB + 23 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, GPU cache | 16-19 |
| **NVIDIA, 16 GB** | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, GPU cache | 19-21 |
| **NVIDIA, 12 GB** | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, GPU cache | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, GPU cache | 45-51 |
| **NVIDIA, 8 GB** | 8 GB + 31 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, GPU cache | 37-44 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | flash, GPU cache | 16 |
| **2 × NVIDIA, 16 GB** | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM, GPU cache | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash, GPU cache | 5 |
| **GB10 box** (DGX Spark class) | 128 GB shared | Qwen3.8-Flash-Next 125B | 62 GB | GPU | 37-40 |
| **AMD, ROCm** | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

Method: [benchmarks.md](docs/benchmarks.md); runs against other engines on the same machine:
[comparison.md](docs/comparison.md#same-machine-same-file). To add your machine, run
`scripts/bench-report.sh model.gguf` and open a [benchmark report](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml).

## Build from source

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..     # Node 22.12 or newer
scripts/build-host.sh                          # add -DGGML_CUDA=ON, -DGGML_VULKAN=ON, ...
build/bin/bmoe-server --open
```

Tests: `cd build && ctest --output-on-failure` (needs `python3` with `gguf`). Android:
`scripts/build-android.ps1`, then the APK in [examples/android](examples/android); in Termux on the
phone itself, `pkg install git cmake clang make nodejs-lts`, then the steps above with
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`. More in
[CONTRIBUTING.md](CONTRIBUTING.md).

## Documentation

[docs/](docs/README.md). Start with [hardware-planning.md](docs/hardware-planning.md),
[settings.md](docs/settings.md), [server-api.md](docs/server-api.md) and
[limitations.md](docs/limitations.md).

## Prior art

AirLLM, Apple's *LLM in a flash*, FlexGen, PowerInfer, EdgeMoE and
[flash-moe](https://github.com/danveloper/flash-moe), a Metal engine that streams a 397B MoE from SSD
on Apple silicon.

## License

Apache-2.0 ([LICENSE](LICENSE)). The binaries and apps also carry llama.cpp, ggml and other libraries
under MIT, BSD, Apache-2.0 and SIL OFL 1.1: [THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES).
