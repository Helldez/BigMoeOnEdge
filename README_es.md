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
  <a href="https://github.com/Helldez/BigMoeOnEdge/releases/latest"><img src="https://img.shields.io/github/v/release/Helldez/BigMoeOnEdge" alt="Última versión"></a>
  <a href="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml"><img src="https://github.com/Helldez/BigMoeOnEdge/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/Helldez/BigMoeOnEdge" alt="Licencia"></a>
</p>

<p align="center"><a href="README.md">English</a> · <a href="README_zh.md">中文</a> · <a href="README_ja.md">日本語</a> · <a href="README_es.md">Español</a> · <a href="README_fr.md">Français</a> · <a href="README_it.md">Italiano</a></p>


Ejecuta modelos Mixture-of-Experts más grandes que la memoria de tu dispositivo. El motor mantiene en
memoria los pesos que necesita cada token y los expertos más usados, y lee el resto de la flash cuando el
modelo los pide. Funciona con el hardware que ya tienes, desde un teléfono hasta una GPU de centro de datos: solo la CPU, una GPU
integrada, una NPU, o una o varias tarjetas gráficas de cualquier fabricante, en Android, iOS, macOS, Windows y Linux. Está construido sobre llama.cpp.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/how-it-works-dark.gif">
    <img src="docs/assets/screens/how-it-works-light.gif" width="800" alt="Un dibujo sin sonido en cuatro escenas. Un modelo de 36 GB y 16 GB de memoria: los expertos más usados se quedan en memoria y el resto se lee del disco. El plan para un portátil de 16 GB: disco, memoria, GPU para el prompt, CPU para la respuesta, 20 tokens por segundo. El mismo plan en un teléfono, un PC con una tarjeta y varias tarjetas. Cualquier modelo MoE, cualquier cuantización, en Android, iPhone, Mac, Windows y Linux.">
  </picture>
</p>

<p align="center">▶ <a href="https://helldez.github.io/BigMoeOnEdge/#video">Ver el vídeo completo, con voz (en inglés)</a> (2:50)</p>

<table align="center">
<tr>
<td align="center" width="25%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/phone-dark.png">
    <img src="docs/assets/screens/phone-light.png" width="190" alt="El plan en un teléfono Android de 12 GB con Qwen3.6-35B-A3B: los expertos llegan en streaming desde la flash con una caché de 4,2 GiB, la Hexagon NPU lee el prompt y la CPU escribe la respuesta.">
  </picture>
</td>
<td align="center" width="75%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/machine-dark.png">
    <img src="docs/assets/screens/machine-light.png" width="600" alt="Pantalla Machine en un portátil Apple silicon de 16 GB con Qwen3.6-35B-A3B Q4_K_M: los expertos llegan en streaming desde la flash con una caché de 6,5 GiB, el prompt en la GPU y los tokens en la CPU.">
  </picture>
</td>
</tr>
<tr>
<td align="center">Teléfono Android de 12 GB, Qwen3.6-35B-A3B</td>
<td align="center">Portátil Apple silicon de 16 GB, Qwen3.6-35B-A3B</td>
</tr>
</table>

<table align="center">
<tr>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/desktop-gpu-dark.png">
    <img src="docs/assets/screens/desktop-gpu-light.png" width="400" alt="Pantalla Machine en un equipo de escritorio con una tarjeta NVIDIA de 12 GB y una CPU de 8 núcleos, Qwen3.6-35B-A3B: la tarjeta guarda 14 capas y lee el prompt, la CPU calcula el resto con la caché de expertos y los expertos llegan en streaming desde el disco.">
  </picture>
</td>
<td align="center" width="50%" valign="middle">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/screens/two-gpus-dark.png">
    <img src="docs/assets/screens/two-gpus-light.png" width="400" alt="Pantalla Machine en un equipo de escritorio con dos tarjetas NVIDIA de 16 GB y 64 GB de RAM, Qwen3.8-Flash-Next 125B: cada tarjeta guarda la mitad de las capas y los expertos más usados, y la CPU calcula desde la caché en RAM los expertos que las tarjetas no tienen.">
  </picture>
</td>
</tr>
<tr>
<td align="center">Una tarjeta de 12 GB, Qwen3.6-35B-A3B</td>
<td align="center">Dos tarjetas de 16 GB, Qwen3.8-Flash-Next 125B</td>
</tr>
</table>

<p align="center"><sub>El plan que el motor traza para cada máquina. El portátil es una captura; el teléfono y los equipos de escritorio son
vistas de diseño con cifras de ejemplo. Las velocidades medidas están en <a href="#rendimiento">Rendimiento</a>.</sub></p>

## Qué hace

Puedes cargar cualquier GGUF MoE que cargue llama.cpp, en cualquier cuantización; el motor no tiene código por modelo.
Sus respuestas coinciden con las del modelo entero en memoria, y los tests comparan ambas byte a byte.

Lo usas como app de escritorio o de teléfono, o como `bmoe-server`, que habla las API de OpenAI y Anthropic para que
los agentes de programación puedan conectarse. La app también tiene un agente propio, y lee imágenes cuando añades
el archivo de proyector del modelo.

## Plataformas

| | Android | iOS | macOS | Windows | Linux |
|---|---|---|---|---|---|
| Motor y CLI | arm64 | arm64 (dentro de la app) | Apple silicon | x86_64, arm64 | x86_64, aarch64 |
| App | app nativa (APK) | app nativa, beta en TestFlight | app de escritorio (`.dmg`) | app de escritorio (instalador) | app de escritorio (AppImage) |
| Aceleradores | Hexagon NPU, Vulkan, OpenCL | Metal | Metal | CUDA, Vulkan; OpenCL y Hexagon NPU en arm64 | CUDA, HIP (AMD ROCm), Vulkan |
| Probado en | un teléfono de 12 GB | iPhone de 12 GB | un portátil de 16 GB | un portátil de 16 GB; portátiles y equipos de escritorio NVIDIA en informes de usuarios | tarjetas NVIDIA alquiladas de 4 a 96 GB, de una o dos a la vez, un equipo GB10 (aarch64), una tarjeta AMD de 192 GB (ROCm) |

Qué está medido, publicado o aún pendiente en cada una: [docs/platforms.md](docs/platforms.md).

## Cómo se compara

| | **BigMoeOnEdge** | llama.cpp | Strata | Lucebox | ds4 | colibri | KTransformers |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Teléfono Android (también NPU) | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| iPhone | ✅ | ✅ | ❌ | ❌ | ❌ | ❌ | ❌ |
| Mac | ✅ | ✅ | ✅ | ❌ | ✅ | ✅ | ❌ |
| Windows | ✅ | ✅ | ✅ | ❌ | ❌ | ✅ | ✅ |
| Solo CPU | ✅ | ✅ | modo CPU + SSD | ❌ | ❌ | ✅ | ❌ |
| NVIDIA | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| AMD | ✅ ROCm, también MI300X | ✅ | Radeon RX, Strix Halo | R9700, Ryzen AI MAX+ | Strix Halo | Vulkan | ✅ |
| Modelos | cualquier GGUF MoE | cualquier GGUF | una lista; tu propio archivo desde 0.2.23 | una lista | sus propios GGUF | formato propio; GGUF por importación | familias listadas |
| Expertos más allá de la RAM | en streaming desde la flash, en caché en RAM y VRAM | caché de páginas del SO; lectura del disco tras su caché de expertos en GPU | repartidos al SSD por su planificador | en streaming desde SSD (DeepSeek V4.1) | en streaming desde SSD | en streaming desde el disco | en RAM |
| Se configura solo | ✅ `--auto`, a partir de mediciones | `--fit` | elige el modelo según la memoria | un perfil por conjunto de GPU | presupuesto de la caché de expertos | `coli setup`, `coli tune` | ❌ |

Comprobado el 2026-12-09 en las páginas de cada proyecto. En qué funciona cada uno, las velocidades que
publica y las ejecuciones en la misma máquina: [docs/comparison.md](docs/comparison.md).

## Instalación

Desde la [última versión](https://github.com/Helldez/BigMoeOnEdge/releases/latest):

- **macOS** (Apple silicon): abre el `.dmg` y arrastra la app a Aplicaciones. Aún no está notarizada; el
  README.txt del dmg tiene el único paso para el primer arranque.
- **Windows**: ejecuta el `-setup.exe`. Sin derechos de administrador.
- **Linux**: haz ejecutable el `.AppImage` y ejecútalo. La ventana necesita WebKitGTK 4.1;
  `--server` ejecuta solo el servidor.
- **Android**: instala `app-dev-release.apk`. Cada versión se instala sobre la anterior.
- **iOS**: únete a la [beta de TestFlight](https://testflight.apple.com/join/fKks3qjJ), compilada desde las
  etiquetas de versión por un colaborador, o compila la app con Xcode desde [examples/ios](examples/ios/README.md).
  Experimental.

Abre la app y elige un modelo en **Models**. Una tarjeta NVIDIA o AMD obtiene su backend desde
**Settings › Graphics and updates** ([desktop-app.md](docs/desktop-app.md)).

Solo las herramientas de línea de comandos (`bmoe-cli`, `bmoe-server`):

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

El servidor habla la API de OpenAI (`/v1/chat/completions`, `/v1/responses`) y la de Anthropic
(`/v1/messages`), con streaming, llamadas a herramientas, razonamiento e imágenes. `--host 0.0.0.0 --api-key KEY`
da servicio a otras máquinas; `bmoe-server service install` lo mantiene en marcha como servicio de tu sesión
([server-api.md](docs/server-api.md)).

```python
from openai import OpenAI

client = OpenAI(base_url="http://127.0.0.1:8765/v1", api_key="local")
reply = client.chat.completions.create(model="local", messages=[{"role": "user", "content": "Hello"}])
print(reply.choices[0].message.content)
```

Para usar un agente de programación, abre **Server & apps** y pulsa **Connect**: configura Claude Code,
Codex CLI, OpenCode, Pi, Oh My Pi, Cline, Hermes Agent u OpenClaw para este motor y deja en paz el modelo
por defecto del agente. **Disconnect** restaura su configuración. En un servidor sin pantalla,
`bmoe-server connect <agent>` hace lo mismo ([agent.md](docs/agent.md#connecting-other-apps)). Los agentes
necesitan un contexto grande: 32768 basta para OpenCode, 65536 para Claude Code.

El agente propio de la app trabaja en una carpeta que eliges: lee y edita archivos y ejecuta comandos, y
pregunta antes de cambiar nada salvo que se lo permitas ([agent.md](docs/agent.md)).

## Cómo funciona

Para cada token, el router de cada capa elige unos pocos expertos. El motor los busca en hasta tres
niveles, cada uno una caché del de abajo:

- VRAM, en una GPU con memoria propia: los pesos que lee cada token y los expertos más usados.
- RAM: una caché de expertos, y los pesos que lee cada token cuando no hay una GPU así.
- Flash: el modelo entero, leído en su sitio. El motor nunca escribe en ella, así que no desgasta el disco.

Una GPU integrada comparte la RAM con la CPU, así que hay dos niveles; un modelo que cabe en la memoria
propia de una GPU se ejecuta entero en ella. El motor usa la API pública de llama.cpp, así que sus cuantizaciones,
tokenizadores y plantillas de chat funcionan sin cambios, y qué tensores son expertos se lee del archivo
([which-models-stream.md](docs/which-models-stream.md), [architecture.md](docs/architecture.md)).

## El planificador

Con `--auto`, el planificador lee la cabecera del modelo y mide la máquina: memoria, velocidad del almacenamiento, cada
CPU, GPU y NPU. A partir de ahí decide dónde vive cada peso, qué dispositivo lee el prompt y cuál escribe la respuesta,
el tamaño de las cachés y los hilos. Mide el tiempo de la primera respuesta y guarda lo que fue más rápido para la próxima carga.
Sus reglas no nombran ningún dispositivo ni plataforma, así que un teléfono y un equipo de escritorio reciben
planes distintos del mismo código, y respeta cualquier valor que fijes tú. La pantalla **Machine** muestra cada
decisión y su motivo ([hardware-planning.md](docs/hardware-planning.md)).

## Rendimiento

Decodificación en tokens por segundo, `--auto`, un solo flujo; un rango abarca de prosa a código, o entre ejecuciones.

| Máquina | Memoria | Modelo | En disco | Expertos desde | Decodificación tok/s |
|---|---|---|---:|---|---:|
| **Teléfono Android** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5-6 |
|  |  | Qwen3.8-Flash-Next 125B | 80 GB | flash | 2-4 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash | 1 |
| **iPhone** | 12 GB | Qwen3.6-35B-A3B | 21 GB | flash | 6 |
| **Portátil Apple silicon** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 18-24 |
|  |  | Qwen3.8-Flash-Next 125B | 62 GB | flash, caché en GPU | 14 |
| **Portátil Windows** | 16 GB | Qwen3.6-35B-A3B | 21 GB | flash | 5 |
| **RTX 5090** | 32 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 239-307 |
| **RTX 4090** | 24 GB + 108 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 168-225 |
| **RTX 3090** | 24 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 126-172 |
|  |  | Inkling 2 Mini | 18 GB | GPU | 87 |
| **RTX 5070 Ti** | 16 GB + 125 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, caché en GPU | 111-114 |
| **RTX 5070** | 12 GB + 126 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, caché en GPU | 91-92 |
| **RTX 3060** | 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, caché en GPU | 55 |
| **2 × RTX 3060** | 2 × 12 GB + 251 GB RAM | Qwen4-35B-A3B | 29 GB | GPU | 76-100 |
| **2 × RTX 3070** | 2 × 8 GB + 503 GB RAM | Qwen4-35B-A3B | 29 GB | RAM, caché en GPU | 59-60 |
| **GTX 1650** | 4 GB + 62 GB RAM | Qwen4-35B-A3B 3-bit | 25 GB | RAM | 9-13 |
| **NVIDIA, 24 GB** | 24 GB + 96 GB RAM | Qwen3.6-35B-A3B | 21 GB | GPU | 217 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, caché en GPU | 70 |
|  |  | Gemma 4 26B-A4B | 17 GB | GPU | 114 |
|  | 24 GB + 23 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, caché en GPU | 16-19 |
| **NVIDIA, 16 GB** | 16 GB + 32 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | flash, caché en GPU | 19-21 |
| **NVIDIA, 12 GB** | 12 GB + 61 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, caché en GPU | 99-102 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | RAM, caché en GPU | 45-51 |
| **NVIDIA, 8 GB** | 8 GB + 31 GB RAM | Qwen3.6-35B-A3B | 21 GB | RAM, caché en GPU | 37-44 |
|  |  | Qwen3.8-Flash-Next 125B | 66 GB | flash, caché en GPU | 16 |
| **2 × NVIDIA, 16 GB** | 2 × 16 GB + 60 GB RAM | Qwen3.8-Flash-Next 125B | 66 GB | RAM, caché en GPU | 41-48 |
|  |  | DeepSeek V4 Flash 284B | 91 GB | flash, caché en GPU | 5 |
| **Equipo GB10** (clase DGX Spark) | 128 GB compartidos | Qwen3.8-Flash-Next 125B | 62 GB | GPU | 37-40 |
| **AMD, ROCm** | 192 GB | Qwen3.8-Flash-Next 125B | 66 GB | GPU | 53 |

Método: [benchmarks.md](docs/benchmarks.md); ejecuciones contra otros motores en la misma máquina: [comparison.md](docs/comparison.md#same-machine-same-file). Para añadir tu máquina, ejecuta `scripts/bench-report.sh model.gguf`
y abre un [informe de benchmark](https://github.com/Helldez/BigMoeOnEdge/issues/new?template=benchmark-report.yml).

## Compilar desde el código fuente

```bash
git clone --recursive https://github.com/Helldez/BigMoeOnEdge.git
cd BigMoeOnEdge
cd ui && npm ci && npm run build && cd ..     # Node 22.12 or newer
scripts/build-host.sh                          # add -DGGML_CUDA=ON, -DGGML_VULKAN=ON, ...
build/bin/bmoe-server --open
```

Tests: `cd build && ctest --output-on-failure` (requiere `python3` con `gguf`). Android:
`scripts/build-android.ps1`, y luego el APK en [examples/android](examples/android); en Termux en el
propio teléfono, `pkg install git cmake clang make nodejs-lts`, y luego los pasos de arriba con
`scripts/build-host.sh -DBMOE_BACKEND_MODULES=OFF`. Más en
[CONTRIBUTING.md](CONTRIBUTING.md).

## Documentación

[docs/](docs/README.md). Empieza por [hardware-planning.md](docs/hardware-planning.md),
[settings.md](docs/settings.md), [server-api.md](docs/server-api.md) y
[limitations.md](docs/limitations.md).

## Trabajos previos

AirLLM, *LLM in a flash* de Apple, FlexGen, PowerInfer, EdgeMoE y
[flash-moe](https://github.com/danveloper/flash-moe), un motor Metal que lee en streaming un MoE de 397B
desde SSD en Apple silicon.

## Licencia

Apache-2.0 ([LICENSE](LICENSE)). Los binarios y las apps también incluyen llama.cpp, ggml y otras
bibliotecas bajo MIT, BSD, Apache-2.0 y SIL OFL 1.1: [THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES).
