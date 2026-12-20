# BigMoeOnEdge for Android

The phone app: chat with a mixture-of-experts model larger than the phone's memory, streamed from
storage, and hand the phone's hardware to any OpenAI-compatible client on the network.

It is a client of `bmoe-server`, the same engine process the desktop runs
([docs/application-framework.md](../../docs/application-framework.md)). The APK carries the server
as `libbmoe-server.so`; a foreground service starts it on loopback with the app's data directory,
and its screens (Chat, Wizard, Models, Settings, and Metrics from Settings) speak its HTTP API
([docs/server-api.md](../../docs/server-api.md)), exactly as the web UI does on a laptop. A process
of its own is the crash boundary: a driver that ends the engine does not end the app.

Nothing about a prompt or an answer leaves the phone unless **Serve on the network** is on.

The app still needs the network permission, offline too: Android ties every IP socket to it,
loopback included, so the app cannot reach its own engine without it. Being offline is fine (the
loopback interface is always there, airplane mode included); being *denied* the network is not.
Stock Android grants it at install and nobody can revoke it, but GrapheneOS's per-app **Network**
toggle and firewall apps can. The app then says so in the status line, with a button to its system
settings, and a download fails with the same reason instead of retrying; a model can still be
imported from a file.

## Install

Each [release](https://github.com/Helldez/BigMoeOnEdge/releases/latest) carries
`app-dev-release.apk`, signed with the project's stable key, so each version installs over the
previous one. Download it from the release page and open it; Android asks once to allow installs
from the browser. `app-dev-debug.apk`, on the same page, is a debug build signed with another key: it
cannot update the release one. Settings → Updates checks for a newer release when you press it
and opens its page.

## Build

1. Cross-compile and stage the engine binaries (needs the Android NDK):

   ```powershell
   pwsh ../../scripts/build-android.ps1
   ```

   This fills `app/src/main/jniLibs/arm64-v8a/` with `libbmoe-server.so`, the engine the app
   starts as a child process, and the `libllama`/`libggml`/`libmtmd` shared libraries it links.
   `libbmoe-cli.so` is still staged beside them, but the app does not start it.

   The release build adds the Hexagon, Vulkan and OpenCL backends. It runs inside upstream's
   Snapdragon toolchain container (it carries the Hexagon SDK; `scripts/android-gpu-deps.sh`
   fetches what Vulkan and OpenCL need), then stages the same way:

   ```bash
   docker run --rm -v <repo>:/workspace "$(python3 <repo>/scripts/llama-targets.py snapdragon-image)" \
       bash /workspace/scripts/build-hexagon-android.sh
   powershell -File ../../scripts/stage-hexagon-jnilibs.ps1
   ```

   The image is the one llama.cpp's own Android Snapdragon release builds in, and the skels are one
   per NPU generation ggml-hexagon declares: the build takes the skels from llama.cpp's own CMake
   (`cmake/llama_targets.cmake`) and the image from its release workflow (`scripts/llama-targets.py`,
   which needs PyYAML), so neither is written down here. The OpenCL backend also downloads Qualcomm's
   binary kernels for Adreno at configure (`libadreno-opencl-kernels.so`, prefill on Adreno 840/850);
   the staging script puts its licence and the build's `bundled-libs.txt` in `app/bundled/` (ignored),
   and the APK ships that library unstripped, as published, with the licence among its assets.
   The release APK is built this way by CI, with every
   one of those skels and with both GPU backends, so one APK fits every phone and the planner
   measures whichever devices the phone has. A local APK built with `build-android.ps1` has the
   CPU alone.

2. Build the web UI, which the APK carries for a browser on the network (Serve on the network):

   ```bash
   cd ../../ui && npm ci && npm run build
   ```

   The Gradle build stages `ui/dist` into the assets under `ui/`. Without it the APK has no web UI
   and the server says so to a browser at `/`; the app's own screens do not need it.

3. Build and install the APK. Open this folder in Android Studio, or use the committed Gradle
   wrapper directly. The app has two distribution flavors (see below); build the one you want:

   ```bash
   ./gradlew assembleDevDebug
   adb install app/build/outputs/apk/dev/debug/app-dev-debug.apk
   ```

   The app's pure-Kotlin rules (the event-stream parser, the chat protocol, the parameter table,
   the settings form, the catalog status, the merged model list, the plan's figures, the context
   warning, the transcript the conversation events build, Answer again, the conversations' JSON
   shapes and the one-time move of the conversations the app used to keep) have JVM unit tests
   under `app/src/test`; CI runs
   them, and so does `./gradlew testDevDebugUnitTest`.

   Published sideload builds are signed with a stable key instead, so an update installs over
   the previous one rather than being refused. That needs a `keystore.properties` next to `app/`
   (gitignored); without it, builds fall back to debug signing. The APKs attached to a GitHub
   release are built by the `release-apk` workflow from a clean checkout of the tag, when the tag
   is pushed (`docs/releasing.md`).

## Flavors

Two build flavors differ only in how a model reaches the device:

- **dev** — sideloaded (this is what CI attaches to releases). Keeps all-files access, so it can
  also read a model adb-pushed to shared storage. Application id `….example.dev`.
- **play** — Play-Store-compliant. No broad storage permission: models come only through the
  in-app downloader or the file picker. `./gradlew assemblePlayDebug`.

Both declare `android:appCategory="game"`. That is a performance decision rather than a claim
about what the app is: vendor layers read the attribute to pick a CPU governor profile, and on the
OxygenOS test device it lifted the foreground ceiling from 1.9/1.65 GHz to the hardware maximum of
3.32/3.80 GHz. Decode is the most CPU-hungry thing a phone does outside a game. The effect is the
vendor's, not Android's, so treat any figure as a per-device measurement.

## Getting a model onto the device

The Models screen opens on **Search any model on Hugging Face** (below). Under it, **For this
phone**: the catalog and the models the server found at its sources (`GET /api/discover`), each
checked by the server against this phone before any download (`POST /api/models/inspect`, four at a
time, asked again when the phone is measured anew and after each answer), in the web UI's balanced
order, with a model another one beats on speed, size and bits a weight left out, and one row per
model. The ones the server calls good here show (those that run, before the first measurement); the
rest wait behind "Show N more that would be slow or not fit here". A row says the quantization, the
bits a weight, the size, the fit and the speed ("After a first load" before any measurement), with
one action (Get, Resume, Load, or Loaded); a found family's Get adds the variant the server picked
for this phone, then downloads it. A tap opens the server's sentence for it, its size in words, and
how its speed was set. Then **Your models**: what the engine sees and what the catalog offers,
merged by file, so a model the catalog downloaded is one row (`docs/screens.md`, "Models"). Each row
has one state and one action for it: Available (Download), Downloading (progress and Cancel),
Partly downloaded (Resume, Delete partial), On this device (Load), Loaded (Reload, Unload, Go to
Chat), Shards missing (Download, where an entry has the rest). Delete removes a model's files, a
split set as a unit, after asking (the server deletes in its models directory, the app elsewhere
where it may write); Forget takes an entry added from a repository or a link off the list and
leaves its files. Catalog entries with nothing on the phone are offered in For this phone, and
files that are not models (a projector, a LoRA adapter, a draft head, by their headers) are listed apart with
the models they go with and no Load; an adapter has Use and Stop using. With nothing on the phone the screen is three steps (find, check it fits, download then
load).

**First run.** When the first listing of a launch finds no model on the phone and none coming, the
app opens on **Get started** instead of an empty Chat (the web UI's first run, its steps and words).
**This machine**: the phone as the planner found it, what a model may hold in memory and its parts
with their pictures, every figure the plan's (`GET /api/plan`), then Choose a model or I already have
one. **A model**: every
catalog model, the smallest first, the one picked checked by the server before its download
(`POST /api/models/inspect`: one plain sentence, in the server's colour), and Download (or Resume). **Download**: progress, the time left over a 20 s window ("about
12 min left · 8.4 MB/s"), and Pause; a paused download stays on this step, with Resume and Pick
another model; the model then loads by itself, and
the conversation opens once the engine reports it ready, with three questions to try. Under it: pick
a gguf already on the phone, Models, or Skip for now.

The list covers the engine's own directory (the app's internal storage, where in-app downloads and
imports land) and the other places a model can sit on the phone, which the app hands the server at
launch (`--scan-dir`: the app's external files directory, and on the dev flavor
`/data/local/tmp/bmoe` and Downloads), each with the folders directly inside it; **Where models
live**, at the foot of the screen, names them. The server groups split sets, reads each model's
architecture, says whether this build streams it and whether the file is a model at all; the app
reads no gguf itself. Nothing below needs a storage permission except the last option.

1. **Built-in catalog** (both flavors): seven models from 5 GB to 300 GB, a small dense one that runs
   whole in memory up to MoE models whose experts stream, one tap each. The
   catalog is the project's one data file, `catalog/models.json`, shipped in the APK and read by
   the server (with `catalog/sources.json` beside it, the publishers the server discovers more
   models from); the app does the transfers itself (a phone has no `curl` for the server to run), in
   a foreground worker that survives the app being killed and resumes an interrupted transfer.
   Its notification shows the progress as the row does. A file whose catalog row names a `sha256`
   is checked against it before it becomes the model; a mismatch deletes the download and says so.
   An entry whose file name is not a bare file name is not offered.
2. **From Hugging Face**: a model's name, a repository id or its URL, in four steps shown as such:
   Find, Pick, Check (the server reads the header before any download and answers with a verdict
   the card shows as its headline, coloured by the server's code), Download (the model becomes a
   catalog entry and its row in Your models carries the download).
3. **Any other model**: paste a direct https link to a gguf, or to any shard of a split set. The
   server makes it a catalog entry (`POST /api/models/url`), and the app downloads its files like
   any entry's, with Resume and one progress bar over the set. The server has no `curl` on the
   phone to ask the host for sizes, so they are left unknown and a file counts whole once it is
   there. Nothing checks the link before the download, so a link to nothing ends at once with the
   host's answer on its row (a definite `4xx` is never retried). A link the server refuses shows its
   reason. Or pick a `.gguf` already on the device to import it.
4. **adb push** (dev flavor only, needs all-files access, which the dev build requests on Refresh):

   ```bash
   adb push Qwen3-30B-A3B-Q4_K_M.gguf /data/local/tmp/bmoe/   # a real filesystem: O_DIRECT works
   adb push Qwen3-30B-A3B-Q4_K_M.gguf /sdcard/Download/        # emulated: buffered I/O
   ```

In-app downloads and imports land on a real f2fs/ext4 volume, so the streamed expert reads use
O_DIRECT at full speed; a model read from the emulated external directories falls back to buffered
I/O. A download needs free space equal to the model size, with no temporary second copy.

**Resume.** A download writes `<name>.part` and renames it once whole, so a stopped one keeps its
bytes. A dropped connection is retried on its own with backoff, each attempt continuing from the
`.part` with a `Range` request; a host that answers a definite `4xx` (no such file, a token it
wants) ends the download at once, the reason on its row. Whatever stopped it (the retries ran out, you pressed **Cancel**, or
the app or the phone restarted), the row then reads **Resume (X of Y GB)** with the bytes already
on disk, and pressing it continues from there; the free-space check counts only the bytes still to
fetch. **Delete partial download** on the same row is the one action that throws them away (the
server deletes the entry's `.part` files, in its models directory only). These are the desktop web
UI's words and behaviour too (`docs/server-api.md`, "Models"). A link an older build downloaded on
its own, with no entry, has no row to resume from, so its **Cancel** deletes its partial file.

### Sharded models (gpt-oss-120b, DeepSeek V4 Flash and V4.1 Flash, Qwen3.8-Flash-Next)

Models above Hugging Face's 50 GB per-file limit ship as several shard files
(`-00001-of-0000N.gguf`). The engine streams a split set natively: the repository listing shows
the set as one model by its first shard, the shards download one at a time (each resumable), the
row shows one progress bar over the set, and the model list offers the set once, by that first
shard, which is the file the engine opens. For adb-pushed models push every
shard to the same directory. Mind the space: DeepSeek V4 Flash UD-IQ2_M is ~91 GB on disk,
Qwen3.8-Flash-Next UD-IQ3_XXS ~82 GB and the catalog's Q2_K build ~83 GB, and the catalog's
DeepSeek V4.1 Flash Q2_K_S ~298 GB.

Qwen3.8-Flash-Next needs **Dense weights = pinned** (pinned, dma-buf) in Settings. Its dense side is
4.3 GB and every token walks it: with `anon` the kernel swaps it to zram and single tokens stall
for 10-20 s, with `mmap` it is refaulted from flash every token. Its 51B n-gram table is held back
automatically and stays mmap'd whatever the setting. The planner chooses this where it can. The
catalog's Q2_K build keeps about as much in memory (4357 MiB by its header), so the same holds.

## Loading, and the plan

**Load** on the Models screen opens the model. With **Plan before every load** on (the Wizard tab; on by default), the engine first measures the phone (storage read rate, what memory it can
hold and lock, each compute device in a process of its own) and chooses the streaming settings for
that model, then loads. The Wizard tab (the bar reads Chat, Wizard, Models, Settings) first says
which model the plan is for ("For <file name>": the planned model, else the one a load would open,
with **Change** to Models), then reads top down (`docs/screens.md`, "Wizard (the plan)"): the
plan in one sentence and the machine in a line, then Measure again and Apply plan (an error at the
top has its own Measure again; Apply lists the settings it changed, each a link to its row in the
Wizard or in Settings). Under them the machine as the web UI draws it, on the cutting mat, top to bottom: the
storage with its read rate, the memory with what the plan holds and its bar (its rows open on a
tap), the devices the run uses, each on its picture's plate (the server's pictures, drawn from
the app's own vectors) in its role's colour and joined by connectors that say what moves between
them (which device takes the prompt and which the tokens), and at the foot the answer speed in the
dot-matrix face, measured after the first answer, else expected, with the difference from the
plan. The devices the run leaves out fold under the mat, each with its badge; then the cache hit
rate, measured against the one the plan credited. The app reads the plan when a session opens and
when an answer ends, whichever screen is open, so the figures are there when you look. Then the
**Choices**: a walk through the phone's parts, one step per group of settings the plan decides
(where it runs, memory, prefill, the cache, streaming, prefetch, speculative decoding), each with its
part's picture, Back and Next. A step lists its settings as the Settings screen draws them, the
plan's reason for a value behind its "?", and the deeper ones folded at its foot. **Last runs** (`GET /api/runs`) lists the runs this server made,
the speed each was expected at against the one it wrote at, with Load again; the same list is on
Models, after your models. Load again opens a run with the settings and the plan it ran with, measuring
nothing. The status line at the bottom names the model loaded, with Unload, and says a load that did
not open the model (its error, or that the engine stopped while it loaded) until it is dismissed. Settings keeps what the answer is
(length, thinking, context, sampling) and a card that opens the Wizard. At the foot, for developers,
the folded **Command** with Copy, and Copy diagnostic, which puts the command and the planner's
whole account on the clipboard for a bug report: the one place a run is copied as a command, on
every UI. The screen shows which
stage of the measurement is running; a value you set yourself in Settings is never overridden.
With nothing loaded and no plan measured, it shows the decisions the settings carry from the last
applied plan. A model is unloaded after ten
idle minutes to give the phone its memory back; the next message reloads it.

The system's Back returns from any tab to the conversation, and leaves the app only from there.

The status line above the navigation bar, on every screen, shows only while there is something to
know or act on: the engine unreachable, connecting, measuring, loading, failed or without a model,
in words and never a figure, and the running downloads ("Downloading 42%", or "2 downloads 42%"),
which lead to Models. Measuring (an auto load's, or Measure in the Wizard) and loading have Stop
there; once the engine has stopped, the line says what was stopped, not as an error, with OK to
dismiss it. A model ready or writing shows nothing there. With "Serve
on the network" on, or once a request was refused for the context, a loaded model whose context is
below what a coding agent's first request needs gets a warning under it: the context, the server's
recommendation, that a larger context takes memory from the expert cache, a link to the setting
that raises it, and a ✕ that dismisses it for that model and context (a refusal brings it back).
The same line stays under "Serve on the network" in Settings. A chat refused for a
full context offers the same link beside New chat. The number and the setting come from the
server (`model.ctx_advice`).

## The chat

The app starts its server with `--chat-only`: the conversations are held by the engine process
([docs/agent.md](../../docs/agent.md)), not by the app, so an answer goes on while the app is in
the background and the same conversations are there for any client of the phone's server, but they
are plain chat, with no tools, no workspaces and no tasks. The agent is the desktop's: a small model
on a phone is not one. The drawer lists the conversations, newest first, with a mark on one that is
being answered, under a search that filters them by title; a row's menu renames or deletes it.

- **No strip over the chat.** The top bar holds the drawer, the open conversation's title ("New
  chat" before it has one), the system prompt and New chat. While the conversation is being
  answered, the model writing it is named under the title in small words; no line of what the
  engine is doing.
- **Moe at the end of the conversation.** While it is answered, Moe in the mood of the stage beside
  its words: "Reading your message…" (after 10 s "Still reading: a long message takes a while…"),
  "Thinking…", "Writing an answer", then "Done." for a moment; a thin bar fills as the engine reads
  the prompt; no figure, no bar for a short prompt.
- **The welcome.** An empty conversation shows the mascot, its face the engine's mood, the same
  status words under it ("Private: everything stays on this phone." when all is ready), and "What
  shall we do?".
- **The transcript.** Your messages on the right; long-press one to copy it or to edit it and send
  it again (everything after it is dropped). The model's answers on sheets, as GitHub-flavoured Markdown
  (tables bordered and scrolling sideways when wide, drawn by multiplatform-markdown-renderer in
  the app's tokens; images are not loaded and HTML is not run; each code block under a bar with its
  language and Copy), its thinking folded above them, with Copy under each and **Answer again** under the last one, which sends the last question
  again as it was (the server drops the old answer). Under a finished answer, one quiet line says
  how it ran, `tg 12.4 tok/s · pp 140 tok/s` (the writing speed, then the speed the message was
  read at), live while it is written; tapping it opens each figure with what it measures (Answer
  speed against what the plan expected; where each token's time went, as whole shares that add up
  to 100%; Found in memory, as "81 of every 100 parts"; Reading the message; Context used; Guesses
  kept) and links to the plan (See the plan, in the Wizard) and to Metrics. A notice says, in words, why
  something did not happen. Stop ends the answer.
- **The composer.** The prompt, across the whole sheet, and under it the + and Send, or Stop while
  an answer is written, as on the web and iOS; the + holds **Image** and **Take a photo**, when the loaded model reads images (a projector file beside
  it; otherwise the two say so, disabled), at most 8 in a message, shown as thumbnails above the
  prompt until sent and on the message after, **Thinking** for this message when the loaded model can
  think (its state said beside + when it differs from the setting; sent as the message's `think`), and
  **Choose from options** (below). Scrolled up while an answer streams, the transcript stays where it
  is and **Jump to latest** appears; tapping it follows the answer again. With no model loaded the status line says so, and the
  engine's line above the navigation bar leads to Models.

The conversations earlier versions kept on the phone are handed to the server once, on the first
launch that reaches it: each becomes a server conversation with its messages, and the phone's copy
is deleted only once the server's answer shows every message arrived (an older server that ignored
them keeps nothing and the phone keeps its copy).

## The look

One look every UI shares (`docs/design.md`): a cool neutral ground with ink as the accent, and
colour only where it carries meaning, above all the machine's three roles (storage amber, memory
teal, compute blue); sheets framed by a hairline, 14 dp corners (9 dp on small parts),
round-ended buttons, and one primary button per screen (Send, Load, Apply plan), in ink. Two palettes, Mist (light) and Ink (dark),
chosen in Settings, or System, the default, which follows the phone. The colours, the mark, the
mascot and the fonts come from one source, `design/` at the repository root, through
`scripts/design.py`, which generates this app's `ui/Palettes.kt`, `ui/Fonts.kt`, `ui/MatSpec.kt` (the cutting mat's measures), the fonts in
`res/font`, their licences in `app/licenses/`, the mark's drawables (`ic_logo` in black for a light
palette, `ic_logo_ink` for a dark one; `ic_launcher_foreground` and the themed icon's
`ic_launcher_monochrome` on the flat ink of `ic_launcher_background`) and Moe's moods
(`drawable/mascot_*.xml`, each with its `_ink` twin for a dark palette), and the drawings of the
machine's parts from the web UI's `ui/public/devices` (`drawable/device_*.xml`, named in
`ui/DevicePictures.kt`); edit there, never the generated files. `ui/Theme.kt` maps the
palette's tokens onto Material's colour roles and writes no colour value of its own. Words, labels,
titles, figures and the wordmark are set in Onest, code and paths in JetBrains Mono, both bundled under
the SIL Open Font License; the APK carries each font's licence from `app/licenses/`, beside
`LICENSE`, `THIRD_PARTY_LICENSES` and the licence of each vendor library the build bundles (`app/bundled/`).

## Settings

Every engine tunable comes from the engine's parameter table (`GET /api/params`): the groups, the
rows, their bounds and help text. The app names none of them, so a knob added to the engine appears
here with no app change, and the same setting means the same thing on the desktop. The page is one
card per group, in the table's order; every card starts folded
and lists, in the table's order, the rows the table marks for a form (`form`; a server that does not
send it offers its basic rows), the same rows the web UI and the iOS app show. Below the groups,
**Advanced settings** folds every other parameter (the experimental and debug rows, marked as such) into
the same group cards; only a path, given at launch, stays off the page. The rows about how the phone
runs the model are there too, and in the Wizard step by step. **Set by you**, first, lists every value
of yours in one card. A draft model or MTP head is chosen from the ones found, or picked with the system's file
picker and copied into the app's storage.

Each row is a name, a "?" and a control. The "?" opens what the setting does, what a higher and a lower
value do (On and Off for a switch), why the plan chose its value, and the setting on the command line. A
row you set says so and shows what it adds to the command line; one the plan could not follow says why. A switch is a switch; everything else is a menu: **Automatic** with
what it comes to now, the values that fit this phone, and **Custom** to type another. A switch or a
menu saves at once. A typed value saves with the check beside the field, with Done, or when the field
is left, and never on a pause. A value that is no number or is out of bounds is not sent, and the
reason shows under the field. Setting a value never moves its row; a closed card says how many of its
rows you set, and **Back to automatic** gives one back. **Reset all my values** removes yours after asking,
leaving what the engine was launched with and the model. "Needs reload" marks only a row whose value differs from the
loaded model's, and a banner offers the Reload. A link from the Wizard tab or the context warning
lands on its row.

**Serve on the network** is the first card on the page, folded like the rest, with its state in
its header even when closed: Off, On with the phone's address, or On but not on a network. Switched
on, the engine listens on every interface, and the card shows the phone's address on its Wi-Fi or
Ethernet network (`http://<phone IP>:<port>`, ready to copy and kept current when the network
changes), the API key (on its own line in blocks of four, masked, with Show, Copy and New key
below it), the base URL a client takes, `http://<phone IP>:<port>/v1`, and a **Port** field. The
port is the server's default (8765) unless the field names another; when another app holds it (a
remote-access app often does), the server takes the next free one, the address shows the port it
took, and the field says it moved. Any OpenAI-compatible client then uses it with
`Authorization: Bearer <key>`: a laptop's coding agent, Open WebUI, a script. A browser opened on
`http://<phone IP>:<port>/` gets the project's web UI, served by the phone's engine: it asks for the
key once and keeps it in that browser. Pages that reach the phone's files or settings answer that
only a client on the phone may do that, as they do for any client on the network. Prompts and answers
cross the network unencrypted, as the card says; use it on a network you trust. A coding agent needs
a larger Context than a chat: its first request alone is about 10k tokens, so set Context to 16384
or more before pointing one at the phone, at the cost of expert cache
([sizing the context](../../docs/server-api.md#sizing-the-context-for-a-client)); the card shows the
context warning with its Raise button. Changing it restarts the engine, and a model that was loaded
is loaded again once the engine is back.

The engine requires a key even when it is not shared: on a phone, loopback is reachable by every
installed app, and an open server would let any of them read a conversation off the event stream.
The app starts it with a random key per launch, written to a file in its private storage that only
it can read (`--api-key-file`, mode 0600, never on the command line), and sends it on every request;
shared, the key is the persistent one Settings shows, so a client keeps working across restarts.
The app never assumes the port: it starts the server with `--port-fallback` and `--port-file` in its
private storage, and talks only to the port that file names once the server has bound it
([server-api.md](../../docs/server-api.md)); the server binds it exclusively, so no other app can
share it. Before it trusts the server there, the app still checks it is the one it started: that
server refuses a random key and accepts the launch's. The server
is stopped and restarted on a background thread, one step at a time, so a restart never races the
old process for the port and a stop never freezes the screen; a stopped server's late exit report
changes nothing. The event stream has a watchdog: the server pings every 15 s, and a stream silent
for two pings is reconnected.

An **Appearance** card follows **Serve on the network**, folded too:

- **Theme**: System, then every palette (Mist, Ink), each with a swatch; System until one is
  chosen. System follows the phone: Mist by day, Ink by night. The choice applies at once, status
  and navigation bars included (their icons dark on Mist, light on Ink). A
  Light or Dark stored by an earlier version becomes Mist or Ink.

The engine cards come next, then a folded **This app** card with Stop and Start engine, and the
**Metrics** entry, always there, which opens the Metrics screen; back returns to Settings.

**Where it runs** is the Wizard's first step: **Reading your message** (the prefill device) and
**Writing the answer** (the devices beside the cores), each a list of this phone's own devices as
the server reads them, with **Automatic** first. Each device is named as it declares itself, with its
backend, and a device the plan found unusable or wrong carries the plan's words beside it. Automatic is no value:
choosing it removes yours, and the planner chooses, as before. It measures every compute device the
build carries (the GPU through Vulkan or OpenCL, a Snapdragon's NPU through Hexagon, all three in
the release APK) on the prefill's wide matmul and arms the fastest, for the prefill only; decode
stays on the cores. Automatic says what it comes to now ("Automatic (now: ...)"), and the Wizard tab says why. The app names no device: the list and its words are the server's. See
`../../docs/npu-prefill.md`.

## Metrics

The Metrics screen, opened from Settings, has the **Record each run** switch, the server's
(`POST /api/metrics/recording`, off by default, remembered by the server): while it is on the server
writes one per-token CSV per model loaded, the same file every UI lists (`GET /api/metrics/records`).
Opening, sharing or comparing a record first copies it from the server into the app's cache
(`GET /api/metrics/records/<name>`), from where the share sheet takes it; Delete asks the server.
The **Engine log** shows the server's recent lines (`GET /api/log`), and its Share sends the app's
own copy, every line the server wrote during this start and the one before, kept in files because
the server is a child process that may go down with the phone. The screen shows the live card for the current or last generation (the rate; while it writes, the share of
each token's time spent waiting for the disk and what it finds in memory; for the last answer, each
token's time split into computing, waiting for the disk, managing the cache and what nothing claims,
as whole shares that add up to 100%, and the processor's temperature where the phone reports it),
then the records: view one, share one, correlate its
columns, or compare two on one axis. The chat shows the writing speed under an answer while it streams. The flash term and the threads
the CPU figures divide by are the server's (`flash_wait_ms`, `compute_threads`, `busy_threads`),
never read from the settings. The fields are documented in `../../docs/telemetry.md` and in the
screen's glossary, whose columns half is the shared dictionary's (`metrics.column.*` in
`ui/src/lib/text/en.ts`) and whose settings half is the engine's parameter table: each setting a file was
recorded with is shown under the table's label, typed and with its unit, and a run's identity names
every setting that changes the reply and is off its default.

## Expected numbers

On a phone with UFS 4.x storage and ~12 GB RAM, streaming Qwen3-30B-A3B-Q4_K_M with the expert
cache at 4000 MiB, 4 I/O lanes and 4 compute threads, decode settles around **0.55–0.6 s/token
(~1.8 tok/s)**, a model ~1.7× the device RAM, lossless. See `../../docs/benchmark-method.md` for
the procedure and the cache/thread sweep; `../../README.md` has the table across models.

## Choose from options

**Choose from options**, in the + menu beside the prompt, turns it into a question and adds a field
for options, one per line.
The model picks one without writing an answer: the options are lettered, the whole request is one
prefill with no decode (`POST /api/decide`), and each option comes back with the probability the
model put on it (they need not add up to 100%; the rest is the model being unsure). A decision is
not a conversation turn: its answer stays on the chat screen until dismissed and is never sent to
the server's conversation. The engine side is
[docs/decide.md](../../docs/decide.md).
