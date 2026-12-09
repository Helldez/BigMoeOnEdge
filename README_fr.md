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
  <a href="https://github.com/Helldez/BigMoeOnEdge/releases/latest"><img src="https://img.shields.io/github/v/release/Helldez/BigMoeOnEdge" alt="Dernière version"></a>
  <a href="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml"><img src="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Helldez/BigMoeOnEdge" alt="Licence"></a>
</p>

<p align="center"><a href="README.md">English</a> · <a href="README_zh.md">中文</a> · <a href="README_ja.md">日本語</a> · <a href="README_es.md">Español</a> · <a href="README_fr.md">Français</a> · <a href="README_it.md">Italiano</a></p>

Ceci est une traduction ; le README en anglais fait référence et peut être plus récent.

Exécutez des modèles Mixture-of-Experts plus grands que la mémoire de votre appareil. Le moteur garde en
mémoire les poids dont chaque token a besoin et les experts les plus utilisés, et lit le reste depuis la flash
quand le modèle le demande. Il fonctionne sur les téléphones, les portables, les ordinateurs de bureau et les
GPU de centre de données, sur Android, iOS, macOS, Windows et Linux, et il est construit sur llama.cpp.

<table align="center">
<tr>
<td align="center" width="25%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/phone-dark.png">
    <img src="docs/assets/screens/phone-light.png" width="190" alt="Le plan sur un téléphone Android de 12 GB avec Qwen3.6-35B-A3B : les experts arrivent en streaming depuis la flash avec un cache de 4,2 GiB, le NPU Hexagon lit le prompt et le CPU écrit la réponse.">
  </picture>
</td>
<td align="center" width="75%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/machine-dark.png">
    <img src="docs/assets/screens/machine-light.png" width="600" alt="L'écran Machine sur un portable Apple silicon de 16 GB avec Qwen3.6-35B-A3B Q4_K_M : les experts arrivent en streaming depuis la flash avec un cache de 6,5 GiB, le prompt sur le GPU et les tokens sur le CPU.">
  </picture>
</td>
</tr>
<tr>
<td align="center">Téléphone Android de 12 GB, Qwen3.6-35B-A3B</td>
<td align="center">Portable Apple silicon de 16 GB, Qwen3.6-35B-A3B</td>
</tr>
</table>

<table align="center">
<tr>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/desktop-gpu-dark.png">
    <img src="docs/assets/screens/desktop-gpu-light.png" width="400" alt="L'écran Machine sur un ordinateur de bureau avec une carte NVIDIA de 12 GB et un CPU à 8 cœurs, Qwen3.6-35B-A3B : la carte garde 14 couches et lit le prompt, le CPU calcule le reste avec le cache d'experts, les experts arrivent en streaming depuis le disque.">
  </picture>
</td>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/two-gpus-dark.png">
    <img src="docs/assets/screens/two-gpus-light.png" width="400" alt="L'écran Machine sur un ordinateur de bureau avec deux cartes NVIDIA de 16 GB et 64 GB de RAM, Qwen3.8-Flash-Next 125B : chaque carte garde la moitié des couches et les experts les plus utilisés, le CPU calcule depuis le cache en RAM les experts que les cartes n'ont pas.">
  </picture>
</td>
</tr>
<tr>
<td align="center">Une carte de 12 GB, Qwen3.6-35B-A3B</td>
<td align="center">Deux cartes de 16 GB, Qwen3.8-Flash-Next 125B</td>
</tr>
</table>

<p align="center"><sub>Le plan que le moteur établit pour chaque machine. Le portable est une capture ; le téléphone et les ordinateurs de bureau sont
des aperçus de conception avec des chiffres d'exemple. Les vitesses mesurées sont sous <a href="#performances">Performances</a>.</sub></p>

## Ce qu'il fait

Un modèle MoE ne lit que quelques experts par token, donc l'essentiel du fichier peut rester sur la flash. La
réponse est la même qu'avec le modèle entier en mémoire : les tests comparent les deux octet par octet.

`--auto` mesure la machine et le modèle, puis choisit la taille des caches, les threads et quel appareil fait
quoi. L'écran **Machine** montre chaque choix et sa raison.

Il charge tout GGUF MoE que llama.cpp charge, dans n'importe quelle quantification, sans code par modèle, sur
CPU, Metal, CUDA, HIP, Vulkan, OpenCL ou le NPU Hexagon. Il est livré avec des applications de bureau et pour
téléphone, un serveur qui parle les API d'OpenAI et d'Anthropic, et un agent à lui ; avec le fichier de
projecteur d'un modèle, il lit aussi les images.

## Plateformes

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| Moteur et CLI | arm64 | arm64 (dans l'application) | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| Application | application native (APK) | application native, bêta TestFlight | application de bureau (`.dmg`) | application de bureau (installateur) | application de bureau (AppImage) |
| Accélérateurs | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan ; OpenCL et Hexagon NPU sur arm64 | CUDA, HIP (AMD ROCm), Vulkan |
| Testé sur | un téléphone de 12 GB | des iPhone de 12 GB | un portable de 16 GB | un portable de 16 GB ; des portables et ordinateurs de bureau NVIDIA dans les rapports d'utilisateurs | des cartes NVIDIA louées de 4 à 96 GB, une ou deux à la fois, une machine GB10 (aarch64), une carte AMD de 192 GB (ROCm) |

Ce qui est mesuré, livré ou encore dû sur chacune : [docs/platforms.md](docs/platforms.md).

## Comparaison

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Téléphone Android (NPU aussi) | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| CPU seul | ✅ | ✅ | mode CPU + SSD | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm, MI300X aussi | ✅ | Radeon RX, Strix Halo | R9700, Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| Modèles | tout MoE en GGUF | tout GGUF | une liste ; vos propres fichiers depuis 0.2.23 | une liste | ses propres GGUF | son propre format ; GGUF par import | familles listées |
| Experts au-delà de la RAM | lus en streaming depuis la flash, en cache en RAM et en VRAM | cache de pages du système ; lus sur le disque derrière son cache d'experts GPU | répartis sur le SSD par son planificateur | lus en streaming depuis le SSD (DeepSeek V4.1) | lus en streaming depuis le SSD | lus en streaming depuis le disque | gardés en RAM |
| Se configure seul | ✅ `--auto`, à partir de mesures | `--fit` | choisit le modèle selon la mémoire | un profil par ensemble de GPU | budget du cache d'experts | `coli setup`, `coli tune` | ❌ |

Vérifié le 2026-12-09 sur les pages de chaque projet. Sur quoi tourne chaque moteur, les vitesses que chacun
annonce et les exécutions sur la même machine : [docs/comparison.md](docs/comparison.md).

## Installation

Depuis la [dernière version](https://github.com/Helldez/BigMoeOnEdge/releases/latest) :

- **macOS** (Apple silicon) : ouvrez le `.dmg` et glissez l'application dans Applications. Elle n'est pas
  encore notarisée ; le README.txt du dmg donne la seule étape du premier lancement.
- **Windows** : lancez le `-setup.exe`. Sans droits d'administrateur.
- **Linux** : rendez le `.AppImage` exécutable et lancez-le. La fenêtre a besoin de WebKitGTK 4.1 ;
  `--server` lance le serveur seul.
- **Android** : installez `app-dev-release.apk`. Chaque version s'installe par-dessus la précédente.
- **iOS** : rejoignez la [bêta TestFlight](https://testflight.apple.com/join/fKks3qjJ), compilée depuis les
  tags de version par un contributeur, ou compilez l'application avec Xcode depuis
  [examples/ios](examples/ios/README.md). Expérimental.

Ouvrez l'application et choisissez un modèle sous **Models**. Une carte NVIDIA ou AMD reçoit son backend
depuis **Settings › Graphics and updates** ([desktop-app.md](docs/desktop-app.md)).

Les outils en ligne de commande seuls (`bmoe-cli`, `bmoe-server`) :

```bash
curl -fsSL https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.sh | sh
```

```powershell
irm https://github.com/Helldez/BigMoeOnEdge/releases/latest/download/install.ps1 | iex
```

## Utilisation

```bash
bmoe-cli -m model.gguf --auto -p "Explain MoE routing."   # plan and run
bmoe-cli -m model.gguf --plan                              # print the plan
bmoe-server -m model.gguf -c 32768                         # the server and its web UI, port 8765
```

Le serveur parle l'API OpenAI (`/v1/chat/completions`, `/v1/responses`) et celle d'Anthropic
(`/v1/messages`), avec streaming, appels d'outils, raisonnement et images. `--host 0.0.0.0 --api-key KEY`
sert d'autres machines ; `bmoe-server service install` le garde actif comme service de votre session
([server-api.md](docs/server-api.md)).

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

Pour utiliser un agent de code, ouvrez **Server & apps** et appuyez sur **Connect** : cela configure Claude
Code, Codex CLI, OpenCode, Pi, Oh My Pi, Cline, Hermes Agent ou OpenClaw pour ce moteur et laisse de côté le
modèle par défaut de l'agent. **Disconnect** remet ses réglages en place. Sur un serveur sans écran,
`bmoe-server connect <agent>` fait de même ([agent.md](docs/agent.md#connecting-other-apps)). Les agents
ont besoin d'un grand contexte : 32768 suffit pour OpenCode, 65536 pour Claude Code.

L'agent propre à l'application travaille dans un dossier que vous choisissez : il lit et modifie des fichiers
et lance des commandes, et demande avant de changer quoi que ce soit, sauf si vous l'y autorisez
([agent.md](docs/agent.md)).

## Fonctionnement

Pour chaque token, le routeur de chaque couche choisit quelques experts. Le moteur les cherche dans
jusqu'à trois niveaux, chacun un cache pour celui du dessous :

- VRAM, sur une carte graphique : les poids que lit chaque token et les experts les plus utilisés.
- RAM : un cache d'experts, et les poids que lit chaque token quand il n'y a pas de carte graphique.
- Flash : le modèle entier, lu sur place. Le moteur n'y écrit jamais, il n'use donc pas le disque.

Sur un téléphone ou un Mac Apple silicon, le GPU utilise la même RAM que le CPU, il y a donc deux niveaux ;
un modèle qui tient dans la carte y tourne en entier. Le moteur utilise l'API publique de llama.cpp, donc ses
quantifications, tokenizers et modèles de chat fonctionnent sans modification, et les tenseurs qui sont des
experts sont identifiés depuis le fichier
([which-models-stream.md](docs/which-models-stream.md), [architecture.md](docs/architecture.md)).

## Le planificateur

Le planificateur lit l'en-tête du modèle et mesure la machine : mémoire, vitesse du stockage, chaque CPU,
GPU et NPU. Il décide où vit chaque poids, quel appareil lit le prompt et lequel écrit la réponse, ainsi que
la taille des caches et les threads ; la première réponse est mesurée et ce qui est plus rapide est gardé
pour le prochain chargement. Ses règles ne nomment aucun appareil ni aucune plateforme, donc un téléphone et
un ordinateur de bureau reçoivent des plans différents du même code, et les valeurs que vous fixez vous-même
sont conservées ([hardware-planning.md](docs/hardware-planning.md)).

## Performances

Décodage en tokens par seconde, `--auto`, un seul flux ; une plage va de la prose au code, ou entre exécutions.

| Machine | Mémoire | Modèle | Sur disque | Experts depuis | Décodage tok/s |
|---|---|---|---:|---|---:|
| **Téléphone Android** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5-6 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | flash | 2-4 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash | 1 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 6 |
| **Portable Apple silicon** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 18-24 |
|  |  | Qwen3.8-Flash-Next 125B | 62 GB | flash, cache GPU | 14 |
| **Portable Windows** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5 |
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
| **Machine GB10** (classe DGX Spark) | 128 GB partagés | Qwen3.8-Flash-Next 125B | 62 GB | GPU | 37-40 |
| **AMD, ROCm** | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

Méthode : [benchmarks.md](docs/benchmarks.md) ; exécutions contre d'autres moteurs sur la même machine : [comparison.md](docs/comparison.md#same-machine-same-file). Pour ajouter votre machine, lancez
`scripts/bench-report.sh model.gguf` et ouvrez un
[rapport de benchmark](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml).

## Compiler depuis les sources

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..     # Node 22.12 or newer
scripts/build-host.sh                          # add -DGGML_CUDA=ON, -DGGML_VULKAN=ON, ...
build/bin/bmoe-server --open
```

Tests : `cd build && ctest --output-on-failure` (nécessite `python3` avec `gguf`). Android :
`scripts/build-android.ps1`, puis l'APK dans [examples/android](examples/android) ; dans Termux sur le
téléphone lui-même, `pkg install git cmake clang make nodejs-lts`, puis les étapes ci-dessus avec
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`. Plus dans
[CONTRIBUTING.md](CONTRIBUTING.md).

## Documentation

[docs/](docs/README.md). Commencez par [hardware-planning.md](docs/hardware-planning.md),
[settings.md](docs/settings.md), [server-api.md](docs/server-api.md) et
[limitations.md](docs/limitations.md).

## Travaux antérieurs

AirLLM, *LLM in a flash* d'Apple, FlexGen, PowerInfer, EdgeMoE et
[flash-moe](https://github.com/danveloper/flash-moe), un moteur Metal qui lit en streaming un MoE de 397B
depuis un SSD sur Apple silicon.

## Licence

Apache-2.0 ([LICENSE](LICENSE)). Les binaires et les applications embarquent aussi llama.cpp, ggml et
d'autres bibliothèques sous MIT, BSD, Apache-2.0 et SIL OFL 1.1 : [THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES).
