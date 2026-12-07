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
  <a href="https://github.com/Helldez/BigMoeOnEdge/releases/latest"><img src="https://img.shields.io/github/v/release/Helldez/BigMoeOnEdge" alt="最新版本"></a>
  <a href="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml"><img src="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Helldez/BigMoeOnEdge" alt="许可证"></a>
</p>
<p align="center"><a href="README.md">English</a> · <a href="README_zh.md">中文</a> · <a href="README_ja.md">日本語</a> · <a href="README_es.md">Español</a> · <a href="README_fr.md">Français</a> · <a href="README_it.md">Italiano</a></p>

> 本文为译文；以英文 README 为准，英文版可能更新。

运行比设备内存更大的混合专家（Mixture-of-Experts）模型。引擎将每个 token 都需要的权重和最常用的专家保留在内存中，
其余部分在模型需要时从闪存读取。一个引擎覆盖手机、笔记本、桌面和数据中心 GPU，支持 Android、iOS、macOS、Windows
和 Linux：它测量机器和模型，自行完成配置。基于 llama.cpp 构建。

<table align="center">
<tr>
<td align="center" width="50%"><img src="https://github.com/user-attachments/assets/7967bed2-6094-489f-bd60-05b0b1980102" width="220" alt="Qwen3.6-35B-A3B 在 12 GB Android 手机上实时生成回答。"></td>
<td align="center" width="50%"><img src="https://github.com/user-attachments/assets/26760326-2ef5-4b4a-950d-581c99e58206" width="220" alt="12 GB iPhone 上已加载 Qwen3.6-35B-A3B 的 iPhone 应用：关于一张图片的对话、规划、模型和设置，实时录制。"></td>
</tr>
<tr>
<td align="center">12 GB Android 手机<br>Qwen3.6-35B-A3B · 5-6 tok/s</td>
<td align="center">12 GB iPhone<br>Qwen3.6-35B-A3B · 6 tok/s</td>
</tr>
<tr>
<td align="center" colspan="2"><img src="https://github.com/user-attachments/assets/0e1fd1d2-4976-4ecf-a56f-fee60f5dff74" width="620" alt="Qwen3.6-35B-A3B 在 16 GB Apple silicon 笔记本的桌面应用中实时生成回答，速度为 21 tok/s。"></td>
</tr>
<tr>
<td align="center" colspan="2">16 GB Apple silicon 笔记本<br>Qwen3.6-35B-A3B · 18-24 tok/s</td>
</tr>
</table>

Qwen3.6-35B-A3B 大于每台设备的内存；任何 GGUF 格式的 MoE 模型、任何量化都可以运行。各机器和各版本的速度：[性能](#性能)。

**2021 年的笔记本，没有 GPU 的智能体**：把流行的体素宝塔提示词交给内置智能体，运行在 16 GB 内存、仅用 CPU 的 ThinkPad 上，模型为 Qwen3.6-35B-A3B Q4_K_M。以 2.3 tok/s 写出 988 行，然后在应用的预览中打开页面；加速的部分已在画面上标出。

<p align="center"><img src="https://github.com/user-attachments/assets/1da744d4-dd98-4d14-a76e-50bdf0d9aec4" width="640" alt="内置智能体在一台 15 GB 内存、没有独立显卡的 2021 年 ThinkPad 上，把体素宝塔花园写成一个 HTML 文件，然后页面在应用的预览中旋转。"></p>

## 功能

- **运行装不下的模型。** MoE 模型每个 token 只使用少数几个专家。引擎将每个 token 都需要的权重和最常用的专家保留在内存中，其余从闪存读取。输出与将整个模型放在内存中时相同；测试会对此进行验证。
- **自动配置。** `--auto` 测量机器和模型，选择缓存大小、线程数以及由哪个设备做什么。Plan 界面展示每项选择及其原因。
- **任意 MoE GGUF。** llama.cpp 能加载的都可以，任意量化格式。没有针对单个模型的代码。
- **所有后端。** CPU、Metal、CUDA、HIP、Vulkan、OpenCL 和 Hexagon NPU。在显卡上，最常用的专家保留在 VRAM 中。
- **应用与服务器。** 桌面应用、手机应用，面向编程智能体的 OpenAI 和 Anthropic 兼容服务器，以及桌面应用中自带的智能体。
- **识别图像。** 把模型的投影器文件（`mmproj`）放在模型旁边，服务器在每个 API 上都能读取图像；CLI 使用 `--mmproj` 和 `--image`。llama.cpp 投影器库支持的任意视觉模型，任意量化格式，所有后端。

## 平台

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| 引擎与 CLI | arm64 | arm64（内置于应用中） | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| 应用 | 原生应用（APK） | 原生应用，TestFlight 测试版 | 桌面应用（`.dmg`） | 桌面应用（安装程序） | 桌面应用（AppImage） |
| 加速器 | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan；arm64 上还有 OpenCL 和 Hexagon NPU | CUDA, HIP (AMD ROCm), Vulkan |
| 运行设备 | 一台 12 GB 手机 | 12 GB iPhone | 一台 16 GB 笔记本 | 一台 16 GB 笔记本；用户反馈中的 NVIDIA 笔记本和台式机 | 租用的 8 到 96 GB NVIDIA 显卡，一块 192 GB AMD 显卡（ROCm） |

各平台已实测、已发布和仍待完成的内容：[docs/platforms.md](docs/platforms.md)。

## 与其他引擎的比较

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Android 手机（含 NPU） | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| 仅 CPU | ✅ | ✅ | ❌ | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm，含 MI300X | ✅ | Radeon RX、Strix Halo | R9700、Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| 模型 | 任意 MoE GGUF | 任意 GGUF | 一份列表；自 0.2.23 起可用自己的文件 | 一份列表 | 自有 GGUF | 自有格式；GGUF 需导入 | 列出的模型系列 |
| 超出 RAM 的专家 | 从闪存流式读取 | 操作系统页缓存 | 由其规划器分散到 SSD | 从 SSD 流式读取（DeepSeek V4.1） | 从 SSD 流式读取 | 从磁盘流式读取 | 保存在 RAM 中 |
| 自动配置 | ✅ `--auto`，基于测量 | `--fit` | 按内存选择模型 | 每组 GPU 一个配置文件 | 专家缓存预算 | `coli setup`、`coli tune` | ❌ |

各引擎可运行的平台及其各自报告的速度，核对于 2026-11-28：
[docs/comparison.md](docs/comparison.md)。在同一台机器上与它们的对比：
[性能](#性能)。

## 安装

从[最新版本](https://github.com/Helldez/BigMoeOnEdge/releases/latest)获取：

- **macOS**（Apple 芯片）：打开 `.dmg`，将应用拖到"应用程序"。尚未公证；首次启动所需的一个步骤写在
  dmg 的 README.txt 中。
- **Windows**：运行 `-setup.exe`。无需管理员权限。
- **Linux**：为 `.AppImage` 添加可执行权限后运行。窗口需要 WebKitGTK 4.1；
  `--server` 只运行服务器。
- **Android**：安装 `app-dev-release.apk`。每个版本都会覆盖安装在上一个版本之上。
- **iOS**：加入 [TestFlight 测试版](https://testflight.apple.com/join/fKks3qjJ)（由一位贡献者从发布标签构建），
  或使用 Xcode 从 [examples/ios](examples/ios/README.md) 构建。实验性功能。

打开应用，在 **Models** 中选择一个模型。NVIDIA 或 AMD 显卡可从 **Settings** 获取其后端
（[docs/desktop-app.md](docs/desktop-app.md)）。

仅命令行工具（`bmoe-cli`、`bmoe-server`）：

```bash
curl -fsSL https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.sh | sh
```

```powershell
irm https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.ps1 | iex
```

## 使用

```bash
bmoe-cli -m model.gguf --auto -p "Explain MoE routing."   # plan and run
bmoe-cli -m model.gguf --plan                              # print the plan
bmoe-server -m model.gguf -c 32768                         # the server and its web UI, port 8765
```

服务器支持 OpenAI API（`/v1/chat/completions`、`/v1/responses`）和 Anthropic API（`/v1/messages`），
包括流式输出、工具调用和推理。添加 `--host 0.0.0.0 --api-key KEY` 即可为其他机器提供服务。
参考：[docs/server-api.md](docs/server-api.md)。

在一台常开的机器上，可以改为把它注册为当前登录用户的服务：它随机器启动，恢复时带着它的模型，
并在请求发现没有已加载的模型时重新加载（[作为服务运行](docs/server-api.md#running-as-a-service)）。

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

**编程智能体**需要较大的上下文：约为其首个请求的几倍。opencode 用 32768 足够，Claude Code 用 65536
（[为客户端设定上下文大小](docs/server-api.md#sizing-the-context-for-a-client)）。

<details>
<summary>opencode、Claude Code 和 Codex CLI 设置</summary>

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

在 **Connect apps** 中，应用会写入 opencode 和 Codex CLI 的设置，并显示 Claude Code 所需的设置。

**智能体。** 桌面应用有自己的智能体：它在你选择的文件夹中工作，读取和编辑文件、运行命令；除非你允许，否则在做任何更改前都会先询问。
对话也可以交给 OpenCode、Claude Code、Codex 或 Pi 运行。参见 [docs/agent.md](docs/agent.md)。

## 工作原理

对每个 token，每一层的路由器选出几个专家。引擎最多在三个层级中查找它们，每一层都是下一层的缓存：

- **VRAM**（在显卡上）：每个 token 都要读取的权重，以及最常用的专家。
- **RAM**：专家缓存。没有显卡时，也保存每个 token 都要读取的权重。
- **闪存**（硬盘）：整个模型。

VRAM 缺少的专家从 RAM 复制；RAM 缺少的专家从闪存读取。在手机或 Apple silicon Mac 上，GPU 与 CPU 使用同一块
RAM，因此只有两个层级。能装进显卡的模型会完整地在显卡上运行。
流式读取只读不写，因此不会磨损硬盘。

引擎使用 llama.cpp 的公开 API，因此其量化格式、分词器和对话模板都可直接使用，升级只需更新子模块。
哪些张量是专家从文件中读取（[docs/which-models-stream.md](docs/which-models-stream.md)）。设计：
[docs/architecture.md](docs/architecture.md)。

## 规划器

<p align="center">
  <img src="https://github.com/user-attachments/assets/98e6de3e-e27d-482d-bff1-26fc66074af4" width="820" alt="16 GB Apple silicon 笔记本上运行 Qwen3.6-35B-A3B Q4_K_M 的 Plan 界面：专家从闪存读取，配有 6.6 GiB 缓存，提示词在 GPU 上处理，token 在 CPU 上生成，实测 23.9 tok/s，缓存命中率 94%，以及内存的去向。">
</p>

规划器读取模型的文件头并测量机器：内存、存储速度、每个 CPU、GPU 和 NPU。其规则不指定任何设备或平台，
因此同一份代码会为手机和台式机给出不同的方案。你自己设定的值会被保留。参见
[docs/hardware-planning.md](docs/hardware-planning.md)。

<p align="center">
  <img src="docs/assets/diagrams/plan-zh.png" width="820" alt="规划器：机器和模型输入方案；方案决定每个权重放在哪里（VRAM、RAM 或闪存）、哪个设备处理提示词、哪个生成 token，以及缓存大小和线程数；测量第一个回答，更快的设置保存供下次加载使用。">
</p>

## 性能

解码速度，单位为每秒 token 数，`--auto`，单个流。范围表示多次运行之间的差异。

**在 0.50 上实测**（[bench-data](docs/bench-data/2026-11-25-release-0.50/README.md)）：

| 硬件 | 内存 | 模型 | 磁盘占用 | 专家读取自 | 解码 tok/s |
|---|---|---|---:|---|---:|
| **桌面 GPU**（NVIDIA） | 24 GB + 23 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 156 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | 闪存，GPU 缓存 | 16-19 |
|  |  | Inkling 2 Mini | 17 GB | GPU | 61 |
| **桌面 GPU**（NVIDIA） | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM，GPU 缓存 | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM，GPU 缓存 | 45-51 |

**即将推出**：来自尚未发布的开放 pull request。它们是草稿：数字可能变化，目前安装的版本还达不到。

| 硬件 | 模型 | 之前 | 使用该 PR | PR |
|---|---|---:|---:|---|
| Apple 芯片笔记本，16 GB | Qwen3.8-Flash-Next 125B | 7-9 | 14 | [#741](https://github.com/Helldez/BigMoeOnEdge/pull/741) |
| Apple 芯片笔记本，16 GB | Qwen3.6-35B-A3B | 18-24 | 28-29 | [#741](https://github.com/Helldez/BigMoeOnEdge/pull/741) |
| 桌面 GPU（NVIDIA），12 GB | Qwen3.6-35B-A3B | 52 | 59 | [#741](https://github.com/Helldez/BigMoeOnEdge/pull/741) |
| Apple 芯片笔记本，16 GB | Qwen3.6-35B-A3B，代码，配合草稿模型 | 24 | 38 | [#749](https://github.com/Helldez/BigMoeOnEdge/pull/749), [#755](https://github.com/Helldez/BigMoeOnEdge/pull/755) |
| Apple 芯片笔记本，16 GB | Qwen3.6-35B-A3B，读取 3k token 的提示 | 215 | 367 | [#749](https://github.com/Helldez/BigMoeOnEdge/pull/749) |

**早期版本**，保留到发布测试重新测量为止：

| 硬件 | 内存 | 模型 | 磁盘占用 | 专家读取自 | 解码 tok/s |
|---|---|---|---:|---|---:|
| **Android 手机** | 12 GB | DeepSeek V4 Flash 284B | 91 GB | 闪存 | 1 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | 闪存 | 2-4 |
|  |  | Qwen3.6-35B-A3B | 21 GB | 闪存 | 5-6 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | 闪存 | 6 |
| **Apple silicon 笔记本** | 16 GB | Qwen3.8-Flash-Next 125B | 76 GB | 闪存 | 7-9 |
|  |  | Qwen3.6-35B-A3B | 21 GB | 闪存 | 18-24 |
| **Windows 笔记本** | 16 GB | Qwen3.6-35B-A3B | 21 GB | 闪存 | 5 |
| **桌面 GPU**（NVIDIA） | 12 GB + 128 GB RAM | Qwen3.8-Flash-Next 125B | 84 GB | RAM，GPU 缓存 | 16-17 |
| **桌面 GPU**（NVIDIA） | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | 闪存，GPU 缓存 | 19-21 |
| **桌面 GPU**（NVIDIA） | 24 GB + 96 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM，GPU 缓存 | 70 |
|  |  | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
| **桌面 GPU**（NVIDIA） | 24 GB + 62 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 154 |
|  | 其中 12 GB 空闲 | Qwen3.6-35B-A3B | 21 GB | RAM，GPU 缓存 | 59-67 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  |  | Laguna XS 2.1 33B | 20 GB | GPU | 93-94 |
| **桌面 GPU**（NVIDIA） | 8 GB + 31 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | 闪存，GPU 缓存 | 16 |
|  |  | Qwen3.6-35B-A3B | 21 GB | RAM，GPU 缓存 | 37-44 |
| **两块桌面 GPU**（NVIDIA） | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM，GPU 缓存 | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | 闪存，GPU 缓存 | 5 |
| **数据中心 GPU**（AMD，ROCm） | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

**与其他引擎对比，同一台机器、同一个文件。** 在 Qwen3.6-35B-A3B 上本引擎领先：12 GB 显卡上 55 tok/s
对 Strata 的 41（0.45），24 GB 显卡上 154 对 Lucebox 的 123（0.41）。在 Qwen3.8-Flash-Next 上 Strata 快两到三倍：
12 GB 显卡上 23 对 45，8 GB 显卡上 16 对 49（0.45）。每次运行：[docs/comparison.md](docs/comparison.md#same-machine-same-file)。

方法与每次运行：[docs/benchmarks.md](docs/benchmarks.md)。如需添加你的机器，请运行
`scripts/bench-report.sh model.gguf` 并提交一份
[基准测试报告](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml)。

## 从源码构建

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..
scripts/build-host.sh
build/bin/bmoe-server --open
```

Web UI 用 Vite 8 构建，下限是 Node 22.12：Ubuntu 24.04 自带 18.19，其中的 `node:util` 没有 `styleText`，
构建会在那里停下。请先安装 Node 22（nvm 或 NodeSource），再执行上面的 `ui` 一行；之前 `npm ci` 留下的
`node_modules` 需要删掉（`rm -rf ui/node_modules`）。

llama.cpp 后端只需原样传入一个 CMake 选项：`scripts/build-host.sh -DGGML_VULKAN=ON`
（或 `-DGGML_CUDA=ON`）。测试：`cd build && ctest --output-on-failure`（需要安装了 `gguf` 的 `python3`）。Android：
`scripts/build-android.ps1`，然后在 [examples/android](examples/android) 中构建 APK。在手机上的 Termux 中：
`pkg install git cmake clang make nodejs-lts`，然后按上述步骤执行，改用 `scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`：
为该手机的核心构建一个 CPU 库，而不是每个指令集层级一个模块。更多：[CONTRIBUTING.md](CONTRIBUTING.md)。

## 文档

[docs/](docs/README.md)。建议从 [hardware-planning.md](docs/hardware-planning.md)、
[settings.md](docs/settings.md)、[server-api.md](docs/server-api.md) 和
[limitations.md](docs/limitations.md) 开始。

## 相关工作

AirLLM、Apple 的 *LLM in a flash*、FlexGen、PowerInfer、EdgeMoE，以及
[flash-moe](https://github.com/danveloper/flash-moe)：一个在 Apple silicon 上从 SSD 流式读取 397B MoE 的 Metal 引擎。

## 许可证

Apache-2.0（[LICENSE](LICENSE)）。二进制文件和应用还包含 llama.cpp、ggml 以及采用 MIT、BSD、Apache-2.0 和
SIL OFL 1.1 许可的其他库：[THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES)。

<p align="center"><img src="docs/assets/big-moe-vs-oom.png" width="360" alt="Big Moe 对战 OOM 的街机对决：芯片向内存不足错误投出一个专家。"></p>
