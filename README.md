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
token needs and the experts used most in memory, and reads the rest from flash as the model asks for
them. One engine for phones, laptops, desktop and datacenter GPUs, on Android, iOS, macOS, Windows and
Linux: it measures the machine and the model and sets itself up. Built on llama.cpp.

<table align="center">
<tr>
<td align="center" width="50%"><img src="https://github.com/user-attachments/assets/7967bed2-6094-489f-bd60-05b0b1980102" width="220" alt="Qwen3.6-35B-A3B generating an answer on a 12 GB Android phone, in real time."></td>
<td align="center" width="50%"><img src="https://github.com/user-attachments/assets/26760326-2ef5-4b4a-950d-581c99e58206" width="220" alt="The iPhone app on a 12 GB iPhone with Qwen3.6-35B-A3B loaded: a chat about a picture, the plan, the models and the settings, in real time."></td>
</tr>
<tr>
<td align="center">12 GB Android phone<br>Qwen3.6-35B-A3B · 5-6 tok/s</td>
<td align="center">12 GB iPhone<br>Qwen3.6-35B-A3B · 6 tok/s</td>
</tr>
<tr>
<td align="center" colspan="2"><img src="https://github.com/user-attachments/assets/0e1fd1d2-4976-4ecf-a56f-fee60f5dff74" width="620" alt="Qwen3.6-35B-A3B generating an answer in the desktop app on a 16 GB Apple-silicon laptop, in real time, at 21 tok/s."></td>
</tr>
<tr>
<td align="center" colspan="2">16 GB Apple-silicon laptop<br>Qwen3.6-35B-A3B · 18-24 tok/s</td>
</tr>
</table>

Qwen3.6-35B-A3B, larger than each device's memory; any MoE model in GGUF runs, at any
quantization. Speeds by machine and release: [Performance](#performance).

**The agent on a 2021 laptop, no GPU**: the viral voxel-pagoda prompt to the built-in agent on a ThinkPad with 16 GB of RAM, CPU only, and Qwen3.6-35B-A3B Q4_K_M. 988 lines at 2.3 tok/s, then the page in the app's preview; the speed-ups are marked on screen.

<p align="center"><img src="https://github.com/user-attachments/assets/1da744d4-dd98-4d14-a76e-50bdf0d9aec4" width="640" alt="The built-in agent writing a voxel pagoda garden as one HTML file on a 2021 ThinkPad with 15 GB of RAM and no dedicated GPU, then the page in the app's preview, turning."></p>

## What it does

- **Runs models that do not fit.** A MoE model uses a few experts per token. The engine keeps the
  weights every token needs and the experts used most in memory, and reads the rest from flash. The
  output is the same as with the whole model in memory; the tests check it.
- **Sets itself up.** `--auto` measures the machine and the model and picks the cache size, the
  threads and which device does what. The Machine screen shows each choice and why.
- **Any MoE GGUF.** Whatever llama.cpp loads, in any quantization. No per-model code.
- **Every backend.** CPU, Metal, CUDA, HIP, Vulkan, OpenCL and the Hexagon NPU. On a graphics card,
  the experts used most stay in its VRAM.
- **Apps and a server.** A desktop app, phone apps, and an OpenAI- and Anthropic-compatible server
  for coding agents, and an agent of its own in the desktop app. One look on all of them, light or
  dark (Mist, Ink): [design.md](docs/design.md).
- **Sees images.** Put a model's projector file (`mmproj`) beside it and the server reads images on
  every API; the CLI with `--mmproj` and `--image`. Any vision model llama.cpp's projector library
  knows, any quantization, every backend.

## Platforms

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| Engine and CLI | arm64 | arm64 (in the app) | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| App | native app (APK) | native app, TestFlight beta | desktop app (`.dmg`) | desktop app (installer) | desktop app (AppImage) |
| Accelerators | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan; OpenCL and Hexagon NPU on arm64 | CUDA, HIP (AMD ROCm), Vulkan |
| Run on | a 12 GB phone | 12 GB iPhones | a 16 GB laptop | a 16 GB laptop; NVIDIA laptops and desktops in field reports | rented NVIDIA cards from 8 to 96 GB, a 192 GB AMD card (ROCm) |

What is measured, shipped or still owed on each: [docs/platforms.md](docs/platforms.md).

## How it compares

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Android phone (NPU too) | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| CPU only | ✅ | ✅ | ❌ | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm, MI300X too | ✅ | Radeon RX, Strix Halo | R9700, Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| Models | any MoE GGUF | any GGUF | a list; your own file since 0.2.23 | a list | its own GGUFs | its own format; GGUF by import | listed families |
| Experts beyond RAM | streamed from flash | OS page cache | spread to SSD by its planner | streamed from SSD (DeepSeek V4.1) | streamed from SSD | streamed from disk | held in RAM |
| Configures itself | ✅ `--auto`, from measurements | `--fit` | picks the model by memory | a profile per set of GPUs | expert-cache budget | `coli setup`, `coli tune` | ❌ |

What each engine runs on and the speeds each reports, checked on 2026-11-28:
[docs/comparison.md](docs/comparison.md). Against them on the same machine:
[Performance](#performance).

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
**Settings** ([docs/desktop-app.md](docs/desktop-app.md)).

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
(`/v1/messages`), with streaming, tool calls and reasoning. Add `--host 0.0.0.0 --api-key KEY` to
serve other machines. Reference: [docs/server-api.md](docs/server-api.md).

On a machine that stays on, register it as a service of your login instead: it starts with the
machine, comes back with its model, and reloads it when a request finds none loaded
([running as a service](docs/server-api.md#running-as-a-service)).

```bash
bmoe-server service install --host 0.0.0.0 -m model.gguf -c 65536   # systemd, launchd or Task Scheduler
bmoe-server service status
```

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

**Coding agents** need a large context: a few times their first request. 32768 is enough for
opencode, 65536 for Claude Code
([sizing the context](docs/server-api.md#sizing-the-context-for-a-client)).

<details>
<summary>opencode, Claude Code and Codex CLI settings</summary>

```jsonc
// opencode, ~/.config/opencode/opencode.json
{
  "$schema": "https://opencode.ai/config.json",
  "provider": {
    "bmoe": {
      "npm": "@ai-sdk/openai-compatible",
      "options": { "baseURL": "http://127.0.0.1:8765/v1", "apiKey": "local" },
      "models": { "<model id from /v1/models>": { "limit": { "context": 32768, "output": 8192 } } }
    }
  },
  "model": "bmoe/<model id from /v1/models>"
}
```

```bash
# Claude Code
export ANTHROPIC_BASE_URL=http://127.0.0.1:8765
export ANTHROPIC_API_KEY=local
export ANTHROPIC_MODEL=<model id from /v1/models>
export ANTHROPIC_DEFAULT_HAIKU_MODEL=$ANTHROPIC_MODEL
export CLAUDE_CODE_MAX_CONTEXT_TOKENS=65536
claude
```

```toml
# Codex CLI, ~/.codex/config.toml
model = "<model id from /v1/models>"
model_provider = "bmoe"

[model_providers.bmoe]
name = "bmoe"
base_url = "http://127.0.0.1:8765/v1"
wire_api = "responses"
env_key = "BMOE_API_KEY"   # export BMOE_API_KEY=local
```

</details>

The quickest way is one button: under **Server & apps**, press **Connect** on Claude Code, Codex CLI,
OpenCode, Pi, Oh My Pi, Cline, Hermes Agent or OpenClaw. Your other sessions of the agent keep their own model: it
is started on this engine with the command the card shows, follows the model you load, and
**Disconnect** puts its settings back as they were.
On a server with no screen, `bmoe-server connect <agent>` does the same. Opened from another device,
the page shows each agent's settings with this computer's address, to copy there
([docs/agent.md](docs/agent.md#connecting-other-apps)).

**The agent.** The desktop app has its own agent: it works in a folder you choose, reads and edits
files and runs commands, and asks before it changes anything unless you allow it. A conversation can
also be run by OpenCode, Claude Code, Codex or Pi. See [docs/agent.md](docs/agent.md).

## How it works

For each token, the router of each layer picks a few experts. The engine looks for them in up to
three tiers, each a cache for the one below:

- **VRAM**, on a graphics card: the weights every token reads, and the experts used most.
- **RAM**: a cache of experts. Without a graphics card, also the weights every token reads.
- **Flash** (the drive): the whole model.

An expert missing from VRAM is copied from RAM; one missing from RAM is read from flash. On a phone or
an Apple-silicon Mac the GPU uses the same RAM as the CPU, so there are two tiers. A model that fits
the card runs on it whole. Streaming only reads, so it does not wear the drive.

The engine uses llama.cpp's public API, so its quantizations, tokenizers and chat templates work
unchanged, and an upgrade is a submodule bump. Which tensors are experts is read from the file
([docs/which-models-stream.md](docs/which-models-stream.md)). Design:
[docs/architecture.md](docs/architecture.md).

## The planner

<p align="center">
  <img src="https://github.com/user-attachments/assets/98e6de3e-e27d-482d-bff1-26fc66074af4" width="820" alt="The Plan screen on a 16 GB Apple-silicon laptop with Qwen3.6-35B-A3B Q4_K_M: experts stream from flash with a 6.6 GiB cache, the prompt runs on the GPU and the tokens on the CPU, 23.9 tok/s and 94% cache hits measured, and where the memory goes.">
</p>

The planner reads the model's header and measures the machine: memory, storage speed, each CPU, GPU
and NPU. Its rules name no device or platform, so a phone and a desktop get different plans from the
same code. Values you set yourself are kept. See [docs/hardware-planning.md](docs/hardware-planning.md).

<p align="center">
  <img src="docs/assets/diagrams/plan-en.png" width="820" alt="The planner: the machine and the model go into the plan; the plan decides where each weight goes (VRAM, RAM or flash), which device reads the prompt and which one generates, and the cache sizes and threads; the first answer is measured and what is faster is kept for the next load.">
</p>

## Performance

Decode in tokens per second, `--auto`, one stream. A range is the spread across runs.

**Measured on 0.50** ([bench-data](docs/bench-data/2026-11-25-release-0.50/README.md)):

| Hardware | Memory | Model | On disk | Experts from | Decode tok/s |
|---|---|---|---:|---|---:|
| **Desktop GPU** (NVIDIA) | 24 GB + 23 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 156 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | flash, GPU cache | 16-19 |
|  |  | Inkling 2 Mini | 17 GB | GPU | 61 |
| **Desktop GPU** (NVIDIA) | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, GPU cache | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, GPU cache | 45-51 |

**Coming**, in open pull requests not released yet. They are drafts: the figures can change, and an install does not give them today.

| Hardware | Model | Before | With the PR | PR |
|---|---|---:|---:|---|
| Apple-silicon laptop, 16 GB | Qwen3.8-Flash-Next 125B | 7-9 | 14 | [#741](https://github.com/Helldez/BigMoeOnEdge/pull/741) |
| Apple-silicon laptop, 16 GB | Qwen3.6-35B-A3B | 18-24 | 28-29 | [#741](https://github.com/Helldez/BigMoeOnEdge/pull/741) |
| Desktop GPU (NVIDIA), 12 GB | Qwen3.6-35B-A3B | 52 | 59 | [#741](https://github.com/Helldez/BigMoeOnEdge/pull/741) |
| Apple-silicon laptop, 16 GB | Qwen3.6-35B-A3B, code, with a draft model | 24 | 38 | [#749](https://github.com/Helldez/BigMoeOnEdge/pull/749), [#755](https://github.com/Helldez/BigMoeOnEdge/pull/755) |
| Apple-silicon laptop, 16 GB | Qwen3.6-35B-A3B, reading a 3k-token prompt | 215 | 367 | [#749](https://github.com/Helldez/BigMoeOnEdge/pull/749) |

**Earlier releases**, kept until a release test measures them again:

| Hardware | Memory | Model | On disk | Experts from | Decode tok/s |
|---|---|---|---:|---|---:|
| **Android phone** | 12 GB | DeepSeek V4 Flash 284B | 91 GB | flash | 1 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | flash | 2-4 |
|  |  | Qwen3.6-35B-A3B | 21 GB | flash | 5-6 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 6 |
| **Apple-silicon laptop** | 16 GB | Qwen3.8-Flash-Next 125B | 76 GB | flash | 7-9 |
|  |  | Qwen3.6-35B-A3B | 21 GB | flash | 18-24 |
| **Windows laptop** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5 |
| **Desktop GPU** (NVIDIA) | 12 GB + 128 GB RAM | Qwen3.8-Flash-Next 125B | 84 GB | RAM, GPU cache | 16-17 |
| **Desktop GPU** (NVIDIA) | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, GPU cache | 19-21 |
| **Desktop GPU** (NVIDIA) | 24 GB + 96 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM, GPU cache | 70 |
|  |  | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
| **Desktop GPU** (NVIDIA) | 24 GB + 62 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 154 |
|  | 12 GB of it free | Qwen3.6-35B-A3B | 21 GB | RAM, GPU cache | 59-67 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  |  | Laguna XS 2.1 33B | 20 GB | GPU | 93-94 |
| **Desktop GPU** (NVIDIA) | 8 GB + 31 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, GPU cache | 16 |
|  |  | Qwen3.6-35B-A3B | 21 GB | RAM, GPU cache | 37-44 |
| **Two desktop GPUs** (NVIDIA) | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM, GPU cache | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash, GPU cache | 5 |
| **Datacenter GPU** (AMD, ROCm) | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

**Against other engines, same machine and file.** On Qwen3.6-35B-A3B this engine is ahead: 55 tok/s
against Strata's 41 on a 12 GB card (0.45), 154 against Lucebox's 123 on a 24 GB one (0.41). On
Qwen3.8-Flash-Next Strata is two to three times faster: 23 against 45 on a 12 GB card, 16 against 49
on an 8 GB one (0.45). Every run: [docs/comparison.md](docs/comparison.md#same-machine-same-file).

Method and every run: [docs/benchmarks.md](docs/benchmarks.md). To add your machine, run
`scripts/bench-report.sh model.gguf` and open a
[benchmark report](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml).

## Build from source

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..
scripts/build-host.sh
build/bin/bmoe-server --open
```

The web UI is a Vite 8 build, whose floor is Node 22.12: Ubuntu 24.04 ships 18.19, where `node:util` has no
`styleText` and the build stops. Install Node 22 first (nvm or NodeSource), then the `ui` line above; an
earlier `npm ci` leaves `node_modules` that has to go (`rm -rf ui/node_modules`).

A llama.cpp backend is a CMake flag passed through: `scripts/build-host.sh -DGGML_VULKAN=ON` (or
`-DGGML_CUDA=ON`). Tests: `cd build && ctest --output-on-failure` (needs `python3` with `gguf`). Android:
`scripts/build-android.ps1`, then the APK in [examples/android](examples/android). On the phone
itself, in Termux: `pkg install git cmake clang make nodejs-lts`, then the steps above with
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`, one CPU library for that phone's cores instead
of a module per instruction-set tier. The colours, the logo and the fonts of every UI are written
from `design/` by `python3 scripts/design.py` ([design.md](docs/design.md)). More:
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

<p align="center"><img src="docs/assets/big-moe-vs-oom.png" width="360" alt="Big Moe versus OOM, an arcade fight: the chip throws an expert at the out-of-memory error."></p>
