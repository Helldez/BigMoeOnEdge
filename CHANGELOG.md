# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/), and the project aims to follow
Semantic Versioning.

## [Unreleased]

### Added
- **llama.cpp bumped to upstream `v1.3.0` (`f1abd29`, `ggml` 1.4.0)** on fork branch `bmoe/rc-0.62.0-bump`
  ([docs/seam.md](docs/seam.md)): brings upstream's new models (including GLM-5.4, MiniCPM-o 5.5, BitNet b1.58 2B4T,
  Granite Docling V2), DFly2 drafting and DFlash reserve reductions, in-place `GLU` (`#34944`), skipped inactive
  `MUL_MAT_ID` rows on CPU (`#35105`), CUDA/Vulkan/OpenCL/Metal kernel improvements, LFM2/Ministral 3 checkpoint
  delimiters, and the new `HGGC` backend entry in the runtime backend loader. The fork's host-tier isolation keeps
  `moe_cache_host_size` (`#33248`) and BF16 activations (`#33975`) off by default for now, and keeps the CPU-only
  startup prefetch skip (since upstream `#35518` requires `act_gpu_layers > 0`).
- **The benchmark measures the app too** (#981). `scripts/bench-report.py --app` sends three messages to the model
  open in the desktop app, a server or a phone serving on the network, and prints the speeds the app shows with the
  settings and the plan behind them. It changes no setting.
- **The benchmark runs on Windows**, from any prompt: it is one Python script (3.8+, nothing to install) for Linux,
  macOS and Windows. `scripts/bench-report.sh` is still the command, and calls it.

### Changed
- **The benchmark reports what a run depends on**: the context, the batch width, the layers on a device, and the
  settings given by hand; the streaming columns appear only where experts stream. It adds a run on a prompt of about
  3000 tokens, since 30 tokens do not time a prompt, counts a draft's own time in the answer speed as the app does, and skips the `--overlap` run where nothing streams. Its context
  is now the server's 16384 tokens, not `bmoe-cli`'s 2048, so new rows are not measured like the ones before. The
  report no longer prints a folder's path.

### Fixed
- **`bmoe-cli` uses the GPU packs the app installed** (#981). It loaded backends from its own folder only, so with the
  CUDA pack installed by the app, the app ran on CUDA and a terminal on Vulkan or the CPU. A pack of another release is
  left out, as in the app.

## [0.61.0] - 2026-12-30

### Added
- **The web UI says which computer it is on** (#953): its name under the app's, in the sidebar, and first in the
  browser tab's title, so several servers open side by side can be told apart. It is the name given to the computer
  where the system keeps one, else its network name. `GET /api/info` has it as `host.name`.
- **The browser tab says when its computer is working** (#953): a `●` leads the tab's title while the model answers,
  whoever asked, so a row of tabs shows which computers are busy without opening each one.
- **A run says what it ran with** (#975). Each of the last runs (Models, Plan) has a Details button on the web,
  Android and iOS UIs: every setting the model opened with that is not the default, beside the default, and who
  chose it (you, the plan, a launch flag, the server's own rules). `GET /api/runs` carries it as `non_default`, with
  the answer's `cache_hit_pct`, and keeps 24 runs instead of 12. A value past 120 characters is cut short in the
  list; the web UI shows it whole on hover.
- **On-device greedy sampling (`BackendSampler`).** Eligible greedy turns (no grammar, logprobs, logit bias, or penalties) attach a greedy chain via `llama_set_sampler` and read tokens via `llama_get_sampled_token_ith` instead of copying full-vocabulary FP32 logits back to the host, on both plain and speculative verify batches. Uses public llama.cpp APIs only.

### Changed
- **Loading a model again no longer measures the storage again.** The server keeps what the storage probe
  measured on a model file while it runs, and an auto load of the same file (same size and modification
  time) plans from it. A plan asked for (`GET /api/plan`) still measures every time, and `bmoe-cli` is
  unchanged. By @yranjan06 (#959).

### Fixed
- **Connect edits YAML settings written in braces** (#966). An agent's settings file whose whole content, or
  whose `providers`, is in YAML's flow style (`{providers: {other: {...}}}`), as Oh My Pi's `models.yml` can be,
  was refused with "the settings are not a YAML mapping". In two layouts, everything in braces on one line and
  braces opening on the line below their key, Connect went ahead and added a block after them, which left a file the
  agent could not read (the copy it keeps beside the file was intact). The key now goes inside the braces, and
  Disconnect gives the file back byte for byte. YAML the editor does not read (anchors, tags) is still refused and
  left as it is.
- **Thinking off limits reasoning when the template cannot switch it off** (#938). The engine
  closes the reasoning span immediately and uses the lowest available effort unless you set a
  budget or level. The API reports the fallback, and the chat says it once in a conversation. The phone apps
  show the Thinking switch for these models too, so it can be turned back on. By @SficPan (#950).
- **The desktop app says in its window when the server had to take another port** (#638). The notice was a
  system notification alone, easy to miss; the status bar shows it now until it is dismissed. By @NginxL (#836).
- **The Android engine's notification no longer looks like a download** (#869). It stood under the
  system's download icon, an endless animation, for as long as the engine ran, model or not. It
  carries the app's mark now, a still icon; a model's download keeps the download icon while it runs.
  Whether the animation is the processor use reported in #869 is not confirmed.
- **The real-layer device probe matches llama.cpp's routing-index layout.** It built routing indices
  as contiguous `[k, n_tokens]` tensors instead of 2-D views strided by the expert count as
  `ggml_argsort_top_k` produces, which crashed OpenCL on IQ-quantized MoE experts (#972). The cause is
  read in the code and a test holds the layout; the run on that GPU is still owed.
- **The planner refuses a prefill device whose buffer layout cannot address one streamed expert at a
  time.** Using the same geometric check as the prefill arena, `--auto` leaves incompatible devices
  out at plan time with the reason instead of arming them and falling back at load (#936, #972).
- **The speed shown with a draft counts the time spent drafting.** The web, Android and iOS UIs, the server's log, its
  `timings` and the measured speed of the last runs divided the tokens by the decode's time alone, so an answer written
  with a draft (MTP, DFlash, n-gram) read faster than it arrived. `tok_s` and a token's `wall_ms` now hold both, and the
  token event carries the drafting on its own as `mtp_draft_ms`. The same answer takes the same time as before; only the
  figure is lower. Without a draft nothing changes. The CLI's summary and CSV keep the decode's rate, with the effective one
  on the line below.
- **Live decode speed, bandwidth and wait metrics now agree with the answer average under speculative decoding** (#973).
  When a verify decode confirmed several tokens (`mtp_batch > 1`), the web, Android and iOS UIs divided one token by
  the batch's `wall_ms` and fed the zeroed carry-along rows (`wall_ms = 0`) into the live EMAs and sparklines (and
  `scripts/bench-analyze.py` computed per-token percentiles without `mtp_batch`). Live consumers now compute
  `(1000 * mtp_batch) / wall_ms` on timed rows only, advance web EMAs as ratios of smoothed token/time/byte sums,
  scale live mobile breakdowns per token, and skip carry-along rows for rates while still updating state fields. The
  speed under an answer being written on Android is the same ratio: it averaged each pass's rate, which read high
  when passes confirm different numbers of tokens.
- **A draft file named for another model no longer stops a load** (#975). Settings are one set for every model, so
  the draft model or the draft head chosen for one went to the next, which refused to load. A draft file whose header
  proves it another model's (its vocabulary, width, architecture or layers) is now left out, as a projector or an
  adapter is, and the settings say so (`unmet`); a missing file is still refused by name.
- **The list of runs shows a file by its name** (#975): a projector, adapter or draft file a person set was listed
  with its folder.
- **On Android, buttons no longer squeeze the text they stand beside.** In the last runs, with Details added, the
  model's name had no width left and its date broke at every letter. On every screen a button now goes under its text
  when the text would keep less than half the width, and several buttons take wrapping lines of their own, whatever
  the screen's width or the type's size. The Details button itself read `machine.runs.details` on Android and iOS:
  `scripts/words.py` missed a word picked inside the call, and its check now fails on one.
- **On a phone's browser, menus and folder paths stay on the screen.** In Settings, Engine, a menu was as wide as its
  longest choice, and in Models the path of the downloads folder ran past the edge.
- **A device expert cache now unlocks speculative drafting (MTP / paired drafter) from Load 1** when the model offers a draft and the front-end keeps measured records. Pending graph-width (`width_side`), staging (`staging_side`), and priced device-cache (`device_tier == 1`) trials yield to the draft, and on an unconfirmed unified-memory `answer_device` check only an inline MTP head arms on Load 1 (external head/drafter files wait for Load 2 so peak RAM beside the CPU reference stays bounded); the load's `draft_off` windows record both `no_spec_tps` and `device_cache_tps` (plus `device_cache_draft_tps`), and if the draft fails to open the replan falls back to the undrafted device cache.

## [0.60.0] - 2026-12-25

### Added
- **llama.cpp moved to upstream `d5805a3` of 2026-12-23** (b13683), 182 commits past the 0.58 base. The fork's
  commits moved with it, and one is new ([docs/seam.md](docs/seam.md)). With it come, for the hardware each names:
  IQ-quantized experts on Adreno GPUs over OpenCL, and OpenCL kernels cached on disk; fused expert kernels and
  replayed command buffers on Vulkan, and expert matmuls on Adreno through Vulkan; grouped matrix-vector products
  and faster prompts for Q2_K, Q3_K and IQ2 on CUDA; BF16 and ternary (TQ1_0) operators on Metal. Their speed on those
  devices is upstream's claim, not measured here yet.
- **A DFlash drafter is measured before it is placed.** Its context opens only beside the model's, so the plan used to
  charge it from its file and header; now it is fitted with the model, and what the model keeps for it to read is
  charged on top.

### Changed
- **The README opens on a drawing of how the engine works**, silent and in a loop: a model larger than the
  memory, the plan for a machine, the same plan on other hardware, and any MoE model, quantization and
  system. In light and dark, in every language's README, with a link to the full video with a voice.
- **Prompts may tokenize differently on some models**: upstream fixed how text is split before tokenizing for AFMoE,
  Laguna, Tiny Aya, SuperBPE, GPT-4o, Tekken and DeepSeek LLM vocabularies. Answers of models whose activation is the
  exact GELU may differ in the last digits from 0.59's.
- **The Android NPU build takes its toolchain image from llama.cpp's Hexagon manifest**, pinned by digest, instead of a
  tag that can move under a release.
- **The engine log says why pinned memory was refused, and how the engine ended** (#949). A dense weight
  the system will not pin is named with its size, the call that refused it, its error and the memory
  available at that moment. The line used to print the engine's own per-buffer maximum, which was not
  the limit that had been hit. On Android the log's last line is now the engine's exit code.
- **A long agent task asks before it stops** (#947). After 30 rounds of tool calls on one message the
  agent used to stop, and going on meant another message, which reads the whole context again: on a
  machine without a GPU, with a long context, that can take hours. Now it pauses and asks, in every mode;
  Keep going goes on in the same run with nothing read again. The count is a setting, Agent rounds before
  asking (`--agent-rounds`, 0 never asks). A scheduled task, with nobody to ask, still stops there.

### Fixed
- **A GPU slow at reading prompts is no longer tried for a streamed model on its answer speed alone.** On a
  machine whose GPU shares the memory, `--auto` weighs the model streamed on the cores against the GPU with
  a cache of experts. Until a load had timed a prompt on both, it compared only how fast each writes an
  answer. On a 12 GB phone that chose a GPU the plan itself had measured 11 to 27 times slower on prompts:
  the first answers started after 40 to 54 seconds, and on a 733-token prompt the GPU was lost.
  The plan now counts the prompts a request brings from the first load, at the rates it already measures
  for this model. A GPU as fast on prompts as what reads them otherwise is weighed as before.
- **A GPU that stops answering no longer crashes the engine.** Closing the session after such a turn waited
  for the lost device inside llama.cpp, and the error raised there ended the process on the spot. The
  engine now asks first and leaves what cannot be closed. The server answers the request with its error,
  then ends in order (exit code 3) to be started again by the app or the service, since the GPU and the
  memory held on it come back only with a new process. On iOS, where the engine runs inside the app, it
  stays up with no model loaded.
- **A long prompt no longer runs a small card out of memory.** The device expert cache was sized without the memory
  the backend takes for itself while it computes a wide pass, and on a 12 GB card with the model's own MTP head on
  the first long prompt ended the engine. The device probe now measures it on the model's own matrices, and the plan
  leaves it free from the first load on.
- **A lost Vulkan device still narrows the next plan.** The new Vulkan backend returns an error where it threw, which
  the record of a failed width (#775) did not see. The error is now recorded too, on any backend, where the device
  is really lost: a graph that failed because the memory was taken for a moment narrows nothing. The width kept is the
  prompt's widest pass, since a loss shows on a later graph than the one that caused it, and a prompt of a few tokens
  keeps none. Routing read back from a device that failed ends the turn instead of the process; a device lost during its
  answer check is no longer kept as one that computes wrong answers; and one lost while it is probed is a failed probe.
- **On Windows an error a device throws ends the turn, not the program.** The build told the compiler that llama.cpp's C
  functions never throw, so it could leave out the code that catches what a backend throws through them.
- **A saved reasoning level the model does not have no longer fails every turn.** More templates name the levels they take
  (gpt-oss among them) and refuse the others. A level saved in the settings is left out for such a model, with a line in
  the log, also where only the template says no; a level the request itself asks is refused as before, with the levels the model takes.
- **The plan counts all of what an MTP head reads on models with several residual streams** (Qwen 4, DeepSeek V4). It
  priced those rows at the model's width, a fraction of what llama.cpp allocates for them, so a card could be planned
  too full.
- **`tool_choice: "none"` keeps the cached conversation.** llama.cpp now adds a sentence about it to the last user message,
  which would have made the next turn compute the conversation again from there. It is turned off.
- **A refused pin copies the whole dense set** (#949). When the system would not pin one of the dense
  weights, those already pinned stayed so and the rest became ordinary memory; a 12 GB phone stopped
  loading there. Now every pinned buffer is given back and the whole set is read again as ordinary memory,
  the "copied into memory" setting that loads on that phone. The run's metadata and the command line's
  report say `anon` for such a load, where they used to say `pinned`. The load takes longer by one more read
  of the dense set.
- **Local plain chat keeps answering when a conversation fills the context** (#797). A notice says
  how many older messages the model can no longer see; the transcript is kept. The system
  prompt and latest turn stay, and loading a larger context tries the full transcript again.
  Coding clients still receive their usual context error. By @GotinhaAzul (#955).

### Known limits
- **Decode on some integrated GPUs through Vulkan is slower than in 0.59** (#968): 19% on the one measured, an AMD
  Vega on Windows, from a fused expert kernel of the new llama.cpp. The output is correct. Until upstream fixes it,
  `GGML_VK_DISABLE_FUSION=1` set before the engine starts avoids it ([docs/backends.md](docs/backends.md)).

## [0.59.0] - 2026-12-20

### Added
- **The last runs are on Models, each with Load again** (#939). The runs the server made are kept in its
  data folder now, so the list outlives a restart of the engine (an app that ends its engine, or one the
  system ends, used to show an empty list). Load again opens a run with the settings and the plan it ran
  with, without measuring the machine again (`POST /api/runs/load`); the Wizard's Last runs has the same
  button. On every UI. The file is written a few times a run (as it begins, at its first answer long
  enough to time, as it ends), never an answer's, and keeps neither the plan's long explanation nor what
  the server was launched with. A run asked for while a load or a measurement is under way is refused
  before any setting changes.
- **Unload is on the model bar** (#939): the engine card at the foot of the sidebar on the web and desktop UI,
  with Stop there while a model is measured for or loads, and the status line on Android and iOS, which now
  names the model loaded. No more looking for the loaded model's row on Models.
- **The Wizard shows the model's characteristics**, the ones its check shows before the download:
  architecture, experts and how many a token uses, layers, what stays in memory, what streams from
  flash and how much of it a token reads, size on disk. On the web, desktop, Android and iOS, from one
  list; `GET /api/plan`'s `model_facts` carries `arch`, `n_layer`, `n_moe_layer` and `resident_bytes`.

### Fixed
- **The NVIDIA and AMD GPU packs are on the release again.** v0.58.0 and the first v0.59.0 build went out
  without them: since the llama.cpp of 0.58.0 the AMD module's device code, for every GPU llama.cpp
  builds it for, is about 2 GB, too large to link, and a pack waited on both modules, so the NVIDIA
  packs were dropped with it. The AMD module is built with its device code compressed now, as the NVIDIA
  one already was, and each pack waits only on its own module. The v0.59.0 release assets were rebuilt.
- **A load that did not open the model is said wherever the person is** (#939), with why, and also when
  the engine itself stopped while the model loaded: the server keeps a small record while a load runs, so
  the next start knows the last load ended the process. The notice (`last_load` in `GET /api/info`) stays
  across restarts until the next load or a dismissal (`POST /api/last-load/dismiss`), which also takes the
  host out of `error`, so the notice does not come back as the old error banner. A stop the process is asked
  for (SIGTERM or SIGINT: an app stopping its engine, a service manager, Ctrl-C) is a load stopped, never
  told as one that ended the engine; a damaged record is dropped, never a reason not to start. The notice
  names the file, never its path. Before, a
  failed load was said only on Models, and a load that crashed the engine left nothing but an empty model
  bar.
- **`GET /slots` says where a long prompt stands** (#858). The slot carried only `id`, `n_ctx` and
  `is_processing`, so a client written for llama-server had nothing to draw a progress bar from while a
  prompt went in. It now has llama-server's counters, kept live chunk by chunk and left as the turn ended
  once it has: `id_task`, `n_prompt_tokens`, `n_prompt_tokens_processed`, `n_prompt_tokens_cache`,
  `n_past`, and `next_token` with `n_decoded` and `n_remain`. Every chat turn and text completion fills
  them, whether or not its own client streams `prompt_progress`. The `/metrics` counters still move once
  per turn, as before.
- **A text completion reuses what the context already holds** (#853). `/completion` and
  `/v1/completions` started every request from an empty context, so regenerating a 9666-token prompt
  prefilled all of it again, about 12 s each time. A raw prompt is now diffed against the context's
  tokens like a chat turn: sent again it prefills one token, extended it prefills the new part, and a
  chat turn after it keeps whatever prefix still matches. Decoded greedily on the cores, the answer is
  the one a fresh context gives (a session test checks it); on a GPU the reused part can round
  differently, as llama-server's `cache_prompt` documents. The engine keeps one record of what its
  context holds on any chat session, whether or not a turn speaks through the template. A completion
  now continues the session's random stream like a chat turn: with a fixed session seed and no sampling
  in the request, the same prompt sent twice no longer draws the same text (a request's own `seed` does).
- **A model that does not load says why** (#857). The failure read only "could not load the model:
  <path>", on every UI, and the cause was in llama.cpp's log, which a person in the app never sees.
  The first error line llama.cpp logs while it loads is now kept and handed on with the failure:
  "... (error loading model: tensor 'blk.2.attn_k.weight' data is not within the file bounds, model is
  corrupted or incomplete)" for a download cut short, "(failed to open GGUF file ...)" for a file that is
  not there, and the architecture or the type it does not know for a model this build cannot read. An
  MTP head or drafter file that does not load says why the same way. Bytes of the file llama.cpp quotes
  (a file that is no GGUF has its first four in the message) reach the message as valid UTF-8, so the
  record of the last load can always be written.
- **One model folder is saved once, however it was spelled** (#857). The UI sends back the folder list
  it was given, written with `/`, beside a folder picked in the system's own form, and on Windows the same
  folder ended up twice in `settings.json`. The list is saved as the library uses it, one entry per
  folder.
- **A browser on the network gets the web UI from the phone** (#864). With Serve on the network on, the
  API answered but `http://<phone IP>:<port>/` said "The web UI is not built": the APK carried no UI and
  the app started the server without `--ui-dir`. The APK now carries the web UI built from `ui/` (the
  release and PR builds build it first and check the APK has it), the app copies it out beside the
  catalog when it was installed or updated, and starts the server with it. The browser asks for the
  API key Settings shows, once.
- **The web UI builds on older x86 CPUs** (#851). Vite 8.4.0 failed there; the UI now takes 8.4.1, the
  release the report found working.

## [0.58.0] - 2026-12-19

### Added
- **The sidebar says which version is running** (#932, from #930), at its foot under the engine card, on
  the web and desktop UI. It is the engine's own number from `GET /api/info`, as the phone apps show it
  in Settings, so a browser on a server elsewhere names that server's version. A bug report no longer has
  to ask for it.
- **`scripts/gguf-npu-coverage.py` says which tensor types the Hexagon NPU's matmul refuses**, from the
  header of a partly downloaded gguf, before the weights are fetched. The accepted set and the type names
  are read from llama.cpp's sources, and the exit status can gate a download (`docs/npu-prefill.md`).
  By @ChristianKurz (#916).
- **Mistral's NemoChonk models load** with llama.cpp moved to upstream `76559a2` of 2026-12-19, 311 commits
  past the 0.56 base. The fork's commits moved with it ([docs/seam.md](docs/seam.md)); every
  byte-identity gate passes on the new pin. NemoChonk has no gate of its own yet.
- **Qualcomm's Adreno kernels ship with their licence.** The OpenCL backend calls Qualcomm's binary kernels
  for the dense matmuls and flash attention of a prompt on Adreno 840/850 phones and Snapdragon X2 laptops
  (decode is unchanged). The Windows ARM64 archive and now the APK carry the library as Qualcomm publishes
  it, with `LICENSE-adreno-opencl-kernels.txt` beside it. A build that was to fetch it and could not fails,
  so no release goes out without it by chance, and the release and PR builds check both files are there.

### Fixed
- **A plan no longer counts on taking back memory that nothing can take back** (#927). On a 12 GB
  phone, Qwen4-35B-A3B planned to hold 5.6 GiB with 5.5 free and the phone restarted while it loaded.
  Two rules let the plan reach that point: the expert cache moved onto a device that shares the host's
  memory (the NPU or the GPU) kept the room the plan had left it as a cache the kernel may drop, which a
  device buffer is not (the plan held 5066 of 5066 MiB, 2554 of them on the NPU); and the dense weights
  stayed pinned in a plan whose memory account was already over its ceiling (4158 of 3577 MiB with the
  prompt on OpenCL). The device cache now gives that room back and is charged as locked memory, the
  prefill device it replaced leaves the account, and a plan over its ceiling holds the dense weights
  as ordinary memory, which the system can still compress, rather than pinned. The account's line says
  when a run is over what it may use. A dense policy set by hand is kept.
- **The Android app's engine log survives a phone restart** (#927). Each line is written through to
  storage instead of only flushed, so a load that takes the phone down still leaves the log that
  explains it under Metrics.
- **`--auto` finds the device cache that drafts, on a machine whose GPU shares the memory** (#925). A streamed
  model is served from the cores or from a device expert cache, and the two were compared without a draft;
  the model's own head was considered only for the side that had won. Where the cache alone was the slower
  one, the cache drafting with the head was never tried. The device side is now weighed with the draft it
  would serve with, measured where a load timed it. With `--mtp` or `--drafter` typed, each load now also
  keeps what its side decoded, so the choice settles on a measurement instead of two close estimates.
- **A routing record taken while the model drafts is read one token at a time.** Such a load records every
  verify as one batch of several positions, and each was counted as a single token: a verify then looked
  twice as heavy to read, and the plan priced the draft at half its speed or less and kept it off. Records
  already on disk are read correctly too.
- **An MTP head in a file of its own is paired with its model, and can be downloaded** (#931, from #930).
  Head files cut out of their model keep the model's block count (ggml-org's and unsloth's Qwen4-35B-A3B
  heads declare 41 blocks and carry only block 40), and the server counted a file as a head only where
  every declared block was one. So it listed such a file as a model, never paired it, dropped it when it
  was chosen in Settings, and the Hugging Face check refused to download it. A file not part of a split
  whose tensors start at its first prediction block is now a head, read from the header (`first_block`).
  The check also offers a draft file (a head or a draft model) for download like a projector or an
  adapter, where it lands beside the models and is paired by its header.
- **A compute module that hangs on first load no longer holds up every start** (#862). The server
  and CLI try the module in a child first. After 120 seconds they stop the child and continue with
  the other backends. The log and app name the skipped module and say how to retry. The desktop
  shows which module it is waiting for. A module skipped this way is checked again on the first start
  of the next release. By @gjjkbssg (#921).
  [How it works](docs/backends.md#when-a-backend-module-never-finishes-loading).
- **The Android app keeps one API key when the engine serves this phone alone.** With "Serve on the
  network" off the engine took a new random key on every start, so a script or another app on the same
  phone lost access at each restart. The key saved with the install is now used in both modes, and
  Settings shows it with the local address (`http://127.0.0.1:<port>/v1`). The server still listens on
  loopback alone. By @ChristianKurz (#915).
- **0.57.1's Windows ARM64 archive carried Qualcomm's Adreno library without its licence.** The licence
  ships with it from this release, and `THIRD_PARTY_LICENSES` names Wuffs and the Vulkan shader compiler
  (shaderc, glslang, SPIRV-Tools, SPIRV-Headers) that the new base builds in. The configure now fails
  while a library llama.cpp registers a licence for has no section there.
- **A bump can no longer silence a backend feature.** The entry points the engine asks a backend for by
  name are listed in one header (`core/src/util/backend_procs.h`), and the `llama_contract` test fails when
  the pinned llama.cpp no longer exports one, where the feature used to stop without a word.

### Changed
- **A release is built from its tag into a draft, and published whole.** Pushing the tag starts the APK
  and desktop builds, which attach every file at the end to the release's draft, as llama.cpp's release
  does; a person publishes the draft once it is complete, so nobody meets a release with half its files.
  `scripts/gpu-cache-check.sh` says before tagging whether main has cached the GPU modules the release
  needs (one not cached is built by the release, hours for CUDA on Windows), and the desktop build says
  it at its top. Each file attached as soon as it was built (0.57.1's run) is withdrawn: it published a
  release in pieces. Steps in `docs/releasing.md`.
- **An image's size is read by the decoder that encodes it.** Upstream decodes images with Wuffs and no
  longer vendors stb; the engine asks mtmd for an image's size (`mtmd_helper_get_media_meta`) before it
  decodes, so what is refused for its size and what the encoder reads agree.
- **A model's own MTP head reserves its real row width** (`llama_model_n_embd_nextn`): wider than the
  embedding on a model with hyper-connections (Qwen 4, DeepSeek V4), where its device rows were sized short.
- **The Android build needs no shader compiler.** The Vulkan backend builds its own and compiles its
  shaders on the phone; `scripts/android-gpu-deps.sh` no longer fetches SPIRV-Headers or looks for glslc.

### Tests
- **G25h compares a device cache filled in place with the same cache filled by copies.** The model held
  whole computes on another path with its own rounding, on the old pin as on the new: logprobs differed from
  the first token, and the text agreed only until a near-tie flipped. The same cache with its misses copied,
  no read-ahead, no lend, no warm, is identical bit for bit, token for token, with the read-ahead, the
  lend and the warm each held to it.
- **CI builds the Hexagon backend's host side without the SDK** (upstream's `GGML_HEXAGON_STUB`) on the
  pinned fork and runs every suite upstream's own CI runs, on the same runner, on every PR.

## [0.57.1] - 2026-12-16

### Fixed
- **A projector is no longer paired with every model of its width.** Since 0.57.0 a projector found
  beside a model was used for any model as wide as it, and models of one width are many: on a phone with
  one folder of models, Qwen3.6's projector went with MiniCPM5 and Qwen4 as well, costing its memory and
  giving them images encoded for another model. A load now takes one by itself only where it fits and
  belongs: its `general.name` names the model (a tuning such as `-qat` still does), or the model is alone
  in its folder (#912's case). One that only fits is still offered in Settings, Projector file, and the
  Models list says "fits …: choose it in Settings" on every UI.

## [0.57.0] - 2026-12-16

### Added
- **Models already in the Hugging Face cache are used where they are** (#908). Adding
  `~/.cache/huggingface/hub`, or any folder of a model in it, lists the models by name with their
  repository, split sets too, and nothing is downloaded or copied. Where the cache holds models, Add a
  folder of models offers it. They load from another device as well, by name and not by the hash the
  cache keeps them under, and are never deleted from here: other programs share them.
- **Moe says what the model is at, on every UI**: nine moods in place of four, each its own pair of
  eyes (ready, measuring, loading, reading, writing, waiting for you, glad, error, asleep). It stands
  at the end of a conversation for the whole round, where the plain logo showed only before the first
  word, and is glad for a moment once the answer is done. A mood stays at least a second and Moe
  blinks between two, so a quick change is seen; with reduced motion only the eyes change. The moods
  and their times are in `design/logo.json` ([docs/design.md](docs/design.md), "The mascot").
- **A model brings its projector** (#897). Adding a vision model from a Hugging Face repository downloads
  the repository's projector with it (a tick on the check leaves it out; `"projector": false` over the
  API), so it reads images with nothing to place by hand. Repositories all name theirs `mmproj-F16.gguf`
  or so, and one folder keeps one of them: it is now saved under its repository's name, shared by the
  quantizations of one repository and fetched once. **Projector file** and **Image tokens** are in Settings
  on every UI, where they were hidden, and the first lists the ones found.
- **LoRA adapters** (#897). `--lora FILE` and `--lora-scale` apply one adapter over a streamed or a held
  model, gated byte for byte on every expert layout, and priced by `--auto`. On every UI an adapter is
  listed on Models with the models it was made for, with **Use** and **Stop using**, and is in Settings;
  none is ever applied unasked. The Hugging Face check names an adapter as one and lets it be downloaded.
- **Models says what each companion file goes with** (#897): a projector, an adapter or a draft file names
  the models on this machine it fits (`goes_with` in `GET /api/models`).

### Changed
- **The conversation lies on the Wizard's cutting mat, on every UI**: the web and desktop showed only
  its fine lines, faded, and the phone apps a plain ground. Words with no sheet of their own sit on a
  wash of the ground, so no line runs through them. The grid is centred on its box, a firm line through
  the middle both ways, and has no ruler ticks: it no longer starts hard at the left edge. The mat's
  measures, until now written by hand in the CSS, the Kotlin and the Swift, are in `design/mat.json`,
  from which `scripts/design.py` writes each UI's ([docs/design.md](docs/design.md)).

### Fixed
- **The device cache gates no longer fail at random on Windows, or pass without a cache.** The loopback
  device they run on reports the system's free memory there, so a few MiB taken by another process
  came off a 4 MiB cache and left none: `G25w the warm filled no slot`, while the other G25 gates
  passed having tested nothing. The gates now keep their cache and fail when it is not the size
  they asked for, which a run's summary says (`RunSummary::device_cache_mb`). The engine's rule for
  real devices is unchanged.
- **A phone with a Hexagon v85 NPU gets its NPU** (#767). The APK built DSP skels from a list of
  generations written by hand that ended at v81, while the pinned llama.cpp's backend asks a v85
  phone for a v85 one, so the phone ran its prompts on the CPU with nothing in the log. No build
  names a target any more, and each comes from where llama.cpp keeps it: the Hexagon skels and the
  CUDA architectures from its own CMake (`cmake/llama_targets.cmake`: a `bmoe-htp-skels` target for
  every skel ggml-hexagon declares, and for the shipped CUDA pack ggml's list with each PTX-only
  architecture also as machine code), the HIP targets and the Snapdragon toolchain image from its release workflow, read
  as YAML (`scripts/llama-targets.py`, replacing `check-gpu-targets.py`). A llama.cpp bump now
  brings its new targets along. The APK's Hexagon build moves with it to the toolchain image llama.cpp's own
  release uses (v0.8, Hexagon SDK 6.7). Found and checked on a v85 phone by @ChristianKurz (#913).
- **A startup log names the backend module it reached** (#862). The server logs each backend pack
  preload, each bundled variant it inspects, and each registration with its result and elapsed
  time. An unreadable variant gets the system loader error and a variant without the entry point
  gets an explanation. Windows handles probe errors without a missing-DLL dialog. Bundled
  modules keep ggml's family order and variant scores, and an explicit `GGML_BACKEND_PATH`
  still loads before installed packs are registered. When the server binds its port but never
  answers, the desktop app shows the end of the startup log. By @gjjkbssg (#871).
- **bmoe-server warms the device cache again when the plan turns that on.** The server rebuilds a load
  from parameter values, and the experts `plan.cache-warm` picks from the routing record are not a
  parameter, so a planned or pinned `device-cache-warm` opened with an empty list and read nothing.
  One server function (`carry_plan_lists`) now takes every config a load opens, the load's own, its
  fallback half and the other side, with the plan its values came from, also a plan applied by hand
  and loaded without auto planning, and gives it that plan's list where the model is the plan's and the
  switch is still on (`srv.load.warm-lists`); a list never goes to another model. A load whose config
  has the warm and a device cache on but no list logs a warning (`srv.load.warm-unlisted`). A load whose
  plan fails no longer runs the previous plan's list, and the plan layer and the plan behind it change in
  one step. bmoe-cli was not affected. Server checks: a warm planned, one applied by hand, and another
  model with the switch pinned on, which opens with no list and logs the warning once (#893).
  By @pt7777 (#894).
- **A device expert cache is planned only where the device computes from it** (#904). llama.cpp's MoE
  cache gives each layer a view of one large tensor, and the Snapdragon NPU's backend refuses a matmul on
  a quantized weight that is a view: the cache was allocated and never read, and a model planned at 47
  tok/s ran at 4-5 with its experts computed on the processor from the mapping. The plan now asks each
  device that question too (`runs_expert_view`), and where it is refused the experts stream on the
  processor, with the reason on the cache's setting. Holds for any device and any expert format.
- **The Snapdragon NPU computes from the device expert cache** (#904). The fork's Hexagon backend accepts the
  view the cache gives each layer and reads it in the layout its bank was written in; a device that still
  refuses is named in the log.
- **Experts in six formats are written to their own slot on the NPU** (#904). Q5_0, Q5_1, IQ2_XXS, IQ4_XS,
  NVFP4 and F8_E4M3 weights written one expert at a time, as the cache writes them, all landed on the first
  slot. The device prefill writes each expert at its own address and was not affected. A host test now covers
  every format the backend tiles.
- **A projector beside its model is paired by what it fits, not by its name** (#912). A model whose
  conversion renamed it (unsloth's Gemma 4 26B-A4B QAT, "smart Q4_0, QAT-lossless") was never paired
  with the projector it ships, which keeps the base's name, so it loaded without vision. A projector now
  goes with a model when its output is as wide as the model reads and it encodes images; the name only
  picks among several that fit.
- **A projector named for one model no longer follows every other** (#897). Settings are shared by the
  models, so a projector chosen for one was opened with the next, and the load failed. One that does not
  fit is left out, and the setting says so.
- **A service keeps a draft file given by a relative path** (#897): `bmoe-server service install` made only
  the other path flags absolute.

### Documentation
- **The showcase page has a video**: in three minutes, what `--auto` measures and decides, the
  Wizard, and Qwen4 on a 16 GB Mac and six graphics cards. It loads only when played.

## [0.56.0] - 2026-12-13

### Added
- **The server keeps the per-token metrics records, and every UI reads them** (#880). One CSV per
  model loaded, written by the server from its own events while Record is on (off by default), in
  the shape the phone apps wrote themselves until now: `GET /api/metrics/records`, `POST
  /api/metrics/recording`, and each record read or deleted by name. The web and desktop UI gets the
  Records the phones had (list, one chart per column, two columns of one record, one column of two
  records, a glossary, download), and the iOS app the views only Android had. The phone apps no
  longer write a CSV of their own.
- **The engine log on every UI** (#880): `GET /api/log` (and `/api/log/text` for a report) gives the
  engine's last 4000 lines, kept in memory. The web shows them with Copy and Download, iOS gets the
  Share `docs/screens.md` promised, and Android shows them beside the log files it keeps.
- **One dictionary for the three UIs** (#880). The phone apps' words are written from the web UI's
  (`ui/src/lib/text/en.ts`, with the phones' own in `phone.ts`) by `scripts/words.py`, which CI runs
  with `--check`. Android's `Words.kt` and iOS's `ScreenWords.swift`, kept by hand, are gone, and
  with them the drift: "Engine not reachable" against "The engine is not running.", "Reasoning"
  against "Thinking", three wordings of the reload notice.

### Changed
- **llama.cpp moves to upstream `e43fe3b` of 2026-12-11**, 214 commits past `dd6b0fa`, on the fork
  branch `bmoe/rc-0.56.0-bump` ([docs/seam.md](docs/seam.md)). The six fork commits carry over; the
  device expert cache commit meets upstream's own cache changes as follows:
  - **Direct I/O.** Upstream now reads a cache's misses from the file with direct I/O when the
    mapped experts are larger than memory, on macOS too. A device whose slots the host writes in
    place gets no such reader: its misses are filled, so on a Mac the reader would have been
    8 idle threads beside the fill lanes.
  - **Lookup inside the graph.** Upstream's CUDA lookup inside the graph stays off wherever the
    host's lists serve the misses: fills in place, read-ahead, a lent cache, looped layers. The
    plan does not arm it yet.

  The Hexagon fused-output fix also covers upstream's new `rms_norm`+`mul`+GLU fusion. Gates 61/61.
  On the 16 GB Mac, a run without the device cache answers byte-identically to the previous base,
  and so does one with it (Qwen3.6-35B-A3B Q4_K_M, the cache pinned at 4096 MiB, MTP on), at
  the same speed: 20.4 against 19.9 tok/s over four alternating pairs. Not yet run on a phone,
  iPhone, CUDA, Vulkan or ROCm.
- **The base brings**: sparse flash attention over a q8_0 K/V cache for `qwen4exp` on CUDA and
  Metal (#33682, #33007); CUDA fusions of the hyper-connection weights (#34052, #33707) and of the
  GDN prologue (#33868); `llama_decode` returns -1 instead of aborting on a batch larger than
  `n_batch` (#30523). Kolibri is now Bienenelfe (`bienenelfe1`); `kolibri1` files still load.
- **Machine is now the Wizard, and every measurement or load opens it** (#880): on the web,
  desktop, Android and iOS, a load or measurement that starts, from any screen or any client, takes
  the person to the screen that shows its progress and the plan it runs on. The first run keeps its
  own steps.
- **Settings are a name, a "?" and a control** (#880), the same on the web, desktop, Android and iOS.
  The "?" opens what the setting does, what a higher and a lower value do (On and Off for a switch), why
  the plan chose the value in force, and the setting on the command line; no help is written on the
  page. Nothing on a row, or on the Wizard's map and steps, is squeezed into a narrow column: what does not fit goes
  below, at full width. A row you set shows what it adds to the command line (`GET /api/config` `flags`). Every number and device is a menu: Automatic with what it comes to now, values that
  fit this machine, and Custom to type one. Writing the answer and Device backends stay lists to tick
  where the machine has several devices, since they can work together. The Wizard's steps draw the
  same rows, the plan's reason behind each "?", in the order `--auto` settles them: where it runs, memory, prefill, expert cache, expert streaming, prefetch,
  speculative decoding; the experimental and debug rows are folded at the foot of each step. Keep
  this, and the speed and memory priced against the plan, are gone: a row stays where it is when it is
  set, and has one way back, Back to automatic.
- **The Wizard shows everything automatic chose**, on the web, desktop, Android and iOS. A setting the
  plan changed was folded at the foot of its step when it was experimental: with the cache moved to a
  device, "Expert cache" read off and the row with its size was out of sight, and so were what the
  first answer measures and how the device's cache is filled. `GET /api/plan` now lists what the plan
  `settled`, and those rows are in the open; the debug ones stay folded. With several cards the device
  expert cache is one total: its row says over how many devices, and its "?" each card's share.
- **The plan's reasons follow the value in force.** Where the stream's cache moved to a device that shares
  the memory, the plan still gave the stream's reasons: 736 MiB for an expert cache that was off, 1024
  tokens a pass where 2048 ran, overlap waiting to be measured, prompts and experts on the CPU. Each is
  now said again by the rule that changes it, through one helper every such rule uses.
- **`POST /api/plan/try` no longer calls an unknown speed the same.** Where the plan's price does not
  read the change (a thread count, the context, a draft), it answered "About the same speed"; it now
  says the plan has no estimate.
- **Settings hold everything in one place** (#880). **Set by you**, first on the page, lists every value
  you set, the Wizard's among them, to change or give back there; each row also stays in its own card.
  **Advanced settings** list every other row, those about how the machine runs the model included.
- **A draft model or an MTP head file is found, or picked, never typed** (#880). Automatic uses the one
  file beside the model made for it, read from the headers, and the menu lists those found in your
  model folders, with "Choose a file…" opening the system's own file dialog (a browser, which cannot
  name a file of the machine that runs the engine, still takes a path). Choosing a draft model as the
  source of drafts with no file named finds it instead of failing. The server pairs a head file as it
  paired a draft model, and the plan weighs it.
- **A typed setting saves the same way everywhere** (#880): with the check beside the field, Enter or
  Done, or on leaving it. The web saved on a typing pause, which could store half a number.
- **`GET /api/params` carries what those menus need** (#880): `choices` on numbers too, `custom` and
  `effects`, and `file` for a row that names a file made for the model, whose `choices` are the ones found. `automatic` and a choice's `backends` are gone: a card two backends drive is one choice
  per backend, and those entries share a `card`.
- **The phone apps and the web/desktop UI behave the same where the platform allows** (#880). Sizes
  are written in binary units everywhere (one file no longer reads 16.1 GiB on the desktop and
  17.3 GB on a phone), and a token's time split adds to exactly 100 on every UI, both checked against
  one set of cases (`ui/src/lib/parity.json`). An answer keeps the reader where they scrolled, with
  Jump to latest, on all three (iOS always scrolled to the bottom). The phones get the conversation
  search, Thinking per message, the web's setup steps, the CPU temperature where iOS dropped it, and
  on the Wizard the recent runs. The command a
  person copies sits in one place on every UI, folded on Machine.
- **The code is split by concern, and what was written several times is written once** (#883).
  The largest files are now groups of files named for what they hold: the planner (one file per
  rule family, `planner.cpp` keeps the order they run in), the session (its load, bind, trial and
  open steps, and a turn as its own unit), the expert streamer, the router hook, the platform
  layer, the parameter table, `RunConfig` (one header per section under `bmoe/config/`), the
  server (one file per route group, its flags one table) and the CLI. Shared helpers replace their
  copies: byte units, elapsed time and medians in the core, one list of the settings that only
  act on a streamed run (the planner, `validate()` and the server each kept their own, and they
  had drifted), plain range checks read from the parameter table, one field table for the
  measured-knobs record, one subprocess runner and one curl download in the server. The web UI
  drops unused words and code, shares its helpers, a type scale and one spinner, and splits its
  largest screens into their parts. Plans, wire formats and the gates are unchanged.
- **The server says the image limits and the model a load would open** (#883): `GET /api/agent`
  carries `image_limits` (at most 8 images of 16 MiB each, now also enforced on the image size),
  `GET /api/info` carries `load_model`, and the UI reads them instead of keeping its own copies.
- **The planner reads how many threads share a core** (#883) from the system (Linux, macOS,
  Windows) instead of assuming two on a machine with one kind of core; where it cannot be read,
  the old guess stays.
- **The disk read rate in the metrics panel is in GB/s**, like everywhere else in the UI.
- **A device expert cache the host cannot write in place is filled from the file, staged.** On a
  device whose backend gives the host no address for its buffers (the Snapdragon NPU's, which lays the
  weights out as they arrive), the cache copied each miss out of the model's mapping, faulting it in one
  page at a time. The fill lanes now read each miss from the file into host staging, and llama.cpp
  uploads it through the backend's own write (`llama_moe_cache_fill_staged`, one fork commit on top of the
  0.56 bump: the pin moves to `bmoe/rc-0.56.0`;
  the read-ahead and a wide pass's experts stay in place only). The plan prices such a miss as the lanes'
  read and the device's measured upload in series, arms no read-ahead there, and keeps the copy's price
  for a cache without fill lanes; the log says `in place` or `staged`. Gate G25s holds a staged cache,
  and one warmed at load, to the resident answer. A staged read bypasses the system's file cache, so a
  miss it used to serve now reads flash: the load's own timing decides between the cache and the stream
  (#877).

### Fixed
- **A device picked for "Writing the answer" is used, or the setting says why not** (#880). Naming one
  only allowed it: the plan still left the model on the processor where it priced it faster, or where it
  could not weigh the device, and said nothing. With `--auto` a named device now gets the layers if it can
  hold them, the prompt included; otherwise the setting shows what kept it out and what runs instead
  (`GET /api/config` `unmet`). The same device picked for reading and writing is one placement, where
  the two used to exclude each other.
- **A draft file or a measurement that does not belong to a run no longer refuses its load** (#880). A
  draft model named for one model stopped every other from loading, and so did the plan's own
  measurement of a draft once another source was chosen: the first is replaced by the file that fits,
  or left out, and the second is given up.
- **An NVFP4 or FP8 model whose layers share experts loads with a device expert cache** (#888). With
  `device-cache-mb` set, Inkling 2 Mini with NVFP4 experts stopped at load on `ggml_needs_scale`. For a
  layer that runs another layer's experts, passes wider than the cache serves read a second tensor
  over the same bytes, and the weight's scale was not registered under it. That second tensor is gone:
  since this release's llama.cpp the scheduler itself gives each layer a copy of its own (#33256), with
  or without the cache. Models whose layers do not share experts never had one. The looped gate now
  also runs with NVFP4 experts, each expert with a scale of its own.
- **Back no longer puts the Android app away from the Wizard, Models or Settings** (#880). It returns
  to the conversation, and leaves the app only from there. One Back too many after typing a setting
  sent the app to the home screen, which looked like it had closed.
- **Accented text in a `--session` request reaches the model intact** (#883). The CLI read its
  session requests with a JSON reader of its own that cut every `\uXXXX` escape to one byte, so
  "café" or a dash sent by a script (Python escapes them by default) arrived garbled. It reads them
  with the JSON library the engine already uses; a line that is not a JSON object is skipped.
- **A drafter is priced on a card that measured only its host-buffer upload** (#883). The speed
  estimate behind speculation read the card's plain upload rate alone, where the two other copies
  of the same formula fell back to the host-buffer rate: such a card got no price for drafting.
  One step cost now backs all three.
- **A missing flag value no longer ends the process** (#883): the server and the CLI return an
  error instead. On iOS the server is a thread of the app, which the old exit closed with it.
- **A `decide` choice longer than eight tokens is scored** (#883), by its first token like every
  other choice, where a fixed eight-token buffer refused it.
- **`--auto` no longer sizes a device past what its backend says it can take** (#860). On a machine
  whose GPU reads the host's memory, the device expert cache was sized from the host's available
  memory alone; on a 16 GB unified-memory desktop with Qwen4-35B-A3B that gave an 8.8 GiB cache, and
  with the dense weights, the context and the compute buffer beside it the GPU held 70 MiB past its
  working set: every allocation was accepted, the first command buffer failed out of memory, and the
  CLI crashed on one drive and the server stopped answering. The plan now reads each device's own
  figure (`ggml_backend_dev_memory`, less the room the fitter leaves on every device) and gives the
  cache what is left of it beside what every layer holds there; where that is short of a token's
  experts the model streams, and the plan says why. A model held whole on such a device is checked
  against the same figure before a load is asked to try it. A backend that reports nothing is held to
  the host's figures, as before. Reported by @MichelePiperno.
- **A device that refuses the in-place cache fill is priced as the copy it does.** On a 12 GB phone
  with a Snapdragon NPU, `--auto` put a model larger than memory on the NPU with a device expert cache
  and priced it at about 22 tok/s; it decoded at 5.5-8.4. The plan priced each cache miss as a read
  from the file straight into the cache on several lanes, which the NPU's backend does not allow: the
  cache copies each miss out of the model's mapping, one page fault at a time. The hardware probe now
  asks each device's backend whether the host can write its buffers in place (`fills_in_place`), the
  storage probe times a copy out of the mapping whose pages were handed back (`mapped_copy_mibs`, at
  most 64 expert slices or one second), and where the device cannot be filled in place the plan
  prices a miss at that rate (the one-lane rate where the system could not time it, and it says so)
  and its words say the misses are copied (#876).

  Flash is now also priced at the rate a decode here read it. The windows that time the decode's cost
  also sum the bytes the read lanes delivered and the time they took (`decode_read_mibs`,
  `decode_io_lanes`), and fit what a major fault cost a step (`decode_fault_s`, where the platform
  counts faults: the copies above, which no lane makes). The next plan on the same lane count scales the
  storage curve down to the decode's rate, never up (`rate_scale`), and prices a copied miss at the
  decode's fault cost over the bytes a fault moves on that path, which the storage probe counts beside
  its copy, ahead of the probe's timing and the one-lane stand-in. A `read-rate` line says which. This
  supersedes the unmerged #790, which saw only the lanes' reads.
- **`--auto` no longer spends a load serving answers without a draft to time it** (#887). A load that
  timed a draft was followed by one that served every answer without it, only to measure that side:
  on a rented 32 GB card holding Qwen4-35B whole, the head decoded 341 and 279 tok/s and the next load
  204 on both prompts, 30-40% slower, though the first load's numbers already showed the head winning.
  Now the load that times a draft times the decode without one too, in windows of the same answer
  that skip the draft once the cache has settled, alternated with drafting windows like the thread
  count's; a skipped step is one token and the draft context still catches up, so nothing reopens. The
  decode without a draft is kept at the drafting side's rate times what those windows measured, its
  prompts without the draft's walk of them, and the plan after decides with no load of its own: a
  model with a head and a draft model settles after two loads instead of three, one with only a head
  after one instead of two.
  A record that has every draft timed but not the decode without one times the fastest draft again.
- **A prompt rate is weighed only against prompts of its own length** (#887). Every decision fixed at
  load weighs a request's prompt too, and a machine that had served a few requests still priced one at
  the default mix's long prompt (2857 tokens on that card) with prompt rates its loads had timed on
  44-token prompts. The head, 306 tok/s against 168 without, came out at 0.96x a request's time and was
  turned off on every load after. A side's prompt rate now counts only where it was measured within a
  doubling of the prompt a request brings, as it already had to be of the other side's; otherwise the
  decode decides. The device tier, the shared-memory cache and the draft follow the same rule.

### Documentation
- **A showcase page, on GitHub Pages** (<https://helldez.github.io/BigMoeOnEdge/>): one static
  page in the bench's look, built from the same palettes, faces and drawings as the apps
  ([site/README.md](site/README.md)). Its figure is the plan: pick a machine, a model and where the
  prompt and the tokens run, and it draws the parts and gives the speed: a measured run as a range
  from it to 1.5 times it, for the releases since, or the planner's estimate (`bmoe-planlab
  simulate`, with its likely range). Sliders for memory, graphics card, expert cache and drive turn
  it into a rough guide fitted on the measured runs, and a chart beside it places every catalog
  model at those values. Below it: any machine, model and quantization; how it works in four steps;
  what it has been used for, release by release; and the five platforms from the README. The new
  `site` workflow builds and deploys it on every push to `main` that touches `site/` or the UI
  files it copies.

## [0.55.1] - 2026-12-10

### Changed

- **Every setting that names a device is a list of this machine's devices.** Device backends,
  Draft device and Check the device's answers were text boxes that wanted a backend's own name
  (`MTL0`, `CUDA0`); they now list the devices the server found, by the names their backends
  declare, with Automatic first like Writing the answer and Reading your message: Device backends
  ticks any of them, the other two pick one or none. On the web UI, the desktop app, Android and
  iOS, since the lists come from `GET /api/params`. `bmoe-cli` takes the same names as before.

### Fixed

- **Machine draws its parts again.** In 0.55.0 the storage, memory and processor plates on Machine
  were empty boxes: the drawing, now shared with the walk, collapsed to nothing inside a plate. It
  fills the plate again, on the web UI and the desktop app.
- **Machine no longer scrolls into a blank page.** In 0.55.0 the walk's hidden "about ..." labels
  for screen readers sat at their place in the flow with nothing to hold them, so the whole window
  grew past the app and scrolled into an empty grey page below it. They are pinned to a corner now.
- **Machine's lines join the parts they link.** On Android and iOS each line started below a
  part's words rather than at its picture, so it hung between the plates with a gap at both ends; the
  line now leaves from the foot of the picture and meets the next one square. On a narrow window the
  web UI and the desktop app ran the line to the speed straight across a device the run does not
  use; it now goes round that device, down the mat's margin.

## [0.55.0] - 2026-12-10

### Changed

- **Machine walks through the settings of this machine, part by part** (web, Android, iOS). The Choices tab on
  Machine is now a walk with one step per part the plan decides: where it runs and its threads,
  expert streaming, prefill, the expert cache, memory, prefetch, speculative decoding and
  diagnostics. Each step shows the picture of its part, what the plan chose (Change prices a value
  before it is kept, as before), then the step's other settings, the deeper ones folded, with Back
  and Next. Settings → Engine keeps what the answer is (length, thinking, context, sampling,
  quality trades) and a card that opens Machine. A link to a machine setting lands on its step. The
  parameter table says where each group goes with two new fields in `/api/params`, `group_place`
  (`answer` or `machine`) and `group_part` (`compute`, `memory`, `storage`), so no front-end names a
  group. The compute threads moved from Generation to Where it runs.
- **Every setting is explained in one short line** (#866). The help of each engine setting, which
  `bmoe-cli --help`, `--describe-params` and every settings screen show, now says in at most 25
  words what the setting does, its unit and what 0, -1 or empty mean. The note under a form row is
  at most two sentences on when to change it. The help of all 109 settings went from 3,504 words
  (median 29, longest 91) to 1,935 (median 19, longest 25). The measurement rows share one line,
  "Set by the plan. Output unchanged.", instead of repeating it in their own words. How each setting
  works stays in `docs/settings.md`, which gains the context checkpoints, image tokens and the
  cache brake. A unit test holds every help to one line of 25 words and every note to two sentences.

### Fixed

- **A reasoning effort the template does not know is refused in words.** A level outside the ones
  llama.cpp's template analyzer tries (`"bogus"`, say) went to the template, which raised, and the
  answer was the template engine's trace (a `400`, or in a stream an `error` event after an empty
  answer). It is now the same refusal as for a level the template is known to raise on, naming the
  levels it takes ("it takes low, high, xhigh"), read from the template as before: no level is listed
  in the engine, and a level the template renders is never refused.
- **A card that holds layers says it computes the tokens.** On Machine, a card with layers read
  "Layers and prompt" and the host alone "Tokens", as if the card sat idle while an answer was
  written; its layers, and the experts in its cache, are computed there on every token. Its badge is
  now "Layers, prompt and tokens" (or "Layers and tokens"), as the tokens lane already said, on every UI.
- **Machine says what a plan that fits does, in plain words.** A model that fits in memory read
  "Streaming declined: what is left on the host fits in this machine's residency budget; ..." as the
  page's title; it now reads "The whole model fits in memory: nothing streams.", and the planner's
  reason stays in `decline_reason` and the decisions.
- **The list of what Apply changed reads as settings.** On the phone a long value squeezed its label
  to a letter per line; the value now wraps in its own half (Android) or beside a label that keeps its
  width (iOS). A switch reads on or off instead of true or false, and a setting that had no value says
  "not set" instead of a blank, on every UI.
- **Models no longer shows "Get your first model" with a model loaded.** A server started with `-m`
  on a file outside the model folders listed no model of its own and offered the first-model steps
  above the loaded one; the web UI, Android and iOS now skip them while a model is loaded.

## [0.54.0] - 2026-12-09

### Added

- **One button connects a coding agent, and one gives its settings back** (#849). Under **Server
  & apps**, **Connect** points Claude Code, Codex CLI, OpenCode, Pi, Oh My Pi, Cline, Hermes Agent or
  OpenClaw at this engine, and **Disconnect** puts its settings back as they were. Connect changes
  only the keys it owns in each settings file, in place: comments, order and every other setting stay
  as written (JSON with comments and JSON5, TOML, YAML). What each key held is kept in
  `<data>/connections.json`; a setting changed by hand since is left as it is. Connect then Disconnect
  gives every file back byte for byte, checked for every agent in the catalog. Each agent is told the
  loaded model, its context, the most an answer asks for, and whether it reads images and reasons;
  when another model loads, connected agents follow it. The server's key is never written: an agent
  reads it from `BMOE_API_KEY`, or the page says to add it by hand. An agent signed in to its own
  account keeps that sign-in. A settings file that is a link (a dotfiles checkout) is written through
  the link, which stays a link, and a file rewritten keeps its permissions, so one only its owner reads
  stays so. The agents are data (`catalog/clients.json`), so a new one is an entry.
- **The Server & apps page is clear about where the settings go.** On the computer that runs the engine,
  it says which model connected agents use and whether other devices can reach the engine. Agents
  found on the computer come first, each with its state and one action; the ones not installed are
  a short list with where to get them. Opened from another device, it says Connect changes settings
  only on the engine's computer. It then shows each agent's settings to copy, already with the
  address that device reaches the engine at (`GET /api/connect` now answers anywhere; Connect and
  Disconnect stay local only).
- **`bmoe-server connect`**: list, connect (`connect <agent>`) and disconnect (`connect <agent> --off`)
  from a terminal, through the running server. A server with no screen is set up over SSH the same way.
- **Stop on a measurement or a load, on every UI (#696).** While the engine measures (an auto
  load's planning, or Measure on Machine, with a model loaded or not) or loads, the status line of
  the web UI, the desktop app and the Android and iOS apps has Stop, which sends `POST /api/cancel`
  (#752). The button reads "Stopping…" until the engine settles; then the line says what was
  stopped, like a failed load but not as an error, and the plan shown stays the one held before.
  The first run's start step says the same and offers Load it again instead of starting by itself.
  `POST /api/session/load` answers a stopped load with `code: "stopped"`, so no UI shows it as a
  failure, and a measurement alone is said as such instead of "measuring, then loading".
- **`design/`, the look written once** (`docs/design.md`). `palettes.json` holds every palette's
  tokens, `logo.json` the mark, `fonts.json` and `design/fonts/` the faces and their licences.
  `scripts/design.py` writes each UI's files from them: the web UI's `palettes.css`, `fonts.css`,
  `lib/palettes.ts` and `lib/logo.ts`, the Android app's `Palettes.kt`, `Fonts.kt`, `Wordmark.kt`
  and drawables, the iOS app's `Palettes.swift`, `Fonts.swift`, `LogoMark.swift` and font list, and
  `docs/assets/logo/`; `design/mascot/` holds the mascot's faces, copied to each UI. No UI writes a colour, a family or the mark by hand; a palette added to the
  JSON is offered everywhere. CI runs `scripts/design.py --check`.
- **Machine: the plan, shown as the machine it runs on, every decision yours to change** (web UI
  and desktop app; [screens.md](docs/screens.md#machine-the-plan)). The Plan screen becomes
  **Machine**, read top to bottom as a chain: the free memory, the model (its size, its parameters
  and those each word uses), the plan's verdict and the speed, then two bars on one ruler, the
  machine's memory as the plan fills it and the model's file split into what stays in memory and
  what is read from storage. Under it, the machine as plates: the storage with its measured rate,
  the memory with what the plan holds there, and every device with a drawing of its kind, what it
  does and why. Then the
  plan's decisions as numbered steps, a wizard: Change opens the setting's own control and the
  planner prices each value as it is set, before anything is kept: speed against the automatic
  plan, memory against what is free, a warning for a setting that changes the answers, and the
  settings it moves around it. Keep this makes it yours, Back to automatic gives it back. Then the
  recent runs, expected against measured.
- **A model advisor on Models and on the first run.** Each catalog model checked against this
  machine before any download: whether it fits (the server's verdict), its size in words, and, once
  the machine has been measured, the words a second the plan prices it at here. Ordered for a
  balance of the two, for the best answers or for speed, with a chart of speed against size.
- **`POST /api/plan/try`, `GET /api/runs`, and a plan that says what it stands on**
  ([server-api.md](docs/server-api.md#post-apiplantry)). A change is priced by the planner's own
  rules on the facts already measured, with its effects in words. `GET /api/plan` adds `host` (the
  machine's memory and storage), `model_facts` (the model's size and parameter counts), each
  device's `kind`, `backend` and `picture`, and `weights` on the memory rows that hold the model;
  `POST /api/models/inspect` and `/api/hf/inspect` add the model's parameters (`size_text`) and,
  once the machine is measured, `estimate`. Device pictures are data, `catalog/devices.json`: a
  new card's picture is a row and a file.
- **The machine's parts drawn in one line.** A storage drive, a memory module, a card, a processor,
  a chip that shares its memory and an NPU, each a drawing with one 2 px line and no maker's mark,
  shown in the scheme's ink (`ui/public/devices/`, chosen by `catalog/devices.json`). A row may
  still name a photograph, shown with its credit: `scripts/device-photo.py` fetches one from
  Wikimedia Commons, refuses any licence but CC0, public domain, CC BY and CC BY-SA, strips its
  metadata, scales it and writes its credit ([server-api.md](docs/server-api.md#get-apiplan)).
- **Machine on the phone, drawn as on the desktop** (Android and iOS apps;
  [screens.md](docs/screens.md#on-a-phone-the-android-and-ios-apps)). The machine lies on the same
  cutting mat, top to bottom: the storage with its read rate, the memory with what the plan holds
  and its bar (its rows open on a tap), the devices the run uses, each on its picture's plate in its
  role's colour, joined by connectors in the colour of the part they leave, and the speed at the
  foot in the dot-matrix face. The devices the run leaves out fold under the mat with their badges.
  The drawings are the web UI's, generated as each app's own vectors by `scripts/design.py`
  (Android VectorDrawables, iOS SwiftUI paths); the apps hand the server `catalog/devices.json`
  beside the catalog, so a plan names the pictures there too.
- **The welcome is the machine, and an answer carries no figure under it** (web UI). An empty
  conversation opens on a strip of the machine's parts, wired as on the Machine screen, with the
  last answer's speed; the model is named without its file's quant and shard tags. While an answer
  is written its end ticks in the compute yellow; its figures (speed, the time split by role, the
  prompt's reading) sit behind a closed "How it ran". The Models table measures every model's size
  on one ruler and keeps each row's action in view.
- **A list offers no model squeezed below 2 bits a weight, and no dense model past memory.** The bits
  are the routed experts' for a MoE (the profile now carries their parameters, `expert_params`), so a
  quantization that keeps the shared layers wide and the experts at 1.5 bits is judged by the
  experts; the floor holds where the same model is offered at 2 bits or more, so a model made at 1
  bit stays. A dense model is offered only where its whole file fits in what the process may hold
  (`verdict.offered`, `offered_why`; [server-api.md](docs/server-api.md#post-apimodelsinspect)). The
  web, Android and iOS lists leave such a model out, not behind "Show more".
- **Models found with nobody editing a list: `GET /api/discover`**
  ([server-api.md](docs/server-api.md#get-apidiscover)). `catalog/sources.json` names the
  publishers trusted for gguf (ggml-org, unsloth, bartowski, lmstudio-community), that only a model
  released by the account that made it is offered (`originals_only`: read from the base_model tags,
  the quantized repository's and its base model's own, so a fine-tune, an uncensored re-release or
  someone else's re-upload is never offered, and a new maker needs no list), how recent (`max_age_days`,
  182, half a year: a model whose original was released longer ago is left out, read from its page's creation
  date) and how much of the site to ask, as data: repositories
  per publisher and their order, the list's length, the tasks kept; it names no quantization and no
  size. One model quantized by several publishers is offered once. The server asks Hugging Face what they hold now, keeps
  each repository as one family (every complete model in it named as the repository is, its
  quantization aside, so a draft head or another model kept beside them is not a variant and a
  repository none of whose files bear its name offers none; files pinned to the commit it was
  listed at), and keeps the answer in memory and in the data folder
  (`discovered-models.json`): a request is answered at once from what is kept, a list older than
  six hours is refreshed in the background (a `discover` event says when), and offline the last
  answer stays. Which variant a machine is offered is decided on that machine by
  `POST /api/models/inspect` with the family's id: one header read, each variant priced on it scaled
  to its size, then the largest that answers at a reader's pace here (8 words a second, one server
  constant for every machine, phones included), else the fastest that runs, else, before any
  measurement, the largest that runs; the pick is confirmed on its own header and steps down when
  that check moves it out. Every check now carries `verdict.runs_here` and `verdict.good_here`, and
  the UI orders by them with no pace of its own. The picked variant is added with `POST /api/hf/add`. `--sources PATH` names another file. The web UI's Models table
  lists the models found after the catalog's, each as its picked variant with its fit and speed,
  leaves out a model another one beats on speed, parameters and bits each at once, and Get adds the
  picked variant and downloads it; the Android and iOS apps ship the sources file beside the catalog.

- **This computer is a server, said where apps are connected: `GET /api/serving`.** The sidebar's
  Connect apps is now **Server & apps**, and the screen opens on what the engine serves: the base
  URL to copy, the protocols it speaks (OpenAI-compatible, Anthropic Messages, llama-server), the
  model a request gets and whether a key is asked, then, in the desktop app, Serve on the network
  itself. The protocols are the server's to say ([server-api.md](docs/server-api.md#serving)), never
  a list in a UI. The phones' Serve on the network card says what it is for while folded.
- **A model in a folder you added can be deleted.** Delete reached only the models folder, so a
  library kept in a folder of its own (another app's, an earlier download) showed no Delete at all.
  `DELETE /api/models/local/<name>?dir=<folder>` now deletes from a folder the person added on
  Models; a folder the server was launched with (`--scan-dir`) stays the operator's and is not
  offered ([server-api.md](docs/server-api.md#models)).
- **Your models first, and the ones you use at the top of them.** Models opens on the person's own
  models, then the search and the advisor. A list longer than five folds to the models loaded
  lately (the server keeps the last six it loaded, `recent` on `GET /api/models`), with the loaded
  model and any download still arriving never folded away; Show all opens the rest.
- **Add a folder of models, said where it is asked.** The button opened a panel at the foot of the
  page, under a long list, with no word on what it does: it read as broken. It is now a dialog in
  place that says what a folder does (listed and loaded where it is, nothing copied or written),
  takes the folder (the system's picker in the desktop app, a path in a browser) and says how many
  models it found there.
- **The models list is checked from the start.** Each model's check (fit, verdict, the speed once the
  machine is measured) starts in the background when the app opens, not when Models is first opened,
  so a long list is priced by the time someone looks at it.
- **Why this plan, in view.** On the web UI the chain from free memory to the model to the plan and
  its speed sits under the machine, no longer behind a third tab. The Android and iOS Machine
  screens show the same chain, each line the server's own words (`host.holdable`, `host.text`,
  `model_facts.size_text`).
- **A choice changed where it is read, on the phone.** On the Android and iOS Machine screens a
  choice opened on a tap holds the same control Settings draws for it, from the parameter table, so
  one value is changed without a trip to Settings; a choice the table has no row for still opens
  Settings.

- **Reasoning effort and a reasoning budget, for any model.** Thinking was a switch; two settings now
  say how much. `--reasoning-effort` (the `reasoning-effort` parameter, in every settings form) is
  passed to the chat template as `reasoning_effort`, as llama.cpp's own flag passes it: a template
  that reads it uses it (Qwen 4's and gpt-oss's do), others ignore it. The engine
  keeps no list of levels; `none` and `off` turn thinking off as before, any other value turns it on,
  and a level the template is known to raise on is refused with the levels it takes, read from the
  template. `--reasoning-budget` bounds the reasoning in tokens on any model whose template declares a
  reasoning span (`-1` no limit, the default; `0` none): past it the span is closed with the
  template's own close and the model answers, through llama.cpp's reasoning-budget sampler. Both are
  per request, with no reload: `/v1/chat/completions` forwards `reasoning_effort` (and
  `chat_template_kwargs.reasoning_effort`) to the template and reads llama-server's
  `reasoning_budget_tokens` (or `thinking_budget_tokens`), `/v1/responses` forwards
  `reasoning.effort`, `/v1/messages` reads `thinking.budget_tokens`, the line protocol takes
  `reasoning_effort` and `reasoning_budget`, and the agent passes the person's settings on every
  round ([settings.md](docs/settings.md#reasoning), [server-api.md](docs/server-api.md)). Under a
  sampling chain with speculative decoding, each draw goes through the budget once, as without it.

### Changed

- **Codex CLI is set up without profiles.** Its current config no longer reads a top-level
  `profile`, so Connect sets `model`, `model_provider` and the provider table instead. The marked block
  that earlier versions wrote is taken out on the first Connect.
- **A new look on every UI: the bench, an instrument for the machine.** The web UI, the desktop
  app and the Android and iOS apps take one look: aluminium-grey paper and black ink (near-black by
  night) inside a black bezel, ink for every action and the selection, and colour only where it
  means something. The machine's three parts keep one colour on every screen: storage blue, memory
  cyan, compute yellow; the light yellow is drawn with an ink edge, never bare on paper. One face,
  Onest (OFL), sets every word and figure; JetBrains Mono is kept for code, paths and keys; Doto
  (OFL), a dot-matrix face, sets the one measured speed a view shows large, its point drawn as one
  cell of the matrix. On the web UI every corner is a key's 4 px, Send is a square ink key
  (outlined when there is nothing to send), a region has one filled key, the machine's parts lie on
  a cutting mat (a hairline grid with ruler ticks; behind a conversation only its fine lines show),
  a sidebar meter is a row of cells and a chart point a square key. No label is set in tracked capitals and
  no line is joined with middle dots. Settings, Appearance offers **Mist** (light), **Ink** (dark)
  or **System**, the default; a choice stored as "light" or "dark" becomes Mist or Ink. Every pair
  of words and ground meets WCAG AA, checked by the web UI's contrast test.
- **The mark, redrawn.** The chip as a key: one filled square with two uneven eyes cut out of it,
  the left one larger, and four square pins. The top left pin is storage's blue and the bottom
  right one compute's yellow, the flow the engine is; the rest is the ground's ink. Its colours
  are read from the palettes, so the mark writes none of its own. The wordmark is "bigmoe" in
  Onest ExtraBold. The app icon is the mark on flat ink, its body white (Android 13's themed
  icons get a one-colour layer); the tab icon, the desktop apps' icons and the README's logo are
  redrawn from it.
- **Moe, the engine's state.** The mark is also the mascot: its eyes say whether the engine is
  ready, working (glancing aside, breathing), in trouble or asleep, drawn from the mark's own data
  on every UI. It stands beside the words that say the state: the engine card at the foot of the
  sidebar, the phone's top bar, the welcome of an empty conversation and the first run. It
  replaces the hand-drawn sticker.
- **The sidebar leads to the machine.** The screens are one column under New conversation, the
  machine first, then models, skills, tasks, connected apps and settings; the conversations follow,
  and the engine card closes the column. An empty conversation reads from the left: who answers,
  the question, and things to try as rows.
- **Device choices are named with a comma.** A device row of the parameter table reads
  "NVIDIA GeForce RTX 3060 (1), CUDA" (`GET /api/params`), as every other list in the UIs does.
- **The settings to copy by hand for an agent are the ones Connect writes.** Each agent's snippet
  was a second, hand-written copy of its settings in the catalog, and some had drifted (Claude
  Code's named one model where Connect sets four; Pi's lacked fields Connect writes). The server now
  makes the snippet from the same catalog keys, file by file, with the command that starts it; only
  apps without files keep a written snippet. The environment variable of the key is named once
  (`{{key_env}}`), and a login file may name its `format`.
- **One source for what is repeated in the server.** The protocol paths a client is told
  (`api_paths.h`) are the ones the routes register; one atomic file writer serves every file the
  server keeps; the address a network client is given comes from one helper; Connect's states and
  the event stream's keep-alive are named constants; the JSON, TOML and YAML editors of Connect are
  one file each behind `config_edit.h`.
- **One dictionary per app for the Machine and Settings words** (Android `Words.kt`, iOS
  `ScreenWords.swift`), and on the web UI one copy-feedback delay, one source for the server's
  model, key and address on Connect, and no server flag named on it.

- **Speculative decoding runs under a sampling chain** (#618). `--mtp`, `--ngram` and `--drafter` no
  longer need `--temp 0` and no penalty, and a request that samples keeps its draft, where since 0.51.0
  it turned speculation off for its conversation until the next new chat. A draft is checked against a
  draw from the same chain rather than against the argmax. The draw that rejects a draft is the next
  token and is not drawn again, so every emitted token costs exactly one draw, in the order the
  unspeculated run makes them, and the chain's RNG, penalties and the grammar move as they do without
  speculation. Only a turn that ends while it holds draws not yet emitted (a stop string inside an
  accepted group, a cancel) leaves the chain a few draws ahead: the reply is the same, and with a fixed
  `--seed` a later turn on the session's chain can differ. It is llama.cpp's
  `common_sampler_sample_and_accept_n`, over the public sampler API
  ([mtp.md](docs/mtp.md#under-a-sampling-chain)). Greedy decoding is unchanged, and so is `--auto`: it
  arms a draft only for a session that decodes greedily. New gates: G13d (sampled, the n-gram source
  forced to abstain, equals the sampled run without speculation), G13e (drafting under a chain cut to
  one candidate equals greedy drafting) and G13f (sampled drafting still drafts and generates), and a
  session test: a request's own sampling under `--ngram` draws what it draws without it. By @pt7777
  (#810).

### Fixed

- **A finished answer no longer reads as still writing for 15 seconds** in the desktop app on macOS,
  Safari and on iOS. WebKit's fetch stream can hold the last chunk of a burst until more bytes come,
  so the answer's end (done, the state, the conversation idle) waited for the next ping: the caret
  kept blinking, Stop stayed and the model card said it was writing. The event stream now follows a
  burst, once 50 ms pass with nothing after it, with an empty comment, and the end arrives at once.
- **The busy mark breathes slower and shallower** (2.4 s to 75% instead of 1.6 s to 55%), on its own
  layer: the deep, quick fade read as flicker in the model card while a model loaded.

- **Connect no longer makes this engine every session's model.** It wrote the agent's default
  settings: Claude Code's `~/.claude/settings.json`, Codex's top-level model, the default model of
  OpenCode, Pi, Oh My Pi, Cline, Hermes and OpenClaw. So every session of the agent, the person's
  cloud sessions too, went to this engine, and stopped answering when it stopped or the request did
  not fit its context. Connect now adds this server beside what the agent uses and starts it on a
  command of its own: `claude --settings ~/.claude/bmoe.json`, `codex -p bmoe`, `opencode --model
  bmoe/local`, `pi --model bmoe/local`, `omp --model bmoe/local`, `cline -P bmoe -m local`,
  `hermes chat --provider custom ...`, `openclaw --profile bmoe tui --local`, shown on the card while
  connected ([agent.md](docs/agent.md#connecting-other-apps)).
- **A task that could not do everything says so on Tasks.** A scheduled run whose steps were refused
  for want of an approval ended `done`, and the model's answer could claim the work anyway ("I've
  created note.txt"), so the list read as a success. It now ends `needs_approval` with how many
  steps were left undone (`last_run.denied`, [agent.md](docs/agent.md)), and Tasks says so in the
  warning colour, with Full access in Edit as the way to let it do more; each outcome reads in
  words, not as the server's code.
- **Apply plan loads the model.** It saved the plan's values and loaded nothing unless the same model
  was open and needed a reload, so on a machine with nothing loaded it seemed to do nothing. On the
  web UI, the desktop app and the Android and iOS apps it now loads the plan's model on them, or
  reloads it when a value it takes at load moved. Whether a load is needed is decided once, by the
  server (`POST /api/plan/apply` with `{"load": true}`), instead of by each UI; a second tap on the
  Android app while it applies is ignored, as on the others.
- **`bmoe-server connect` finds a server that moved off its port.** It takes `--port-file FILE`, as
  the desktop and the apps do, and its default address is the server's own default, not a copy.
- **One list of models to get: For this computer.** Models showed the catalog's models twice, as a
  Suggested list under the person's own and again as rows of For this computer; the Suggested list
  and the first visit's suggestion buttons are gone. Size against speed says the picked model's
  verdict under its chart, with the figures behind it folded under How this was worked out.
- **An agent going round a loop is stopped in a few rounds, not thirty.** A small model alternated a
  search that worked with a read that failed, so the repeated-failure rule (three in a row) never
  fired and the run spent all 30 rounds. The same call, name and arguments alike, asked a fifth
  time in one message now stops the run with a notice, whatever it answered
  ([agent.md](docs/agent.md)).
- **The first run's pictures of this computer's parts load.** Their address was relative, and set in
  a stylesheet it was read against the stylesheet's folder: every picture answered 404 and the
  plates stood empty.
- **The sidebar no longer lights up white under the pointer in the light scheme.** The sidebar is
  night in both schemes, but its rows (the engine card, a conversation, a screen) took the page's
  hover colour, a day colour in Mist: the row went near-white under its white words. The sidebar's
  hover is now its own raised tone, and the engine card answers a press.
- **Cancel and unload reach model loading and planning, not only generation (#746).** A load
  borrows a stop flag through llama.cpp's public progress callback, including native placement
  fallbacks and a separate MTP head. Opening also checks between its stages. Planning checks
  between measurement stages; an in-flight probe or driver call must finish before that boundary.
  A stopped load drops even a session that finished opening and leaves `state: empty`, without
  a model error to clear. A cancelled auto-plan is not applied and cannot start a delayed load.
  Each admitted measurement/load keeps its own stop state through the handoff, so a cancellation
  after `loading` is announced cannot be reset, and the next measurement or load starts clean.
  A cancelled fallback cannot commit its settings or device-failure record. Cancellation and
  result acceptance are ordered: results already accepted before cancel are not rolled back.
  By @comeback01 (#752).
- **Measured on the real server, not the mock: what the redesign had left broken.** The drawings of
  the machine's parts loaded from `assets/devices/` and were not found, so every plate was empty:
  a drawing is now addressed from the page. Apply plan saved the plan and left the open model as it
  was; a value the model only takes at load now reloads it, and a setting the plan clears reads
  "not set" instead of a blank. A model with no routed experts had no speed ("Measure first" on a
  measured machine), so it was never good here: it is now priced from the host's measured dense
  rate. For this computer shows the models good here, with the rest behind one button, one row per
  model however many entries offer it, the smaller first before any measurement, and checks four at
  a time; a list checked before the first load is checked again once the load has measured the
  machine (it showed every row as slow). The Machine screen no longer offers Measure, Measure again
  or Apply with no model chosen (measuring needs one): it sends to Models. Another screen opens at
  its top, the size-against-speed chart stands beside the table on a laptop's window, and no empty
  grey chart is drawn while the checks run. Each row names its quantization and the bits a weight it
  comes to beside its size. Speeds read in tokens a second everywhere (tok/s), the unit the engine
  measures and the plan prices, never "words". The search of any model on Hugging Face is first on
  the Models screen.
- **The list's speeds are this computer's, set right by its own answers.** The rules priced a
  streamed model on a 16 GB Mac at more than twice what it answered at (35.9 against 15.0 tok/s):
  each run now records what the list priced its model at, and every estimate is multiplied by the
  median of measured over priced on this machine's runs (`estimate.calibration`, the same regime's
  where there are any), so the variant a family offers and what is good here follow what the machine
  does. Each priced check is kept in the data folder, so after a restart the list still has its
  speeds before anything is measured again (`estimate.kept`), and what was read from each model's
  header is kept there too (the probes' facts, about 2 KB a model, not the header's megabytes), so
  checking the list again after a restart reads nothing from the network (18 s for six models on a
  Mac, then under 0.1 s). A load or an answer that reprices the list asks every model again but keeps
  showing its last answer meanwhile, instead of turning the whole list back to "checking"; and the
  Android bar draws the mark in the bar's own ink, so the light theme no longer shows it black on black
  ([server-api.md](docs/server-api.md#post-apimodelsinspect)).
- **The Android and iOS apps choose a model the same way: "For this phone".** The Models screen
  opens on the Hugging Face search, then the list the web shows, with only what a phone needs:
  the balanced order, the rows another beats or repeats hidden, the ones good here first and the
  rest behind one button, each row with its quantization, bits a weight, size, fit, speed in tok/s
  and one action (Get on a discovered model adds the variant picked for this phone), and a tap for
  the server's sentence and how the speed was set. The rules are one port each of the web's, with
  its tests; the separate Suggested list is gone, its entries are rows of this one.
- **A cache size or streaming set by hand is now what the plan prices.** A pinned `--cache-mb` kept
  its value but the plan priced the cache it would have chosen; it now prices the budget the run
  gets. `--moe-stream` pinned off is now honoured by the plan, which prices the mapped file and says
  why it declined streaming ([hardware-planning.md](docs/hardware-planning.md#the-plan-is-a-value)).

- **A repository that keeps one shard of its models once, under another name, downloads them whole.**
  `ISTA-DASLab/Qwen4-35B-A3B-GSQ-RCO-GGUF` ships every build as `<build>-00001-of-00002.gguf` and its
  second file, the n-gram table every build shares, once as `ngram/...-BF16.gguf` and `ngram/...-Q8_0.gguf`,
  for the reader to link under the shard's name. The listing grouped shards by name only, so every build
  was "incomplete" and could not be downloaded, and inspecting one said "runs here without streaming".
  When a set is missing a shard, the server now reads the header of the repository's lone gguf files
  (one small request each): gguf-split writes `split.no` and `split.count` into every file of a set, and
  a file that declares itself the missing one completes it. Each way of completing a set is listed as a
  model of its own ("IQ3_XXS + Q8_0"), and the stand-in is downloaded under the shard's name, so the load
  and the models folder see an ordinary split set. No name, architecture or repository is known to the
  rule, and every UI gets it from `POST /api/hf/models` ([server-api.md](docs/server-api.md#post-apihfmodels)) (#854).
- **"Back to the results" no longer covers a long repository id on a phone.** The id has a line of its
  own and the button goes under it, on the desktop, Android and iOS alike (#854).

### Removed

- Hanken Grotesk, the pixel-chip logo, the Letterhead palette and the gold hairline under the
  welcome's mark (`docs/design.md` describes what replaced them).

### Documentation

- **The README, shorter and in the new look.** The recordings of the old apps give way to the plan
  the engine draws on four machines: This machine as it is on a 16 GB laptop, and design previews with
  example figures for a 12 GB phone and two desktops (`docs/assets/screens/phone-*.png`,
  `desktop-gpu-*.png`, `two-gpus-*.png`) until the new recordings. The planner's diagram and the
  arcade picture are gone, and the same-machine figures live in comparison.md alone. The speed table is one
  table by machine with the newest figure for each, no release named: the Qwen4-35B-A3B and Inkling 2
  Mini runs on rented cards from a GTX 1650 to an RTX 5090
  ([bench-data](docs/bench-data/2026-12-06-rented-qwen4/README.md)), the 16 GB laptop's 14 tok/s on
  Qwen3.8-Flash-Next and the GB10 box. How it compares is checked again on 2026-12-09: llama.cpp reads
  experts beyond RAM from disk behind its GPU expert cache (b13024), Strata lists Qwen4 and Ling and
  has a CPU + SSD mode, and [comparison.md](docs/comparison.md) gains the Qwen4 runs against Strata
  on five cards. Install, use and build are condensed; the hand-written agent settings give way to
  Connect. Every translation follows.

- **What a start that binds its port and never answers can indicate.** [backends.md](docs/backends.md)
  gains a troubleshooting section: a compute backend module whose load never returns — the port is
  bound first, so every request waits and the log stays silent, and the first place to look is a
  driver's initialization. The known case is the AMD driver's `VK_LAYER_AMD_switchable_graphics`
  implicit layer on a machine with an AMD integrated GPU beside an NVIDIA card, whose manifest
  documents the `DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1` switch: set for the user, every new
  start carries it, and the NVIDIA card works through Vulkan as before (#862). By @gjjkbssg (#865).

## [0.53.0] - 2026-12-06

### Changed

- **Settings say where the model runs, with the machine's own devices.** A new first card, **Where it
  runs**, holds two rows: **Reading your message** (the prefill device, until now an experimental text
  field that took a backend's name) and **Writing the answer** (until now "Compute devices",
  `auto | all | CPU only`, which left the NPU on: choosing CPU only there did not turn the prompt's
  device off). Each lists this machine's devices as the server's backends declare them, Processor
  first, and **Automatic** above them, which is no value: choosing it removes yours and the plan
  decides, and it says what it comes to now ("Automatic (now: ...)"). With two or more cards the answer's
  row ticks any of them; a card two backends drive (CUDA and Vulkan on one board) is listed once, by
  the first registered, and two cards of one model are numbered, "(1)", "(2)". Every device is named as it
  declares itself: the processor by its own brand string ("Processor only: Apple M5"), each card with
  its backend ("NVIDIA GeForce RTX 3060 (1) · CUDA"); a card two backends drive is one entry with a
  picker for its backend, and a backend that declares no physical id (#421) stays an entry of its own.
  Where the plan found a device unusable or giving wrong results, its words go beside that choice.
  The prompt's "no device" reads "Same as writing the answer" (cards that hold layers read the prompt),
  and Automatic says who reads it now, from the plan's lanes (`now_text`). Same on the desktop, Android
  and iOS, built from `GET /api/params` (`automatic`, `automatic_label`, choices from the devices:
  [server-api.md](docs/server-api.md#get-apiparams)). `--devices` also takes device names, which run
  on those devices only, as `--device-list` does, and `--prefill-device cpu` is no prefill device and
  keeps `--auto` from arming one ([settings.md](docs/settings.md#where-it-runs)).

## [0.52.3] - 2026-12-06

### Changed

- **A device is kept when it picks the CPU's next token in 80% of the compared positions, down from 90%.**
  One bar for every device, for the prefill device's confirmation and the answer check alike. A phone NPU
  on llama.cpp's Hexagon 2.0 agrees on 87-94%, so a 90% bar kept or refused it at random from load to
  load. On the test phone its prefill gave the same answers as the CPU's on long prompts, 3.4-4x faster.
  A broken device stays far below the new bar (0 of 31 with the fusion bug above). A device that decodes
  is still chosen only where it is faster.

### Fixed

- **A model with a multi-token-prediction head loads on two or more cards again.** llama.cpp counts the
  head's block as a slot between the model's blocks and its output, whether it loads the head or not,
  and its capacity fitter puts that slot on the output's card. Wherever `--auto` redraws the layers over
  several cards (the device tier of the expert cache, bringing split layers home), the new split was
  walked over the blocks and the output alone, so it placed one slot fewer than the layer count it was
  loaded with and the load was refused ("Layers per device places 41 layers but Layers on a device is
  42"). Seen with Qwen4-35B-A3B on two 12 GB cards on 0.52.0 and 0.52.2. The plan now counts the head's
  slots, from the file, as llama.cpp does, and "every slot" on a model with a head includes them
  ([hardware-planning.md](docs/hardware-planning.md)).
- **The first message to a model drafting with its MTP head or a draft model no longer fails and
  unloads it.** Since 0.51.0, `--auto` records the routing of a model it holds whole and has no routing
  record for yet, which opens the session with a capture warm-up; with a draft armed that warm-up also
  decodes position 0 in the draft context, and only the target's KV was discarded after it. The first
  turn of a conversation then started its prefill at a position the draft context already held:
  llama.cpp refused it, the request ended with "MTP draft context failed to process the prefill batch",
  and the server closed the session. Seen on a 24 GB card with Qwen4-35B-A3B and Qwen3.6-35B-A3B on
  0.51.2, 0.52.0 and 0.52.2, and not on 0.50.1. The warm-up now drops what it decoded from
  both contexts itself, whichever step asked for it ([mtp.md](docs/mtp.md)).
- **A phone's NPU computes the prefill again.** Since 0.52.0 the Hexagon backend (llama.cpp's Hexagon 2.0)
  fuses an `rms_norm` into the matmul that reads it and drops the norm's output once no other node of the
  graph it was handed reads it. The device prefill hands it a layer in parts (the engine stops at each
  layer's routing), so the expert matmuls after the routing read a norm that was never written. The check
  before every prefill caught it (the NPU matched the CPU on 0 of 31 positions) and the prompt ran on the
  CPU instead. The fork's Hexagon backend now keeps an output that a later part of
  the graph reads, by the use counts the whole graph already carries ([seam.md](docs/seam.md)).
- **A phone no longer freezes when the plan moves the expert cache to its NPU.** The plan lent that cache
  to a prompt's passes and widened them into its memory, but a cache can only be lent inside the device's
  compute buffer, and a backend that allocates in pieces smaller than the cache (the NPU's are 512 MiB)
  keeps it beside that buffer instead. On a 12 GB phone the 4096-token passes' 2.8 GiB buffer then sat
  beside a 2.2 GiB cache with 2.7 GiB available, and the phone froze and rebooted (0.52.0; likely #830
  too). The hardware probe now reads each device's largest buffer, and the plan lends the cache only where
  it fits in one ([hardware-planning.md](docs/hardware-planning.md)).

## [0.52.2] - 2026-12-06

### Changed

- **`--auto` holds a model resident with a fifth of it to spare, not the whole of it again.** Where the
  system takes pages back cheaply (macOS, and Linux with zram), a model that fits was held resident only
  with as much memory again left beside it (`fits_air_ratio` 1.0); otherwise its experts streamed from
  storage. That bar grew with the model rather than with what the machine may take back, so any model
  holding more than half of what the process may hold streamed: a 21 GB model on a 31 GB Linux laptop
  ran from storage with an expert cache nearly as large as its experts
  ([field-reports.md](docs/field-reports.md)). The bar is now a fifth of the model beyond the margin the
  budget already keeps, which still streams a model that fits only just, the case the rule guards
  ([hardware-planning.md](docs/hardware-planning.md)). The same bar weighs moving a model held whole onto
  a device that shares the host's memory, so that move is asked of more models too; the load still times
  both sides and keeps the faster.

### Fixed

- **A KV cache type a device cannot write no longer ends the engine at load.** On a phone with the
  Snapdragon NPU, a `q4_0` KV cache aborted every load at the plan's placement step (exit 134), with
  `--devices cpu` too: the capacity fitter, handed no device list on a run pinned to the cores, took
  every registered device and put the cache on the NPU, whose backend writes F32, F16 and Q8_0 rows
  only, and the scheduler aborted on the first `SET_ROWS`. A run pinned to the cores is now fitted on
  the cores alone, and where a device the load may put a layer on cannot write the cache's rows in its
  types (asked of the backend, as the expert matmuls are), the KV cache and the attention over it stay
  on the host, in the plan's fit and in the session alike, and the log says which device refused. No
  device or type is named in the rule. Since at least 0.50.1 ([field-reports.md](docs/field-reports.md)).
  (#831, #829)

- **The Android app keeps the engine's log, so a model that never loads can still be reported.** The app held
  only the server's last lines in memory, to show when it exits, and the metrics CSV is written once a model
  has loaded: a phone that rebooted while loading a model (#830) left nothing to attach. Every line the
  server writes is now also kept in a file, with the previous start's beside it, and Metrics has a **Share**
  for both.

- **A load short of host memory no longer shrinks the device cache to nothing** (#806, from #759). On a
  Windows laptop with a 12 GB card and 32 GB of RAM, a 128K context ended with ~500 MiB free after
  ~40 retries that cut the device cache from 5870 MiB to 1 MiB, and the first request failed in the
  CUDA backend. Three changes:
  - Every rule of the plan sees a card once. Where one card shows up as two devices (CUDA and
    Vulkan on NVIDIA, HIP and Vulkan on AMD) and the first registered drives it, the second stayed
    in the plan's view though llama.cpp never runs it. It was named for the experts' host copy
    (#759: a Vulkan view of the CUDA card). Two placement rules also skipped any machine like that,
    because they ask for a single card with memory of its own. The plan now sets those backends
    apart (`one_backend_per_card`, `bmoe/backend_choice.h`); only the prefill device, which
    llama.cpp is handed by name, still weighs them.
  - Where the system refuses allocations it cannot commit (Windows, Linux in strict overcommit), the
    copy is made only if it leaves room for the device cache and 1 GiB for the run
    (`pio::mem_commit_left_bytes`). The device cache counts too where the card's memory is measured
    to count against the commit limit.
  - When the host refuses a context, the session first lets go of the copy and then narrows the graph,
    keeping the device cache as planned. A refusal counts as the host's only where there is a commit
    limit and the card had the free room the context needed. Everywhere else the retries run in the
    order they had before.
  A load that times the copy's side and makes no copy no longer records the mapping's rate as the
  copy's.

- **On Linux, a streamed model no longer holds its experts twice.** Where the model files are smaller than
  the RAM, llama.cpp still reads them ahead at load, and on Linux that maps every page into the process,
  where no page-cache advice can drop them while the mapping lives (an MTP head, a table left mapped or a
  card holding layers keeps it). The experts then sat in memory twice, in the mapping and in the cache, and
  under pressure the kernel dropped the cache, the copy the run reads: on a 48 GB desktop with a 12 GB card,
  Qwen4-35B-A3B UD-Q5_K_XL held 33.8 GB of mapping, kept 7 GB of a planned 19.5 GB cache and re-read ~24 GB
  from the drive for every 200-token answer, at 4.0-4.5 tok/s. Once the streamer has taken the experts over,
  their pages leave the mapping, and the file's cached copy of them goes too where reads bypass it
  (`expert pages: N MiB of the model's mapping handed back` in the log). Nothing reads those pages there
  after the rebind; a device cache uploads from the streamer's tensors
  ([field-reports.md](docs/field-reports.md)). (#837)

- **An uncapped `--auto` no longer fills the cache past free memory in its first prompt.** The plan sized the
  expert cache from what was free before the model opened, which then took 1.5 to 2.1 GB more than it priced.
  The first prompt filled the cache past free memory before the brake, which reads decoded tokens, could act:
  on Windows, where the cache is ordinary memory the system cannot drop (the offer #528 added stays off
  there), the run stopped with no token. Once the session is open, the cache is now fitted to what is free
  less the plan's minimum margin (`cache fit` in the log), on every platform: a cache the kernel may drop
  only gives memory back once the system is already under pressure, and how a system behaves on the way
  there is not something to count on (a phone that rebooted while loading, #830, is being looked at). On an x86
  laptop the fitted run decoded at the speed of the same cache set by hand (3.46 against 3.23 tok/s); the
  CLI's `mode:` line reports the budget the run ended with
  ([pressure.md](docs/pressure.md#the-cache-is-fitted-to-what-is-free-at-open)). (#817)

- **The UI build says which Node it needs.** Vite 8's floor is Node 22.12, and CI pinned 22 all along, but the
  only place that said so was the workflow file: a build on Ubuntu 24.04, whose 18.19 has no
  `node:util.styleText`, stopped inside Vite's bundler with a `SyntaxError` that named no version
  ([#815](https://github.com/Helldez/BigMoeOnEdge/issues/815)). `ui/package.json` now declares
  `"engines": { "node": ">=22.12" }`, and every build guide (the README and its translations,
  CONTRIBUTING, AGENTS.md, `ui/README.md`) names Node 22 up front. By @Kishlay-notabot (#834).
## [0.52.1] - 2026-12-05

### Fixed

- **The catalog's Qwen4-35B-A3B download works again.** It failed at once with a 404: hours after 0.52.0
  shipped, `ggml-org` renamed the repository the catalog named to `ggml-org/Qwen4-35B-A3B-GGUF-old` and
  published a new, split conversion under the old name, which does not hold the commit the catalog pins. The
  catalog now names the same commit in the renamed repository: the same file, size and SHA-256
  ([field-reports.md](docs/field-reports.md)). (#826)

- **A model held whole on its devices keeps what `--auto` measured on it.** A load that measured the decode's
  own cost (#540) wrote the layer count it ran at, which is -1, every layer, where the plan holds the model
  whole on a card; the next load refused the whole record as out of range and planned as on a first load. So
  on such a card every other load started the measurements over: on a rented 24 GB card Qwen4-35B-A3B
  offered its MTP head alternated draft, no draft, draft for five loads, and the same refusal shows in the
  logs of Qwen3.6-35B there. Every-layer counts are now read back. Since 0.41.0. (#821)

- **`--auto` weighs an MTP head kept in a file of its own.** A model whose file ships without its MTP head
  (Qwen4-35B-A3B's head is a separate GGUF) could be planned with its head only by pinning the draft
  (`--auto --mtp --mtp-head FILE`): `--auto --mtp-head FILE` alone was refused at the config check
  ("`--mtp-head` ... needs `--mtp`"), and the server, whose settings name the file the same way, did not load
  the model at start. An `--mtp-head` without `--mtp` is now the head paired with the model
  (`ModelProfile::mtp_head_file`): the plan weighs it beside no draft across loads, as it weighs a head inside
  the model, places it where `plan.draft-home` would put a draft file, and names the file only where it arms
  it. On a rented 24 GB card Qwen4 with its head pinned decoded 109 tok/s against 131 without (41% of the
  drafts accepted): where a load measures it slower, the plan leaves it off
  ([mtp.md](docs/mtp.md#a-head-in-a-file-of-its-own---mtp-head)). (#819)

- **A model `--auto` planned on an earlier load's measurements opens again.** Each decision fixed across
  loads (the device tier, the graph width, a shared-memory device, a draft, the experts' copy) times one
  side a load, and `validate()` refuses two at once. Where the plan narrowed the graph, the `--auto`
  sequence placed it again at that width and carried the first plan's width trial over the second plan,
  which had armed the copy's: the load was refused at its config check (`--trial-expert-host-buffer and
  ... one at a time`) before it timed anything, so it recorded nothing, and every later load was given the
  same two. Since 0.51, on every front-end, from the second load of a model on a card too small for its
  widest graph. What a plan hands a load is now settled once, its fallback too (`one_trial_a_load`): the
  side armed first in `validate()`'s order is timed and every later one waits for a load that times
  nothing before it. A test plans every state those decisions can be in, through the sequence that plans
  again, and requires every load to open.

- **A plan that drafts no longer keeps the experts' copy trial open forever.** The draft is decided after
  the rule that times the experts' host copy against the mapping, and a load that drafts keeps no rate
  for the copy's side, so a model whose loads had settled on drafting (its MTP head on a card with a
  device expert cache) armed the copy's trial again on every load and never decided it. The load now
  serves the side the copy's rule chose and times nothing for it. Found by planning recorded machines
  as bmoe-server does, load after load (`bmoe-planlab`, #591): a rented 16 GB card with Qwen3.6-35B.

- **The composer shrinks back after a message is sent.** The field's growth was measured in a
  render effect, before Svelte wrote a bound value into the field: clearing the text on Send (or on
  Choose) measured the message that was still there and kept its height, and a refused message coming
  back collapsed the field to one line. The measurement now waits for the field to hold the new text,
  so it shrinks to one line on Send and stays tall when a refused message is restored. A window
  resize re-applies the cap in the same place. By @Kishlay-notabot (#832).

- **Hugging Face search keeps its results, and sits at the top of Models.** Opening a repository from a
  search threw the results away and put the repository's id in the field, so looking at another one meant
  typing the search again. Now the results stay: "Back to the results" returns to the same list, the field
  still holding the search, on the web UI and on Android, as the iPhone app already did. And once a model is
  on the device, Get another model, the Hugging Face field, comes first on Models, above Your models, instead
  of after the list and the suggestions; the direct link and the file import stay at the bottom. On every UI
  ([screens.md](docs/screens.md)).
## [0.52.0] - 2026-12-04

### Added

- **Qwen 4.** Qwen4-35B-A3B loads and streams, and the catalog offers its `ggml-org` Q4_K_M build (36.0 GB,
  one file) on every UI. Its files are the `qwen4exp` architecture Qwen3.8-Flash-Next already ran on; what
  0.51 lacked was llama.cpp's support for the new release itself (#33626): its tokenizer (`qwen4`), the
  40-layer model, and a chat template whose thinking and tool turns are laid out differently, all of which
  come with the bump below. The engine needed no row of its own: the experts are found in the file as for
  every model ([which-models-stream.md](docs/which-models-stream.md)). (#816)

- **The phone apps name the model writing an answer** (#803). On Android and iPhone, while the
  open conversation is being answered, the bar shows the loaded model under the title: its file's
  name without `.gguf` or a shard suffix (`ModelInfo.label` in both apps). Nothing is stored with
  the conversation.

### Changed

- **llama.cpp moves to upstream `dd6b0fa` of 2026-12-04**, 219 commits past the previous base, on the fork
  branch `bmoe/rc-0.52.0-qwen4`. The expert-ready hook and the prefetch skip (#777) moved over unchanged; the
  Hexagon weight writes and the device expert cache were carried over upstream's Hexagon 2.0 and its FP8/NVFP4
  quant scales, and the cache's in-place fills, warm and read-ahead now write the scale rows of the slots they
  fill ([seam.md](docs/seam.md)). The base fixes upstream's MoE cache on a looped model (Inkling 2 Mini) across
  two devices, which asserted, and makes Metal's routing deterministic where the fused top-k ran beside the
  router's matmul; it adds MiniCPM5 MoE, Apertus v1.5, RAON-1-mini and Amazon Ergo, which load but have no
  byte-identity gate yet. On an iPhone, Metal goes back to one command buffer per graph.

### Fixed

- **A greedy request that leaves out the penalties drafts again** (#762). Since 0.51.0 a request's
  sampling turned speculation off when it could choose a token other than the model's argmax, and a
  penalty the request did not send was read as set: an empty field compared with its neutral value
  reads as unequal. So `temperature: 0` without `repeat_penalty`, `frequency_penalty` and
  `presence_penalty`, which is what most OpenAI-compatible clients send, decoded the whole
  conversation without the model's own head, a paired drafter or n-gram drafts. A field left out is
  now off, as it is when the request is sampled.

- **The open conversation's title is back in the bar over it, on every UI** (#803). Since 0.51.1
  (#773) only the drawer or the sidebar named it, and on a phone the drawer is closed. The Android
  app's top bar, the iPhone app's navigation bar, the web UI's top bar on a phone and the
  conversation's head on a wide screen show it again, "New chat" before it has one, cut with an
  ellipsis when long. The strip of what the engine is doing stays removed.

- **`--auto` on an FP8 or NVFP4 model.** At this base ggml aborts on a matmul of such a weight built without
  its scale, and the planner's probes and the device arena built theirs that way: the process would have died
  before the model loaded. They now build it with a unit scale (`weight_matmul.h`), and
  `bandwidth_probe_test` runs every such type. A file of these types made before upstream's scales, without
  its `.scale` tensors, is now refused by llama.cpp at load: re-convert it.

## [0.51.2] - 2026-12-02

### Changed

- **`--auto` weighs a draft and a card's device cache on whole requests, prompt included** (#794). A draft
  computes every prompt again in a narrower context of its own, and a card's expert cache computes a
  wide pass from the host's experts, so either can decode faster and serve a request slower: on a
  rented pair of 16 GB cards the model's own head took Qwen3.6-35B's decode from 83 to 107 tok/s and a
  4612-token prompt from 3208 to 1390 tok/s, and on one 16 GB card the cache decoded 52 tok/s against
  the fitter's 56.8 and computed that prompt at 1252 against 1896. Every load now records the prompt
  rate of the draft side it ran (`spec_prompt_tps`, `drafter_prompt_tps`, `no_spec_prompt_tps`, beside
  the device tier's), and the draft, the card's device tier and the shared-memory cache are settled on
  a request of the machine's own mix (`request_costs` in `bmoe/serving_side.h`, one rule for all three).
  Two sides' prompt rates are weighed only where they were measured on prompts alike in length,
  within a doubling of each other (`prompt_lengths_alike`, the length kept beside each rate as
  `*_prompt_at`): a prompt's rate grows with its length, and a rented 16 GB card read 63 tok/s for a
  device cache timed on a 40-token prompt against 571 for the fitter's placement on 4612 tokens, where
  the cache computed those 4612 tokens at 1890. Otherwise the decode decides, as before, and no load is
  opened only to time a side's prompt. A drafting load's served rate now counts the draft's own passes, which had kept the head at
  153 tok/s where it served 107.

- **One rule settles every decision fixed at load** (#786). The device tier, the graph width, the
  shared-memory device, the device cache in shared memory, the experts' copy and the draft each wrote
  out "a side that failed to open loses; the other takes over only past the margin" for themselves.
  They now call one function, `challenger_wins` (`bmoe/serving_side.h`), which `weigh_sides` uses too.
  Plans are unchanged (the planner test's whole output is identical), except where both sides of a
  decision have failed to open twice on a machine: the side in force now stands, where before each
  decision picked one of its own.

- **The sides of the decisions fixed at load are one table, not five copies.** The device tier, the
  graph width, the shared-memory device, the experts' copy and the draft each kept a decode rate, a
  prompt rate and a failed-open count per side, and every place that wrote, read, merged, counted or
  checked them named each field by hand. One table in `measured_knobs.cpp` now names them, and each of
  those places walks it: a new decision is its fields and its rows. The record's rates of a side are
  now written only once measured, as the later decisions' already were; a missing rate reads as not
  measured, as `0.000` did, so a record written before reads the same. Plans are unchanged.

- **The welcome of an empty conversation says what the engine does, by one rule on every UI.** Since
  the strip over a conversation went (0.51.1), the welcome was the only place its words were shown,
  and it is shown only before the first message: the words for an answer being written, read from
  the disk, answered, stopped or failed could no longer appear. They are gone from the web UI, the
  Android app and the iPhone app alike, with the state each was computed from; the welcome says the
  engine's state, and once a model can answer, that nothing leaves the device.

- **Code nothing called any more is gone:** a page-cache reader (`read_through_cache`), a store call
  that removed one item of a conversation, a provider-stream accessor, the router hook's by-name map
  of weight leaves (the by-address list is what the dense policy reads), and ten UI strings.

- **`chat_turn_parse` also walks each template's tool grammar** over the template's own tool call,
  token by token, with thinking on and off: a grammar that refuses the prompt or a token switches
  itself off for every tool turn with a warning only, which several templates risked when 0.51.0
  turned their grammar from lazy to on from the first token.

### Fixed

- **A model larger than the memory loads without first reading the whole file** (#777). llama.cpp's
  loader prefetched every file it maps whole (`WILLNEED`), which for a model larger than the RAM read
  pages that were dropped before use and held the load back: on a phone with 22.9 GiB a larger model
  was ready after 46 s instead of 10-14 s and the server was killed by the low-memory killer, and on a
  16 GB Mac the same advice cost ~90 s against 3-5 s (#627). The pinned fork branch now skips that
  prefetch where the files exceed the free memory the CPU backend reports, and logs it; a model that
  fits loads as before. By @intel00000 and @pt7777 (`Helldez/llama.cpp#3`)
  ([seam.md](docs/seam.md)).

- **A draft `--auto` arms is placed with room for it, on every machine.** The rules decide the draft
  after the fitter placed the model without it, and only a card's device expert cache gave it room;
  beside a model held whole on a card, or in memory a device shares with the host, its block, its
  context and the rows of the target's hidden states it reads were in no figure the plan was made
  from. The plan is now placed again with the draft armed, as a draft typed for the run is
  (`plan.layout.draft`), so the fitter gives it room and the rules charge it wherever the memory is;
  a draft the fitter cannot place beside the model is not armed. Where the fitter placed the model
  with its own MTP head, the head's block is no longer charged a second time out of a device cache.

- **A card with a device expert cache no longer aborts on a long prompt when `--auto` drafts with the
  model's own MTP head.** The plan priced the head at the tensors that mark it (`nextn.*`, 8 MiB for
  Qwen3.6-35B) where llama.cpp loads its whole block, attention and experts, beside the target (~575
  MiB), so the cache it gave up for the head was ~380 MiB short. On a rented 16 GB card the load the
  plan armed the head on aborted in cuBLAS ("the requested functionality is not supported") on a
  4612-token prompt, in 0.51.1 as in this release's candidate; a head typed with `--mtp` was sized
  right, as the fitter places it. `ModelProfile::mtp_block_bytes` is now its whole block, and a gate
  holds it to the file.

- **The device answer check reads a model larger than the memory as the stream does** (#792). Before
  a load serves a model from a device, it compares the device's answers with a reference on the cores.
  That reference was the same file loaded whole and mapped, so for a model larger than the memory the
  cores faulted its experts in a page at a time: on a 16 GB laptop the first load that moved
  Qwen3.6-35B-A3B Q4_K_M's experts onto the GPU spent 31.7 s on the reference (35.4 s on the check,
  43 s to load), and Inkling 2 Mini 40.7 s. The reference is now the configuration the load would
  reopen with instead of the device (the plan's other part, else the same configuration on the
  cores), opened the way it serves: a model it streams goes through the streamer's own reads, with no
  expert cache and its dense weights left mapped, so it takes no memory the device holds. Measured
  on the same laptop: reference 12.4 s, check 16.1 s, load 24 s for Qwen3.6, and 17.7 s for Inkling's
  reference, with the same verdict to the last digit (top token 97% and 100%, the same NMSE and KL),
  since the stream computes the same bytes. A model held whole is compared as before. About 7 s of
  what is left is llama.cpp's read-ahead of the whole file at open (#777), and on Inkling the device's
  own 64-token graph from its expert cache (20 s) is the larger part.

- **The web UI works on a server reached over the network** (#783). On a server bound beyond
  loopback (`--host 0.0.0.0`, the service included), the UI opened from another machine through the
  server's name or LAN address was refused by its own server on every request (`cross-origin request
  refused`): only the loopback origins counted as its own, and `--allow-origin '*'` is not a wildcard.
  A page whose origin is the address the request was sent to is now the server's own: through an
  address literal always, through a name only where an API key is set (without one, a name could be
  a DNS-rebinding page's; `--allow-origin http://name:port` admits it). A page on
  another port or scheme is still refused, a loopback server still answers only to loopback names,
  and beyond loopback the key still gates the API ([server-api.md](docs/server-api.md)). Reported by
  @Shotgun167 on #472.

## [0.51.1] - 2026-12-01

### Added

- **A long prompt is seen being read, on every UI.** Before an answer's first word a conversation
  showed a spinner and "Working…" (Android, iOS) or nothing at all (web), however long the prefill
  took: on a slow device minutes of a screen that looks stuck. The server now publishes a `prefill`
  event on the conversations' stream (`{conversation, total, cached, processed}`, from the engine's
  own count, once before the first pass and after each), and every UI draws it where the answer will
  be: the logo breathing beside "Reading your message…" (after 10 s "Still reading: a long message
  takes a while…", then "Thinking…"), over a thin bar that fills as the prompt is read. No
  percentage, and no bar for a prompt under 256 tokens.

- **Copy on every code block, in every UI** (#772). On Android and iOS a code block in an answer
  now sits under a bar with the language the model named and Copy, as the web UI's and the desktop
  app's already did: the button is above the code, so a long block is copied without scrolling to
  its end, and it copies the code alone, without the fence. A code line scrolls sideways instead of
  wrapping, on both.

### Changed

- **No strip over a conversation, on every UI.** The line at the top of a conversation with the logo
  and a few words on what the engine is doing (Thinking…, Writing…, Answered) is gone, and so is the
  conversation's title in the bar over it: the sidebar or the drawer names the conversation, and the
  model card says what the engine does. The web UI's head keeps only what it adds (the folder, the
  mode, the system prompt, the preview), without its bottom rule; the Android top bar keeps the
  drawer, the system prompt and New chat, with no title. The phone apps' status line over every
  screen now shows only while there is something to know or act on (the engine unreachable,
  connecting, measuring, loading, failed or without a model, a download running, the context
  warning), and nothing while a model is ready or writing an answer the screen shows; Stop stays in
  the composer. An answer the screen does not show (a network client's, or the open conversation's
  while another screen is up) is said with Stop on every UI: before, only the iPhone app had that
  Stop, and the web UI and the Android app had no way to end such an answer. The words while an
  answer waits for its first one follow one order everywhere: the model loading, the message being
  sent, the prompt being read, then Thinking. The welcome of
  an empty conversation keeps its logo and words.

### Fixed

- **Android: no model loaded on a phone with an Adreno GPU (exit 139, "unexpected end of stream").**
  0.51.0 asked each integrated device for its largest buffer while listing the devices, before any
  of them was opened. OpenCL answers that from a context only opening the device creates, so the
  server read a null pointer and ended a few seconds after it started. Listing the devices now reads
  only what each one declares, and every question that needs the device (its own API's memory
  answers, its largest buffer, its host buffer) is asked in one step, `probe_device_memory`, which
  opens the device first and asks the same questions in the same order on every backend; in the
  isolated probe child where there is one. A device that will not open, by returning nothing or by throwing, is marked unusable, and no later
  probe asks it anything, in the child or in the process itself (iOS). The
  facts line between the probe child and the plan is `v=4` and carries the device's private memory
  (`priv=`, `privfree=`) ([field-reports.md](docs/field-reports.md),
  [hardware-planning.md](docs/hardware-planning.md)).

- **Gemma 4 answers no longer start with the template's markers.** Since 0.51.0 every Gemma 4
  answer began with `<|turn>model`, `<|channel>thought` and `<channel|>`, and with thinking on the
  reasoning sat inside the answer. By the code the same held for every template whose parser
  matches a marker by id, Qwen 3.5 and 3.6 among them (a reasoning span left in the answer, a tool
  call not read). The llama.cpp bump of 0.51.0 (#738) made the chat parser match
  a template's special markers by token id, and the engine handed it the output as text alone. The
  output is now parsed with the id of each token and the generation prompt tokenized, as llama.cpp's
  own chat session does. A new gate, `chat_turn_parse`, renders a turn and reads it back that way
  for every family llama.cpp vendors a template and vocabulary for (Gemma 4, Qwen 3.5, Qwen 3), and
  fails on the 0.51.0 behaviour; it runs with every `ctest`, so on every submodule bump
  ([seam.md](docs/seam.md), [field-reports.md](docs/field-reports.md)).

- **AMD discrete cards in a container: what a report showed going wrong, mitigated without a card to
  test on (#775).** Two AMD discrete cards under `--auto` (Vulkan and ROCm packs, in Docker) lost
  their device, stopped loading after the layers-offloaded line, and decoded at 4 tok/s where
  llama.cpp ran at 30. The report has no logs, so no cause is confirmed; each change below is agnostic
  of hardware, platform, model and quantization, and changes nothing on a machine where all went well.
  - **A discrete card on Vulkan is known to have its own memory.** The driver's device type
    (`VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU`) now answers it, as Metal's and OpenCL's own answers do.
    Before, it was settled only by watching what a 256 MiB allocation took from the host. That figure
    moves with everything else in a container, and a card read as shared has its memory charged to the
    host, so the model streams. A native answer is no longer measured again
    ([hardware-planning.md](docs/hardware-planning.md)).
  - **A device lost in the middle of a turn fails that turn, and the next plan narrows the graph.** A
    backend that throws from inside a decode was caught by nothing: the request ended with no answer,
    the server still counted the turn as running, and the next request ran on the same lost device. A
    throw while a model opened ended the process. Now the turn fails as a failed decode does and the
    session is closed with the backend's message; a failed open is an error like any other. Where the
    failure came from a prompt pass a device computed part of, that pass's width is written to the
    model's record (`device_failed_width`), and the next plan hands the device half of it and says
    why; any other failure records nothing. A pass
    8192 tokens wide over a 32k context is a single attention dispatch of several TFLOP, which a
    driver's watchdog may end ([measured-planning.md](docs/measured-planning.md)).
  - **A load says where it is.** The weights' copy logs a line every tenth of it, with the time taken,
    instead of llama.cpp's dots, which a container's log shows as nothing until the copy is done. The
    copy and pin of the experts' host buffer are announced before they start, not only after.

- **Copy works in the web UI opened over the network.** A browser that opens the server at
  `http://<address>` (Serve on the network) has no Clipboard API, which exists only in a secure
  context, so every Copy there failed: code blocks, messages, the plan's diagnostic, the settings'
  command line, Connect apps' snippets and the network address. Every Copy now goes through one
  helper (`ui/src/lib/clipboard.ts`) that falls back to the browser's copy command where the API is
  missing or refused.

## [0.51.0] - 2026-11-30

Pre-release from `main`. It brings the experimental pre-release `v0.51.0-exp.1` (#741, #749, #751, #755,
#756, #754) to `main` with the fixes made after it (#758, #766, #768), together with #760, #764, #747,
#742, #737 and the llama.cpp bump to upstream `2d5b3dd` (#738). The two `0.50.2` sections of the open PRs
were never released and are folded in here.

### Experimental

This release pins the llama.cpp submodule to the fork branch `bmoe/rc-0.51.0`: upstream `2d5b3dd`
plus the expert-ready hook and the Hexagon commit as before, and two more. One is the device expert
cache below (squashed from `bmoe/moe-cache-exp-2611` and the branches on top of it, ~1,200 lines in
ggml and llama.cpp, [seam.md](docs/seam.md#3c-device-expert-cache-levers-experimental-fork-branch)).
The other makes an RPC alloc-size query send its sources' shape only: upstream's server now checks
every tensor it is sent against its buffer, and a cache bank parked while its graphs are reserved
points past the small buffer it is parked in. Both go beyond the single small commit the project
allows (hard rule 1), by decision for this release; each is a candidate to upstream or to shrink.

### Added

- **What a prompt's expert copies cost, in the log** (fork branch `bmoe/wide-read-2811`, `bmoe/wide-read-warm-2811` over the warm). A pass wider
  than the device cache serves already copies the experts the cache holds from its banks and uploads only
  the others. Still, on a rented 32 GB card with Qwen3.8-Flash-Next, the cache's side prefilled a
  4612-token prompt at 2412 tok/s against 4138-4167 with the fitter's placement. The freed context now
  logs the expert weights copied, the ids reads and their wait on the device, the uploads (calls and MiB),
  the copies from the cache and the host time, on either side. This is diagnostics for the next card run;
  no output changes ([seam.md](docs/seam.md#3c-device-expert-cache-levers-experimental-fork-branch)).
- **Draft models** (`--drafter --drafter-file FILE`, from #534, carried here until it lands): a third draft source for speculative
  decoding, beside the model's own head (`--mtp`) and the n-gram lookup (`--ngram`).
  - **What it is:** a small network trained for one model and shipped in a GGUF of its own, which
    reads the model's hidden states and proposes the next tokens; a block-diffusion drafter (DFlash,
    DSpark) proposes a whole block in one pass. The model verifies the block in one wider decode
    and keeps only what it would have produced itself, as with the other sources, so nothing is
    approximated.
  - **Nothing names a kind of drafter.** What the file is comes from its header, read by llama.cpp's
    own speculative driver, which also drafts with it; the engine turns that answer into how the
    file is loaded and what context it drafts in, in one module (`core/src/engine/draft_driver`).
    A kind the driver learns with a submodule bump needs no change here. A file that is not a draft,
    or whose vocabulary is not the model's, is refused at load.
  - **Placement:** `--drafter-on-devices` puts the draft model on the devices, and `--draft-device NAME`
    on one of them. With `--auto` the plan puts a draft file (a draft model or an MTP head file) on the
    device that computes dense weights fastest, by its measured rate, whatever side serves. Beside a
    device expert cache the cache gives it room. Beside the fitter's layers it takes the room the plan
    leaves free, or room whole layers' experts give by moving to the host. Either way the room is taken
    only where the faster pass is worth more than what it would have served; otherwise it drafts on the
    host. On a rented 32 GB card serving Qwen3.8-Flash-Next from the fitter's placement, the plan had
    left the draft model on the host, where it cost 10-15 ms against a 5.9 ms target step (code 56.2
    tok/s drafting against 85.7 without, prose 41.9 against 98.7). A draft file llama.cpp's fitter
    cannot measure (a DFlash drafter, whose context needs the target's) is left out of the fit and
    charged whole from its file and header, since the fitter fits without it and says nothing
    ([hardware-planning.md](docs/hardware-planning.md#where-a-draft-file-is-computed)). Beside a device
    expert cache, a draft on the host takes from the cache only what the card holds for it anyway: the
    draft context's compute buffer and the target's layer input. Its weights and KV come out of the
    cache only where it goes on the device, and its compute is its own graph's, not the target's at its
    width. On a rented 16 GB card the plan had taken all of it from the cache (6830 to 5226 MiB) for a
    DFlash drafter it then left on the host. On a rented 8 GB card the same charge left the 2 GiB
    cache nothing, and the plan fell back to reading the experts from the mapping: 10.3 tok/s drafting,
    against 22.4 without the drafter. The log says where a draft file was loaded. A device with
    room beside the plan takes the draft unpriced. Where the room comes out of the cache or the
    fitter's layers, the draft's pass on each home is the one a load measured there: any load that
    drafts with a draft model keeps it, by its home and width. Until then the pass is priced at least
    as computing the block it drafts at the processor's wide rate, never by its weights alone. That
    card's plan had priced the host pass 1.47 ms above the device's, and it took 16-24 ms a token.
    A host pass with neither a measurement nor a wide rate is not weighed: the draft goes on the
    fastest device that holds it, and the host is a measured choice only. A draft model's context
    opens in the same ask as the target's, as the MTP head's does, with the room for the target's
    layer input it reads checked beside it.
  - **`--mtp-p-min`** applies to a draft model too: it is the draft's own confidence floor.
  - **What is proven, and what is not:** a new test (`drafter_session`) runs a streamed session over
    the tiny MoE fixture with a tiny drafter generated for it, through draft, verify and rollback
    on two turns. Off by default. Measured on a 16 GB laptop, it pays only where the experts run on
    the device from its cache (#741 + #749): Qwen3.6-35B-A3B Q4_K_M with a DFlash drafter at draft 3
    goes from 24.2 to 37.7 tok/s on code (20.1 to 30.4 on prose), Qwen3.8-Flash-Next Q2_0 from 12.9
    to 14.8; on main's streamed path it measured no gain (17.0 against 21.4 on code). See
    [docs/drafter.md](docs/drafter.md).
- **A device expert cache warmed at load from the model's routing record** (`--device-cache-warm`,
  experimental, fork branch `bmoe/cache-warm-2811`). A cache started empty and paid every expert it
  would hold as a miss inside a decode step. On a rented 32 GB card with Qwen3.8-Flash-Next a cold cache
  served 91.5% of its first 256 tokens' experts (about 11.0 ms a step, against 8.8 ms warm), and the
  load that timed it was compared with a warm fitter's placement, which won. `--auto` now fills the
  cache at load with what the record decoded most often, hottest first, up to its slots, on the path
  its misses take. It does so where the record says the cold misses are first touches and the fill
  costs no more than they would, priced at the last warm's measured rate. Not where the cache is lent
  to prompts. The side a load is kept at now leaves out the rate probe's settling window on every side,
  so a cold cache is not weighed against a warm placement. The saving a warm is weighed by is never
  priced below the fill's own measured rate per byte: on the same card one slower fill (1.60 s against
  0.76-0.92) had turned the warm off for every load after. New gates: G25w (warmed, over the RPC
  device) and G25h d) (warmed in place) are identical to the resident model; G25e also opens a side under
  an n-gram draft, which keeps its text and records no rate
  ([hardware-planning.md](docs/hardware-planning.md#a-device-expert-cache-warmed-at-load)).
- **A streamed model computed on a device that shares the host's memory.** On a unified-memory
  machine a model larger than its memory streamed its experts to the cores. `--auto` now prices,
  against that stream, every layer on the device with the stream's expert cache moved onto it, its
  misses read from the file straight into the cache and the next layer's experts read ahead; the
  faster side serves and is timed across loads, the device's answers are compared with the cores'
  first, and the stream stays behind it as the fallback. On a 16 GB laptop with a 62 GB model
  (Qwen3.8-Flash-Next Q2_0) decode went from 3.6-6.3 to 13.6-13.9 tok/s with identical text
  ([hardware-planning.md](docs/hardware-planning.md#a-streamed-model-on-a-device-that-shares-memory)).
  Before either side is measured the faster price serves, without the margin a measured side keeps.
  A long prompt's experts outside the cache are filled on the same lanes: a 3022-token prompt prefilled
  at 268 tok/s on Qwen3.6-35B (59 before, 538 streamed with the prefill device); the plan does not weigh
  the prefill yet.
- **The device cache reads ahead for a draft's verify batch too.** The next layer's experts were read
  ahead only for one-token batches, so under `--mtp` (2-4 tokens per decode) nothing was. Every batch the
  cache serves now predicts each token's experts and fills their union, best rank first. On a 16 GB laptop
  with Qwen3.6-35B the small-batch hit rate went from 92.3 to 94.0% (draft 1) and from 91.3 to 93.7%
  (draft 3), the time spent filling misses fell by a fifth to a quarter, and the text is identical.
- **A long prompt in one pass on a device that shares memory, the decode's cache untouched.** Where the device
  cache serves a streamed model, every pass of a prompt re-reads each expert the cache does not hold, yet the
  passes were held to 1024 tokens to keep the compute buffers small. `--auto` now lends the cache to the prompt
  (`--device-cache-lend`, experimental): its slots live in the compute buffer past what the answer uses, a wide
  pass takes that memory and the cache refills after, and the pass is as wide as that memory allows. On a 16 GB
  laptop with Qwen3.6-35B a 2959-token prompt prefilled at 367 tok/s instead of 215 (first token 15.8 s instead
  of 21.4), the decode unchanged and the text identical
  ([hardware-planning.md](docs/hardware-planning.md#a-streamed-model-on-a-device-that-shares-memory)).
- **Fixed: the device cache's read-ahead on two kinds of model.** A model whose experts read a latent input
  narrower than the router's aborted when read-ahead was on, and a model whose layers run the same experts
  (looped blocks) changed its answer; the gates had no case with read-ahead. Read-ahead now skips both, fills
  ahead only where the cache is filled in place (its upload queue for other devices is gone: it measured slower
  over PCIe and changed a looped model's answer), and two gates cover it (G25f with speculation, G25g with the
  cache lent to a wide prompt). `--device-cache-fill-lanes` and `--device-cache-read-ahead` typed by hand are no
  longer overwritten by `--auto`.
- **The cache lent on any device.** Lending the device cache to a wide prompt was refused where the host does not
  write the device's memory in place, because a remote device's server crashed on it. The cause was the view of the
  compute buffer the lent cache lives in: it dropped the buffer's free function, which the RPC and CUDA backends
  compare to recognise their own buffers, so the remote side received the cache's slots as belonging to no buffer.
  The view now keeps the interface and frees nothing; elsewhere the misses are uploaded into the lent slots on the
  backend's queue, and gate G25g now runs that path. The plan still arms lending only on a device that shares the
  host's memory: on a card with memory of its own it is unmeasured.
- **Two experimental device-cache parameters**: `--device-cache-fill-lanes` and `--device-cache-read-ahead`
  ([settings.md](docs/settings.md)). Both lossless; the gates compare each with the plain upload.
- **A gate for the device cache filled in place (G25h).** It runs the cache on a device whose memory the host
  writes (found from what its backend exports, not from its name), with every background fill held back and its
  slot set to ones until it lands (debug setting `--device-cache-fill-delay-us`), so a lookup that reads a slot
  before its fill lands fails the gate; every answer must be the model held whole on that device, with the
  cache lent to a wide prompt too.

- **CUDA: a short row of a float matrix-vector product is one warp's.** Where a row fits a few warp loads,
  each row gets one warp and a block several rows, instead of one block per row and a block-wide
  reduction: measured +9% steady decode on a 24 GB card with Flash-Next Q2_0, `test-backend-ops` passing.
- **Layers that share expert tensors share the device cache.** A looped model runs the same blocks more than
  once per token; the cache counted their experts once per run and two runs fought over one mapping, so the
  device could not decode such a model. Layers that run the very same expert tensors (detected by the
  tensors, not by the model) now share one set of slots, each with a slot map of its own: Inkling-2-Mini
  IQ4_NL decodes on the device at 12.0 tok/s against 9.4 streamed, its experts counted once (15 GB, not 28).
  In a graph wider than the cache serves, the scheduler kept one copy of a shared tensor from its first
  layer to its last (7.2 GB of buffers on that model); such layers now read a twin of the tensor (its own
  header over the same bytes), so each copy lives for one layer (0.9 GB at 512 tokens). With `--auto` the
  device is chosen on the second load, its answers 100% the cores' top token, 12.6 tok/s against 11.0; with
  the read-ahead kept per layer of the graph (it was off where layers share experts) 14.0-14.1 tok/s.

- **`--auto` drafts with a model's own MTP head where a verify's reads stay in memory, and keeps it only
  where it decodes faster** (#733, brought in from #734 and extended). The plan never armed speculation by
  itself. It now asks on the plan as it will serve, after every other rule: where the model is held whole,
  or served from a device expert cache that holds `1 + draft` token cycles (the most a verify's union of
  experts can read), on a device that shares the host's memory or on a card with memory of its own. Where
  the model streams on the cores it is not offered: a verify widens the reads from the file, and on a 16 GB
  laptop that took a token's reads from 32 to 51 MiB and the draft lost. The draft is a decision across
  loads: the first drafts and times its decode (`--trial-spec 1`), the next times it without
  (`--trial-spec 0`), and from then on the head is kept only where it decodes faster by
  `PlannerPolicy::min_draft_win` (10%). It drafts `PlannerPolicy::draft_tokens` (3) tokens per verify unless
  `--draft` is typed, and a typed `--mtp` leaves the rule silent. Asked only where the front-end keeps
  records, the session decodes greedily and no other side is being timed; a load whose draft fails to open
  counts against that side. The rates are `spec_tps` and `no_spec_tps`. On a 16 GB unified-memory laptop
  serving Qwen3.6-35B Q4_K_M from the device cache, `--mtp --draft 3` typed by hand decoded at 34.6 tok/s
  against 24.2 without, and 8 tokens was slower than 3; the plan's own path has not run on hardware yet.
  A separate drafter's file has a place in the model's facts (`ModelProfile::draft_file_bytes`) and joins
  the rule once this engine opens one
  ([hardware-planning.md](docs/hardware-planning.md#a-model-held-in-memory-drafting-with-its-own-head)).
- **`--auto` weighs a draft model paired with the model beside its own head and no draft.** On a rented
  24 GB card a block-diffusion draft model at a draft of 5 took Qwen3.8-Flash-Next from 66 to 110-114 tok/s
  on code, and `--auto` armed none. The front-end now pairs one: the server takes the draft model of the
  model's folder by the facts the speculative driver checks, read from both headers: the same vocabulary
  (token count and a hash of every token), the same hidden width, and target layers the model has
  (`drafter_for`); exactly one file must fit, and no name decides, and the CLI takes a `--drafter-file` typed with `--auto` and without `--drafter`. The
  engine never looks for a file. The draft rule then has up to three sides: the head (`--trial-spec 1`),
  the draft model (`--trial-spec 2`, its rate kept as `drafter_tps`) and none (`--trial-spec 0`). It times
  each on a load of its own and keeps the fastest only where it decodes faster than none by 10%. The
  draft model goes on the device of a device expert cache and is charged there. Its context now counts
  the buffer the target keeps of the input of the layers it reads (F32, `target_layers × n_embd ×
  n_ctx`, the layer count read from its header), its blocks' KV and its compute. The width stays
  `PlannerPolicy::draft_tokens` (3); a 3-against-5 side would cost a load per draft and is not timed. The
  plan's own path has not run on hardware yet.
- **A draft is priced at the cache it leaves, and armed at the width priced faster.** A verify reads the
  union of its positions' experts, so a draft's gain is the cache's: +56% on Qwen3.6-35B on a 16 GB laptop
  whose cache holds much of the model, +15% on Flash-Next there (hit 90.6% -> 84.9% at a draft of 3), +70%
  on a 24 GB card with a 15 GB cache. The plan now replays the model's routing record as verifies
  (`verify_trace`, per layer the union of `1 + draft` consecutive tokens' experts) and prices each draft at
  each width (3, or 5, `PlannerPolicy::draft_tokens_wide`): the verify step at the device's rates, hits and
  misses, the draft's own pass, and the tokens a verify yields at the acceptance its load measured
  (`spec_accept`, `drafter_accept`, new in the record) or a prior of 60%. It arms the faster width, does
  not time a draft priced inside the margin over none, and lets a measured rate override the price.
  Without a record there is no price, and the coarse bound and the loads decide, as before, on the loads
  the person makes anyway. A side that streams nothing now records its routing where the model has no record yet
  (`record-unstreamed`, set by the plan; its documentation already said so, and no rule did): a model served
  from a device cache on every load, like Flash-Next on the laptop, never got one, and was never priced.
  It records only on a load that times nothing, so no measured rate carries the recording's barriers. The pairing
  rule changed too: a drafter's `general.name` is whatever its conversion wrote (`Qwendflash` beside
  `Qwen3.6 35B A3B`), so the server pairs by vocabulary, hidden width and target layers.
- **A draft's bytes are charged on a card before its device expert cache is sized.** On a rented 24 GB card,
  a 15.2-15.6 GB device cache left no room for a draft of 3, and the session ran out of device memory
  reserving it. A draft opens after the fitter's placement, so it was in no ledger. Where the device's
  memory is its own, the draft's weights (the head's block inside the file, now summed by the probe as
  `mtp_block_bytes`, or a drafter's `draft_file_bytes`) and its context are charged against the cache. The
  context is what the front-end states (`draft_context_bytes`), or else one block's KV and the target's
  compute at the draft's width. A draft typed by hand shrinks the cache before it is sized. One the plan
  arms takes its bytes from the cache, and is not armed where the rest would not hold a verify.
  Unified-memory devices are unchanged. The head's charge also includes the rows of the target's hidden
  states it reads, which llama.cpp keeps on the target's output device (`n_embd × (n_batch + 1)` F32,
  128 MiB for Qwen3.6-35B at a 16k context). On a rented 16 GB card the plan armed the head beside a
  9842 MiB cache that left none of them, and the decode aborted on the card. The head's context now
  opens in the same ask as the target's, with the room for those rows checked beside it: a head that
  does not fit makes the cache give a quarter, as the target's own buffers do, and at the floors the
  open fails saying so. On that card `--mtp --draft 3`, with or without `--device-cache-mb 8192`,
  failed to open the draft context beside a cache that had filled the card. The head's compute is
  priced at least at two rows of logits per position (it came to ~8 MiB against 36-62 reserved), or
  at what a load measured its context at on the device. What the device keeps after the session's
  first context is freed (its allocation pool, ~300 MiB on that card) is measured, kept per model and
  machine (`device_pool_residue_mb`), and left free beside the cache (`--device-cache-headroom-mb`,
  set by the plan); the load that first measures it leaves it from its own cache.

- **Tencent Hy4 Flash (`hy_v4_flash`) streams its experts.** llama.cpp moves to upstream `2d5b3dd`
  (2026-11-25, 157 commits past `29b52d3`), which brings the architecture. Its routed experts run at
  a latent width narrower than the model's, between a down and an up projection of the layer's own,
  and are still 3-D tensors indexed by the expert count, so they are found and streamed as any split
  layout is, with no rule naming the model. A fifth tiny model (`make-tiny-moe.py --arch
  hy_v4_flash`: latent experts, hyper-connections, MLA with a pooled sparse-attention indexer,
  sliding-window layers, a selection bias and an n-gram table) runs every byte-identity gate,
  streaming, overlap, the expert cache, row-streamed tables and the prefill device included
  ([which-models-stream.md](docs/which-models-stream.md)). No real Hy4 Flash file has been run.

### Changed

- **Smaller llama.cpp footprint for the device cache, the same behaviour.** The host address of device memory
  the host writes in place is now a function a backend exports through its registry
  (`ggml_backend_reg_get_proc_address`), not a new member of every ggml buffer interface: ggml's core headers
  and the backends that have no such memory are untouched. The read-ahead builds no prediction where it fills
  nothing ahead (a card with memory of its own), instead of paying the next router's product per layer for
  statistics. The cache's lend flag for llama.cpp's own tools is gone (bmoe sets it directly).
- **A request that samples is decoded with its sampling, without a draft** (from #734). Before, a session
  that drafted decoded every request greedily and ignored the request's temperature, penalties and bias.
  Now such a request turns speculation off for its conversation, as an image already did, until the next
  new chat; a request that asks nothing of the kind still drafts ([mtp.md](docs/mtp.md)).
- **The device answer check covers a device expert cache.** It was refused beside one; it now runs
  once the cache is armed, so the device is checked computing the experts from it, and clears the
  context's memory with its data afterwards.

- **A tool call opened inside the reasoning is held to the tool grammar.** Upstream's grammar for a
  template's tools is no longer lazy: it is on from the first token, over free text up to the call's
  opening. Prose in the reasoning stays free; a call the model opens inside it, which the template's
  parser already read as a call, must now name an offered tool with valid arguments, as on
  llama.cpp's own server ([server-api.md](docs/server-api.md)).

### Fixed

- **A long prompt no longer takes twice as long where `--auto` moved the expert cache onto a GPU that
  shares the host's memory.** The rule that moves it compared the two sides on their decode alone. On a
  16 GB laptop the cache decoded Qwen3.6-35B-A3B at ~24 tok/s against ~17 streamed, and computed a
  1505-token prompt at 248-264 tok/s against 468-473 for 0.50.1's stream, so the first token of a long
  prompt came twice as late. Every load now records the prompt rate of the side it ran
  (`MeasuredKnobs::device_cache_prompt_tps`, `no_device_cache_prompt_tps`). Once both are known, a request's
  time decides: its decoded tokens plus the prompt tokens this machine's requests bring, as the
  `held-whole` rule already weighs them. Where only the cache's prompt is timed and the requests bring
  prompts, the stream serves one load to time its own
  ([measured-planning.md](docs/measured-planning.md)).
- **A plan reads available memory once it has stopped coming back, and a model it streams where it
  could have been held whole says why.** On a 31 GB laptop with integrated graphics, a published run
  of 0.50.1 `--auto` held a 21 GB model whole on the GPU in six loads of eight (36.3 tok/s) and
  streamed it in two (7.0 and 11.2 tok/s), holding 1 to 2.5 GiB the system could not take back where the other runs held 19. Same machine, model and
  flags: the plan's one reading of available memory is the input that can move that far, and memory
  a process that just ended (or a driver freeing a device's buffers) is still returning is not in
  it. Before the probes, the plan now reads available memory every 150 ms while it still gains more
  than the larger of 64 MiB and 0.5% of the machine, for at most 4 s, and logs the rise where there
  was one; a settled machine pays one more reading. A streaming plan whose whole-model pass gave the
  model to no device that shares this memory now carries a `held-whole off` line with the memory it
  read, the streaming plan's ceiling, the reason, and the rates earlier loads measured on each side
  ([hardware-planning.md](docs/hardware-planning.md)). The cause on that laptop is still to be
  confirmed there.
- **A load that drafts no longer records its rate for another decision across loads.** A drafting load's
  tokens per second count the accepted drafts, and were recorded as the rate of whatever side the load
  served: on a rented 24 GB card an n-gram load recorded 151.6 tok/s for the file's mapping against 105.3
  for the experts' copy timed without drafts, and every load after turned the copy off and decoded
  30-40% slower. A load that drafts (`--mtp`, `--ngram`, a draft model) now times only the draft's own
  side (`--trial-spec`).
- **A device cache size typed by hand under `--auto` opens.** On a machine whose GPU reads the host's own
  memory, `--auto --device-cache-mb N` skipped the cache side altogether: the experts stayed streamed on the
  cores, the devices were left out, and the load failed ("needs layers on a device"). The typed size now
  asks for that side at that size, with every layer on the device as `--auto` places it, and is recorded as
  the caller's (not timed as the plan's own). A size of 0 keeps the stream. Measured on a 16 GB laptop,
  Qwen3.8-Flash-Next Q2_0: 3000 MiB decoded at 12.2 tok/s, where the plan priced 12.3.
- **The experts' copy into a card's own host memory no longer flips from load to load.** With a device
  expert cache, `--auto` chose whether the cache's misses upload from a copy of the experts in the card's
  own host memory or from the file's mapping on one probe of each path. On a rented card shared with other
  tenants that probe named the copy on one load and the mapping on the next. Without the copy, Flash-Next
  decoded at 44 tok/s against 66 and prefilled a 4k prompt 30% slower. Now:
  - the probe takes three rounds of each path in turns and keeps each one's median;
  - the copy is the first side unless the mapping uploads faster by the margin;
  - the loads time both sides (`MeasuredKnobs::staging_tps`, `no_staging_tps`, `--trial-expert-host-buffer`,
    one side a load, after any other side being timed), and once both are timed the faster one serves,
    whatever a probe reads.
  On a card whose probe was stable the first side is the one it already chose.
- **A model can be held whole on an integrated GPU using the memory the firmware reserved for it.**
  On a machine whose integrated GPU has memory set aside before the system boots (a UMA frame
  buffer, tens of GB on some APUs), `--auto` saw only the memory the system counts: a model larger
  than that streamed from the drive and decoded on the CPU, while the GPU's own memory sat unused.
  The hardware probe now reads the device's local heaps through its API (Vulkan, through the loader
  the backend already loaded) and counts them as the device's own only where all of them fit in the
  gap between the memory installed and the memory the system counts, and only in the whole buffers
  the backend allocates there (a 1 GiB reserve split into heaps of 768 and 256 MiB takes none of
  ggml's 1 GiB Vulkan buffers, measured: it stayed unused). Where the model moves whole
  onto such a device (`held-whole`, `shared-device`), what lands in its own buffers there is no
  longer charged to the host's pool. The installed size is read from the firmware's tables on
  Windows and from its memory map on Linux (`/sys/firmware/memmap`, present on x86 and readable
  without privileges); elsewhere, and on any machine where the gap does not establish it, plans are
  unchanged. Where a stream's expert cache moves onto such a device (`shared_device_cache`), the cache
  grows by that memory, the host's pool unchanged; it is not yet used for part of the layers (#763).
  `--plan` prints the figure on the device's line.
- **A model's `.knobs` file no longer keeps the lines of an earlier engine.** A plan only ever read
  its own engine's line, so an upgrade changed nothing in the plan, but the old line stayed in the
  file and read as if it were still in use (#759). Keeping a record now drops that machine's lines
  from another engine.
- **A client that leaves stops its turn, the prefill included** (#743). Once its turn ran, a client
  that left was noticed only by a write that failed: on a stream at the turn's first token, and
  without one never. A long prompt nobody would read was prefilled to its end (without streaming,
  answered in full), and the next request, often the same agent's correction, waited behind it. The
  turn's own stop now goes up, which the engine reads at its cancellation points, inside a prefill
  too. Without streaming, the server looks at the connection once a second, and one that reads
  closed stops the turn, answered `499 client_gone`; as while waiting, a half-close counts as
  leaving. On a stream a write that fails raises it. In a silent prefill the first write after the
  client left still goes out and only the next one fails, up to 30 s later at one ping per 15 s, so
  once a second the stream also looks at its connection, and when it reads closed the keep-alive
  goes out at once: the write that fails comes a second or two after the client left, and a client
  that only closed its sending side reads those keep-alives and keeps its turn. On
  `/v1/chat/completions`, `/v1/messages`, `/v1/responses` and the text completions. A disconnect
  still never ends another client's turn (#346). How soon a prefill then ends depends on where it
  runs; a prefill fully on the GPU is untested ([server-api.md](docs/server-api.md)). By @pt7777
  (#743).
- **A request without `parallel_tool_calls` gets the tool calls its template supports** (#740).
  Agent clients such as Pi never send the field, and the engine never set it, so llama.cpp's default
  `false` held on every turn with tools. On a template whose parser holds to it (Qwen3.5's and
  Qwen3.6's among them) the grammar refused a second call and the parser kept the first: a model that
  wanted to batch its calls was steered to stop after one, and the agent paid another round trip and
  prefill for each. A request that does not say now gets what the chat template supports
  (`supports_parallel_tool_calls`; 61 of the 67 templates with tools that llama.cpp vendors, Qwen3.5
  among them, Llama 3.x, gpt-oss and GigaChat3 not), as llama-server decides it, and an explicit
  field wins: `parallel_tool_calls` on `/v1/chat/completions` and `/v1/responses` (where it was read
  by nothing), `tool_choice.disable_parallel_tool_use` on `/v1/messages`, and
  `GenerateRequest::parallel_tool_calls` in the engine. The rendered prompt does not depend on it, so
  the KV prefix and the checkpoints stay valid ([server-api.md](docs/server-api.md)). By @pt7777 (#740).

- **The CUDA pack runs on NVIDIA drivers older than its toolkit, from a GTX 900 to an H100**
  (#694). ggml's default list ships Maxwell, Pascal, Volta, Turing, A100 and H100 as PTX only,
  which the driver compiles when the module loads, and only a driver at least as new as the
  toolkit can: R575 for the pack's CUDA 12.9. On Debian 13's R550 a Turing card's probe ended in
  "PTX compiled with an unsupported toolchain" and the plan fell back on Vulkan without saying why;
  the reporter's own build with CUDA 12.4 ran the card at 44.5 tok/s against 29.7 on Vulkan
  (Qwen3.6-35B-A3B Q4_K_M). Each of those architectures now also ships as machine code, which any
  CUDA 12 driver runs (R525 and later); the PTX stays
  for cards newer than the list. The architectures are still ggml's: `scripts/check-gpu-targets.py --cuda-archs` derives the list
  from the pinned ggml for the toolkit, the module build fails if ggml does not take it, and CI
  fails on a list written by hand. The pack grows by that machine code. Not yet run
  on a driver older than R575 ([backends.md](docs/backends.md#which-nvidia-drivers-the-cuda-pack-runs-on)).
- **The CUDA pack runs a Tesla P100.** ggml's list has Pascal as sm_61, whose machine code does not
  run on the P100's sm_60, so the card ran Maxwell's PTX: it needed R575, missed sm_60's FP16
  instructions, and on a rented P100 the 0.43.1 pack's probe aborted and the plan ran on the host
  only. sm_60 is now the one architecture shipped beyond ggml's list, as machine code, until CUDA 13
  (which builds no Pascal); a source build for it ran Qwen3.6-35B-A3B Q4_K_M at 42-47 tok/s there.
  Not yet run from the pack.
- **`--predict-prefetch` and `--route-ahead` no longer switch themselves off on models whose router
  adds a selection bias.** The predictors ranked experts on the router's raw scores, which is not the
  order a router that adds a per-expert bias after its gating function sorts (DeepSeek V3's
  `exp_probs_b`, used by 44 architectures in llama.cpp: DeepSeek, GLM, Kimi, MiniMax, LFM2 MoE,
  Inkling 2, Hy4 and more), nor that of a router with a bias of its own on the logits (gpt-oss) or
  of a model that adds its selection bias to the logits itself (Kolibri-1). Their own check then
  read below its 98% bound and disarmed them after a few tokens: the answer was never wrong, the
  feature simply stopped. They now read each bias, and the gating function between them, off the
  graph's nodes that add them and rank as the router does: on Inkling 2 Mini the fresh-gate control
  went from 84.4% to 99.8%. Routing that masks whole expert groups is still
  ranked without the mask ([expert-prediction.md](docs/expert-prediction.md)). `--predict-log`'s
  warning now uses the gate's 99% bound.
- **A prefill device walks its dense slots in the order the graph finishes its layers.** The order
  was read off the first node carrying each layer's index, while the slots are paced at each layer's
  last node. A graph that computes a later layer's lookups ahead of everything (Hy4 Flash gathers its
  n-gram rows before the token embeddings) put that layer first, and the first device prefill failed
  its reservation. The order now follows each layer's last node ([seam.md](docs/seam.md)).

### Removed

- **The device cache's lookup inside the graph (the host call) is gone, with the CPU-miss threads and the
  background admission that needed it.** `--device-cache-host-call`, `--device-cache-cpu-threads`,
  `--device-cache-async-admit` and `--trial-host-call` are removed, and so is the plan's rule that timed the
  host call across loads; `host_call_tps` and `no_host_call_tps` in a measured-knobs record from an earlier
  build are read past. It gained 5-10% on most CUDA cards but lost 12% on one 24 GB card and 8% on a
  unified-memory laptop, for about 560 lines in the llama.cpp fork branch and the only new ggml core op
  (`GGML_OP_HOST_CALL`). Every lookup is the split per layer again, which already waited for its read-ahead:
  the slot-read race the host call had is gone with it.

### Documentation

- **The first GB10 run is published**
  ([bench-data](docs/bench-data/2026-11-29-gb10-strata/README.md)): the v0.51.0-exp.1 aarch64 CLI
  and CUDA pack against Strata 0.2.23 on one rented GB10 box (DGX Spark class, 128 GB shared memory),
  the same Qwen3.8-Flash-Next Q2_0 file. `--auto` holds the model whole with every layer on the GPU:
  37-40 tok/s and 1,205 tok/s prefill on a 4.7k-token prompt, against Strata's 46-50 and 2,059.
  [comparison.md](docs/comparison.md) gains the GB10 rows (Strata's published DGX Spark figure, and
  pulsar streaming GLM-5.2 and Kimi K3 there), and [platforms.md](docs/platforms.md) no longer
  says the aarch64 CUDA pack was never run.
- **The README is reorganised, in every language.** What runs where (Platforms) and how the engine
  compares with the others come after what it does. The speed table moves near the end, because it
  changes with every release: the rows the release tests measured on 0.50 come first, and the earlier
  releases' rows stay below them until a release test measures them again. The comparison adds
  llama.cpp and Lucebox and a row for where each engine keeps the experts that do not fit in RAM. A
  paragraph sums up the same-machine runs against Strata and Lucebox: ahead on Qwen3.6-35B-A3B, two to
  three times behind on Qwen3.8-Flash-Next. The iOS install line links the TestFlight beta a
  contributor builds from release tags (#235). The coding-agent settings fold into one block, and the
  Trendshift badge is back. The translations also catch up with the
  paragraphs they lacked: running the server as a service, and the Termux build.
- **The 0.50.0 release tests are published**
  ([bench-data](docs/bench-data/2026-11-25-release-0.50/README.md)): 0.47.2 against 0.50.0 on a rented
  12 GB and a 24 GB card, with no regression. Qwen3.6-35B-A3B decodes at 99-102 tok/s with a GPU cache
  on the 12 GB card and at 156 with the whole model on the 24 GB one; Qwen3.8-Flash-Next at 45-51 from
  RAM on the 12 GB card, and at 16-19 streamed from the drive on the 24 GB card with 23 GB of RAM;
  Inkling 2 Mini at 61 with the whole model on the 24 GB card. A "Coming" block lists what open draft pull requests
  measure (#741, #749, #755), marked as not released.
- **[comparison.md](docs/comparison.md) is checked again (2026-11-28).** Strata no longer runs
  DeepSeek V4.1 Flash, spreads three models to the SSD and loads a `.gguf` of your own. Lucebox
  streams DeepSeek V4.1 Flash from the SSD and picks a launch profile from the GPUs it finds. colibri
  reads GGUF through `coli import` and measures the machine in `coli setup`. There is a new
  Qwen3.6-35B-A3B speed table, and a note on Basalt. [platforms.md](docs/platforms.md) and
  [examples/ios](examples/ios/README.md) are updated for 0.50.1 and the TestFlight beta.

### Notes

- Measured on a 16 GB laptop, `--auto`, greedy, two loads per build against 0.50.1: Qwen3.6-35B-A3B
  Q4_K_M, Gemma 4 26B-A4B Q4_0 and OLMoE answer word for word the same, decode 20.7-21.1 tok/s
  against 19.7-20.3, 20.0-20.4 against 19.1-19.7, and 107 against 104. Inkling 2 Mini answers
  differently, as upstream changed its graph (the device prefill's check now agrees on 100% of the
  top tokens, 97% before), at the same speed with the knobs held equal (8.1-8.3 tok/s against
  7.1-8.4).
- The Hexagon fork commit is still carried: upstream's buffer still flushes the session on every
  write and tiles a weight only at graph time. Not yet run on a phone, on an NPU, or on a CUDA or
  Vulkan card.

## [0.50.1] - 2026-11-25

### Fixed
- **A primary button inside a notice is readable again on the web UI and the desktop app.** The rule
  that gives a plain button the page's ink on a tinted notice also caught the primary and danger
  buttons beside it, since it came later at the same weight: their text took the page's ink on their
  own dark fill and could not be read. It showed on Models as an empty dark button where "Go to Chat"
  sits beside a model opened from outside the listed folders, and the same held for Reload in the
  engine settings, Restart under graphics and the download and retry buttons of the first run. The
  rule now leaves primary and danger buttons their own colours, in both themes. Present since 0.39.

## [0.50.0] - 2026-11-25

### Added
- **Plain text completion: `/completion` and `/v1/completions`.** A client written for llama.cpp's
  server, or for OpenAI's legacy completions, got a `404`: only the chat routes were served. Both
  now continue a prompt as written, with no chat template, each in its own shape: llama-server's
  `{content, stop, stop_type, timings, ...}` (streamed as `stop: false` pieces ending in the whole
  object) and OpenAI's `text_completion` (streamed chunks ending in `[DONE]`). The budget, `stream`,
  `stop` and the sampling fields read as on the chat route; a grammar, logprobs, `echo`, `suffix`, a
  prompt of token ids and several prompts are refused rather than ignored. In the engine a turn can be
  raw (`GenerateRequest::raw`): fed as text from an empty context on a session that has chat turns,
  so the chat turn after a completion prefills its conversation again
  ([server-api.md](docs/server-api.md#text-completion-completion-and-v1completions)).
- **Metrics shows the expert cache's own account on every UI.** A field report found its slow decode
  only with `bmoe-cli`: the automatic cache held 5.2 GiB where 10.5 were free, re-read 43 experts per
  token and waited 234 ms per token on the disk. The app's Metrics showed the hit rate and the disk's
  share of a token, not those three. The last answer's account now adds, when the model streams: the
  cache in memory against its budget, the parts read again per token, and the disk wait in ms per
  token, from the `done` event's existing fields, with what each means in the folded list
  ([screens.md](docs/screens.md#metrics)).
- **The sampling penalties as parameters, for a client that sends none** (#715).
  `--presence-penalty`, `--frequency-penalty`, `--repeat-penalty` and `--repeat-last-n`, and the same
  four rows in the Sampling card of Settings, set the penalties a request gets when it names none
  of its own: a client that sends no sampling at all, or only a temperature, now gets the penalty a
  model card recommends (`presence_penalty` 1.5 on Qwen3.6-35B-A3B, a repeat penalty of 1.05 on
  LFM2.5-24B-A2B). A request's own value still wins. The window stays llama.cpp's 64 tokens, the
  prompt's counted; `-1` widens it to the whole context, as `repeat_last_n: -1` already does for a
  request. They act at any temperature and are built into each turn's own chain, so a chat never
  counts the turns of an earlier conversation. Not with speculative drafts, which are checked
  against the model's own most likely token: `validate()` refuses the pair, as it does for `--temp`.
  `/props` and the telemetry header report them beside the other sampling defaults. Unset, nothing
  changes ([server-api.md](docs/server-api.md)). By @pt7777 (#720).

### Fixed
- **Settings no longer calls a graphics pack "Installed" when the engine does not use it.** After the
  app is updated, the pack installed for the earlier release stays on disk, and the engine does not
  load it (a backend module is built against one llama.cpp), so the card goes unused. Settings checked
  only that the pack's files were there and showed it as installed, so a field report spent hours on a
  graphics card that was not in use: only `GET /api/backends` showed the old version. Each pack now says
  whether the engine loads it (`loads`) and the answer names the engine's release (`version`). Settings
  shows the installed pack's version, and a pack from another release says so with an "Install again"
  button, or says to update the app first while the feed is a newer release's. The first run offers
  such a pack as if it were missing ([server-api.md](docs/server-api.md#get-apibackends),
  [desktop-app.md](docs/desktop-app.md#backend-packs)).
- **`--auto` keeps the model file's mapping whenever a graphics card holds part of the model.** A
  field report (Windows, a 6 GB NVIDIA laptop card, driver 572.42) crashed inside the graphics driver
  at every answer, on two engine versions, with `moe-stream` and `release-mmap` both on, and ran clean
  with `release-mmap` off. The cause is not confirmed in the code: the engine releases the mapping
  only once no weight it saw on the host points inside it, and a read by a device's driver is not
  something that check sees. The plan no longer arms `release-mmap` where a card with memory of its
  own holds layers or the expert cache; a device that only computes the prompt, such as a laptop's
  integrated GPU, does not count, since the cores still decode there and that is where the measured
  gain is (+24-46% decode on Windows). A `release-mmap` set by hand is kept
  ([field-reports.md](docs/field-reports.md), [hardware-planning.md](docs/hardware-planning.md),
  [moe-streaming.md](docs/moe-streaming.md)).
- **A device that runs a long prompt faster is no longer refused for a short graph's rate** (#728).
  The compute probe timed the prompt on one real layer 128 tokens wide, while a plan never computes a
  long prompt in graphs narrower than 512, and a mixture-of-experts layer divides a graph's tokens
  over its experts: on a 128-expert top-8 model each expert got 8 tokens there, the batch where a GPU
  still runs its few-token kernel. On an Apple M5 (16 GB) Inkling 2 Mini IQ4_NL measured 0.8x the
  cores 128 wide and 7.9x 512 wide, so `--auto` kept the prompt on the cores: a 1855-token prompt
  prefilled at 19-23 tok/s (85-101 s to the first token), where Metal prefilled it at 100-103 (36-37
  s). The probe now times the layer as wide as the narrowest graph a plan computes a long prompt in,
  the planner's own constant (`PlannerPolicy::ubatch_min`, 512) rather than a number of its own, so
  every rule that weighs a long prompt reads a rate taken in the regime prompts run in, on a phone's
  NPU as on a large card. Inkling 2 Mini on that Mac: prefill 101-103 tok/s, 37 s to the first token,
  with the load 12-20 s longer (the device's arena is set up) and decode 4-30% slower on short
  prompts, by how much memory the Mac has free (the device's slots take part of the expert cache). Qwen3.6-35B-A3B Q4_K_M, which Metal
  already prefilled: the same decisions. The probes take the same time.

### Known limits
- The device's prompt rate is the probe's layer ratio applied to the host's measured prefill rate,
  which overstates a streamed model's device prefill (7.9x probed, 4.5x end to end on Inkling 2 Mini:
  the probe does not count the experts' transfer to the device). Weighing a device against the expert
  cache it takes on the prefill rates loads measure is the follow-up (#729).
- The probe's prompt graph is four times wider than before: same time on the Mac (+0.1 s); its
  time and memory on a phone are not measured yet.

## [0.49.0] - 2026-11-24

### Fixed
- **Thinking on the phones follows the setting again** (#721). A conversation's message
  (`POST /api/conversations/<id>/messages` and `/edit`) that did not say whether to think was sent
  with thinking off, whatever the Thinking setting said. The web UI and the desktop app send `think`
  with every message, so they reasoned; the Android and iOS apps take it from Settings and send none,
  so no model reasoned there since 0.39. A message that leaves `think` out now follows the setting,
  which stays off until the person turns it on, and one that names it still wins. A scheduled task
  follows the setting too, where it was always sent with thinking off
  ([server-api.md](docs/server-api.md)).
- **On a GPU that shares the host's memory, the first load times a prompt as wide as one runs, and
  every later plan decides by the same measurement** (#714). The load that compares a model's answers
  on the device with the cores' also times the two sides, and it timed the prompt on the 64-token graph
  the answers are compared on. A GPU's cost per token keeps falling as a graph widens and the cores'
  does not, so that width ranks them the other way round from a real prompt: one integrated GPU ran a
  prompt at 0.56x its cores' rate 64 tokens wide and 1.42x 512 wide. Its first load sent the model to
  the cores in two loads of three (the third kept the device only because the cores' reference was
  still cold), and the next plan, which priced the prompt on the probes' matmul instead, sent it back.
  The prompt is now timed on each side by climbing the widths from the comparison's, doubling, towards
  the session's own graph width (`answer_prompt_widths`), and the climb stops once the side ahead is not
  losing ground by more than the margin (`prompt_ranking_settled`); the reference on the cores is
  widened only as the climb reaches a width. Both sides' prompt rates are recorded beside their decode
  rates (`shared_device_prompt_tps`, `no_shared_device_prompt_tps`); a plan made on them weighs a
  request by the rule the load decided by, now one function for both (`bmoe/serving_side.h`). A record
  from an earlier engine has no prompt rates and is planned as before. On that laptop (on battery):
  an 8B MoE model climbed to 256 tokens and kept the GPU, serving a 468-token prompt at 155 tok/s where
  0.47.2 sent it to the cores at 62; a 4B dense model the GPU leads from the start stopped at 128 and
  kept the GPU as before. The check costs 14-16 s more on a model's first load on that machine (a
  timing at the session's whole width cost the dense model 28 s), once per model and machine
  ([hardware-planning.md](docs/hardware-planning.md#a-model-held-in-memory-on-a-device-that-shares-it),
  [measured-planning.md](docs/measured-planning.md)).
- **A model the plan moves onto a GPU that shares the host's memory opens on the cores where the GPU
  cannot allocate it, instead of ending the load.** Sharing the host's memory does not mean a device
  may allocate all of it: on a 16 GB laptop the integrated GPU's driver allowed 7.8 GiB, and a 9.3 GiB
  Qwen3.6-35B the plan held whole there failed with `ErrorOutOfDeviceMemory`; the CLI exited, nothing
  was recorded, and every load failed the same way. Only a model the plan streams, tried whole on the
  device, had the cores (its stream) behind it. Now every move of a whole model onto such a device
  carries the same configuration on the cores as its other part (`RunConfig::fallback`, set by
  `back_with_cores`; `held_on_cores` is the one definition the plan and the session share), so every
  front-end opens the cores in the same load. The failure is kept with what the device reported free
  (`shared_device_unviable_free_mib`), and the device is named again only once it reports more than
  that by `PlannerPolicy::shared_device_regrowth` (10%). On that laptop the first load served from the
  cores at 8.5 tok/s after a 12 s failed attempt, and the next load planned the cores at once (6.6 s
  to load).
  `validate()` now accepts a fallback behind any device placement, not only one whose answers are
  compared ([hardware-planning.md](docs/hardware-planning.md#a-model-held-in-memory-on-a-device-that-shares-it),
  [measured-planning.md](docs/measured-planning.md), [telemetry.md](docs/telemetry.md)).
- **The cache ceiling holds under `--auto` too** (#697). `--cache-ceil-mb` bounded only a cache the
  engine sized at load (`--cache-mb auto`); a plan turns the cache into a fixed size, which that
  ceiling never sees, so `--auto --cache-ceil-mb 512` still ran with a 3280 MiB cache. The plan now
  sizes its cache under the person's ceiling: the ledger charges it as held, the memory past it stays
  free, and the plan says the ceiling held it (`cache-ceil-mb`). A ceiling above the cache the plan
  would pick changes nothing; one under the token cycle leaves the cache off, as the floor does,
  saying the ceiling is why and without offering a shorter context. A `--cache-mb` the person pinned
  is not a cache the plan sizes, so the ceiling leaves it whole and the plan claims no bound
  ([settings.md](docs/settings.md), [hardware-planning.md](docs/hardware-planning.md)).
- **A cache the ranking turned off stays off, instead of being sized from the whole budget.** The
  allocation ranks the expert cache against the dense groups a token reads whole. Where those
  groups took the budget and less than one token cycle was left at the cache's turn, the ranking
  left the cache off, and the bound that follows then read "no size from the ranking" as "this
  lane was never priced" and gave the cache everything left after the dense reservation. Where the
  run's dense mode reserves nothing ahead of the ranking (a mapped or warmed dense set) that is the
  whole budget: the plan held the dense groups and a cache of the same memory, 5480 MiB against a
  2752 MiB budget in the test that now pins it, with a `cache-off` and a `cache-unpriced` note on
  the same plan. The cache now has what the ranking left, and under one token cycle it is off;
  the experts still stream, as on any plan whose cache does not reach the floor. A locked or offered
  cache also keeps what being locked or offered raises the ceiling by; where that carries it past one
  token cycle the cache is on, and the plan says so (`cache-raised`) instead of calling it off.
- **A context refused for another reason no longer costs the device expert cache.** Where llama.cpp
  refuses a context the session asks again: with a smaller device cache, then with the V cache at
  f16 (a quantized one needs flash attention), then with a narrower graph. The three were tried in
  that order with everything kept from the one before, so on a backend that refuses a quantized V
  cache the device cache was first cut a quarter at a time down to one token cycle, the context
  then opened with V at f16 and that cache, and the session kept reporting the planned size: the
  log, the run's metadata and the figures the next plan is priced from all named a cache the run
  never held. A refused width did the same. Each remedy is now asked for with the cache as planned
  first; where the cache was in the way as well, it ends at the largest size that opens beside the
  remedy rather than at its floor; a narrower graph no longer leaves V at f16 where the quantized
  one opens; and what opened is what the session records. The capture context's settled width and
  V type are also where the second creation, which arms the cache, starts from, instead of asking
  again for what was just refused. The order is one module (`core/src/engine/context_fallback`)
  with its own test (`context_fallback`).
- **A load never opens with another model's plan** (#718). The server builds its configuration in
  layers (defaults, the plan, the person's settings, the launch flags), and the plan layer was
  replaced only when a plan succeeded. A plan that failed, or a load with Auto off after switching
  model, opened the new model with the old one's layer counts, tensor overrides, device split, cache
  budget and prefill device. The plan layer now belongs to the model it was made for: it is in the
  configuration only while the settings name that model, with Auto on or off, and a load whose plan
  fails drops it ([server-api.md](docs/server-api.md#post-apiplanapply)).

### Documentation
- **A decision tree of the whole engine, held to the code** ([decision-tree.md](docs/decision-tree.md)).
  It has 206 nodes in six phases, from the command line and the server's settings layers through the
  planner's rules and the model's opening to one request and one MoE layer of one token. Each node
  quotes the condition the code tests and names its file. A `// dt:<id>` comment marks the line above
  each branch in the code. `scripts/decision-tree.py`:
  - `check` fails when a node and its branch drift apart, and CI runs it on every pull request;
  - `render` draws the graphs from the nodes;
  - `tree` prints the tree as text;
  - `touched` names the nodes a diff changes, as a graph to paste into the PR.

  The PR template asks for those nodes, and AGENTS.md makes it hard rule 8. The markers are
  comments only: no behaviour changes.

## [0.48.0] - 2026-11-23

### Added
- **A system prompt of your own, per conversation, on every UI** (#625). A button in the
  conversation's header (on a new chat too) opens a field for the instructions the model reads before
  the conversation, as llama.cpp's web UI has: without a folder they are the whole system prompt, with
  one they follow the agent's lines. Below it, what the model reads exactly as sent and the tokens it
  takes. On the API it is the conversation's `system` (POST and PATCH `/api/conversations`, at most
  8 KiB), and `GET /api/conversations/<id>/system` answers the prompt as sent with the person's part
  as `own`. The web UI and desktop app, Android and iOS.

- **Advanced settings are back** (web, Android, iOS alike): below the group cards, one folded
  section holds every other setting a client may set, the ones the plan usually decides, cut into
  the same groups in the same order: which devices run the prompt and the answer (the prefill
  device, the compute devices and backends, layers per device), the caches, the reads, and the
  experimental and debug options, each of those marked as such. Since 0.39 these were flags of the
  command line only. Each row still appears once on the page: a value the person set stays in
  "Set by you", and a link from the Plan screen to one of these rows now lands on it
  ([screens.md](docs/screens.md)).

### Changed
- **Every llama.cpp tensor name is read in `tensor_names` again.** The router hook recognised the
  memory modules' state (`cache_k_l<il>`, `cache_r_l<il>`, ...) by a prefix match of its own and built a
  block's trace label by hand; both are now `tensor_names::is_state_tensor` and `block_label`, with
  tests. The half-precision gate kernel and its row conversion moved into `gate_gemv` beside the float
  and int8 ones, so the router hook carries no instruction-set branch, and the streamer's spin count,
  pin slack, the device probe's matmul shape and the cache brake's cap are named constants. No
  behaviour changes; the gates are unchanged.

### Fixed
- **A model held whole in memory shows its figures like a streamed one.** With streaming off (a
  dense model, `--moe-stream` off, or a plan that keeps the model resident) the Android Metrics card
  stopped after the answer speed: the prompt's speed, the time to the first word, where a token's
  time went, CPU and the guesses kept were all left out behind an "mmap baseline" note. It now shows
  every figure the run has and leaves out only the disk and cache ones, saying why in the same words
  as the web UI and iOS. The engine's summary also gave such a run no compute time
  (`compute_s_tok` was `0`, though each token event already counted its whole wall as compute), so
  every UI split its tokens' time as "other 100%"; it now reads "computing 100%"
  ([telemetry.md](docs/telemetry.md), [screens.md](docs/screens.md)).
- **Settings with streaming off are no longer reported invalid.** With Expert streaming off, the
  settings read "Overlap I/O needs Expert streaming" and "Copy command" carried `--overlap`, which
  the CLI refuses, though the load itself worked: it drops the knobs that only act on a stream,
  overlap among them (the server turns it on by default). `GET /api/config` now judges the settings,
  and writes the command, as a load opens them ([server-api.md](docs/server-api.md)).
- **A chat without a folder is plain chat again.** A conversation with no workspace still got the
  agent's system prompt ("You are a coding agent…", the mode, the skills, "end with what you did and
  what is left") and the skill tool: a model spent its thinking on an agent it could not be and closed
  every answer with a work report. It now gets the person's messages alone, no system prompt and no
  tools, as llama.cpp's web UI sends; the agent prompt and tools come with a folder, as before.
- **A new chat no longer pulls the whole KV cache back into memory.** Every drop of the target
  context (a new chat whose prefix nothing stands in for, a rollback with no checkpoint, perplexity,
  a decision, a discarded capture or warm-up) went through `llama_memory_clear(..., true)`, which
  memsets every KV buffer. The positions a conversation never reached hold the zero pages of
  llama.cpp's clear at allocation, which a kernel with compressed memory keeps at almost no cost,
  and the memset faulted all of them back in at once, as the new chat arrived: 1.1 GiB on a 24 GB
  phone at a 110k context. The drop now forgets the cells and leaves the buffers alone: a free cell
  is masked out of attention, and the graph zeroes a recurrent state without a source before
  reading it. With a prefill device too (Metal under `--auto` on a Mac or an iPhone), where the
  clear cost twice, the moved state and llama.cpp's own buffers, faulted back in after they had been
  handed back; the reservation decode at load no longer zeroes either. New gate G29: a new chat
  after a longer conversation == the same chat in a fresh session, resident, streamed and with a
  prefill device, and perplexity after it == in a fresh session, bit for bit
  ([session.md](docs/session.md#independent-prompts-vs-multi-turn-chat)). By @pt7777 (#711).

### Removed
- **Levers nothing read any more.** `--dense-on-device` (the session never read it, and the plan
  refused it whenever it was set), the device cache CPU share's side timed across loads
  (`--trial-cpu-share` and the `cpu_share_tps` / `no_cpu_share_tps` rates in the measured record:
  the plan has left the share to the person since 0.44.1, and nothing read those rates; a record that
  still carries them is read as before, the keys skipped), `hottest_experts()`, the streamer's
  `cache_pin_refused_bytes` / `dense_pin_refused_bytes` statistics (the log still says how much was
  refused), an unused mapping query of the dense policy, and the server's `BMOE_HAVE_PLANNER` switch,
  which every build defined. Six one-off benchmark scripts nothing referenced are gone from
  `scripts/`, and `bench-warmonly.sh` moved beside the data it produced
  (`docs/bench-data/2026-07-14-warmup/`). No plan or output changes.

### Documentation
- **The planning docs say what the planner arms today.** `hardware-planning.md` no longer calls the
  device expert cache and the prefill device "not armed yet", its architecture diagram drops the
  `[NOT ACTIVE]` box and the "stock submodule" (the pin is upstream plus one commit), and its table
  of unused llama.cpp levers marks both as in and the device cache's CPU share as the person's
  setting. `measured-planning.md` names the replay the plan uses (`replay_cache`, under the run's own
  eviction policy). `roadmap.md` says the cache-policy question was reopened below the token cycle,
  where decayed-frequency eviction shipped as the default. `bench-data/README.md` lists the seven
  folders it was missing, `architecture.md` names the server's newer files, and `AGENTS.md` says the
  server passes its environment to the programs it starts.

## [0.47.2] - 2026-11-21

### Fixed
- **A value can be typed in the Android and iOS settings again.** 0.47.1 saved a typed value once
  typing paused for 400 ms, and the field is rebuilt from the saved value: "0" on the way to "0.5"
  was saved and put back while the person was still typing, so a number could not be written. The
  apps no longer save on a pause. A check beside the field saves the value, shown while the text
  differs from the saved one; Done/Return and leaving the field still save it. The web form is
  unchanged ([screens.md](docs/screens.md)).

## [0.47.1] - 2026-11-21

### Changed
- **Settings offer every setting that changes the answer** (web, Android, iOS alike): Top-k, Top-p
  and Drop cold experts join Temperature, the context's precision and the active experts. The
  rule is the group's, in one place (`param_group_shapes_answer`): a Sampling or Quality trades row
  at the advanced level is in the form, since the plan never sets one. The seed, experimental and
  debug rows stay flags of the command line ([screens.md](docs/screens.md)).

### Fixed
- **The CUDA packs are built again** (Linux x86_64, Linux ARM64, Windows). v0.47.0 was published
  without them: the llama.cpp it moved to includes `nvml.h` in its CUDA backend, and the toolkit the
  release workflow fetches from NVIDIA's redistributable archives carried no NVML header, so all
  three builds failed at compile time and the release went out with Vulkan only. The fetch now takes
  `cuda_nvml_dev` as well; nothing else in the pack changes, since the backend opens the driver's
  NVML at run time. The pull-request CI built no CUDA module, which is why the bump passed it: a
  pull request that moves the llama.cpp submodule or the toolkit fetch now builds the GPU modules too.
- **A native build in Termux compiles, and pins the dense set where the phone has the store, as the
  APK does.** Termux's toolchain targets API 24, and its headers mark `AHardwareBuffer_*`, the API 26
  store behind `--dense-weights pinned`, unavailable below that: `platform_io.cpp` stopped the build
  with five errors, and with `BMOE_BUILD_TOOLS` so did `bmoe-iobench` and `bmoe-membench`. The calls
  are now bound weakly, and `platform_io.cpp` asks the device in one place (`__builtin_available`).
  From API 26 a Termux build pins, and the plan chooses it there as it does in the APK
  ([android-memory.md](docs/android-memory.md#the-dma-buf-exception-and-what-it-does-not-solve));
  `--dense-weights anon` keeps the dense set in ordinary memory. Below API 26 the store reads as
  absent, as on a platform without one. `-Werror=unguarded-availability` makes a call outside that
  check a build error, and a build whose minimum is 26 or more, as the APK's 29, folds the check to
  true. The Termux build line is in the README. By @pt7777 (#659).
- **An integrated GPU reached through OpenCL is known to share the host's memory, the same on every
  load.** ggml's OpenCL backend reports every device as a discrete GPU, so the plan measured it: an
  allocation on the device, against the host's available memory. On a 12 GB phone that figure moves
  while the system reclaims, and the same GPU read as memory of its own on one load in four. That
  load applied the capacity fitter's placement of the output head on it, and with a layer on a
  device the NPU prefill (2.5x the CPU on a prompt) was ruled out. The probe now asks each API that
  does not report it whether the device shares the host's memory, the way it already asked Metal:
  OpenCL's `CL_DEVICE_HOST_UNIFIED_MEMORY`, read through the library the backend loaded. A discrete
  card through OpenCL answers no and is planned as before; Vulkan, CUDA and SYCL already reported it
  ([hardware-planning.md](docs/hardware-planning.md)).
- **`--auto` narrows the graph down to its floor from any context, not only from a power of two
  times it.** The width is halved from the context while its compute buffers are past their share
  of memory, and the halving stopped where the next half would fall under the floor (512 tokens):
  from a 4092-token context that is 1023, with its buffers still past the share. It now takes the
  floor there. Inkling 2 Mini at a 4092-token context projects 1662 MiB of buffers at 1023 tokens
  (Qwen3.6-35B 495), and on a 12 GB phone that gave 3.4 GiB to the process no expert cache was left;
  at 512 the buffers are about half. Not yet run on the phone. Every context that is a power of two times the floor (all 68 plan records on file, 2048 and
  16384) is narrowed exactly as before ([hardware-planning.md](docs/hardware-planning.md)).
- **An answer with thinking off no longer ends in the template's closing marker.** Where a template
  ignores `enable_thinking`, the engine opens the answer in the prompt, and it then showed the raw
  stream without llama.cpp's parser, so a format that closes each block with a marker the vocabulary
  does not stop on left it in the text: Inkling 2 Mini answered `Ciao! Come posso aiutarti
  oggi?<|end_message|>`. Such a turn is now parsed like any other, with the opening handed to the
  parser as llama.cpp does for a continued message. Qwen3.6-35B, Gemma 4 E4B and SmolVLM answer the
  same text as before with thinking on and off ([session.md](docs/session.md)).
- **A value typed in the Android or iOS settings is saved without pressing Done**: it is saved once
  typing pauses, as on the web. Before, only Done or leaving the field saved it, and tapping beside
  the field or going back keeps the focus there, so the value was lost.
- **The Android composer gives the words the whole width**: the prompt takes the sheet's full width
  and the + and Send (or Stop) sit on a line under it, as on the web and iOS. Beside it they, and the
  clear button that appeared once something was typed, left a phone's prompt about a third of the
  screen. The clear button is gone; neither other composer has one.

## [0.47.0] - 2026-11-21

### Added
- **Models that run a core of their blocks more than once per token stream, on the CPU and through
  a prefill device**: Inkling 2 Mini (`inkling2_loop`, 26B, 24 blocks run as 48 layers), in the
  `ggml-org` conversion llama.cpp loads. Nothing names the model: the engine reads off the graph
  which block's weights each layer computes from and the order the layers run in
  ([seam.md](docs/seam.md)). Streamed and resident output are the same text on the real file; a
  fourth tiny model is its byte-identity gate in CI. On a 16 GB laptop, CPU only, the 17.6 GB
  IQ4_NL file decodes at 10.7-11.9 tok/s under `--auto` against 6.1-7.9 with streaming off. Not
  run on a graphics card or a phone yet, and not in the app's catalog.
- **`--no-overlap`**, the off switch of the overlap row, so a server whose default is on can be
  turned off by flag like any other switch ([settings.md](docs/settings.md)). By @pt7777.
- **The CUDA pack for Linux on ARM64**: DGX Spark (GB10) and Grace machines get the NVIDIA backend,
  where the aarch64 archive had Vulkan alone.

### Changed
- **llama.cpp moves to upstream `29b52d3`** (2026-11-20, 386 commits past `b12214`), with the
  fork's two commits carried over unchanged on `bmoe/expert-ready-hook-2011`. On a 16 GB laptop
  the three benchmark models decode as before (Qwen3.6-35B 15.3 tok/s on a first load and 17.2-18.4
  on its record, Gemma 26B 16.6-17.4, Gemma E4B 38.5). A Qwen3.5 `json_object` request with `tools: auto` is no longer refused where
  upstream now builds its grammar ([server-api.md](docs/server-api.md)).
- **`--auto` counts a token's demand over the layers the graph runs, not the blocks the file
  carries** ([hardware-planning.md](docs/hardware-planning.md)). The two are one number on every
  model before the looped one, whose plans do not change. On Inkling 2 Mini the plan priced half
  the token: 35 ms predicted against 94 measured, 75 now, and a cache floor of 941 MiB against the
  1883 a token routes through.
- **A model's hit curve is read from its routing record in half the time.** Every `--auto` plan of
  a model with a record replays the record through the cache at 64 sizes. Measured on a desktop
  core, the three archived records (64-128 decoded tokens): 36-271 ms a curve before, 15-139 ms
  now, with every point and every replay count unchanged. Two things: an entry that moves in the
  replay's order keeps its node instead of being freed and allocated again, and the curve stops
  replaying at the first size nothing was evicted at, since a larger budget replays the same (25
  to 33 of the 64 sizes on those records). The comment that called a replay "well under a
  millisecond" is corrected to what it measures.
- **`--auto` turns the server's default overlap off where layers sit on a device without an expert
  cache there.** Overlap takes llama.cpp's offload of host-held weights in a wide graph away
  (`offloads_wide_matmuls`), so with some layers placed and the rest on the host every host-held
  weight of a prompt ran on the cores. On a laptop with a discrete GPU and 25 of 41 layers placed
  that cost 2.1x of the prefill on a 2.7k-token prompt and 4.5x on a 20.7k one, and bought no
  decode. The plan cannot have seen it: the trial needs every layer on the host. Now the plan turns
  a front-end's default off there with a `[derived]` line that says why; a caller who set `--overlap`
  keeps it, and the plan line says the prompts stay on the cores (#645,
  [hardware-planning.md](docs/hardware-planning.md#two-stages-one-composer)). By @pt7777.
- **The GPU packs have code for the GPUs llama.cpp's own release covers, no longer a list of ours.**
  The HIP pack now builds llama.cpp's Linux ROCm target list (23 targets, was 8), which adds the
  integrated GPUs of the Ryzen mini PCs and laptops (780M, Strix Point, Strix Halo) and RDNA 1; the
  CUDA pack builds ggml's default architecture list with CUDA 12.9, which adds GB10 (sm_121) and,
  as code compiled at first start, Maxwell, Pascal and Volta. `scripts/check-gpu-targets.py` fails CI
  when either drifts from the pinned llama.cpp.
- **A release builds the GPU modules once per llama.cpp version, beside the archives instead of
  before them.** The CUDA and HIP modules build in `.github/workflows/gpu-modules.yml`, kept in the
  Actions cache by main and restored by a release that did not move the submodule; every archive
  used to wait for the HIP module (65 min) and the x86_64 ones then built CUDA too (70-80 min), 2 h
  25 min for 0.44.0.
- **Where a model held in memory can run on a GPU that shares the host's memory, the first load
  decides which of the two runs it, on the model itself.** The plan used to choose from probes of a
  part of a model (one layer's matrices), and they do not say which side decodes the whole of it
  faster: on a laptop with integrated graphics they read the cores 74% ahead of a GPU that decoded
  a 21 GB model at more than twice the cores' rate, and the model was kept on the cores. The load
  that opens a model on such a device already decodes it there and on the cores, to compare their
  answers before it serves; it now times the two as it does (a token alone, and a graph as wide as
  a prompt), keeps the side a request is shorter on, reopening on the cores where they are faster
  by the 10% margin, and records both rates, so every later plan opens the faster side at once. On
  a 16 GB unified-memory laptop with a 4.3 GiB model: 3.4 s on the first load, 37.6 tok/s on the
  GPU against 23.9 on the cores, and the rate read for the side that served was the rate the
  answer decoded at. New parameter `--trial-answer-mix`, set by the plan
  ([hardware-planning.md](docs/hardware-planning.md#a-model-held-in-memory-on-a-device-that-shares-it)).
  A model that is streamed is not affected: this is for models the plan holds whole in memory.
- **A model the plan streams is tried whole on a GPU that shares the host's memory, where the GPU
  can hold it, and the first load keeps the faster.** On a laptop with 31 GB and integrated
  graphics, a published benchmark of 0.46.0 measured a 21 GB model at 12 tok/s where llama.cpp with
  every layer on the same GPU decoded 40: the model fit, but not beside the room that machine asks
  to be left, so the plan streamed it with an 18.6 GiB cache and decoded on the cores. Now, where
  the whole model and its compute buffer stay inside what the streaming plan itself may hold, the
  load opens the model on the device, times it there and on the cores (above), and keeps the device
  unless the cores are faster by the margin; where the device does not keep it, the session reopens
  as the streaming plan (`RunConfig::fallback`), which is otherwise unchanged. A model larger than
  what the process may hold streams as before. The plan shows both parts (`held-whole`). The rule
  is tested on a machine of that shape in `planner_test` and the reopening on a real session in the
  gates (G28d); it was not run on that laptop ([field-reports.md](docs/field-reports.md)).

### Fixed
- **A backend pack is loaded only by the release it was built for** (#660). Packs live in the data
  folder, which outlives an update and an uninstall, and the server loaded every pack folder it
  found. A graphics backend built against an earlier llama.cpp can load and then compute the wrong
  thing or end the server at its first graph. Now a pack another release left is not loaded: the
  log names it, `GET /api/backends` lists it with `loaded: false`, and installing it again replaces
  it. The feed's packs are not installed into an older server either (`409`,
  `version_mismatch`): the update comes first. A folder put under `<data>/backends/` by hand, with
  no `pack.json`, is loaded as before ([desktop-app.md](docs/desktop-app.md)).
- **A model with a sliding window and a recurrent state reuses its context checkpoints.** Its
  memory reports the recurrent state's one position as its minimum, which the checkpoint rule read
  as a window that no longer covered the prefix, so no checkpoint was ever restored and every turn
  read the conversation again. Judged now as llama.cpp's server judges it. No model before Inkling
  2 has both.
- **On Windows, the programs start from a folder whose name is not ASCII** (#677). `bmoe-cli` and
  `bmoe-server` ended at start (exception `0xc0000409` in `ucrtbase.dll`, no output) when the
  release sat under such a folder on a system whose code page can spell it, a Japanese folder on a
  Japanese Windows. The engine asked the system for its own path in the narrow form, which answers
  in the code page's bytes, and listed the backends beside itself reading those bytes as UTF-8,
  which throws. The path is now asked for in wide characters and carried as UTF-8, the child a
  device probe runs is started the same way, and the three executables declare UTF-8 as their code
  page (Windows 10 1903 and later), so their arguments and the paths llama.cpp opens are UTF-8 too.
  A test runs the CLI from a folder named in Japanese and accented Latin on every platform.
- **A model larger than a container's memory limit is no longer killed while it loads behind a
  device expert cache.** Since 0.45.1 the plan copies the experts into the device's own host memory
  wherever the copy takes the place of their pages in the file's mapping. The engine made the whole
  copy first and handed the pages back afterwards, and pages only unmapped are still the system's
  cache, counted against a container's limit until the kernel reclaims them. On a rented 8 GB card
  under a 42.5 GiB limit, Qwen3.8-Flash-Next Q2_0 (62 GiB, 32.4 GiB of experts) was killed about
  7 GiB into the copy on every load, with a log that ends after the first context's graph and no
  message; 0.42.0 to 0.44.1, which refused the copy there, loaded. Now each tensor's pages are
  handed back as its copy is made, from the mapping and from the file cache: six loads of six, a
  peak of 37.4 GiB, the copy made in 8 s, decode 24.0 / 20.8 tok/s where 0.42.0 without the copy
  did 19.2 / 17.1. And a copy larger than the system can give is no longer handed to the backend to
  allocate as pinned memory: the cache uploads from the mapping instead, and the log says so
  ([field-reports.md](docs/field-reports.md)). (#826)
- **A read of an expert that fails ends the run in every read mode** (the serial path, which is
  the default). Without `--overlap` a failed read (a storage error, a shard cut
  short, a drive removed) returned to a caller that dropped the result: the entry was already
  counted resident, the layer's matmul ran on a slice nobody had read, the answer was reported as a
  success, and the entry was served as a hit on later tokens until it was evicted. Only the overlap
  path stopped the run. The serial path now sets the same sticky failure, the session reports
  "expert stream I/O failed" in both modes, and a failed read of a row-gathered table ends the run
  the same way instead of only counting an error. A new gate (`expert_read_failure`) refuses the
  reads of a real session over the fixture and fails if any mode answers.
- **No device expert cache where the first block is still on the host.** llama.cpp counts
  `n_layer + 1` slots, the output last, and fills the devices from the top, so a placement of
  exactly `n_layer` leaves block 0 on the host, dense part and all. The device tier took that
  count as "every layer's dense part is on the device" and armed the cache, which that block then
  crossed to on every token; the graph-width rule already called the same placement short.
- **The projector follows the model onto the device where the whole model fits one.** The planner
  prices it on the device for any placement with layers there, `-1` (every layer) included, and
  the fitter reserves its room; the session asked for `n_gpu_layers > 0` and loaded it on the
  cores in exactly that case.
- **A context suggestion that would not bring the cache back is no longer made.** Where a cache
  falls under one token cycle the plan may name a shorter `--ctx-size` that would clear the floor;
  when the arithmetic asked for fewer than 512 tokens it named 512 anyway, which frees less than
  the cache is short of.
- **A route-trace CSV with an expert id past the model's experts is refused** instead of being
  replayed: the replay indexes its tables by layer and id, and such a row wrote past them. The
  native format already refused it; an id past 32 bits is refused too, not wrapped.
- **A prefill device the plan arms no longer costs the cache the wide graph's buffers.** Once such
  a device is armed the graph is held to the device's bound (8192 tokens), but the ledger had been
  made before that, at the width the plan had chosen for the host: on a long context the wide
  graph's compute buffers stayed charged, on the host and again as the device's own row, and the
  expert cache was sized under them. With a 32768-token context and a graph of 16 KiB a token the
  ledger charged 512 MiB of buffers where the bounded graph takes 128, and the cache was 384 MiB
  smaller than with the same device named by `--prefill-device`. The device is now weighed, and
  the ledger made, with the graph it will run; a test pins that both ways of arming it give the
  same ledger. Nothing changes where the context is no wider than the bound, or `--ubatch` is set.
- **A plan no longer says "not even the dense weights fit" when they do** (#664). The regime weighed
  the dense set with the embedding tables in it, and a table the graph gathers by row is one the run
  can always leave mapped: on a phone where the process may hold about 17 GiB, Qwen3.8-Flash-Next's
  per-layer n-gram table alone is larger than that, so the plan's headline and its regime note said
  the dense weights did not fit while the 4.5 GiB the run holds did. The regime now weighs what the
  run has to hold: the dense set less the tables, as the host figure counts them with a placement or
  without one (`Placement::host_table_bytes`); a `dense-mapped` list
  the caller pinned leaves them out only where it names every table. The regime note says how much
  it left out. The regime's verdict and its words change, not the cache or the dense policy: the
  regime gates neither for a model that streams.
- **With layers on a card, the host's share of the model is counted where llama.cpp puts it.** The
  capacity fitter's placement took the dense set's share by layer count, and llama.cpp does not
  divide it that way: the embedding tables (the input layer) never leave the host, and the output
  takes the first device slot before any block. So with every slot on a card a 27 GB per-layer
  table the host holds was counted as none; with a split, part of a table the run leaves mapped was
  charged to the ledger and taken from the cache; and one block too many was read as the device's,
  its experts missing from the host's. The host figure now adds up the parts as llama.cpp assigns
  them (`layer_slots`, `host_dense_of`, one rule the planner's device split and the layers it brings
  home read too), and the tables the run leaves mapped come out of the dense reservation with a
  placement as without one. Simulated (`bmoe-planlab simulate`), a 4 GB card beside 32 GB of RAM
  with Qwen3.8-Flash-Next Q2_0 (23 of 49 slots on the card) charged 16.1 GB of dense for 1.5 GB held:
  its cache goes from 10.1 to 25.9 GB, the decode estimate from 13.7 to 15.9 tok/s. With DeepSeek
  V4.1 split on a 12 GB card the dense blocks left on the host (3.4 GB) were charged nowhere while the
  run copied them; they are now.
- **Whether a model fits whole no longer counts a table the run leaves mapped.** The question is
  asked of what the run has to hold, with a card or without one: a model held whole beside its
  per-layer table no longer streams for the table's sake. Without a card this was the rule's only
  answer (a 64 GB Mac streamed Flash-Next Q2_0, simulated 10.6 tok/s, and now holds it, 11.1); with
  every layer on a card it was already the answer, by the arithmetic above counting the table as
  none, and that answer is what kept the copy of the experts the cards read from (two 16 GB cards:
  32.6 tok/s measured). A table llama.cpp reads whole at load is one small enough to, which the
  margin below the budget covers.
- **A prefill device gives the CPU's unused compute reservation back again** (since the llama.cpp
  bump of #278, #657). After moving the layer weights to the device, the session asks llama.cpp to
  reserve its compute buffers again, so the CPU keeps only what its own graphs need instead of a
  reservation for the widest graph with every weight on the CPU, which it never runs. It asked by
  toggling `llama_set_causal_attn`, and upstream #28751 stopped re-reserving on that: the second
  reservation silently never happened, with every output unchanged. The request now has one module
  (`core/src/engine/compute_reservation`), made through a setter llama.cpp still re-reserves on,
  and a gate (`compute_reservation`) that fails if a bump changes that. Measured on a 16 GB
  Apple-silicon laptop with a streamed MoE model at ubatch 1024: the CPU's compute buffer goes from
  651 to 149 MiB, about 500 MiB back to the expert cache and the system; the gap grows with the
  ubatch.
- **`GET /health` answers without the API key, as llama-server's does.** With `--api-key` set it
  answered 401, so a supervisor, a start script or a load balancer that asks it before it holds the
  key read a ready server as down. `GET` and `HEAD` on `/health` and `/v1/health` now skip the key
  check; sub-paths, writes and every other route keep it, and the host and origin rules still run
  first ([server-api.md](docs/server-api.md)). By @pt7777 (#630).
- **The desktop app starts with "Serve on network" on** (since the app shipped, #644). Serving on
  the network puts a key on every engine route, and the app asked `/api/info` to learn that the
  server it had started was up, before it holds the key: the answer was a refusal, and after 90 s
  the app said "The engine's server did not start" over a server that was running. It now asks
  `/health`, the one route that needs no key, and takes any answer as a running server
  ([desktop-app.md](docs/desktop-app.md)).

## [0.46.1] - 2026-11-19

### Fixed
- **Qwen3.6-35B-A3B downloads from the catalog again** (since 2026-11-08, on every release, #663, #665).
  The catalog named its file on the repository's `main` branch, where a new conversion was uploaded
  (20,542,732,576 bytes instead of 20,419,565,568, another SHA-256), so every download was refused
  at the end: "downloaded size does not match the catalog". Every catalog file is now named at the
  commit its size and SHA-256 were taken from (`resolve/<commit>/`), each checked against the
  repository, and `bmoe_server_test` fails a row that names a branch or carries no SHA-256. Qwen3.6
  stays the file the published numbers were measured on ([field-reports.md](docs/field-reports.md)).

## [0.46.0] - 2026-11-18

Everything in 0.45.1, which stayed a pre-release, and the fix below.

### Fixed
- **The settings open again on every UI** (since 0.44.1, #651). The parameter behind the check of a
  device's answers (`--trial-device-answer`) is text but was declared with the table's default
  type, a number, so its empty value went into `GET /api/params` and `GET /api/config` bare
  (`"default":}`). Neither answer was JSON, and every settings form, on the desktop app, the web UI
  and the phones, said "the server's answer to api/params is not JSON", on any platform and with
  any model. The row is now text, and the parameter-table test fails any number or on/off row whose
  value is not of its type ([field-reports.md](docs/field-reports.md)).

## [0.45.1] - 2026-11-18

### Fixed
- **A model that fills a card with memory of its own loads again** (since 0.42.0). Where the whole
  model fits, the capacity fitter leaves llama.cpp's "every layer" (`n_gpu_layers = -1`), and the
  graph-width rules read it as no layer on a device: the device's bound on a pass did not apply and
  the graph went as wide as the context. On a 24 GB card, Qwen3.6-35B-A3B Q4_K_M at a 16384 context
  asked 3.8 GiB of compute buffers more than the card had, the context could not be made and
  `bmoe-server` stayed up with no model and nothing in its log; a context past 8192 tokens, as an
  agent client asks, is what it took. Every rule now reads -1 as every layer (the projector's room
  and the card's spare memory with it), so the graph is held to the device's bound and the model
  loads in 22 s and decodes at 151 tok/s. Machines whose devices share the host's memory (phones,
  Apple silicon, integrated GPUs) never place layers this way and are unchanged
  ([hardware-planning.md](docs/hardware-planning.md)).
- **A narrower graph where the whole model then fits the card is found where it is one halving
  away.** The fitter was asked at one width only, the device's share of its memory; it is now asked
  at halves of the probed width, widest first, until the whole model fits or a halving brings no
  layer closer. On a 24 GB card, Qwen3.6-35B-A3B UD-Q4_K_XL (the file with its MTP block) fit whole
  at 4096 tokens where 8192 left a layer's experts behind the cache: decode 133.6 to 147.3 tok/s, a
  4.6k-token prefill 5277 to 6190.
- **The experts' copy for a device cache's misses is charged once.** The copy into the device
  backend's own host memory (`--expert-host-buffer`) was charged beside the experts' pages in the
  file's mapping, which it replaces, so every 64 GB machine with a 32 GB expert set refused it and
  uploaded misses at half the rate (Qwen3.8-Flash-Next Q2_0 on three rented cards). The plan now
  charges the copy in their place, and the session hands the mapping's pages back once the tensors
  point at the copy: decode +7-27% and prefill +8-15% on those cards
  ([backends.md](docs/backends.md), [bench-data](docs/bench-data/2026-11-18-rented-0.45/README.md)).
- **A context whose compute buffers do not fit narrows its graph instead of failing the load**, by
  halves down to llama.cpp's own physical batch (or an image's tokens), with a warning in the log.
  And `bmoe-server` says why a load failed, in its log and in `GET /health`, where it answered only
  "no model is loaded".
- **`GET /health` answers without the API key, as llama-server's does.** With `--api-key` set it
  answered 401, so a supervisor, a start script or a load balancer that asks it before it holds the
  key read a ready server as down. `GET` and `HEAD` on `/health` and `/v1/health` now skip the key
  check; sub-paths, writes and every other route keep it, and the host and origin rules still run
  first ([server-api.md](docs/server-api.md)). By @pt7777 (#630).

## [0.45.0] - 2026-11-18

### Added
- **`POST /api/models/inspect`: a catalog entry checked against this machine by its id**, read from
  the entry's own files, with the model, machine and verdict objects of `/api/hf/inspect`. And the
  verdict of both carries `summary` and `tone`: the answer in one sentence with no engine term, and
  the tone it is said in (`ok`, `warn`, `err` or none), for a screen whose reader is not choosing an
  engine ([server-api.md](docs/server-api.md#post-apimodelsinspect)).

### Changed
- **The first run offers every model the catalog suggests, and checks the one picked before its
  download.** Pick a model showed two entries, each labelled from the file's size against total
  memory, so a 13.6 GiB model that streams on a 16 GB laptop read "Fits in memory: the fastest
  answers". It now says first that any gguf model runs here, with two buttons (gguf files the person
  already has, and Hugging Face), then lists every catalog model by name and size with the same
  suggestion picked. The one picked is checked by the server at once, its header against this
  machine as the Models screen checks a Hugging Face model, and the answer stands under the list:
  one plain sentence in the server's colour, the disk it needs, and "How it was checked" for the
  engine's own lines. Download waits for the answer and stays off where the server says the model
  cannot be downloaded; a check that could not be made says so and holds nothing back. On the web UI,
  the Android app and the iOS app (`docs/screens.md`, "First run").
- **The model catalog offers six models instead of two, from 5 GB to 300 GB.** A small dense
  one that most machines hold whole (Gemma-4-E4B-it Q4_0), a MoE model the
  size of the two already there (Ornith-1.5-35B-A3B Q4_K_M), and two far past RAM
  in several files (Qwen3.8-Flash-Next Q2_K, 83 GB; DeepSeek-V4.1-Flash-1017 Q2_K_S, 298 GB). Each
  file is from ggml-org where it publishes one, with its size and SHA-256 from the repository, and
  this build's header check reads every one (`POST /api/hf/inspect`): the MoE models stream, the
  dense one runs whole in memory. The first run still suggests the largest that fits in memory.

### Fixed
- **Android: "Choose from options" in the composer's + menu shows a checklist, not a wrench.** The
  entry borrowed Material's `Build` icon, which reads as tools or settings; it now draws Material's
  "checklist", the same picture the iOS composer uses for it.

## [0.44.1] - 2026-11-18

### Changed
- **The plan decides by calculation what a load cannot switch, and no load is opened to try a side.**
  Whether a card holds a cache of experts or the fitter's whole layers, how wide the graph is, and
  whether a model held in memory runs on a device that shares it were each timed as short loads of
  their own before the first answer (the load-time calibration of 0.43). Every candidate reopened
  the model: on two 16 GB cards Qwen3.8-Flash-Next Q2_0 was ready after 609 s against 126 s on 0.42,
  DeepSeek-V4 UD-IQ2_M after 1094 s against 252 s, and a 12 GB card took 112 s against 50 s. Each
  side is now priced from the rates the load already probed (the device's and the host's on a real
  layer of the model, the upload rate, the hit share a cache of that size reaches); the load serves
  the side priced faster and times its own decode as it serves, a measured side stands at its
  measurement, and the other takes over only past the 10% margin. A price that is wrong by more
  than the margin costs one load at the slower side before its measurement corrects it
  ([measured-planning.md](docs/measured-planning.md#decisions-fixed-at-load-priced-served-then-measured)).
- **The graph's width is the one a request takes less time on, prompt and answer together.** It was
  decided on the decode alone, so a narrow graph won wherever it decoded faster and long prompts
  paid for it: a 4.6k-token prompt prefilled 40% slower on an 8 GB card, 28% on a 12 GB one and 47%
  on two 16 GB cards with a 284B model. A request is now priced at each width as its decoded tokens
  at that width's decode, plus its prompt at the device's prompt-wide rate and, for every pass, the
  upload of the experts that are not on the device, which is what those three cards measured between
  one pass and three. The request is the machine's own (the mix its last load recorded, with a long
  prompt's passes counted from its own length rather than the mean prompt's), weighed with a default
  of 4096 prompt tokens against 300 decoded that counts as 16 requests, so a few requests do not
  swing the width from one load to the next.
- **A model held in memory moves to a device that shares it where a request is priced shorter
  there**, from the rates each processor probed on a real layer one token wide and as wide as a
  prompt, on the first load. It was decided by timing both sides as loads of their own. Once both
  sides have a decode rate, their ratio replaces the probe's.
- **A side that fails to open is tried once more before it loses.** The load opens the plan's other
  side in its place, as before, and the failure is now always counted; a second one settles it for
  that engine version.

- **A placement that streams is priced with its flash reads, and a side is kept at what its load
  decoded at.** The two sides of the device tier were priced on compute alone, so a placement whose
  host experts do not fit memory looked faster than it ran (11 tok/s priced, 3.5 measured on an 8 GB
  card), and a load was spent on it. And the rate kept for a side was a few dozen tokens early in the
  first answer: on two 16 GB cards with a 284B model that read the faster side as the slower (2.27
  tok/s timed on a load that decoded at 4.1 to 6.5), and the plan settled on a device cache at 2.8.
  The rate is now the load's own over every turn it served.

- **A model the plan moves onto a device that shares the host's memory is compared with the cores
  once, on the whole model.** The move was let through on probes that each compute a part in
  isolation (a synthetic matmul, one layer's matrices), and nothing compared the model's own output.
  The first load that moves a model now decodes one short sequence, at every graph width from one
  token to a prompt's, on the device and on a host-only instance of the same file, and compares the
  next-token rows by the rule a prefill device is confirmed by. Confirmed, the verdict is kept for
  that model, machine and engine and no later load checks again; where the answers differ, or the
  comparison cannot run, the load serves from the cores and the plan stops proposing that device for
  the model. It costs 0.2 to 2 s on that one load (a 256M, a 1.7B and a 4B model on a 16 GB
  Apple-silicon laptop). Its limit, measured there: a device can agree on the sequence and still
  drift on other inputs. A 256M model fed a raw prompt with no chat template agreed on 92% of the
  check's rows and on 59% of that prompt's; with the model's template the two wrote the same text.

### Removed
- **Load-time calibration** (`--calibrate` / `--no-calibrate`, the `calibrate` parameter, the
  `calibrate` step of `plan_progress` and `calibrating` in `/api/info`). The server no longer unloads
  a model when idle to time a decision.
- **The plan no longer arms a CPU share of the device cache's misses.** It is fixed when the context
  is created, no price of it held (114 to 68 tok/s on a 32 GB card at a share priced 0.89, 18.5 to
  21.2 on a 12 GB card at 0.77), and deciding it took a load of its own for each side.
  `--device-cache-cpu-share` still sets it by hand.

### Fixed
- **A second load no longer narrows the graph on a claim that the full width failed.** On a 12 GB
  card with Qwen3.6-35B the calibration filed a candidate that named two decisions at once (a
  narrow graph with a CPU share) as the narrow width's rate, and the server served the narrow graph
  in place of a full width it could have served, which read as a failed open: the second load ran
  2048 tokens wide and a 4.6k-token prompt prefilled at 1479 tok/s against 2065. Present since 0.43.
  Both mechanisms are gone with the calibration.
- **A `stop` the reasoning happens to contain no longer ends the turn with an empty answer.** The
  stop is matched in the answer only (#617, new in 0.44.0).
- **A phone's NPU prefill works again, and no longer ends the engine.** Since 0.43 a load that put
  the prompt on the NPU ended the server (exit 134) in one try out of two, and where it survived, the
  NPU computed experts it read as the wrong layout; after two failed loads the plan gave the NPU up
  for that model and prefilled on OpenCL. The Hexagon backend the 0.43 bump brought (llama.cpp #31744)
  tiles a weight for the NPU at graph time instead of when it is written, and flushes its DSP queue on
  every write. The device prefill refills its two weight slots from loader threads while the NPU
  computes, so the graph either read a refill untiled or re-tiled it serially, and two threads used a
  queue that is not thread-safe. The fork branch now carries a second commit, beside the expert-ready
  hook: a weight written in whole slices is tiled on the writer's thread, as before 0.43, and a weight
  write does not touch the queue ([seam.md](docs/seam.md)). It changes nothing off Hexagon. A layer's
  weights that are not a matmul's matrix (norms, biases, convolution kernels: 4.4 MiB for Qwen3.6) live
  in plain device memory, where a write still flushes the queue, so they are no longer streamed: they
  are written once at load and stay. On a 12 GB phone, Qwen3.6-35B-A3B Q4_K_M under `--auto` prefills
  1001 tokens at 116-121 tok/s and 1801 at 125-159 over eight loads, none ended, with the NPU's
  answer matching the cores as on 0.42 (top token 94%, logit NMSE 1.30e-03); 0.42 on the same phone
  today, 104 and 126 tok/s. One load of the eight found the NPU's probe unanswered after 120 s and
  prefilled on the cores.
- **The Hexagon host buffer is off again.** Upstream made it the backend's default in the same bump,
  so 0.43 and 0.44.0, which set no Hexagon variable after #542, ran with the host buffer that #544
  had measured costing decode 7-13% and hanging Gemma 4's load on the NPU. Every front-end now sets
  `GGML_HEXAGON_HOSTBUF=0` unless the environment names it ([backends.md](docs/backends.md)).
- **An engine that stops on its own is started again, and a screen that needs it says how.** On
  Android, after the server ended with an error, the app showed "The engine is not running." on the
  models list and the first run, with Start engine only at the bottom of Settings: nothing could be
  loaded or downloaded until it was found. The app now starts the server again after an unexpected
  exit (at most once a minute, so a crash on start cannot loop), says so on the models list, and puts
  the reason and a Start engine button where the engine is needed.
- **The logo's sheet is as wide as the logo on Android**, not the screen, as on the web UI and the
  iOS app.

## [0.44.0] - 2026-11-17

### Added
- **bmoe-server answers the parts of llama.cpp's server that its clients read** (#613). A chat
  completion carries llama-server's `timings`, and a streamed one asked with `return_progress`
  reports the prompt's prefill as `prompt_progress` chunks, so a client's progress bar moves through
  a long prompt (the engine is told after each piece it decodes). New routes, in llama-server's
  shapes and with nothing of it linked: `/health`, `/props`, `/metrics` (Prometheus, `llamacpp:*`),
  `/slots`, `/tokenize`, `/detokenize`, `/apply-template`, `/chat/completions/input_tokens` and
  `/responses/input_tokens`; `/chat/completions`, `/responses` and `/models` answer as their `/v1`
  routes. `/v1/messages/count_tokens` now counts with the loaded model's template and tokenizer
  instead of estimating from the length. Measured with llama.cpp's own server test suite run
  against bmoe-server: the routes above pass its tokenize, health, metrics and template tests.
- **A request samples as it asks.** The chat endpoint reads `temperature`, `top_p`, `top_k`, `min_p`,
  `seed`, the penalties (`presence_penalty`, `frequency_penalty`, `repeat_penalty`, `repeat_last_n`),
  `logit_bias`, `stop`, a GBNF `grammar` and `logprobs`/`top_logprobs` (and llama-server's
  `n_probs`); Messages reads `temperature`, `top_p`, `top_k` and `stop_sequences` (answering
  `stop_reason: "stop_sequence"`), Responses `temperature` and `top_p`. They were accepted and not
  read: a client asking for `stop` got text past it. A field left out keeps the session's setting,
  and a request that names none decodes exactly as before. A stop is held back from the stream while
  it forms, so a client never sees one the server then takes back, and it is matched in the answer
  only: reasoning that happens to contain it does not end the turn with an empty answer. With speculation armed the
  session stays greedy (a draft is accepted by the model's argmax) and a request's sampling is read
  but not applied; `stop`, `grammar` and `logprobs` still are. `n` above 1 is refused with `400`.
- **A model held in memory runs on an integrated GPU, or on Apple's unified-memory GPU, where it
  measured faster there.** On a machine whose device reads the host's own memory the plan set the
  capacity fitter's placement aside, since it counts that one pool twice, and left every layer on the
  cores without measuring the device. Where the whole model is held in memory, MoE or dense, that is
  now a decision across loads like the device tier: one load times the decode on the cores, one with
  every layer on the device, and the faster stays by the margin, the device's prompt rate deciding
  where the two decode level. A calibration times both before the first answer, so a machine pays it
  once per model and engine (`--trial-shared-device`, `MeasuredKnobs::shared_device_tps`). A device is
  timed only where it computed the host's results on a real layer of the model and its compute buffer
  fits beside it; the plan says whether its weights stay the file's mapping or are copied into the
  device's buffers, the same memory either way. A model with no experts is asked on every regime, and
  the room the system's reclaim asks for is weighed against what the move adds (the buffer, and the
  weights where they are copied), since the cores hold such a model whole on every plan; a refusal
  always says why, with the figures. The Plan screen shows the device on the prompt and
  tokens lanes when it runs the model. Measured: a 1.7B model decoded 28% faster on a laptop iGPU
  through Vulkan than on its cores (#602), and a MoE held in memory 54 against 40 tok/s on a 16 GB
  unified-memory laptop's GPU (#380), while published runs put an older iGPU 37% behind its cores
  (#375, [hardware-planning.md](docs/hardware-planning.md#a-model-held-in-memory-on-a-device-that-shares-it)).

### Changed
- **A model with no routing record yet is credited the cache hits measured models deliver, no longer
  the share of the expert set the cache holds.** That share is what a cache would serve if every
  expert were as likely as every other; routing is nothing like it, and a first load was priced as if
  a third of Qwen3.6-35B in cache served a third of its reads, where the runs served 85-92%. The
  replayed curves of five records (Gemma 4 26B-A4B, OLMoE 1B-7B, Qwen3.6 35B-A3B at two
  quantizations, DeepSeek V4) agree once the cache is counted in token cycles, the bytes one token
  routes through, so the prior is a curve in those: two constants (a 0.92 ceiling the cold misses
  keep, 63% of it at 2.25 cycles), never under the share held, with no table of models. Left one
  model out at a time, it lands within 0.04 on average of the decode hits thirteen first loads
  measured, where the share held was off by 0.45; the decode time the plan predicts for the nineteen
  recorded runs moves from 44% off on average to 31%. It is ranked and credited through the path a
  record's curve takes, and a record, once a model has one, replaces it; a load's measured hits
  scale it both ways. Every plan the 36 plan records of the project's machines replay to is the same
  plan, knob for knob: the ranking already gave the cache what it left unspent. What moves is the
  prediction, the rationale (the hit rate is said to be a prior), and where a cache's hit rate
  decides between processors (a device cache's CPU share), a choice priced on misses the linear
  credit overstated.
- **One look on every UI, for people who are not engine experts.** The web UI, the Android app and
  the iOS app share one visual language (`docs/design.md`): an ink shell, answers on white sheets,
  Hanken Grotesk in place of Inter, the logo's yellow rule. The model's name no longer heads every
  answer; one line under it gives the answer speed and the prompt speed (tg, pp) and opens to the
  figures, where the time split adds up to 100 and the memory reads as parts out of 100. Beside
  the logo, the engine's state is said in words (thinking, writing, reading part of the model from
  the disk).
- **The first run leads to the first answer.** It is steps the screen marks: where a graphics pack
  applies to the computer and is missing, installing it (or choosing the processor); then a model
  that fits in memory beside a larger one, its download with the time left, and the model loading
  by itself. The conversation opens when the model is ready, with three questions to try
  (`docs/screens.md`, "First run"). Where no pack is needed it names the graphics cards the engine
  computes on, which `GET /api/backends` now reports as `graphics` (each local GPU or integrated
  GPU by its device's own description, read from the device's type, never a backend's name); where
  none was found, it says how to get a driver.

### Fixed
- **A split model downloaded shard by shard no longer lists as "runs mapped" until the server
  restarts.** The listing reads a split set's headers from every shard, and kept that reading
  against the first shard's size and time alone. Listed while a later shard was still arriving, the
  set read as unreadable, and when that shard landed the first one had not changed, so the stale
  reading stayed: a 62 GiB Qwen3.8-Flash-Next showed as not streaming. The reading is now kept
  against every shard present, and the web UI and the iOS app, like the Android app, say how a
  model runs only once its set is complete and its header read.
- **"Check it fits here" no longer refuses models that run here.** The Hugging Face check counted
  every non-expert byte as resident, the embedding tables included, which the plan leaves mapped
  and reads a row at a time. On Qwen3.8-Flash-Next that is 27-34 GiB of 31-36: the check said
  "Will not fit" on a 16 GB Mac and on a 12 GB phone where the model runs. It now weighs what the
  plan holds (2.8-3.8 GiB there), says how much stays on the file, and gives it as
  `resident_bytes`, which every UI shows as Resident.
- **A port another program holds no longer stops the engine on a phone (#611).** Remote-access apps
  and other servers often listen on 8765, and the Android and iOS apps started their server there
  and nowhere else: the engine did not start. The server now takes the next free port when asked to
  (`--port-fallback`, up to 20 from the one asked for) and writes the port it took to a file the
  program that started it names (`--port-file`), once bound and before its slow start-up. Every
  front-end uses it: the phone apps, and the desktop app, which used to probe ports itself and could
  lose the port between its probe and the start. A front-end now talks only to the port its own
  server wrote, never to one it assumed, so its key is never sent to another program's server.
  Under Serve on the network, the phone apps show the address with the port taken and have a Port
  field (empty for the server's default); when the port chosen is in use, the field says where the
  engine went. The logic is one module, `server/listen_port.h`.

### Security
- **The server's port is its own.** The HTTP library binds with `SO_REUSEPORT` (on Windows,
  `SO_REUSEADDR`, which lets any program bind a port already in use), so a program started after the
  server as the same user (on Windows, any program) could bind the same port and be handed part of
  its connections, bearer key included. Measured on macOS: a second socket with `SO_REUSEPORT` bound
  the server's port beside it; now the bind is refused (`EADDRINUSE`). The listening socket is bound
  exclusively (`SO_EXCLUSIVEADDRUSE` where the stack has it, otherwise only `SO_REUSEADDR`), and a
  port something already answers on counts as taken before the server binds it.

## [0.43.2] - 2026-11-16

### Changed
- **A device's result at prompt width is judged within 1e-2 of the exact one, no longer 1e-3.** A
  backend runs a matmul over many tokens with another kernel than the one it runs a single token
  with, and it may round more there. Metal on an Apple M5 measured 2.4e-3 on OLMoE Q4_K_M's
  attention at 128 tokens, so the plan refused it for prompts as a wrong result. Computed there
  anyway, that model's prompt lost what the models inside the old bound lost: KL 0.004 against the
  host's next-token distribution (Qwen3.6-35B Q4_K_M 0.003, Granite-3.1-3B Q4_K_M 0.007, both
  accepted before), perplexity 60.85 against the host's 61.00 over 5.9k tokens. The new bound
  leans towards the device and is the same for every device, model and reference; the one at one
  token stays 1e-3, a wrong kernel is off by 1e-1 or more, and a prefill device is still confirmed on the whole model when it loads. The CLI's `--plan` now
  says "different result" where it said "WRONG result".

### Fixed
- **A follow-up on a hybrid model no longer prefills the conversation again.** Context checkpoints are
  now taken where llama.cpp's server takes them: at the start of a user message, found from the
  template's own message delimiters (`common_chat_msg_spans`, no model named), and 4 and n_ubatch + 4
  tokens before the end of the prompt, the prefill stopping at each. The only per-turn checkpoint was
  at the end of the prompt, and the template renders the previous answer again a few tokens before it
  (Qwen3.6 drops its think block), so a follow-up started from the last checkpoint before that, often
  none. On a 16 GB Mac with Qwen3.6-35B-A3B and the prefill on the GPU, a follow-up after a 7k-token
  prompt reused 1024 tokens and now reuses 6915 (15.9 s to 3.5 s); a new conversation with the same
  4.4k-token system prompt reuses 4397 and starts in 0.9 s instead of 17.5 s, with the same answer as a
  fresh session. When the list is full, the checkpoints close together go first, and the one at the end
  of the system prompt goes last: with the oldest-first rule a long follow-up pushed it out, and on
  @pt7777's runs (two phones and an ARM server, 4.3k-token preamble, 4 kept) a new conversation after a
  20k-token one prefilled the preamble again, 400-580 s instead of 4-6 s. Gate G27; G22c now checks a
  cut past a sliding window with checkpoints off and on. Co-authored by @pt7777, who found the missing
  preamble checkpoint (#583, #600) and measured this on three machines.
- **A card that works beside one that does not is used again** (#606). When a device failed its
  probe in the second process (a build with no code for that card, a driver missing a function, a
  device that never answers), the plan stopped the capacity fitter for every device and ran the
  model on the CPU. On a desktop with two cards, one too old for the CUDA pack, a model the other
  card could take decoded at 6 tok/s on the cores. The fitter is now asked of the devices that
  survived, the run lists them by name so llama.cpp's default list does not hand the failed one
  back, and the plan says which device was left out and why. With none left, the run is the host's
  as before.
- **The command-line tools installed by `install.sh` find their backends on macOS** (#605). The
  engine looks for its backend modules in the folder of its own executable, and asked the platform
  where that is. macOS names the path the process was started by, so through the link `install.sh`
  puts on PATH (`~/.local/bin/bmoe-cli` to `~/.local/lib/bigmoeonedge/bmoe-cli`) the search went to
  the link's folder, found nothing, and `bmoe-cli` and `bmoe-server` registered no backend at all,
  not even the CPU: no model loaded, and the plan blamed the build. The executable's path is now the
  file's own with every link resolved, on every platform (Linux already reported it so, which is why
  only macOS was hit). A test starts itself through a link and checks the path it is told
  (`self_path`), and the release workflow now installs each command-line archive the way
  `install.sh` does and fails when the server started through the link registers other backends than
  started beside them.

## [0.43.1] - 2026-11-14

### Added
- **[docs/field-reports.md](docs/field-reports.md)**: the problems people report from their own
  machines, each with how to recognise it, its cause, the version that fixes it and a workaround for
  the versions before: 26 cases, the open ones first, from the issues people opened since July and
  the reports that came in elsewhere, the case above and a dense model left on the CPU (#585) among
  them.

### Changed
- **The planner no longer reads its own prose or its ledger's labels to decide anything.** The
  account of the layers a device keeps split was written as one sentence and later cut back at
  "; bringing them home costs" to swap in how it came out; a rewording would have left both
  outcomes in the text without an error. The measured half is now kept apart and each outcome
  appended once. The memory ledger's rows carry a kind, and the stages that drop or replace the
  dense row or the expert cache match on it rather than on "dense" and "expert cache", which stay
  as the names `--explain` and the plan view show. The model, layer and decide probes now ask
  `tensor_names` whether a tensor is the token table, the output head, an embedding table, part of
  a multi-token-prediction block or a block's attention or feed-forward, instead of spelling those
  names themselves, so the one place llama.cpp's names are read is the only one again. Plans,
  `--explain` and the plan view's JSON are unchanged; `chatml`'s comment now says it renders the
  gguf's own chat template rather than one chosen by architecture.

### Fixed
- **The Plan screen compares the measured speed with the expected one the same way on every app.**
  The web UI and the Android app said it as a ratio once the two were more than 2x apart ("84x the
  0.020 expected"), each with its own copy of the rule, while the iOS app always printed a
  percentage, "+8314%" for the same run. The server now words the comparison once and sends it with
  the plan (`speed_check`, [server-api.md](docs/server-api.md)); every app shows it as sent, and the
  three local rules are gone.
- **Every word the web UI shows comes from its dictionary.** The Plan and Models screens, the Hugging
  Face search, the model folders, the plan's memory and progress, and the settings field wrote about
  240 English strings straight into their markup. They are keys in `ui/src/lib/text/en.ts` now, and a
  test reads every `.svelte` template and fails on a word written into it: a text node, a title,
  label or placeholder, or a string shown from an expression.
- **A second load of a model plans from the same facts as the first.** Two rented Linux CUDA boxes
  (an 8 GB card, and two 16 GB cards) ran each model twice on one data folder, the second load planned
  from the first's records, and several second loads decoded slower. Each cause is fixed for every
  platform and model, not for those runs:
  - *A container's memory read the model file the last load left in the page cache as taken.* The
    control group's remainder credited only its inactive file pages, and a file read twice sits on the
    active list. A 30 GiB group then read as 10 GiB, and Qwen3.6-35B-A3B, which fits, was streamed:
    35.2 tok/s on the first load, 13.1-18.9 on the second. Both file lists are now credited, as
    `MemAvailable` credits them ([hardware-planning.md](docs/hardware-planning.md)).
  - *A routing record of a run with experts on a device was refused whole.* The record sized only the
    layers the streamer serves, the reader refuses a layer with no size, and the next plan had no hit
    curve. Every MoE layer is now sized from the file, wherever the plan put it
    ([measured-planning.md](docs/measured-planning.md#step-1-the-cache-sized-from-the-models-own-routing)).
  - *The graph width swung back on the same measurements.* The 10% margin always guarded the full width,
    so a narrow graph chosen at 11% ahead on the decode was dropped at 9% ahead on the requests served,
    with 4 GB less device cache (DeepSeek-V4-Flash, two 16 GB cards). The margin now guards the width
    in force (`width_held` in the model's record).
- **Two cards share the device cache by the room each has.** llama.cpp hands each card a share of the
  cache's budget by the layers the split gives it, and the split was the fitter's whole-layer one: on two
  16 GB cards, 6 layers on the first and 38 on the second left 10 GB of the first card empty. The plan
  now gives each card layers by its room under the cache and sizes the budget so every card holds its
  share, charging each layer a card takes on and crediting each it gives up by that layer's own dense
  bytes from the file (the split is contiguous, so it names them) (`device_tier_split`, [measured-planning.md](docs/measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)).
- **The CLI and the server plan alike where the model fits.** The device cache's CPU share was refused
  as "streamed" when the front-end started with streaming on (the server) and weighed when it did not
  (the CLI), before the plan declined the stream: 36.6 against 43.9 tok/s on the same 8 GB card. The
  rule now reads the regime the plan decided.
- **The plan says the prompt runs on the cards that hold layers.** A prompt's wide matmuls are taken by
  the devices holding layers wherever the run allows llama.cpp's op offload, but the plan's prompt lane
  read "CPU" whenever no prefill device was armed. The lane, the device badges and the session now
  read one rule (`offloads_wide_matmuls`, [server-api.md](docs/server-api.md)).
- **A graphics card beside the processor's integrated GPU is used again.** With a second backend for
  the card (the CUDA pack beside Vulkan), the plan handed llama.cpp's capacity fitter the integrated
  GPU too. The fitter put part of the model there, and since that memory is the host's own the plan
  set the whole placement aside, the card's share with it: a model that fit a 32 GB card decoded on
  the CPU, streamed, at a fifth of the speed the plan expected. The fitter is now asked only of the
  devices with memory of their own where there is one, as llama.cpp's own default list does, and a
  device list set by hand is the one it places on.
- **A dense model runs on the graphics card again.** A model with no experts streams nothing, and the
  plan stopped as soon as it saw that, before it applied the capacity fitter's placement. Every
  layer then stayed on the CPU: a 4B model that fits a 6 GB laptop card decoded at 12 tok/s where
  llama.cpp gives 65 on the card. The fitter's placement is now applied to a dense model too, as
  llama.cpp's `--fit` would place it; nothing else in its plan changes.

### Documentation
- **The limitations, the platform table and the layer map catch up with what ships.**
  [limitations.md](docs/limitations.md) and [moe-streaming.md](docs/moe-streaming.md) no longer say
  that streaming rules out speculative decoding (`--mtp` and `--ngram` run over streamed experts,
  paying the verify batch's union of experts) or that streamed experts are computed only on the CPU
  (a device with memory of its own computes them through the device expert cache); the iOS entry
  says it has run on a 12 GB iPhone and what that does not yet prove.
  [platforms.md](docs/platforms.md), last reviewed against 0.32.0, is reviewed against 0.43.0: the
  iPhone runs (2.6-3.0 tok/s in the app on 0.33.0, 5.56 through the harness on 0.42.0, now also in
  [benchmarks.md](docs/benchmarks.md#iphone)), the rented Linux machines the planner was measured on,
  the NPU prefill on the release APK (#264 closed), and what each platform still owes.
  [architecture.md](docs/architecture.md) names the files its layer map had missed (`cache_brake`,
  `image_probe`, `kv_cache_type`, `parallel_copy`, `metal_memory_probe`, `memory_topology`,
  `memory_snapshot`), and AGENTS.md maps `core/src/metrics/`.
- **The 0.43.0 release measured on an 8 GB card and on two 16 GB cards**: the README's speed table,
  benchmarks.md, community-benchmarks.md and comparison.md carry them. On the 8 GB card (31 GB of
  RAM) Qwen3.6-35B-A3B decodes at 37-44 tok/s at a 16k context, where Strata does not start at that
  context, and Qwen3.8-Flash-Next streams at 16. On two 16 GB cards (60 GB of RAM) Flash-Next decodes
  at 41-48 and DeepSeek V4 Flash streams at 5. The 8 GB row replaces the older 8 GB + 125 GB one.
  ([bench-data](docs/bench-data/2026-11-14-rented-0.43/README.md))

## [0.43.0] - 2026-11-14

### Added
- **A device expert cache computes part of its misses on the CPU where that was measured faster**
  (`--device-cache-cpu-share`, experimental). With a device cache over resident experts, every miss
  used to cross the link before the device computed it, while the cores computed no expert. A share
  of the misses can now be computed on the CPU from the host's copy, beside the device, the rest
  still uploaded so the cache keeps learning. `--auto` prices the share from measured rates,
  including a new probe of what a host half costs each layer of the device's graph
  (`host_hop_seconds`), and then times it across loads like the device tier and the graph width:
  a calibration opens it as a candidate, and it is kept only past the 10% margin over uploading
  every miss. A served load never opens an unmeasured share. Measured on a rented 32 GB card
  (Qwen3.8-Flash-Next Q2_0): the price nominated 0.89, the calibration timed it at 70.9 tok/s against
  103, and every miss stayed uploaded, where the opt-in at 0.89 had cost 40%. On a 12 GB card on PCIe
  3 with 8 cores the share timed 32.2 tok/s against the cache's 31.6 on the same graph and stayed off
  (32.5 served, the fitter's placement 21.1); on a 12 GB card with a 6-core host, on another model, a
  share of 0.77 had taken the decode from 18.5 to 21.1-21.2 tok/s. Never over streamed experts,
  which no gate covers (validation refuses the pair). Gate G25d: half the misses on the host give
  the resident placement's bytes. A cache that loses to the capacity fitter's placement with every
  miss uploaded is timed with its share before it is set aside, where the price says the share could
  win: the case it is for (GLM-4.7 on two 24 GB cards: cache 4.0 tok/s at 56% hits, fitter 16.2).
  ([hardware-planning.md](docs/hardware-planning.md#who-computes-the-device-caches-misses))

### Changed
- **A load-time calibration takes a third less time.** Measured on a rented 3090 with 1 TB of memory and
  GLM-4.7 (126 GB), from a cold start to the first answer: 514 s before, 344 s now, the served decode
  unchanged (11.3-11.7 tok/s). Where the system can keep the model's files cached (at most half of the
  memory it can still give), every candidate starts with them cached instead of reading the whole
  model from the drive again; otherwise the cache is dropped and the dense part read in, as before. The
  capacity fitter's re-fits at a narrower graph are asked once per width and kept with the plan's
  facts, instead of again before every candidate (each reloaded the model's metadata for a dozen dry
  runs, and read the card's free memory after a candidate had used it); a server's plan made with the
  model loaded reads the kept fit too. Each plan stage, each candidate (the file cache, the load, the
  timing) and each plan between candidates now logs its seconds.
- **The experts' host copy behind a device cache is pinned in place.** A device cache's candidate spent
  97 of its 114 s opening in the CUDA backend allocating 117 GB of pinned memory a page at a time. The
  engine now copies the experts into memory it allocates, on every core the plan computes on, and asks
  the device's backend to pin it through ggml's generic entry point
  (`ggml_backend_register_host_buffer`); a backend without it, or one that declines, allocates its own
  as before. Pinning ordinary memory measured 6 s every 32 GB against 27 s allocating it pinned; the
  calibration with it is not measured yet.
- **Every front-end starts the compute backends alike.** What a backend reads from its environment is
  one table in `frontend/backend_env` (`docs/backends.md`), which bmoe-cli applies as bmoe-server does:
  the CLI used to start the backends without the OpenCL kernel cache folder. It adds `GGML_CUDA_REGISTER_HOST=1` for the pinning above (CUDA and ROCm), and lists per backend the
  variables that touch this engine's paths and are still to be measured. No entry is tied to a
  platform: wherever a backend runs, it reads the same value. The front-ends' shared library is `bmoe_frontend` (it was
  `bmoe_user_dirs`).
- **One `--auto` on every front-end.** The CLI, the server and the apps now plan, calibrate and keep
  what they measured the same way. Before, `bmoe-cli --auto` calibrated only with `--routing-dir` and
  kept nothing without it, and the server served the plan's own side at once and calibrated a minute
  after an answer: on two 24 GB cards with GLM-4.7 that was 3.7 tok/s on the device cache until the
  server went idle, where the fitter's placement decoded at 16. Now a model's first load on a machine
  calibrates before its first answer everywhere (the server on the load's own thread:
  `/api/info` reads `loading`, a request meanwhile waits and is answered on the decided plan), and
  every front-end keeps the result in the per-user data folder under `routing/`, so a calibration the
  app ran is the CLI's too and later loads start decided. `--routing-dir` only moves that folder, or
  with `""` keeps nothing. The record store is one class in `core` (`ModelRecords`) and the folder one
  function every front-end links (`frontend/user_dirs`). What a load's calibration leaves pending is
  still tried again at the server's idle point.

- **llama.cpp bumped to upstream `b12214`** (2026-11-09) plus the expert-ready hook, on fork branch
  `bmoe/expert-ready-hook-0911`. It brings the device expert cache's frequency-aware eviction
  (ClassLRU: an expert's uses, decayed with a half-life, decide which slot is freed), which takes a
  12 GB card from 17.9 to 18.5 tok/s with nothing else changed, and `moe_cache_cpu_share`. The
  placement probe passes the new out-parameter of `common_get_device_memory_data`.
- **Checkpoints, then the context, give way to the expert cache where nobody set them.** Where the
  checkpoints and the context leave the expert cache under one token cycle (a cache that returns no
  hits), the plan halves the checkpoints down to one, then a context longer than the server's 16384
  down to that, placing the model again at each length, and keeps the first plan whose cache clears
  its floor; where none does, nothing changes. The server's own context is never shortened, since a
  coding agent's first request alone can be 10k tokens. A value set by hand (`--ctx-checkpoints`, `--ctx-size`, the settings) is never
  moved ([hardware-planning.md](docs/hardware-planning.md#the-flow)).

### Fixed
- **The server decodes as fast as the CLI.** On the same plan of GLM-4.7 on two 24 GB cards
  `bmoe-server` decoded at 9.2 tok/s and `bmoe-cli` at 16.4, with every setting the same: ggml's CPU
  backend, built with OpenMP on Linux and Windows, keeps a team of worker threads per calling thread,
  and the server computed from every thread a request, a load, a plan or a calibration ran on (122 more
  threads a request). With more workers than cores the OpenMP runtime parks them between ops, and every
  op waited for them to wake: 20 cores busy against the CLI's 60. Every computation the server runs now
  goes through one thread (`server/engine_thread.h`), as the CLI runs it, and the threads no longer grow
  with the requests.
- **A cache that lost to the fitter's placement is never served for a CPU share that cannot run.** The
  device tier arms the cache to time its share before keeping the fitter's placement; where the rest of
  the plan then ruled the share out (the cache's experts streamed), the cache was served alone: 3.6 tok/s
  on GLM-4.7 against the fitter's measured 16.2. The plan is now made again with the share counted as
  not runnable, and the fitter's placement stands.
- **A model's second load serves the side already measured instead of halving its speed.** With a
  device expert cache measured on the first load, the server is meant to serve the cache again and
  leave the capacity fitter's placement to an idle calibration. The plan on the cache named the
  graph width's wide side as the next thing to time, and that counted as a side not proven to open,
  so the server served the unproven placement instead: on a rented 32 GB card with
  Qwen3.8-Flash-Next Q2_0 the second load decoded at 42 tok/s against the cache's 103-111. The wide
  graph is the one every load of the plan opened with, so it is served now and timed as it serves
  (`servable`, [measured-planning.md](docs/measured-planning.md#decisions-across-loads-timed-at-load)):
  the same card's second load decodes at 97-98 tok/s, and the calibration then times the fitter's
  placement while the server is idle.
- **A sliding-window model keeps its window, not the whole context, in its KV cache.** llama.cpp's
  default gives a sliding-window layer a cache as long as the context (its own server and CLI turn
  that off), and the engine kept the default, so on a model whose layers are mostly windowed most of
  the context's memory held cells no token reads. Gemma 4 26B-A4B at a 16384 context: the plan's
  context and compute went from 2273 to 394 MiB on a 16 GB Mac, and the process held 4.4 GB at the
  start of a chat where it held 7.3, with the same text; on a 12 GB phone the room it took was what the
  expert cache and the NPU prefill had been refused for. The session and the plan's placement probe
  both open the context with the window only. A follow-up that diverges further back than the window
  starts again from a context checkpoint, or from nothing, instead of reusing a window that no longer
  holds what the next token reads (gate G22c; the tiny gemma4 fixture now has a 16-token window).
- **A context checkpoint of a windowed model is charged what it holds.** A checkpoint copies the
  window's cells: 106 MiB each on Gemma 4 26B-A4B, measured, where the plan charged 11 (and nothing at
  a context under 16384). The plan now prices it as the window, read from the file, at the cost of a
  cell, measured at two graph widths; the KV it charges follows the graph width too, since a windowed
  cache holds one ubatch of cells beyond its window.
- **A plan prices the dense weights as the run holds them.** The dense policy copies every dense
  tensor, but a group the plan's ranking found no room for was priced as left mapped, at the refault
  rate of the storage: a 12 GB phone's plan for Gemma 4 predicted 10-44 s a token, and the Plan page
  showed "18x the expected", where the run decoded at 0.45-0.55. Such a group is now priced at its
  compute, and the plan says it is held past the budget (`dense-held`).
- **An NPU armed for the prefill is charged its compute buffer.** The plan charged a prefill device the
  compute buffer llama.cpp's fitter projected for it, which is none for a device it never places layers
  on, and the session then reserved one for the same graph: 221-450 MiB on a phone's NPU that the
  expert cache had been sized into. Such a device is now charged the host's own buffer at that width.
- **A prefill device that did not hold up for a model is not armed for it again.** The plan arms an
  NPU or GPU for the prompt on a probe graph and a matmul of the model's format, and the session then
  checks it on the model itself. Where that check refused it, the next load armed it again, paid the
  check again and sized the memory around it; and a load that never returned left nothing to learn
  from. On a 12 GB phone, Gemma 4 26B-A4B's NPU prefill agreed with the cores in 25 of 31 positions,
  and with that backend's host buffer on the load never finished. What came of the device is now
  kept in the model's record, one word per device (`prefill=<device>:kept|refused|unconfirmed`): a
  device its check on the model refused is not armed again for that model on that machine and engine,
  and neither is one that two loads in a row armed and never kept (a load that never finished opening,
  or a device that would not open; a front-end writes the word before the session opens). Another device,
  and every other model, are unaffected; a new engine version tries the device again
  ([measured-planning.md](docs/measured-planning.md#a-prefill-device-that-did-not-hold-up-for-a-model)).
  The check's log line now gives the KL divergence of the device's next-token distributions from the
  host's beside the top-token agreement: 0.004 on that NPU for Qwen3.6-35B-A3B, 0.60 for Gemma, whose
  expert matmuls go past the fp16 range the NPU computes in (ggml-org/llama.cpp#32198).
- **A phone's NPU prefill no longer stops a load, floods the log or slows decode** (#512, #544). The
  app's server set the Hexagon backend's two tuning variables, and both now stay at the backend's
  defaults. Polling for the DSP logged an error for every empty poll on Android, 1.1 to 3.4 million log
  rows per load on a 12 GB phone and a core spent polling, for a 1525-token prefill in 16.7 s polled
  and 15.9 s not. The host buffer, which moved the model state where the NPU reads it, bought no
  prefill there (Qwen3.6-35B-A3B, 1906 tokens at 137-138 tok/s with it, 137-140 without), cost decode
  7-13% because an op of every decoded token went to the DSP, and with Gemma 4 26B-A4B the load never
  finished: the plan armed the NPU wherever there was room (a 4096 context, for one), and the DSP
  never returned from the first layer.

## [0.42.0] - 2026-11-12

### Added
- **A tool call shows what it writes while the model writes it.** Since 0.41.2 a call being written
  was a card with its size growing ("Writing · 28.0 KiB"), and the text appeared only once the call
  ran: on a local model a 30 KiB page is half an hour of tokens with nothing to read. The server now
  streams the arguments on the card as `delta` events (`arguments`, what each token adds, so the
  traffic stays linear), and the card shows the newest lines of the value being written, decoded
  from the JSON as it is cut: the page appears line by line. Any tool, built-in or MCP
  ([agent.md](docs/agent.md)).
- **The decisions timed across loads are timed at load instead** (`--calibrate`, on by default). Two
  plan decisions are fixed when a model is loaded, so each side used to be timed over a whole session
  of use: whether a graphics card with memory of its own holds a cache of experts or the capacity
  fitter's whole layers, and how wide the graph is where even a graph held to the device bound takes
  more of the card's memory than its share. On rented cards a model's second load decoded at 37
  tok/s instead of 68 (12 GB card) and 35 instead of 84 (32 GB card). Now, where the plan leaves such a side pending, each side is opened as a short load of
  its own, timed on one fixed instruction through the model's chat template (the first sampled, the
  others replaying its tokens so both route alike), and the faster served, opened fresh. The planner
  names every side as before (the fitter's placement is still timed only where it could win), a side
  that cannot be opened loses, and the rates are kept in the model's `.knobs` record, so the next
  load starts decided. `bmoe-cli --auto` does it before the first answer and says so (with
  `--routing-dir`, where the result is kept); the server answers first and calibrates after a minute
  idle, giving way to any request, which waits for the model instead of being refused (`/api/info`
  reads `ready` with `calibrating`, `plan_progress` step `calibrate`, a label in the UI). Before each
  candidate the system's cache of the model's files is evened out, so every side starts from the same
  cache. A side that cannot be opened is counted in the record and loses every plan; a calibration
  tries it again once, where the plan would still ask for it, and a served load never opens it, nor a
  pending side not yet proven to open where the other side is: a load whose side fails opens the
  other side instead (with calibration off, nothing is counted). Only machines with a graphics
  card that has memory of its own have such a decision: phones and shared-memory computers never
  calibrate. `--no-calibrate` keeps the timing across loads
  ([measured-planning.md](docs/measured-planning.md#decisions-across-loads-timed-at-load)).

### Changed
- **The graph width's decision weighs the decode alone until a request is seen.** A record with both
  widths' decode timed and no request served (what a calibration leaves) kept the full width
  whatever the rates said, since a request of no tokens weighs nothing; the faster decode now
  decides there.
  It is provisional: the loads of a width decided so record their requests, and long prompts that show
  up later bring each side's prefill into the verdict. A width decided on requests, as the timing
  across loads always decides it, records nothing more and stays as it was.
- **A kept `.knobs` record whose narrow width has moved starts its width figures afresh.** The device
  bound above changes the narrow width many plans compare, and a rate measured against another
  narrow width answers another comparison: such a record's width rates are reset, as a new width
  always reset them, and timed again.

### Fixed
- **A request that needs the model waits for a load the server is running**, or for one still
  measuring the machine, instead of a 503 when the server was started without `--autoload`, and is
  answered with the loaded model's name. `--port 0` takes any free port. The port is bound before
  the compute backends load, so it is the server's at once and a client that connects early waits
  for the server to serve.

### Documentation
- **The same-card comparison with Strata, on a 12 GB card.** On a rented RTX 3060 class card, the
  0.42.0 release with `--auto` decodes Qwen3.6-35B-A3B UD-Q4_K_XL at 40-44 tok/s and 57-65 with
  `--mtp`, against Strata's 28-36 on the same box, file and client; Strata reaches the first token of
  a short prompt sooner (0.33-0.56 s against 0.6-0.9). Strata's own figure for this card is 59, on a
  20-thread machine: the box's 15-core Zen 2 quota holds back its CPU-side experts, which both pages
  say. In [comparison.md](docs/comparison.md#same-machine-same-file), [benchmarks.md](docs/benchmarks.md)
  and the bench-data.
- **The same-card comparison with Lucebox, measured again on 0.41.2.** On a rented 24 GB card
  (RTX 3090 class), Qwen3.6-35B-A3B decodes at 154 tok/s against Lucebox's 123, Laguna XS 2.1 33B
  at 93 against 84-86, and a 28.6k-token prompt reaches its first token 4-8 times sooner. Lucebox
  leads on Gemma 4 26B-A4B (131 against 114, 288 on code with its drafter) and on decode after a long
  prompt with 12 GiB of the card free. In [comparison.md](docs/comparison.md#same-machine-same-file),
  the README's speed table and its translations, and [benchmarks.md](docs/benchmarks.md).
- **The README's recordings show the 0.42.0 apps.** The Android phone writes an answer with
  Qwen3.6-35B-A3B Q4_0 in real time (4.5 tok/s), the desktop app on a 16 GB Apple-silicon laptop
  with Q4_K_M (21 tok/s, was 20), and the iPhone recording walks through the app with the 35B loaded:
  a chat about a picture, the plan, the models and the settings. The iPhone footage is an unedited
  recording on a 12 GB iPhone. By @gjjkbssg (#495). The six READMEs say what each recording shows.
- **The README shows the built-in agent on a 2021 laptop with no dedicated GPU.** The viral voxel-pagoda
  prompt on a ThinkPad with 15 GB of RAM, CPU only, Qwen3.6-35B-A3B Q4_K_M: 11,787 tokens at 2.3 tok/s
  wrote 988 lines, shown as they were written, then the page in the app's preview. A GIF and a 1:33
  video, with every speed-up marked on screen, in the six READMEs.
  The recordings and the Plan screenshot are GitHub attachments now, as the tour video already was,
  so `docs/assets/screens/` is gone and a clone no longer carries 3 MB of pictures. Each recording
  names its model and decode speed from the speed table, the text below says any MoE model in GGUF
  runs at any quantization, and the tour video is gone from the top of the README.
- **The README's speed table catches up with 0.41.2 and 0.42.0.** The iPhone row is 6 tok/s, the
  `--auto` harness row on 0.42.0 (5.56; was 3). By @gjjkbssg (#574). The Android phone's 35B row
  is 5-6, the three `--auto` loads on 0.42.0 (4.67, 4.77, 5.21 with `--overlap`). The 24 GB card rows are the
  2026-11-11 run on 0.41.2: Qwen3.6-35B-A3B 154, 59-67 with 12 GB of the card free, Gemma 4
  26B-A4B 114, Laguna XS 2.1 33B 93-94. A new
  row: an 8 GB card (RTX 4060 class) with 125 GB of RAM decodes Qwen3.6-35B-A3B at 32-33 after the
  load-time calibration. The table rounds up to whole tokens per second.
  Under the engine comparison table the README keeps only the link to
  [comparison.md](docs/comparison.md), where every speed and its source are.

## [0.41.3] - 2026-11-11

### Fixed
- **A long prompt no longer aborts the server on a large NVIDIA or AMD card (#533).** Where a card
  had room for the compute buffers of a graph as wide as the context, the plan kept it that wide. A
  prompt past ~25k tokens (~16k on AMD) then went into one pass, and the card's expert matmul aborted
  the process (`mmid.cu: GGML_ASSERT(nbytes_shared <= smpbo)`). Reproduced on 0.41.2 on a 32 GB card
  with a 28.6k-token prompt at a 32768 context. A device that computes the graph (layers on it, a
  device expert cache, or a prefill device) is now planned at most `ubatch_max_device` (8192) tokens
  per pass, half of the smallest limit seen, and an `--image-max-tokens` cap past it does not lift
  it. A longer prompt takes more passes ([hardware-planning.md](docs/hardware-planning.md)).
- **A long context no longer aborts the load on a CPU host (#566).** With `--ubatch` left at 0 the
  graph was as wide as the context, and the host's compute buffers grow with width x context (the
  attention mask). On a 15 GB Windows host with Qwen3.6-35B-A3B: 2945 MiB at a 16384 context, the
  load refused at 24576, and at 32768 the process aborted inside llama.cpp
  (`GGML_ASSERT(ctx->mem_buffer != NULL)`), with or without `--auto`, since the planner's probe
  asked for the same width. 0 now means as wide as the context up to 8192 tokens
  (`RunConfig::ubatch_auto_max`), decided in one place the session, the probe and the planner
  share, and the probe measures at that width. `--auto` still plans from the whole context: the
  probe's per-token cost is measured at the run's context, so a wider graph is priced by extending
  it, and the plan keeps the one-pass prefill of a long prompt where the memory takes it, narrows
  where it does not (at 32768 that host's buffers would be about 6.9 GB), and holds a device's graph
  at `ubatch_max_device`. The width the plan picks is the one the session opens with, and the run's
  CSV header records that width rather than `0` ([telemetry.md](docs/telemetry.md)). At 32768 the
  same model loads.
- **An image a projector reads both ways no longer fails half way through the prefill.** Some
  projectors' image tokens attend to each other both ways, and llama.cpp takes such an image in one
  pass of the graph, so one wider than the graph could not be decoded. With a projector and
  `--image-max-tokens` set, neither the default width nor the plan now goes narrower than that cap
  (where a device computes the graph, its 8192-token bound wins);
  a width set by hand that an image does not fit is refused before the image is encoded, naming
  both numbers and the setting to change ([hardware-planning.md](docs/hardware-planning.md)).

## [0.41.2] - 2026-11-11

### Added
- **A page the agent wrote can reach the internet in the preview** (`--preview-network`). The
  workspace preview loaded nothing from anywhere, so a page that takes anything from the network,
  a library from a CDN, a font, data it fetches, showed its HTML around an empty or black canvas
  while the same file worked opened directly. On a server listening on loopback only (the desktop)
  the preview now reaches https hosts as any page a person opens does, for every kind of load;
  beyond loopback it stays shut. Either way it stays sandboxed in an opaque origin, apart from the
  UI, the key and this server's API. `--preview-network on|off` overrides the default (`auto`)
  ([server-api.md](docs/server-api.md), "Security model").
- **Tool calls stream while the model writes them, to every client.** A call was sent once the turn
  had been parsed, so a local model writing a 21 KB file at 4 tok/s showed nothing for 34 minutes:
  the desktop UI an answer frozen on its first sentence, and an external agent a silent stream. The
  per-token parse that already separated the reasoning now also reads the calls being written, with
  the model's own template, so no tool, model or call format is named anywhere, and each endpoint
  sends them in its protocol's own form: `tool_calls` deltas on `/v1/chat/completions`,
  `input_json_delta` on `/v1/messages`, `function_call_arguments.delta` on `/v1/responses`
  ([server-api.md](docs/server-api.md)). The agent shows a call as its tool's card from the first
  piece, `composing`, with its title as far as the arguments go and the size written so far, and the
  same card then runs it ([agent.md](docs/agent.md)); a conversation routed to a provider gets the
  same card from the provider's stream. A call opens once its arguments begin, keeps the id it
  opened with, and its arguments are only ever appended to (the parser's own contract, which
  llama.cpp's server streams by too); a template the partial parse cannot read sends its calls
  whole, as before.

### Fixed
- **A page's own script runs in the preview, as the security model says.** The preview route set a
  second policy of its own, without `allow-scripts`, over the one the security model describes, so
  no script ran at all, inline or not: a page built in JavaScript showed only its static HTML. The
  route now leaves the policy to the one place that sets it for every preview response.
- **`bmoe-server --auto` starts instead of exiting with `unknown arg`.** The help offered "the
  bmoe-cli flags", and `--auto` is how `bmoe-cli` plans a run, but the server took only the engine's
  parameter table. It now takes `--auto` and `--no-auto`, for one run over the saved choice (on by
  default, as before), the way engine parameters given at launch hold; a choice made from the UI
  replaces it. The help now says which flags it takes: the parameter table's, not `bmoe-cli`'s own
  run options ([server-api.md](docs/server-api.md)).
- **`write_file` no longer reads the model back the file it just wrote.** Its result was the whole
  diff, which for a new file is the content the call carried, up to the 12 KiB result cap. A local
  model writing a 677-line page read 12 KiB of it back, ran out of context, and its next call was cut
  off after 131 characters. The result now states the effect: created or replaced, lines, bytes, and
  for a replaced file how many lines the changed span had and has. The card still shows the whole diff;
  `edit_file` still answers with its diff, which tells the model where each edit landed.
- **A second load no longer decodes a whole session at half speed to time a placement that cannot
  win.** Since #524 the device expert cache is kept across loads by measurement: the first load times
  the cache, the second the capacity fitter's placement. On a 12 GB card with Qwen3.6-35B the second
  load decoded at 37 tok/s against 68 in v0.40.3, timing a placement whose ceiling was 55 against
  the cache's measured 73.5. That ceiling is now computed before the second load, from the rates this
  machine probed and the bytes the model reads. It covers the experts the fitter left on the host at
  the host's rate and the rest at the device's, and leaves out crossings and overheads. The fitter's
  placement is timed only where that ceiling, plus a quarter for a probe that reads low
  (`rate_ceiling_slack`), beats the cache by the 10% margin. Elsewhere the cache stays, and the plan
  says why ([measured-planning.md](docs/measured-planning.md#step-4-device-memory-as-a-tier-of-the-expert-cache)).
- **A discardable cache no longer loses its budget for good** ([#550](https://github.com/Helldez/BigMoeOnEdge/issues/550)).
  On a 16 GB Mac, 10-turn chats with Qwen3.6-35B-A3B Q4_K_M decoded 17.0 and 18.2 tok/s against 15.5 and 16.0 on 0.41.1,
  with 4.6-5.6 GB of cache against 2.5. With Gemma-4-26B-A4B Q4_0, 0.41.1's second session fell to 10.9 tok/s at 0.8 GB
  after three brakes, and the fix held 20.9 at 5.3 GB. Swap stayed at 0. None of the three rules names a platform, a model
  or a quant:
  - **A device prefill's slots borrow from the cache and give it back.** The prompt's end used to set the budget the kernel
    had left as the cache's new one, so every turn of a chat lowered it.
  - **The brake lowers a discardable cache and keeps the owner's budget as its ceiling.** The cache climbs back once the
    kernel has been quiet, and each brake doubles the wait. An ordinary cache is braked as before.
  - **The offer window follows the kernel.** It doubles while nothing is dropped and narrows at the first drop or brake,
    never past the younger half of the cache's ages, so a hot expert stops paying an offer and a reclaim on every reuse
    when nothing is taken ([cache-sizing.md](docs/cache-sizing.md)).

## [0.41.1] - 2026-11-11

### Fixed
- **A collapsing thread count no longer stutters a phone's first answer for 20 s.** On a 12 GB
  phone with Qwen3.6-35B, the knob trial still ran eight decode threads against four for a whole
  window, nine tokens at 2.4-3.0 s each against 0.11 s. Two changes, neither with a constant of its
  own:
  - **Counts the sweep already answered are not tried.** A count above the incumbent that the plan's
    thread sweep measured short of the 10% margin over it, with every core to itself, cannot win
    beside the expert reads, which take cores of their own; the plan's `trial-threads` note names
    the counts it skips. A count below the incumbent is still tried. On the Mac the sweep picked 8
    and measured 10 short; decoding confirmed it (10 threads 19.7-20.2 tok/s, 8 threads 20.7).
  - **A candidate's window is cut once it is decided:** more than half of its tokens past the
    incumbent's whole range and its seconds past what the window may spend inside it. On the phone's
    figures the collapse costs six tokens instead of nine; a stall over half a window is still
    measured through ([hardware-planning.md](docs/hardware-planning.md)).

## [0.41.0] - 2026-11-11

### Added
- **The graph width decided across loads, by this machine's own requests.** Where every layer is on
  a card, the experts do not all fit and the card's compute buffers are past its share, a narrower
  graph gives the experts more of the card, and prefills a long prompt in more passes. On two 24 GB
  cards with GLM-4.5-Air the narrow graph decoded 19.4 tok/s against 14.2, and the wide one prefilled
  a 9.5k-token prompt several times faster. A load times the full width and the next the narrow one,
  each its decode, its prefill of the prompts longer than the narrow width, and the requests it
  served. The plan after keeps the side faster on those requests, past the planner's 10% margin.
  Parameters `--trial-width` and `--trial-width-narrow` (set by the plan). Gate G24c.
- **The device prefill reads what the expert cache holds** (`--no-prefill-from-cache` turns it off):
  an expert the cache has is copied from RAM into the device's slot instead of read from flash again.
  On the Mac's GPU, four 4k-token documents read 297 → 178 GiB from flash and prefilled in 31.9-33.2 s
  against 50.4-73.7 s, the same text. New counter `prefill_dev_cache_mib` in `BMOE_DONE`,
  `BMOE_DECIDE` and the CSV trailer ([npu-prefill.md](docs/npu-prefill.md)).

### Changed
- **The expert cache no longer makes the machine write swap.**
  - **The problem:** a pinned cache cannot be swapped, so under memory pressure the kernel swaps
    every other process instead. On a 16 GB Mac, `--auto` pinned about 9 GB and the SSD took
    0.6–1.8 GB of swap writes per 512-token answer, against 0.13 GB in 10 idle minutes. Flash wears
    with writes.
  - **The fix:** where the platform lets a process offer memory for the kernel to drop rather than
    swap (Darwin purgeable objects, Linux and Android `MADV_FREE`), the cache is offered instead of
    pinned. An expert no layer used in the last pass is handed over.
    A lookup takes it back first, and reads it again from the model file if the kernel dropped it.
    Each drop also lowers the budget, so a cache larger than the machine will let it keep settles
    instead of churning. Once a pass of the model goes by without a drop, the budget grows back,
    only as fast as misses need room and never past the planned budget. A passing pressure spike
    therefore does not leave a long session slow.
  - **Measured:** same machine, alternating arms. Swap writes went to 0 in every run, and decode was
    18.9 / 17.9 / 14.9 tok/s against 16.2 / 14.5 / 16.8 pinned.
  - **What changes for users:** on by default; `--no-cache-discard` restores the pinned cache.
    `--auto` no longer sizes an offered cache to the lockable total. The run summary and the
    server's `done` event report `cache_discarded`: how many experts the system dropped. A dropped
    expert also leaves the cache's accounting, so `resident` is what RAM still holds.
  - **Tests:** byte-identity gates G21a–d drop every offered entry at once (`--cache-discard-drop`,
    debug), on the serial and the overlapped two-wave paths and under a prompt admitted cold (a
    dropped entry a prompt reads again enters at the cold end, like that prompt's other misses), and
    check that the re-read path ran. A device prefill copying from the cache reads an offered entry
    from the file instead, since its bytes may be gone.
  - **Not on Windows yet.** `OfferVirtualMemory` unmaps an offered range at once, and the offer and
    the reclaim cost microseconds per page on every reuse: on a 15 GB PC decode fell from 3.7-4.8 to 2.2-2.9 tok/s, the whole gap in
    cache management. The cache there stays ordinary memory, as before, and G21 is skipped.
    ([cache-sizing.md](docs/cache-sizing.md))
- **The expert cache evicts by decayed frequency** (`--cache-half-life`, 8 tokens by default; `0`
  is the LRU it replaces). Below one token's worth of experts LRU evicts what the next token reads
  first and hits nothing; the new default keeps what recent tokens shared. On a 16 GB Mac with
  Qwen3.6-35B-A3B and a 440 MiB cache: 0 % → 27 % hit, 6.1 → 8.5 tok/s, the same text. Above that it
  reads 1 to 14 % less in replays of five models' recorded routing, and 4 to 5 % less measured. The
  planner prices the cache with the same policy, so `--auto` sizes the cache it will run
  ([cache-sizing.md](docs/cache-sizing.md#the-eviction-policy)).
- **A long prompt prefilled on the CPU no longer flushes the cache.** From 32 tokens wide, a graph's
  misses enter at the end the cache drops first (`--no-cache-prefill-cold` restores the old
  admission): four 4k-token documents on the Mac read 423 → 211 GiB, prefill 17 % faster, the same
  text.
- **The byte-identity gates run in the Windows CI job** (#234), which only compiled before: MSVC,
  the overlap gates with the expert-ready hook required, as on Linux. The two daylight-saving
  scheduler checks stay POSIX's, since the Windows C runtime reads no zone names from `TZ`.
- **The README shows opencode's settings first.** Under "Coding agents", `README.md` and its five
  translations open with an `opencode.json` that adds the server as an OpenAI-compatible provider,
  with the 32768-token context the paragraph above it names, then Claude Code and Codex CLI. Before,
  opencode had one sentence after the other two's settings.
- **The tour plays in the README.** The "Watch the tour" link pointed at an MP4 release asset, which a
  browser downloads instead of playing; the video is now a GitHub attachment that plays in the page,
  under the device GIFs, in `README.md` and its five translations (which had no link to it).

### Fixed
- **The knob trial drops a candidate that collapses after one window, not two.** On a 12 GB phone
  with Ling-3.0-tiny Q8_0 and `--auto`, the first answer tried 2 and 8 decode threads against 4.
  Eight threads ran about 2 s a token against 0.1 s (12 s of CPU a token), and the trial still ran
  it for two full windows, about 36 s of near-frozen decode the user saw as stutter, because only
  the count of losing rounds could end a candidate. A candidate now also stops after a single window
  whose fastest token is slower than the incumbent's slowest token in the trial by more than the
  incumbent's own range (slowest over fastest) and the 10% margin. No constant is fitted: the bound
  is the noise the trial measured on the incumbent, and a stall elsewhere in the machine, which
  slows some tokens of a window rather than every one, is still left to the median. A 5-30% loss
  overlaps the incumbent's tokens and is settled by the median as before; the abandoned round stays
  on record as the loss it measured. The log line says which rule ended it.
- **The planner no longer refuses a prefill device for a cache that is already off** (#508). It
  required the expert cache to stay at least one token cycle with the device armed, without asking
  whether it was one without it, so a run whose cache was off (under a token cycle) refused every
  device, and the plan blamed the cache. Each check is now measured against the run without the
  device: a cache that streamed keeps streaming, the dense set and the cache keep their protection,
  and what decode holds still fits what the process may hold (or, where a forced pin left the ledger
  open, no more than it did). The reason names the check that failed.
- **A prefill device that takes the expert cache away is priced, not refused.** On a 12 GB phone with
  Qwen3.8-Flash-Next Q2_K (125B, streamed) the plan refused an NPU it measured at 3.0x the cores
  because with it the 988 MiB cache fell under the 914 MiB token cycle ("a prefill is paid once"),
  and the run then prefilled a 1054-token prompt on the cores in 122 s and decoded at 1.39 tok/s;
  the same phone prefilled Qwen3.6-35B's 1525-token prompt in 120-132 s on the cores and 16 s on the
  NPU. Whether the cache or the device is worth more is how the machine is used, so every load now
  records its request mix in the measured-knobs record (`mix_requests`, `mix_gen_tokens`,
  `mix_wide_prompt_tokens`, `host_prefill_tps`; older records still parse), and the plan prices a
  request both ways: its long prompts at the host's measured prefill rate or at that rate times the
  device's measured ratio, plus its answer at the decode each allocation predicts. The device is
  armed where it is cheaper by the 10% margin, and the decision gives both costs; with nothing
  recorded the cache is kept, as before, and the decision says the trade is unpriced. Gate G24e.
- **The Plan page no longer reads "+8314% against the 0.0 expected"** (#509). A prediction under
  0.05 tok/s was printed with one decimal as 0.0. Rates now get two significant digits where one
  decimal would read 0.0, and once measured and predicted are 2x apart the comparison reads as a
  ratio ("84x the 0.020 expected"), on Android and in the web UI alike.
- **A saved model whose file is gone is forgotten** (#510). The model a load asked for stayed in
  `settings.json` after its file was deleted (through the server or from outside it), and the Plan
  page offered to measure the machine "for" a model that was not there. `bmoe-server` now drops it
  at start and after a delete, so the UIs show their "choose a model" state; a model given with `-m`
  at launch is left alone.
- **Android: the keyboard's action key searches, and the bottom bars step aside while typing**
  (#511). The Hugging Face search and token fields search with the keyboard's Search key and the
  direct-link field downloads with Go, on the same terms as their buttons. While the keyboard is
  showing, the status line and the navigation bar are hidden app-wide instead of riding on top of
  it and covering the screen's own buttons; they come back when it closes.
- **Android: the network API key is shown whole** (#536). In Serve on the network, the key shared
  one line with Show, Copy and New key, and a portrait phone cut it after about 11 of its 24
  characters with no ellipsis: a key copied by hand from it was answered 401. The key now has its
  own full-width line, wrapping if it must, with the buttons below; Settings on the web UI and iOS
  get the same layout. On all three it reads in blocks of four, spaced by layout rather than by a
  character, so Copy (and a selection, where the text is selectable) still copies the raw key.
- **A settings file that does not parse is set aside on Windows too.** The agent store renamed a
  broken `tasks.json` (or any of its files) to `.bad` while the stream reading it was still open,
  which Windows refuses, so the broken file stayed and was read again on every start.
- **A client's settings file is shown in the platform's own separators** (`server/connect.cpp`):
  on Windows the path read `...\home\.c/config.toml`.
- **A device is judged against the exact result, not against the host.** The real-layer probe
  refused a device whose expert matmul differed from the host's by more than llama.cpp's NMSE bound,
  but two backends round differently, each quantizing the activations its own way. On a two-card
  box both cards were refused on GLM-4.5-Air's Q5_0/Q5_1 experts, so no device expert cache was
  armed, and the plan said they "do not execute" the expert matmul. The compared nodes are now also
  computed in double precision from the dequantized weights. A device passes if it is within twice
  upstream's per-op bound (1e-3) of that: upstream's 5e-4 compares a backend with the CPU, and it
  relaxes the bound where a backend quantizes the activations its own way. Those cards measured
  5.3e-4 from the exact result on GLM-4.5-Air's Q5_0/Q5_1 experts, while a wrong kernel is off by
  1e-1 or more. The host stays the reference where no exact result can be computed, or where it
  is not within the bound itself. The plan's log gives both distances.
- **The device expert cache is kept only where it measured faster.** `--auto` armed a cache of the
  experts used most on any card that computes them faster than the host, which is necessary and not
  sufficient: each miss crosses the link first. On two 24 GB cards over PCIe 3, GLM-4.7 (355B, a
  cache of a tenth of its experts, misses at 4.5 GB/s) decoded at 1.6 tok/s against 3.9 for the
  capacity fitter's placement. The two sides are now measured across loads, as the thread count and
  overlap are within one. A load with nothing measured arms the cache and times its decode (a
  `RateProbe`: the median of the trial's windows, after its longest settle). The next load times the
  fitter's placement, and the plan after keeps the faster, the cache holding within the planner's 10%
  margin. Each load's side is merged into the record the front-end keeps for the model and machine,
  which now merges measurements rather than replacing them. New parameter `--trial-device-cache`
  (set by the plan). Gate G25e: both sides timed, byte-identical, with a rate in the record.
- **The plan learns what decode costs on this machine.** Its decode price came from a probed matmul
  rate and a replay of the routing, and never from a run: on a 12 GB phone with Ling-3.0-tiny Q8_0
  the plan said 0.037 s/token at a 95% credited hit rate, the run measured 0.107 at 77-85%, with
  compute alone at ~64 ms a token, and the plan after the run still said 0.037 (a 16 GB Mac predicted
  0.073 against 0.054, a Windows PC 0.18 against 0.21). A one-token decode also pays per-op and
  thread-synchronisation costs the probe does not see. Every load now times its decode once the cache
  has settled (the knob trial's windows, after any trial): the compute per token with flash waits
  excluded, at its thread count, and the cache's hits at its budget, kept in the record the front-end
  keeps per model and machine. The next plan of the same configuration (same decode thread count,
  same device placement) scales every group's compute by the measured-to-predicted ratio, so the
  groups keep their relative prices, and scales the cache's credited hits to the ones measured at that
  budget, never past what the routing replay credits; a `decode-cost` decision says so. Without a
  record the plan is the one it was. Gate G24d.
- **A small card gets its expert cache at a long context.** The graph width (`--ubatch`) was checked
  against host memory only. On a card with memory of its own, a graph as wide as a 16384 context
  reserved 6.6 GB of a 12 GB card for compute buffers, so the capacity fitter left two layers on the
  host, the device tier found a dense part off the card and armed no cache, and `bmoe-server` decoded
  Qwen3.8-Flash-Next Q2_0 at 13 tok/s where the CLI, at a 2048 context, did 36.8. Where the fitter
  leaves whole layers on the host beside a card of its own, that card's compute buffers are now held
  to the same share of its memory as the host's are of the host's, each card against its own, and the
  fitter places again at the narrower width. On that card and context the server now picks 2048
  tokens and decodes at 32.9-36.1 tok/s with a 6.1 GB device cache. Where every layer fits the card,
  the graph keeps its width: on a 24 GB card a narrower one gave 7-12% more decode but cost a long
  prompt's prefill 24-28%, a trade left unpriced. The exception is a narrower graph that lets the
  whole model fit the card. The fitter is asked at the narrower width and the graph is narrowed only
  where it places every expert there: Qwen3.6-35B on a 24 GB card at a 16384 context went from a
  device cache at 137-139 tok/s to fully resident at 155-156, with a 9714-token prefill at 5594 tok/s
  instead of 4789. The plan now says "every layer" where the fitter places them all (it said "0 layers").
  Measurements: `docs/bench-data/2026-11-09-graph-width/` (12, 16 and 24 GB cards, #505 beside it on
  the 16 GB one). The plan also says why the device tier armed no
  cache when a dense part is off the card; before, it said nothing.
- **A card the wide graph left with no layer gets its graph narrowed too.** The graph-width rule
  held a card's compute buffers to its share of its memory only where the fitter had placed some
  layers there, so it skipped the shortest case: a graph as wide as the context whose buffers took
  the room of the first layer. On a 24 GB card with 12 GiB free, Qwen3.6-35B Q4_K_M at a 40960
  context placed 0 of 41 layers and decoded on the host at 12.5 tok/s, a 28.6k-token prompt waiting
  13 minutes for its first token. The rule and the second placement at the narrower width now cover
  a card with no layer on it: 10240 tokens wide, all 41 layers and a 5.2 GiB expert cache, 75-81
  tok/s and a first token after 8.4 s (`docs/bench-data/2026-11-10-zero-layer-width/`).
- **An offered expert cache is no longer smaller than it needs to be.** With the cache offered to the
  kernel instead of locked (`--cache-discard`), `--auto` took the full memory margin out of it: the
  margin is room for a reclaim that compresses or swaps, and the kernel takes an offered page back by
  dropping it, which writes nothing. The margin is now sized on what stays ordinary memory, one token
  cycle of the cache included (the experts the last pass used are not offered), as it already was for
  a locked cache. On a 16 GB Mac with Qwen3.6-35B-A3B Q4_K_M the plan's cache goes from 5449 to 6169
  MiB (the locked cache of 0.40.3 was 6076); on a 12 GB phone with 4.5 GB available the margin was
  452 MiB of Ling-3.0-tiny's cache. ([cache-sizing.md](docs/cache-sizing.md))

### Documentation
- One planner run on Windows, in `docs/hardware-planning.md`, the device probed in a process of its
  own on an integrated GPU among it, and the roadmap, platform and
  backend pages say what Windows still owes.
- **A 12 GB card run of the 0.40.2 release, with and without the CUDA pack**
  (`docs/bench-data/2026-11-09-rented-12gb-cuda-pack/`). Qwen3.8-Flash-Next IQ3_S on an RTX 3060
  class card with 128 GB of RAM: 16.0-17.5 tok/s with the pack extracted inside `bmoe-cli`'s folder.
  Without the pack, or with it extracted next to that folder, the run stays on the CPU at
  1.6-2.9 tok/s, which is what a user reported. `docs/platforms.md` now says where the pack goes,
  and the README's speed table has a 12 GB card row in every language.
- **The machines rented on 2026-11-09/10 in `docs/community-benchmarks.md`**: a 12 GB card (with and
  without the CUDA pack, and the server before and after #523), a 16 GB card with 23 GB of RAM
  streaming, a 24 GB card, a 32 GB card, and two two-card workstations with GLM-4.7 and GLM-4.5-Air.
  Each row names the build it measured. The GLM runs' plans, records and timings are in
  `docs/bench-data/2026-11-10-glm-two-cards/`.
- **The same card against Lucebox** (`docs/bench-data/2026-11-10-same-card-lucebox/`): one rented
  24 GB card, the same GGUF, client and prompts for both engines. Qwen3.6-35B-A3B: 135 tok/s against
  108, a 28.6k-token prompt's first token after 5.3 s against 37; with 12 GiB of the card free, 75-81
  against 51-76 (with #531). Gemma 4 26B-A4B: 107-115 against 106-109 on prose; Lucebox's per-model
  drafter decodes its code at 249-254. `docs/comparison.md` lists Lucebox and the run; the README's
  performance table gains the card's rows in all six languages.

## [0.40.3] - 2026-11-09

### Fixed
- **The desktop app starts again on Windows.** 0.40.2 loaded the notification-area icon with
  `LoadIconMetric`, which binds comctl32's ordinal 380, present only in the comctl32 version a
  process gets through a manifest; `bmoe-desktop.exe` carries none, so Windows refused to start it
  ("ordinal 380 could not be located"). The icon now comes through user32 at the same small size.
  CI and the release smoke now start `bmoe-desktop.exe` on Windows, so a missing import fails
  there rather than on a user's machine.

## [0.40.2] - 2026-11-08

### Added
- **Choose where models are kept** (#497). Models → "Where models live" changes the folder downloads
  land in and adds or removes other folders whose models are listed and loaded in place; in the
  desktop app with the system's folder dialog, in a browser by typing the path. A server setting
  (`PUT /api/models/folders`, kept in `settings.json`), so it is the same on every system and every
  UI that speaks the API, and it applies without a restart. Only a client on this machine may change
  it, since the server writes there; it is refused while a download runs, and a folder the server
  was started with (`--models-dir`, `--scan-dir`, as the phone apps start it) stays as it is.
  Models already downloaded stay where they are. `GET /api/models` says which folders are chosen and
  which the launch fixed (`folders`).
- **Check for updates on the phones** (#452): the Android and iOS apps have the button the
  desktop app has, in Settings, and nothing checks in the background either. The server reads the
  signed release feed when it is pressed; a newer release opens its page, where Android installs
  the APK over this one (models and settings stay) and iOS is built again from source. The Play
  flavor of the Android app shows none: a store updates it.
- **`docs/model-architecture-trends.md`**: where MoE model architecture went in 2025-2026 and what it
  means for streaming. Covers smaller and more numerous experts, attention with a fixed or sparse
  state, lookup tables addressed by token ids (Engram, the `qwen4exp` n-gram table), and routers that
  run before attention. Sets what other work reports against this engine's own measurements, says
  where they agree and where they do not, and lists what to build next, starting with
  token-addressed tables as their own storage tier and exact route-ahead on pre-gated models.
- **A coding agent end to end on a 16 GB laptop** (`docs/bench-data/2026-11-07-agent-pagoda/`,
  `docs/benchmarks.md`). The released 0.40.1 archive, `bmoe-server -c 65536` and opencode given the
  pagoda prompt from #462, Qwen3.6-35B-A3B (22 GB) streamed from the SSD: the page was written in
  23 min 46 s with no human input, one 11k-token prefill and then turns of 21-23 new tokens, the
  10 400-token write at 8.6 tok/s with an 86 % cache hit. The report has the plan, each answer, the
  agent's output and screenshots. A second run the same evening took 35 min 15 s, the model having
  first written the page to a folder its rules forbid; Claude Code on the same server gave up on
  the long write, since the stream stays silent while a tool call is generated (see the report).
- **The roadmap grows Serve on the network to reach your own devices from anywhere**
  (`docs/roadmap.md`): one feature, not a second server mode. Clients of their own, each with its
  key, a chat-only role and removal from the host, under one access policy for the LAN and every
  other way in; a peer-to-peer tunnel as one more way in, for a device outside the LAN; and
  Telegram, then Signal, as clients of the same kind. Each says what the research found and what is
  owed.

### Changed
- **`GET /api/update` says a newer release is out on every build**, not only on one the feed
  carries an installer for: `available` is now whether the feed's release is newer, and
  `installer` (null where there is none) whether the app can download it itself.
  `POST /api/update/download` refuses a build with no installer (`409` `no_installer`), and the
  web UI offers Download only where there is one. The phone builds name their target
  (`android-arm64`, `ios-arm64`).
- **The README draws how the planner decides.** Under "The planner", `README.md` and its five
  translations show one diagram: the machine and the model go into the plan, the plan places each
  weight on VRAM, RAM or flash, picks the device that reads the prompt and the one that generates,
  and sizes the caches and threads; the first answer is measured and what is faster is kept for the
  next load. One PNG per language in `docs/assets/diagrams/`, drawn by `scripts/plan-diagram.py`
  (macOS renders them with Quick Look; elsewhere it writes the SVGs). Image input moves to the end of
  the "What it does" list, and the five translations gain it: they had not listed it.

### Fixed
- **Garbled answers and a stall with `devices=all` on a phone.** With every backend registered and
  no layer placed on one, llama.cpp's own offload heuristic still handed a wide graph's host-weight
  ops to the GPU backend, which copies an expert tensor before the streamer rebinds it: wrong weights
  in the answer, and a boundary crossing per op. On a phone with its Vulkan and OpenCL backends
  registered, a 15-token prompt that answers in 22 s on the CPU alone had not produced a token after
  eight minutes, and a longer prompt came back as symbols. A streamed run with nothing placed now
  keeps every op on the CPU, as a run with layers placed under overlap already did; `devices=all`
  keeps the devices registered for what the plan places there and for the prefill device.
- **The knob trial halved the cache and tripled the first answer.** The trial runs a candidate
  thread count in windows of a real answer; on a phone with four fast cores the eight-thread window
  ran at ten times the seconds per token, and the cache brake, which reads every token's compute
  against the run's own reference, took that stall with one sampled page out as reclaim and halved
  the expert cache for the rest of the session (18.8 tok/s to 10.7 on the same prompts). The brake
  no longer reads a token decoded under a trial candidate, and a candidate stops being measured once
  the rounds left cannot make it a winner (two losing rounds of three settle the median), instead
  of running a third round that could only repeat them.
- **The loading count restarted on every screen change, and Plan showed the previous session's
  plan as the loaded model's while a model loaded, on every UI.** The seconds since a load began are
  now the server's: `GET /api/info` and the `state` event carry `load_elapsed_s` while a load is
  under way (planning included), and the web UI, the Android app and the iOS app count on from the
  value and the moment it arrived, so the same seconds show on every screen and survive a screen
  change. While a load is under way, each Plan screen says the plan of this load comes when the
  session opens and marks the one it shows as from before this load.
- **iOS chat rendering with the tested Apple Swift 6.4 toolchain.** Compile MarkdownUI alone
  without Swift optimization to avoid the observed `Markdown.Body` conformance abort when an
  assistant reply is rendered. The app and C++ engine keep their Release optimization, and
  vendored sources are unchanged. A model-free rendering app reproduces the optimized failure;
  turning off linker dead stripping does not avoid it. Keep the guard active for the 6.4.x
  compiler family until an upstream fix is known. By @gjjkbssg (#494).
- **Conversation Stop before the first token.** A local conversation's stop now reaches the
  session that owns its turn independently of the token callback, so an image's encoder and
  prompt prefill can observe cancellation before any answer is generated. A stopped round still
  waiting for the engine withdraws only its own place; it does not cancel another client's
  running turn. The engine reads the run's own atomic flag alongside its resettable cancel latch,
  without a polling thread; it borrows that flag only until the generation returns.
  By @gjjkbssg (#495).
- **A streamed turn is never silent for long** (`server/stream_keepalive.h`). While a turn ran, a
  stream wrote only what the model produced, and a tool call is sent once parsed, so an agent's
  long write (thousands of tokens) or a long prefill left the stream silent for minutes. Claude
  Code drops a stream silent for 300 s and asks again, and the same prompt brought the same
  silence: an agent writing a large file never finished. Now any 15 s of a turn with nothing to
  send gets the protocol's keep-alive (`event: ping` on `/v1/messages`, a `: ping` comment on
  `/v1/responses` and `/v1/chat/completions`), bounded by time rather than tokens, so it holds
  whatever the machine's speed, the model or the call's length.
- **The desktop app's icon on Windows** (#497). `bmoe-desktop.exe` carried no icon, so the taskbar,
  the shortcuts, the window and the notification area showed Windows' generic one. The executable
  and the installer now carry the app's icon, made from the same picture as the macOS and Linux
  apps by `packaging/windows/make-icon.py`; the notification area takes the small size this
  screen's scale asks for.

## [0.40.1] - 2026-11-07

### Added
- **`image-max-tokens`**: the most tokens one image may take, for a projector whose count follows
  the image's size (0, the default, keeps the projector's own cap). A camera photo took the cap's
  thousands of tokens, each prefilled like a prompt token, which on a phone, where image tokens are
  prefilled on the CPU, was twenty minutes for one picture; a few hundred reads the same scene in
  under one. Rendered in every UI's settings from the parameter table, like every tunable.
- **Images on the phones** (#484): the Android and iOS composers attach images, from the photos or
  the camera, with the web UI's rules: at most 8 in a message and 16 MB each, as removable
  thumbnails above the text until sent, a message of images alone allowed, the entries shown
  disabled with the reason while the loaded model reads none (`model.vision`), and a message shows
  the images it carried, which Edit and send again and Answer again send again unchanged. The
  apps send what `POST /api/conversations/<id>/messages` already takes; a photo from the iOS
  camera is encoded once as JPEG by the app, everything else goes as picked. The web UI is brought
  to the same rules on the way: its Image button now stays, disabled with the reason, while the
  model reads none; Answer again and an edit keep a message's images; a message of images alone can
  be edited; the first refused file is the one reported.

### Fixed
- **Stop during an image.** A cancel reached the engine only at a decode boundary, and an image's
  encoder has none: Stop pressed while a photo was encoded waited for the whole encoder. The
  encoder now stops where it is through the library's eval callback, and the turn ends as
  cancelled at once, on every UI and API.
- **An image paid again on every turn after it**, on a model whose memory cannot be cut anywhere
  (a recurrent or hybrid one, Qwen3.6 among them): the next turn diverges a few tokens past the
  image, where the template drops the previous turn's empty think block, and the reuse fell back to
  the checkpoint before the image, so the image was encoded and prefilled again. A checkpoint is now
  taken after every image, as at the end of a prompt; the turn after a photo prefills its own tokens
  only.
- **A projector that names another model is never paired with it.** The pairing by header fell
  back to the folder's only projector whatever its own header said, so a model with no projector of
  its own (a Gemma beside a Qwen `mmproj`) loaded the wrong one and warned about it. The fallback
  now holds only when one of the two headers carries no name; `GET /api/models` and the load agree.
- **A model is listed once, from where it really is.** A scan directory inside the models directory,
  or a models folder of links into shared storage (the phone's), listed the same file twice, once per
  path. `GET /api/models` now keeps one row per file on disk, the models directory's listing first.

### Changed
- **llama.cpp moves to upstream tag `v0.9.0`** (`cd959ba` of 2026-11-04), 164 commits past
  `8ca4060` (`docs/seam.md`). The fork branch `bmoe/expert-ready-hook-0411` is that tag plus the one
  expert-ready-hook commit, cherry-picked without a conflict: the hook still fires ahead of
  upstream's tiled `mul_mat_id` path, the only seam file upstream touched carries the new FP8 E4M3
  type and nothing near the scheduler's eval callback, and the backend directories are the same.
  No engine change was needed. All 41 host tests pass, the overlap gates included, and on a real
  35B model `--auto` prints the same greedy text as the previous pin at the same CPU time per token
  (two runs per build). What the tag brings this engine's users: Clover-35B-A3B, Mistral Large 4,
  Metis-1.6, DeepSeek V4.1 Flash, the LFM3 family, Nemotron Bolt 74B-A9B and Kolibri-1 among the
  new architectures, the FP8 E4M3 tensor type, and Gemma 4 E2B/E4B prefill work upstream.
- **Four community rows in `docs/community-benchmarks.md`**: a 96 GB mini-PC with Qwen3.8-Flash-Next Q2_K on the CPU-only and the Vulkan builds (#460, #462), and two phones from #177 (a 12 GB Snapdragon 6 Gen 1 class phone with flint 40B-A2.5B, an 18 GB phone with Qwen3.5-397B).

## [0.40.0] - 2026-11-06

### Added
- **Image input** (#250): a model loaded with its multimodal projector (the `mmproj` GGUF of its own
  conversion, paired by the two files' headers when it sits in the model's folder, or named with
  the new `mmproj` parameter) reads images. `/v1/chat/completions` takes `image_url` parts,
  `/v1/messages` `image` blocks and `/v1/responses` `input_image` parts, all inline as base64 (a
  URL to fetch is refused); the agent's messages take `images`, and the web UI's composer attaches
  or pastes them. A message carries at most 8 images, each of at most 64 megapixels (refused with
  the reason, before it is decoded), and only a user message carries one; a conversation routed to
  a provider carries none. `bmoe-cli --mmproj FILE --image FILE` does the same on a prompt. The KV prefix is
  reused through an image, so a conversation that holds one pays for it once; speculation is off
  while it does. `GET /api/info` says `model.vision` and `model.projector`, `/v1/models` adds
  `modalities`, a local model's listing names its `projector`, and a projector in a repository is
  now downloadable beside its model. Through llama.cpp's own `mtmd` library, unpatched: any model it
  knows, any quantization of either file, on every backend (`docs/server-api.md`, "Images";
  `docs/seam.md`). The plan prices the projector (#475): its file's size is a `projector` row of
  the memory ledger on the host, or, where the run uses a device with memory of its own, room the
  capacity fitter is told to leave on that device before it places a layer (so a partial placement
  on a small card leaves it too), and the server pairs the projector before it plans, not only at load. The
  projector goes on the devices by the rule the model follows: a layer placed on one means they are
  wanted.
- **The server as a service of the init system** (#472): `bmoe-server service install|uninstall|start|stop|status`
  registers a per-user service started at login and back after a failure, a systemd user unit, a
  launchd agent or a Windows scheduled task, whichever tool answers on the machine, with the server
  options and engine parameters given at install, parsed as a start would and refused at install
  when a start would refuse them. The install adds what a service needs: every path made absolute
  (the service starts from the executable's folder, not the install's shell), the data folder made
  explicit, a log file, `--autoload`, and a key file of its own making when `--host` reaches beyond
  loopback with no key. Two new server flags give the service what it needs of the server:
  `--autoload` loads the model the settings name at start and again when a request finds none
  loaded (the request waits for the load instead of a `503 no_model`), and `--log-file PATH` sends
  the console's output to a file, moved aside at 16 MiB. Each answer, whichever client asked, now
  leaves one line in the log with its tokens, speed, prompt size and time, context length, expert
  bytes read and cache hit rate, so a server that ran for a day can be read afterwards (#462 asked).
  `docs/server-api.md`, "Running as a service". The service text is rendered by pure functions tested in `bmoe_server_test`; the
  install itself is owed a run at a login on each platform.
- **Every setting explains itself** (#468, from #465): each row a settings form shows, and each the
  plan decides, carries `details` in `/api/params`, a sentence or two in plain words on when to
  change it and what it costs, which the web UI, the Android app and the iOS app fold under the
  setting's help behind More. Text only: no engine behaviour changes.
- **`scripts/build-host.sh` passes its arguments to CMake**, so a llama.cpp backend is one flag:
  `scripts/build-host.sh -DGGML_VULKAN=ON`.

### Changed
- **The CPU temperature is the server's, for every UI** (#465): `bmoe-server` reads the CPU's
  thermal zones where the kernel publishes them (Linux, Android) and sends `cpu_temp_c` on each
  `token` event, so the web UI and the iOS app show it beside the Android app. It is the mean of the
  sensors, not the hottest one, which read a few busy cores and sat well above what other monitors
  show. The Android app's own reading, and its battery stand-in, are gone; macOS, iOS and Windows
  publish no CPU temperature a process may read, so none is shown there.
- **The Mac and iOS builds run on macOS 15 runners**: GitHub retired the macOS 14 images on
  2026-11-02. The Mac release still targets macOS 14 (`CMAKE_OSX_DEPLOYMENT_TARGET`), so a Mac on
  Sonoma still opens it.
- **A raised context now lengthens the answer** (#460): the server's default `n-predict` was a fixed
  1024 tokens whatever the context, so a long answer stopped there even at a 64000-token context.
  `n-predict` takes `0`, as far as the context goes, and that is the server's default; a person's
  own value, and a client's `max_tokens`, still set the ceiling. The CLI's default is unchanged.
- **The server's default context is 16384 tokens**, up from 4096: a long answer can now fill the
  context, and at 4096 that left the next message refused. It is the size already recommended for
  clients, so a default load no longer warns. The memory comes out of the expert cache.
- **The README's How it works names the tiers as they are** (`README.md` and its five translations):
  VRAM on a graphics card, RAM, flash, and two tiers where the GPU shares the RAM (a phone, an
  Apple-silicon Mac). The decode-step figure, which showed RAM and flash only, leaves with
  `scripts/readme-diagrams.py`. Corrected on the way: the speed table is not all `--auto` (the oldest
  rows predate it), Codex CLI's settings say to export `BMOE_API_KEY`, ds4 runs on the CPU on Linux for
  debugging only, and the licenses list BSD too.

### Fixed
- **A cut-off tool call no longer breaks the conversation for good**: a call whose arguments the
  model never finished (a page cut mid-string by the context or a token limit) was refused, but the
  broken arguments stayed in the history, and the chat template, which parses every call's
  arguments, rejected the whole conversation at every turn after. The call is now refused with
  the parser's reason and what to do, the record keeps what was written, and the model is shown an
  empty object in its place; a conversation saved before this is healed the same way when it is
  next rendered (`docs/agent.md`, "Tools").
- **Metrics is always in Settings, on every front-end** (#465): it appeared only after a switch under
  Appearance, so a person looking for the measurements or the CSV recording found neither. The web UI
  shows the Metrics section always; on Android and iOS the Metrics entry is always in Settings and the
  CSV recording switch, Record, is inside it, beside the files it writes.
- **The Plan names a special value** (#468): a decision whose value means something other than its
  number reads as that meaning ("as wide as the context"), not "0 tokens". On Android, a Plan tile's
  unit sits under its figure, where beside it a narrow screen broke it mid-word ("credite d").
- **Closing the Android app from the recent apps stops the engine** (#465): its notification
  stayed, and the model held its memory, until a force stop. An engine shared on the network keeps
  running, since other devices are its clients.
- **An embedding table left mapped is no longer charged as dense memory** (#462). The planner hands
  the run the row-gathered embedding tables to leave mapped (`dense-mapped`), but the memory ledger
  still counted them in the dense set the `anon`/`pinned` policy copies, so the expert cache was sized
  short by the tables' size. On a 96 GB host with a 75 GB file and a 27 GB per-layer table, the cache
  stopped at 92% of an expert set that fits whole; on a 16 GB Mac with Qwen3.6-35B the cache gains the
  272 MiB `token_embd` table. Only where the reservation is the file's own count: a fitted device
  placement's host share is left as charged.
- **The desktop app starts its server on Windows again.** Before it starts the server, the app checks
  that the port is free by connecting to it, and took any failure other than a refused connection
  for something answering there. Windows retries a refused loopback connection for about two seconds
  before it reports it, past the check's one-second timeout, so every free port timed out and was
  taken for in use: the app tried ports 8765 to 8784, said "No free port", and never started the
  server. A connection that times out now counts as nothing answering, and the bind that follows
  still decides. `desktop_rules` caught it on Windows, where CI does not run the tests.

## [0.39.0] - 2026-10-29

### Added
- **How it compares** (`docs/comparison.md`, a section in `README.md` and its five translations). What
  each engine that runs MoE models larger than a GPU runs on - llama.cpp, Strata, ds4, colibri,
  KTransformers - which models, how it handles experts beyond RAM, and whether it configures itself,
  beside the decode and prefill speeds each reports, with the source and date of every figure. It says
  where the others lead (Strata and its Blackwell fork, two to four times faster where a model fits a
  gaming GPU and RAM) and where they do not; the CPU-beside-the-GPU work that gap calls for is in
  `docs/roadmap.md`.
- **A run with flash, RAM and a GPU cache all in play**: a 466 GiB file on a rented 96 GB
  workstation card with a 283 GB memory limit, so the experts fit neither the card nor the RAM.
  `--auto` put an 84.5 GB expert cache on the card and 207-215 GB in RAM, and decoded 6.2-6.6 tok/s
  over 1024 tokens from a cold page cache against 2.8 for llama.cpp's own `llama-completion`
  (`docs/bench-data/2026-10-28-rented-96gb/`, `docs/benchmarks.md`). The file keeps a table in a type
  upstream does not have yet, so the run used an experimental build, not the pin. A session of long
  prompts on that box was killed by its control group: the plan's margin does not yet cover a long
  prefill there.
- **The first run on ROCm: a rented 192 GB AMD datacenter card, the model resident**
  (`docs/bench-data/2026-10-28-rented-rocm/`, `docs/benchmarks.md`, `docs/platforms.md`, the README
  table). Qwen3.8-Flash-Next Q2_0 fits the card whole: `--auto` decodes 53.4 tok/s over 1024 tokens
  against llama.cpp's own 55.6-55.8, and long prompts prefill at 2.1-2.3k tok/s. With ROCm's clang
  the build hangs on ggml-cpu's AMX kernels; the bench notes give the line that builds the host code
  with gcc.
- **The agent, in the server** (`docs/agent.md`, `docs/server-api.md#agent`). A conversation held
  by the server can work in a folder a person adds (a workspace): list, read, search, write and edit
  its files, run commands, use the tools of MCP servers, and follow skills. Three modes say what
  it may do without asking (`ask`, `read_only`, `full`); an approval card carries the diff an edit will make, and nothing has run when it
  appears. Paths are confined to the workspace after resolving `..` and links; a command runs in
  the workspace with a time limit as one process group, killed on a stop; a short list of programs
  that only read runs without asking. A run goes on in the server with no page open and reports on
  `/api/events` (`conversation`, `item`, `delta`); rounds wait in the engine's turn line like any
  chat, and keep the prompt the KV holds. A context that runs short shortens the oldest tool
  results, and says so. Conversations, workspaces, tasks, skills' switches and providers are kept
  in `<data>/agent/`; a UI can import the conversations it kept before.
- **Skills**: `SKILL.md` folders shipped beside the server (`review-change`, `write-tests`,
  `summarize-document`, `explain-codebase`), written in the app, or kept in a
  workspace's `.bmoe/skills/`; switched on and off per name.
- **Tasks**: a prompt that runs on a schedule (once, every so many minutes, daily, weekly, in local
  time) as a conversation, read-only unless chosen otherwise, with approvals refused at once and
  reported.
- **Providers**: a conversation can run on any OpenAI-compatible chat service, streamed, with the
  tools as OpenAI tools. The key is stored in `<data>/credentials.json`, readable by its owner only,
  and never returned, logged or put on a command line.
- **Connecting other apps** (`GET /api/connect`, `POST /api/connect/<id>`, `catalog/clients.json`):
  the settings for Claude Code, Codex CLI, OpenCode, an OpenAI SDK program and Open WebUI, filled in
  for this server; the server writes Codex CLI's and OpenCode's settings files with a backup.
- **Other coding agents in a conversation** (`docs/agent.md`, "Other agents"): on a computer that
  runs programs, a conversation with a folder may be worked by OpenCode, Claude Code, Codex or Pi
  instead of the built-in agent (still the default), over the Agent Client Protocol. How each starts
  is the `acp` entry of its row in `catalog/clients.json` (OpenCode itself, the others through their
  published adapters, versions pinned). Its text, reasoning and tool calls become the
  conversation's items; the permissions it asks for are the mode's to answer, or an approval card
  with its diff; its file reads and writes are served inside the folder only. `GET /api/agent` says
  which agents are installed; the web UI's composer offers them before the first message.
- `--chat-only`: conversations are plain chat (no tools, no agent prompt, no workspaces or tasks),
  for the phone apps; `GET /api/agent` says so.
- `--skills-dir PATH` names the folder of bundled skills, for a package that keeps them elsewhere.

- **The agent in the web UI** (`docs/screens.md`). A sidebar with the server's conversations by
  folder and by date, the loaded model and every screen, folding to a rail and turning into a drawer
  on a phone. Conversations are drawn from the server's items and follow its `item`, `delta` and
  `conversation` events: tool calls with plain titles and states, consecutive calls summarised in a
  line ("Read 3 files, edited 2 files · +14 −3") and expandable, edits as diffs, approval cards
  that say nothing has happened yet, and notices; a past question can be edited and
  sent again. The composer picks the folder (the app's folder dialog, or a typed path), the mode
  (Ask first, Read only, Full access with a warning), the model (the local one or a saved provider)
  and reasoning. A resizable preview pane shows a file the agent wrote: a page or a drawing runs in
  a sandboxed frame, Markdown is rendered, code highlighted.
- **Skills, Tasks and Connect apps screens**, and a first-run setup: what this computer has in
  plain words, the graphics pack that applies, the catalog's model that suits its memory, its
  download, then a conversation. Settings gains Appearance (theme, text size), the desktop
  app's own preferences, Providers (the key is write-only), graphics backend packs with Install,
  and Check for updates.
- **Every word in one dictionary** (`ui/src/lib/text`): components name a key, never the text,
  and a test fails when the code names a key the dictionary lacks.
- **Desktop notifications** through the app's bridge when an approval waits or a run ends while
  the window is in the background.
- **A mock server for the web UI** (`ui/mock/server.ts`, `npm run dev:mock`): every route the UI
  calls, with made-up data and a short agent run on each message, to work on the UI with no engine.

- **The phone apps are chat apps** (Android and iOS, `--chat-only`): conversations are held by the
  server, through the same API as the desktop's, but are plain chat with no tools, no agent prompt,
  no workspaces and no tasks; the agent is the desktop's. The new look stays. **Answer again** is
  under the last answer: it sends the last question again through the edit route, as the web UI
  does. The empty chat says the model runs on the phone and leads to Models while none is loaded.

- **Settings show what a person sets** (web, Android, iOS alike). The parameter table marks the rows
  a form offers (`form` in `GET /api/params`): every basic row and the few deeper ones a person
  picks rather than the plan (which devices, speculative drafts, the context's precision, the
  active experts), 14 of 79. The rest stay flags of the command line; one the person set anyway is
  shown so it can be reset. The level filter, the per-level folds and the search are gone, and
  every card starts closed.
- **The desktop app serves the network too**, the phones' card first in Settings > General: the
  server listens on every address behind a key kept in `<data>/network-key` (this user only, New
  key replaces it), the window's page sends it as well, and what reaches files, commands and keys
  stays loopback-only. `platform::lan_addresses()` lists the addresses to show.
- **Settings gather what you set in one card**, "Set by you", first and folded like the others, on
  the three UIs: every value the person set, in or out of the form, each with its reset. The rows
  there leave their groups, so each row appears once.
- **The network reads no agent data**: listing workspaces (which name folders on the disk), skills,
  tasks, providers and the clients to connect is loopback-only now, like changing them.
- **The release feed has its key**: `server/feed_key.h` carries the public half of the Ed25519 key
  the release workflow signs `feed.json` with, so backend packs and updates read the feed. The
  installers stay without an Apple or Windows publisher signature; `docs/desktop-app.md` says how
  to open them the first time.
- **The Plan screen names its model**: "For <model file>" under the title on the three UIs, with
  Change to Models, so Measure says what it measures for.
- **The phones pick their theme** like the web UI: System, Light or Dark in an Appearance card
  (with the Metrics switch), applied at once, the system bars following it.
- **Serve on the network is a card of its own**, first in a phone's Settings: its state and address
  in the closed header; the addresses to copy, the key hidden until shown with New key (on iOS too
  now), the base URL a client needs and a warning that the traffic is unencrypted.
- **The engine's errors name no model family**: the MTP refusal said which models carry a head.
- **Metrics is a section of Settings**, shown once the Metrics switch is on (off by default; on a
  phone it also records the per-token CSV), instead of an entry of its own in the navigation.
- **The plan's memory bar tells its parts apart**: a six-colour series palette (`series-1` …
  `series-6`, light and dark, each 3:1 on a card) in place of theme colours that looked alike.

- **`bmoe-desktop`, the app's own window** (`desktop/`, `docs/desktop-app.md`). The web UI in the
  system's web view (the `webview` library, a pinned submodule: WKWebView, WebView2, WebKitGTK 4.1),
  with `bmoe-server` as its child process: started on the port of the app's preferences (the next
  free one when it is taken, said in a notification), restarted when it ends on its own, stopped on
  Quit, and stopping by itself when the app is gone (`--parent-pid`). `window.bmoeDesktop` gives
  the UI `info`, `pickFolder`, `notify`, `openExternal`, `setPrefs`, `restartServer` and
  `applyUpdate`, answered for the server's own pages only. A tray or menu-bar item (Open, Restart
  Server, Quit) with close to it on macOS and Windows, and on Linux where libayatana-appindicator3
  is found at build time; notifications, the system's folder dialog, one instance per user.
- **Backend packs** (`GET /api/backends`, `POST /api/backends/<id>/install`). CUDA and HIP leave the
  installers for packs of their own, which the app installs where one of a pack's driver libraries
  loads: downloaded, size and SHA-256 checked, the archive refused if an entry would leave its
  folder, unpacked into `<data>/backends/<id>/`. The engine loads modules from each folder there
  after the executable's (`register_backends` takes the folders; `docs/backends.md`), so a
  read-only install takes packs too.
- **Updates on request** (`GET /api/update`, `POST /api/update/download`): the installer of a newer
  release, checked, for the app to run. Nothing reaches the network unless a person asked.
- **A signed release feed.** Every release carries `feed.json` (`scripts/make-feed.py`, packs from
  `packaging/packs.json`) and its Ed25519 signature, made with the repository's `FEED_SIGNING_KEY`;
  the server checks it against the key compiled in (`server/feed_key.h`, Monocypher vendored for
  the check) before it believes a byte of it. The release does not go out with an unsigned feed.
- **One installer per OS runs the app**: `BigMoeOnEdge.app` (its main executable `bmoe-desktop`, the
  Swift launcher gone), the Windows setup and the AppImage (`--server` for the server alone).
- **One-line install of the command-line tools**: `scripts/install.sh` and `scripts/install.ps1`,
  attached to each release, install `bmoe-cli` and `bmoe-server` with its UI into the user's folder
  and onto `PATH`, the archive checked against the feed. The `bmoe-cli` archives now carry the
  server and the web UI; the separate desktop archive remains for the NPU build only.

### Changed
- **A shorter, plainer README** (`README.md` and its five translations): what it does, install, use and
  how it works in short sentences. The planner section shows the Plan screen on a 16 GB Apple-silicon
  laptop (`docs/assets/screens/plan-mac.png`) in place of the drawn plan, the speed figure goes since
  the table says the same, How it works names the three tiers (flash, RAM, a card's own memory), and
  How it compares is one row per platform and feature. The translations catch up with the desktop
  app and the agent. `scripts/readme-diagrams.py` draws the decode step alone, without the font the UI
  dropped.
- **llama.cpp moves to upstream `8ca4060` of 2026-10-28**, 132 commits past `d88040c`
  (`docs/seam.md`). The pin is still upstream plus the one expert-ready-hook commit; the 37 gates pass
  on it.
- **The Android chat renders Markdown with multiplatform-markdown-renderer** (0.41.0, Apache-2.0),
  GitHub-flavoured: tables (bordered in the line token, cells wrapping, scrolling sideways when
  wide), task lists, strikethrough and autolinks now render, in the app's tokens and fonts. No image
  loader is included, so an answer still fetches nothing, and HTML is not run; a link opens on tap.
  The hand-written parser is gone. The app now builds with Kotlin 2.3 and its Compose compiler
  plugin, AGP 8.13, Gradle 8.13, compileSdk 36 and Compose BOM 2026.06.01 (minSdk and targetSdk
  unchanged), which the library requires.
- **The iOS chat renders Markdown with MarkdownUI**, GitHub-flavoured: tables (bordered in the line
  token, scrolling sideways when wide), task lists, strikethrough and autolinks now render, in the
  app's tokens. MarkdownUI 2.4.1 and swift-cmark 0.5.0 are vendored under `third_party/` and built
  as CMake targets; their network image loading is left out, so an answer still fetches nothing and
  runs no HTML. The hand-written parser is gone.
- **Engine messages name settings the way the reader sets them.** A refusal from `validate()` or a
  model that will not load names a setting as a `{key}` placeholder from the parameter table
  instead of a flag or a field (`n_ubatch=… exceeds n_ctx=…`, `--device-cache-mb`); one function,
  `name_params()`, renders it, as flags in `bmoe-cli` and as the settings form's labels in
  `bmoe-server` (config `error`, the load error, chat and decide failures, the plan's reasons). The messages say what
  to change in plain words, and a test fails on any `validate()` message that names a flag or a field.
- **A new visual language** (`docs/design.md`): slate surfaces with one cyan accent, light and dark
  following the system or the person's choice, Inter for words and JetBrains Mono for code (both SIL
  OFL, bundled), 8 px corners, 1 px lines, soft shadows, tabular digits for live figures, a visible
  focus ring and reduced motion honoured. Every token is listed with its hex for both themes, and a
  test checks every text pair against WCAG AA. The pixel logo stays as it is. Models, Plan,
  Settings and Metrics are restyled with loading placeholders and empty states; Metrics is a calm
  monitor of speed, disk reads, memory and the cache with their recent history.
- **Conversations live on the server.** The web UI no longer keeps them in the browser: those it
  kept are moved to the server once, then removed from the browser.
- **The preview of a workspace file has a policy of its own** (`docs/server-api.md`, "Security
  model"): `GET /api/conversations/<id>/file` answers with a sandboxing Content-Security-Policy that
  lets its own script run in an opaque origin and reach nothing, framed only by the UI; the UI's
  policy gains `frame-src 'self' blob:` for that frame.

- **The phone apps take the agent and the new look.** Android and iOS drop the pixel style for slate
  and cyan, light and dark following the system: Inter for text and JetBrains Mono for code (SIL
  OFL, bundled with the licence; the pixel fonts leave the apps), an 8-point corner, 1-point lines
  and a soft shadow, Material 3 on Android and the system's own idioms on iOS. The pixel logo stays.
  Each app keeps its colour values in one tokens file (`ui/Theme.kt`, `Design/Theme.swift`).
- **The chat on a phone is the server's agent** (`docs/agent.md`): conversations held by the engine
  process, rendered from its items (Markdown answers, folded thinking, tool cards with their state,
  runs of tool calls folded under one counting line, diffs, approval cards, notices), with
  edit-and-resend and Stop, and a composer that picks the mode (Ask first, Read only, Full access),
  the model (the phone's or a provider's) and the folder. The conversations the apps kept on the
  phone are handed to the server once and deleted only when every message arrived.

- **Local-only routes are one list** (`local_only_routes()`, `server/access.h`), enforced before
  routing with `403` and `code: "local_only"`; deleting a model and adding one from a link moved
  onto it, with the pack and update routes.
- **The built-in agent follows llama.cpp's agent design** (`docs/agent.md`), so a model used to one
  works with the other. Its tools are llama.cpp's server tools by name, parameters and results:
  `read_file` (`start_line`, `end_line`, `append_loc`), `file_glob_search` (`include`, `exclude`,
  `type`, `max_depth`, `limit`) in place of `list_files`, `grep_search` (a regular expression or a
  literal, `include`, `exclude`, line numbers, case, context lines) in place of `search_files`,
  `write_file`, `edit_file` with `edits: [{old_text, new_text}]` (several exact, unique,
  non-overlapping replacements at once), `exec_shell_command` (`timeout`, default 10 s and at most
  120, `max_output_size`, its output ending `[exit code: N]`) in place of `run_command`, and
  `get_info`. Workspace confinement, the modes and their approval cards with diffs, the read-only
  command allowlist, the process-group kill on a stop and the repeated-failure stop are unchanged.
- **MCP servers** (`docs/agent.md`, "MCP servers"): `<data>/mcp.json`, or the file
  `--mcp-servers-config PATH` names, in the common `{"mcpServers": {"<name>": {command, args,
  env}}}` format, starts stdio servers the first time their tools are wanted and keeps them for the
  server's life. Their tools reach the agent as `<server>_<tool>` (a name already taken is left
  out), only in a conversation with a workspace and never for a request from the network; a call
  is approved like a change (a card in `ask`, refused in `read_only`, run in `full`).
  `GET /api/agent` lists the servers, their state and their tools to a local client. The JSON-RPC
  line wire is one class for ACP and MCP (`server/json_rpc.*`).
- **The system prompt is short** (under 4,000 characters with the tools apart, checked by a test)
  and carries the workspace's `AGENTS.md`, its first 8 KiB, when the workspace has one.

- **The README's speed table is grouped by hardware, in whole tokens per second.** `README.md` and its
  five translations list each machine once (phone, iPhone, Apple-silicon laptop, Windows laptop, two
  NVIDIA desktop cards, an AMD datacenter card), with its memory and where the experts are read from
  (flash, RAM, GPU). The phone rows of gpt-oss-120b, Qwen3-30B-A3B and Gemma-4-26B-A4B and the
  laptop row of Qwen3-Coder-30B-A3B repeated what the others show: they are in `docs/benchmarks.md`
  now, with every exact figure. `scripts/readme-diagrams.py` labels its
  figures the same way (the bars keep the measured values). The description catches up with what
  shipped since 0.36: CUDA and HIP among the released backends, the device memory as a tier of the
  expert cache, plans from the model's own routing record, and the coding agents the server serves.
  The translations also gain the CUDA and HIP accelerators and the rented-card runs they lacked.

### Removed
- The agent's `fetch_url` and `web_search` tools, the `web-research` skill and the per-conversation
  web approval: the web is an MCP server's job now.
- `delegate` and helper conversations (the `helper` item, a conversation's `parent`, the UI's helper
  row): one run per conversation.
- **The Obtainium link for Android.** `README.md` (and its translations), `examples/android/README.md`
  and `docs/platforms.md` no longer point to an Obtainium entry: its redirect page depends on the
  browser handing the link to the app, which often does nothing, and Android's developer verification
  (from 2026-2027) makes a third-party installer a second thing that has to keep working. The APK is
  installed from the release page, as before.

### Security
- The agent's routes that reach this computer's files, processes or keys answer only to a
  connection from loopback, whatever `--host` and key (`403`, `code: "local_only"`); a message from
  the network runs with no file, command or MCP tools.
- A conversation with a workspace or a provider route is this computer's alone: from the network
  it is not listed, read, changed, deleted or stopped, and its events and the tasks' reach local
  event streams only. A client on the network may not give a conversation a workspace or a
  provider route, nor turn on full access.
- A run stops when the model repeats the same failing tool call three times, with a notice saying so.
- Commands that run without asking are only those that cannot run another program: `git` asks (a
  repository's configuration can make `git status` run one), and so do `sort --compress-program`
  and the abbreviated long options of the refused ones.

- **The first run on ROCm: a rented 192 GB AMD datacenter card, the model resident**
  (`docs/bench-data/2026-10-28-rented-rocm/`, `docs/benchmarks.md`, `docs/platforms.md`, the README
  table). Qwen3.8-Flash-Next Q2_0 fits the card whole: `--auto` decodes 53.4 tok/s over 1024 tokens
  against llama.cpp's own 55.6-55.8, and long prompts prefill at 2.1-2.3k tok/s. With ROCm's clang
  the build hangs on ggml-cpu's AMX kernels; the bench notes give the line that builds the host code
  with gcc.

### Fixed
- **An API client that never asks about thinking gets it again** (#448). Since 0.35.0 thinking was off
  unless a request turned it on, so an agent that sends no reasoning field (Pi with a hand-made model
  entry, for one) lost the reasoning it had on 0.34.1, and a quantized model then often answered with
  a tool call and no text. On `/v1/chat/completions`, `/v1/messages` and `/v1/responses`, a request
  that says nothing now thinks, unless the person set `think` at launch or in Settings; the apps'
  conversations, which do not use these routes, are unchanged.
- **A session's teardown no longer frees the gate weights under the router's prediction worker.**
  The worker could still be scoring a layer when the source's shutdown freed the dense copy it read
  from; TSan caught it on `main` in the Nemotron-H gate. The teardown now joins the worker first.
- **A row-gathered table larger than RAM is no longer copied beside the expert cache.** With a routing
  record, the plan priced the expert cache past the device's share on the record's curve, which is
  flat past the experts a few hundred tokens touched, so a 194 GB row-gathered table outranked
  it for 0.1 ms a token, was called resident, and was copied by the dense policy outside the ledger
  (417 GB committed against 215, the run killed when the cache filled). A row-gathered table now
  competes at the cache's linear credit; one the ranking does call resident is held back unless its
  bytes are charged or fit; and a table left mapped keeps `release-mmap` off (`docs/hardware-planning.md`).
- **The device expert cache fits itself beside the context.** The capacity fitter measures a graph
  without the cache, and with it a wide graph needs a layer's experts in the device's compute buffers:
  on a 24 GB card a 15.3 GB cache left a model's 2.4 GB of prefill buffers no room and the run
  could not start. The session now retries the context with the cache a quarter smaller at a time,
  down to one token cycle, and reports the size it kept.
- **`bmoe-server`'s launch flags outrank saved settings, as `--help` says** (#435). The settings
  layers applied a value saved by an earlier run after the flags of this one, so
  `bmoe-server -m A.gguf -c 32768` loaded the model and context `settings.json` held instead. The
  order is now defaults < plan < saved values < launch flags; a value set from a client while the
  server runs still replaces the flag's, as before.
- **An answer cut by a full context is said in the server's log** (#436). A request that fits is
  served with only the room its prompt left; an agent that summarizes its conversation near the limit
  then got a cut or empty summary and reported only that compaction failed, while the server logged
  nothing. It now logs a `warn` line with the tokens asked and given and the parameter that raises
  the context. The README and `docs/server-api.md` size an agent's context from its first request:
  measured on a 16 GB Mac, an agent whose first request is ~17k tokens failed to compact at 32768 and
  answered ten consecutive questions at 65536.

## [0.38.0] - 2026-10-27

### Added
- **A rented 16 GB card with 30 GiB of RAM, against llama.cpp and Strata**
  (`docs/bench-data/2026-10-27-rented-16gb/`, `docs/benchmarks.md`, the README table). The class of
  a home PC with a mid-range card, where Qwen3.8-Flash-Next streams: `--auto` decodes 19.3-20.8 tok/s
  over 1024 tokens with #431, 27 from the 768th token, against llama.cpp's own offload at 16.6-18.9
  over 256 tokens and Strata at 36-67 (50-66 over 1024). The prefetchers, predictive prefetch and
  route-ahead all lose beside the device cache, measured; the head drafting (`--mtp-head`) does not
  pay yet. What separates the two engines there is written down with the numbers. The README's table
  also gains the 24 GB card's rows of 2026-10-26.

- **An MTP head from a file of its own** (`--mtp-head FILE`). Some quantised files leave the trained
  head out (the GSQ-RCO quants of Qwen3.8-Flash-Next), and llama.cpp's converter writes it on its own
  (`convert_hf_to_gguf.py --mtp`). The head is opened as a model of its own, whole on the host, and
  drafts in a context that reads the target's hidden states, as llama.cpp's speculative driver does
  with a draft head; the target loads as it is. `scripts/fetch-hf-subset.py` fetches only the
  tensors a set of patterns names from a Hugging Face checkpoint, by HTTP range requests (each must
  come back as the range asked for), into a directory the converter reads like the checkpoint, so a
  head is a few GB of download instead of the whole model, eight range requests at a time.
  `scripts/convert-mtp-head.py` runs llama.cpp's converter with the pre-tokenizer name taken from the
  model file the head drafts for, where the converter's own table does not know the tokenizer yet.
  `docs/mtp.md` has the three commands. Measured on a 24 GB desktop GPU with Qwen3.8-Flash-Next:
  45.1 tok/s against 30.5-33.8 without the head.
  Where the plan arms a device expert cache, the head follows the experts to that device
  (`mtp-head-on-devices`, a measured decision) and takes its bytes from the cache, never from the
  target's layers; on a 12 GB card with 8 slow cores the head drafting on the host cost 35 ms of a
  65 ms token and lost to no head at all.

- **The stack measured on rented desktop GPUs** (`docs/bench-data/2026-10-26-rented-gpu/`,
  `docs/benchmarks.md`, `docs/community-benchmarks.md`). A 24 GB card, `--auto` only: Qwen3.6-35B
  resident on the card at 217 tok/s, Flash-Next 125B with its hottest 18 GB of experts cached on the
  card at 70, DeepSeek V4 Flash streamed from the drive at 9.3 with 94% hits. The same DeepSeek file
  through llama.cpp's own offload decoded at 18.5 from the same cold page cache, which is the margin
  rule of #419 and the control-group page cache of #418, both filed with the numbers. A 12 GB card
  on a 42.6 GiB control group: `--auto` armed the device tier and was killed at 43 GB (its host-side
  memory is not in the ledger, #424); with the tier off, Flash-Next ran resident at 15.5 tok/s, and
  the MTP head drafting on 8 slow cores cost more than it saved. With CUDA and Vulkan built together,
  the Vulkan device reported no PCI id, so the backends were not grouped and the tier priced the
  slower one (#421).

### Fixed
- **`--auto --overlap` no longer refuses to start when the plan does not stream.** Asking for
  `--overlap` keeps the capacity fitter's whole layers on the card instead of the device cache, and
  where what is then left on the host fits in RAM the plan turns streaming off, leaving `--overlap`
  set: the run stopped with `moe.overlap requires moe.enabled` (a 16 GB card with 30 GiB of RAM and
  Qwen3.8-Flash-Next). Every knob that acts only on the streamer's reads (`--overlap`,
  `--row-stream`, `--route-ahead`, `--predict-log`, `--predict-prefetch`, the overlap trial) is now
  turned off with a decision saying why wherever the plan does not stream.
- **`bmoe-server` loads a model the plan gives a device expert cache.** The server arms `--overlap`
  by default, and the device tier left it on beside the cache it armed, which the session refuses
  (`--device-cache-mb computes the experts on the device; --overlap waits for them on the CPU`): on a
  16 GB card every server load of Qwen3.8-Flash-Next failed where the CLI ran. The device tier now
  turns a default overlap off with a decision where it arms the cache; one the caller asked for
  still keeps the fitter's placement, as before.
- **The expert cache in RAM takes what the plan leaves unspent.** With a routing record, `--auto`
  sized the cache where the record's hit curve stopped rising and left the rest of the RAM idle; the
  record is a few hundred tokens, so its curve is flat past the experts those tokens touched, and a
  longer answer reads every expert it had not seen from the drive. On a 16 GB card with 30 GiB of RAM
  and Qwen3.8-Flash-Next over 1024 tokens, the plan's 15.7 GB cache held 83% and decoded 11.6 tok/s;
  22 GB held 96% and decoded 20.7 (27.5 over the last 256 tokens). The ranking still prices the cache
  on the curve against the resident groups; what none of them wanted now goes to the cache, with a
  `cache-remainder` decision. The planner test that asserted the old stop is updated.
- **The model files' read-ahead is handed back after load.** llama.cpp asks for the whole mapping to
  be read ahead when it loads (every non-lazy range), so a streamed model filled the page cache with
  bytes the run reads otherwise: on a 30 GiB box, 23 GB of one shard and 21 GB of the other. Under
  pressure the kernel swapped the expert cache out beside them, and the cache brake halved it twice
  (20.7 GB to 5.2 GB, the last 256 tokens of 1024 at 9.8 tok/s against 27.4 without). Where the dense
  set is held apart from the mapping (`--dense-weights anon` or `pinned`), the session now advises the
  kernel that the files' cached pages are not needed (`posix_fadvise DONTNEED`; a page still mapped
  stays). A no-op on Windows and Darwin.
- **Speculation's memory is in the placement.** The rollback snapshots speculation keeps in the
  target's context, and the MTP draft context's own state and compute buffers, were not in what
  llama.cpp's capacity fitter placed the model against, so on a card the fitter had filled the
  draft context's 0.9 GB of compute buffers ended the first prompt in a CUDA out-of-memory. The
  placement probe now hands the draft context to the fitter as the second model sharing the
  devices.
- **The tables the plan leaves mapped stay mapped.** The allocation prices the embedding group on
  its own lane, and where that lane is not residency (the graph gathers rows from it, so a copy buys
  bytes nothing reads) the run's `anon`/`pinned` dense policy still copied every dense tensor it was
  handed: a 28.8 GB per-layer table that "fits" by the kernel's count went into memory the ledger had
  sized the expert cache without, and on a 12 GB card's 42.6 GiB control group the run was killed at
  43 GB (#424). The plan now hands the run the tables it priced as mapped (`dense-mapped`, names read
  off the file's own grouping, a `[derived]` decision), the run holds them back as it holds back a
  tensor too large, and llama.cpp's lazy prefetch of such a table stays off. Nothing names a tensor
  or a size; a small table the allocation finds worth a resident copy is copied as before.

### Changed
- **The device expert cache is sized from the card's free memory, not from the fitter's whole
  layers** (#428). `--auto` used to turn exactly the bytes llama.cpp's capacity fitter gave whole
  layers' experts into `--device-cache-mb`, so the cache inherited the fitter's granularity: the
  memory left under one more whole layer was never used, and a card whose dense part fit with no
  whole layer beside it (the 8-12 GB class) got no cache at all. The placement probe now reads what
  the fitter left free on each card past its margin, off the same free figure the fitter planned
  against, and the cache takes it beside the experts' bytes. On several cards the budget is the
  largest whose share, split by layers as llama.cpp splits it, fits every card. The floor is the RAM
  cache's: one token cycle, under which a cache evicts an expert before the same token needs it
  again; below it the fitter's placement stands, and an MTP head on the device never takes the cache
  under it. Planner tests for the remainder, a card with no whole layer, a card under one cycle and
  two cards. Not yet run on a card.
- **The benchmark script measures the plan the planner learns, not only the first load.**
  `scripts/bench-report.sh` ran `--auto` once with nowhere to keep the model's routing record or
  the lossless knobs' verdicts, so its row was always a cold plan: the cache priced by a coefficient
  rather than the model's own hit curve, `--overlap` never armed, the thread verdict lost. The app
  and the server keep both, so a community row and an app row measured two different plans. The
  script now keeps the record under its output folder (`--routing-dir`) and runs twice: the first
  load records and measures, the second plans on the record and is the row for the table. Both are
  printed, each with its `mode:` line and its `plan: predicted ... measured` line, so a row also
  says how far the planner was from the machine. A third run is the second with `--overlap`
  pinned: overlap changes no output, the planner arms it only when its trial measured it 10% faster,
  and the row says what that margin left on the machine. `BENCH_RUNS=2` skips it, `1` reports the
  first load alone.
  The script waits between the runs (`BENCH_SETTLE`, 30 s): the kernel returns the first run's
  locked memory in the seconds after it exits, and a plan made before that sized a cache half the
  right one on a 16 GB laptop; when the second plan still saw much less memory than the first, the
  output says so. Numbers it prints are in the C locale, a decimal point in every language.
- **The plan prints the storage curve it priced on.** `--plan-explain` adds a `plan: storage:`
  line: whether uncached reads were in effect and the measured rate at each request size and lane
  count, with the refault price when measured. On macOS a shell cannot bypass the page cache, so the
  benchmark script's storage column there is this probe's one-lane rate at the engine's request size
  (read with `F_NOCACHE`), labelled as such, instead of a `dd` through the cache; the drive's name
  comes from `diskutil`. The Linux column stays the `O_DIRECT` `dd` probe.
- **The Plan screen is one screen on every front-end, and its figures arrive when the answer
  does.** The plan now lives in each UI's engine state (the web app's server store, the Android
  `Engine`, the iOS `Engine`), read when the server is reached, when a session opens and when a
  turn ends, whichever screen is open: before, each Plan screen held its own copy and re-read it
  only while it was the screen showing, so on a phone the measured figures appeared when you came
  back to it, not when the answer ended. The three UIs now share one layout: one banner for
  whatever went wrong with Measure again beside it, the measurement's stages, the Plan-before-
  every-load switch above the plan, the verdict with three figures (decode, cache hits, memory),
  Apply and Measure again together under them and nowhere else (the Android top bar loses its
  refresh icon, the iOS error loses its Dismiss), then memory, devices, decisions, the command and
  Copy diagnostic with the link to how the planner decides. The worst-case tile is gone from all
  three: `predicted.s_per_token_worst` is the cost model's own bound (one token with nothing
  resident, where every tier's saving is subtracted from), stays in the API and the diagnostic, and
  told a person nothing the expected figure did not. A decode figure is compared to the plan's
  prediction (`+26%`) only when the loaded model runs that plan.
- **`GET /api/plan` with a model loaded answers the plan Apply would apply.** With a model loaded,
  the load's plan is answered (`from_last_load`) only while nothing was measured after that load;
  `?cached=1` after a measurement made by hand with the model resident answers that measurement
  (`cached`), the one Apply applies, now with `measured` beside it too (before, a cached plan never
  carried the model's figures, so a Plan screen showing one never updated after an answer). The
  rule is `held_plan` in `server/plan_view.h`, with its test.

## [0.37.1] - 2026-10-26

### Fixed
- **The real-layer probe leaves integer tables out of the layer's matmuls.** A block's 2-D
  `.weight` tensor can be an integer index map (DeepSeek V4 Flash's token-to-expert table, `I32`):
  the graph gathers rows from it, no kernel multiplies it, and the CPU backend answers `supports_op`
  for such a matmul and then calls no kernel, so `--auto` and `bmoe-server` crashed at the probe on
  every DeepSeek V4 Flash file. A weight the probe prices is now one a matmul reads as floats, by
  ggml's own type traits.

## [0.37.0] - 2026-10-26

### Added
- **CUDA and HIP in the releases.** x86_64 Linux and Windows releases get a CUDA pack
  (`bmoe-cuda-<tag>-<target>`): the CUDA backend module with the NVIDIA runtime and cuBLAS it links,
  built from NVIDIA's redistributable archives checked against their SHA-256
  (`scripts/fetch-cuda-redist.py`), for every NVIDIA generation from Turing on. It is a download of
  its own, about twenty times the rest, so a machine without an NVIDIA card does not fetch it:
  extracted into the folder of an archive or of the installed app, it is loaded with the other
  modules (the read-only AppImage cannot take it; the Linux archive can). The x86_64 Linux archives
  and packages also carry the HIP module, built in AMD's ROCm image for RDNA 2-4 and the Instinct parts, and
  loaded only where ROCm 7 is installed. A module whose driver the machine lacks is not loaded, so the
  same download still runs on a machine with any GPU or none. The Windows x86_64 build now uses Ninja
  with the MSVC environment, which CUDA needs without NVIDIA's Visual Studio integration.
- **A device cache's misses uploaded from the backend's own host memory** (`--expert-host-buffer
  DEVICE`). The device probe now also times an upload from a buffer of the device's own host buffer
  type (page-locked on CUDA, Vulkan and SYCL), and where it beats the file's mapping by the margin
  and the host holds a second copy of the experts, `--auto` copies the resident experts into that
  memory at load, byte for byte, and points the expert tensors at it. On a 24 GB card,
  Qwen3.8-Flash-Next 125B: uploads 9.9 → 20.6 GiB/s, decode 63.5 → 72.6 tok/s, with MTP 75.5 → 89.4;
  the load takes 36 s instead of 4.4 for the copy.
- **One backend per card, the faster measured** (`--device-list`). Where two backends drive the same
  card (CUDA and Vulkan on an NVIDIA board, HIP and Vulkan on an AMD one), each registers a device of
  its own and llama.cpp keeps the first registered. The plan now reads the PCI id each backend reports,
  compares the backends of one card on the same measured rate (the model's own expert block where the
  real-layer probe ran on them), and lists another one only where it is faster by the margin; the
  fitter places on that list and every rule after it sees one device per card. A device of unknown
  identity is never grouped with another, and a card with one backend plans exactly as before.
- **The cost of a device measured on a real layer** (Step 3 of `docs/measured-planning.md`). The
  planner's compute probe now builds one layer of the model from the file's own tensors and bytes
  (the expert block as `mul_mat_id` over the layer's expert matrices, top-k per token, and the
  block's other matrices as plain matmuls) and runs it on the host and on every device at decode
  width and at prefill width, the result compared with the host's first: a device that disagrees is
  refused. Four facts come out of it: each backend's rate on the expert block and on the dense
  matrices at one token (`expert_gibs`, `dense_gibs`, the host's `host_expert_gibs` /
  `host_dense_gibs`), and the whole layer at 128 tokens, which replaces the synthetic wide matmul
  behind `--prefill-device` (kept for a file whose layer cannot be read). The synthetic GEMV stays
  for the thread sweep and the figures that mean it. `--plan-explain` prints the new facts per
  device.
- **A crossing that is measured everywhere, and priced into the placement.** The crossing is now
  timed the way the graph crosses at a layer boundary - one token's hidden state copied to the
  device, one op run there, copied back, each leg waited for - instead of by differencing a chain of
  ops through the scheduler, which read 0 on CUDA and left every discrete card's crossing unpriced.
  With it, `--auto` prices the layers the capacity fitter split - dense part on a device, experts on
  the host, two crossings a token each - against the same layers whole on the host, on the device's
  measured dense rate and crossing, and enters the saving in the ranking against the expert cache
  (`device-layers`, `device-crossing`). Where it is funded those layers come home and the device
  keeps its whole layers at the top; where the device saves more than the hops cost, the fitter's
  split stands and the plan says by how much.
- **Device memory as a tier of the expert cache** (Step 4 of `docs/measured-planning.md`, closes
  #378, supersedes #381). `--device-cache-mb N` puts llama.cpp's device-side expert cache in front of
  the experts the host holds, resident or streamed: the experts used most are computed on the device
  from a cache in its own memory, and a miss is uploaded from the host. `--auto` arms it where a device
  has memory of its own, every layer's dense part is on it, and it computes the model's experts
  faster than the host: the experts used most then live next to the fastest processor, as RAM holds
  what flash would read, in place of the fitter's whole layers whose experts wait on the host every
  token. The cache fills from use and needs no record of the routing; a recorded routing says in the
  plan how much of a token it serves. The device's isolated probe also measures the rate at which
  host memory reaches it one expert at a time (`upload_gibs`), printed with the plan. On a
  24 GB discrete card with a 125B model resident on the host, a 16 GB device cache decoded at 61.8 and
  62.8 tok/s over 256 tokens and 84-88 once settled, against 31.9 for the best whole-layer split and
  18.9 with the experts on the cores. Speculation now works beside it. Gates G25a-c prove the cached
  runs byte-identical to the resident placement (resident, streamed, streamed under n-gram
  speculation), and G2u that an unstreamed run's record is the routing a stream asks for.
- **The cache is sized from the model's own routing** (Step 1 of `docs/measured-planning.md`). A
  streamed session keeps the experts each MoE layer asked the cache for during its first tokens
  (`--routing-record`, default 256 decoded tokens and the prompt's last 256; it adds no graph nodes
  and changes no output) and returns it as a value (`Session::routing_record()`, `bmoe/routing.h`).
  `bmoe-cli --routing-dir DIR` and `bmoe-server` (under `routing/` in its data folder) keep it, one
  file per model named by a content fingerprint of the file (`model_fingerprint()`). The next
  `--auto` plan of that file replays it through the engine's LRU at every size up to the whole
  expert set: the model's hit curve (`ModelProfile::hit_curve`). The cache is then ranked against
  the resident groups along that curve and credited the hit rate it gives at the chosen size,
  tagged `[measured on this model]` and with a `cache-hits` decision saying what it was replayed
  from. Without a record, or with one for another model or top-k, the plan is unchanged: the
  linear credit stays for a first load. The replay matches `scripts/route-replay.py` to the third
  decimal on the archived phone traces (`routing` test), and a new gate (`G2r`) checks that a real
  session's record replays to the hit rate its cache measured. The same record ranks the hottest
  (block, expert) pairs (`hottest_experts()`), for a later device-side cache to warm from; nothing
  reads it yet. The on-device runs this is judged by are owed.
- **The thread count and overlap are measured on the first answer** (Step 2 of
  `docs/measured-planning.md`; #294). Where the front-end keeps the verdict (`bmoe-cli --auto` with
  `--routing-dir`, and `bmoe-server` always), the plan arms a trial instead of a guess:
  `--trial-threads N[,M]`, the core-class boundaries nearest the incumbent, and `--trial-overlap`.
  Once the cache's hit rate has settled, decode windows (`--trial-window`, 8 tokens) alternate
  between the incumbent and each candidate, every candidate window between two of the incumbent's,
  on the user's own answer; a candidate wins only if it decodes `min_backend_win` (10%) faster in the
  median of its rounds. Both knobs switch with the session open: the thread count through
  `llama_set_n_threads`, overlap by starting or stopping the streamer's first read lane worker and
  the expert-ready hook between two decodes (it needs every layer on the host). The winner stays for
  the session and is returned (`Session::measured_knobs()`, `bmoe/measured_knobs.h`); the
  front-ends keep it beside the routing record, a line per machine (`hardware_fingerprint()`) and
  engine version, and the next plan of the model starts from it, states `threads` and `overlap` as
  measured on this model, and measures nothing. `--io-threads` is left to the storage probe, which
  already measures it on the model's own file. Gate `G24` holds the output byte-identical while the
  trial switches, within one answer and across turns; the policy has its own test (`knob_trial`).
  With nothing kept and the feature off, the plan is unchanged. The on-device runs this is judged by
  are owed.

### Changed
- **The plan's hit rate is set against the decode's.** The line `bmoe-cli --auto` prints after a run
  compares the credited hit rate with the one measured over the decode alone (the figure a token is
  priced with), with the prompt-inclusive one in brackets; it used to show the cache's share of the
  expert set against the cumulative rate. `bmoe-server`'s `/api/plan` `measured.cache_hit_pct` is
  likewise the last turn's decode now. `RunSummary::cache_hit_decode_pct` carries it;
  `BMOE_DONE`'s `cache_hit_pct` is unchanged.
- **The device tier and the cost model read the real layer's rates.** `choose_device_tier` prices the
  split's host layers at the host's rate on the model's own expert block, where host and device were
  both measured on it (the synthetic GEMV read a 48-core host at 77 GiB/s while its decode's experts
  ran at about 12), and the allocation prices the host's expert and dense compute each at its own
  rate. Every comparison of a host with a device takes both figures from the same experiment, the
  GEMV's where either side lacks the layer. The isolated device probe's facts line is `v=2`, with
  `expert=` and `dense=`.
- **Speculative decoding works beside a prefill device** (GPU, NPU or any device the prefill path
  takes). The pair was refused outright, so `--mtp` or `--ngram` sent the prompt back to the CPU:
  on a 16 GB laptop a 1307-token prompt of a 35B-A3B read at 68-95 tok/s with `--mtp` against 474
  without it. The refusal is now the rule it stood for: a verify batch (`--draft` + 1 positions) is
  a CPU graph and must be narrower than `--prefill-min-tokens`, so it never reuses a graph the
  device ran, and the planner declines a device only on that width. The MTP draft context, which
  runs on the CPU's backends, walks each chunk the device ran with the weights at home and the
  slots kept. Measured on that laptop with Metal: the same prompt at 340 tok/s with `--mtp`, and
  decode at 19.5-21.5 tok/s against 17.8-18.4 without it. Gate G16d holds a device prefill with
  n-gram speculation byte-identical to the CPU's run.

### Fixed
- **The real-layer probe sizes its graphs for their leafs as well as their nodes.** A graph's size
  bounds nodes and leafs together, and every matmul of the probe brings its weight, input and
  selection as leafs; sized for nodes alone, a block that needs many copies to outrun the last-level
  cache overflowed it (`GGML_ASSERT n_leafs < size`) and aborted `--auto`, and `bmoe-server` with
  it, on a 35B-A3B on a 16 GB laptop as on a 125B on a 24 GB card. The tiny models of the gates
  never needed enough copies to show it. The thread count is now chosen on the resident path too:
  a plan whose model fits returned before the thread rule, so the layers the fitter left on the host
  kept the default count (4 threads of a 32-core box, 26 tok/s where 16 threads decoded at 47.5).
- **A run reserves the logit rows its plan charged, with a prefill device or without one.** The
  context capped the rows a graph may return at 128 only when a device ran the prefill, while the
  planner projected every run at that cap. Without one, llama.cpp reserved a vocabulary-wide row
  for every token of the ubatch, where the output layer is. On a 24 GB card holding most of a 125B
  model's layers, `--auto` placed what the ledger allowed and then could not create the context:
  2.1 GiB of output rows no longer fit in the card's memory. On a CPU-only run of a 35B-A3B at 2048
  tokens the same rows were 2028 MiB of compute buffer against the 436 MiB planned (#304), 312 MiB
  with the cap. The cap now holds on every session, and a perplexity pass is fed in pieces no wider
  than it.
- **A container's memory limit is the plan's limit.** Inside a memory control group with a finite
  limit, the residency budget was the machine's `MemAvailable` (103 GB on a rented box whose group
  allowed 85 GiB), so a plan could size itself past the point where the kernel ends the process.
  The budget is now capped by what the group and every ancestor it can see still allow, less what
  each holds and crediting its inactive file pages, for cgroup v2 and v1. A finite limit is also
  read as a share the process is ended for exceeding, which widens the plan's margin the way an
  app's own share does on a phone.
- **The cores a process can keep busy, not the machine's.** The core count every thread rule and
  sweep starts from was `hardware_concurrency`, which counts every core of the machine. It is now
  the CPUs the process's affinity mask allows, capped by a CPU control group's quota (cgroup v2
  `cpu.max`, v1 `cpu.cfs_quota_us`, rounded up). A container given 30.7 CPUs of 128 swept its
  threads over 128 and probed its rates in bursts it could not sustain; the count is now 31. The
  core classes are read over the CPUs the mask allows.

## [0.36.0] - 2026-10-26

### Added
- **Context checkpoints, as llama.cpp's server keeps them** (`--ctx-checkpoints N`, default 8, where the server keeps 32: Qwen3.6-35B-A3B's is 62.8 MiB and comes
  out of the expert cache's memory;
  `--checkpoint-min-step N`, default 8192). A chat turn whose prompt diverges from the cached one
  inside a state that cannot be cut (a recurrent state, a sliding window) used to clear the context
  and prefill the whole conversation again. It now restores the newest checkpoint before the
  divergence: the part of the state that cannot be cut, copied at the end of every prompt through the
  public state API into `common`'s `common_prompt_checkpoint`. It matters most for coding agents,
  whose clients resend each answer as text: with Claude Code on Qwen3.6-35B-A3B, five requests of eight
  re-prefilled their whole 12k-token prompt. A memory that cuts anywhere keeps no checkpoint. Gate G22
  checks the restore is lossless on a recurrent model, and that a model that cuts anywhere is untouched.
- **A quantized KV cache, with llama.cpp's flags** (`--cache-type-k` / `-ctk`, `--cache-type-v` /
  `-ctv`: `f16`, `bf16`, `f32`, `q8_0`, `q5_1`, `q5_0`, `q4_1`, `q4_0`, `iq4_nl`). The types are
  llama.cpp's own, through `llama_context_params`, which rotates a quantized cache's heads first.
  `q8_0` halves the memory a long context takes and `q4_0` quarters it, and on this engine that memory
  goes to the expert cache. **`q8_0` is the default**, where llama.cpp keeps `f16`: an 18-turn agent
  chat to 60k tokens on Qwen3.6-35B-A3B (16 GB laptop) decoded in 281-303 s at `q8_0` against 442-490 s
  at `f16`. Every type but `f16` changes the output, and the default was set without a quality
  measurement; `-ctk f16 -ctv f16` is the lossless run. The plan never picks a type; the capacity
  fitter projects the KV at the type the run allocates. The metrics CSV records both types in its
  preamble. A quantized V cache needs flash attention: where llama.cpp's backend refuses it, V falls
  back to `f16` with a warning instead of failing the run. Gate G23 checks streaming stays
  byte-identical to resident with an `f16` cache; every other gate now runs at `q8_0`.
- **The plan charges a chat run's context checkpoints before it sizes the expert cache**
  (`checkpoint-budget`, a ledger row of its own). Each checkpoint copies the part of the context that does
  not grow with its length. The placement probe reads that part off llama.cpp's own projection at the
  context and at half of it, with nothing taken from the architecture: 62 MiB on Qwen3.6-35B-A3B against
  the 62.8 a checkpoint measures, and nothing for a context that is all attention. Without the charge, a
  chat filled up to 502 MiB of checkpoints out of memory the cache had already been given. A run that is
  not a chat makes no checkpoints and is charged none.
- **Desktop packages that open with a double-click** (part of #385). `release-host` builds one per
  OS from the same staged folder the `bmoe-desktop` archive carries, and the archives stay for
  scripted installs and the CLI. The scripts live under `packaging/`.
  - **macOS:** `BigMoeOnEdge-<tag>-macos-arm64.dmg` holds `BigMoeOnEdge.app` and a link to
    Applications to drag it onto. The app's executable is a small launcher
    (`packaging/macos/launcher.swift`). It starts `bmoe-server` from inside the bundle, with the web UI
    and the catalog from its Resources, and opens the page. While the server runs, the app sits in
    the Dock and the menu bar with Open in Browser, Show Log and Stop and Quit. Quitting it, from
    any menu or with SIGTERM, stops the server. If a server already answers on the port, it only
    opens that server's page. The bundle is ad-hoc signed, not notarised: the dmg's README says how
    to open it the first time.
  - **Windows:** `BigMoeOnEdge-<tag>-windows-x86_64-setup.exe` and `-windows-arm64-setup.exe`, a
    per-user Inno Setup installer that needs no administrator rights. It installs under
    `%LOCALAPPDATA%\Programs\BigMoeOnEdge` and adds a Start-menu entry that starts
    `bmoe-server.exe`, which opens the browser; closing its console window stops it. The uninstaller
    leaves the data folder (settings and models) alone. The installer is not signed yet. The
    `windows-arm64-npu` build keeps its archives only, since its NPU setup is done by hand in the
    unpacked folder.
  - **Linux:** `BigMoeOnEdge-<tag>-linux-x86_64.AppImage` and `-linux-aarch64.AppImage`, built with
    a pinned appimagetool and runtime (both checked by SHA-256). They start `bmoe-server --open`.
    Started from a file manager, the AppImage reopens itself in a terminal window so the server can
    be seen and stopped.
  - The workflow's dry run (a PR that edits it or `packaging/`) builds every package. Each is then
    started on its runner with no model, where the API must answer and the web UI must be served
    from inside the package: the app from the mounted dmg, the AppImage, and the installed copy
    after a silent install, which is then uninstalled.
- **Android updates through Obtainium.** `README.md` and `examples/android/README.md` link an
  [Obtainium](https://github.com/ImranR98/Obtainium) entry that follows this repository's releases
  and picks `app-dev-release.apk`.
- **The README quick start leads with the packages,** one line per platform; the archives and the
  CLI follow.
- **Claude Code and Codex CLI can use the server.** `bmoe-server` also speaks the Anthropic
  Messages API (`POST /v1/messages`, `POST /v1/messages/count_tokens`) and the OpenAI Responses API
  (`POST /v1/responses`). Each is a translation layer onto the same turn as
  `/v1/chat/completions`: same line, context checks, cancel-on-disconnect and key (now also
  accepted as `X-Api-Key`). Tools, tool results, thinking/reasoning, the budget and structured
  output map across; errors come in each protocol's shape, a full context as "prompt is too long"
  / `context_length_exceeded` so an agent compacts. Streams are append-only (no `reset`): text is
  sent only as far as the chat parser's view extends what was sent. Mid-conversation system
  messages become user messages, which a template accepts and which keeps the KV reusable, and
  Claude Code's per-request billing-header block is dropped for the same reason. Images, server
  tools, `previous_response_id` and stored items are refused with `400`; Responses built-in tools
  are dropped. `count_tokens` is an estimate from the request's length. The README says how to
  point each agent at the server; `docs/server-api.md` has the reference.
### Changed
- **`--dense-weights pinned` is the name of the reclaim-exempt mode** that was `ahwb`. The mode
  runs on Android (a dma-buf) and on macOS (wired memory), and the name only described the first.
  `ahwb` still parses, on the command line and in saved settings, and is written back as `pinned`;
  the choice the UIs list, the plan, the logs and the telemetry (`dense <...>` in the perf block,
  `dense_weights=` in the CSV header) say `pinned`. The mode's spelling now lives in one function
  (`dense_weights_mode_name`) instead of four copies.

## [0.35.1] - 2026-10-24

### Changed
- **The context warning is for a server with clients, and can be dismissed.**
  `model.ctx_advice` gains `refused` (a request was refused with `context_full` since the load) and
  `warn`: the context is short and the server is bound beyond loopback (`--host`, the apps' "Serve
  on the network") or has refused a request. The web UI and both apps show the warning only when
  `warn` is true, so a chat on the device itself is no longer told about clients it does not have,
  while an agent on the same machine that gets refused is still noticed. The text says what
  happened or what will, a ✕ (44 pt / 48 dp on a phone) dismisses it for that model and context, and
  a first refusal brings it back. The apps also keep the line under "Serve on the network". The
  load-time log line and the chat's `context_full` banner are unchanged.

## [0.35.0] - 2026-10-24

### Added
- **Request-level structured output.** `POST /v1/chat/completions` accepts
  `response_format` with `json_object` or `json_schema`, and llama.cpp's top-level
  `json_schema` field. The schema travels through llama.cpp's chat template, grammar and
  parser, using the session's existing grammar sampler. Thinking, tools and speculative
  decoding use that same path; there is no separate JSON sampler. The constraint belongs
  to one request. A normally completed JSON answer is checked for parseable JSON;
  length-limited and cancelled turns retain their real finish reason and may be partial.
  A completed answer that fails validation returns `invalid_output` without unloading the
  model, so the next request can proceed. See `docs/server-api.md` for schema support and
  streaming semantics and the tested template/tool-choice limitations.
- **The Hexagon NPU on Windows on Snapdragon, as an opt-in archive.** The release gains
  `bmoe-cli` and `bmoe-desktop` archives for `windows-arm64-npu`: the Windows ARM64 build plus the
  Hexagon module and one DSP library per NPU generation (v73 to v85). Windows' NPU driver runs that
  code only from a catalog signed by a certificate the machine trusts, so the release workflow
  makes the catalog with Inf2Cat (from Microsoft's WDK package on NuGet), signs it with a
  certificate made in the same job, and deletes the private key before the job ends: nothing else
  can ever be signed with it, and only the public certificate ships. Using it needs a one-time setup
  the user does by hand (the NPU driver, test-signing on, the certificate trusted), which
  `docs/npu-windows.md` walks through with what each step changes and how to undo it. The plain
  Windows ARM64 archives are unchanged and need none of it. As on Android, the NPU takes the prompt
  only where the planner measures it faster and identical.
- **The server warns when the context is too small for its clients, before a request fails
  (#362).** `bmoe-server` loads with a 4096-token context, and opencode's first request alone (its
  system prompt and tool schemas) is 9911 tokens, so every request of a coding agent was refused
  with `context_full` and opencode showed an unknown error; nothing had said so beforehand. The
  engine now names what a server's clients need, `RunConfig::ctx_for_clients` (16384 tokens, with
  its measured reason), and `GET /api/info` carries `model.ctx_advice` (`recommended`, `short`, and
  the parameter that raises it). A short context logs a `warn` line at load with the flag to raise
  it, and each `context_full` refusal logs one too, so the person at the server learns why even
  when the client hides the error. The web UI shows the warning beside the loaded model with a link
  that lands on the Context setting (settings links are now `#/settings/<key>`), and a full context
  in the chat says the context's size and links the same setting. Nothing in the UI names the
  number or the parameter. The RAM a larger context costs is said, not priced: it depends on the
  model's attention layout and only a placement fit at that context measures it; the plan's
  `kv-budget` note still says what the loaded context takes. The planner's own context choice is
  unchanged; the Android and iOS apps show the warning too (below). Docs: `docs/server-api.md`
  (sizing the context for a client), `docs/screens.md`, the Android and iOS READMEs.
- **Desktop Models screen: one list, a guided flow, downloads in the status line (#355).** The web
  UI's Models screen had five blocks, a model in the catalog and on disk shown twice, and five
  generic buttons spread over three of them. It is now one list, "Your models", where local files and
  catalog entries are merged by file. Each row has one state and one primary action: Available →
  Download, Downloading → progress and Cancel, Partly downloaded → Resume or Delete partial, On this
  machine → Load, Loaded → Reload, Unload and Go to Chat. Catalog entries with nothing here sit at
  the bottom as suggestions. With nothing on disk the screen is a three-step card (find, check,
  download then load) with the Hugging Face field inline and the catalog's entries as one-click
  downloads, and a first visit opens on Models instead of an empty Chat. The Hugging Face card is an
  explicit Find → Pick → Check → Download stepper. Check leads with the verdict as a headline, and
  Add plus Download are one button. The new row scrolls into view, carries the progress and turns to
  Load when the download lands. A running download shows in the status line on every screen (count
  and share done). The models folder path moved behind a "where models live" disclosure.
- **The fit verdict as a code and a line from the server.** `POST /api/hf/inspect` now also returns
  `verdict.fit` (`fits`, `no_streaming`, `will_not_fit`, `no_disk`, `not_a_model`, `unknown`) and
  `verdict.headline`, both decided by `fit_verdict` from the facts it already had. The UI shows the
  line and colours it by the code, with no threshold of its own. A model that streams on a machine
  whose free memory could not be read is `unknown`, not `fits`.
- **Delete a model and import from a link, on the desktop (#356).** These two were in
  `docs/screens.md` and on the phone, but the desktop UI and the server had neither.
  - `DELETE /api/models/local/<name>` deletes a model named the way the listing names it, never by
    path. It removes the files the server's own scan of the models folder groups under that name, so
    a split set goes as a unit, and its emptied folder with it. It never touches a scan directory or
    the model that is loaded or loading (`409 in_use`), nor a file that a running download is writing.
    A link is removed as the link. A set goes whole or not at all: each file is renamed aside first,
    and one that cannot be (held open on Windows) puts the others back and deletes nothing. Only a
    loopback client may call it.
  - `POST /api/models/url` turns a direct https gguf link into a catalog entry (`url:<file>`, size
    from a `HEAD` request), so its download is the catalog's, with resume, cancel and progress. A
    link to any shard names the whole split set. The link must be https with no credentials, and the
    file name must use the same narrow alphabet as a repository's. The status is read from the
    headers, because curl's exit code over HTTP/2 does not report a refused `HEAD`. A link may name
    at most 128 shards (`kMaxUrlShards`; published sets are under 50), and the size requests stop
    after 120 s in all (`504`, no entry made), so a typed `-of-99999` cannot hold a worker for hours.
    Loopback clients only.
  - The Models screen gains Delete (asked twice), Forget for an added entry, and a direct-link field.
    A download that does not start after Download on the Hugging Face card or a link says why there,
    instead of the card reading "Downloading"; a suggestion's failed download shows beside it.
  - New pure policy files with server checks: `url_entry` (which links are taken, the entry they
    become, the HEAD answer) and `model_delete` (which files a delete removes, path escapes refused,
    the loaded model recognised by identity). Both were also run end to end against a scratch models
    folder: a 404 link refused, a real link added, downloaded, refused for delete while loaded, then
    deleted.
- **The Android app's screens catch up with the web UI's.** The four screens `docs/screens.md`
  describes for 0.35.0, on the phone, all of it read from the server and the parameter table:
  - *Status line on every screen.* It moved out of Chat to sit above the navigation bar on all
    five screens, and carries the running downloads ("Downloading 42%", "2 downloads 42%"; a split
    set is one download), which lead to Models, and marks a model loaded without streaming.
  - *Context warning.* A loaded model whose context is below `model.ctx_advice.recommended` gets a
    line under the status line: the context, the recommendation, that a larger context
    takes memory from the expert cache, and a link labelled from the parameter table that lands on
    the setting `ctx_advice.param` names. A `context_full` error offers the same link beside New chat.
  - *Models: one list.* Local files and catalog entries merged by file (only a file at the top of
    the models directory, where downloads land, claims an entry; an entry's own state is the
    server's `status` with the app's transfers over it, as the web UI reads it), one state and one action
    per row (Available, Downloading, Partly downloaded, On this device, Loaded with Reload, Unload
    and Go to Chat, Shards missing), suggestions at the bottom, companion files apart, the folders
    behind "Where models live". Delete asks first and goes through the server's
    `DELETE /api/models/local/<name>` in its models directory (the app deletes what it may write
    elsewhere); Forget takes an added entry off the list. With nothing on the phone the screen is
    the three steps, and the app opens on it. The Hugging Face card is the Find, Pick, Check,
    Download stepper with the server's verdict headline coloured by `verdict.fit`, one Download
    button that adds and starts the download, its refusal shown on the card, and the new row
    scrolled into view. A direct link goes through `POST /api/models/url` and the app downloads the
    entry's files, so it gets Resume and one progress bar over a split set. The server's size
    lookup no longer refuses a link when it has no `curl` to start (the phone's case): the size is
    left unknown, as for a host that answers no `HEAD`, and the file counts whole once present (a
    desktop server without `curl` now makes the entry and fails at download rather than at add; a
    new POSIX server check runs the lookup with no `curl` on `PATH`). Nothing checks the link
    before the download then, so the download worker ends at once on a definite `4xx` from the
    host (408 and 429 still retry) and the row says why, instead of backing off five times; a link
    the server refuses shows its reason, and the app no longer fetches one file of it on its own.
    The file picker stays.
  - *Plan.* The summary with the lanes in one line and the four figures (decode expected and
    measured with the difference, cache hits credited and measured, memory held against the host
    pool, the worst case against the expected), Apply and Measure again together, Apply listing the
    settings it changed as links, Measure again beside an error, decisions linking to their row, and
    Copy diagnostic in place of the planner's account on screen. With nothing loaded and no plan
    to show, the decisions the configuration carries from the last applied plan, grouped the same
    way. Whether a model is chosen is read from the table's read-only group, not a named key.
  - *Settings.* One card per group (`group_order`, `group_label`, `group_help`, `group_read_only`)
    with its levels folded inside, a level filter with counts remembered on the phone, a search over
    every level, one source chip per row with Use plan value, Reset all my values (less
    `launch_keys` and the read-only group, after asking), "needs reload" only from `reload_keys`,
    and deep links that open the card and fold and bring the row into view.
  The rules are pure Kotlin with JVM tests (`data/Library.kt`, `engine/SettingsForm.kt`,
  `engine/PlanView.kt`, `engine/ContextAdvice.kt`); no screen names an engine parameter. The
  SHA-256 check of a catalog download was already the worker's (#347).
- **`THIRD_PARTY_LICENSES` (#352).** Every archive and APK carries llama.cpp and ggml, the server
  carries cpp-httplib and nlohmann/json, the desktop archive's web UI bundles Svelte, clsx, marked
  and DOMPurify, and the UI and the app use two fonts under the SIL OFL; only the project's own
  Apache-2.0 `LICENSE` travelled with them. The new file holds those licenses' text,
  ships beside `LICENSE` in every release archive (CLI, desktop, iOS harness) and as an asset in the
  APK, and the README's License section points at it, in all six languages.
- **Dependabot for the workflows' actions, the web UI's npm packages and the Android Gradle build
  (#351).** Monthly, one grouped PR per ecosystem.
- **A warning level, a named sanitizer option and an install target (#350).** The project's own
  targets build with `-Wall -Wextra` (`/W4` on MSVC); llama.cpp and its vendored libraries keep
  upstream's flags. `-DBMOE_WARNINGS_AS_ERRORS=ON` makes a warning an error (off by default; on in
  CI's macOS job, the compiler the tree was cleaned on). `-DBMOE_SANITIZE=address,undefined` (or
  `thread`) instruments the whole build in one flag; CI's sanitizer job uses it, and a new TSan job
  runs the threaded tests (the engine host, the server's turn queue, the byte-identity gates).
  `cmake --install build --component bmoe` installs the release layout: `bmoe-cli`, `bmoe-server`,
  the backend libraries beside them, the web UI and the model catalog. The release archives are
  still packaged by hand, since they also carry the C runtime on Windows and a README per archive.

### Changed
- **Thinking is off by default (#331).** A reasoning model spends most of a turn thinking before it
  answers: on a Mac, Qwen3.6-35B-A3B used all 1024 tokens of the default budget on a short question
  and never answered, which at 12-17 tok/s is a minute or more of waiting, and several on a phone.
  `RunConfig::think` now defaults to off, so the CLI, the server, the web UI and both apps start
  with it off; a saved setting still wins. It stays one switch away: `--think` on the CLI (beside
  `--no-think`), the Thinking setting, and per request through `think`,
  `chat_template_kwargs.enable_thinking` or `reasoning_effort` (any level but `"none"` now turns
  it on; before, only `"none"` was read). Models with no thinking mode are unaffected.
- **Route-ahead's int8 gates are chosen by a timing, not by the instruction set (#349).** The
  prediction behind `--route-ahead` ranks experts with one router-gate GEMV per layer per token,
  over the gate's float weights or over an int8 mirror of them (a quarter of the bytes, plus a
  quantization of the activation per call). Which is faster is bytes against arithmetic: the mirror
  won three times over on the test phone and lost on an x86 host. It was armed by an
  `#if defined(__aarch64__)`, right on those two machines and a guess on any other. New setting
  `--gate-mirror auto|on|off` (default `auto`): `--auto` times both kernels on the model's own gate
  set (every gated layer, so the timing sits in the cache regime the run will, bounded at 512 MiB),
  the run's own code walked layer by layer, and takes the faster with the timings in the
  plan's notes; without `--auto` the session runs the same timing at load. The probe runs only when
  route-ahead is set, so other plans do not pay for it. Measured on a development laptop: 5.7 us
  int8 against 42.8 us float per layer on a 2048 x 128 gate. G14b now commits on both gate formats;
  route-ahead stays lossy either way, and nothing it does not touch changes.
- **The web UI's Plan screen shows the verdict and four figures, and its decisions land on their
  setting (#357).** The planner's full explanation is no longer a fold on the screen: every line
  of it already had a worded twin there, and it was the one place the UI showed raw parameter
  names. It stays in the API, and Copy diagnostic puts it on the clipboard with the plan's command
  for a bug report, beside a link to how the planner decides. Under the verdict sit the expected
  decode speed, the cache hit rate the plan credited, the memory held against what the process
  may hold, and the worst case with nothing held in memory; Apply and Measure again sit together
  under them (Measure again also beside an error, so a failed plan can be retried), and Apply lists
  the rows it changed, each linked to its setting. A decision's
  "in Settings" link now lands on that row instead of the top of the page. `predicted` in
  `GET /api/plan` gains `s_per_token_worst`, and its `cache_hit_pct` is now the hit rate the cost
  model credited (a new `Allocation::cache_hit_credited`), not the cache's share of the experts,
  which assumed uniform routing (part of #310).
- **The web UI's Settings screen is one card per group, each with its own levels folded inside
  it (#358).** The parameter table gives each group an explicit order (`group_order`), a short
  `group_label` and a one-line `group_help`, marks the model file's group read-only for a form
  (`group_read_only`: it is chosen on the Models screen), and moves the prompt's device and reads
  out of Expert streaming into a group of their own, Prefill. The page renders that: a card per
  group with its basic rows open and its advanced, experimental and debug rows folded inside it by
  level, instead of one Advanced wall; a level filter (remembered per device) and a search over
  every level; one source chip per row (default, from the plan, set by you) in place of up to six
  badges; "per message" only on per-request rows and "needs reload" only on a row whose value
  differs from the loaded session's (`GET /api/config` gains `reload_keys`); "Use plan value" where
  the plan decided a different value than the person's; and "Reset all my values", which leaves the
  server's launch flags (`GET /api/config` gains `launch_keys`) and the model a load chose, so a
  reset never leaves a configuration without its model. `bmoe-cli --help` prints each group's help
  line beside its title. The Android and iOS apps sort their settings groups by `group_order` too
  (falling back to table order for a server that does not send it), so Prefill sits after Expert
  streaming there as well. Docs: `docs/screens.md`, `docs/server-api.md`, `docs/settings.md`.
- **The iOS app's screens match the web UI's of this release.** The same `docs/screens.md`, in
  SwiftUI, with the logic in BmoeKit under `swift test` and nothing in Swift that names an engine
  parameter:
  - **Models is one list.** The files the server lists and the catalog's entries are merged by file
    (`Library.rows`), each row in one state with one primary action (Download; progress and Cancel;
    Resume or Delete partial; Load; Reload, Unload and Go to Chat), Delete asked twice and sent to
    the server (`DELETE /api/models/local/<name>`, so a split set goes whole or not at all), Forget
    for an added entry, companion files apart, suggestions at the bottom and the folders behind
    "Where models live". With nothing on the device the screen is the three steps, with the Hugging
    Face card inline, the suggestions as one-tap downloads and a link field, and a first launch with
    nothing on the device opens on Models. The Hugging Face card is Find, Pick, Check, Download,
    the verdict's headline coloured by `verdict.fit`, and the new row scrolls into view and carries
    the progress. A direct https link becomes an entry through `POST /api/models/url`, and its
    files download in the app like any other entry's; the bridge now answers the server's `HEAD`
    for a link's size on `URLSession`, so those files have a size to be whole at, and a file whose
    host gives none counts as whole once it is there. An entry is on the device when the server
    says so (`status`), not because a file of the same name sits in a folder or a scan directory,
    which is that file's own row. A running download shows in the status line on every screen.
  - **The context warning.** Beside the loaded model's name when `ctx_advice.short`: the context,
    the recommendation, that a larger context takes memory from the expert cache, and a button
    named from the parameter table that lands on that setting. A chat's `context_full` error says
    the context's size and offers the same button beside New chat.
  - **Plan opens on its verdict.** The sentence, the machine, the lanes in one line and four
    figures (decode expected and measured with the difference, the cache hit rate credited and
    measured, memory held against the host pool, the worst case in ms per token), Apply and
    Measure again together, Apply listing what it changed with each row a link to its setting,
    Measure again beside an error, each decision linking to its own row, and Copy diagnostic in
    place of the planner's account shown in full. Whether there is a model to plan for is read
    from the read-only group of the parameter table or the loaded model, never by the key.
  - **Settings is one card per group** (`group_order`, `group_label`, `group_help`; the read-only
    model group shown without a control), its deeper rows folded inside by level with what each
    level means, a level filter with counts remembered on the device, a search over every level,
    one chip per row (default, from the plan, set by you), "Use plan value" or "Let the plan set
    it", "per message", "needs reload" from `reload_keys` with a Reload banner, and "Reset all my
    values" (less `launch_keys` and the read-only group, after a confirmation). A link from Plan,
    the status line or Apply widens the filter, opens the card and fold, scrolls to the row and
    focuses its field, for that visit only. A level this app does not know yet is folded with
    the deepest rows.

  Checked with `swift test` and a simulator build.
- **CI pins what it downloads (#351).** The gates' Python packages come from
  `scripts/requirements-ci.txt` (`gguf==0.19.0`, `numpy==2.5.3` and gguf's own dependencies, every
  one `==`), bumped on purpose instead of whatever was newest that day. The Windows Vulkan SDK
  installers are checked against the SHA-256 LunarG publishes for them before they run, and the
  Android Gradle wrapper verifies its distribution (`distributionSha256Sum`). `release-host` builds
  with `contents: read`, pull requests included; a new `publish` job, which builds nothing and never
  runs on a pull request, is the only one with `contents: write`: it attaches the archives the build
  jobs left as workflow artifacts, under the same names as before.

### Fixed
- **A cancelled turn leaves both contexts at the same prefix.** When the draft context of
  speculative decoding could not drop the cancelled tokens, only it was cleared, so the next turn
  started the target and the draft at different positions. Both are now cleared together.
- **`bmoe-server`: no local client can take every worker (#353).** The server answers with a fixed
  pool of 32 workers and each `GET /api/events` stream holds one for as long as it is open, with no
  bound on how many: 32 idle streams from any local process and every other request, the UI's own
  included, queued forever. The event streams are now capped at 8 (the next is a `503` with the new
  code `streams_full`, which the UI and both apps already retry with back-off), and the pool is
  sized from what can hold a worker for long (8 streams, the running turn, the 16 that may wait
  behind it) plus 7 for short requests, still 32 in all. A stream's place is taken before it
  answers and given back however the response ends, the client leaving before the headers
  included. Connections that arrive while every worker is busy now wait in a queue of 64, not an
  unbounded one; past it the next is closed at once. A stream now notices a client that closed
  its connection within a second instead of at its next 15 s ping, so a reloaded page finds the
  place it left free; a client that keeps the connection but stops reading is still let go by the
  ping hitting the write timeout. A client that vanishes without closing (a phone off Wi-Fi) is now
  bounded by TCP: keep-alive probes after 15 s idle and a 60 s limit on unacknowledged data, each
  option set where the system's headers define it. They are set on the listening socket, the one
  place the HTTP library offers: Linux and Android clone them into every connection; macOS was
  measured not to copy the idle time or the retransmission bound, so there that case is still left
  to the system's own limit.
- **`--open` starts the browser without a shell (#353).** It went through `std::system` with the
  URL quoted into a command line; it now starts `open` (macOS) or `xdg-open` directly with the URL as
  one argument, through the subprocess header the downloads already use, and drops its output on a
  thread that also reaps it. Windows already used the shell's own call.
- **The printed URL is right for an IPv6 bind (#353).** `--host ::` printed `http://:::8765/`;
  it now prints `http://[::1]:8765/`, and any IPv6 literal is bracketed.
A non-object JSON body (`[]`, `1`) on `PUT /api/config` or `POST /api/models/download`, the second
point of #353, is already a `400` with `code: "invalid_request"` since 0.31.0 (#262): checked,
not changed.
- **Repository hygiene (#352).** `docs/android-memory.md` no longer links the test phone vendor's
  kernel tree or names its modules; stale comments that described the Android app starting the CLI
  (it starts `bmoe-server`) are corrected, in the app, its README and the iOS harness; and the
  Android app drops its API-level checks for versions below its `minSdk` of 29.
- **A data race in route-ahead's int8 gate mirror (#350).** On aarch64 (the phones, Apple silicon)
  the prediction worker read layer `nl`'s gate matrix from the hook's per-layer table while the
  eval thread rewrote that table on every decode step. The value was the same weight leaf each
  time, so no run went wrong, but it was undefined behaviour; the first ThreadSanitizer run found
  it. The worker now uses the gate pointer the job already snapshotted, as the float path did.
  The warnings `-Wall -Wextra` raised (an unused parameter and helper, aggregate fields without a
  default, discarded results, a range loop that copied) are fixed without changing what any of them
  computes.

### Security
- **The model catalog is held to what its fields become (#347).** A catalog file's `name` is joined
  onto the models directory and its `url` handed to curl, and every front-end took them as written:
  a row named `../x.gguf` would have been written outside the models directory. An entry whose file
  name is not a bare file name (no separator, no `.` or `..`, no drive colon), whose URL is not
  https (plain http only under an http `--hf-endpoint` mirror), or whose digest is malformed is now
  skipped as `bmoe-server` loads the shipped catalog and the added entries (the reason goes to the
  start-up log) and refused when added; the Android and iOS apps drop such an entry too, and the
  Android download worker refuses a name that is not plain.
- **Downloads are checked against a SHA-256 (#347).** A catalog file may carry `sha256`; the two
  reference models now do (their Hugging Face LFS object ids), and a model added from a repository
  gets its own from the listing. The server reads a finished `.part` back and checks it before the
  rename (the row says so while it reads; a cancel stops it), and the Android worker does the same:
  a mismatch is an error naming both digests and deletes the `.part`, since resuming it could only
  reproduce the same bytes. Before, only the byte count was checked, so a swapped or corrupted file
  became a load failure later. The Android app no longer renames a leftover `.part` it finds under
  a succeeded download: only the worker, after its checks, makes a file a model.
- **curl is pinned to https (#347).** Every curl the server runs (downloads and repository reads)
  now passes `--proto =https --proto-redir =https` for an https URL, so no redirect downgrades it
  (only a plain-http mirror named with `--hf-endpoint` may use http), and `--` before the URL, so
  no URL is read as an option. New server checks: the name and URL rules, the digest of known
  vectors and of a file longer than one read, the LFS oid on an added entry; Android unit tests for
  the name rule and the digest field, and a BmoeKit test for the name rule.
- **The iOS app checks its downloads against the SHA-256 too.** A finished transfer moves to a
  name of its own check (`<name>.part-<id>`), so a second copy of the same file finishing meanwhile
  can never replace the bytes being hashed and only the file that was hashed is renamed into place.
  It is read back in 4 MiB chunks with CryptoKit, off the transfers' queue so the other shards keep
  coming, and becomes the model only when its digest matches the catalog's; a mismatch deletes it
  and says so, naming both digests. The row reads "Checking" meanwhile; a cancel stops the check
  and keeps the file as `<name>.part`, and a whole copy left by an app that ended during its check
  (of a known size, or of any size for a link whose host said none) is checked on the next start
  instead of fetched again. A start leaves a file already in flight to its transfer (asked of the
  system's own task list, so a relaunch cannot double one), and an entry stays Downloading while
  any of its files still comes, even after another failed; the failure is said once nothing runs.
  A start is refused before a byte moves when what the entry still needs does not fit in the space
  the device has free, worded as the server's 507. The app now also drops a catalog entry whose
  URL is not https or whose digest is malformed, beside the name rule it already held, and a task
  tagged by an earlier build (no digest) still resumes. BmoeKit tests: the digest of the standard
  vectors and of a file read in chunks that divide nothing evenly, a cancel, a matching file
  landed, a mismatch deleted with the model that was there kept, a check's own copy landed while
  another sits at the partial name, a cut-off check found again, the space refusal, the catalog
  rules.

## [0.34.1] - 2026-10-23

### Fixed
- **A client that leaves no longer cancels another client's answer (#346).** On `bmoe-server` a
  streaming request that failed to write cancelled whatever the engine was running, and the same
  write was the keep-alive sent while a request waits its turn and the last frames after its turn
  ended. So with two clients on one server, an agent and the web UI, closing a tab that was waiting
  ended the other client's answer with `finish_reason: cancelled`; reproduced on 0.34.0 with a real
  35B model (the answering client stopped after 173 of 700 tokens). The host now stops a turn only
  from inside that turn's own token callback, when its client is gone; a client that leaves while
  waiting just gives its place up. Same repro on the fix: the answering client gets all 700 tokens,
  and a client that leaves mid-answer still stops its own turn at once. Two new engine-host checks.
- **A read past the end of a model file is an error, not weights (#348).** The streamer's file
  reader clamped a range that ran past the end of the file and returned success: the aligned path
  copied the whole request out of a bounce whose tail was never read, the plain path came back
  short, and every caller checked only for failure. A truncated download or a damaged shard would
  have streamed garbage experts instead of failing the load. llama.cpp validates tensor bounds on
  the same files first, so no model was known to hit it; the reader no longer depends on that. New
  `file_reader` test (buffered and direct, at the end of the file and past it); the byte-identity
  gates pass unchanged.
- **The phone apps' "first token" is this turn's (#359).** Both apps added the model's load time to
  every turn's prefill, so a second turn after a 56 s load read as 62.7 s to its first token. They
  now show the server's `ttft_s`, as the web UI does.
- **iOS: an import that fails keeps the model it would have replaced (#359).** Importing a file
  with the name of a model already on the phone deleted that model before copying, so a copy that
  failed (no space, the picked file gone) left neither. The copy now lands under a hidden name and
  replaces the old file only once whole; picking a file from the models folder itself copies nothing.
- **iOS: a small file no longer reads as 0.0 GB (#359).** Sizes under a gigabyte are written in MB
  or KB.

### Docs
- **No architecture table left in the words either.** The engine reads which tensors are the routed
  experts from the file's shapes (`expert_layout`) and has had no architecture registry since 0.31,
  but a few places still described one: the model probe's header said a table decides which tensors
  are experts, `docs/limitations.md` spoke of "registry rows", the Android metrics glossary said the
  architecture "selects the streaming recipe", and a planner explanation, a CMake comment and three
  code comments said "recipe". They now say what the code does.

## [0.34.0] - 2026-10-22

### Added
- **Windows on ARM.** The release carries `bmoe-cli` and `bmoe-desktop` archives for Windows ARM64,
  built natively on an ARM64 runner and smoke-tested there, for Snapdragon laptops. The recipe is
  llama.cpp's own for this target: clang with its toolchain file, one CPU library tuned for those
  cores (ggml has no instruction-set tiers for Windows on ARM, so the top-level CMakeLists builds
  the one), the Vulkan module, and the OpenCL module with the Adreno kernels. The OpenCL module uses
  the loader the GPU driver installs; none is shipped, and without one it is simply not loaded. As
  everywhere, the planner measures what registered: the prompt goes to the GPU only if the probe
  finds it faster than the cores and its result identical. The Hexagon NPU is not in this archive:
  on Windows its driver loads only a DSP library signed by a trusted certificate, which a user would
  have to set up by hand (test-signing). Not yet run on a Snapdragon laptop.

## [0.33.3] - 2026-10-22

### Changed
- **The README in five more languages.** Chinese, Japanese, Spanish, French and Italian
  (`README_zh.md`, `README_ja.md`, `README_es.md`, `README_fr.md`, `README_it.md`), linked from a
  language line under the badges. Each says it is a translation: the English README is the reference.
- **llama.cpp to upstream master of 2026-10-22.** The fork branch `bmoe/expert-ready-hook-2210-dl`
  is upstream master `d88040c` plus the same single expert-ready-hook commit, rebased without a
  conflict; 95 upstream commits past the 2026-10-18 base. No engine change was needed. All 32 host
  tests pass, the overlap gates (G4, G20b) included, and on a real 35B model `--auto` prints the
  same greedy text as before at the same CPU time per token.

### Fixed
- **A tool call is held to the template's grammar, and a turn the parser cannot read is no longer
  empty (#334).** In long agent conversations a model sometimes wrote a call the chat parser could
  not read back. The server then answered 200 with an empty assistant message and `finish_reason`
  `stop`, although tokens had been generated: 12 times in 72 tasks × 3 seeds on one report, against
  none on llama.cpp with the same model and prompts. The difference was sampling. The template
  returns a grammar with its tools, and llama.cpp's server holds sampling to it once a call opens;
  the engine ignored it. It now applies it through the public `llama_sampler` grammar API, lazily:
  free text pays one check of the chosen token, and only a token the grammar refuses masks the
  vocabulary and is chosen again. A reasoning span stays free, as llama.cpp's reasoning-budget
  sampler keeps it, so a call's opening written while the model thinks does not start one. Under
  speculative decoding a draft the grammar refuses ends the accepted group. Greedy output is
  unchanged until a call opens, and a turn without tools runs exactly the old path. A finished turn
  the parser still reads as nothing comes back as the raw generation, with a warning, instead of an
  empty message.

### Tests
- **The tool-call grammar, without a model.** `chat_messages` builds the grammar the vendored Qwen3.5
  template returns over llama.cpp's vendored vocab file and walks token sequences through it: free
  text and a well-formed call pass, a call to a tool the request did not offer is refused, and with
  thinking on the same bad call inside the reasoning span passes while after the span it is refused.
  The reasoning half fails with the suspension switched off.
- **Gate G20: routing on a device with memory of its own, experts streamed (#321, #335).** The
  placement llama.cpp's capacity fitter writes for a MoE model larger than the device: every layer's
  dense part on the device, the routed experts on the host. The device is the loopback RPC one every
  host has, whose buffers are not host memory, so the router's ids take the host copy #335 added.
  The gate checks that streamed output matches the same placement with resident experts, serial (a)
  and under `--overlap` (b), and that experts were actually read. It tells the code apart: before
  #335 the overlap half hung on 6 runs out of 6, and with it it passed 21 out of 21.

## [0.33.2] - 2026-10-21

### Changed
- **The README reads like reference documentation.** At the top, real-time GIFs of the shipped apps
  generating with the same 35B on an Android phone, an iPhone and a laptop, in place of the animated
  demo and its video. The three dark illustrated diagrams become plain figures with one
  accent colour and measured numbers: one decode step, what `--auto` chose on one laptop, and the
  35B's decode speed on four devices; each in a light and a dark variant, all from
  `scripts/readme-diagrams.py`. The text loses its slogans, and the platform table says where each
  platform has run.
- **The README shows the first run on a real iPhone.** The Plan and Chat screens of the iOS app with
  a 35B on a 12 GB iPhone, a link to its real-time recording, and a row in the examples table
  (2.6-3.0 tok/s), all from @gjjkbssg's run (#235). `examples/ios/README.md` says the app has run on
  a device, and `docs/benchmarks.md` gains the iPhone figure.

### Fixed
- **A layer on a discrete GPU whose experts stream no longer crashes the first prefill (#321,
  likely #330).** The router hook read the selected expert ids straight from the routing node,
  and on a layer placed on a device with memory of its own that node lives in device memory: the
  read faulted. `--auto` reaches exactly that placement whenever a model is larger than the cards
  (DeepSeek V4 Flash on two 16 GB cards, under CUDA), and `--gpu-layers` with `--moe-stream` did
  on Vulkan. The ids are now copied to the host with `ggml_backend_tensor_get` where the node's
  buffer is not host memory, which the scheduler makes valid by synchronizing the split before the
  callback; the policies that rewrite the routing or read the router's inputs (substitution,
  route-ahead, dropping, the predictors) act only on host-resident layers, so a device layer keeps
  the router's own choice. Unified memory reads as host, which is why no Apple-silicon run showed
  it. Reproduced and verified on Apple silicon with Metal's private buffers
  (`GGML_METAL_SHARED_BUFFERS_DISABLE=1`, which makes its memory unreadable from the CPU like a
  discrete card's): 0.33.0 segfaulted at the same point as the report; with the fix 12 placed
  layers plus streamed experts print the same text as the resident run, with and without
  `--overlap`.

### Docs
- **Measured planning, the design (`docs/measured-planning.md`).** Where `--auto` goes next. The
  memory ledger and the correctness checks stay rules; speed is measured on the model itself
  instead of predicted, in four steps:
  1. The cache sized from a replay of the model's own routing trace, replacing the linear hit
     credit.
  2. The lossless knobs (threads first) settled by interleaved windows on the first real request,
     and kept per hardware and model.
  3. The cost of a device measured on one real layer's matmuls and crossing, the price that has
     kept layers off devices in decode.
  4. Device memory as a tier of the expert cache, through llama.cpp's experimental
     `moe_cache_size`. It needs a correctness check with streamed experts before the plan arms it.
     A device that fails its probe should be left out of the fitter rather than cancel every
     device's placement.

  Each step names what it removes, the earlier measurements that constrain it (the retired cache
  governor, a hit-rate curve that lost on throughput, a thermally contaminated A/B) and how it is
  judged. `docs/hardware-planning.md` points to the new route beside the closed one. Linked from
  the roadmap and the docs index.

## [0.33.1] - 2026-10-20

### Changed
- **The benchmark protocol is `--auto` alone.** `scripts/bench-report.sh` runs the model once with
  `--auto --plan-explain` and reports that row with the plan it chose; the fixed streaming run
  (`stream`, forced `--moe-stream`, CPU only, hand-picked threads, lanes, cache and ubatch) is
  gone, with the `MODES`, `THREADS`, `IO_THREADS`, `CACHE_MB` and `UBATCH` overrides that shaped
  it. A fixed configuration measured the streamer rather than the machine, and on a desktop with
  GPUs it reported a CPU-only number next to one almost thirty times faster (#321). The adb command for
  phones, the app instructions (Auto-plan on), the issue form and `docs/community-benchmarks.md`
  follow; the maintainer rows say they predate the change.

## [0.33.0] - 2026-10-20

### Added
- **The iOS app, on the shared framework.** `examples/ios/app` is the five screens (chat, models,
  plan, settings, metrics, `docs/screens.md`) in SwiftUI, in the pixel language of
  `docs/design.md`, light and dark. An app on iOS may not start a process, so it links
  `bmoe_server` and runs `run()` on a thread of its own, then speaks the same HTTP API on loopback
  as the web UI and the Android app, with a random key per launch; Serve on the network restarts
  it on all addresses with a key kept in the keychain. The app keeps the conversations, downloads
  the catalog's files with the system's background transfers (resumed after a break or a
  relaunch), imports a `.gguf` from Files, adds a model from Hugging Face through the server's
  find, check and add, and writes a metrics CSV per loaded model. Its client side is
  `examples/ios/BmoeKit`, a Swift package with no UI, tested with `swift test` on the Mac (36
  tests: the event stream, the chat protocol, decide, the parameter table, models, the plan,
  conversations, metrics files, downloads); CI runs them and compiles both apps for the
  simulator. Built and run in the simulator only: a device run is still owed (#235).
- **The iOS app's Plan screen, as the web UI and the Android app draw it.** Opening it measures
  nothing (`GET /api/plan?cached=1`, "Not measured yet" with Measure when the server holds no
  plan); the summary first (the sentence, the machine, decode speed expected against measured with
  the difference, cache hits with a mark at what the plan credited, the lanes, Apply, auto-plan),
  then one memory bar per pool, the devices with their prompt rate against the fastest, the
  decisions grouped (set open, left as is and notes folded, each row opening to its brief, Why and
  Open in Settings) and the command line with the full explanation folded. The `plan_progress`
  stages show while a measurement runs, and Models shows the seconds since a load began and,
  during an auto load, the same stages. BmoeKit reads the whole plan and the progress event.
- **The iOS app's Settings and Models match the web UI and the Android app.** Settings renders the
  parameter table's new `typical` and `special` fields: the name of a special value under a number
  ("= off"), the usual range ("usually 2 to 8") instead of the type's limit, which now appears only
  beside a refused value, the help's first sentence with the rest on demand, and an Advanced
  settings section that no longer repeats the basic rows; with no Wi-Fi or wired network the
  address line says no other device can reach the engine. A stopped catalog download (a failure,
  a cancel, a relaunch) reads **Resume (X of Y GB)** from what landed and what the system's resume
  data holds, with **Delete partial download** beside it, which throws away the resume data, the
  bytes the system kept for it and, through `DELETE /api/models/partial/<id>`, any `.part` of the
  entry; Cancel keeps them. Files whose header `role` says they are not models (projectors, draft
  heads) are listed apart with what they are and no Load, a model in a folder says which, and the
  Hugging Face listing folds the files whose names suggest a projector or a draft head after the
  models, shows when a repository last changed and marks a header that is not a model.
- **`server::Embedding`, for a server inside an app** (`server/server.h`). `run()` takes the
  network a repository is read through (the iOS app hands it `URLSession`, where the desktop runs
  `curl`) and hands back the way to stop the server, so a change of address restarts it in the
  same process. Without one, the server does what the executable does. The server library now
  builds for iOS: opening a browser is a no-op there.
- **Process memory accounting beside system availability.** Per-token CSVs append
  `process_footprint_mib` (Apple's dirty-memory ledger charge) and `process_headroom_mib` (the
  current allowance remaining for a physical iOS app), with `-1` for unknown and measured zeros
  preserved. Info-level snapshots through the existing log sink expose memory across automatic
  probe stages, model loading and session setup. Apple compressed-memory accounting is documented
  separately from disk swap and RSS; these observations do not change budgets or planning policy.
- **A device prefill where nothing can be locked.** An unavailable wire-limit query was read as a
  lock store of 0, and the planner charged an accelerator's buffers to it anyway, so the device
  never fit: a 12 GB phone's GPU, measured at 17.8x its cores on a wide prefill, was refused "on
  memory" (#304). The lock ceiling exists to keep what the process locks from being outbid, and
  where nothing can be locked there is nothing to outbid: the device is now charged there only where
  a lock store exists, and to what the process may hold everywhere. Machines that publish one, the
  Mac and the Android phone among them, plan exactly as before (checked side by side on the Mac).
- **The expert cache brakes when the system takes it back mid-run** (`--cache-brake`, on by
  default). On a 12 GB phone the default `--auto` budget ended in a Jetsam `proc-thrashing` kill
  (#304): the system compressed 2.5 GB of the engine's own memory and a token took 52 s. No figure
  a platform reports says how much a process can keep resident, so the run now watches for it: a
  token whose compute stalls at twice this machine's own median, confirmed by a sample of the
  cache's pages that are no longer in RAM, halves the cache. It never grows back within the run
  and never goes under one token's cycle; a slow token with the pages in place moves nothing. Same
  procedure on every platform (`mincore`, or `QueryWorkingSetEx` on Windows). On a 16 GB desktop
  with a 6000 MiB unpinned cache it took decode from 5.99 to 7.49 tok/s in ordinary use and from
  4.77 to 5.97 beside a process holding 9 GB; under `--auto`, whose cache is pinned there, it never
  fired. `docs/pressure.md` has the design and why it is not the retired governor.
- **`scripts/ios-runs.sh` sweeps the expert cache.** A `c<MiB>` run (`RUNS="c1000 c1500 c2000"`)
  is the plan's run with only the cache fixed at that size, so one command shows where a larger
  cache stops paying and where the device starts taking memory back (`examples/ios/README.md`).
  Its `summary.txt` also carries the prefill line, the plan's `prefill-device` and any
  `cache brake:` line.

### Changed
- **One readable face for the whole UI: Oxanium, on the desktop and in the Android app.** The pixel
  face was set on buttons, badges, the navigation and every figure, and at those sizes it was hard
  to read; it now marks only the wordmark beside the logo. Oxanium (SIL OFL 1.1, bundled) keeps the
  squared look and takes every other word, the model's answers included; figures keep tabular
  digits. Sizes are unchanged.
- `examples/ios` holds the app and the harness side by side: the harness moved to
  `examples/ios/harness`, the memory entitlements to `examples/ios/memory.entitlements`, shared by
  both. `scripts/build-ios.sh` builds both (`BMOE_IOS_TARGETS` picks one; `BMOE_IOS_APP_BUNDLE_ID`
  names the app on a device).
- **`scripts/bench-report.sh` measures the machine as well as the streamer (#321).** It used to run
  one configuration only, streaming forced on with CPU-only settings fixed for the reference phone,
  so a desktop with the model inside its RAM, or GPUs beside it, reported the cost of reads a
  resident model never makes and never touched its GPUs: a 17 GiB model on a 60 GB, two-GPU
  workstation read 4.3 tok/s. It now runs `--auto` first (the planner's own placement: devices,
  resident when the model fits, streaming only the residue) and then the fixed streaming protocol,
  and prints one row each with the settings read back from each run's CSV, plus the plan `auto`
  chose. `MODES=stream` reproduces the old single run. The community-benchmark page, the method
  page and the issue template describe the two rows, and how a CUDA build joins the `auto` one.

### Fixed
- **A model larger than VRAM beside GPUs loads where the fitter placed it (#321).** DeepSeek-V4-Flash
  on two 16 GB cards tried a 17 GB allocation on one of them. Two causes, both in how the first
  stage's placement reached the load:
  - The planner armed a prefill device over layers the fitter had already placed, since a prefill
    is compute-bound and the GPU won it. A prefill device loads as the model's only device, so every
    placed layer landed on that one card. A placement is now a conflict the prefill rule declines
    with the reason, and `validate()` refuses the combination when set by hand.
  - The fitter's per-device layer split was dropped, so llama.cpp divided the layers by free memory
    rather than as the fitter had sized each card's share. It is now carried as `--device-split`
    (device names, in the fitter's order, each with its count), applied with the same device list,
    printed in the plan's reproduce line, and checked against `--gpu-layers`.
- **Layers on a device plus `--overlap` no longer corrupt a long prompt.** In a wide graph llama.cpp
  offers the host-weight matmuls to the device, which copies a streamed expert before its read has
  landed: with 12 layers on a Metal GPU and a 548-token prompt the answer was blank lines. Under
  overlap with layers placed, the session turns that offload off; serial streaming keeps it, and
  both now match the resident run byte for byte. `bmoe-server` runs with overlap on by default, so
  this was the app's path on a desktop with a GPU.
- **`--auto` no longer aborts on a 1- or 2-bit IQ quant (#321).** The bandwidth probe encodes a
  synthetic matrix in the model's expert type, and ggml asserts when IQ2_XXS, IQ2_XS or IQ1_S are
  encoded without importance weights: DeepSeek-V4-Flash UD-IQ2_M died before loading on Linux. The
  probe now passes a uniform importance where ggml says one is required. Which expert type the
  probe used was also the first expert tensor met while walking an unordered map, so on a mixed
  quant (that file: IQ2_XXS gate and up, IQ3_XXS down) the format probed, and whether the run
  aborted, depended on hash order rather than on the file; it is now the type carrying the most
  expert bytes, and the device-support question is
  asked of every expert type the file carries. `bandwidth_probe_test` covers every format ggml
  names as needing importance weights.
- **A layer placed on a device keeps its dense weights there.** The dense policy rebound every
  non-expert tensor onto host memory, including those of layers the first stage had put on a GPU,
  so a run with layers on a device and the rest streamed printed garbage (Metal: "buffer is nil",
  repeated `!`). It now re-homes only tensors whose buffer names no device other than the CPU; the
  same run is byte-identical to its resident counterpart. This is the placement `--auto` gives a
  model larger than VRAM beside a GPU, and no machine the planner had run on had reached it.
- **Decode and prefill time include the device's work.** On a GPU backend `llama_decode` returns
  once the graph is queued, so the wait landed in `loop_overhead_ms` and tok/s overstated a GPU run:
  a two-GPU CUDA run read 1777 tok/s for 241, and a Metal run with 12 layers on the GPU 16.4 for 13.6.
  Both timers now close after `llama_synchronize`; a CPU run is unchanged.
- **The bandwidth probe encodes one row and copies it.** Every row of its matrix was already the
  same row, and encoding 16384 of them in an IQ grid took 13-16 s of a laptop core before every
  `--auto` run. `--plan` on an IQ3_XXS model: 26.2 s to 14.5 s, the same figures measured.
- **`bench-report.sh` measures the drive on the largest shard.** A split model's first shard can be
  metadata alone (5-10 MB), so the 1 GiB read a quarter into it read nothing and timed the open:
  #321's 960 MiB/s, 2113 MiB/s on a laptop whose drive reads 6400.
- **The Android app's CPU temperature is a sensor's, not a threshold's (#311).** It took the first
  thermal zone whose type names the CPU, in the order the directory lists them, and on a
  Snapdragon-class phone that was a trip threshold published as a zone: the metrics line read a
  constant 95 °C while the cores read 47-55. Zones are now taken in numeric order, one reading its
  own `trip_point_*_temp` is skipped, and the figure is the hottest zone that moves (the median
  until one has). JVM tests over a fake `/sys/class/thermal` cover it.
- **The benchmark-report issue form parses again.** Its engine-version placeholder was two quoted
  strings on one line, which is not YAML, so GitHub could not render the form.
- **iOS run batches report launch failures to automation.** `scripts/ios-runs.sh` still finishes
  the requested cases, partial-CSV retrieval and summaries, but exits `1` if any launch command
  failed. Each case retains its exact exit status; all-success and plan-only batches exit `0`.
  Device-free fixtures cover both simulator and device command paths in CI.
- **A layer's experts are never split between a device and the host** (#304). On a 12 GB phone
  `--auto` stopped before generating with `captured MoE layer is missing expert tensor
  'ffn_gate_exps'`: the planner had read the phone's GPU as having memory of its own, the capacity
  fitter put 11 layers on it whole and split the next (`blk.11.ffn_down` on the host, its `gate` and
  `up` on the device), and the streamer, which loads a layer's experts as a set, found half of it.
  - *A pattern that moves part of a layer's FFN now brings all of that layer's experts with it.*
    Any fitter's partial layer can take that shape, on any device. The experts are then streamed,
    and the device holds less than the fitter projected. A split given by hand
    (`--tensor-overrides`) is refused by name, with the pattern that keeps the layer whole, instead
    of the missing tensor it used to trip on. Checked on a Mac with the phone's own placement
    applied by hand: refused as given, and decoding the same text as a CPU-only run once the layer
    is kept whole.
  - *The GPU's memory is read from the device, not inferred from an allocation.* The Apple probe
    adapter reads `hasUnifiedMemory` from Metal's default device and applies it to the ggml device
    whose description matches it; a known shared pool cannot then be turned into separate memory by
    a flat allocation delta (allocator reuse or reclaim can hide the allocation there). Contributed
    by @gjjkbssg. Where no native fact exists, the allocation probe now counts what is charged to
    the process (resident plus compressed or swapped), not what is resident, so a kernel making
    room by compressing our own pages no longer reads as separate memory.
  - *A dense weight a device owns stays on the device.* With layers placed on a device,
    `--dense-weights anon` moved their dense weights into host memory as well, where the device
    cannot read them: Metal reported a nil buffer and the run decoded `!`. Only weights in host
    buffers are converted now, and the ones left on a device keep `--release-mmap` from dropping a
    mapping the device may still read.
- **The prefill-device confirmation no longer costs 2 GB at load.** It asked the host for all 64
  rows of logits, and from 32 rows up ggml's BLAS backend unpacks the output head, the model's
  largest matrix, into float32 and keeps it: 1940 MiB on a 248k vocabulary, outside every budget,
  which a 12 GB phone's process limit ended the run on (#304, found by @gjjkbssg). The device still
  computes all 64 positions; 31 spread across them are compared. On a 16 GB Mac the peak footprint
  of an `--auto` load fell from 7.58 to 5.66 GiB, with the same 97% agreement. BLAS stays on: it
  takes a CPU prefill of a 1208-token prompt from 66.7 to 92.6 tok/s there. On the phone, with BLAS
  on, the default `--auto` now completes every case of the device runner, a 1208-token prompt
  prefilled on its GPU included, with the startup checkpoints peaking near 5.0 GiB (validated by
  @gjjkbssg).
- **An unreadable lock ceiling no longer disables cache locking.** Denied platform queries retain
  their uncertainty and every independent finite bound, including zero. An automatic plan can
  request cache locks and fit to actual runtime grants without increasing its ordinary memory
  budget or reducing its margin. The plan and UI label that request as unverified, rather than
  reporting a protected cache or a measured zero allowance. Explicit caller choices remain authoritative.
- **The lock-limit intersection compiles with Windows headers.** Its minimum operation uses an
  explicit template argument so the Windows `min` macro cannot expand the function call.
- **Startup pin-fit uses the model's token-cycle floor before any streamed graph runs.** The
  effective routing width is resolved before initialization, so a partial lock refusal during the
  full prefill-device confirmation can shrink the cache instead of silently abandoning its locks.
  A refusal below one cycle retains the ordinary-memory fallback. Real session regressions cover
  the model default, a routing override, and the fallback; restoring the old ordering fails them.

## [0.32.0] - 2026-10-19

### Added
- **The runs a device report needs, in one command: `scripts/ios-runs.sh`.** It runs the plan, a
  run of it and the same run with the dense set left mapped, each in a fresh process of the iOS
  harness, and brings back the console output and per-token CSV of each with a `summary.txt`
  (tok/s, the decode split, major faults, dense residency); `t2`/`t4` add the run at 2 and 4
  threads. `device` drives a signed harness through `devicectl`, `sim` the booted simulator.
- **The iOS memory entitlements, one at a time.** `BMOE_IOS_MEMORY_ENTITLEMENTS=ON` now asks for the
  increased memory limit alone, which a free Personal Team is granted and which was enough for a
  streamed 35B on a 12 GB phone (#235); `BMOE_IOS_EXTENDED_ADDRESSING=ON` adds the extended
  address space, which a Personal Team is refused and which made the build unsignable for one.

### Changed
- **The README, rewritten around what the engine is: an adaptive streaming optimizer for big local
  AI agents on any device.** It opens with a silent 30-second loop (an animated WebP, so it shows
  inline everywhere, the GitHub app included) linking to the full promo video recorded on a 16 GB
  laptop and a 12 GB phone (real time, sped-up parts marked), then the four things it does (adaptive streaming, any
  hardware and OS, any model and quantization, a local OpenAI-compatible server), ten measured runs
  presented as examples rather than limits, getting started on the phone, the desktop and the
  command line, an OpenAI client example, and three diagrams drawn for it: how one token runs, how
  the planner adapts to the machine, and where the memory goes. The settings tables, the
  architecture table and the long benchmark tables leave the README for the pages that already
  hold them (`docs/settings.md`, `docs/which-models-stream.md`, `docs/benchmarks.md`), and the
  three GIFs and the older demo video go. The diagrams are SVG from `scripts/readme-diagrams.py`,
  with their own dark card so they read on either GitHub theme. Under the planner diagram, a
  one-minute real-time GIF from the phone: a 35B answering, then the Plan screen it runs.
- **Settings say what a value means and what is usual, and Advanced holds only the rest (#268).**
  The parameter table gains, per row, a typical range (named constants in `core/src/params.cpp`,
  every default inside it or one of the row's named values, which `bmoe_params_test` checks) and
  special values with a name (`0` = off, `0` = as wide as the context, `4294967295` = random per
  run); `GET /api/params` returns them as `typical` and `special`. Rows whose only upper limit was
  the type's (the cache sizes, the row-stream window, the prefill device width, the seed) no
  longer report it as `max`. Units on the rows that lacked one (lanes, threads, layers, reads,
  candidates, experts). Labels a person can read: "Wrap in chat turns" (was "Chat template", a
  switch), "Start reads in two waves", "Unmap the file after load", "Read a busy layer whole",
  "Route experts early". The web UI and the app render all of it from the same data: the special
  value's name and the typical range under each field instead of "0 to 2147483647", the help's
  first sentence with the rest on demand. The Advanced section no longer repeats the basic rows shown above it, and its title is
  in sentence case.
- **The Plan screen leads with the outcome, and reads the same on every machine.** The web UI and
  the Android app open the plan with what it decided in one sentence ("Experts stream from flash,
  with a 4.8 GiB cache") and three tiles: decode speed expected and, once the loaded model has
  answered, measured beside it with the difference; the cache hit rate measured against what the
  plan credited; which device computes the prompt and which the tokens. Then the memory as one bar
  per pool (every ledger row, what is free, what is locked), every device with its rate against
  the host, what it does in this run and why, and the decisions in three groups: the settings the
  plan decided (under their settings labels), the ones it left, and the notes that are no
  setting (regime, placement, ledger, costs), folded. A measurement shows the stage that is
  running instead of a blind wait. One layout for a phone with an NPU, a laptop with an
  integrated GPU, a discrete card or a machine with only cores: every block is a list of what the
  plan holds, device names are the plan's own, and nothing in either UI names a device or a
  system (#288). On a laptop: 0.307 s/token predicted, 0.212 measured on the first answer;
  hits credited 28%, measured 64%.
- **`GET /api/plan` describes the plan for a person.** New fields beside the old ones:
  `summary` (the sentence and the lanes), `predicted` (decode as the plan priced it), `measured`
  (the loaded model's last complete turn, on a plan from the last load; a cancelled turn is no measurement), `memory.pools` (the ledger, a
  pool per memory that is separate), `devices` (rates, `uses`, `status`, `why`) and
  `devices_none`; each decision carries its settings `label` and its `group`. Every word the
  screen shows comes with them (`label`, `badge`, `rate_text`, `devices_none_text`), beside a
  code a UI reads only for a colour, so the words live once, in `server/plan_view.cpp`, pure and
  unit-tested on an NPU phone, a discrete card and a machine with only cores, and no UI keeps a
  table of its own. A measurement now publishes `plan_progress` events, one per stage with its
  words, from a progress callback on `probe_and_plan()` (`AutoPlanOptions::on_step`).
- **Every plan decision says itself in one line, and each cost note has its own name.** A
  `Decision` carries a `brief` beside its `reason`: one plain sentence for a person, at most 120
  characters, with the number that decided it and no flag names ("Prompts run on MTL0, 8.1x faster
  than the CPU, same results"), which the Plan screen leads with while the reason stays the full
  account `--plan` prints. The cost model's notes, which all came out as `cost = -` and could not
  be told apart, are now structured (`AllocationNote`: a topic, a value, a brief, a detail) and each
  is its own decision under its topic (`storage-rate = 6.3 GB/s`, `cache-floor = 581 MiB`,
  `shared-memory`, ...); `/api/plan` adds `brief` and gives every note a `label` to be read under.
  The reasons stop citing one machine's story on every other (#290). Each decision also comes with
  `value_text`, its value as a person reads it ("4.6 GiB", "pinned in memory", "experts stream"),
  and every size on the screen is in GiB or MiB, the briefs included. The dense-weights choices
  read "mapped from the file", "mapped and read ahead", "copied into memory" and "pinned in
  memory" in Settings too. `docs/server-api.md` and `docs/screens.md` describe both.
- **The hardware probe tells "this build carries no accelerator backend" from "it carries one and
  found nothing".** `HardwareProfile::backends_placeable` counts the backends that could offer a
  local device, read from what each offers: a remote one (RPC) and a library the host calls into
  (BLAS) do not count, so a build with only those no longer reads as a machine without devices.
- **The dense set is held in memory on every platform, and what a reclaim costs is measured, not
  named.** The planner left the dense weights mapped wherever exceeding the memory limit ends the
  process, because clean file pages are not charged to that limit. They are not charged because the
  kernel may drop them, and every decoded token reads the whole dense set: on a 12 GB iOS phone the
  35B-A3B decoded at 1.2 tok/s with 25581 major faults a token (about 400 MiB read back from flash
  per token, the cores 75% idle), where the same model held in memory makes 5 on the Android test
  phone (#304). That branch is gone: a fatal limit widens the margin the ledger sizes against, and
  the dense set is held (`anon`, or pinned where a reclaim-exempt store exists) like anywhere else.
  The fact behind it was a constant per OS; it is now read from the kernel in microseconds
  (`pio::reclaim_facts`: a per-process share left, compressions since boot, a swap), so iOS, macOS
  and Windows answer from their own accounting as Linux and Android already did, and
  `HardwareProfile::file_pages_counted` is removed. The Apple-only "device buffers are locked"
  constant goes too: unknown is charged the same way. Plans on macOS, Linux, Android and Windows
  with a pagefile are unchanged; `docs/hardware-planning.md` describes the facts.

### Fixed
- **Android: an app denied the network says so, and where to give it back** (#298). Android ties
  every IP socket to the network permission, loopback included, so on GrapheneOS with the app's
  Network toggle off, or behind a firewall app, the app cannot reach its own engine even offline.
  The status line said "Engine not reachable: socket failed: EPERM"; it now says the app has no
  network access, which the engine needs even offline, with a button that opens the app's system
  settings, and polls slowly until it is back. A download denied the same way fails at once with
  that reason, instead of retrying, and points to importing the file.
- **The tag build no longer publishes the release.** Its APK job attached the debug APK with an
  action that creates the release when none exists yet, as the workflow's own token; a release made
  that way fires no `release: published`, so `release-apk` and `release-host` never ran and 0.31.0
  went out with one debug APK and no archives (#284). The step is gone, and with it the job's write
  permission: `release-apk` already uploads the debug APK beside the signed one. The agent guide
  says who publishes a release.
- **App: turning on Serve on the network no longer unloads the model or scrolls the page away.**
  The restart it needs (the server binds another address) unloaded the model and, while the engine
  was down, replaced the settings with one line, so the page jumped to the top. The rows now stay in place with a line
  saying the engine is restarting, and the model that was loaded is loaded again once the new
  server is up. The same holds for New key.
- **App: the address to connect to is shown, not described.** With Serve on the network on, the
  page shows `http://<ip>:8765/v1` with the phone's own IPv4 on its Wi-Fi or Ethernet network (a
  mobile network's private address is left out: no laptop on the Wi-Fi reaches it), with Copy, and
  follows it when the network changes; with no such network it says no other device can reach the
  engine. The app asks for `ACCESS_NETWORK_STATE`, a permission without a prompt.
- **Small things from the 0.31.0 smoke tests (#290).** The chat list ellipsizes a long title before
  its Delete link instead of running under it. Loading a model shows the seconds since it began
  and, while the plan measures, the same stages the Plan screen shows, in the web UI and the app,
  instead of a blind wait of half a minute or more. The macOS archives' README says how to open a
  program a browser download quarantined (`xattr -dr com.apple.quarantine`, or right-click and
  Open) until a signed installer ships (#234).
- **A stopped model download says it can be resumed, and resumes the same way on the phone and on
  the desktop.** The bytes always landed in `<name>.part` and the next attempt continued them, but
  little on screen said so, and the two front-ends disagreed on what Cancel meant (#293). Now a
  catalog row with a partial file reads **Resume (X of Y GB)** after a failure, a cancel or a
  restart, in the web UI and the app alike, and **Delete partial download** beside it is the one
  action that throws the bytes away: Cancel on the phone keeps them, as it already did on the
  desktop. `GET /api/models` gains `received` and `partial` per catalog entry, so a server
  restarted mid-download still shows the entry as resumable, and `DELETE /api/models/partial/<id>`
  deletes an entry's `.part` files, by catalog id and inside the models directory only. The desktop
  server now retries a dropped connection on its own (curl's exit 18 or 56 and the other line
  failures `--retry` leaves alone), resuming from the `.part`, up to six attempts with a wait
  that doubles from 2 s to 60 s, and refuses a download the disk cannot take before a byte moves
  (`507`), counting only the bytes still to fetch. On the phone, a resume of a single file is no
  longer refused for the whole model's size, a failed space check no longer deletes the partial
  file, and the download notification follows the progress instead of sitting at 0%.
  `docs/server-api.md` and `examples/android/README.md` describe the resume behaviour.
- **Checking a model on the Models page while another is loaded no longer reads every MoE as "will
  decline" (#285).** `POST /api/hf/inspect` set the candidate against what the machine had free
  with the loaded model still resident, although loading the new one unloads it first: measured on
  a 15 GB laptop, 450 MiB with a 35B loaded against 9323 MiB once it was unloaded. The verdict now
  gives back what the loaded session holds, by its own account (the memory ledger of the plan it
  was loaded with), no more than the machine has, and says so: "(8873 MiB of it held now by ...,
  which loading this model unloads first)". A model loaded without a plan has no account, so the
  figure stays the measured one and the sentence says it was measured with that model loaded. No
  second measurement is made. `machine` gains `budget_if_loaded`, `loaded_model`, `loaded_held`.
- **Projectors and draft heads are no longer offered as models (#286).** What a file is for is now
  read from its gguf header, never its name: a projector (`general.type` `mmproj`, or the `clip`
  architecture), a draft head (it names another model's `<arch>.target_layers`, or all of its
  blocks are prediction heads), or no language model at all (another `general.type`, no
  `<arch>.block_count`). `POST /api/hf/inspect` answers such a file with mode `not a model`, a
  sentence saying what it is, and `downloadable` false, where it said "plain mmap" and offered an
  800 MB projector for download. `GET /api/models` gives each local file a `role` from its header;
  `POST /api/hf/models`, which reads no header, gives one from the name, says it is only a hint,
  and uses it to list the models first. The Models screen of the web UI and of the Android app set
  companion files apart in both lists: after the models, labelled, with no Load.
- **A Hugging Face search now carries when each repository changed, and whether it is gated
  (#290).** The site's search leaves `lastModified` and `gated` out unless they are asked for, so
  `modified` was always empty and `gated` always false; the server now asks for every field it
  reads (`expand[]`, percent-encoded like the query), and both UIs show the date.
- **`--scan-dir` finds a split model kept in a folder of its own (#290).** The models folder and
  each scan directory are read one level deep: their own files, then those of each folder directly
  inside. No deeper, and a link to a folder is not followed, so a scan cannot loop or leave the
  directory; what a network client may open is still only what the confinement to those folders
  allows, tested through the new subfolders. `--help` and `docs/server-api.md` say so, and each
  listed model gains `folder`.
- **`docs/server-api.md` describes `POST /api/hf/add` as it behaves (#287).** Adding a model that
  was already added is a `201` that replaces the entry; `409` is for an id of the shipped catalog,
  and for a split set with shards missing.
- **llama.cpp's debug log no longer buries the engine's output.** llama.cpp and ggml wrote every
  line they log to stderr, DEBUG included: about 1200 lines of graph-input bookkeeping per model
  load, ~9700 for a CLI run with `--auto` (one load per probe child) and 12k in a server log after
  three loads. A log bridge (`core/src/engine/llama_log.cpp`, through the public `llama_log_get` /
  `llama_log_set`) is installed before the first backend loads, in the CLI, the server, every
  probe child and any session opened without the planner. It forwards everything else unchanged to
  the callback it replaced and drops DEBUG, together with the continuation lines of a dropped
  message, unless `--llama-debug` (the `llama-debug` parameter) asks for them (#287).
- **A cancel is no longer logged as a decode failure.** Stopping a generation aborts the graph
  through the engine's own abort callback, which llama.cpp reports as three errors
  (`graph_compute: ... failed with error 1`, `process_ubatch: failed to compute graph`,
  `llama_decode: failed to decode`). While an abort the engine requested for a cancel is in flight,
  until the cancelled `generate()` or `decide()` returns, llama.cpp's ERROR lines are demoted to
  DEBUG, and the engine says `cancelled: the decode in progress was stopped on request` instead. An
  abort for a fatal streaming error opens no such window, so a real failure still reads as one
  (#287).
- **No `UnmapViewOfFile failed` warning on Windows with `--release-mmap`.** The released view's
  range was held by a plain reservation, so llama.cpp's own unmap of it at teardown failed and
  warned on every released run, the default `--auto` path included. The range is now held by a view
  of an empty, uncommitted pagefile section, which llama.cpp's unmap releases successfully, as its
  `munmap` already did on POSIX; a plain reservation remains the fallback (#287).
- **The planner no longer lists BLAS as a device.** `plan: device BLAS: one token 0 GiB/s` appeared
  on every macOS plan. A device ggml registers as an accelerator (BLAS, AMX, ...) is a library the
  host's graphs call into, never a place for a layer, so the device probe leaves it out of the
  profile by its device type rather than its name; GPU, integrated GPU and NPU devices (Hexagon
  registers as a GPU) are kept. A new `device_probe` test checks this against the build's real
  registry (#290).
- **The dense residency sensor reads the same on every platform.** Under `mmap`/`warm` it found the
  mapping through the process's region list, which an iOS app is not given and Windows does not
  have, so `dense_resident_frac` was `-1` exactly where the dense set was being refaulted. It now
  reads each tensor's own address in llama.cpp's mapping, and the same lookup serves dropping the
  mapped copies after an `anon` read and the random-access advice on held-back tables. On Windows
  the sample is `QueryWorkingSetEx` and the CPU time is `GetProcessTimes`, so the `compute:` line
  is printed there; with no per-process count of hard faults published, it says so rather than
  print a 0, and the summary's `majflt_tok` is `-1`.

## [0.31.0] - 2026-10-18

### Added
- **iOS rides with every release: the harness app for the simulator, as a release asset.** The
  `release-host` workflow gains an `ios-harness` job that builds `examples/ios` for the simulator,
  unsigned, and attaches `bmoe-ios-harness-sim-<tag>.zip` (the app, a README with the simulator
  commands, the licence) to the release, or keeps it as an artifact on a dry run. The one build of
  this engine for the platform anyone can run without an Apple team; a device build stays signed by
  whoever has the device (#235). `docs/platforms.md` and the harness README say so.
- **A model's name is enough: the Hugging Face field searches.** Text that is not a repository id
  or URL (`POST /api/hf/models` answers `400` with the code `not_a_repo`) is searched for on the
  site (`POST /api/hf/search`: repositories with gguf files whose name matches, the most
  downloaded first, a gated one marked), and the repositories found are offered to pick from, in
  the web UI and in the app alike. The query is percent-encoded by the server and goes to the one
  endpoint the server was started with, as every other request does.
- **A model from any Hugging Face repository, with its header read before the download.** The
  Models screen of the web UI and of the Android app takes a repository id or URL and the server
  does three things in turn (`POST /api/hf/models`, `/inspect`, `/add`, `docs/server-api.md`):
  lists the gguf files the repository holds (a split set as one model), reads one model's header
  through a range request and parses it with the planner's own model probe, and says what it is
  on this machine: architecture, experts and top-k, what stays resident and what streams, whether
  this engine streams it or runs it as plain mmap, how much disk it needs against what is free and
  the resident floor against what this process may hold. Added, the model is a catalog entry like
  the others (`"added": true`, kept between runs, removable; its files stay) and its download is
  the catalog's: the server's `curl` on the desktop, the app's own downloader on the phone. The
  server fetches only from its endpoint (`--hf-endpoint`, the site or a mirror) with a repository
  id and paths it validated, never a URL a client wrote; a token for a gated repository is used for
  the requests through a file only this process reads and kept nowhere. The rules (what a person
  typed, what a listing holds, the entry a model becomes, the verdict from the numbers) are one
  pure module, `server/hf_repo`, with tests; the network is a port with the system's `curl` behind
  it, and the core gains `probe_gguf_header()` so a gguf that parses can be told from one this
  engine does not stream without reading an error's words.

- **Every release carries its compute backends as modules, on every OS.** The engine knows no
  backend at compile time: each is a library ggml loads from the executable's own directory at
  start-up, the CPU one once per instruction-set tier with the best picked on the machine, and a
  module whose driver library is missing is not loaded instead of keeping the binary from
  starting (`BMOE_BACKEND_MODULES`, on by default; iOS stays linked, as the platform demands).
  The APK carries Vulkan and OpenCL beside Hexagon, the Linux and Windows archives Vulkan, the
  macOS one Metal; a module built with another toolchain (CUDA, HIP, SYCL) and dropped beside
  the binary loads like the shipped ones. The planner enumerates whatever registered, measures
  each device in a process of its own and arms a prefill device by the rule that arms Metal and
  the NPU, with no engine change (`docs/backends.md`, `docs/hardware-planning.md`). `--overlap`
  survives the move: the fork's expert-ready hook is reached through the CPU backend's registry
  (`ggml_backend_reg_get_proc_address`) rather than linked, so the fork stays one commit and a
  build on stock upstream refuses `--overlap` with the reason instead of failing to link; the
  server's default and its `overlap_available` follow the backend that loaded
  (`docs/seam.md`). The gates that prove `--overlap` (G4, G5b, S2) skip themselves where the
  hook is absent, and with `-DBMOE_GATES_REQUIRE_HOOK=ON`, which CI's gate job passes, fail
  instead, so a CPU module without the hook cannot pass the suite unseen. Windows gains the
  device probe in a process of its own, so a GPU driver that
  dies there ends the probe and not the server. `scripts/build-portable.sh` is gone: the default
  build is that build. The modules share the engine's C runtime, so the Windows archives carry
  the C++ runtime DLLs beside the binaries and still start on a machine that never installed the
  Visual C++ Redistributable. The Linux x86_64 archive builds on Ubuntu 22.04 with LunarG's
  Vulkan SDK and runs where the previous ones did; the aarch64 one builds on 24.04 for the newest
  ARM tier, as llama.cpp's release does, and needs glibc 2.38 or newer.
- **Android: the app's launcher names no backend.** The engine's linker path is its own
  directory, then `/system/lib64`, then `/vendor/lib64`: the OpenCL module links the phone's own
  `libOpenCL.so` where there is one (through the Khronos loader instead, the two deadlock,
  measured on a Snapdragon phone) and is not loaded otherwise. The vendor directory has to be on
  the path and not reached through a symlink: a process the app starts links in the linker's
  default namespace, which refuses a vendor library from anywhere else, and the OpenCL and
  Hexagon modules then fail to load without a word. Last, it shadows no system library. The two
  Hexagon variables stay set (`GGML_HEXAGON_HOSTBUF`, `GGML_HEXAGON_OPPOLL`); only that backend
  reads them. `scripts/android-gpu-deps.sh` fetches the Khronos headers
  and the OpenCL link-time library at pinned tags, for the release recipe and for CI, which
  cross-compiles both GPU modules on every PR; the release-apk workflow gains a dry run from any
  ref that keeps the APKs as an artifact. Run on a Snapdragon-class phone: OpenCL is 9x the cores
  at prefill width and wrong, Vulkan is right in fp32 and no faster than the cores, so the plan
  arms neither and keeps arming the NPU where the ledger has room; the figures are in
  `docs/npu-prefill.md`, and the crash that followed the NPU load there is #264.
  `docs/backends.md` also corrects one cell: OpenCL's `buffer_from_host_ptr` is wired to a
  function that declines, not to an implementation.
- **A prefill device is confirmed on the model before the session keeps it** (`--prefill-verify`,
  on by default). After the load the session prefills a fixed text, 64 tokens or the device's
  narrowest graph where that is wider, on the host and on the device and keeps the device only if
  its top next token matches the host's in at least 90% of the positions; otherwise it is handed
  back like a device that failed to open, and a plan's device leaves the prefill on the CPU. A
  check that cannot run (a text that does not tokenize, no graph that wide within what one graph
  may return) leaves the device as set and says so: not confirming is no evidence against it. The
  planner's synthetic matmul cannot see a fault only the model's
  activations trigger: a phone GPU's half-precision Vulkan prefill took a 1070-token text's
  perplexity from 32.4 to 711 445. A laptop iGPU agrees in 98%. Three short prefills at load; the
  check judges correctness, not speed (`docs/hardware-planning.md`).
- **A security policy and the forms a contributor expects.** `SECURITY.md` says how to report a
  problem privately and what is in scope; a bug-report issue form and a pull-request checklist
  (gates, changelog and docs in the same PR, no hand-written tunable) join the benchmark form.
- **A log port: where the engine's diagnostics go.** The engine wrote its ~70 diagnostic lines
  ("prefill stays on the CPU", the cache budget it settled on, a policy disarmed) straight to stderr
  from wherever it was; they now go through `bmoe/log.h` (`set_log_sink`, `set_log_level`, three
  levels). The default sink writes the same `bmoe: <line>` to stderr, byte for byte, so nothing that
  reads the CLI's stderr changes; the `BMOE_*` protocol lines and the CSV/trace sinks never pass
  through it. `bmoe-server` keeps the stderr line and also publishes each one as a `log` event
  (`level`, `message`) on `GET /api/events`, so a UI can show why a load fell back.
- **The engine host is tested.** `bmoe-server`'s state machine around the one session (loads in the
  background, turns in line, cancel and unload mid-turn, which failures close the session) had no
  test. It now drives the session through a narrow seam (`server/hosted_session.h`, a real `Session`
  by default), and `tests/engine_host_test.cpp` runs it with a scripted session: a load ending ready
  or in error, a turn with nothing loaded (503 `no_model`), a turn sent during a load waiting for it,
  cancel and unload during a turn, a failed decode closing the session (500) and a recoverable kind
  keeping it (400), the same for decisions, and diagnostics reaching the bus.
- **CI runs the gates under AddressSanitizer and UndefinedBehaviorSanitizer** (a Linux job,
  RelWithDebInfo, llama.cpp instrumented too, so ggml's reads of the streamer's own buffers are
  checked), and **on macOS**, where the job only compiled before: the Apple I/O paths are now proven
  byte-identical on every PR, not only on a developer's Mac. llama.cpp's own sanitizer findings,
  which this project does not patch, are listed one by one in `tests/sanitizers/ubsan.supp` (today:
  ggml-rpc's unaligned reads, reached by the RPC gate). The web UI job also type-checks
  (`npm run check`) and builds. Windows stays compile-only, with the reason in the workflow: its
  gates have never been run.
- **`--scan-dir PATH`: the server lists models outside its own directory.** Repeatable; each is
  only read. `GET /api/models` adds `scan_dirs`, and each local model its `dir` and its `files` (every
  file present, in shard order), so a client deletes a split set without knowing how shards are
  named. The phone hands the server its other model folders this way instead of scanning them in
  Kotlin. Split sets are recognised by a small explicit parser (`server/model_files.h`, tested) in
  place of a `std::regex`.
- **The web UI checks what the server answers.** Every read is checked at runtime for the parts of
  its shape the UI depends on (`ui/src/lib/guards.ts`), and so is every event; an answer that is not
  the documented shape fails where it is read, with `code: "bad_response"`, instead of as an
  undefined inside a component. A reconnection now asks for the config again, beside the schema: a
  change made while the page was cut off arrived as no event.
- `docs/roadmap.md` gains a step that makes measuring and loading readable in every UI: each
  measurement step with its result and duration, the load's progress with a cancel, a notice before
  measuring, and measurements kept between loads if the recorded durations show it pays.

### Changed
- `docs/roadmap.md`: how the server will keep a hybrid model's conversation through a tool loop
  (replay the assistant's own tokens, then a recurrent checkpoint per turn), after issue #240 showed
  Qwen3.8-Flash-Next recomputing the whole history on every tool call.
- **llama.cpp moves to upstream master of 2026-10-18** (523 commits past the 2026-09-26 base): the
  fork branch `bmoe/expert-ready-hook-1810-dl` carries the same single expert-ready-hook commit,
  in the variant that also answers the CPU registry, so the backend-module builds reach it too.
  The new base loads architectures the old one did not (Kolibri-1, `kolibri1`, among them); their
  expert layout is read off the file like any other, but none of them has been run here yet.
  Upstream reworked `common`'s chat and speculative APIs, and the engine follows with the smallest
  change that keeps its behaviour: the rendered prompt is joined back into one string (`.str()`,
  as upstream's own server does), the parser arena is copied instead of reloaded from a
  serialization upstream removed, and the batch handed to the MTP driver is mirrored into the
  `common_batch` it now reads. Same backends and build options, so `docs/backends.md` holds;
  greedy output on a real model is unchanged.
- **The catalog is the two reference models.** `catalog/models.json` offers Qwen3.6-35B-A3B
  (Q4_K_M) and Gemma 4 26B-A4B-it (Q4_0), both from ggml-org, the models the engine is measured
  on and a first run starts from; every other model comes from its own repository through the
  Models screen, where the server reads its header first. The five other entries are gone, not
  because they stopped working but because a list cannot keep up with what is published, and the
  product is the engine's rules, not the list.
- **`Session::open()` and `Session::generate()` read as their steps.** The two functions were 690
  and 770 lines; each is now a short sequence of named steps on the session's `Impl` (`load_model`,
  `read_model`, `build_hook`, `create_contexts`, ..., `bind_streaming`, `describe_run`; a `Turn` with
  `render_prompt`, `tokenize_prompt`, `reuse_kv_prefix`, `prefill`, `decode` and its `draft`,
  `verify_decode`, `accept`, `emit`, then `summarize` and `finish`). The order of operations, the
  error kinds and messages and every metric are unchanged, which the byte-identity gates confirm.
  The router hook's eval callback is split the same way (capture, compute trace, device arena, row
  tables, routing node), each job reached only when its feature is on, so a node no job wants costs
  what it did.
- **`RunConfig` holds tunables only, and the table names every bound.** `--progress` and
  `--compute-trace-layers` were hand-written flags writing two `RunConfig` fields the parameter
  table had no row for. Neither is a tunable of a run, so neither is in `RunConfig` any more: the
  line protocol is the CLI's output mode and reaches the engine as `RunOutputs::render_text`
  (`run()` now takes the token callback, the sinks and that switch as one `RunOutputs`), and the
  compute trace's granularity is the trace's own (`IComputeTraceSink::layers_only()`, set by
  `make_csv_compute_trace_sink(path, layers)`); the CSV preamble's `compute_trace_layers` is now read
  from the attached trace. `BMOE_PROGRESS` goes through the CLI's one table of environment
  overrides instead of a line of its own. `--ppl-skip` is read with the table's strict parser, now
  public as `parse_int_strict`: `4x` is an error, not 4, and `abc` not 0. The table's
  last literal bounds are named constants that `validate()` checks too (`SamplingConfig::temp_max`,
  `top_p_max`, `seed_random`, `SpecConfig::draft_p_min_max`,
  `MoeStreamConfig::drop_cold_frac_max`, `substitute_lambda_max`). The sink factories return
  `std::unique_ptr`.
- **One probe-and-plan sequence, in core.** `bmoe-cli --auto` and the server's `/api/plan` each
  carried the planner's probe calls in the same order, the cache-floor arithmetic behind the
  headroom probe and the two-minute device-probe limit, kept in step by hand. Both now call
  `probe_and_plan` (`core/include/bmoe/auto_plan.h`) with what differs between them as options (the
  storage and memory probes, how the executable starts itself again to probe a device), the child of
  an isolated probe is one call (`probe_device_child`), and neither front-end includes `llama.h` to
  plan. The rules are unchanged and still pure: `plan_run` is now a list of named stages over one
  planning state and `allocate` a list of named steps, and every plan the planner tests make is the
  same before and after, decision for decision. A reason that tells a person what to type spells
  the flag through the parameter table (`flag_spelling`), so a renamed flag cannot leave advice
  naming one that no longer parses; the one reason that named a front-end flag (`--auto`) now says
  "the planner". The smallest context the rationale suggests and the capacity fitter's device
  margin and minimum context are named constants.
- **Tensor and graph-node names are read in one place.** How llama.cpp spells a block's tensors, an
  expert weight, a per-layer graph node and the router weight chain, and the capacity fitter's
  expert-override patterns, was parsed where it was used: a `sscanf` in the session and the prefill
  path, two copies of the node matchers in the router hook and the decide probe, a third block
  parser in the model probe, and a `std::regex` in the placement probe. All of them now go through
  `core/src/moe/tensor_names.{h,cpp}`, with one rule for an index (digits only, the whole of it) and
  no regex, and `tests/tensor_names_test.cpp` covers the shapes the conventions produce and the near
  misses each rule rejects.
- **The UIs read facts, not parameters.** The live line and the metrics card took the flash term
  from `stall` or `io` by reading the `overlap` parameter, and the streaming badge guessed from
  `moe-stream` what a load would do. The engine now reports the wall-additive flash term already
  chosen (`TokenMetrics::flash_wait_ms`, `RunSummary::moe_flash_wait_s_per_token`), the server's
  events carry it as `flash_wait_ms` and `flash_wait_s_tok`, the CLI's `BMOE_DONE` as
  `flash_wait_s_tok`, and the loaded model in `/api/info` carries the threads a CPU figure is read against (`compute_threads`, `busy_threads`). The web UI
  names no engine parameter any more; its metrics card shows the flash wait in place of the stall
  share, which read 0 on every serial run, and the badge appears once a model has loaded, since
  only the load knows (a dense model, a plan that declines).
- **The Hexagon backend's environment is the server's to set.** Polling for the DSP and the host
  buffer type the prefill device moves the KV cache into were set by the Android service before it
  started the server; they are platform policy, and now live in `server/platform.cpp`, set first
  thing in `run()` (so a device-probe child inherits them) and only where the environment has not
  set them already.
- **The Android app reads the server's facts and labels, and keeps no model logic.** The live line
  and the metrics card took the threads, the read lanes and overlap from the settings with invented
  defaults (4, 4, on); they now read the flash term and the threads the server reports. The
  metrics screen's hand-kept labels for the CSV preamble (`CONFIG_ORDER`, `ConfigFields`) are gone:
  a recorded setting is labelled, typed and explained by the parameter table, and a run's identity
  names every setting that changes the reply and is off its default (the table's `lossy`), instead
  of a list of keys. The Kotlin gguf parser that decided MoE-ness from a text marker
  (`GgufHeader.kt`) and the shard-name regexes are deleted: the service starts the server with the
  phone's other model folders as `--scan-dir`, the Models screen lists what the server lists -
  every gguf, so a dense model the engine runs as plain mmap now appears too, labelled as one this
  build does not stream, where the app used to hide it - and a
  delete removes the files the server named. A summary's rate is read by field name, not by regex,
  a chat error is acted on by its `code` (`no_model` links to Models), a closed port is told apart
  by `ConnectException`, not by the text of a message, and a failed message can be sent again, as
  on the web; a failed decision leaves no question behind to be sent as history.
- **The line under an answer names each rate by its phase, and gives the prefill a rate.** It read
  `1.7 tok/s · 9 tok · prefill 4.0s (13 tok)`: a bare rate that was the decode's, and a prefill
  given only as time. It now reads `decode 1.7 tok/s (9 tok) · prefill 3.3 tok/s (13 tok, 4.0 s)`,
  in the web UI and in the app alike, from the `prefill_tps` the server already sends. The prefill
  counts the tokens the turn read, which with the conversation reused from the KV cache is the new
  message. `docs/screens.md` gives the line.
- **No table of architectures: which tensors are the routed experts is read from the file.** A
  routed expert weight is a block's `.weight` with three dimensions whose third is the expert count
  the file declares, which is how llama.cpp lays out every weight it hands to the expert matmul; the
  shared expert, the router, a per-expert scale and the router's bias all have another rank and fall
  out by shape (`bmoe/expert_layout.h`, unit-tested). The registry of ten architecture rows
  (`arch_registry.cpp`, `recipe.h`) is gone, and `--list-archs` with it: of the 57 model builders
  the pinned llama.cpp routes through `build_moe_ffn`, the engine named 10, and 8 of the rows spelt
  the same three names. The refusal stays and names its reason: a dense model, a file whose MoE
  layers disagree on their expert tensors, or one with more than three per layer is refused on the
  CLI, in the plan and in the server's `streamable` fact, which now comes from the same reading of
  the file. The three layouts (split, fused, gate-less) keep their byte-identity gates, and a new
  layout gets a gate, not a row (`docs/which-models-stream.md` replaces `adding-a-model.md`). The
  CLI's `mode:` line reads the file's expert count (`RunSummary::n_expert`) to tell a MoE run
  without streaming from a dense model.

### Fixed
- **A host-only run hands llama.cpp no device instead of naming the CPU as one.** Since `--devices
  auto` (0.29.0) a run with no layer on a device passed the CPU in llama.cpp's device list, which
  names the devices it offloads to; the context then built a second CPU backend beside its own and
  scheduled the graph on it, with the other idle. An empty list is what a build without a GPU
  backend gets from llama.cpp's own selection: one CPU backend, and still no GPU in the scheduler.
  Same output and the same memory; one backend fewer.
- **The planner counted every block of a hybrid model as a MoE layer on the host.** The fitter's
  list of layers left on the host speaks in llama.cpp's block indices, and on an architecture
  where most blocks carry no experts (Nemotron-H, Qwen3.8-Flash-Next, the leading-dense families)
  the plan read "52 of 23 MoE layers keep their experts on the host" and prorated the expert set
  by that ratio: 2.3 times the bytes on the host, in the regime line and the cache arithmetic. The
  model profile now names the blocks that carry experts (`moe_layers`), the placement probe keeps
  only those in its host list, and the planner counts the list against them either way.
- **The page two experts' slices share is released with the last of the two.** A slice is
  committed through the slack after it, which is the head page of the next slice; eviction
  released only the pages between the two boundaries, so once an expert had been resident the
  head page of its right neighbour stayed committed until the buffer was freed, outside the
  cache ledger: one page per expert and projection, up to 72 MiB on a 48-layer, 128-expert
  model. A boundary page now goes when neither neighbour is resident or being read.
- **The device agreement check is llama.cpp's own.** The planner compared a device's matmul with
  the host's under a private bound five times stricter than the normalized mean squared error
  `test-backend-ops` allows a matmul (5e-4), and refused a laptop iGPU whose half-precision
  prefill leaves the model's perplexity unchanged (32.58 against 32.46). The measure and the bound
  are now upstream's; the confirmation above catches what a matmul cannot.
- **A device that pads a single expert past its share of the slot is refused, not aborted on.**
  The OpenCL backend adds carve slack to every quantized tensor's allocation, so one expert's
  allocation outgrows its stride and the last expert reached past the slot, where ggml aborts
  inside the allocation instead of returning. The arena checks it when it sizes the slots and
  refuses with the reason, where a planned device still falls back to the host.
- **The capacity fitter's placement is applied only where every device it used has memory of its
  own.** The check was whether any device on the machine did. On a phone an NPU, whose buffers
  come from a kernel allocator and states no size, passed it, and the fitter's answer, 41 layers
  and 2106 MiB on the GPU beside it, was applied although that GPU's memory is the host's and the
  plan's ledger held none of it. The devices given bytes are now the ones asked, each with a stated
  size; where one shares the host's memory the placement is quoted and not applied, as it already
  was where every device does.
- **A prefill device is charged its own compute buffer, not the fitter's sum.** The fitter projects
  compute buffers for the devices it places layers on, and the planner charged their sum to
  whichever device would prefill. On a phone that put a GPU's 467 MiB on the NPU beside it, which
  the fitter never places on, and took it from the expert cache (904 MiB instead of about 1370, and
  one expert slot instead of two). Each device's part is now kept, and the prefill device pays its
  own.
- **Every buffer the engine allocates for tensor data keeps a page readable past its end.** One of
  ggml's CPU kernels (Q6_K, on cores with SVE and int8 matmul) loads 14 bytes past a block's end,
  which llama.cpp's own buffers absorb. A dense weight in a buffer sized to it exactly, with a guard
  page after it, faulted: seen on a phone, at random, once the release carried that CPU variant.
  The dense copies, the expert slots and cache regions, the row-gathered tables and the probe's
  host copy now end with the OS's page of slack, committed wherever the platform faults on a page
  that was only reserved.
- **A turn sent the moment a load is announced waits for the load.** `EngineHost::load()` reads
  "loading" before its thread has taken the generation lock, and a request in that gap took the lock
  first, found no session and answered 503 for a model seconds from ready. A turn now gives the lock
  back while the state reads loading and takes it once the load has ended either way; the engine
  host test that caught it on Windows runs stable (30 runs under `ctest`).
- **The prefill device's dense layer slots are one table, indexed as they were sized**, in place
  of a conditional between two member arrays. The two spell the same selection, so this changes no
  behaviour: it was made while gate G17 (nemotron_h_moe) aborted under AddressSanitizer and
  UndefinedBehaviorSanitizer with a recurrent layer placed in the wrong parity's slot, and the
  gate has passed since, but the cause of that abort was not found and this rewrite cannot have
  been it. The fault is recorded as open (a race in the arena's workers or an uninitialised read
  are the candidates), and the sanitizer job is where it would show again.
- **Two gate runs on one machine no longer meet on one port.** The prefill-device gate served its
  RPC device on a fixed `127.0.0.1:50599`, so a second build tree or CI job running the gates at the
  same time failed to bind, or registered the other run's server; the port is now one the kernel
  picks per process.
- **The docs index the pages they have, and name the test phone as a class.** `docs/README.md`
  lists the application framework, the five screens and the visual language; the bench-data index
  lists all eighteen sessions; the agent guide's project map names `session.cpp` as the composition
  root; and the benchmark pages, bench notes and scripts call the phone "the 12 GB test phone".
- **The server holds against malformed requests, the pages around it and the network.** A field of
  the wrong type in a request (a `role` or a content part's `type` that is a number, a download
  `id` that is an object, a body that is an array) threw out of the JSON library and answered
  `500`; every read is now type-checked, a body must be an object, and anything a handler still
  throws on a JSON value is a `400` with `code: "invalid_request"`. An answer no longer makes the
  browser fetch anything: the Markdown renderer keeps an image only when its bytes are inline
  (`data:`) and shows any other as its alt text, so text that talks the model into writing
  `![](https://host/?q=...)` can no longer send what the URL carries, or GET the server's own API;
  media, `srcset` and `background` go too. Every response now carries a Content-Security-Policy
  (`default-src 'self'`, images from the page or `data:`, no inline script or style, no framing, no
  form submission) with `nosniff` and `no-referrer`. A request with no `Origin` that the browser
  marks `Sec-Fetch-Site: same-site` (another port on the same host, where a hostile local page is
  served) was answered; only `same-origin` and `none` are now. `--api-key-file PATH` reads the key
  from a file, since a command line is visible to every local user; `--api-key` stays. A client on
  the network may name a model only in a folder the server lists models from, the models directory
  and each `--scan-dir` (canonicalised, `..` and links resolved; `403` `outside_models_dir`
  otherwise), and `--models-only` confines local clients too. Both "no model loaded" refusals of
  the chat and decide routes carry `code: "no_model"`, which the UIs' Models link reads.
  The default host, port, context and answer length are named in `server/server.h`, and the usage
  text is built from them; `--port` is read strictly. `docs/server-api.md` says all of it.
- **The release workflows no longer splice typed text or a secret into a shell script.** The tag a
  person types into a manual run, and the release's tag name, were expanded straight into `run:`
  lines, so a tag with shell syntax in it would have run on a job that signs and publishes; they
  now reach the shell as environment variables, quoted, and a tag that is not a plain ref name
  (letters, digits, `.`, `_`, `-`) stops the run. The signing passwords were expanded inside an
  unquoted heredoc, where a `$` or a backtick in one is shell syntax; they are environment
  variables written with `printf '%s'`. `ci.yml` declares `permissions: contents: read` for every
  job but the one that attaches the APK, which already asks for its own.
- **Any app on the phone could read the conversations.** The Android app started the server on
  loopback without a key unless it was shared, and loopback on a phone is reachable by every
  installed app: any of them could follow `/api/events` and read every prompt and answer, or drive
  the engine. The server is now always started with a key: a random one per launch
  (`SecureRandom`), handed over in a file of the app's private storage with mode 0600
  (`--api-key-file`, never on the command line), or the persistent key Settings shows when it is
  shared; every request carries it. Before it trusts the server on the port the app checks that it
  is its own (it refuses a random key and accepts the launch's), and a port held by another program
  is reported as such and sent nothing.
- **Stopping the engine no longer blocks the phone's main thread.** A stop waited up to six seconds
  for the server to exit on the main thread; starts and stops now run one at a time on a background
  thread, a restart starts the next server only once the previous one has ended (it slept 800 ms
  and hoped), and a stopped server's exit, which arrives seconds later, no longer overwrites the
  state of the one that replaced it (each launch has a number, and only the current one's exit
  counts). Every call has a read timeout fitted to what it waits for, instead of none; the chat
  stream and a decision still wait as long as they must, and the event stream has a watchdog that
  reconnects after two missed pings. A cancelled coroutine is no longer read as a failed call.
- **A failed message stays in the web UI's transcript.** A send refused before anything streamed
  moved the message back into the composer and out of the conversation, against the screen
  specification; it now stays, saved, with the error under it, Send again resends it as it is, and
  a server without a model links to Models (`code: "no_model"`). A failed decision still leaves no
  question behind, since it is not a conversation turn. Tested against a stubbed server.
- **Direct reads are aligned to what the file's filesystem states, not to 4096.** Every reader cut its
  O_DIRECT windows at 4 KiB, and the storage probe reported that literal as the storage's alignment. A
  filesystem formatted with 16 KiB blocks rejects a 4 KiB window, and the open-time check then put the
  run on buffered reads, blaming the storage for returning wrong data. The reader now asks the
  descriptor it opened (`pio::direct_alignment`: `statx(STATX_DIOALIGN)` on Linux and Android where
  the kernel and the app sandbox have it, the filesystem's block size otherwise; the volume's sector
  sizes on Windows; the block size on Apple, where `F_NOCACHE` needs none), keeps 4096 only as the
  named fallback, and the probe reports `0` (unknown) instead of a value it did not read. Buffers the
  reads land in are aligned to that granule and never less than a page. Three more facts are no longer
  assumed: the refault price is read at this machine's page (16 KiB on Apple silicon) rather than at 4
  KiB; a row-stream slab is a whole number of pages, so on a 64 KiB-page kernel evicting one slab can
  no longer zero its resident neighbours; and the expert-readiness flags are padded to 128 bytes, the
  widest cache line of any target, instead of 64. The swap probe finds a zram device under any number
  rather than only `zram0`, and the spin-wait's pause and the decide probe's 64-bit file reads moved
  behind `core/src/io/`, so no operating-system branch is left in `core/src/moe/`.
- **The plan names every compute device it did not weigh for the prefill, and why.** A device
  with no measurement at prefill width dropped out of the `prefill-device` line without a word, so
  a plan read the same whether the machine had no such device or had one that could not run this
  model. On a phone with an NPU, a Q2_K model planned as if the NPU were absent; the line now ends
  with "HTP0 was not weighed: it does not run this model's expert matmul in the model's own
  format", or "it gave no measurement at that width" where the reason is not known.

## [0.30.0] - 2026-10-16

### Added
- **`docs/platforms.md`: what runs where.** One page with a matrix per operating system (engine,
  server, native app, planner, isolated probes, CI, release artifact, the hardware it was run on)
  and per compute backend, each cell linked to the page that backs it, and what each platform
  still owes. Linked from the docs index and from `docs/backends.md`.
- **The Android app is a client of `bmoe-server`, and a complete app.** The APK's `libbmoe-server.so`
  runs as a child process of a foreground service, on loopback with the app's data beside its
  files, and the five screens speak its HTTP API as the web UI does: chat with conversations saved
  on the phone (a drawer to switch, copy, regenerate, stop; a full context says so and offers a new
  chat), Models (the server's directory, the catalog from the one `catalog/models.json` shipped as
  an asset, the app's own resumable downloads since a phone has no `curl`, imports, loading by
  path), Plan (the planner's decisions with their reasons, measure and apply, auto-plan on every
  load), Settings rendered from the parameter table with a level filter and per-value reset, and
  Metrics with the live card and the CSV views, now written by the app from the server's token and
  done events. **Serve on the network** binds the engine to every interface with a generated key,
  so any OpenAI-compatible client uses the phone. The Kotlin that reimplemented settings, the
  catalog, the line protocol and the telemetry parser is deleted, not ported: no engine logic in
  the app (`docs/application-framework.md`). The code's package is `io.bigmoeonedge.app`; the
  application id stays, so the update installs over the previous build. Run on a 12 GB phone:
  Gemma 4 26B and Qwen3.6-35B load from the Models screen with the planner's plan, chat with the
  reasoning block, 3.3 tok/s, every screen live. Two things found there: Android forbids cleartext
  HTTP even to loopback for an app targeting API 28 or later, so the app's network security
  configuration permits it for `127.0.0.1` alone and the status line now says why the engine is
  unreachable instead of "not running"; and the settings page no longer hides rows behind a level
  filter: each group shows its basic rows and an **Advanced** section at the end, folded, holds the
  advanced, experimental and debug rows grouped and marked, so no lever is lost. The page names no
  device: the prefill device is a row like any other and the planner chooses it.
- **`POST /api/decide`: a decision over the API.** The CLI's decide request (which of a list of
  choices the model would answer next, from one prefill and no decode, `docs/decide.md`) is offered
  by the server with the same fields and the same answer keys as `BMOE_DECIDE`, waits its turn like
  a chat turn, and is published as a `decide` event. The `decide` parameter is on by default in the
  server, which costs nothing until a decision is asked for. The request and answer are one pure
  protocol file (`server/decide_protocol.h`) with tests. With it, Choose from options can return to
  every UI from one endpoint (#245).
- **What a client on a phone needs from the server.** `GET /api/models` lists every file of a
  catalog entry with its URL (`files`), so a host with no `curl` downloads for itself from the one
  catalog; the `done` event carries the CLI's whole `BMOE_DONE` summary (load time, faults and CPU
  per token, the loop overhead, the speculation counters, cache churn), so a metrics view reads the
  two front-ends alike; and the planner's device probes run in a process of their own in the server
  too, as `bmoe-cli --auto` runs them (`--probe-device` is the child's mode, `--no-isolated-probes`
  turns it off), so a driver that ends the process it is used from marks the device unusable
  instead of ending the server an app is running behind.
- **`--api-key`: the server can be reached from the network, with a key.** With `--api-key KEY`
  every request to `/api/*` or `/v1/*` must carry `Authorization: Bearer KEY` or is refused with
  `401`; the UI's own files are served without it, and the UI asks for the key on a `401`, keeps it
  in the browser and sends it on every request, the event stream included (which now goes through
  `fetch`, since `EventSource` cannot carry a header). A `--host` beyond loopback without a key is
  refused at start, unless `--no-api-key` says the open server is meant. Who may reach the API
  (host name, origin, key, content type) is one pure policy, `server/access.h`, with its own tests;
  the HTTP layer only reads the request into it. `docs/server-api.md` states the result.
- **The server is a library, and the Android builds carry it.** `bmoe_server` holds the engine
  host, the model library, the planner adapter, the platform and the HTTP API behind one
  `bmoe::server::run(argc, argv)`; `bmoe-server` is `main()` over it, and an app that may not start
  a process (iOS) can call it on a thread. Every Android build (CI, the release workflow, the two
  build scripts) now compiles the server and stages it in the APK as `libbmoe-server.so`, which the
  app does not start yet. `docs/application-framework.md` says why: the server is the application
  framework, one API behind every UI, in process or in a child process as the platform allows.

- **One visual language for every UI: pixel, from the logo** (`docs/design.md`). The chip's own
  palette as the tokens (dark by default, light when asked), Pixelify Sans (OFL, bundled) for the
  product's own voice (titles, the screen names, badges, every figure the engine reports), the
  system face for prose, square boxes with 2 px edges and a hard shadow, the mark beside the
  wordmark in every bar. The web UI carries it in its stylesheet, the Android app as a Material 3
  colour scheme, typography and shapes; the launcher icon is the chip.
- **The web UI shows the five screens the phone shows, the same way.** Chat, Models, Plan,
  Settings and Metrics in that order, Metrics a page of its own with the live card. Chat keeps
  conversations in the browser (a list to switch, open and delete; a reload finds them), writes
  the same one-line figure under every answer the phone writes (rate, tokens, prefill, context,
  cache), offers Copy and Regenerate, and shows the live rate line above the prompt; how many
  tokens to generate and whether to think are Settings rows, not composer controls. Settings shows
  each group's basic rows and one folded Advanced section with the rest, grouped and marked, in
  place of the level filter.
- **Choose from options, in the web UI and in the Android app.** A switch under the prompt turns
  it into a question with a field for options, one per line; the model picks one without writing
  an answer (one prefill, no decode, `POST /api/decide`), and every option comes back with the
  probability the model put on it, the picked one marked. The two UIs build the same request and
  read the answer the same way, from one pure module each, with tests; a decision is not a
  conversation turn and stays out of the history the model is sent. The Android app had this over
  the CLI's line protocol and lost it on its move to the server; now both have it from one endpoint.

### Changed
- **A shorter README, for what the project is now.** It introduced a way to run a model past RAM
  on a phone, CPU only. It now leads with what the engine is: MoE streaming on llama.cpp's public
  API, self-configuring (`--auto`) to the model and the machine, and one application layer,
  `bmoe-server`, behind the Android app, the desktop web UI and an OpenAI-compatible API that can
  serve the network with a key. A third of its former length: one summary table each for settings
  and benchmarks, with the full tables moved, not dropped, to the new `docs/settings.md`, to
  `docs/benchmarks.md` and to `docs/benchmark-method.md`; the per-platform table moved to
  `docs/platforms.md`. `docs/settings.md` names each setting as the parameter table does, gives the
  bounds the code enforces and the server's defaults where they differ from the CLI's, in place of
  the former app's own steps and defaults, and `docs/cache-aware-substitution.md` no longer
  describes a settings menu the app no longer has.
- **`docs/screens.md`: the five screens, specified once.** What chat, models, plan, settings and
  metrics show, what a person can do on each, what every state means, and the rule behind them (a
  UI knows no engine parameter by name), so the web UI, the Android app and an iOS app render the
  same thing their own way (#236).
- `docs/roadmap.md` opens with the product plan, in the order the work has to happen: one engine,
  one application framework, native UIs per OS, the OpenAI-compatible endpoint everywhere. The
  research themes are its second half. Two steps join it: the Vulkan and OpenCL GPUs (a build that
  carries each, a measured prefill run, then the host-memory route for streamed experts), a
  Connect view that tells any client what it needs (#257), and one diagram of the planner's logic
  for `docs/hardware-planning.md` and the README.

### Changed
- **A load says it is planning.** `state` reads `planning` from the moment a load in auto mode
  starts measuring the machine until it starts loading, and both UIs show it ("Measuring, then
  loading…") and keep the Load buttons quiet meanwhile: on a phone the probes take tens of seconds,
  during which a tap on Load looked like nothing.
- **Settings: the Advanced section holds every knob.** The groups above it stay the recommended
  configuration (the basic rows); the folded section at the end now lists every row of the table,
  grouped and marked with its level, so an expert sees the whole engine in one place. Web and
  Android alike.

### Fixed
- **A request no longer fails because its answer budget is larger than the room left.** The session
  reserved the whole `n_predict` against the context before generating, so a two-word prompt was
  refused whenever Max tokens was set near or above the context size: the first outside client
  tried on a phone (Open WebUI, which sends no `max_tokens`) got `prompt + n_predict exceeds the
  session n_ctx` on every message. `n_predict` is now a ceiling: the answer gets what the context
  has left after the prompt and stops there, which the OpenAI endpoint reports as
  `finish_reason: "length"`. Only a conversation that fills the context is refused, with a message
  that says what to do (start a new conversation or load with a larger context size). A
  byte-identity gate checks that a budget past the context produces exactly what a budget of the
  room produces (#138).
- **A failure is recognised by its kind, never by its wording.** The CLI, the server and the
  Android app told a full context, an empty prompt or a refused template from a crash by searching
  the error message for a phrase, so rewording a message would have closed sessions that were
  fine, or offered New chat for the wrong failure. The engine now returns a kind with every
  failure (`core/include/bmoe/run_error.h`), and its stable name travels as `code`: on
  `BMOE_ERROR` lines, beside `error` in every API error body, and in the stream's error chunk,
  with the server's own refusals (`busy`, `no_model`) alongside. Both UIs decide on
  `code: "context_full"`, and the web UI now offers New chat on a full context as the phone does.
- **The roadmap linked a page that is not on `main`.** It pointed at `docs/cache-stall-sizing.md`,
  which exists only in the draft PR #238; it now points at the PR.
- **A second plan could leave the configuration invalid and refuse every load.** A plan's values
  were what differed from the current configuration, which already held the previous plan; a
  choice the new plan repeated (`force-cache` on, for a cache the model's token cycle allows
  under the generic floor) was therefore not a value, and applying the plan, which replaces the
  layer whole, dropped it: `cache-mb` below 1500 with no `force-cache`, `valid: false`, and
  `POST /api/session/load` answered with the validation error. Seen on a phone loading a small
  model after a larger one. A plan is now made from, and measured against, the configuration
  without the plan layer (`SettingsStore::planning_config`), so it is complete on its own; tested.
- **The Windows desktop archive did not start on a machine without OpenSSL.** `bmoe-server.exe`
  imported `libssl-3-x64.dll` and `libcrypto-3-x64.dll`, which the archive does not ship: llama.cpp's
  `LLAMA_OPENSSL` option defaults to on, and the `cpp-httplib` the server builds from its vendor tree
  links the OpenSSL the build runner happens to have. Double-clicking the exe hung on the "DLL was
  not found" dialog; it worked from Git Bash only because Git for Windows carries those DLLs on its
  `PATH`. The server speaks plain HTTP on loopback and downloads go through the system curl, so the
  option is now off and the binary links no TLS stack. The CLI archive was never affected (#242).

## [0.29.0] - 2026-10-13

### Added
- **`--auto` chooses how wide a prompt is computed (`--ubatch`), and counts its buffers at that
  width.** The compute buffers are reserved for the widest graph, which followed the context, while
  the ledger read them at llama.cpp's default of 512 tokens with a logit row per position: about
  right at a 2048 context, and 1.2 GB charged for 8 GB reserved at 16384. The projection is now taken
  at the session's own width and at half of it, so a narrower graph can be priced, and the width is
  the widest whose buffers stay inside a tenth of what the process may hold
  (`PlannerPolicy::compute_share_max`), never below 512. On a 16 GB Apple-silicon laptop,
  Qwen3.6-35B-A3B Q4_K_M at a 16384 context with `--auto` alone: decode 22.4 and 22.3 tok/s (14.6
  and 16.7 before), the cache locked at its full 7.7 GB (it settled at 3.5), and a 10850-token
  prompt in 31.8 s (20.4 before, at a width that cost the decode a third). A 2048 context plans as
  it did. Measured on that one machine; `docs/hardware-planning.md` lists the others it is owed on.
- **An iOS harness (`examples/ios`, `scripts/build-ios.sh`).** `bmoe-cli` compiled into an app,
  since an app there may not start a process: one field for the command line, the CLI's own output,
  and a `--bmoe` marker to script a run from the machine the device is attached to. On iOS the
  planner now reads the process's own memory share instead of the system's free memory, and probes
  devices in-process. CI compiles it for the simulator. Not run on a device: nothing the planner
  measures there has been seen.
- **`--auto` probes each compute device in a process of its own.** A device is only as sound as
  its driver, and a backend that calls a function the driver lacks ends the process with no error
  to catch. Each device beyond the host is now asked by a child process first; one whose probe
  dies or does not answer in time is marked unusable, shown as such in the plan, and kept out of
  the run. On a 2020 phone a build carrying the Vulkan backend used to die while planning; it now
  plans in 23 s, reports the GPU unusable, and runs on the cores. `--no-isolated-probes` turns it
  off. Not yet on Windows or in the desktop server, where the probes run in-process as before.
- **`--prefill-slots-on-demand`: the prefill device's expert slots take turns with the expert
  cache.** The two are never busy at once, so the slots are held only while a prefill runs on
  the device: the cache yields what they need, they are built, and after the prefill the cache
  has its budget back. `--auto` arms a device this way, which gives decode most of its cache
  back and lowers how much memory must be free before a device can be used. On a 16 GB
  Apple-silicon laptop, Qwen3.6-35B-A3B Q4_K_M with `--auto`: prefill of 1461 tokens 3.52 and
  3.64 s (3.43 with the slots held), decode on a short prompt 21.9 tok/s (20.9 with the slots
  held), same text. On a 12 GB phone with an NPU, the model at Q4_0, `--auto` alone armed the
  NPU: 1461 tokens in 10.9 s, decode 3.13 tok/s. Gates G17i score it bit for bit.
- **`--prefill-slots 1|2`: a prefill device can hold one layer of experts instead of two.** One
  slot reads each layer at its own routing node with the device waiting, and costs a layer less
  of memory; the result is the same, and the gates score both bit for bit. `--auto` uses two
  where they fit the ledger and one where only one does. On a 16 GB Apple-silicon laptop,
  Qwen3.6-35B-A3B Q4_K_M, a 1461-token prompt: 3.43 s with two slots, 3.94 and 4.19 s with one,
  498 MiB less held. On a 12 GB phone's NPU, the model at Q4_0: 10.2 s with two, 11.7 s with one.
- **`--auto` chooses the prefill device.** The planner measures this model's matmul 128 tokens
  wide on the host and on every device - the shape of a prefill, which ranks devices in the
  opposite order to the one-token decode - and arms the fastest device that gave the host's
  result, wins by a margin, and whose two layer slots still fit the memory ledger. Every refusal
  names its reason and its figures, and `--plan` prints one line per device with both
  measurements. On a 16 GB Apple-silicon laptop the GPU measures 7.6x the cores on the wide
  matmul and 0.6x on the one-token one; Qwen3.6-35B-A3B Q4_K_M with `--auto` alone prefills a
  1461-token prompt in 3.4 s against 21.2 s on the cores, and gives up 1.55 GB of expert cache
  for it (decode on a short prompt 20.9 tok/s against 23.3). The text after a device prefill can
  differ from the text after a host one at a near tie; an empty `--prefill-device` keeps the
  prefill on the host. See `docs/hardware-planning.md`.
- **`--prefill-best-effort`**: a prefill device that cannot be set up leaves the prefill on the
  host instead of failing the load. Set by `--auto` when it chose the device; a device named by
  hand still fails loudly.
- **The planner keeps one memory ledger, with two ceilings.** Everything a run holds - context
  and compute buffers, a device armed for prefill, the dense set, the expert cache - is a row
  charged against what the process may hold and, separately, against what it may hold
  reclaim-exempt, net of what is already locked. The dense set is pinned whole or not at all, and
  the cache is sized to what can be locked where it can be locked at all. Before this a plan
  could ask for more locked memory than the machine grants; `--plan` prints the ledger row by
  row. Context and compute buffers are now charged on machines whose devices share the host's
  memory, where they were charged nowhere. See `docs/hardware-planning.md`.
- **`--dense-weights ahwb` on macOS**, as wired memory. The planner chooses it when the dense set
  fits the lockable total.
- **`--cache-pin-fit`: a lock refused part way can shrink the cache instead of ending pinning.**
  The budget steps down to what the platform grants and stays locked. `--auto` sets it when it
  sized the cache to the lockable total; by hand it is off, so a budget set by hand is never
  shrunk unasked. On a 16 GB Apple-silicon laptop, DeepSeek V4 Flash at UD-IQ2_M with a pinned
  dense set and a 4.1 GB cache asked for: 0.27 tok/s without it, 2.48 with it; `--auto` on the
  same model 2.48, with no refusal. Separately, a pinned dense store that runs out during load
  falls back to ordinary buffers for the remaining tensors and the run continues.
- **The desktop server refuses cross-site requests on every method, and says what it does not
  protect.** A request to `/api/*` or `/v1/*` from another site is refused whether it carries a
  foreign `Origin` or is marked `Sec-Fetch-Site: cross-site`, so a web page can no longer make the
  server measure the machine or hold its workers with an image tag. Loads, unloads and plan
  measurements are serialised (two racing requests could end the process), request bodies are
  capped at 8 MiB, parameters that make the engine write a file are refused over the API, and an
  IPv6 loopback host name is accepted. `docs/server-api.md` gains a security model section.
- **The desktop server takes writes only as JSON, and an answer in the UI cannot carry a form.**
  Every `POST`, `PUT` and `DELETE` to `/api/*` or `/v1/*` must declare `Content-Type:
  application/json`, body or no body, or it is refused with `415` ahead of routing; the UI's
  chat view drops form controls and styles from model output. Together they close one path: text
  that talks the model into writing a form gave a same-origin request, one click away, whose
  `text/plain` body parsed as JSON and could start a download or a load. `max_tokens` is clamped
  to the `n-predict` bound and refused with `400` when negative or not an integer. The UI's
  `dompurify` and two build-time packages move past published advisories, and CI runs the UI's
  unit tests.
- **macOS builds carry Metal, and the prefill device runs on it.** `--prefill-device MTL0` sends
  wide prefill graphs to the GPU through the same two-layer arena the NPU uses, with no change to
  that path. On a 16 GB Apple-silicon laptop, Qwen3.6-35B-A3B Q4_K_M streamed, a 1473-token
  prompt prefills in 3.4 s against 25 s on the CPU, with the same generated text; see
  `docs/npu-prefill.md`. `--auto` chooses it (see the prefill-device entry above).
- **The expert cache is pinned in RAM where the platform allows it (`--no-cache-pin` turns it
  off).** macOS answers memory pressure by compressing anonymous memory, quantized weights barely
  compress, and so the compressor ended up holding 8 GB of RAM to store the cache badly while
  every hit paid a decompression that no fault counter shows: 2 GB/s compressed during decode.
  Same model, cache and threads on that laptop, arms off on on off: 7.4 and 7.2 tok/s unpinned,
  18.2 and 18.3 pinned, same text; 24.2 tok/s with `--auto`, which gives the cache 9.8 GB. Where
  the platform refuses (Android caps locked memory at 64 KiB) the cache is ordinary memory as
  before, and the run says which it got.
- **`--devices auto`, the new default.** llama.cpp is handed every device when a layer is placed on
  one and the CPU alone otherwise, so a build that merely carries a GPU backend runs a host-only
  plan like a build without it: no nodes drifting to an idle device, and the gates pass to the bit
  with Metal compiled in. `all` and `cpu` still force either. Before this a Metal build with
  nothing placed ran slower than a CPU build and failed gate G18c.
- **The prefill-device and decide flags are parameter-table rows**, so `--describe-params` and the
  desktop UI list them like every other setting.
- **Hardware planner: `--auto`, `--plan`, `--probe`, and `/api/plan` in the desktop UI.** The engine
  measures the machine and reads the model, then resolves the streaming knobs with the fact behind
  each one; a knob set by hand is never touched and nothing lossy arms itself. The planner's
  placement knobs join the parameter table (`--gpu-layers`, `--threads-batch`, `--devices`,
  `--dense-on-device`). See `docs/hardware-planning.md`.
- **`Session` takes a conversation whole, with tools.** `GenerateRequest::messages` replaces the
  engine-held conversation (the KV is kept and reused by prefix), `tools` / `tool_choice` describe
  functions the model may call, and `RunResult::tool_calls` returns the calls. The types are in
  `bmoe/chat.h`, with no llama.cpp or JSON type in them. A turn that fails before it decodes (an
  overflowing or empty prompt) no longer leaves its user message in the conversation.
- **A desktop app: `bmoe-server` and a local web UI.** A second front-end next to `bmoe-cli` that
  keeps one model loaded and serves a browser UI on `127.0.0.1:8765`: chat with the reasoning
  channel, live engine metrics per token (decode rate, flash read rate, stall share, cache hit,
  memory), model management and every engine setting. The settings form is rendered from the
  parameter table alone, so a knob added to the engine appears in the UI with no UI change. The
  same server speaks an OpenAI-compatible `/v1/chat/completions` (streaming, with reasoning and
  metrics as extensions), so any OpenAI client can drive the engine; the API is in
  `docs/server-api.md`. It binds to loopback only and refuses a foreign `Host` or `Origin`.
  - Settings live in layers (server defaults, plan, launch flags, user); only the user's are
    saved, so an improved default still reaches someone who never touched that knob.
  - Tool calling (`tools`, `tool_choice`, `tool` messages, `tool_calls` in the answer, streamed or
    not), so a coding agent can drive the engine: opencode fixes a file through it in four steps.
    The server knows no tool syntax: the model's own chat template writes the tools and llama.cpp's
    chat layer parses the calls back out. Calls are not grammar-constrained.
  - The conversation is the client's: every request carries the whole history and the engine
    reuses the leading tokens its KV cache already holds, so resending a conversation with one more
    message prefills that message alone (11 000 tokens held, 22 to 167 prefilled per agent step),
    and an edited one prefills from its first differing token. `usage` reports the reused part as
    `cached_tokens`.
  - Requests wait their turn instead of being refused: a second request while one runs used to
    get `409`, which an agent that asks for a session title beside its first turn retried until
    it gave up. `429` only with 16 already waiting.
  - `stream_options.include_usage`, and `reasoning_effort: "none"` as a way to turn thinking off.
  - Models: the ggufs in the models folder (a split set listed once), a curated catalog kept as
    data in `catalog/models.json`, and resumable downloads through the system `curl`.
  - `/api/plan` offers the hardware planner's plan, with the fact behind each decision, when the
    engine carries the planner; values set by hand are never overridden. With the planner built
    in, every load plans first by default (auto mode), with the previous model unloaded so the
    probes measure the machine rather than the model already in it; a plan measured with a model
    loaded says so.
  - Release builds attach a `bmoe-desktop-<tag>-<target>` archive: the server with the UI and the
    catalog beside it. On Windows a double click starts it and opens the browser.
- **One parameter table for every engine tunable** (`bmoe/params.h`). Each `RunConfig` knob is one
  row: key, type, group, level, scope, bounds written with the same constants `validate()` checks,
  help text, and its reader and writer. Keys are the long flag without dashes, the name a planner
  decision already uses. `bmoe-cli` now parses its engine flags and prints their usage from the
  table, so a knob added there is parsed, documented and exposed to a front-end in one place.
- `bmoe-cli --describe-params` prints the table as JSON (the schema a settings form is rendered
  from); `--show-config` prints the fully resolved configuration, the equivalent flags and the
  `validate()` verdict, then exits.
- `--ngram-max-match N`: the n-gram source's longest suffix had a field and a validation rule but
  no flag.
- **`docs/backends.md`: every compute backend the pinned llama.cpp carries, and which of them this
  engine has run on.** Eighteen in the submodule, three with a measurement behind them here (CPU,
  Hexagon, Metal); the rest are listed as unknown, with what each use of a device asks of a backend.

### Changed
- **The README says what `--auto` is and how it decides.** A paragraph in Features, a quickstart
  line, and two schemas under "How it works": what happens on each token, and how a plan is
  derived from the model and the machine. The roadmap no longer lists the choice of the prefill
  device as owed, `docs/hardware-planning.md` no longer says no rule reads the compute devices,
  and `AGENTS.md` describes the llama.cpp submodule as what it is: upstream plus the one-commit
  hook `--overlap` needs.
- **`--auto` estimates what can be held, not only what is reported free, on every machine that
  publishes the two facts.** The free headroom estimate (the compressor's own ratio applied to idle
  anonymous memory) was read on Linux and Android alone, so a macOS plan was sized from the reported
  figure, which is a floor wherever a reclaim compresses. The same rule now reads the host's page
  accounting there, and applies only where a reclaim compresses. On a 16 GB Apple-silicon laptop,
  Qwen3.6-35B-A3B Q4_K_M at a 16384 context with 9.5 GB of idle memory held by another process:
  2.7 GB reported, 4.8 GB estimated, and 12.0 tok/s with a 2 GB cache where the reported figure
  left none (8.1 tok/s). With nothing else running the plan and the speed are unchanged. Measured
  with a synthetic neighbour on that one machine.
- Malformed numeric flag values are rejected (`--threads 4x` used to run with 4 threads,
  `--threads abc` with 0). Exit code 2, as for other invalid values.
- `--cache-mb` given twice takes the last value instead of failing validation when one was `auto`,
  and `BMOE_CACHE_MB=auto` now means auto-sizing (it used to parse as 0, cache off).
- The per-flag usage text is the table's help, shorter than the hand-written one; the measured
  detail stays in the docs each flag points to.
- The Android builds (`scripts/build-android.ps1`, `scripts/build-hexagon-android.sh`, CI)
  configure with `-DBMOE_BUILD_SERVER=OFF`; CI formats `server/` too and compile-checks
  `bmoe-server` on macOS.
- **CI runs on every pull request, not only on those based on `main`.** A PR stacked on another
  branch was never built until it was retargeted.

### Fixed
- **The plan's "reproduce with" line left out choices the plan had made.** It was a list of flags
  written by hand beside the parameter table, and it had no entry for the devices the plan
  restricted the run to, for the tensor placements the capacity fitter chose, or for a cache the
  plan turned off - which the CLI then sized by itself, so the line reproduced a different run. It
  is rendered from the table now: every setting that differs from the default, in the table's
  order, quoted for a POSIX shell where a value needs it. Internally, the thresholds the rules
  compared against as bare numbers have names, parameter bounds come from named constants, and
  four functions nothing called are gone; `--describe-params` and `--help` are byte-identical.
- **`--auto` gave up streaming whenever the expert cache could not be afforded.** A budget under
  the model's token cycle declined the stream and left the file mapped, on the machine where a
  mapped file is slowest. The floor now turns off the cache alone: the plan keeps `--moe-stream`
  with `--cache-mb 0` when the ledger prices the uncached stream under the mapping, and still
  declines where the drive's read rate was never measured. On a 16 GB Apple-silicon laptop,
  Qwen3.6-35B-A3B Q4_K_M at a 16384 context with about 3 GB reported available: 0.26 tok/s declined
  and mapped, 7.3 tok/s from `--auto` now. With 8.9 GB reported available the plan is unchanged
  (a 5.9 GB cache, 17.8 tok/s). Measured on that one machine.
- **`--auto` on a model split into shards measured the wrong file, and a declined plan quoted the
  cost of the plan it refused.** The storage probe read the path the caller names, which on a split
  model is the first shard and can be metadata alone: on a three-file, 85 GB DeepSeek V4 Flash it
  timed a 5 MB file and reported 101906 MiB/s. It now reads the file that holds the most expert
  bytes (`ModelProfile::expert_file`) and reports 6843 MiB/s on the same drive. And a plan that
  declines streaming for want of room is now priced as what it runs - the file left mapped, nothing
  held - instead of as the streamed allocation: that plan predicted 0.23 s/token against 1.46
  measured. Measured on a 16 GB Apple-silicon laptop, 48 tokens at a 2048 context: declined and
  mapped, 0.69 tok/s; planned with the probe corrected and 12.2 GB reported available, 2.37 tok/s
  (0.35 s/token predicted, 0.42 measured). The first run had 6.9 GB reported available and would
  still decline at that figure, so the two runs differ by the memory the machine reported as well
  as by the fix.
- **A prefill device could be armed at a cost of 0 MiB.** A device that measures as not drawing
  on the host and reports no memory of its own - an NPU fed through a kernel allocator answers so -
  was read as having its own pool and charged nothing. It is charged to the host now. Found on a
  phone, where the plan otherwise recognises the NPU on its own (40x the cores on the wide
  matmul, same result) and arms or refuses it on what the ledger has room for.
- **A device was reported as computing a wrong result when it was right.** The agreement check
  between a device and the host used a relative tolerance of 1e-4, inside the range by which two
  correct kernels differ on a 2-bit quantization (1.9e-4) and on any wide matmul (3e-4 to 4e-4).
  It is 1e-2 now; a wrong kernel is off by the size of the answer.
- **macOS: the planner, `--release-mmap` and the memory telemetry work.** Everything the engine
  asked of `/proc` and `/sys` returned nothing on Darwin, so `--auto` saw a machine with 0 MiB
  available and declined to stream, `--release-mmap` failed with "cannot read /proc/self/maps",
  and the per-token memory columns stayed empty. The mapped regions now come from
  `proc_pidinfo`, available memory and swap from the host's page accounting, the process split
  from the task's own ledger, and the core classes from `hw.perflevel*`. The gates had never been
  run on macOS; all 16 pass there now, with and without Metal.
- **macOS: an evicted expert's pages are released.** Darwin's `MADV_DONTNEED` is advice and frees
  nothing, so the process grew past its cache budget towards the whole expert set (10.6 GB
  compressed against a 4.7 GB budget). Eviction now maps fresh pages over the span.
- **A unified-memory GPU is no longer taken for one with memory of its own.** The probe that asks
  whether a device shares the host's memory compared the system's available figure around an
  allocation, and on an Apple-silicon machine gave both answers on consecutive runs; the wrong
  one applied the capacity fitter's placement and counted one pool twice. It now also watches
  this process's own footprint, which nothing else writes to.
- **The engine reported 0.27.0 in the 0.28.0 release.** The version in `CMakeLists.txt`, which
  `bmoe-cli --version` and the preamble of every metrics CSV print, was not moved with the app's
  and the changelog's; the same had happened at 0.26.0. It is 0.28.0 now, and
  `scripts/check-version.sh` compares the three: CI runs it on every pull request, and both release
  workflows run it against the tag before anything is built. Binaries built from the `v0.28.0` tag
  still print 0.27.0.

## [0.28.0] - 2026-09-29

### Changed
- **The NPU prefill reads only the experts a graph routes to.** The expert arena behind
  `--prefill-device` read every expert of every layer ahead of its routing, on the assumption that
  a wide prefill graph routes to nearly all of them. For short prompts that is not so: with top-4
  routing, a 130 to 480-token prompt routes to about half the experts of each layer of
  Qwen3.6-35B-A3B. The arena now reads a layer in two parts: ahead of its routing, the experts the
  previous graph routed at that layer (consecutive prompts route much alike); at its routing node,
  whatever the routing needs that the prediction missed, ahead of anything else queued. The
  matmul reads only routed experts, so the output is bit for bit the same. A layer routing more
  than `--prefill-routed-full` (default 0.85) of its experts gets the next layer read whole, so a
  long prompt loses nothing; `--no-prefill-routed` restores whole layers everywhere.

  Measured on a 12 GB phone with a Hexagon v81 NPU, streamed, top-4, ubatch 2048, decisions over
  Android screens (130 to 480 tokens), same session with and without, every answer identical:

  | model | experts routed per layer | whole layers | routed | |
  |---|---:|---:|---:|---:|
  | Qwen3.6-35B-A3B Q4_0 | ~50% of 256 | 7.68 s | 4.16 s | 1.85x |
  | Qwen3.6-35B-A3B Q4_K_M | ~50% of 256 | 9.95 s | 5.37 s | 1.85x |
  | Gemma 4 26B-A4B Q4_K_M | ~58% of 128 | 6.69 s | 3.70 s | 1.81x |
  | Nemotron 3.5 30B-A3B Q4_0 | ~79% of 128 | 7.42 s | 6.81 s | 1.09x |

  The gain follows how much of each layer a prompt leaves unrouted: Nemotron routes to most of
  its experts and barely gains. Gates G17f (routed == all CPU, fewer bytes read, with a slowed
  loader too) and G17g (an arena that skips its routing-node reads is caught). See
  `docs/npu-prefill.md`.
- `BMOE_DECIDE` carries the prefill device's own counters, as `BMOE_DONE` does:
  `prefill_dev_read_mib`, `prefill_dev_stall_s`, `prefill_dev_routed` and `prefill_dev_demand`.
  Before, a decision on the device reported `prefill_read_mib` 0.

### Added
- **`--decide-probe FILE` (experimental diagnostic).** Appends one JSON line per decision: the
  experts each layer routed with their router weight, and the choice logits read from every layer's
  last-token state through the model's final norm and head (a "logit lens"; for the last token it is
  exactly what a prefill cut after that layer would answer). Works on the prefill device, where
  `--route-trace` records nothing. See `docs/decide.md`.

### Docs
- The README explains decisions (`--decide`: choosing from a list with one prefill, scored over
  the whole vocabulary) in a section of their own, and its NPU prefill section carries the routed
  arena and its per-model numbers.

## [0.27.0] - 2026-09-28

### Added
- **`--decide`: choose from a list instead of generating, from one prefill and no decode.** A
  session opened with `--decide` accepts `{"cmd":"decide"}` requests: a prompt in two parts
  (`prefix`, the part that repeats from call to call, and `suffix`) and a list of `choices`. The
  answer is read from the next-token distribution after the prompt, as the log-probability of each
  choice's first token over the whole vocabulary, so a decision costs its prefill and nothing else.
  On a model streamed from flash that skips the slow part entirely. Off by default: without the
  flag the request is refused, not fatally, and nothing is allocated. See `docs/decide.md`.

  The session keeps the model state after the prefix and restores it when the next prefix extends
  it, the shape of an agent whose history grows step by step (`--decide-prefix-cache auto|on|off`,
  and `"reuse_prefix":false` per request). The state is the whole sequence state, so hybrid models
  with recurrent layers work too; a `generate()` drops it, so it holds RAM only while decisions
  follow one another. Choices that share a first token, and prompts past the context, are refused
  before anything is prefilled. A decision is always rendered with reasoning off (its answer is the
  first token, which with reasoning on would be the reasoning opener), and `--decide` without
  `--session` is a config error.

  Measured on a PC as a correctness run (Qwen3.6-35B-A3B Q4_K_M, streamed, expert cache off, times
  not a benchmark): an agent's three steps to turn on Wi-Fi were answered right at p 0.986 to 0.998;
  restoring 31 prefix tokens took 8 ms, and the kept state of this hybrid model is 63 MiB.

  Built as policy over a port (`core/src/engine/decide/`): the prompt split, choice checks, scoring
  and the kept-state policy have no llama.cpp include and are unit-tested over a scripted backend
  (`decide_policy`); one adapter drives the live context. Gate G18 checks that a restored prefix
  scores bit for bit what a fresh session computes, that decide and `perplexity()` read the same
  distribution, resident == streaming, and that a generation after a decision is unaffected.

  With `--prefill-device`, a decision is prefilled by the same rule as a chat turn (wide pieces on
  the device, a narrow tail on the CPU, weights back on the host after it), and `BMOE_DECIDE`
  reports `prefill_dev_tokens`. No prefix state is kept there (`auto` resolves to off, `on` is
  refused): llama.cpp saves a sequence through KV views that do not follow the moved model state,
  which gate G18g caught as a restored prefix scoring differently from the same prefix computed.
- **App: Choose from options.** A switch on the chat screen turns the prompt into a question and
  adds a field for options, one per line; the model picks one and each option is shown with the
  probability it put on it. The session always accepts decisions, so switching between Chat and
  Choose never reloads the model.

### Changed
- **App catalog: Nemotron-3.5-Lightning-30B-A3B is now the Q4_0 build from ggml-org** (~18.9 GB)
  instead of a third-party Q4_K_M (~25.5 GB). ggml-org publishes the reference conversions for
  llama.cpp and ships the MTP head as a separate file, which the engine does not load.
- **App catalog: Ornith-1.5-35B-A3B is no longer listed.** The architecture (`qwen35moe`) is still
  supported and streams unchanged; the model can be downloaded by URL like any other.
- `perplexity()` and `generate()` share their log-softmax, batch filling, prefill attribution and
  chat-turn rendering with `decide()` through internal headers, instead of each keeping a copy.
- The tiny test models no longer prepend a space to every text: on their byte-only vocabulary it
  made every string start with the same token.

### Fixed
- The engine reported version 0.23.0 (`bmoe-cli --version`, the `# engine=` line of the metrics
  CSV) through 0.24.0, 0.25.0 and 0.26.0: the CMake project version had not been bumped with them.
  It now matches the release.

## [0.26.0] - 2026-09-28

### Added
- **`--prefill-device`: prefill on the NPU, decode on the CPU, on a model larger than RAM.**
  Measured on a 12 GB phone with a Hexagon v81 NPU, Qwen3.6-35B-A3B Q4_0 streamed: a 1418-token
  prompt prefills in **8.2 s instead of 63.8 s (172 against 22.2 tok/s, 7.8x)**, a 1921-token one in
  11.2 s instead of 106.5 s. Short prompts do not gain (121 tokens: 9.5 against 9.95 s), because
  the device path reads the whole expert set once per graph and a short prompt is all read.

  Wide prefill graphs run on the device and decode stays on the CPU, exactly as without the flag.
  The weights are moved per graph, not per model: the scheduler runs each op where its weight
  lives and re-decides that for every graph, so rebinding a weight's buffer between graphs moves
  its ops, with no llama.cpp change. Device graphs and CPU graphs are kept to different widths so
  llama.cpp never reuses one for the other.

  With `--moe-stream` the device never holds the model: two layer-sized slots, filled from flash
  by loader threads while the device computes the other one (about 900 MB for the model above).
  The model state moves into the device's host buffer, so decode and prefill share one KV cache.
  A weight type the device's matmul refuses is carried to it in the nearest one it takes, converted
  once at load. Layer weights an op reads other than as a matmul's matrix (norms, biases, Gemma 4's
  per-expert scale) go to plain device memory, found from the ops of the capture graph: a backend
  may map its `WEIGHTS` buffers for its matmul alone (Hexagon with DMA64 does, and aborted the
  first Gemma 4 prefill on it). The buffers llama.cpp first held the model state in are handed
  back to the kernel after the move instead of doubling the KV cache (1760 MiB on Gemma 4 at an
  8192-token context). Gemma 4 26B-A4B prefills 238 tokens in 5.85 s instead of 16.2 s; at an
  8192-token context and a 2000 MiB cache it does not fit a 12 GB phone with the device path on.
  The compute-buffer reservation is redone with the weights on the device and the logit rows
  capped, which kept the CPU's buffer at 154 MB instead of 2.2 GB and decode at 3.25 tok/s (3.41
  without the flag).

  Off by default; the app has it as **Prefill on the NPU (Snapdragon only)** in its own **NPU**
  section of Settings, shown disabled with the reason on a phone without a Hexagon NPU. Needs a
  model whose expert tensors the NPU takes (Q4_0, Q4_1, Q8_0, IQ4_NL, MXFP4) and the Hexagon backend
  in the build (`scripts/build-hexagon-android.sh`). The NPU computes in fp16, so the output is not
  identical to the CPU's. A prefill device that is missing or does not open (a Snapdragon older than
  the backend's v73 floor) no longer fails the load: the engine says so and the run stays on the CPU. Gates G16 and G17 prove the placement against a loopback device on the
  host, bit for bit; that loopback RPC device is a test fixture only, and no front-end accepts an
  RPC endpoint. A ubatch narrower than `--prefill-min-tokens` is a config error (no piece could
  reach the device), and a failed expert read fails only the prefill it happened in. See
  [docs/npu-prefill.md](docs/npu-prefill.md).
- **Telemetry:** `prefill_dev_tokens`, `prefill_dev_nodes`, `prefill_dev_read_mib` and
  `prefill_dev_stall_s` in `BMOE_DONE` and the CSV trailer.

### Changed
- **llama.cpp submodule bumped** to upstream master `965f897` of 2026-09-26 (530 commits past
  `b10666`), as the one-commit fork branch `bmoe/expert-ready-hook-2609`. What it brings here is the
  Hexagon backend's K-quants: the NPU now takes a Q4_K_M, the quantisation the app's catalog ships,
  so the NPU prefill needs no special build of the model. Measured on Qwen3.6-35B-A3B Q4_K_M, 1418
  tokens: **80.6 s on the CPU, 10.0 s on the NPU (8.1x)**, with no weight converted. On the Q4_0 the
  prefill is unchanged (8.3 against 8.2 s): the device now waits on the flash, not on its own maths.
  Upstream's CPU `mul_mat_id` gained a tiled path that reads an expert before the classic loop, so
  the expert-ready hook now fires ahead of it (G4 proves it gates every read); upstream renamed the
  draft parameters' `n_past` to `pos0`.
- **`--prefill-loaders N`** (default 8) sets the arena's loader threads apart from `--io-threads`, the
  decode's read lanes; the app has it as **NPU loader threads**.
- **The release APK carries the Hexagon backend** and a DSP skel for each NPU generation it supports
  (v73, v75, v79, v81). It is built by `scripts/build-hexagon-android.sh` in upstream's Snapdragon
  toolchain image, in a CI job of its own with a read-only token, no secrets and the image pinned by
  digest; the job that signs the APK runs no third-party code. The CPU side keeps the CPU-only
  release's API level and ARM target, so decode is the same code on every phone as before.
- **A GPU-type device that cannot reach host memory stays out of a run that did not ask for it.**
  With no devices given, llama.cpp lists every GPU it finds and the context opens a backend on each;
  the engine never gives one a layer, so a device with neither a host buffer type nor buffers over
  host pointers (the Hexagon NPU) could only cost a DSP session on every Snapdragon, switch off.
  Only such devices are dropped, read off each device's capabilities: Metal, CUDA and Vulkan are
  listed exactly as before.

## [0.25.0] - 2026-09-28

### Added
- **Nemotron 3 / 3.5 MoE (`nemotron_h_moe`), the third expert layout: gate-less.** Each expert is
  up, ReLU², down, so a layer names two expert tensors (`ffn_up_exps`, `ffn_down_exps`) and the
  registry row leaves the tail slot empty, as the fused `gemma4` row does. The rest of the
  architecture sits on the resident side of the seam: a hybrid Mamba2 / attention / MoE stack
  (only the MoE blocks bind), optional latent projections the experts run between, an always-on
  shared expert, and a trailing MTP block that llama.cpp skips at load. Reference model:
  Nemotron-3.5-Lightning-30B-A3B. `make-tiny-moe.py --arch nemotron_h_moe` emits that whole shape
  in miniature, and it is a third byte-identity gate next to `qwen3moe` and `gemma4`.

  No two MoE blocks are adjacent in this architecture, so the forward predictors
  (`--predict-prefetch`, `--route-ahead`, the stale half of `--predict-log`) have no next layer
  to target and do nothing on it. The gates check that from the file and report those three
  checks as N/A there instead of passing them vacuously; their byte-identity halves still run.
- **Ornith-1.5-35B-A3B**, which is the `qwen35moe` architecture and needed no engine change.
- Both models in the Android catalog at Q4_K_M.

## [0.24.0] - 2026-09-07

### Added
- **`--release-mmap`: hand back the model file's mapping after load, which on Windows is worth
  +46% decode.** llama.cpp maps every gguf it loads and keeps the mapping for the model's
  lifetime. That is load-bearing for the streamer, which rebinds expert tensors onto the file's
  native layout, but it is not free: on Windows, while a section of a file is alive, NTFS
  serialises concurrent unbuffered reads on that file, and a lane opened while the section
  existed keeps serialising against it even after the section is gone. Four I/O lanes therefore
  deliver exactly one lane's throughput, which is why lanes and threads have always measured dead
  on the desktop host and why the engine read at roughly a third of what the drive can serve.

  Measured with `bmoe-iobench` at the engine's own request shape (576 KiB, 4 lanes, O_DIRECT) on
  an NVMe host: **2400-2660 MiB/s with no mapping, 895-930 MiB/s with one held open, 2400 again
  once the mapping is dropped and the lanes are reopened.** Confining the offsets (`--range-mb`),
  committing the destination afresh (`--fresh`) and running the lanes against a busy CPU
  (`--compute-load`) all move the number by a few per cent; the mapping moves it by 2.6x. The
  same three cells on the 12 GB Android phone are flat: f2fs does not serialise, so there is no
  read-path gain to collect there. The flag is implemented on POSIX anyway (munmap of the file's
  VMAs, inert placeholders left in their ranges), and the phone then turned out to gain for a
  different reason — see below.

  With the flag, once nothing reads through the mapping any more the engine unmaps the file,
  closes its section and reopens the reader lanes. Whether that is safe is decided by looking rather
  than by reasoning: the engine asks the OS whether any weight the capture pass observed still points
  inside a mapping of the model files, and declines if any does. One check covers every residency
  policy at once — a dense set deliberately left mmap'd, a table held back as oversized, or a tensor
  no name-based accounting could have found.

  It stays opt-in because the check answers for the pointers the capture pass saw and for no others:
  a graph shape this session never built could hold another one. That residue, plus the gguf tensors
  no policy owns once the MTP draft adds a second graph, is the remaining unknown. llama.cpp is not patched and
  still believes it owns its mapping, so what it will unmap and close at teardown is left in place
  as an inert placeholder. Off by default.

  Host A/B, Qwen3.6-35B-A3B Q4_K_M, cache 3000 MiB, 4 lanes, overlap, dense anon, 96 tokens,
  interleaved: **3.16 to 4.63 tok/s (+46%)**, flash stall per token **0.182 to 0.074 s**, per-read
  latency p50 **2.49 to 1.20 ms**, with bytes read, cache hit rate, evictions and re-reads
  identical to the digit and the generated text byte-identical.

  On the phone the flag pays too, by a different mechanism and by less. Flash stall is unchanged in
  every cell (0.087-0.093 s/token with the flag and without), exactly as the microbenchmark
  predicts, but CPU time per token falls about 9% and decode comes out 5-9% ahead: holding a 20 GB
  mapping registered is not free for a kernel already under memory pressure, and handing it back
  removes that. Prefill, model load and TTFT are unaffected. Preliminary — two 48-token cells per
  variant in both orders, against a 20% cell-to-cell spread on this device — so it is recorded as a
  direction, not a number, pending a long run.

  The demo app exposes it as **"Release the model mapping"**, enabled only under a dense policy that
  rebinds every weight into the app's own memory (Anon or Pinned) — under Mmap or Warm the engine
  looks at its own pointers and declines, so the switch would be one that silently does nothing. Off
  by default, for the same reason the flag is: the phone's number is a direction.
- **`--row-stream`: dense tables the graph only gathers rows from, served from flash.** The dense
  policy has one shape for every non-expert weight, and it is the right shape for a weight that is
  multiplied: read it whole, keep it resident. A token embedding table is not that. The graph
  gathers one row of it per decoded token out of a vocabulary of hundreds of thousands, and on a
  big model that is hundreds of MiB of RAM bought for a kilobyte of use. With this flag such a
  table is bound to reserved address space and only the rows the graph is about to read are pulled
  in, in 16 KiB slabs, inside a bounded LRU window (`--row-stream-mb`, default 64). The
  reservation mirrors the tensor's own byte layout, so ggml's address arithmetic is unchanged and
  the gather kernel is untouched: the trick the expert cache plays on `mul_mat_id`, at row
  granularity.

  Which tables qualify is not a list and not a name pattern. During the capture decode every
  reference to a dense weight is classified by how the node used it, and a table is served only if
  every reference was a row gather taking it as the table, with an index that is materialized
  before the node runs. Both are properties of the graph, so a model with tied embeddings, where
  the table is also the output head, fails the first test on that matmul and is left alone on any
  architecture without a special case; Qwen3.8-Flash-Next's 51B n-gram table is row-gathered but by
  hashes computed inside the graph, so it fails the second and keeps the size guard measured for it
  in 0.22.0. `IRowSource::materialize()` is the fallback if some later graph reads a served table
  any other way: the whole table is pulled in and the run says so on stderr.

  Measured, byte-identical to the resident reference in every cell. On the 12 GB test phone via
  adb: Qwen3.8-Flash-Next UD-IQ3_XXS, pinned dense **4313 to 3816 MiB** (-497), and
  Qwen3.6-35B-A3B UD-Q3_K_XL, pinned dense **2436 to 1921 MiB** (-515), for 0.3 MiB resident and
  0.4 MiB of flash read across the generation, against 4.5 GB of expert reads on the same run.
  Expert bytes, cache hit rate, evictions and re-reads are identical to the digit with the flag on
  and off. Throughput is neutral so far: interleaved host cells on Qwen3.6-35B-A3B Q4_K_M gave 2.22
  and 2.30 tok/s off against 2.27 and 2.31 on, a spread smaller than the one between the two
  baselines, so the flag ships off by default and the claim it makes is about RAM, not speed. The
  RAM is the point: on the model whose 4.3 GB pinned dense set is invisible to the kernel's reclaim
  accounting, half a gigabyte handed back goes straight to the cause of the 2 to 7 second tokens
  documented in 0.22.0. Gates `G15a`/`G15b` prove identity on all three tiny models, the second
  with a window of one slab so nearly every gather re-reads what the last one handed back. New
  port `bmoe/row_source.h`, adapter `core/src/moe/row_stream.cpp`, docs in
  `docs/row-gathered-tables.md`, app switch **Stream row-gathered tables**.
- **`--expert-substitute L`: cache-aware expert substitution (experimental).** Before a decode
  routing is committed, every expert already in the LRU cache gets its score raised by `L` times this token's
  score range and the top-k is taken again, so a resident expert takes a slot only when the router
  scored it within that margin of the one it displaces. The same number of experts runs; fewer of
  them cost a flash read, and the weights are the router's own. The mechanism is the
  cache-conditional rerouting of Skliar et al. (arXiv:2412.00099) with the cache in front of flash
  instead of DRAM and the range taken per token, so there is no calibration state. The scores are
  read from the tensor the graph itself sorted, which is exact for any gating function and alive at
  the callback by construction; the gate input is not (on Gemma 4 the allocator had recycled it),
  and a new gate cell caught that. Measured on the desktop on Qwen3.6-35B at `0.15`: 258 → 119 MiB
  of flash per token, 2.37 → 3.84 tok/s, perplexity up 1 to 4 % on two held-out texts and
  tinyMMLU 88 → 84 of 100 (94 identical predictions), HumanEval (first 50) 42 → 42 with 69 instead
  of 292 MiB of flash per token and 2.36 → 5.53 tok/s across a warm session; `0.30` costs 25 % in
  perplexity, `0.60`
  destroys the model (perplexity 31) while its prose still reads well. Experimental: one model,
  desktop numbers, the on-device A/B still owed. Off by default, decode only, refused without a cache and outside `[0, 1]`. The run summary, the CSV
  (`experts_reranked`, `experts_substituted`, `substitute_lambda`) and the app's metrics view carry
  its actual bite. See [docs/cache-aware-substitution.md](docs/cache-aware-substitution.md).
- **`--ppl FILE`: teacher-forced perplexity, and `--ppl-step` for the decode regime.** Scores a
  fixed text instead of generating one, with the mean NLL, the perplexity and the next-token hit
  rate, so a lossy setting gets a scale instead of a coin flip: greedy output only moves when a
  perturbation crosses an argmax boundary, whatever its size. `--ppl-step` scores one token per
  decode. A wide batch routes every position of a layer before reading any of it, so a policy that
  consults the cache barely fires there (1 to 3 % of the slots it examined, against 26 to 28 % in
  decode) and the number says nothing about it; stepping is the regime the policy acts in. Both
  policies report what they did (`ppl-policy:`), so an inert flag cannot pass unnoticed.
  `--ppl-list FILE` scores many texts in one session and `--ppl-choices A,B,...` reports each
  choice's log-probability after the text, which is what a multiple-choice benchmark compares;
  `scripts/tinymmlu-bench.py` runs tinyMMLU on top of them, one cell per setting, and
  `scripts/humaneval-bench.py` runs HumanEval over `--session` and grades the completions.
- **"Prefer cached experts" in the app**, under Speed / quality → Experimental, as a percentage of
  the score range (10 to 30, default off, disabled with the cache off), with a warning from 20 % up.
  Listed under the app's Experimental group.
- **Qwen3.8-Flash-Next Q2_K in the app catalog**, next to the UD-IQ3_XXS. Its dense side is at
  2-4 bit: 2.4 GB pinned instead of 4.3, on a phone where that set is walked every token and is what
  caps the expert cache. A plain `llama-quantize` build without an importance matrix, so the experts
  are coarser than the UD file's; the row says so. Six shards, ~80 GB, downloaded and resumed like
  the other sharded entries. Every published dynamic quant of this model keeps the dense side at
  5-8 bit whatever its overall size; this is the one file that does not.

### Changed
- **Every run says which mode it ran in, and `--moe-stream` now brings a cache with it.** A first
  command with nothing but `-m`, `-p` and `-t` ran plain llama.cpp on mmap: no streaming, no cache,
  and a dense policy that only applies once streaming is on. The report said none of this, because
  the `moe-stream:` block only prints when streaming is enabled, so a baseline run read as a
  measurement of this engine. Two changes: a `mode:` line is printed unconditionally, naming the
  flag when a MoE model ran without streaming, and `--cache-mb` defaults to `auto` whenever
  `--moe-stream` is on, since the previous default of 0 meant the cache was off. On a 16 GB host
  streaming Qwen3.6-35B-A3B Q4_K_M, the cache default alone is 1.16 to 2.35 tok/s and 585 to 238
  MiB read per token, same output. An explicit `--cache-mb` or `BMOE_CACHE_MB` still wins,
  including an explicit 0, and the library's own default is unchanged: the CLI resolves this, so an
  embedder passing 0 still means no cache. Reported by @eiffel31 (#186).
- The CSV summary trailer gains `row_table_MiB`, `row_resident_MiB`, `row_rows`, `row_reads`,
  `row_read_MiB`, `row_evictions` and `row_io_errors`, and a `moe-rows:` end-of-run line appears
  when a table qualified. All are absent from the per-token rows, which the policy does not touch.
- `--cache-mb auto` no longer reserves the size of a row-streamed table for a conversion that will
  not happen. It deducts the window instead, so the cache gets the RAM the policy freed rather than
  the engine planning for both.
- **macOS reads uncached (`F_NOCACHE`), and `o_direct` reports the open's real outcome everywhere.**
  A direct request on Apple applies `fcntl(F_NOCACHE, 1)` to every reader descriptor — the kernel
  stops caching that file's pages — instead of silently returning a buffered fd (Apple has no
  `O_DIRECT`). It is a caching hint, not an I/O mode: no alignment contract, no DMA promise, so a
  direct reader on Apple keeps ordinary `pread` semantics and skips the O_DIRECT bounce path rather
  than inheriting Linux-only alignment requirements. Independently, the `o_direct` telemetry field
  (CSV preamble, decode-trace header, streaming banner) now comes from what the shard opens
  achieved — the AND across shards, after every platform refusal and open-time downgrade — instead
  of from the requested configuration, so a run served buffered says `0` on every platform. Host
  measurements in the PR (#179).

### Fixed
- **A tied output head left half the biggest dense weight reading the model's mmap.** When a gguf
  carries no `output.weight`, llama.cpp builds the output head from the token embedding table, and
  the model then holds **two** `ggml_tensor` objects, identically named, over the same file bytes.
  The capture pass recorded weights in a map keyed by name, so it kept one of them, and
  `--dense-weights anon` / `ahwb` rebound that one: the twin went on reading the mmap for the whole
  run. On a model past RAM that is the output projection — a tensor whose per-token cost rivals all
  the routed experts together — served by page faults from flash, which is precisely what those two
  policies exist to prevent. Gemma is in this case, and so is any architecture that ties its
  embeddings.

  The capture now records every distinct leaf object, deduplicated by address, and the dense policy
  folds tensors over one file range into a single entry with an alias list, rebinding them all onto
  the same buffer. Bytes are still read once and memory is still allocated once — on the gemma4
  gate, the same 70 anon buffers as before — and every byte-identity gate passes unchanged. The
  same fix is what makes the mapping releasable on those models rather than a crash.

  What this is worth in throughput is **not measured**. The mechanism is certain, the size of it is
  not: it depends on how much of the mapped table the kernel was still holding, which on a phone
  under reclaim is a different story from a desktop with room to spare. Gemma-4-26B on the test
  phone is the cell that would price it, and it is owed.
- A sharded catalog entry (DeepSeek V4 Flash, Qwen3.8-Flash-Next) read as on-device as soon as its
  first shard landed, which is the smallest file of the set and arrives seconds into the download:
  the row lost its progress bar, a Run on the incomplete set failed at load, and if the download
  chain died there was no Download button left to resume it. The legacy-merged-file rule, meant for
  a single-file gpt-oss from an earlier release, now applies only when the entry's file name is not
  one of its shards. The app module gains its first JVM unit test for the rule, run in CI.
- `bench-report.sh` measured the model with `du` on the path as given, so a Hugging Face cache
  symlink reported 0.0 GiB and a split model counted only the shard on the command line; sizes now
  dereference (`stat -L`) and sum every sibling shard. The same raw-path size fed the storage
  probe's offset, and the probe trusted `dd`'s exit code while assuming a full 1 GiB was read: on
  a short read, or a filesystem that takes `iflag=direct` without honouring it, that printed rates
  no drive can do (110 GiB/s in the first community report, #192). The rate now comes from the
  byte count in `dd`'s own summary, and a physically impossible result prints `n/a` with a note
  instead of a number. (#193)

## [0.23.0] - 2026-08-29

### Fixed
- **Windows `bmoe-cli.exe` looked broken when double-clicked (#181).** A console program started
  from Explorer gets a console of its own, prints its usage because no model was given, exits,
  and the console vanishes with it: a window that flashes and disappears, indistinguishable from a
  crash. Now, when the console was created for this process alone, the no-model path says it is a
  command-line program and waits for Enter before closing; from a terminal nothing changes. The
  release archive's README.txt opens with the same fact and a complete Windows command, and no
  longer points a Windows user at a bash script as the only instruction. The Windows build also
  links the MSVC runtime statically, so the exe no longer needs the VC++ Redistributable to start.

### Added
- **Prefill-phase attribution in `BMOE_DONE` and the CSV `# summary`.** `prefill_cpu_s` /
  `prefill_read_mib` / `prefill_io_s` / `prefill_stall_s` / `prefill_mgmt_s`: the prompt phase's
  own split of the same cumulative counters the decode fields come from, as session-level deltas
  across the prefill chunks — the streamer is untouched. On a >RAM model the prompt is what the
  user actually waits for before the first token, and until now the phase carried a single bare
  wall number (`prefill_s`) with no compute/flash split; these keys are what settles which of
  the two binds at a given prompt length (#173). The CSV `# summary` trailer carries the same
  five raw fields under the same names and units — appended keys, so existing readers ignore
  them. Host measurements in the PR.

## [0.22.0] - 2026-08-28

### Added
- **Qwen3.8-Flash-Next (`qwen4exp`) recipe.** The Qwen4 architecture preview (125B total, ~6B
  active) routes over 512 experts at top-10 plus one always-on shared expert that stays resident;
  the experts name the standard split suffixes, so streaming is one registry row. The hybrid
  gated-delta SSM / sparse attention stack, its indexer and the per-block hyper-connection
  tensors are dense-side llama.cpp code, invisible to the streaming seam. What is new is one
  resident tensor: `per_layer_token_embd`, the n-gram embedding table, a single 2-D tensor of
  320,001,536 rows carrying 51.2 B parameters (~28.8 GB at IQ4_NL, about 43 % of a released
  file), read sixteen 160-wide rows per token. Not indexed by expert, so not streamed; see the
  guard below for why it no longer kills the run. Runs on the 12 GB test phone at 1.79 tok/s
  (UD-IQ3_XXS, dense weights pinned, 1250 MiB cache): the first model this engine has met that is
  compute-bound on device, 81 % of a token in compute against 11 % waiting on flash, because its
  4.3 GB dense side is walked every token. Pinned dense weights are a requirement here, not a
  tuning: `anon` swaps 6 GB to zram and stalls for 12-20 s on single tokens, `mmap` refaults the
  whole dense set every token (0.05 tok/s). Listed in the app catalog as a three-shard download
  (~82 GB on disk). The README hero clip is a later in-app run of the same file: 2.03 tok/s over
  a 72-token answer, cache 1000 MiB, cold experts dropped at 100 %, 54 % cache hit, real time.
  On the final pin (`b10666`) three in-app runs of that prompt averaged 2.5-2.6 tok/s (second-half
  median 2.6-2.7), and the same argv over `adb shell` produced byte-identical output at 2.2 tok/s
  under the shell's lower CPU frequency cap. The one slow token each run shows (2-7 s, tens of
  thousands of major faults, RSS falling and zram swap rising by the same 200-500 MiB) is the
  kernel reclaiming the anonymous expert cache under the ~0.9 GB the pinned dense set leaves
  free; it does not appear over adb, where the app's own footprint is absent and 1.3 GB stays
  free. Freeing dense RAM (requantizing the dense side offline) is the lever, not the cache.
- **Engine reports 0.22.0.** `project(VERSION)` in `CMakeLists.txt` is moved with the app version
  this time, so no metrics CSV from this release names the previous engine.
- **Dense tensors larger than available memory stay mmap'd.** The dense policy assumed the
  largest dense tensor was an embedding or lm_head and read every dense tensor whole into its
  own buffer. On `qwen4exp` that meant Anonymous asked for a 28.8 GB allocation and Pinned hit
  the dma-buf ceiling, either way dying at load, for a table the graph touches a kilobyte at a
  time. A dense tensor larger than the kernel's `MemAvailable` is now held back under every mode:
  it stays mmap'd, leaves the warm sweep and the residency sensor (which would otherwise report a
  dense set that can never be resident), is not counted by the auto cache budget as a conversion
  to reserve for, and gets `MADV_RANDOM` so a fault maps one page instead of a readahead window
  the gather never touches. The rest of the dense weights still get the mode the run asked for,
  and one stderr line names what was held back and why. The bound is size, not access shape: a
  row-gathered table that fits keeps its mode, because demand-faulting one that fits measured
  −16 % decode (#135). Inert on every other supported model: Qwen3.6-35B reads the same 1785 MiB
  into the same 613 buffers under `anon`, and `warm` and `mmap` match their baselines to the
  decimal. See [docs/android-memory.md](docs/android-memory.md).

### Added
- **Community benchmarks.** `scripts/bench-report.sh MODEL.gguf` runs the fixed README protocol on
  any Linux/macOS host (256 greedy tokens, the reference prompt, auto cache, 4 lanes, overlap,
  dense weights out of the page cache), records CPU / RAM / drive and the drive's measured
  O_DIRECT rate at 512 KiB requests from the model file itself, and prints the two markdown tables
  a report needs, every column read from the CSV `# summary` trailer by name. A `benchmark-report`
  issue form collects them and [docs/community-benchmarks.md](docs/community-benchmarks.md) holds
  the protocol, the hardware wanted and the results table, seeded with the README rows. Any
  supported MoE in any quantization is a row; the catalog models are listed as the ones that line
  up with the README, not as a requirement.
- **Prebuilt `bmoe-cli` on every release.** A `release-host` workflow builds a static, portable
  CLI for Linux x86_64 / aarch64, macOS arm64 and Windows x86_64 from a clean checkout of the tag
  and attaches the archives to the release, so a benchmark contributor downloads one file and runs
  `BMOE_CLI=... scripts/bench-report.sh` with no toolchain. Portability over speed: `GGML_NATIVE=OFF`,
  x86_64 assumes AVX2, aarch64 assumes armv8.2-a+dotprod+fp16; anything older builds from source.

### Changed
- **llama.cpp submodule bumped** to upstream `4e97ac8` (tag `b10666`), the first master with
  [ggml-org/llama.cpp#27742](https://github.com/ggml-org/llama.cpp/pull/27742) (Qwen3.8-Flash-Next
  support) merged, with the expert-ready hook rebased on top, still a single-commit delta over
  stock upstream. The recipe was written against the PR head and needed nothing changed for the
  merged form: same `qwen4exp` architecture string, same expert suffixes, same
  `per_layer_token_embd` tensor, and the Unsloth ggufs the catalog points at are the files
  converted on release day. Byte-identity gates pass on the new base. App version 0.22.0
  (versionCode 37).
- **Telemetry attribution stops calling unmeasured runtime "compute".** Overlap `stall` is now the
  **union of stalled intervals** — the cumulative wall time during which at least one compute thread
  was blocked on a streamed expert — instead of the summed per-thread block time divided by the
  thread count, a mean that understated the stall whenever a minority of threads did the waiting and
  quietly dumped the difference into the `compute_ms` residual. The residual `compute_ms` /
  `compute_s_tok` fields keep their existing meaning for protocol compatibility. The app panel now
  draws four bars — compute (process CPU time over the compute threads, an attribution proxy),
  flash wait (measured `io`/`stall`, in the end-of-run summary too: `io_s_tok`/`stall_s_tok` instead
  of inverting the clamped residual), cache mgmt, and **unattributed** (the off-CPU wall time — zram,
  preemption, faults — the residual used to absorb).
- **Compatibility note:** under `--overlap`, `stall_ms` and `stall_s_tok` changed meaning — they are
  the critical-path union now — so these columns are **not comparable with CSVs produced by older
  releases**; compare them only within one engine version. Fixes #98.
- **The benchmark docs are a guide now, not a lab notebook.**
  [`community-benchmarks.md`](docs/community-benchmarks.md) opens with a "start here" for the three
  cases a contributor is actually in — PC or laptop, Android phone, Apple hardware — each with the
  command and what to paste back, plus the settings-override table that used to be one buried
  sentence and an explicit adb protocol for phones. "Hardware we want to see" moved to the end and
  became open questions: as the second section it read as a shopping list, when the point is that
  any hardware is a useful row. [`benchmark-method.md`](docs/benchmark-method.md) drops the
  reference device from its opening (named once at the end, as the provenance of the published
  numbers) and gains the section it was missing: what each knob does, when to move it, and which
  telemetry field says whether moving it worked. The issue form asks for the RAM regime explicitly.
- **The community protocol pins `--ubatch 512`**, which the Android app has always done and
  `scripts/bench-report.sh` never did. Prefill width costs resident memory (320 MiB reserved at a
  2048 context against 80 MiB at 512) and every reserved MiB is one the expert cache does not get,
  so a host row was quietly running a different configuration from the app it is compared against.
  Override with `UBATCH=`; `UBATCH=0` restores the old full-width behaviour. The five maintainer
  rows in the table predate this and are marked as such.
- **The app path says which settings to change.** An in-app row was being invited without saying
  that the app ships cold-expert dropping at 75 %, a lossy speedup the CLI protocol does not use, so
  a telemetry screenshot was not the configuration it was being compared against. The page now names
  the three settings to match (dropping off, cache auto, context 2048) and says that a phone row
  cannot fill the storage-rate column.
- **Two platform limits written down** in [`limitations.md`](docs/limitations.md). macOS has no
  `O_DIRECT` and the engine does not call the `F_NOCACHE` equivalent, so expert reads there go
  through the page cache — while the metrics still say `o_direct=1`, because that field records the
  requested configuration rather than what the open did. And there is no iOS target, so there is no
  supported way to run the engine on an iPhone or iPad. Both were already true and undocumented.

## [0.21.0] - 2026-08-25

### Added
- **The expert cache says when it cannot hit.** One token's worst-case routed bytes are priced at
  load from the model's shape alone — every bound layer's expert-entry bytes times
  `min(top_k, n_expert)`, at the top-k the run actually applies — and the engine prints one stderr
  line when the resolved budget falls under it. Below that cycle global LRU evicts precisely what
  it is about to read, so the hit rate is 0 % while the run still pays the management and the RAM.
  It warns rather than refuses: the budget is legal and the output byte-identical, so the engine
  states the fact and leaves the choice alone. The number is not the fixed `cache_min_mb` floor,
  which is what made this invisible: a budget can clear the floor and still sit under *this* model's
  cycle, and `--n-expert-used` widens the cycle without touching the budget. Validated on device on
  Gemma 4 26B (cycle 902 MiB: 800 MiB measures a 0.0 % hit against 26.8 % at 950 MiB, decode
  1.42 → 2.01 tok/s across that gap) and Qwen3.6-35B (cycle 582 MiB: 500 MiB measures 0.0 % against
  36.0 % at 650 MiB). By @gjjkbssg (#165, #167).
- **`cache_cycle_mb` in the metrics preamble.** The same number, recorded next to the budget it
  should be judged against, so a committed CSV says on its own whether its cache could ever have
  hit — no second run of the same model and top-k to compare with. Named and explained in the app's
  metrics view like every other cache field, rather than falling through as a raw key. See
  [docs/telemetry.md](docs/telemetry.md) and [docs/cache-sizing.md](docs/cache-sizing.md).

### Changed
- **Finer expert-cache rungs below 2000 MiB in the app.** The ladder went 500 → 1000 → 2000, and
  that x2 is where the choice is sharp: on an 8 GB phone 1000 MiB runs and 2000 MiB gets the app
  killed by the OS, so the step handed the user a cliff instead of a setting. 1250, 1500 and 1750
  fill it; above 2000 the existing 1000 MiB step is a small fraction of the budget and is unchanged.
  Reported by @eiffel31 (#146).

### Fixed
- **The build reports its own version again.** `project(VERSION)` in the top-level `CMakeLists.txt`
  still said `0.19.0` after 0.20.0 was cut, and since that is the single source of `BMOE_VERSION`,
  every 0.20.0 build self-reports as 0.19.0 — in `bmoe-cli --version` and in the `engine=` line of
  every metrics CSV it wrote. Any CSV committed between 2026-08-17 and this release names the wrong
  engine; nothing else was affected. Reported by @gjjkbssg (#163).

## [0.20.0] - 2026-08-17

### Added
- **Ling 3.0 (`bailingmoe3`) recipe.** Ling-3.0-flash (127B total, ~5B active) routes over 512
  experts with a per-expert bias (the `lfm2moe` pattern) plus one always-on shared expert that
  stays resident; the experts name the standard split suffixes, so streaming is one registry row.
  The leading dense blocks never bind, and the trailing NextN/MTP block names expert tensors but
  is not even loaded (llama.cpp defaults `load_mtp=false`), so it never streams. The hybrid
  KDA/MLA attention stack is dense-side llama.cpp code, invisible to the streaming seam.

### Changed
- **llama.cpp submodule bumped** to upstream `3733366` (BailingMoE3 support) with the expert-ready
  hook rebased on top, still a single-commit delta over stock upstream. Byte-identity gates pass
  on the new base. App version 0.20.0 (versionCode 35).

### Fixed
- **`--mtp` kept working across the bump.** Upstream now skips the nextn/MTP tensors at load
  unless `load_mtp` is set, and the flag defaults to off, so the second context `--mtp` builds
  over that block would have found its tensors missing. Worse as a failure mode: `n_layer_nextn`
  is read from the gguf metadata and stays non-zero regardless, so the "this model has no trained
  MTP head" check would have passed and the trouble surfaced later. The block is now requested
  exactly when speculation asks for it. Verified on Qwen3.6-35B-A3B: 17/19 drafts accepted,
  3.43 tokens per verify decode.

## [0.19.0] - 2026-08-01

### Added
- **Split (multi-shard) ggufs stream natively.** Hugging Face rejects single files above 50 GB, so
  every large model ships as `-00001-of-0000N.gguf` shards — and until now the streamer assumed one
  file, forcing a merge with double the disk. `gguf_offsets` now fans the first shard out to the
  whole set and resolves every tensor to its (shard, offset); the expert streamer and the dense
  loader open one positioned reader per shard and route each read by the tensor's shard index. Pass
  the first shard, as with llama.cpp itself; a missing sibling fails the load with the shard named.
  The byte-identity gates gained a 4-shard fixture (metadata-only first shard, the layout large
  quants actually use) proving streamed == resident across shard boundaries.
- **The app downloads sharded models.** A catalog entry can list several shard files; they are
  fetched sequentially (each resumable, one aggregate progress bar, free space checked once
  against the whole remaining set) and the model list offers the first shard — the file the
  engine opens. gpt-oss-120b turns from a "merge it on a PC" recipe into a one-tap download, and
  DeepSeek V4 Flash UD-IQ2_M (~91 GB, three shards) joins the catalog. Deleting a sharded model
  deletes the whole set. App version 0.19.0 (versionCode 34).
- **DeepSeek V4 Flash (`deepseek4`) recipe.** V3.2-style expert routing — 256 routed experts with a
  per-expert bias (the `lfm2moe` pattern) plus an always-on shared expert that stays resident — over
  the standard split expert suffixes, so streaming is one registry row. The V4 attention machinery
  (compressed sparse attention, the lightning indexer and its dedicated KV cache) is dense-side
  llama.cpp code, invisible to the streaming seam. Requires a llama.cpp with DeepSeek V4 support
  (the pinned submodule has it).
- **`--ngram` — a second draft source for the same verify loop, drafting from repeated text instead
  of from a trained head (off by default).** It takes the last few tokens, finds where that exact run
  occurred before in the prompt or in what has been generated, and proposes whatever followed. No
  head, no draft context, no decode, no expert read — and it works on any model, including the ones
  `--mtp` refuses for want of a `nextn` block (verified on Qwen3-30B-A3B). Verification is unchanged,
  so it is exact in the same sense `--mtp` is and carries the same non-bit-reproducibility caveat;
  neither belongs in a byte-identity gate.
  It was built because of what the flash-split counter said about MTP, not on a hunch: at draft 3 on
  the host, **the head's own routing was 2.9% of the extra bytes a speculated run streams — the other
  97.1% was the widened verify batch**, which every source pays. So a cheaper draft producer is worth
  almost nothing, and the one property that could matter is that this source can *decline to draft at
  zero cost*, which the head cannot: below `--ngram-min-match` it proposes nothing, the batch is never
  widened, and the step is exactly a plain single-token decode.
  **Measured, that floor holds per step but not per run, and the feature does not win.** Host,
  Qwen3.6-35B-A3B-MXFP4 streamed, 256 greedy tokens, back-to-back with `off` run twice: on free prose
  6.51 tok/s against a 5.80/6.59 noise band — inside it, because 92.6% of steps drafted nothing. On a
  copy-heavy prompt 5.24 against a 5.45/5.65 floor — *below* it, because the 15% of steps that did
  draft widened the read set to 67.2 MiB/token (48–58 at baseline) and at 44.2% acceptance bought only
  1.20 tokens per decode. On the same prompt the MTP head accepted 82.4% and gained 15% effective.
  Acceptance is what pays for the widening, and a trained head has it. Drafting cost measures
  `0.0000 s/token` in every n-gram cell, exactly as claimed — it was simply never the constraint.
  A `--ngram-min-match` sweep settles it rather than leaving it open: raising the gate 3 → 5 → 8 lifts
  acceptance 44% → 75% while coverage collapses 15% → 3.4%, and narrowing to `--draft 1` reaches
  82.6% acceptance — the head's own figure on this prompt. Every cell climbs toward baseline **from
  below** and none crosses it; the best configuration found (`--draft 1 --ngram-min-match 5`, 5.56)
  lands on the floor. A drafting step is net-negative or neutral here, so tightening the knob only
  shrinks the exposure and its limit is the flag being off. Even at 82.6% a drafted step bought 1.08
  tokens per decode: a match rare enough to trust carries one or two tokens of evidence, while the
  batch it widens pays every position's independent routing.
  The device A/B agrees and adds one cost the host could not show. Test phone, same model streamed on
  the shipping recipe, cells thermally gated (a 120 s settle, then a battery-temperature gate, so all
  six start between 35.3 and 36.4 °C): prose 4.90 inside a 4.59–5.17 band, copy-heavy **3.14 against
  4.43** — a 29% loss, worse than MTP's 18%. The counter that explains it is new: **major faults per
  token go 126 → 1427** for a source that allocates no draft context at all. Those are the rollback
  snapshots. `n_rs_seq = draft_max` is asked for by *any* speculation, since rejecting a draft means
  rewinding the KV, and on a hybrid attention/SSM model that snapshot is a real allocation scaling
  with the context — so the n-gram source escapes MTP's draft context but not the loop's own memory,
  and on device that memory is the expert cache's. The prose cell, with a 16-token prompt, barely
  notices; the copy cell, with 224 tokens to snapshot, storms. The same run also re-measured MTP with
  the thermal confound removed — 3.64 effective against 4.43, so the earlier device verdict was not an
  artefact of benching without a cooldown gate — and reproduced the flash split at **3.7%** head
  against 96.3% widened verify batch, matching the host's 2.9–3.0%.
  Kept and shipped off: it is the only speculation available on a headless model, the per-step floor
  is a real property, and `--ngram-min-match` is an untested lever on precisely the failure above.
  The matcher (`core/include/bmoe/ngram_draft.h`) is pure policy over token ids with **no llama.cpp
  at all** — not even `llama.h` — so it sits on the clean side of the seam, adds no `common`
  dependency, and is unit-tested with no model (`tests/ngram_test.cpp`: tie-breaks, clipping,
  self-match exclusion, gate boundary). See `docs/ngram.md`.
- **`--mtp` — decode through the model's own MTP head, verifying a whole group per pass (off by
  default).** Qwen3.5/3.6 ship a trained multi-token-prediction block inside the gguf. With the flag
  on, that head drafts `--mtp-draft` continuation tokens and the target verifies all of them in one
  wider decode, confirming the longest prefix whose argmax equals what the target itself would have
  produced. Nothing is approximated and no weight is skipped, so the quality is the full model's —
  but it is **not** byte-identical the way `--overlap` and `--prefetch` are, and it must not be used
  in a byte-identity gate: the verify pass evaluates `1 + N` positions in one batch, and a batched
  matmul is not bit-identical to N single-token ones, so a near-tie can flip. Measured on
  Qwen3.6-35B-A3B-MXFP4 over 128 greedy tokens: exactly one token differs from an unspeculated run,
  draft widths 1 and 3 agree with each other exactly, and a plain-vs-plain control is exact.
  The prize is that a decode's dominant cost, moving the dense weights and the routed expert slices,
  is paid once per group instead of once per token; the counterweight is that the verify positions
  route independently, so a layer's read set widens toward `N × k` wherever adjacent tokens disagree,
  and the draft pass routes through the MTP block's own expert layer on top. Measured on the desktop
  host (DRAM-bandwidth-bound, model streamed at ~1.4× RAM): **+15.1%** at draft 3 with the host's
  best recipe (7.12 → 8.19 tok/s) and **+29%** without the lossy drop knob, with acceptance falling
  from 71% at draft 2 to 52% at draft 4 and flash bytes per token rising 19.7 → 33.7 MiB as the
  widening predicts. Draft 3 is the optimum here; 4 is worse than 2. On a flash-I/O-bound phone that
  balance can invert, so the flag ships off pending the device A/B. The orchestration is llama.cpp's own
  (`common/speculative.h`, public headers only): no fork, no patch, no submodule bump. The MTP block
  is streamed like any other layer — the hook and the expert source are sized `n_layer +
  n_layer_nextn`, the capture warm-up runs on the draft context too (the MTP graph exists nowhere
  else), and prefill is fed through the driver so the draft context's KV reaches the last prompt
  position. The loop also accepts **before** catching the draft context up, so the catch-up runs on
  the accepted prefix instead of the whole verify batch: acceptance depends only on the target's
  logits, which are already in hand, and the rejected tail was being computed only to be deleted a
  few statements later. Identical state, `n_draft − n_accepted` fewer positions through the MTP
  block per group — and since that block carries its own MoE FFN, on a streamed device those are
  expert reads that no longer happen. New telemetry: `mtp:` summary line, `mtp_batch` per-token column (a verify decode's
  whole cost is charged to its group's first row), `mtp_drafted` / `mtp_accepted` / `mtp_decodes` in
  the CSV trailer, and `mtp` / `mtp_draft_max` in the preamble. Needs a gguf carrying the `nextn`
  block — which Qwen3.6's ordinary quantisations do, verified from their headers, so no `-MTP-`
  conversion is required — and greedy decoding; both are rejected at load with a message rather than
  silently ignored. See `docs/mtp.md`.
- **`--mtp-p-min F` — stop drafting when the head is unsure.** The draft loop already knows the
  head's confidence in each token it proposes; this makes it stop below a floor instead of always
  filling the width. On a streamed device a draft not made is a pass through the MTP block — with
  its own MoE FFN — that never happens, *and* one fewer independently routed position in the verify
  batch. Default `0` (never stop), which is what the host numbers were measured at.

### Changed
- **The app's Settings are grouped by purpose, with an Experimental group folded under each.** Each
  category shows the recommended configuration first; the levers measured on one device, measured
  once, or still owed a measurement are one tap away rather than interleaved with the settings that
  are known to work. They stay in the release build on purpose: testing them on other hardware is
  what the demo app is for, and a lever nobody can reach is a lever nobody can refute. The caveat is
  stated once in the group header instead of leaking into some descriptions and not others.
  Every description was rewritten to say what a setting does for the person reading it, with the
  measured figures removed (a number needs the device, the model and the day beside it to mean
  anything, and none of that fits under a switch) and the implementation names with them:
  `O_DIRECT`, top-k, dma-buf, mmap and KV cache are not what someone deciding whether to turn
  something on needs to know. The metrics screen keeps the flag names deliberately, because there
  the reader is matching the UI against a CSV column.
- **The app's session signature is derived from the argv it would open.** It was a hand-written list
  beside `sessionArgv` with nothing keeping the two in step, and omitting a field there is a silent
  bug: the setting appears to change while the engine keeps running the old configuration. Three of
  the four merges in this release collided on exactly that list.
- **The demo app declares `android:appCategory="game"`.** Vendor performance layers read that
  attribute, and on the OxygenOS test device it moves the app onto the boosted path: with the app
  in the foreground the CPU ceiling went from 1.9/1.65 GHz to the hardware maximum of 3.32/3.80 GHz,
  measured before and after. Decode is the most CPU-hungry thing a phone does outside a game, so
  that is the right path to be on. It cannot be a runtime setting — a manifest attribute is fixed
  at install — and the effect belongs to the vendor rather than to Android: neutral on stock
  builds, and Samsung's game service has historically throttled what it classifies this way, so any
  per-device figure is a measurement rather than a rule. **In-app numbers taken before this change
  are not comparable with numbers taken after it.**
- **CI enforces the versions it claims to.** The format job installs `clang-format-18` explicitly
  instead of whatever the runner image ships, which happened to be 18 and would have started
  failing every PR against an unannounced version on the next image bump; the APK job builds with
  NDK r27c, the same release that produces published APKs, so CI stops validating a build nobody
  installs; and it passes `-DGGML_OPENCL=OFF`, the flag whose absence once shipped a stray backend
  into two releases. `actions/checkout` moves to v5 (v4 pins a deprecated Node runtime).
- **Third-party actions are pinned by commit SHA.** `nttld/setup-ndk` and `softprops/action-gh-release`
  ran from mutable major tags inside the APK job, which holds a `contents: write` token: whoever
  controls those tags upstream could have pointed them at unreviewed code with permission to rewrite
  this repo's release assets. Both now resolve to a fixed commit, with the human-readable version in a
  trailing comment. GitHub-owned actions stay on major tags, since pinning them would mean an SHA bump
  on every upstream release for a materially smaller risk. The signing keystore was never exposed to
  this: it lives only in `release-apk.yml`, which runs no third-party action and triggers only on
  events that already require write access.
- **`--help` lists every flag the CLI accepts.** `--io-trace` in particular was a fully documented,
  guarded diagnostic that the usage text never mentioned; `--version`, `-h`, `--prefetch-sync` and
  the two deprecated `--dense-weights` aliases are named now too. A flag that works but is not
  listed reads as an accident rather than a decision.
- **The speculation config generalised to a draft *source*, and the flags with it.** `MtpConfig`
  became `SpecConfig` with `DraftSource { none, mtp, ngram }`, and `--mtp-draft N` became `--draft N`
  because the width belongs to the verify batch, not to whoever filled it; `--mtp` and `--ngram`
  select the source and are rejected together rather than silently resolved by flag order. In the
  session the gate split in two — `spec_on` (wide batch, acceptance, rollback: both sources) versus
  `mtp_on` (draft context, `common/speculative.h`, the catch-up: the head only) — which is what lets
  the n-gram source reuse the whole verify half while allocating nothing. CSV preamble: `mtp=0|1
  mtp_draft_max=` became `spec=off|mtp|ngram spec_draft_max=` plus `ngram_min_match=`. The per-token
  and trailer counters keep their `mtp_*` names on purpose: they always described the loop rather than
  a source, `spec_*` already means the temporal prefetch in that trailer, and renaming would break
  every CSV already holding a measurement. The Android setting became a three-way "Guess ahead"
  picker, migrating the old boolean preference.
- **A speculative step that drafts nothing now takes the plain decode path.** It used to build the
  wide batch anyway — one token, all-logits, a logits row index of 0 — which was harmless but meant
  the abstain case was not free. It now falls through to `llama_batch_get_one` with row `-1`, byte
  for byte the unspeculated path. Required for `--ngram`, whose whole economics rest on it, and it
  also tightens `--mtp-p-min`'s zero-draft steps for free.
- **The MTP draft context's graph width drops from 256 to 32.** Compute buffers are reserved for the
  widest ubatch and the dominant term scales with `ubatch × vocabulary`; on device that reservation
  measured **493 MiB** for a context that evaluates one token per draft step and is handed at most
  `1 + draft_max` positions by the catch-up. On this engine memory is the expert cache's, and the
  device A/B showed exactly what it cost: major faults per token rose from ~69 without speculation
  to 633 at draft 3 as the kernel swapped and dropped file pages to find the room.

### Fixed
- **The cost of speculation is now measured rather than inferred.** Drafting happens between decodes,
  so it never entered `wall_ms` and `tok/s` never included it — a speculated run could report a rate
  the user was not experiencing. New `mtp_draft_ms` per-token column, `mtp_draft_s/tok` in the CSV
  trailer, `mtp_draft_s_tok` and `loop_overhead_s_tok` in `BMOE_DONE`, and a second `mtp:` summary
  line giving the effective rate next to the reported one. The Android app now reads the `mtp_*`
  keys it was already being sent and shows acceptance, tokens per pass and the real rate — before,
  the UI could not tell whether speculation had run at all.
- **The flash cost of drafting is now attributable.** A speculated run reads more bytes per token
  for two unrelated reasons — the head's own MoE FFN routes on every draft pass, and the verify
  batch widens the trunk's read set wherever adjacent positions disagree — and the route trace can
  see neither apart, since its framing brackets the target decode while the head only ever runs in
  the draft context. A third `mtp:` summary line now splits the run's streamed MiB between the two.
  They are attacked in opposite ways (a narrower draft shrinks the first, only better agreement
  shrinks the second), so a single total was not actionable. This is the counter that produced the
  2.9%/97.1% split `--ngram` was designed against, and it is why that design targets the abstain case
  rather than the drafting cost.
- **Coverage is now reported, so a speculative result can be read.** New `drafted_steps` in the CSV
  trailer and in `BMOE_DONE`, and an `ngram:` summary line giving it as a percentage of the verify
  decodes. The head drafts on every step, so for `--mtp` this is a constant; for `--ngram` it is the
  shape of the whole result, since the steps that abstained ran at exactly the unspeculated cost and
  the same delta means something quite different at 7% coverage than at 100%.
- The first device A/B is recorded in `docs/mtp.md`: on the test phone MTP **loses** at every draft
  width (5.59 at draft 2 and 4.38 at draft 3 against 5.82–6.14 baseline) because the shipping
  configuration is compute-bound — `stall_s/tok` is 0.025–0.027 whether speculation is on or off —
  while the read set widens 35–54% and CPU per token rises 28–67%. The flag stays off.
- **`--route-ahead N` — commit decode routing to the N-layers-early prediction (experimental,
  lossy, off by default).** Every prefetch lives under the same ceiling: layer L's routing needs
  layer L−1's output, so any predictor working earlier is approximate and every speculated read
  can miss. This flag inverts the bet — the expert selection of decode layer L is *replaced* by
  the ranking layer L's own gate produced on the hidden state N layers back in the same forward
  pass, so the selection is known N full layers of compute early and a prefetch of it could never
  be wrong (the training-free cousin of Pre-gated MoE, ISCA'24). The router still computes: its
  logits give the substituted experts their true renormalized weights via the graph's own weight
  chain, and each layer's gate input feeds the prediction for layer L+N. Layers 0..N−1, prefill,
  the first decode token and anything unreadable route normally and are counted as passed
  through. The `moe-route-ahead:` report line and the `route_ahead=` CSV preamble key record how
  many routings were committed and how far the committed selection sat from the router's own
  choice — the measured perturbation the run generated under. Mutually exclusive with
  `--predict-log` and both prefetchers; composes with the cache and expert dropping. With the
  LRU cache on, the committed selection is also acted on: layer L+N's ids are handed to the
  speculative read path the moment they are fixed (at layer L's load), uncapped — unlike every
  predictor before them these reads can never be wasted, so the `moe-prefetch: [route-ahead]`
  line reports a useful fraction that sits at ~100% by construction — and the issue list is
  drop-aware: committed experts predicted below the `--drop-cold-experts` threshold are left
  cold on purpose so the commit-time drop discards them unread, exactly as it does the router's
  own tail (measured on device before this filter: uncapped early reads un-dropped everything,
  3x the flash per token and half the tok/s at depth 4). The prediction itself runs
  on the barrier-less path predictive prefetch built — pointers stashed in the ask pass, the row
  copied at the topk callback, the GEMV on the shared worker thread, the sampled fresh-gate
  watchdog validating the read — so no graph barrier is added and the eval thread pays only a
  row copy per layer; a watchdog trip disarms the policy out loud, and a layer whose ranking is
  not ready when its topk fires keeps the router's own choice. On the streamer side, committed
  speculation is exempt from the destructive quiesce built for guessing predictors: a loading
  layer adopts its own committed jobs (finishing them instead of discarding and re-reading), and
  other layers' committed reads survive in the queue — without this, every early read at depth 2
  was destroyed before use. Host A/B under `--overlap` (fixed cache, same prompt): N=2 cuts the
  overlap stall 0.060 → 0.010 s/token (97% of early reads useful) for +20% tok/s end to end,
  with the generation still correct. **Device: components proven, end-to-end owed.** An I/O trace of every physical read
  (decode-only, equal length) shows the committed routing reads what the baseline reads — 133.6
  vs 134.4 MiB/token, the same 4% redundancy, zero speculative-then-demand pairs — so nothing is
  fetched twice, and the overlap stall falls consistently from 0.038-0.059 to 0.006-0.007
  s/token. **Device throughput, measured: +21%.** Interleaved cells (baseline / N=2, two passes,
  same prompt and length, so thermal drift hits both equally) put N=2 at 5.29 tok/s against 4.36
  for the baseline, with the overlap stall down 0.067 → 0.010 s/token and the compute residual
  essentially unchanged (0.135 → 0.146) — the win is the stall, not a trade. The same build
  measures only +4% inside the demo app, and the reason is not the engine: with the app in
  foreground the device caps its six main cores at 1.9 GHz (2188800 → 1900800 Hz, measured),
  which slows the compute the flag is trying to keep busy and shrinks the share of the token
  that was stall. Two real costs were found by instrumenting rather than arguing, and both are fixed:
  the issue path took the I/O lanes' mutex once per expert (~120 acquisitions a token; the same
  run with one lane did identical work at a quarter of the compute time), now 0.9 ms/token; and
  the gate GEMV was bandwidth-bound rather than compute-bound — ranking 256 experts re-reads a
  ~4 MB gate matrix per layer — now served from an int8 mirror with a quantized activation
  (aarch64 only; on x86 the float path is already vectorized and the detour costs more than it
  saves), 19 → 6 ms/token with the committed selection agreeing on 74.5% of slots against 74.7%
  for the exact weights. What is still missing is a clean throughput pair: after a long
  benchmarking session the phone's own baseline swung between 0.79 and 4.54 tok/s in the same
  cell — which is why the figure above comes from interleaved cells rather than absolutes. Every
  eval-thread cost the flag adds now reports itself in the CSV and the summary (`ra_issue_ms`,
  `ra_wd_ms`, `adopt_ms` inside mgmt, `drain_ms` inside compute, plus cache `evictions`/`rereads`),
  because five successive explanations of this feature's device cost were deduced from a residual
  and all five were wrong. One structural cost remains and is documented as the next step: the graph
  computes its own router matmul regardless, so this implementation runs two gate matmuls per
  layer where the design wants one substituted — removing the second one means changing the
  graph, i.e. the fork that already exists for the expert-ready hook. Quality is measured, not
  assumed: the committed generations match the baseline's on a four-prompt objective battery
  (4/4 correct in both, one answer byte-identical), on a 512-token essay, and on a second model
  of a different generation and quantization (+22% there); output is deterministic across
  repeated runs, which expert dropping is not. It is refused alongside self-speculation, and that
  exclusion is measured rather than reasoned: a verify decode is several positions wide, so the
  policy declines to commit on every one of them while still running its prediction and issuing
  early reads that have become ordinary speculation (a combined run committed 0 routings, passed
  249 through, and dropped its speculative usefulness from 100% to 81%). Cost without commitment
  is worse than either feature alone, so `validate()` rejects the pair instead of silently
  charging for it. See `docs/route-ahead.md`.

## [0.18.1] - 2026-07-29

### Fixed
- **A saved metrics CSV now states its whole configuration in the app (#136).** The engine has
  written every resolved knob into the `# bmoe_metrics v2` preamble for several releases, but the
  app displayed hand-picked subsets of it: the header card of an opened file listed eight fields,
  and the compare view rendered a 17-key whitelist that had quietly drifted behind the metrics
  sink. Expert dropping, predictive prefetch and its speculation width, the sampling parameters and
  the engine build that produced the rows were all in the file and none of them reachable — so a
  run could not say whether it dropped experts, let alone at what fraction, and an A/B whose only
  difference was one of those levers showed two configuration cards that looked identical. Both
  views now share one renderer over the whole preamble: the curated keys in order, then every
  remaining key under its own name, so a knob added to the sink shows up without an app change.
  `drop` and `predict` also joined the short run label, which is what a compare legend shows.
- **The main screen states the whole configuration too.** The reminder line under the prompt was a
  hand-picked subset of the same kind: it named the cache, the lanes and the threads but not the
  dense-weight policy, prefetch, predictive prefetch, or expert dropping — which is on by default at
  75%, so the default configuration changed the answers without the screen saying so. The line now
  carries the levers that make a run a different kind of run, and the full flag list is one tap
  below it, read back from the argv the session actually opens with rather than from a second list
  kept by hand.
- **The glossary explains the configuration too, in its own section.** The `?` reference covered the
  per-token columns only, so surfacing thirty-odd settings would have surfaced thirty-odd unexplained
  names. It now has two halves — the columns, and every preamble key described in the words its own
  definition uses — and it is reachable from Compare, where the configuration table matters most.
- **`loop_overhead_ms` is described at last.** The engine has written the column since 0.17.0 and the
  app never explained it: the time between two decodes, outside `wall_ms` and therefore outside the
  reported tok/s.
- **`predict_spec_max` no longer reads as a setting when the prediction was off.** The engine records
  its own default (2) whenever predictive prefetch is disabled — it is the one field of that block
  `session.cpp` does not neutralise — so a file claimed two speculated misses per layer for a run
  that speculated nothing. It now renders as inert. The engine-side fix is tracked separately;
  nothing about how those runs executed changes, since the value is never read with the feature off.
- App version bumped to 0.18.1 (versionCode 33).

## [0.18.0] - 2026-07-28

### Added
- **`--io-two-wave` — publish a layer's read batch in two waves (experimental, off by default).**
  A cold layer's batch used to become visible to the I/O lanes only after every miss took its page
  commits — roughly two dozen syscalls of bookkeeping sitting in front of the first byte of I/O on
  an eight-miss layer, which is exactly the latency-to-first-slice the sidecar refutation
  identified as the binding constraint (#118). With the flag on, the first projection's jobs (the
  ones `mul_mat_id` blocks on first) are committed and published immediately, and the remaining
  projections are committed and appended while the lanes already read. The drain protocol grew the
  one thing it needed — a worker that finished wave one comes back for a batch that grew in the
  same generation — and a new gate (`G4d`) holds the two-wave output byte-identical to serial
  streaming. Measured on device the same day (#120): stall is flat across cells, so the flag stays
  off; the mechanism and its gate remain for a cache-poor regime where cold layers dominate.
- **Release APKs are built by CI, not uploaded by hand.** A `release-apk` workflow runs when a
  release is published: clean checkout of the tag, NDK build of the CLI with the same flags and
  explicit staging list as `scripts/build-android.ps1`, APK build signed with the stable release
  key from repository secrets, a content check that fails on any stray library, and the assets
  attached to the release. Both build types now sign with the stable key when it is available, so
  the debug APK also updates in place instead of demanding an uninstall that wipes downloaded
  models.

### Changed
- **`BMOE_PROGRESS` carries the answer as a delta, not cumulatively.** Every per-token line
  repeated the whole answer and reasoning so far, so a generation of n tokens wrote, JSON-escaped
  and made the app parse O(n²) bytes — megabytes of pipe traffic for a thousand-token reasoning
  answer (#119). The line now carries `delta_reasoning`/`delta_text` (the tail since the previous
  line) and the reader appends; when the chat parser retroactively reclassifies answer text as
  reasoning (a closing think tag arrives) the line carries full snapshots with `"reset":1` and the
  reader replaces. The full final text still travels in `BMOE_DONE`, and the app parser
  accumulates in a builder instead of re-copying strings. Protocol readers: both emitters (one-shot
  `--progress` and `--session`) changed together, and [docs/telemetry.md](docs/telemetry.md)
  documents the new fields.
- **The overlap hook's per-expert bookkeeping got out of the kernel's way.** Three findings from
  the audit's leftovers (#123): the readiness lookup every compute thread ran for every routed
  expert was a hash-map probe — now a binary search over a flat sorted array, static after init;
  the pre-block spin was 2048 `sched_yield` syscalls — up to a millisecond of scheduler churn per
  genuinely slow slice, stealing CPU from the I/O lanes — now 256 single-instruction pauses
  (`isb`/`pause`) before registering as a waiter; and a cache hit on the overlap path no longer
  pays an LRU promotion that the token-major promote loop overwrote unconditionally two steps
  later. LRU order, readiness semantics and the gates are unchanged.
- **The gguf header is parsed once per run, not once per consumer.** The tensor-offset read and
  the model-info read each ran `gguf_init_from_file` — a full KV walk of a multi-GB file's
  header. One lazy parse now serves the top-k override, the route trace, the run info and the
  streamer's offsets.
- **With the drop policy armed, only the weight node that decides is isolated.** The router-weight
  chain is `ffn_moe_weights → (_softmax | _norm) → (_scaled)`, and the engine asked for **every**
  node of it so it could learn which one comes last. But once a layer's terminal node is known,
  that is the only one either consumer reads — the drop policy decides there, and the route trace's
  last-wins gather lands there — so the other two or three asks per layer bought nothing and cost a
  graph split plus a full compute-thread synchronization each, per layer, per token. They are now
  asked for only while a layer is still learning its chain shape (the first graph of a run, and any
  graph after a terminal that stopped appearing is forgotten), so the learning stays self-correcting
  and a graph that moves is detected exactly as before. This ran inside every `--drop-cold-experts`
  measurement to date, including the shipping app default.

### Fixed
- **The Android build script can no longer ship a backend nobody chose.** Staging swept every
  `libggml*.so` it found in the build tree into the app's `jniLibs`, and the build directory's cmake
  cache still carried `GGML_OPENCL=ON` from a GPU experiment — so a `libggml-opencl.so` no shipped
  configuration loads rode along into the v0.16.0 and v0.17.0 APKs (the release assets have been
  rebuilt without it). The script now forces `GGML_OPENCL=OFF`, wipes `jniLibs` before staging, and
  copies an explicit list of libraries; a missing one fails the build instead of a stray one
  shipping.

### Measured
- The whole release, on device against v0.16.0 at matched clock caps (#120): throughput inside the
  session's thermal noise — the shipping recipe is I/O-floor-bound, so removed work cannot move
  tok/s — while `cpu-s/token` fell 14–25% and `majflt/token` roughly halved. The removed work is
  real; it shows up as battery and thermal headroom rather than speed.

## [0.17.0] - 2026-07-28

### Added
- **`loop_overhead_ms` — the time the reported `tok/s` never counted.** `wall_ms` brackets
  `llama_decode` and nothing else, which is what makes `compute_ms` a clean residual; it also means
  everything *between* two decodes — sampling, detokenization, rendering the answer for a UI, the
  sink writes — falls outside `wall_ms`, outside `gen_seconds` and so outside `tok/s` entirely. A
  change that moved only that region was invisible in `s/tok` while being paid on every token. It is
  now a CSV column, plus `loop_overhead_s/tok` in the summary (which also carries the tail after the
  last token that no row can hold). Read next to `s/tok`: the two together are what a caller waits
  through.
- **The metrics CSV records the whole run configuration, and says which engine produced it.** The
  preamble had 18 keys and had gone stale against the last several releases: `--ubatch` (which sets
  the compute-buffer reservation, and so moves the very memory columns underneath it),
  `--predict-log`, `--predict-spec-max`, `--prefetch-sync`, `--drop-no-renorm`, `--drop-in-prefill`,
  `--cache-floor-mb`, `--load-all`, every sampling parameter and the trace granularity were all
  absent — so a file could not tell a probed run from a benchmark run, or a stochastic run from a
  greedy one. All are now recorded (`# bmoe_metrics v2`), along with `engine=<version>`.
  `think` is deliberately still absent: it belongs to a request, not a session.
  The preamble itself is now documented in [docs/telemetry.md](docs/telemetry.md), which described
  every other `#` block but not this one.
- **`bmoe-cli --version`**, and a project version in CMake for it to report. There was no version
  string anywhere in the engine; a committed benchmark CSV could only be dated by the commit that
  copied it in.

### Fixed
- **Router weights are located by the routing's shape, not by a test a top-1 routing defeats.** The
  helper that finds token `j`'s slot `k` inside a weight node told the 3-D `[1, nu, nt]` node from
  the norm variant's pre-reshape 2-D `[nu, nt]` by asking whether `ne[0] == 1`. With `n_expert_used`
  of 1 the 2-D node *is* `[1, nt]`, passes that test, and is read with the 3-D token stride — so
  every token after the first is read from the wrong row, and under `--drop-cold-experts` in prefill
  the policy's writes land on the wrong slot. It now matches the full extents against the routing's
  own width and batch size, which separates the two shapes exactly; where both fit (a single token
  at top-1) they name the same element. No shipped model in the catalog routes top-1, so this was
  latent rather than active.
- **A failed page commit can no longer blacklist an expert from speculation for the rest of the
  run.** `prefetch()` pushed a speculative read job per projection as it went, but recorded the
  entry's pending count only after the last one. If a commit failed part-way through an expert, its
  earlier jobs stayed queued against a count that was never set: a worker would decrement it below
  zero, so the entry could never complete, the quiesce never saw it listed to release its pages, and
  every later prefetch of that expert was skipped by the "already queued" test. An expert's jobs are
  now staged and published as a unit, and a part-way failure hands its pages back. The path is
  reachable only where page commit can fail (it is a no-op on POSIX), and only with prefetching on.
- **`prefetch()` no longer holds the I/O mutex across its page commits.** It runs on the eval thread
  immediately after a real batch was published, so a syscall per projection inside the lock stalled
  the very lanes trying to pull real read indices out of it — undercutting the invariant that
  speculation never delays real work. Pages are committed before the lock is taken; the lock now
  covers only the bookkeeping.
- **A failed bounce reallocation no longer kills the lane for good.** `FileReader::read` freed the
  old buffer before allocating the new one but left the recorded size behind, so after a transient
  allocation failure the next *smaller* read saw enough capacity, skipped the realloc, and read into
  a null pointer — every subsequent read on that lane failing forever. The size is now cleared with
  the pointer, so a failure costs one read instead of the lane.
- **The buffered fallback stops paying O_DIRECT's mechanics.** When the platform refuses O_DIRECT, or
  the open-time verify catches storage that mis-serves it (a FUSE-backed volume), reads still aligned
  their window outward, staged into the bounce and memcpy'd the interior out — an extra copy of every
  byte plus a leading partial-block over-read, in the mode that is already the slow one. Buffered
  reads now go straight into the caller's memory, and report the bytes they actually moved rather
  than a window they never pulled.
- **`--compute-trace` and `--io-trace` are no longer ignored in `--session` mode.** The CLI parsed
  the flags, opened the files and wrote their headers, then dropped both sinks on the floor when it
  entered the session loop — leaving an empty trace and nothing saying why. Both are now passed
  through, so they work in a session exactly as in a one-shot run.
- **A missing buffered tail fd is reported where it happens.** Its open was unchecked, and a read
  reaching the file's sub-alignment EOF tail then fell back to the O_DIRECT fd — which must reject a
  length that short — surfacing fd exhaustion as an unexplained read failure. It is now reported at
  open, and a tail read that cannot be served says which fd is missing.

### Changed
- **The ask pass stops parsing node names with `sscanf`.** The eval callback is offered every node
  of every graph, and each one was run through one to three `sscanf` calls — a format-string parse,
  locale machinery and all — to answer a question that is settled by the first eight characters.
  Every routing node this engine looks for is named `ffn_moe_…`, so one `memcmp` now gates all the
  matching and the thousands of nodes that are not routing nodes leave having done nothing else;
  the layer index is parsed with a digit loop, which is also stricter than the `%d` it replaces
  (`12abc` no longer reads as layer 12). A layer's terminal weight-chain node is remembered as the
  index of its name rather than a copy of it, so learning it costs no allocation and matching it is
  an integer compare instead of a string one — on a path that ran for every weight node of every
  layer of every token with the drop policy armed. No routing decision changes; the byte-identity
  gates cover it.
- **A completed slice read wakes a compute thread only when one is actually waiting.** Every
  completed read took the readiness mutex and ran `notify_all`, waking *every* compute thread
  blocked on *any* expert so each could re-check a predicate that was almost never its own — and
  paying the mutex even in the common case where nobody was blocked at all, because the slice landed
  inside the spin. Waiters now register themselves, and the publisher consults that count first.
  Registration and publication are both sequentially consistent, so the two cannot miss each other:
  either the waiter sees the flag already set and never sleeps, or the publisher sees the
  registration and notifies.
- **The generation loop stops re-parsing the whole answer for readers that do not exist.** Building
  a token's rendered view means parsing everything generated so far — the chat parser cannot resume
  — so it costs O(n) per token, O(n²) over a turn, and off the chat path it was a full copy of the
  generation on top. It ran unconditionally, including for the plain CLI output that writes only
  `piece` and for every benchmark run, which read neither field. `GenerateRequest::render_text` now
  says whether anything will read it: the line protocol sets it (a UI renders a running answer), the
  default CLI path and `run()` without `--progress` do not. It defaults to on, so an embedder that
  has never heard of the flag keeps the previous behaviour.
- **The finished answer is parsed once instead of twice.** The returned text and the history commit
  asked the same question of the same string and each paid its own full non-partial parse.
- `vm_reserve` maps with `MAP_NORESERVE`, making the address-only contract true rather than
  true-by-default: the expert cache reserves each span at full size and commits only resident
  slices, so the untouched remainder should never be charged against a strict overcommit limit.
- `pio::file_size` asks `fstat` instead of seeking to the end and back. Every consumer reads with
  `pread`, so the fd position was mutated to answer a question about the file and nothing used it.

## [0.16.0] - 2026-07-28

### Added
- **`--ubatch N`: the widest graph computed at once, decoupled from the context.** Compute buffers
  are reserved for the worst-case graph, and the engine had always set `n_ubatch = n_ctx` so that
  any fitting prompt prefills in one pass — which quietly ties **resident memory** to the context
  rather than to the work. Measured at n_ctx 2048: **320 MiB of compute buffer, falling to 80 MiB
  at 512**, scaling exactly with the context. On an engine whose whole problem is that the expert
  cache and the dense weights compete for RAM, that is a real budget, and it was invisible.
  Decode is unaffected — a decode graph is one token wide whatever this says; the cost is prefill
  throughput, which processes a long prompt in more, smaller passes. Default 0 keeps the previous
  behaviour exactly.

  Found while chasing what looked like a catastrophic slowdown and turned out to be this
  reservation pushing an already-tight system into reclaim — nearly 6 000 major faults per token,
  none of them the workload's fault.

- **`--predict-log` — measure how predictable the routing is, without acting on it.** For every
  decoded token the engine ranks each layer's experts a layer early, by running the **next** layer's
  router matrix on the **current** layer's gate input — the residual stream barely moves between
  layers, so the stale input ranks nearly as the real one will. It reports what fraction of each
  routing that would have had in flight, scored against the previous-token bet
  [`--prefetch`](docs/prefetch.md) already makes, per layer and in aggregate. Training-free and
  model-unchanged: the router matrix is a dense weight already resident, and the prediction is one
  GEMV.
  Alongside both it prints a **zero-staleness control** — the same row read, GEMV and ranking on the
  layer's own matrix — which must reproduce the routing llama.cpp computes from those same tensors.
  A control below 100% means the probe is wrong, or the architecture does not select by raw-logit
  ranking; either way it caps what the measurement could show, and the CLI says so rather than
  letting the gap be blamed on staleness. The byte-identity gates cover both halves (`G9`).
  Diagnostics only: nothing it computes reaches the loading path, so a probed run reads exactly the
  bytes an unprobed one does — but it costs a barrier and two GEMVs per layer, so it is not a
  benchmark run. Requires `--moe-stream`. See
  [docs/expert-prediction.md](docs/expert-prediction.md), which also states why a *good* score still
  would not imply a faster decode on a flash that is already saturated.
- **`--predict-prefetch` — speculate on that prediction instead of the previous token.** Feeds the
  stale-gate ranking into the same speculative read path as `--prefetch` (same cache buffers,
  accounting and summary line, tagged `[stale-gate]`), replacing a ~43%-accurate predictor with a
  ~89%-accurate one measured on the same run. Issued after the current layer's load rather than at
  prediction time — every load path starts by quiescing speculation, so an early queue would be
  cancelled before a lane picked it up. Drop-aware: with `--drop-cold-experts` armed, predicted
  experts below the drop threshold are not speculated (if they miss they would be dropped unread —
  reading them ahead spends the I/O the policy exists to save). Mutually exclusive with
  `--prefetch`; needs the LRU cache; byte-identical like the temporal prefetch (gate `G10`), with
  the same documented exception under dropping, where a correct guess un-drops an expert and buys
  quality rather than speed. Off by default. `--predict-spec-max N` bounds how much flash the
  prediction may spend per layer (0 = retention-only: predicted residents are LRU-protected via the
  new `IExpertSource::retain`, and nothing is read ahead). Rebuilt once already around its measured
  costs — native-F16 GEMV on aarch64 (~40× over a per-element exported-function conversion),
  barrier-less gate-input capture guarded by a sampled self-validating watchdog, prediction GEMV on
  a dedicated worker at an L+2 horizon (the probe's stale-2 column prices that staleness per
  model). Throughput verdict, from thermally matched pairs (the first day's comparisons were
  invalidated by silent thermal capping): **read-ahead loses** — −21% in the shipping drop+pinned
  configuration at spec-max 2 and −28% on 8 io lanes, each with hit rate up and most speculations
  useful, because the flash has no spare bandwidth to spend; **retention is hit-rate-neutral** at
  a 3000 MiB cache, as the offline replay bound predicted (see docs/expert-prediction.md). The
  example app exposes it as an experimental toggle in the Streaming section (off by default,
  mutually exclusive with the temporal-prefetch setting, spec-max rungs 0/1/2/4 defaulting to 0 =
  retention-only, the only rung the matched pairs did not refute).

### Fixed
- A stray `%` in the `--dense-weights` help text was read by `printf` as a conversion specifier, so
  that line printed garbage and read past the argument list.
- `scripts/build-android.ps1` now judges `cmake` by its exit code instead of by whether it wrote to
  stderr, so it works under Windows PowerShell 5.1 and not only under `pwsh` (the NDK toolchain
  prints progress to stderr, which 5.1 turns into a terminating error).

## [0.15.1] - 2026-07-23

### Added
- **A warning when cache-aware dropping meets a narrow routing.** The threshold is a fraction of the
  uniform share `1/top-k`, so `--drop-cold-experts 0.75` means "skip below 9.4% of the routing" at
  top-k 8 — where every number in 0.15.0 was measured — but "below 18.8%" at top-k 4 and "below
  37.5%" at top-k 2, where a miss discards the whole minority expert. The engine now says so once at
  load when the effective top-k is 4 or fewer, quoting the real share for the model in hand, and the
  app shows the same caveat inline under the setting. **gpt-oss is the case this exists for**: it
  routes 4 of 128, and the app default is 75%, so 0.15.0 shipped that combination with nothing
  saying it was outside the measured range.
  It warns rather than clamping: the engine cannot know whether the trade is acceptable for a given
  model, and silently adjusting a number the caller chose would be worse than a loud caveat.
- `BMOE_READY` gains `n_expert_used`, the effective routing width after any override (0 on a non-MoE
  model), so a UI can interpret the setting at all; `Session::n_expert_used()` exposes the same to
  embedders. Additive — older consumers ignore it.

### Fixed
- The 0.15.0 entry for the app default still called the quality cost unquantified, contradicting the
  GSM8K result recorded in the same section. Corrected in place.

## [0.15.0] - 2026-07-23

### Added
- **`--drop-cold-experts F` — cache-aware expert dropping.** Skips a
  routed expert when it is a cache **miss** *and* the router weighted it below `F × (1/top-k)`. An
  expert already resident costs no flash read, so it always runs however small its weight: quality
  is spent only where it buys I/O. Replayed over the committed route traces at `F = 1.0`, decode
  phase, this avoids **66% of flash reads for 9.5% of the router's weight mass**, where
  `--n-expert-used 5` avoids 23% for a comparable 10.6% — roughly 3x the reads at the same quality
  cost. (At equal *reads* instead, `--n-expert-used 3` avoids 59% but discards 37% of the mass.)
  `--drop-no-renorm` and `--drop-in-prefill` are the A/B switches. Requires the LRU cache:
  `validate()` rejects it with `--cache-mb 0`, where every expert reads as a miss and the policy
  would silently degenerate into an unconditional weight cut.
  Unlike turbo top-k the output is **not reproducible** — what gets dropped depends on what the
  cache held — so it carries no rows in the README benchmark tables, which are a deterministic
  protocol. See [docs/expert-dropping.md](docs/expert-dropping.md).
- `scripts/route-drop-replay.py`: the offline model the numbers above come from, including the
  static-`k` baseline replayed on the same rows so the two policies are comparable at equal I/O.
- Route trace gains a `dropped` column, and the metrics summary `experts_routed` /
  `experts_dropped` — the flag fixes a threshold, not a drop rate, so only these say what a run
  actually traded. New CLI summary line `moe-drop:`.
- Example app: **Speed / quality → Drop cold experts** (off / 50% / 75% / 100% of the uniform
  share), **defaulting to 75%**, disabled in mmap mode and with the cache off. 75% rather than 100%
  takes the larger part of the win for half the discarded routings — the conservative end of a
  measured range (see the GSM8K check below). The CLI keeps defaulting to off — the byte-identity
  gates need a deterministic default.
- Gates **G8a/G8a'/G8b/G8c**: a threshold below any producible weight leaves the output
  byte-identical to the undropped stream (the deferred load and the learned terminal weight node are
  transparent) and is asserted to have examined routings while dropping none; at full strength
  against a constantly-evicting cache generation still completes, so no matmul reaches a
  reserved-but-uncommitted slot; and at `--n-expert-used 1` dropping is a proven no-op, which pins
  both the top-expert guarantee and the threshold being taken against the *effective* top-k.

### Measured
- On device, in-app, Qwen3.6-35B-A3B-Q4_K_M (top-k 8 of 256), cache 3000, one variable changed:
  **2.549 tok/s off → 3.938 at `F = 0.75` (+55%) → 4.702 at `F = 1.0` (+84%)**, with flash reads
  falling 248 → 163 → 48 GiB. Per-token bootstrap intervals separate every pair except off vs 0.50,
  which overlaps — at half the uniform share the policy drops 2.7% of routings and buys nothing,
  which doubles as the negative control that the machinery is free when it does not fire.
  Data: [docs/bench-data/2026-07-22-drop-cold-experts/](docs/bench-data/2026-07-22-drop-cold-experts/findings.md).
- Run order was 1.0, off, 0.5, 0.75, so the two fastest cells are the first and the **last**: thermal
  drift would have made the last the worst. The mechanism orders by threshold even though the run
  order does not, which is what run order cannot fake.
- **The replay was conservative, not optimistic.** It is documented as an upper bound because it
  cannot model the cache changing; at `F = 0.75` it was accurate (37% predicted, 34% measured), at
  `F = 1.0` it understated (66% predicted, **81%** measured). Avoided reads free cache capacity,
  which raises the hit rate, which leaves fewer misses to drop.
- **Quality: no loss detected.** 15 GSM8K questions (verbatim from the test split) through the same
  configuration: **12/15 with dropping off, 13/15 at every threshold including 1.0**, where 28% of
  routings are discarded. Twelve of fifteen answers are identical across all four cells; the
  variation sits on two questions and flips in both directions rather than worsening with the
  threshold, and reply length is flat. 13 against 12 is not an improvement — one question is 6.7
  points here, and 15 questions cannot exclude a regression under ~13 points. It rules out a
  collapse, not a subtle cost. Harness, per-question replies and grading rule:
  [docs/bench-data/2026-07-22-drop-quality/](docs/bench-data/2026-07-22-drop-quality/findings.md).

- **A warning when dropping meets a narrow routing.** The threshold is a fraction of the uniform
  share `1/top-k`, so `0.75` means "below 9.4% of the routing" at top-k 8 but "below 37.5%" at
  top-k 2 — a regime nothing here has measured. The engine now says so once at load when the
  effective top-k is 4 or fewer, and the app shows the same caveat inline under the setting. It
  warns rather than clamping: the engine cannot know whether the trade is acceptable for a given
  model, and silently adjusting a number the caller chose would be worse than a loud caveat.
  gpt-oss is the case to watch — it routes 4 of 128.
- `BMOE_READY` gains `n_expert_used`, the effective routing width after any override (0 on a
  non-MoE model), so a UI can interpret the setting at all. Additive; older consumers ignore it.
  `Session::n_expert_used()` exposes the same value to embedders.

### Changed
- With the policy armed, `load_layer()` moves from the topk node to the terminal node of the layer's
  weight chain — the decision needs the final router weights. Which node that is depends on the
  model's gating, so the hook **learns** it from the graph rather than carrying an architecture
  table; until it is known a layer loads at its topk node undropped, exactly as before. No behaviour
  changes when `--drop-cold-experts` is off.
- README no longer calls turbo top-k "the one lossy knob" — it is now the *measured* one.
- Docs that assumed a deterministic engine are scoped: `prefetch.md` ("cannot change output" holds
  only with the lossy knobs off — under dropping, a correct guess un-drops an expert),
  `moe-streaming.md`, `architecture.md`, `limitations.md` (new entry for non-reproducibility) and
  `runtime.h`'s contract.
- `cache_hit_pct`, `token_demand_MiB` and `layer_demand_MiB` shift meaning under dropping — a
  dropped routing is a miss that is never looked up, so the hit rate rises without the cache serving
  more, and the demand figures measure what was *staged* rather than routed. Documented in
  `telemetry.md`, `pressure.md` (which tells you to size the cache first, dropping off) and
  `metrics.h`; `benchmark-method.md` gains the axis plus a warning that its reverse-the-run-order
  check cannot distinguish a moved drop rate from a contaminated cell.
- `scripts/route-analyze.py` reports when a trace was recorded with dropping on, so its
  working-set figures are not misread as flash traffic.
- README: the two quality-trading knobs (turbo top-k and cache-aware dropping) are now one
  Features bullet and one section, **Trading quality for speed**, instead of two long bullets and
  a top-k-only section — same numbers and caveats, said once.

### Fixed
- `validate()` now rejects a NaN `--drop-cold-experts` threshold instead of accepting it and
  silently arming nothing: the range check is written as a negated inclusive range, since NaN
  compares false against every bound and slipped past both the `[0, 1]` check and the
  cache-required check. Found by a release audit; covered in `tests/config_test.cpp`.

## [0.14.0] - 2026-07-21

### Added
- **`--dense-weights ahwb` — the dense weights in memory Android is not allowed to reclaim, measured
  at +17.9% decode.** The buffer comes from a locked `AHardwareBuffer` BLOB (a dma-buf, pinned for
  its lifetime because a device may DMA from it) instead of the heap; everything else is `anon`'s
  path unchanged, so the A/B between them moves exactly one variable. Exposed as
  `pio::pinned_alloc` and as a **Dense weights → Pinned** setting in the example app.
  Android-only: on any other platform the mode refuses to start rather than silently falling back,
  which would let a comparison become a mode against itself.
- `dense_resident_frac` works under the new mode (mincore does report on a dma-buf mapping), where
  it doubles as the falsification test — and it reports exactly **1.000, minimum included**, in
  every pinned run. Reclaim-exemption is now measured, not inferred.

### Measured
- In-app, Qwen3.6-35B-A3B-Q4_K_M, k=8, cache 3000, 1354-token generation, same session and binary:
  **2.588 → 3.053 tok/s (+17.9%), bootstrap intervals disjoint**. Data in
  [docs/bench-data/2026-07-21-pinned-dense-ab/](docs/bench-data/2026-07-21-pinned-dense-ab/findings.md).
- **The mechanism is not the predicted one.** Major faults are *equal* between the modes (265 vs
  257): `anon` already keeps the dense weights off the flash. What it does not prevent is the kernel
  taking ~15% of them into **zram**, where a later touch costs a minor fault plus a decompression —
  a cost that shows up in no I/O counter and no fault counter, and therefore lands in `compute_ms`.
  The whole delta appears there (298 → 241 ms) while `io_ms`, `stall_ms` and cache hit rate are
  unchanged to within 1%, and swap falls 562 → 294 MiB. **`anon` protects from flash; `ahwb` also
  protects from zram.**
- The feared trade did not occur: the expert cache is untouched (hit rate identical to the decimal),
  because the dense set (~1.6 GiB) is small next to a 3000 MiB cache budget.

### Notes
- **Default stays `anon`.** In the decisive pair `ahwb` ran first and an order effect cannot be
  excluded — the reversed pair is owed — and this is one device, one model, one config.
- Short turns cannot see this: three 67–74 token pairs were all inconclusive (per-token CV 33–71%,
  every interval overlapping). Reclaim is a standing condition that accumulates, so the effect is
  only resolvable over a conversation-length generation.
- A cross-day comparison of the same pair read +63.6% and is **not** usable: `anon` alone moved
  +38.8% between the two days. It is committed so the correction is checkable.
- Transferable: `compute_ms` is a residual that has been absorbing zram decompression all along, so
  earlier "compute-bound" conclusions deserve re-examination.

## [0.13.5] - 2026-07-21

Diagnostics only — no engine, CLI or app behaviour changes, so the Android version is unchanged.

### Added
- **`bmoe-membench`**: measures read bandwidth of the allocations the dense weights can live in,
  comparing an anonymous mapping against a locked `AHardwareBuffer` BLOB. It exists to gate an idea
  rather than to tune one: dma-buf pages are the only allocation an unprivileged Android app can
  make that reclaim cannot touch, but gralloc decides per allocation whether a buffer is
  CPU-cacheable, and an uncached mapping would read at or below the flash bandwidth it is meant to
  save. `--probe-max` reports the largest usable buffer; `--repeat` interleaves the comparison.
- **Measured: reclaim-exempt memory is full-speed, and capped at 2047 MiB.** A locked BLOB reads
  within 0.5% of anonymous memory on both CPU clusters and at 4 threads, and the `CPU_READ_OFTEN`
  hint makes no difference. Allocation reaches the 4 GiB format cap, but `AHardwareBuffer_lock`
  fails with `EINVAL` at exactly 2^31 bytes, so larger working sets must be split across buffers.
  The bandwidth gate passes; **whether pinning the dense weights helps remains unmeasured**, and
  reclaim-exempt memory does not create memory. Data in
  [docs/bench-data/2026-07-21-pinned-memory/](docs/bench-data/2026-07-21-pinned-memory/findings.md);
  the lever table in `docs/android-memory.md` now carries the dma-buf row it was missing.

### Fixed
- `bmoe-membench --probe-max` initially probed allocation only and reported ~2× the usable size,
  because the lock that turns a BLOB into a CPU pointer fails long before allocation does. It now
  locks every candidate. Same class of defect as 0.13.3's: a diagnostic returning a confident
  wrong number rather than an error.

## [0.13.4] - 2026-07-20

Diagnostics and a recorded negative result — no engine, CLI or app behaviour changes.

### Added
- **`bmoe-iobench --scatter N`**: split every logical read into N preads at independent offsets,
  so two layouts can be compared at equal traffic volume. It showed sub-MiB scattered reads DO
  lose bandwidth at low lane counts (refining 0.13.3's "flat above 256 KiB", which held only at
  saturating lanes).
- **Recorded negative result: the contiguous per-expert sidecar** (one read per routed expert
  instead of one per projection). Implemented, byte-identity-proven, and measured across three
  interleaved on-device A/Bs: **+16%** serial with the cache off, **−20%** on LFM2.5 and
  **−23%** on Qwen3-30B k=8 in the shipping overlap+cache configurations — the overlap kernel
  consumes projection-major, and whole-entry reads triple the latency to an expert's first
  slice. Closed unmerged (PR #90, tag `expert-sidecar-refuted`); data and analysis in
  [docs/bench-data/2026-07-20-sidecar/](docs/bench-data/2026-07-20-sidecar/findings.md).

## [0.13.3] - 2026-07-20

Diagnostics only — no engine, CLI or app behaviour changes, so the Android version is unchanged.
Both tools ship measurements that are quoted as evidence in `docs/roadmap.md`, and both had a way
to produce a confident wrong number rather than an error.

### Fixed
- **`route-replay.py` no longer reports a fabricated ~100 % hit rate when the trace preamble is
  incomplete.** `cost()` defaulted a layer with no recorded `expert_bytes` to **zero bytes**: such a
  layer was admitted for free, never counted against the budget and was never evicted. A trace
  missing its per-layer preamble therefore did not fail — it printed a full, plausible table in
  which *every* policy scored the same near-perfect number. Measured on a gate-model trace with the
  preamble stripped: the old code prints `96.9 %` across all six policies; it now exits with the
  reason and names the layer. The recorded traces behind the published curves all carry complete
  preambles, so no result in `docs/` changes.
- **An unknown `--policies` name is rejected instead of silently running LRU.** A typo (`lur`) fell
  through every branch of `victim()` to the LRU default and was tabulated under its own column
  header, so the output claimed to compare a policy that never ran.
- **`bmoe-iobench` asks the OS for its alignment instead of assuming 4096.** Page size is the very
  variable this tool exists to characterise; on a device with a 16 KiB page the sweep was measuring
  the wrong alignment. It now uses `pio::vm_page()`, the same source the engine uses.
- **`bmoe-iobench --slice-kb` is documented in the unit it actually takes.** The usage text said
  "bytes per read, default 4096" for a value multiplied by 1024 — every figure the tool printed was
  open to being read off by a factor of 1024. It is KiB, and the default is 4 MiB.

## [0.13.2] - 2026-07-20

### Fixed
- **An explicitly passed flag now really does beat the environment variable.** `bmoe-cli` documents
  that a flag always wins over the matching `BMOE_*` override, but it decided "was this flag passed?"
  by asking whether the field still held its default. So `--cache-mb 0` (cache deliberately off),
  `--io-threads 4`, `--prefetch 0` and `--n-expert-used 0` were indistinguishable from an untouched
  config and got overridden anyway — the app passes two of those explicitly. The CLI now records
  which flags were typed and consults that, so passing a flag its default value is still a choice
  the engine honours. Values arriving from the environment are validated exactly as before.

### Removed
- **The app's unused gguf architecture probe.** `GgufHeader.arch()` was written "to pick the right
  chat turn format" and never called: `--chatml` already renders the model's *own* template, so the
  format is chosen by the gguf, not by a name the app reads. Wiring it up would have reintroduced
  the model-name list the engine's own design note rules out; it and its two private helpers are
  gone. MoE detection (`isMoe`), the one entry point in use, is untouched.

## [0.13.1] - 2026-07-19

### Fixed
- **A non-reasoning model is no longer told it "always reasons."** `think_ctl` reported `none` for
  any model whose template ignores `enable_thinking` while its handler declares reasoning tags — but
  handlers publish those tags for a whole *family*, so the non-reasoning members (LFM2-8B-A1B,
  LFM2.5-Instruct) advertise a `<think>` they never emit. The app disabled their Thinking switch and
  explained it with a sentence that was simply false. `none` now requires positive evidence that the
  model reasons: the tag is declared **and** the template actually uses it — the same test llama.cpp
  applies before wiring up reasoning extraction. Models with nothing to suppress report `template`,
  which is what they did before any of this existed. Same for a template with no reasoning at all,
  which used to fall into `none` through a second path.

## [0.13.0] - 2026-07-19

### Fixed
- **Thinking off no longer silently does nothing** (#82). Turning Thinking off set the template
  variable `enable_thinking` and stopped there — but that variable is only a *request* to the
  model's chat template, and many templates never read it. LFM2.5's is one: the rendered prompt came
  out byte-identical either way, the model reasoned on, and nothing reported that the setting had
  been dropped. The engine now renders the template at load and reports what it found as `think_ctl`
  on `BMOE_READY` (see `docs/telemetry.md`). Where the flag is inert but reasoning is a *structural*
  section of the format, the turn now starts past that section, built by llama.cpp's own
  continuation hook so every family's markers come from upstream rather than from this engine.
  Where the model owns its reasoning span and simply cannot be asked to skip it — LFM2.5 — that is
  reported instead of papered over, and the app shows the Thinking switch disabled with the reason.
  Measured, not assumed: handing LFM2.5 a pre-closed empty reasoning span makes it reason *untagged
  into the answer*, worse than leaving the setting alone, so the engine does not do it.

### Changed
- **The harmony/gpt-oss marker strings are gone from the decode path.** Priming gpt-oss to answer
  without reasoning used to be a literal `<|start|>assistant` suffix test and a literal
  `<|channel|>final<|message|>` appended in `session.cpp`. It is now the same generic mechanism as
  every other family, so the engine names no model's markers and a submodule bump that changes them
  needs no engine change.
- **README front page reworked around the result.** A copyable result banner under the title, an
  autoplay hero GIF of gpt-oss-120b generating on-device (real time, cut from the existing demo
  footage), and a "Try it on your phone" quickstart that starts from the release APK and the
  in-app catalog instead of a source build. No numbers changed.

## [0.12.0] - 2026-07-19

### Added
- **Liquid AI LFM2 / LFM2.5 MoE support** (arch `lfm2moe`, e.g. LFM2.5-8B-A1B, LFM2-24B-A2B). A
  hybrid short-convolution/attention stack whose routed experts use the standard split expert
  layout, so it streams through the existing path unchanged — one registry row, no engine change.
  Two structural notes recorded in `docs/limitations.md`: the leading dense blocks name no expert
  tensors and stay resident, and the router's per-expert bias (`ffn_exp_probs_b`) applies before the
  top-k, so the node the engine reads is unaffected. Not added to the in-app download catalog: at
  ~8B total the model fits in phone RAM, which is not the case the engine exists for. Validated
  on-device against LFM2.5-8B-A1B (Q5_K_M): experts stream with O_DIRECT over the discovered bank of
  32, no engine change needed. Not a benchmarked configuration — the published tables are unchanged.

## [0.11.1] - 2026-07-19

### Changed
- **Internal cleanup, no behaviour change.** The per-token metrics block moved out of the middle of
  `Session::generate()` into a `GenTally` that owns the streaming cursors and run totals (the
  byte-identity gates pass unchanged). In the Android example, download tracking moved out of the
  composable: `ModelDownloader.events()` streams progress and outcomes over WorkManager's own flow —
  finalizing a landed `.part` before reporting it — instead of the UI polling on a timer and
  re-seeding by hand, and the telemetry panel's compute/flash-wait/CPU-occupancy arithmetic is now a
  pure `breakdown()` next to the contract it implements.

### Documentation
- Benchmark tables standardized across the README and `docs/benchmarks.md` (expert count in-table,
  `k` = `n_expert_used` defined in the key and linked to the Turbo top-k section).
- `docs/adaptive-cache.md` renamed to `docs/cache-sizing.md`, and the stale "tracks free memory"
  description of `--cache-mb auto` corrected: it is a one-shot sizing at load, not a running
  governor. The dense anon set is stated to sit outside the cache budget.
- This changelog is versioned again: every release from 0.1.1 to 0.11.0 now has its own dated
  section instead of accumulating under `[Unreleased]`.
- Stale references corrected in the Android example: the catalog's `DOWNLOADING` status and the
  add-model section still named the system DownloadManager, retired when in-app downloads moved to
  WorkManager, and `MANUAL_ONLY` pointed at an `Entry.notes` field that is named `install`.
- `RunInfo::dense_weights` no longer advertises a `"warm"` default the engine stopped defaulting to;
  it now reads `"anon"`, matching `RunConfig`. The member is always overwritten in `Session::open()`,
  so no emitted telemetry changes.

## [0.11.0] - 2026-07-19

### Added
- **Qwen3.6-35B-A3B support** (arch `qwen35moe`). A hybrid attention/SSM MoE (256 experts, top-8,
  41 blocks) whose routed experts stream through the existing `qwen3moe` path unchanged — no engine
  change, one registry row. Added to the in-app one-tap download catalog. At ~2× device RAM it needs
  streaming: mmap baseline 0.1 tok/s (fault storm) vs **5.0 tok/s** streamed at the model's own
  width (cache 3000 MiB, byte-identical output), or **5.8 tok/s** with turbo top-k (`k=6`, lossy).
  Measured on the 12 GB test phone (indicative 96-token run, not yet the full 256-token protocol); see
  the README benchmarks section.

## [0.10.0] - 2026-07-19

### Added
- **Layer-granularity compute trace** (`--compute-trace-layers PATH`). The per-node trace
  (`--compute-trace`) pays ~3000 barriers per token, which serializes the graph against the expert
  stream — on a model that streams heavily it mostly measures its own serialization (Qwen3-30B:
  9.4 s/token traced vs 0.39 untraced), so its absolutes cannot be compared across models. Layer
  granularity isolates only the first node of each layer (~`n_layer` barriers per token), so
  operator coalescing and the async expert prefetch survive and the traced numbers stay close to
  an untraced run — cheap enough to compare models head-to-head, per layer, with major faults
  attributed per segment. `scripts/decode-analyze.py compute` detects the granularity and prints
  the per-segment table; see docs/telemetry.md.

### Changed
- **Default generation and cache parameters reviewed** (#71). `n_predict` now defaults to **128**
  on every surface (core `RunConfig`, the CLI session fallback, and the Android app — previously
  32 / 32 / 48): the old budgets truncated most answers mid-sentence, which reads as broken rather
  than slow. The app's expert cache defaults to a **fixed 2000 MiB** instead of Auto (ceil 3000):
  a fixed budget is reproducible across runs, while Auto sizes to whatever RAM happens to be free
  at load. Auto stays selectable in Settings; existing installs keep their saved preferences.

## [0.9.2] - 2026-07-19

### Fixed
- **A reasoning model's thinking is shown instead of hidden.** Wiring the chat reasoning parser
  correctly (the prior fix) started stripping the reasoning span from the answer *unconditionally* —
  even with thinking enabled — so a Thinking-on run sat on a blank answer while the model reasoned and
  only the final answer ever appeared, reading as a hang on a slow streamed decode. The reasoning was
  parsed and then discarded. It is now surfaced alongside the answer, kept apart from it end to end:
  `TokenMetrics`/`RunResult` carry a `reasoning` field, the line protocol adds `reasoning` to
  `BMOE_PROGRESS`/`BMOE_DONE`, and the Android app renders it as a dimmed, collapsible "Thinking"
  block above the reply — open while it streams, collapsed once the turn is committed. The answer
  itself is unchanged (reasoning still stripped from it), so the byte-identity gates are untouched.
  The Thinking setting description is now model-agnostic. Fixes #70.

## [0.9.1] - 2026-07-18

### Changed
- **Android: release APKs are signed with a stable key.** Sideload builds were debug-signed, and a
  debug key is generated per machine, so every published APK had a different signature — Android then
  refuses to update in place (`INSTALL_FAILED_UPDATE_INCOMPATIBLE`) and forces an uninstall, which
  wipes the models in `filesDir`. Release builds now use a stable keystore (kept out of the repo via
  `keystore.properties`, gitignored), so an update installs over the previous release. The one-time
  move from the old debug-signed install to the stable key still needs a single uninstall; updates
  after that install cleanly. The distributed artifact is now `app-dev-release.apk`.

## [0.9.0] - 2026-07-18

### Added
- **Android: in-app model downloads now land on O_DIRECT-capable internal storage.** The catalog and
  paste-URL downloads used the system `DownloadManager`, which can only write to the app's external
  files dir — an emulated/FUSE volume where `O_DIRECT` silently returns wrong data, so the engine
  fell back to buffered I/O for every downloaded model (measured on device: `o_direct=0`, the exact
  loss the streaming design exists to avoid). `DownloadManager` cannot target internal storage by
  design, so it is replaced by `DownloadWorker`: a foreground WorkManager `CoroutineWorker` that
  streams the gguf over HTTP straight into `filesDir/models` (real f2fs, where `O_DIRECT` works — the
  same dir the file picker imports to). It resumes an interrupted `.part` with a `Range` request
  (following Hugging Face's resolve → CDN redirect manually so the header survives) and renames on
  completion, and it needs free space equal to the model size — no temporary second copy. This is the
  mechanism Google's own AI Edge Gallery uses. Fixes #67.

## [0.8.3] - 2026-07-18

### Fixed
- Android: the soft keyboard is dismissed on send, and the answer is kept clear of the IME instead of
  being hidden behind it.

## [0.8.2] - 2026-07-18

### Added
- **Opt-in sampling** (`--temp`, `--top-p`, `--top-k`, `--seed`) (#51). Decoding stayed greedy
  (argmax) by default so the byte-identity gates keep a deterministic reference; sampling engages
  only when a temperature above zero is asked for.
- Android: on-device models can be deleted from the catalog, so a multi-GB file no longer needs a
  file manager to remove (#52).

### Changed
- The CLI defaults `--dense-weights` to `anon`, matching the Android app (#55).

### Fixed
- Reasoning spans are stripped from chat answers, so a thinking model's scratch text no longer leaks
  into the reply (#49). (Superseded in 0.9.2, which surfaces the span instead of discarding it.)
- Android: the metrics glossary was corrected along with three telemetry miscounts (#50).
- Android: every metric row stays reachable in the CSV view (#53).

### Documentation
- `docs/telemetry.md` notes that the `compute_ms` clamp breaks the wall-additive identity (#47).

## [0.8.1] - 2026-07-17

### Changed
- Android: dense (non-expert) weights default to the `anon` policy — read once through O_DIRECT into
  anonymous memory rather than left to the page cache, which is what survives a >RAM fault storm.

## [0.8.0] - 2026-07-17

### Added
- **Android: a built-in model catalog with one-tap downloads.** Getting a multi-GB gguf onto the
  phone previously meant adb or a file manager; the app now lists the supported models with their
  sizes and downloads a chosen one directly, no broad storage permission required.
- **`--dense-weights` — a dense (non-expert) weight residency policy.** The streamer only ever
  governed routed experts; the dense remainder was left to mmap and the page cache, which is exactly
  what collapses past RAM. The flag makes that residency an explicit choice (`mmap`, `warm`, `anon`).
- **On-device memory telemetry and pressure sensing**: available-memory, resident-set and dense
  residency signals, so a >RAM run can be told apart from a throttled or reclaimed one.

### Changed
- **The adaptive cache governor was retired.** Runtime cache-budget adaptation under memory pressure
  (added in 0.3.0) was removed in favour of a fixed LRU budget (`--cache-mb N`) plus a one-shot
  `--cache-mb auto` sizing at load: the governor's feedback loop fought the kernel's own reclaim
  instead of complementing it, and it cost more modularity than it bought. `docs/pressure.md` keeps
  the measurements as a history note.
- The dev shared model directory was renamed `shardllm` → `bmoe`.
- `FileReader` and `DenseWeights` were split into their own modules, giving each consumer its own
  O_DIRECT handle instead of sharing one.

### Fixed
- Android: `INTERNET` is declared, without which no download ever ran.
- Android: when a model exists in two places, the O_DIRECT-capable copy is preferred.
- Android: a refused download is reported in the row that caused it, in GB; catalog rows no longer
  wrap, and the card can be closed.

## [0.7.0] - 2026-07-15

### Added
- **Decode traces** (`--compute-trace PATH`, `--io-trace PATH`): returning `true` for every node from
  the eval callback forces ggml to isolate and synchronise each one, so the wall delta between
  callbacks is that node's real compute and the major-fault delta attributes a >RAM stall to the node
  that paid for it. This is what turns `compute_ms` from a residual into a measurement. `--io-trace`
  emits one row per `read_slice` (latency, aligned window, layer/expert/projection/lane). Both are
  diagnostics that perturb the run they measure, so only shares are meaningful — read them with
  `scripts/decode-analyze.py`. Done from outside llama.cpp through the public `cb_eval`, no patch.
- **Per-step per-layer MoE route trace** (`--route-trace PATH`), with `scripts/route-analyze.py` and
  `scripts/route-viewer.py` to read a capture without a spreadsheet.
- **Android: 500 and 1000 MiB expert-cache rungs.** Settings previously offered 0 or >= 2000, because
  the engine rejects a fixed budget under its 1500 MiB floor. That floor says a cache smaller than one
  token's routed working set can only thrash — sound, but measured on models whose cache pays for
  itself. On gpt-oss-120b at top-2 (~886 MB routed per token, an 8–13% hit from a 2000–3000 MiB
  budget covering ~5% of a 56.8 GB expert bank) the question is live, so the small rungs route through
  the floor's own escape hatch (`--force-cache`) and the help text says what they are for.
- **Per-token compute decomposition** (`majflt`, `cpu_ms`): the `compute_ms` residual silently
  absorbed page-fault stalls and scheduler idle, so a large "compute" figure could mean genuine
  matmul, a dense-weight fault storm on a >RAM model, or a throttled CPU — indistinguishable. Two
  directly-measured counters now decompose it, sampled around `llama_decode` with no submodule
  patch: `majflt` (major page faults this token — a mmap-resident dense weight re-faulted from flash
  *inside* the decode) and `cpu_ms` (CPU time summed across threads; divided by wall×threads it gives
  occupancy — near 100 % is compute-bound, well below flags a throttled or preempted core). Surfaced
  per token in `BMOE_PROGRESS`, as run averages in `BMOE_DONE`, as `majflt`/`cpu_ms` CSV columns and
  `majflt/tok`/`cpu_s/tok` summary keys, and as a `compute:` line in the one-shot summary. Both read
  `0` where the platform cannot measure them (the Windows host build). `docs/telemetry.md` also now
  documents why `stall_ms` has a structural floor above zero (the router-to-fetch dependency). See
  `docs/telemetry.md`.
- **Wall-additive Android telemetry panel**: the decode meters now show the three terms that *sum to*
  the token's wall time — `compute`, `flash wait` (the read time overlap could not hide) and `cache
  mgmt` — under a `<ms>/token → <tok/s>` headline, so the rate is read directly instead of being
  reconciled from a compute residual against a parallel, overlapped flash-I/O figure. A diagnostic
  line reports CPU occupancy, major faults/token and cache hit; raw byte throughput moves to a
  secondary line. The summary token count now reflects tokens actually generated, not the `n_predict`
  target. Backed by new `mgmt_ms`/`majflt`/`cpu_ms` fields on the session telemetry lines.
- Android: answers render as Markdown, and the scroll no longer fights the user (#24).

### Changed
- **Prompt-tail retention across prefill**: the whole prompt is one prefill ubatch, so `load_layer`
  sees every prompt token's routed experts at once, token-major. The in-batch dedup guard skipped
  the LRU promotion for an expert already staged in that batch, anchoring it at the position of the
  *first* token that used it. Promote on every touch instead, so the LRU order at the end of prefill
  reflects the *last* prompt tokens — the experts most likely to be routed again for the first
  generated tokens — keeping them resident rather than first in line for eviction. Bookkeeping only:
  reads are still scheduled once per expert, and in decode the top-k ids within a token are distinct,
  so the path is a no-op there. Byte-identity gates unaffected. **Not yet measured on device**: the
  whole first-10-token warm-up excess is ~1.0 s (Qwen) / ~0.7 s (Gemma) over steady state, so any
  gain is bounded by that and is expected to matter for short chat turns rather than long runs.

### Fixed
- **Android: a superseded session no longer starves the one replacing it.** Changing the model or
  settings started a new engine while the old process still held its model and expert cache, so the
  replacement sized its cache against a `MemAvailable` still deflated by the dying one — the app was
  triggering "two engines at once" on itself at every settings change, silently starving the very
  cache being retuned, and the combined footprint could be OOM-killed. The new session now reaps the
  old process off the main thread before probing memory. The delayed force-kill also became a
  cancellable field: a shutdown followed quickly by a new prompt could previously let a stale kill
  land on the fresh process (`exited 137`).
- Android: the I/O mode is cleared when the session is replaced, instead of reporting the previous
  session's mode.

### Documentation
- **`docs/android-memory.md`**: what reclaims a >RAM engine's memory on a phone, which levers exist
  (almost none), and why the cache hit rate is the signal the kernel judges you by — the LRU promotes
  a page only on a *second* reference, and a cache hit is that reference. Records the watermarks, the
  vendor's swappiness-160 override, the 65536-byte `RLIMIT_MEMLOCK` ceiling that makes `mlock`
  unusable here, and the anon/file asymmetry that is the unnoticed cost of the O_DIRECT design.
- `docs/benchmarks.md` split into the Android matrix and `docs/benchmarks-gpt-oss.md`.
- An index for `docs/`, linked from the README.

## [0.6.0] - 2026-07-14

### Added
- **Dense weights are warmed into the page cache at load**, which removes the >RAM fault storm that
  otherwise pays for every dense weight again inside each decode. Exposed as an Android settings
  toggle.

### Documentation
- Per-token warm-up analysis for Qwen, Gemma and gpt-oss: where the first tokens' excess time goes,
  and what a warm-up fix can and cannot claim (`docs/warmup-analysis.md`).

## [0.5.0] - 2026-07-14

### Added
- **Direct answers on gpt-oss (`--no-think`)**: the harmony chat template always opens an
  `analysis` (chain-of-thought) channel, so `--no-think` previously had no visible effect on
  gpt-oss — the model still reasoned before answering. It now primes the `final` channel directly
  when thinking is disabled, so gpt-oss answers immediately with no analysis tokens. Keyed on
  harmony's unique `"<|start|>assistant"` generation-prompt suffix, so Qwen/Gemma `--no-think` is
  unchanged; done through the public chat-template API, no llama.cpp patch. Trade-off: forcing the
  final channel removes the model's scratch space, so reasoning-dependent answers degrade — a
  latency/throughput mode, not a free win (see the gpt-oss quality note in `docs/benchmarks.md`).
- **gpt-oss-120b on-device benchmark**: streaming a 58.46 GB MoE (128 experts, top-4) on the 11.3 GB
  test phone — **5.2× device RAM** — at up to 7.7× a plain-mmap load (top-k 2). A top-k × lanes ×
  prefetch sweep plus an mmap baseline, with the k=4-interruption and 24-token-probe caveats and a
  quality note, in `docs/benchmarks.md`; raw data under `docs/bench-data/2026-07-14/`, drivers
  `scripts/gptoss-matrix.sh` and `scripts/gptoss-mmap.sh`.
- **Richer Android telemetry**: the live panel now also shows prefill rate (tok/s), time-to-first-token
  (model load + prompt prefill), the flash streamed this turn (MB) and the expert-cache footprint
  (resident/budget MiB), plus a live **device temperature** as a proxy for thermal headroom under a
  long generation. The engine already computed the first four; a `read_mib` field was added to the
  `BMOE_DONE` session line to carry the streamed total (see `docs/telemetry.md`). Temperature is read
  on the Android side and does not travel through the engine.
- **gpt-oss recipe** (OpenAI MoE, e.g. gpt-oss-20b/120b: 128 experts, top-4): a purely routed
  MoE registered as a single row with the standard `ffn_{gate,up,down}_exps` split suffixes.
  Unlike gemma4 it keeps no shared/dense expert resident, so the streamed fraction is as high as
  qwen3moe's. Weights ship in MXFP4; the streamer is quant-agnostic (the per-expert stride is read
  from the tensor's `nb[2]`, whatever the block layout), so the native MXFP4 layout needs no special
  handling and the existing split-layout gate already covers this streaming path. The Android
  example's active-experts (top-k) dropdown gains 3 and 2, so gpt-oss can be run below its native
  top-4 to trade quality for a smaller streamed working set.

### Changed
- Android: the temperature reading moved from the battery sensor to a CPU thermal zone, which tracks
  the sustained load a long generation actually creates.

### Removed
- **Speculative gating was removed** to restore the modular seam. Predicting the next layer's experts
  from its router (added in 0.3.0) required reaching further into the graph than the public
  eval-callback comfortably allows; the temporal prefetch keeps the useful part of the idea without
  that cost.

## [0.4.0] - 2026-07-13

### Added
- **A recipe for a hybrid attention/SSM MoE family** (arch `qwen35moe`), registered as one registry
  row — the routed experts stream through the existing `qwen3moe` path unchanged.

### Changed
- Android: the expert cache defaults to Auto with a 3000 MiB ceiling, a 2000 MiB ceiling option is
  added, and the load-all debug toggle is dropped.

### Removed
- Dropped the `llada-moe` recipe. LLaDA is a diffusion model, and expert streaming only pays
  off for single-token (n=1) decode; the diffusion canvas processes many tokens at once, so it
  does not benefit. It was out of scope for the mobile autoregressive target and is removed to
  keep the supported set to what the project actually optimises for. The registry can take the
  row back in one line if a validated use case appears.

## [0.3.0] - 2026-07-13

### Added
- **Session mode**: the engine can now load a model once and serve many prompts against it, with
  the expert LRU cache staying warm between prompts, instead of re-paying the model load and the
  cold-cache ramp on every generation. `run()` splits into a `Session` (`open` / `generate` /
  `close`); `generate()` can be called repeatedly and cancelled mid-flight via the abort callback.
  `bmoe-cli --session` drives it over a stdin/stdout JSON line protocol, and the Android example
  runs one persistent session per model (reusing the warm process across prompts, freeing it on an
  idle timeout). Independent prompts by default (KV cleared, cache warm); multi-turn chat is a
  `clear_kv=false` follow-up. Byte-identity gates S1/S2 prove a warm generate matches the cold
  one-shot reference. See `docs/session.md`.
- **Temporal prefetch** (`--prefetch K`, env `BMOE_PREFETCH`): while a token computes layer *l*,
  the experts the previous token routed at layers *l+1…l+K* are read speculatively on the idle I/O
  lanes, so a correct guess turns the next layer's read into a cache hit. Requires the LRU cache.
  The speculative path never delays real work (workers drain it only as spare capacity and yield
  to real batches; all cache-state mutation stays on the eval thread) and never changes output (a
  speculative read is the identical read a real miss would issue). Gates G5a/b/c prove
  byte-identity, including the integrate-then-hit path. A `moe-prefetch:` summary line reports the
  speculative bytes and useful-hit rate; an Android settings row exposes the depth. See
  `docs/prefetch.md`.
- **An auto cache budget** (`--cache-mb auto`), sized once at load from an available-memory probe,
  with `--cache-ceil-mb` as an upper bound and an Android Auto cache-size choice.
- **`--n-expert-used`** to override the active experts per token (turbo top-k), trading quality for
  a smaller streamed working set.
- **Multi-turn chat with KV prefix reuse**, plus mode-aware Android telemetry and top-k /
  cache-ceiling settings rows.
- **Speculative gating**: predict the next layer's experts from its router, with off-thread
  prediction, NEON dot kernels, cold inserts at the LRU tail, and an auto-off when router recall
  stays low. (Removed again in 0.5.0.)
- Cache-management time is now surfaced as its own telemetry term (`mgmt_ms` per token,
  `cache mgmt` in the `moe-stream:` summary, `mgmt_ms` CSV column, `mgmt_s/tok` in the summary
  line). It times the virtual-memory commit, eviction and LRU bookkeeping that were previously
  hidden inside the `compute_ms` residual — high on the first tokens after prefill, near zero at
  steady state. `compute_ms` is documented as a residual (`wall − io − mgmt`, or `wall − stall −
  mgmt` under overlap), not a measured matmul time. Bytes served are unchanged (gates G1–G4).

### Fixed
- Android: a session-reload race, plus device-agnostic defaults and telemetry.
- Android: `i8mm` dropped from the APK CPU baseline so the CLI runs on pre-armv8.6 SoCs.

## [0.1.1] - 2026-07-12

### Added
- Intra-layer I/O–compute overlap (`--overlap`): expert reads for a layer run on the I/O
  pool while the same layer's routed experts are computed, hiding flash latency behind FFN
  compute. Opt-in and byte-identical to the serial path (gates G4a/b/c). Requires one
  ~25-line per-expert readiness hook in the CPU `mul_mat_id` kernel, carried as a 1-commit
  fork branch (`bmoe/expert-ready-hook`) on `Helldez/llama.cpp` with an explicit sunset;
  the serial streaming path still builds and runs against stock upstream. See
  `docs/seam.md` § 3.
- Model-agnostic reasoning control (`--no-think`): renders the chat template with
  `enable_thinking=false`, suppressing a reasoning model's thinking channel at the source
  for Qwen3, Gemma and any template that honours the kwarg — replacing the Qwen-only
  `/no_think` prompt suffix.
- Android example: an **mmap baseline (no streaming)** settings toggle to compare against,
  plus an **I/O–compute overlap** toggle; the streaming controls disable when mmap is on.
- The model family's own chat template is applied, not just Qwen ChatML.
- Android: models are imported into internal storage so O_DIRECT stays fast, and
  `/data/local/tmp` is also scanned for adb-pushed models.
- The run summary reports prefill, model-load and TTFT.

### Fixed
- Storage where O_DIRECT lies is now handled: some emulated / FUSE-backed volumes (an app-private
  dir under `/storage/emulated`, where imported and downloaded models land) let the O_DIRECT open
  succeed but return garbage on read, silently corrupting expert weights into nonsense output. The
  streamer now verifies a direct read against a buffered read at init and falls back to buffered
  I/O when they disagree; real filesystems (adb-pushed models, desktop) keep O_DIRECT.
- Android: **Stop** no longer terminates the whole app — the stderr drain thread is guarded,
  so the stream close from `Process.destroy()` no longer throws on its own thread; a separate
  wakelock under-lock race on Stop is also fixed.
- Android: all-files access is requested on demand (an explicit storage rescan), not at
  startup — downloaded, imported and picked models need no permission.
- Android: the headline tok/s reports the aggregate average once generation finishes, rather
  than the last token's instantaneous rate.

## [0.1.0] - 2026-07-11

### Added
- MoE expert-selective streaming for `qwen3moe` (Qwen3-30B-A3B and siblings), `qwen2moe`,
  and `llada-moe`: stream only the routed experts per token from flash, with an optional
  LRU cache and a parallel read pool. Lossless — byte-identical to a full in-memory run,
  proven by the synthetic gates and confirmed on a real 64-expert 4 GiB model on the
  desktop host.
- Zero-fork llama.cpp integration: expert streaming is driven entirely through the public
  eval-callback and gguf accessors; `third_party/llama.cpp` is a stock upstream submodule.
- `bmoe-cli` host tool with machine telemetry (`--progress`) and a CSV sink.
- Byte-identity gates (`bmoe_moe_gates`) with a tiny synthetic model generator
  (`scripts/make-tiny-moe.py`).
- Android example app (`examples/android`): minimal chat with a live telemetry panel,
  packaged as a debug APK built and published as a CI artifact.
- Documentation: architecture, the seam, MoE streaming, adding a model, telemetry,
  benchmark method, limitations, roadmap.
</content>
