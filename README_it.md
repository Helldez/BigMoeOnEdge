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
  <a href="https://github.com/Helldez/BigMoeOnEdge/releases/latest"><img src="https://img.shields.io/github/v/release/Helldez/BigMoeOnEdge" alt="Ultima release"></a>
  <a href="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml"><img src="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Helldez/BigMoeOnEdge" alt="Licenza"></a>
</p>

<p align="center"><a href="README.md">English</a> · <a href="README_zh.md">中文</a> · <a href="README_ja.md">日本語</a> · <a href="README_es.md">Español</a> · <a href="README_fr.md">Français</a> · <a href="README_it.md">Italiano</a></p>

Questa è una traduzione; il README in inglese è il riferimento e potrebbe essere più aggiornato.

Esegui modelli Mixture-of-Experts più grandi della memoria del tuo dispositivo. Il motore tiene in memoria
i pesi che servono a ogni token e gli esperti più usati, e legge il resto dalla flash quando il modello ne ha
bisogno. Funziona sull'hardware che hai già, da un telefono a una GPU da data center: la sola CPU, una GPU
integrata, una NPU, o una o più schede grafiche di qualsiasi produttore, su Android, iOS, macOS, Windows e
Linux. È costruito su llama.cpp.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/how-it-works-dark.gif">
    <img src="docs/assets/screens/how-it-works-light.gif" width="800" alt="Un disegno muto in quattro scene. Un modello da 36 GB e 16 GB di memoria: gli esperti più usati restano in memoria, il resto si legge dal disco. Il piano per un portatile da 16 GB: disco, memoria, GPU per il prompt, CPU per la risposta, 20 token al secondo. Lo stesso piano su un telefono, un PC con una scheda e più schede. Qualsiasi modello MoE, qualsiasi quantizzazione, su Android, iPhone, Mac, Windows e Linux.">
  </picture>
</p>

<p align="center">▶ <a href="https://helldez.github.io/BigMoeOnEdge/#video">Guarda il video completo, con la voce (in inglese)</a> (2:50)</p>

<table align="center">
<tr>
<td align="center" width="25%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/phone-dark.png">
    <img src="docs/assets/screens/phone-light.png" width="190" alt="Il piano su un telefono Android da 12 GB con Qwen3.6-35B-A3B: gli esperti arrivano in streaming dalla flash con una cache da 4,2 GiB, la Hexagon NPU legge il prompt e la CPU scrive la risposta.">
  </picture>
</td>
<td align="center" width="75%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/machine-dark.png">
    <img src="docs/assets/screens/machine-light.png" width="600" alt="La schermata Machine su un portatile Apple silicon da 16 GB con Qwen3.6-35B-A3B Q4_K_M: gli esperti arrivano in streaming dalla flash con una cache da 6,5 GiB, il prompt sulla GPU e i token sulla CPU.">
  </picture>
</td>
</tr>
<tr>
<td align="center">Telefono Android da 12 GB, Qwen3.6-35B-A3B</td>
<td align="center">Portatile Apple silicon da 16 GB, Qwen3.6-35B-A3B</td>
</tr>
</table>

<table align="center">
<tr>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/desktop-gpu-dark.png">
    <img src="docs/assets/screens/desktop-gpu-light.png" width="400" alt="La schermata Machine su un desktop con una scheda NVIDIA da 12 GB e una CPU a 8 core, Qwen3.6-35B-A3B: la scheda tiene 14 layer e legge il prompt, la CPU calcola il resto con la cache degli esperti, gli esperti arrivano in streaming dal disco.">
  </picture>
</td>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/two-gpus-dark.png">
    <img src="docs/assets/screens/two-gpus-light.png" width="400" alt="La schermata Machine su un desktop con due schede NVIDIA da 16 GB e 64 GB di RAM, Qwen3.8-Flash-Next 125B: ogni scheda tiene metà dei layer e gli esperti più usati, la CPU calcola dalla cache in RAM gli esperti che le schede non hanno.">
  </picture>
</td>
</tr>
<tr>
<td align="center">Una scheda da 12 GB, Qwen3.6-35B-A3B</td>
<td align="center">Due schede da 16 GB, Qwen3.8-Flash-Next 125B</td>
</tr>
</table>

<p align="center"><sub>Il piano che il motore disegna per ogni macchina. Il portatile è una cattura; il telefono e i desktop sono
anteprime di design con cifre di esempio. Le velocità misurate sono in <a href="#prestazioni">Prestazioni</a>.</sub></p>

## Cosa fa

Carichi qualsiasi GGUF MoE che llama.cpp sa aprire, in qualsiasi quantizzazione; il motore non ha
codice specifico per modello. Le risposte sono identiche a quelle del modello tenuto intero in memoria:
i test le confrontano byte per byte.

Lo usi come app desktop o per telefono, oppure come `bmoe-server`, che parla le API di OpenAI e
Anthropic, così gli agenti di programmazione possono collegarsi. L'app ha anche un suo agente e legge le
immagini se aggiungi il file proiettore del modello.

## Piattaforme

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| Motore e CLI | arm64 | arm64 (nell'app) | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| App | app nativa (APK) | app nativa, beta TestFlight | app desktop (`.dmg`) | app desktop (installer) | app desktop (AppImage) |
| Acceleratori | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan; OpenCL e Hexagon NPU su arm64 | CUDA, HIP (AMD ROCm), Vulkan |
| Provato su | un telefono da 12 GB | iPhone da 12 GB | un portatile da 16 GB | un portatile da 16 GB; portatili e desktop NVIDIA nelle segnalazioni degli utenti | schede NVIDIA a noleggio da 4 a 96 GB, una o due alla volta, una macchina GB10 (aarch64), una scheda AMD da 192 GB (ROCm) |

Cosa è misurato, distribuito o ancora da fare su ciascuna: [docs/platforms.md](docs/platforms.md).

## Il confronto

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Telefono Android (anche NPU) | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| Solo CPU | ✅ | ✅ | modalità CPU + SSD | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm, anche MI300X | ✅ | Radeon RX, Strix Halo | R9700, Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| Modelli | qualsiasi GGUF MoE | qualsiasi GGUF | un elenco; il tuo file dalla 0.2.23 | un elenco | i suoi GGUF | formato suo; GGUF per importazione | famiglie elencate |
| Esperti oltre la RAM | in streaming dalla flash, in cache in RAM e VRAM | page cache del sistema operativo; letti dal disco dietro la sua cache degli esperti su GPU | sparsi su SSD dal suo planner | in streaming da SSD (DeepSeek V4.1) | in streaming da SSD | in streaming dal disco | tenuti in RAM |
| Si configura da solo | ✅ `--auto`, da misure | `--fit` | sceglie il modello per memoria | un profilo per ogni insieme di GPU | budget della cache degli esperti | `coli setup`, `coli tune` | ❌ |

Verificato il 2026-12-09 sulle pagine di ciascun progetto. Su cosa gira ognuno, le velocità che riporta e
i run sulla stessa macchina: [docs/comparison.md](docs/comparison.md).

## Installazione

Dall'[ultima release](https://github.com/Helldez/BigMoeOnEdge/releases/latest):

- **macOS** (Apple silicon): apri il `.dmg` e trascina l'app in Applicazioni. Non è ancora notarizzata;
  il README.txt del dmg descrive l'unico passo per il primo avvio.
- **Windows**: esegui il `-setup.exe`. Senza diritti di amministratore.
- **Linux**: rendi eseguibile l'`.AppImage` e avvialo. La finestra richiede WebKitGTK 4.1;
  `--server` avvia solo il server.
- **Android**: installa `app-dev-release.apk`. Ogni release si installa sopra la precedente.
- **iOS**: entra nella [beta TestFlight](https://testflight.apple.com/join/fKks3qjJ), compilata dai tag di
  release da un contributore, oppure compila l'app con Xcode da [examples/ios](examples/ios/README.md).
  Sperimentale.

Apri l'app e scegli un modello in **Models**. Una scheda NVIDIA o AMD riceve il suo backend da
**Settings › Graphics and updates** ([desktop-app.md](docs/desktop-app.md)).

Solo gli strumenti da riga di comando (`bmoe-cli`, `bmoe-server`):

```bash
curl -fsSL https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.sh | sh
```

```powershell
irm https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.ps1 | iex
```

## Uso

```bash
bmoe-cli -m model.gguf --auto -p "Explain MoE routing."   # plan and run
bmoe-cli -m model.gguf --plan                              # print the plan
bmoe-server -m model.gguf -c 32768                         # the server and its web UI, port 8765
```

Il server parla l'API OpenAI (`/v1/chat/completions`, `/v1/responses`) e quella Anthropic
(`/v1/messages`), con streaming, chiamate a strumenti, reasoning e immagini. `--host 0.0.0.0 --api-key KEY`
serve altre macchine; `bmoe-server service install` lo tiene attivo come servizio del tuo utente
([server-api.md](docs/server-api.md)).

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

Per usare un agente di coding, apri **Server & apps** e premi **Connect**: configura Claude Code, Codex CLI,
OpenCode, Pi, Oh My Pi, Cline, Hermes Agent o OpenClaw per questo motore e lascia stare il modello
predefinito dell'agente. **Disconnect** ripristina le sue impostazioni. Su un server senza schermo,
`bmoe-server connect <agent>` fa lo stesso ([agent.md](docs/agent.md#connecting-other-apps)). Gli agenti
hanno bisogno di un contesto ampio: 32768 basta per OpenCode, 65536 per Claude Code.

L'agente dell'app lavora in una cartella che scegli: legge e modifica file ed esegue comandi, e chiede prima
di cambiare qualcosa, a meno che tu non lo consenta ([agent.md](docs/agent.md)).

## Come funziona

Per ogni token, il router di ogni layer sceglie pochi esperti. Il motore li cerca in un massimo di tre
livelli, ciascuno una cache per quello sottostante:

- VRAM, su una GPU con memoria propria: i pesi che ogni token legge e gli esperti più usati.
- RAM: una cache di esperti, e i pesi che ogni token legge quando non c'è una GPU così.
- Flash: l'intero modello, letto sul posto. Il motore non vi scrive mai, quindi non usura il disco.

Una GPU integrata condivide la RAM con la CPU, quindi i livelli sono due; un
modello che entra nella memoria propria di una GPU gira tutto su di essa. Il motore usa l'API pubblica di llama.cpp, quindi le
sue quantizzazioni, i tokenizer e i chat template funzionano senza modifiche, e quali tensori sono esperti
viene letto dal file ([which-models-stream.md](docs/which-models-stream.md),
[architecture.md](docs/architecture.md)).

## Il planner

Con `--auto` il planner legge l'header del modello e misura la macchina: memoria, velocità dello storage, ogni CPU, GPU
e NPU. Da questi dati decide dove vive ogni peso, quale dispositivo legge il prompt e quale scrive la risposta, le
dimensioni delle cache e i thread. Misura il tempo della prima risposta e conserva ciò che è stato più veloce per il
prossimo caricamento. Le sue regole non nominano alcun dispositivo o piattaforma, quindi un telefono e un
desktop ricevono piani diversi dallo stesso codice, e mantiene i valori che imposti tu. La schermata **Machine** mostra
ogni scelta e il motivo ([hardware-planning.md](docs/hardware-planning.md)).

## Prestazioni

Decodifica in token al secondo, `--auto`, un solo flusso; un intervallo copre da prosa a codice, oppure i run.

| Macchina | Memoria | Modello | Su disco | Esperti da | Decodifica tok/s |
|---|---|---|---:|---|---:|
| **Telefono Android** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5-6 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | flash | 2-4 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash | 1 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 6 |
| **Portatile Apple silicon** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 18-24 |
|  |  | Qwen3.8-Flash-Next 125B | 62 GB | flash, cache GPU | 14 |
| **Portatile Windows** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5 |
| **RTX 5090** | 32 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 239-307 |
| **RTX 4090** | 24 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 168-225 |
| **RTX 3090** | 24 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 126-172 |
|  |  | Inkling 2 Mini | 18 GB | GPU | 87 |
| **RTX 5070 Ti** | 16 GB + 125 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, cache GPU | 111-114 |
| **RTX 5070** | 12 GB + 126 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, cache GPU | 91-92 |
| **RTX 3060** | 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, cache GPU | 55 |
| **2 × RTX 3060** | 2 × 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 76-100 |
| **2 × RTX 3070** | 2 × 8 GB + 503 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, cache GPU | 59-60 |
| **GTX 1650** | 4 GB + 62 GB RAM | Qwen4-35B-A3B 3-bit | 25 GB | RAM | 9-13 |
| **NVIDIA, 24 GB** | 24 GB + 96 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, cache GPU | 70 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  | 24 GB + 23 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, cache GPU | 16-19 |
| **NVIDIA, 16 GB** | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, cache GPU | 19-21 |
| **NVIDIA, 12 GB** | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, cache GPU | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, cache GPU | 45-51 |
| **NVIDIA, 8 GB** | 8 GB + 31 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, cache GPU | 37-44 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | flash, cache GPU | 16 |
| **2 × NVIDIA, 16 GB** | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM, cache GPU | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash, cache GPU | 5 |
| **Macchina GB10** (classe DGX Spark) | 128 GB condivisi | Qwen3.8-Flash-Next 125B | 62 GB | GPU | 37-40 |
| **AMD, ROCm** | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

Metodo: [benchmarks.md](docs/benchmarks.md); run contro altri motori sulla stessa macchina: [comparison.md](docs/comparison.md#same-machine-same-file). Per aggiungere la tua macchina, esegui `scripts/bench-report.sh model.gguf`
e apri un [benchmark report](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml).

## Compilare dai sorgenti

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..     # Node 22.12 or newer
scripts/build-host.sh                          # add -DGGML_CUDA=ON, -DGGML_VULKAN=ON, ...
build/bin/bmoe-server --open
```

Test: `cd build && ctest --output-on-failure` (richiede `python3` con `gguf`). Android:
`scripts/build-android.ps1`, poi l'APK in [examples/android](examples/android); in Termux sul telefono
stesso, `pkg install git cmake clang make nodejs-lts`, poi i passi sopra con
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`. Altro in
[CONTRIBUTING.md](CONTRIBUTING.md).

## Documentazione

[docs/](docs/README.md). Inizia da [hardware-planning.md](docs/hardware-planning.md),
[settings.md](docs/settings.md), [server-api.md](docs/server-api.md) e
[limitations.md](docs/limitations.md).

## Lavori precedenti

AirLLM, *LLM in a flash* di Apple, FlexGen, PowerInfer, EdgeMoE e
[flash-moe](https://github.com/danveloper/flash-moe), un motore Metal che legge in streaming un MoE da 397B
da SSD su Apple silicon.

## Licenza

Apache-2.0 ([LICENSE](LICENSE)). I binari e le app includono anche llama.cpp, ggml e altre librerie
sotto MIT, BSD, Apache-2.0 e SIL OFL 1.1: [THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES).
