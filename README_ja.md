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
  <a href="https://github.com/Helldez/BigMoeOnEdge/releases/latest"><img src="https://img.shields.io/github/v/release/Helldez/BigMoeOnEdge" alt="最新リリース"></a>
  <a href="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml"><img src="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Helldez/BigMoeOnEdge" alt="ライセンス"></a>
</p>
<p align="center"><a href="README.md">English</a> · <a href="README_zh.md">中文</a> · <a href="README_ja.md">日本語</a> · <a href="README_es.md">Español</a> · <a href="README_fr.md">Français</a> · <a href="README_it.md">Italiano</a></p>

> これは翻訳です。英語版 README が正であり、そちらの方が新しい場合があります。

デバイスのメモリより大きな Mixture-of-Experts モデルを実行します。エンジンは、すべてのトークンで必要な重みと、よく使われるエキスパートをメモリに保持し、
残りはモデルが求めるときにフラッシュから読み込みます。手持ちのハードウェアで動作します。スマートフォンからデータセンター GPU まで、CPU のみ、内蔵 GPU、NPU、
または任意のベンダーのグラフィックカード 1 枚以上で、Android、iOS、macOS、Windows、Linux に対応します。llama.cpp の上に構築されています。

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/how-it-works-dark.gif">
    <img src="docs/assets/screens/how-it-works-light.gif" width="800" alt="4 つの場面からなる無音のアニメーション。36 GB のモデルと 16 GB のメモリ：よく使われるエキスパートはメモリに残り、残りはドライブから読み込まれる。16 GB のノート PC のプラン：ストレージ、メモリ、プロンプトは GPU、回答は CPU、毎秒 20 トークン。同じ図をスマートフォン、カード 1 枚の PC、複数カードでも示す。あらゆる MoE モデルと量子化に対応し、Android、iPhone、Mac、Windows、Linux で動作する。">
  </picture>
</p>

<p align="center">▶ <a href="https://helldez.github.io/BigMoeOnEdge/#video">音声付きの完全版動画を見る（英語）</a> (2:50)</p>

<table align="center">
<tr>
<td align="center" width="25%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/phone-dark.png">
    <img src="docs/assets/screens/phone-light.png" width="190" alt="12 GB の Android スマートフォンで Qwen3.6-35B-A3B を実行したときのプラン：エキスパートは 4.2 GiB のキャッシュを使ってフラッシュからストリーミングされ、Hexagon NPU がプロンプトを読み、CPU が回答を書きます。">
  </picture>
</td>
<td align="center" width="75%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/machine-dark.png">
    <img src="docs/assets/screens/machine-light.png" width="600" alt="16 GB の Apple silicon ノート PC で Qwen3.6-35B-A3B Q4_K_M を実行したときの Machine 画面：エキスパートは 6.5 GiB のキャッシュを使ってフラッシュからストリーミングされ、プロンプトは GPU、トークンは CPU で処理されます。">
  </picture>
</td>
</tr>
<tr>
<td align="center">12 GB Android スマートフォン、Qwen3.6-35B-A3B</td>
<td align="center">16 GB Apple silicon ノート PC、Qwen3.6-35B-A3B</td>
</tr>
</table>

<table align="center">
<tr>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/desktop-gpu-dark.png">
    <img src="docs/assets/screens/desktop-gpu-light.png" width="400" alt="12 GB の NVIDIA カードと 8 コア CPU を積んだデスクトップでの Machine 画面、Qwen3.6-35B-A3B：カードは 14 層を保持してプロンプトを読み、CPU はエキスパートキャッシュを使って残りを計算し、エキスパートはドライブからストリーミングされます。">
  </picture>
</td>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/two-gpus-dark.png">
    <img src="docs/assets/screens/two-gpus-light.png" width="400" alt="16 GB の NVIDIA カード 2 枚と 64 GB の RAM を積んだデスクトップでの Machine 画面、Qwen3.8-Flash-Next 125B：各カードが層の半分とよく使われるエキスパートを保持し、CPU はカードにないエキスパートを RAM のキャッシュから計算します。">
  </picture>
</td>
</tr>
<tr>
<td align="center">12 GB カード 1 枚、Qwen3.6-35B-A3B</td>
<td align="center">16 GB カード 2 枚、Qwen3.8-Flash-Next 125B</td>
</tr>
</table>

<p align="center"><sub>エンジンが各マシンに対して描くプラン。ノート PC はキャプチャで、スマートフォンとデスクトップは
数値が例のデザインプレビューです。計測した速度は<a href="#パフォーマンス">パフォーマンス</a>にあります。</sub></p>

## できること

llama.cpp が読み込める MoE GGUF なら、どの量子化でも読み込めます。エンジンにモデルごとのコードはありません。
答えはモデル全体をメモリに置いた場合と一致し、テストで両者をバイト単位で比較しています。

デスクトップアプリまたはスマートフォンアプリとして使えます。`bmoe-server` として動かすこともでき、OpenAI と Anthropic の API に対応しているので、
コーディングエージェントから接続できます。アプリには独自のエージェントも入っていて、モデルのプロジェクターファイルを追加すると画像も読めます。

## プラットフォーム

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| エンジンと CLI | arm64 | arm64（アプリ内） | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| アプリ | ネイティブアプリ（APK） | ネイティブアプリ、TestFlight ベータ | デスクトップアプリ（`.dmg`） | デスクトップアプリ（インストーラー） | デスクトップアプリ（AppImage） |
| アクセラレーター | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan。arm64 では OpenCL と Hexagon NPU | CUDA, HIP (AMD ROCm), Vulkan |
| 実行環境 | 12 GB スマートフォン | 12 GB iPhone | 16 GB ノート PC | 16 GB ノート PC。フィールドレポートでは NVIDIA のノート PC とデスクトップ | レンタルした 4〜96 GB の NVIDIA カード（一度に 1 枚または 2 枚）、GB10 マシン（aarch64）、192 GB の AMD カード（ROCm） |

それぞれで計測済みのもの、提供済みのもの、まだ残っているもの：[docs/platforms.md](docs/platforms.md)。

## 他のエンジンとの比較

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Android スマートフォン（NPU も） | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| CPU のみ | ✅ | ✅ | CPU + SSD モード | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm、MI300X も | ✅ | Radeon RX、Strix Halo | R9700、Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| モデル | GGUF の任意の MoE | 任意の GGUF | リスト掲載のモデル。0.2.23 以降は自分のファイルも | リスト掲載のモデル | 独自の GGUF | 独自形式。GGUF はインポートで | リスト掲載のファミリー |
| RAM を超えるエキスパート | フラッシュからストリーミングし、RAM と VRAM にキャッシュ | OS のページキャッシュ。GPU のエキスパートキャッシュの背後でディスクから読み込み | プランナーが SSD に分散 | SSD からストリーミング（DeepSeek V4.1） | SSD からストリーミング | ディスクからストリーミング | RAM に保持 |
| 自動設定 | ✅ `--auto`、計測に基づく | `--fit` | メモリに応じてモデルを選択 | GPU の組み合わせごとのプロファイル | エキスパートキャッシュの予算 | `coli setup`、`coli tune` | ❌ |

2026-12-09 に各プロジェクト自身のページで確認しました。各エンジンが動作する環境、それぞれが公表している速度、
同じマシンでの実行結果：[docs/comparison.md](docs/comparison.md)。

## インストール

[最新リリース](https://github.com/Helldez/BigMoeOnEdge/releases/latest)から：

- **macOS**（Apple silicon）：`.dmg` を開き、アプリをアプリケーションにドラッグします。まだ公証されていません。
  初回起動に必要な 1 つの手順は dmg 内の README.txt にあります。
- **Windows**：`-setup.exe` を実行します。管理者権限は不要です。
- **Linux**：`.AppImage` に実行権限を付けて実行します。ウィンドウには WebKitGTK 4.1 が必要です。
  `--server` でサーバーのみを実行します。
- **Android**：`app-dev-release.apk` をインストールします。各リリースは前のバージョンの上にインストールされます。
- **iOS**：コントリビューターがリリースタグからビルドしている [TestFlight ベータ](https://testflight.apple.com/join/fKks3qjJ)に参加するか、
  [examples/ios](examples/ios/README.md) から Xcode でビルドします。実験的な対応です。

アプリを開き、**Models** でモデルを選びます。NVIDIA や AMD のカードは、そのバックエンドを
**Settings › Graphics and updates** から入手します（[desktop-app.md](docs/desktop-app.md)）。

コマンドラインツール（`bmoe-cli`、`bmoe-server`）のみ：

```bash
curl -fsSL https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.sh | sh
```

```powershell
irm https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.ps1 | iex
```

## 使い方

```bash
bmoe-cli -m model.gguf --auto -p "Explain MoE routing."   # plan and run
bmoe-cli -m model.gguf --plan                              # print the plan
bmoe-server -m model.gguf -c 32768                         # the server and its web UI, port 8765
```

サーバーは OpenAI API（`/v1/chat/completions`、`/v1/responses`）と Anthropic API（`/v1/messages`）に対応し、
ストリーミング、ツール呼び出し、推論（reasoning）、画像を扱えます。`--host 0.0.0.0 --api-key KEY` で他のマシンにも提供できます。
`bmoe-server service install` は、ログインユーザーのサービスとして常時実行します
（[server-api.md](docs/server-api.md)）。

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

コーディングエージェントを使うには、**Server & apps** を開いて **Connect** を押します。Claude Code、Codex CLI、OpenCode、Pi、
Oh My Pi、Cline、Hermes Agent、OpenClaw がこのエンジン向けに設定され、エージェントの既定のモデルはそのままです。
**Disconnect** で設定が元に戻ります。画面のないサーバーでは `bmoe-server connect <agent>` で同じことができます
（[agent.md](docs/agent.md#connecting-other-apps)）。エージェントには大きなコンテキストが必要です：
OpenCode は 32768 で足り、Claude Code は 65536 です。

アプリ自身のエージェントは選んだフォルダーの中で作業し、ファイルを読んで編集し、コマンドを実行します。許可しない限り、
何かを変更する前に確認を求めます（[agent.md](docs/agent.md)）。

## 仕組み

各トークンで、各層のルーターがいくつかのエキスパートを選びます。エンジンはそれを最大 3 つの階層で探します。それぞれが
下の階層のキャッシュです：

- VRAM（専用メモリを持つ GPU の場合）：すべてのトークンが読む重みと、よく使われるエキスパート。
- RAM：エキスパートのキャッシュ。そのような GPU がない場合は、すべてのトークンが読む重みも置きます。
- フラッシュ：モデル全体を、その場で読み込みます。エンジンは書き込みを一切行わないので、ドライブを消耗させません。

内蔵 GPU は CPU と RAM を共有するため、階層は 2 つです。GPU 自身のメモリに収まるモデルは、
すべてその GPU 上で実行されます。エンジンは llama.cpp の公開 API を使用しているため、その量子化、トークナイザー、
チャットテンプレートがそのまま動作し、どのテンソルがエキスパートかはファイルから読み取ります
（[which-models-stream.md](docs/which-models-stream.md)、[architecture.md](docs/architecture.md)）。

## プランナー

`--auto` を付けると、プランナーはモデルのヘッダーを読み、マシンを計測します：メモリ、ストレージ速度、各 CPU・GPU・NPU。
そこから、各重みの置き場所、プロンプトを読むデバイスと回答を書くデバイス、キャッシュサイズ、スレッド数を決めます。
最初の回答の時間を計り、速かった方を次回の読み込みのために保存します。ルールは特定のデバイスやプラットフォームを名指ししないため、
同じコードからスマートフォンとデスクトップに異なるプランが導かれ、自分で設定した値は維持されます。
**Machine** 画面には、それぞれの選択とその理由が表示されます（[hardware-planning.md](docs/hardware-planning.md)）。

## パフォーマンス

デコード速度（トークン/秒）、`--auto`、ストリーム 1 本。範囲は、文章からコードまで、または複数回の実行でのばらつきです。

| マシン | メモリ | モデル | ディスク上のサイズ | エキスパートの読み出し元 | デコード tok/s |
|---|---|---|---:|---|---:|
| **Android スマートフォン** | 12 GB | Qwen3.6-35B-A3B | 21 GB | フラッシュ | 5-6 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | フラッシュ | 2-4 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | フラッシュ | 1 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | フラッシュ | 6 |
| **Apple silicon ノート PC** | 16 GB | Qwen3.6-35B-A3B | 21 GB | フラッシュ | 18-24 |
|  |  | Qwen3.8-Flash-Next 125B | 62 GB | フラッシュ、GPU キャッシュ | 14 |
| **Windows ノート PC** | 16 GB | Qwen3.6-35B-A3B | 21 GB | フラッシュ | 5 |
| **RTX 5090** | 32 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 239-307 |
| **RTX 4090** | 24 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 168-225 |
| **RTX 3090** | 24 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 126-172 |
|  |  | Inkling 2 Mini | 18 GB | GPU | 87 |
| **RTX 5070 Ti** | 16 GB + 125 GB RAM | Qwen4-35B-A3B | 29 GB | RAM、GPU キャッシュ | 111-114 |
| **RTX 5070** | 12 GB + 126 GB RAM | Qwen4-35B-A3B | 29 GB | RAM、GPU キャッシュ | 91-92 |
| **RTX 3060** | 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | RAM、GPU キャッシュ | 55 |
| **2 × RTX 3060** | 2 × 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 76-100 |
| **2 × RTX 3070** | 2 × 8 GB + 503 GB RAM | Qwen4-35B-A3B | 29 GB | RAM、GPU キャッシュ | 59-60 |
| **GTX 1650** | 4 GB + 62 GB RAM | Qwen4-35B-A3B 3-bit | 25 GB | RAM | 9-13 |
| **NVIDIA、24 GB** | 24 GB + 96 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM、GPU キャッシュ | 70 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  | 24 GB + 23 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | フラッシュ、GPU キャッシュ | 16-19 |
| **NVIDIA、16 GB** | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | フラッシュ、GPU キャッシュ | 19-21 |
| **NVIDIA、12 GB** | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM、GPU キャッシュ | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM、GPU キャッシュ | 45-51 |
| **NVIDIA、8 GB** | 8 GB + 31 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM、GPU キャッシュ | 37-44 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | フラッシュ、GPU キャッシュ | 16 |
| **2 × NVIDIA、16 GB** | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM、GPU キャッシュ | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | フラッシュ、GPU キャッシュ | 5 |
| **GB10 マシン**（DGX Spark クラス） | 128 GB 共有 | Qwen3.8-Flash-Next 125B | 62 GB | GPU | 37-40 |
| **AMD、ROCm** | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

計測方法：[benchmarks.md](docs/benchmarks.md)、同じマシンでの他のエンジンとの比較実行：[comparison.md](docs/comparison.md#same-machine-same-file)。自分のマシンを追加するには、`scripts/bench-report.sh model.gguf` を実行して
[ベンチマークレポート](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml)を作成してください。

## ソースからのビルド

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..     # Node 22.12 or newer
scripts/build-host.sh                          # add -DGGML_CUDA=ON, -DGGML_VULKAN=ON, ...
build/bin/bmoe-server --open
```

テスト：`cd build && ctest --output-on-failure`（`gguf` を入れた `python3` が必要）。Android：
`scripts/build-android.ps1` の後、[examples/android](examples/android) で APK をビルドします。スマートフォン上の Termux では
`pkg install git cmake clang make nodejs-lts` を実行し、続けて上の手順を
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF` で実行します。詳しくは
[CONTRIBUTING.md](CONTRIBUTING.md)。

## ドキュメント

[docs/](docs/README.md)。まずは [hardware-planning.md](docs/hardware-planning.md)、
[settings.md](docs/settings.md)、[server-api.md](docs/server-api.md)、
[limitations.md](docs/limitations.md) から始めてください。

## 先行研究

AirLLM、Apple の *LLM in a flash*、FlexGen、PowerInfer、EdgeMoE、そして
[flash-moe](https://github.com/danveloper/flash-moe)。flash-moe は Apple silicon 上で 397B の MoE を SSD から
ストリーミングする Metal エンジンです。

## ライセンス

Apache-2.0（[LICENSE](LICENSE)）。バイナリとアプリには、MIT、BSD、Apache-2.0、SIL OFL 1.1 の下で提供される llama.cpp、
ggml、その他のライブラリも含まれます：[THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES)。
