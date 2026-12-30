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
其余部分在模型需要时从闪存读取。它可运行在你已有的硬件上，从手机到数据中心 GPU：仅用 CPU、集成 GPU、NPU，或一块或多块任何厂商的显卡，支持 Android、iOS、macOS、Windows
和 Linux 五种系统。它基于 llama.cpp 构建。

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/how-it-works-dark.gif">
    <img src="docs/assets/screens/how-it-works-light.gif" width="800" alt="四个场景的无声动画。36 GB 的模型和 16 GB 的内存：最常用的专家留在内存中，其余从硬盘读取。16 GB 笔记本的方案：存储、内存、GPU 处理提示词、CPU 生成回答，每秒 20 个 token。同样的图用于手机、单显卡电脑和多显卡电脑。任何 MoE 模型、任何量化，支持 Android、iPhone、Mac、Windows 和 Linux。">
  </picture>
</p>

<p align="center">▶ <a href="https://helldez.github.io/BigMoeOnEdge/#video">观看带配音的完整视频（英语）</a> (2:50)</p>

<table align="center">
<tr>
<td align="center" width="25%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/phone-dark.png">
    <img src="docs/assets/screens/phone-light.png" width="190" alt="一部 12 GB Android 手机上运行 Qwen3.6-35B-A3B 的方案：专家以 4.2 GiB 缓存从闪存流式读取，Hexagon NPU 读取提示词，CPU 写出回答。">
  </picture>
</td>
<td align="center" width="75%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/machine-dark.png">
    <img src="docs/assets/screens/machine-light.png" width="600" alt="一台 16 GB Apple-silicon 笔记本上运行 Qwen3.6-35B-A3B Q4_K_M 的 This machine 界面：专家以 6.5 GiB 缓存从闪存流式读取，提示词在 GPU 上处理，token 在 CPU 上生成。">
  </picture>
</td>
</tr>
<tr>
<td align="center">12 GB Android 手机，Qwen3.6-35B-A3B</td>
<td align="center">16 GB Apple-silicon 笔记本，Qwen3.6-35B-A3B</td>
</tr>
</table>

<table align="center">
<tr>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/desktop-gpu-dark.png">
    <img src="docs/assets/screens/desktop-gpu-light.png" width="400" alt="一台配有 12 GB NVIDIA 显卡和 8 核 CPU 的台式机上的 This machine 界面，Qwen3.6-35B-A3B：显卡容纳 14 层并读取提示词，CPU 借助专家缓存计算其余部分，专家从硬盘流式读取。">
  </picture>
</td>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/two-gpus-dark.png">
    <img src="docs/assets/screens/two-gpus-light.png" width="400" alt="一台配有两块 16 GB NVIDIA 显卡和 64 GB 内存的台式机上的 This machine 界面，Qwen3.8-Flash-Next 125B：每块显卡容纳一半的层和最常用的专家，CPU 从 RAM 缓存中计算显卡未命中的专家。">
  </picture>
</td>
</tr>
<tr>
<td align="center">一块 12 GB 显卡，Qwen3.6-35B-A3B</td>
<td align="center">两块 16 GB 显卡，Qwen3.8-Flash-Next 125B</td>
</tr>
</table>

<p align="center"><sub>引擎为每台机器绘制的方案。笔记本是截图；手机和台式机是设计预览，数字为示例。
实测速度见<a href="#性能">性能</a>。</sub></p>

## 功能

你可以加载 llama.cpp 能加载的任何 MoE GGUF，任意量化格式；引擎没有针对单个模型的代码。
它的输出与将整个模型放在内存中时一致，测试会逐字节比较两者。

你可以把它当作桌面应用或手机应用来用，也可以运行 `bmoe-server`，它支持 OpenAI 和 Anthropic API，编码智能体可以直接连接。
应用还自带一个智能体，添加模型的投影器文件后它也能识别图像。

## 平台

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| 引擎与 CLI | arm64 | arm64（内置于应用中） | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| 应用 | 原生应用（APK） | 原生应用，TestFlight 测试版 | 桌面应用（`.dmg`） | 桌面应用（安装程序） | 桌面应用（AppImage） |
| 加速器 | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan；arm64 上还有 OpenCL 和 Hexagon NPU | CUDA, HIP (AMD ROCm), Vulkan |
| 运行设备 | 一台 12 GB 手机 | 12 GB iPhone | 一台 16 GB 笔记本 | 一台 16 GB 笔记本；用户反馈中的 NVIDIA 笔记本和台式机 | 租用的 4 到 96 GB NVIDIA 显卡（一次一块或两块），一台 GB10 主机（aarch64），一块 192 GB AMD 显卡（ROCm） |

各平台已实测、已发布和仍待完成的内容：[docs/platforms.md](docs/platforms.md)。

## 与其他引擎的比较

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Android 手机（含 NPU） | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| 仅 CPU | ✅ | ✅ | CPU + SSD 模式 | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm，含 MI300X | ✅ | Radeon RX、Strix Halo | R9700、Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| 模型 | 任意 MoE GGUF | 任意 GGUF | 一份列表；自 0.2.23 起可用自己的文件 | 一份列表 | 自有 GGUF | 自有格式；GGUF 需导入 | 列出的模型系列 |
| 超出 RAM 的专家 | 从闪存流式读取，缓存于 RAM 和 VRAM | 操作系统页缓存；GPU 专家缓存之后从磁盘读取 | 由其规划器分散到 SSD | 从 SSD 流式读取（DeepSeek V4.1） | 从 SSD 流式读取 | 从磁盘流式读取 | 保存在 RAM 中 |
| 自动配置 | ✅ `--auto`，基于测量 | `--fit` | 按内存选择模型 | 每组 GPU 一个配置文件 | 专家缓存预算 | `coli setup`、`coli tune` | ❌ |

核对于 2026-12-09，依据各项目自己的页面。各引擎可运行的平台、各自报告的速度以及同机运行：
[docs/comparison.md](docs/comparison.md)。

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

打开应用，在 **Models** 中选择一个模型。NVIDIA 或 AMD 显卡可从 **Settings › Graphics and updates** 获取其后端
（[desktop-app.md](docs/desktop-app.md)）。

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
包括流式输出、工具调用、推理和图像。`--host 0.0.0.0 --api-key KEY` 可为其他机器提供服务；
`bmoe-server service install` 把它注册为当前登录用户的服务，使其保持运行
（[server-api.md](docs/server-api.md)）。

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

要使用编程智能体，打开 **Server & apps** 并点击 **Connect**：它会为本引擎设置 Claude Code、Codex CLI、OpenCode、Pi、
Oh My Pi、Cline、Hermes Agent 或 OpenClaw，并且不改动该智能体的默认模型。**Disconnect** 会恢复它的设置。
在没有屏幕的服务器上，`bmoe-server connect <agent>` 效果相同
（[agent.md](docs/agent.md#connecting-other-apps)）。智能体需要较大的上下文：OpenCode 用 32768 就够，Claude Code 用 65536。

应用自带的智能体在你选择的文件夹中工作：读取和编辑文件、运行命令；除非你允许，否则在做任何更改前都会先询问
（[agent.md](docs/agent.md)）。

## 工作原理

对每个 token，每一层的路由器选出几个专家。引擎最多在三个层级中查找它们，每一层都是下一层的缓存：

- VRAM（在自带显存的 GPU 上）：每个 token 都要读取的权重，以及最常用的专家。
- RAM：专家缓存；没有这类 GPU 时，也保存每个 token 都要读取的权重。
- 闪存：整个模型，原地读取。引擎从不向它写入，因此不会磨损硬盘。

集成 GPU 与 CPU 共用 RAM，因此只有两个层级；能装进 GPU 自身显存的模型会完整地在该 GPU 上运行。
引擎使用 llama.cpp 的公开 API，因此其量化格式、分词器和对话模板都可直接使用，哪些张量是专家从文件中读取
（[which-models-stream.md](docs/which-models-stream.md)、[architecture.md](docs/architecture.md)）。

## 规划器

使用 `--auto` 时，规划器读取模型的文件头并测量机器：内存、存储速度、每个 CPU、GPU 和 NPU。它据此决定每个权重放在哪里、
哪个设备读取提示词、哪个设备写出回答，以及缓存大小和线程数。它会为第一个回答计时，并把更快的设置保存下来供下次加载使用。
其规则不指定任何设备或平台，因此同一份代码会为手机和台式机给出不同的方案，你自己设定的值也会被保留。
**Machine** 界面展示每项选择及其原因（[hardware-planning.md](docs/hardware-planning.md)）。

## 性能

解码速度，单位为每秒 token 数，`--auto`，单个流；范围表示从文字到代码，或多次运行之间的差异。

| 机器 | 内存 | 模型 | 磁盘占用 | 专家读取自 | 解码 tok/s |
|---|---|---|---:|---|---:|
| **Android 手机** | 12 GB | Qwen3.6-35B-A3B | 21 GB | 闪存 | 5-6 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | 闪存 | 2-4 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | 闪存 | 1 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | 闪存 | 6 |
| **Apple silicon 笔记本** | 16 GB | Qwen3.6-35B-A3B | 21 GB | 闪存 | 18-24 |
|  |  | Qwen3.8-Flash-Next 125B | 62 GB | 闪存，GPU 缓存 | 14 |
| **Windows 笔记本** | 16 GB | Qwen3.6-35B-A3B | 21 GB | 闪存 | 5 |
| **RTX 5090** | 32 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 239-307 |
| **RTX 4090** | 24 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 168-225 |
| **RTX 3090** | 24 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 126-172 |
|  |  | Inkling 2 Mini | 18 GB | GPU | 87 |
| **RTX 5070 Ti** | 16 GB + 125 GB RAM | Qwen4-35B-A3B | 29 GB | RAM，GPU 缓存 | 111-114 |
| **RTX 5070** | 12 GB + 126 GB RAM | Qwen4-35B-A3B | 29 GB | RAM，GPU 缓存 | 91-92 |
| **RTX 3060** | 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | RAM，GPU 缓存 | 55 |
| **2 × RTX 3060** | 2 × 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 76-100 |
| **2 × RTX 3070** | 2 × 8 GB + 503 GB RAM | Qwen4-35B-A3B | 29 GB | RAM，GPU 缓存 | 59-60 |
| **GTX 1650** | 4 GB + 62 GB RAM | Qwen4-35B-A3B 3-bit | 25 GB | RAM | 9-13 |
| **NVIDIA, 24 GB** | 24 GB + 96 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM，GPU 缓存 | 70 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  | 24 GB + 23 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | 闪存，GPU 缓存 | 16-19 |
| **NVIDIA, 16 GB** | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | 闪存，GPU 缓存 | 19-21 |
| **NVIDIA, 12 GB** | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM，GPU 缓存 | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM，GPU 缓存 | 45-51 |
| **NVIDIA, 8 GB** | 8 GB + 31 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM，GPU 缓存 | 37-44 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | 闪存，GPU 缓存 | 16 |
| **2 × NVIDIA, 16 GB** | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM，GPU 缓存 | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | 闪存，GPU 缓存 | 5 |
| **GB10 主机**（DGX Spark 级） | 128 GB 共享 | Qwen3.8-Flash-Next 125B | 62 GB | GPU | 37-40 |
| **AMD, ROCm** | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

方法：[benchmarks.md](docs/benchmarks.md)；与其他引擎在同一台机器上的对比运行：[comparison.md](docs/comparison.md#same-machine-same-file)。如需添加你的机器，请运行 `scripts/bench-report.sh model.gguf`
并提交一份[基准测试报告](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml)。

## 从源码构建

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..     # Node 22.12 or newer
scripts/build-host.sh                          # add -DGGML_CUDA=ON, -DGGML_VULKAN=ON, ...
build/bin/bmoe-server --open
```

测试：`cd build && ctest --output-on-failure`（需要安装了 `gguf` 的 `python3`）。Android：
`scripts/build-android.ps1`，然后在 [examples/android](examples/android) 中构建 APK；在手机上的 Termux 中，
`pkg install git cmake clang make nodejs-lts`，然后按上述步骤执行，改用
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`。更多：
[CONTRIBUTING.md](CONTRIBUTING.md)。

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
