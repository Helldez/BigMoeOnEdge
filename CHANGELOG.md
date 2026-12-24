# BigMoeOnEdge+ Changelog

## Unreleased — Android adaptive expert-cache memory governor

**Status:** implemented on PR #2; not a release and not included in the published 0.7.1 APK. The Android app version remains 0.7.1 (versionCode 21).

### Added
- **Adaptive expert-cache memory governor:** Android ActivityManager.MemoryInfo and memory-trim callbacks drive a budget policy for eligible AUTO, non-mmap expert-streaming sessions. It reserves memory for Android, shrinks the cache during pressure, and allows gradual recovery when memory headroom returns.
- Cache-budget changes are coalesced and applied only while generation is idle. FIXED/OFF modes and mmap-baseline sessions are not overridden. The policy respects the configured free-RAM floor and cache ceiling.
- JNI/native cache-budget getter and setter, plus focused Kotlin tests for the budget policy and EngineController scheduling.
- Design, scope and evidence are documented in [docs/ADAPTIVE_MEMORY_GOVERNOR.md](docs/ADAPTIVE_MEMORY_GOVERNOR.md).

### Validation
- Focused tests and CPU debug APK build passed in GitHub Actions run [51586094876](https://github.com/aboud512/Big-Mixture-of-Experts-on-Edge-plus/actions/runs/51586094876); the APK was uploaded as a temporary workflow artifact.
- The broader run [51586094866](https://github.com/aboud512/Big-Mixture-of-Experts-on-Edge-plus/actions/runs/51586094866) still failed in the Android JVM suite (48 of 602 tests failed); Linux and Windows host-core tests and source-integration checks passed, while macOS was cancelled.
- No physical-device validation or performance benchmark has been completed. This entry does not claim a measured speed or stability improvement.

---

## Unreleased — experimental llama.cpp upgrade (not a release)

**Status: compile-checked on a host only. Not built with the NDK, not linked, not run. The Kotlin code (including the new
features below) was never compiled and its tests never run.** Keep the plain 0.7.1 build as the fallback. What was and was not
verified is listed in docs/STATUS.md.

- **Vendored llama.cpp replaced** by upstream `9f57b445` (head of PR #32218) instead of the older snapshot with hand-ported
  Inkling code. Same pruning as before. Everything this app adds on top is `patches/0007-llama-cpp-upgrade-9f57b445-additions.patch`
  (10 files): the expert-ready hook (now also registered in the CPU backend's proc-address table, see Fixed), `llama_model_n_layer_phys` / `llama_model_layer_phys`, and the loader for Unsloth's
  earlier looped Inkling 2 layout.
- **Why:** upstream's DSpark drafter needs a newer context layer (paired contexts, device state rows, the new speculation driver)
  than the old snapshot had; see docs/INKLING_2_MINI.md 1d. Upstream also carries Inkling 2, its chat parser and vision tower
  natively, and its CPU `scale` op already accepts padded views, so the local workarounds for those are gone.
- **Engine core adapted** to the new API (all 80-odd core sources compile against the new headers): the chat parser now gets the
  generated tokens with the text (`common_chat_input`), `common_chat_parser_params::parser` is the arena itself, the rendered
  prompt is a `common_chat_prompt` (`.str()`), checkpoints use `common_state_data`, and `common_speculative_process` takes a
  `common_batch` (the engine keeps filling a `llama_batch` and mirrors it).

### Added
- **Smart tool routing** (Settings -> Tools -> *Smart tool routing*, also in the chat's tools menu; off by default), **reworked** after the
  first version did not match the intent: every tool now starts OFF, the system prompt holds a short *summary of each tool group*
  (unchanging, so the cached prompt is reused) and the model turns tools on and off itself with the hidden `manage_tools` tool (`enable`
  returns the tool's description and hints; `disable` when it is done; the prompt tells it to enable only what it needs and to turn tools
  off when finished). The state is **enforced**: a call to a tool that is off is refused without running. It can only turn on tools the
  user switched on. See docs/tool-routing.md. Tests: `ToolRoutingTest`.
- **Hidden tool `set_chat_title`**: the model names the chat (at most 6 words), whenever any tool is in play, routing or not. No switch.
- **Thinking levels, five, for every model** (the menu next to the thinking button): Low / Medium / High / Extra high / Max. For templates
  that take an effort (Inkling) as before; for all others a cap on the reasoning (256 / 768 / 2,048 / 6,144 tokens / none, default Max =
  no change), enforced by the app with a second pass that answers from the cut reasoning. See docs/thinking-levels.md. Tests: `ReasoningEffortTest`,
  `AgentThinkingLevelTest`.
- **Native UI cards, redesigned** (docs/native-ui.md): the system prompt is now a small index of 19 variants (about 220 tokens instead of about
  590) and each variant has its own prompt, fetched with the hidden `ui_help` tool; **ten new variants** (table, steps, checklist, quiz,
  proscons, faq, facts, callouts, ratings, board); **cards are drawn item by item while the model writes them**, each item fading in. Tests:
  `NativeUiVariantsParseTest`, `NativeUiGuideTest`.
- **Chat list like the Claude tablet layout**: a *Search chats* field (title and model name, accents and case ignored), a filter menu (sort by
  newest / oldest / title, range today / 7 days / 30 days), compact one-line rows with the date at the right. Tests: `ChatListFilterTest`.
- **Check for updates** (Settings → *About & updates*): one request to the latest GitHub release of
  `hamodexd217/BigMoeOnEdge-plus` per tap, compared with the installed version, with a Download button (the release's APK, or its
  page). No background polling. **This feature was taken from the project owner's fork of BigMoeOnEdge, "BigMoeOnEdge snap".**
  See docs/update-check.md. Tests: `UpdateCheckerTest`.
- **DSpark wired in** (Guess ahead → *Drafter model (DSpark)*; off by default; the drafter GGUF is attached on the Models page):
  `DraftSource::dspark` / `SpecSource.DSPARK`, drafter loading and context creation like upstream's `common_speculative_init_result`,
  validation, fallbacks, and a per-request speed guard that stops drafting when it is not faster than plain decoding (two such
  requests in a row: off until the model is reloaded). See docs/dspark.md. Tests: `core/tests/dspark_guard_test.cpp` (built and run
  on the host), `DsparkWiringTest` (not run). **Never run with a real drafter.**
- 46 new strings in this experimental line (21 + 25), translated in all 15 language tables; the old routing description key was removed.

- **Qwen4-35B-A3B (final) support**, backported from upstream llama.cpp 1.1.1 (patches/0008): the `qwen4` tokenizer pre-type (its absence made
  the load throw "unknown pre-tokenizer type"), the final PLE conv kernel shape, the 35B.A3B type, a dense-FFN branch and the compact-reasoning chat
  parser. Not run on a device. See docs/QWEN4.md.

### Fixed (found by reading the source during the upgrade review)
- **Expert-ready hook not reachable:** the engine finds the hook through `ggml_backend_reg_get_proc_address("ggml_cpu_set_expert_ready_hook")`,
  but the CPU backend's table had no such entry, so the lookup returned null and I/O-compute overlap stayed off. The 0.7.1
  stable build has the same gap. The entry is added in `ggml-cpu.cpp` (and in patch 0007). **Side effect:** overlap defaults to on,
  so this path now actually runs; it has never run in this app. If a device run misbehaves, switch *overlap* off first.
- **Chat parser input:** the engine's parser parameters kept the generation prompt as plain text; upstream tokenizes it so special
  tokens match by id. `build_parse_params` now takes the vocabulary and tokenizes it (`common_chat_input_tokenize`).
- **Auto-compaction summarized the instruction, not the chat** (device screenshots, n_ctx 2,000): the old messages were given to the summarizer as history
  and `ContextPlanner` dropped them all. They are now in the summarizer's *prompt*, cut to a computed budget; echoed or unrelated
  summaries are rejected; when the model fails the app writes its own notes (the request and the verbatim end of the last reply);
  compaction also runs **right after a turn that filled the context**, not only when the next message arrives. docs/auto-compaction.md.
  Tests: `CompactionTest`, `AgentCompactionTest`.
- **Unsent text followed you to another chat**: the composer key was read from `currentSession`, which only changes when the database answers,
  a moment after a switch, so the new chat's draft was not loaded and the old text stayed (and was then saved under the new chat). The key
  is now set at the switch (`activeComposerKey`) and the box is cleared at once. Not unit-tested (view-model).
- **DSpark rejected the real Inkling 2 Mini drafter on the tablet** ("reads target layer 41, but this model has only 24 layers"). Found
  from a device screenshot, not by the host checks. Cause: the drafter's layer ids were checked against the engine's stored-layer count
  (24) instead of the unrolled stack (`llama_model_n_layer()` = 48 slots for the looped model), and the last id (48 = output of the last
  layer) is valid too. The rule is now `SpecConfig::dspark_layer_id_ok` with a regression test. **What happens after that check on the
  device is still unknown** (vocabulary check, context creation, drafting).
- On the same screenshot the model page shows "I/O-compute overlap: active", so the engine now finds the expert-ready hook on the device
  (it did not before the registry fix above). Nothing is known yet about whether overlap is faster or stable.
- `config.cpp` refused a draft file for any source but MTP; it now also allows DSpark.
- The stale comment in the app `CMakeLists.txt` that still described the old 965f897 snapshot.
- `ModelManager.isDraftName` recognises `dspark` file names, so a drafter is not listed as a model.

## 0.7.1 — 2026-11-27 (Inkling 2 Mini support, reasoning effort)

Version 0.7.1, `versionCode` 21. Adds Thinking Machines Inkling 2 Mini and a reasoning-effort control on top of 0.7.0.
Both Inkling 2 Mini files (Unsloth's root file and a `Mainline_Support` file) were reported to load and run on a
device after the fixes below; nothing else in this entry has been run on a device, and the Kotlin tests have not been
run (no Kotlin compiler or Gradle was available while writing it).

### Reasoning effort
- **New chat-bar control** (a sliders icon next to the thinking bulb), shown only when the loaded model's template reads
  a reasoning effort (Inkling): Low, Medium, High (the default, what the template uses on its own), Extra high, Max. It applies from the
  next message. Thinking off still asks for the template's lowest effort (not a level the user picks); the control is disabled then.
- **Plumbing:** `ReasoningEffort` (validated levels), `EngineSettings.reasoningEffort`, `GenerationRequest.reasoningEffort`,
  `EngineBackend.setReasoningEffort`, the JNI `nativeSetReasoningEffort`, `Session::set_reasoning_effort`, and the engine's
  `effort` think-control mode passes the level to the template as `reasoning_effort`. An unknown name is never passed
  on (the template raises on it). The API server does not take an effort per request yet.
- Eight new strings, translated in all 15 language tables. Tests: `ReasoningEffortTest` (levels, normalisation, controller
  hand-off with the fake backend).

### Inkling 2 Mini support
Source support for Thinking Machines Inkling 2 Mini (looped MoE, image input). Ported from llama.cpp PRs by hand to the
older vendored tree; see `docs/INKLING_2_MINI.md` for the evidence, the adaptations, and what is unverified. The whole
llama.cpp change is `patches/0007-inkling2-looped-moe-and-vision.patch`. Reported working on a device (text, both
GGUF layouts) after two crash fixes; vision, tool calls, thinking control and MTP/DSpark were not exercised.
- **Native engine:** nine upstream llama.cpp changes (#32217, #32429, #32657, #32694, #32704, #32294, #32381, #32366,
  #32799) ported to the older vendored tree by hand where they did not apply: `inkling2` / `inkling2_loop` architectures,
  relative-position bias attention with a looped cache-slot layout, NVFP4 expert scales, tokenizer, Jinja
  `tojson(sort_keys=true)`, the Inkling chat parser, and the `inkling2v` vision tower. Every changed source passes a host
  `-fsyntax-only` check; the Jinja engine was run on the real template (tools, tool calls, images, effort levels).
- **Streaming across loop passes:** looped passes are cache slots with their own graph-node names; a slot-to-stored-layer
  map (`llama_model_layer_phys`, `bmoe::tensor_names::set_slot_map`) makes the router hook see the stored layer, and
  per-layer engine state is sized by stored layers. Host unit test added and passing.
- **Unsloth root layout (`inkling2`, one block per layer visit):** a compatibility loader folds the per-visit metadata to
  the stored layers, reads the older control tensor names and slices the two global message queries per core layer. It
  has not seen a real file (tensor names and shapes are assumed from a PR description and the mainline converter); a
  missing tensor reports the names the file has, and the load-failure message now includes the engine's own text.
- **Crash fix (first decode):** the Inkling graph did not expand its logits the way every vendored graph does, so the
  output chain and the `out_ids` input were missing from the graph and `set_inputs` aborted. Fixed, graph node budget
  raised for the Inkling architectures.
- **Crash fix (second device run):** the SITU expert activation scaled padded views, which the CPU scale kernel
  rejects at run time; the inputs are made contiguous. Small tensors feeding F32-only CPU ops are cast to F32.
- **DSpark groundwork:** Inkling graphs publish layer inputs by layer visit (`t_layer_inp`) for the drafter; the drafter
  itself and its session wiring are not included. `tools/gguf_header_dump.py` dumps a GGUF header for diagnosis.
- **Thinking control:** new `effort` mode for templates that read `reasoning_effort` instead of `enable_thinking`;
  thinking off asks for the least reasoning (not guaranteed silent, per the model card).
- **MTP is forced off** for Inkling architectures with a visible reason: Mini ships a DSpark block drafter
  (`mtp.safetensors`), not an MTP head, and the original Inkling sidecar does not match it.
- **`GgufInspector`** reads `block_count` and loop metadata in both the mainline (`inkling2_loop`) and Unsloth layouts.
- **`AutoTuner`** counts layer visits: Mini's attention cache from its real geometry (752 MB at 16K), other looped
  files from the size-based guess scaled by the visit ratio; speed scaled by the extra passes; looped models get the
  lossless plan in every tier.
- **`ModelFamilies`**: Inkling family marked `verified = false`; load errors explain the Unsloth-root layout and missing
  architecture support.
- **`.gguf_file` import**: Unsloth's `Mainline_Support` files are stored as `.gguf` on copy-import.
- Auto settings screen shows a looped-model note; two new strings in all 15 language tables.
- Tests: `GgufInspectorTest`, `ModelFamiliesTest`, `AutoTunerTest`, new `InklingCompatibilityTest`, `tensor_names_test.cpp`
  (the Kotlin tests were not run).
- Not done: DSpark speculation, automatic mmproj pairing for Unsloth's nameless projector files, an effort value per API request.

## 0.7.0 — 2026-11-04 (engine synced to upstream BigMoeOnEdge 0.39.0)

Version 0.7.0, `versionCode` 20. The native engine moves from the 0.28.1-compatible tree (plus the partial
0.35 tranche) to **upstream 0.39.0's streaming and I/O stack**, with this app's session layer (chat history,
tools, multimodal, structured output, sampling extras, MTP/NPU fixes) kept on top. Nothing was run on a device
for this release; see "How this was checked" and docs/UPSTREAM_0.39_MERGE.md before trusting it.

### Engine
- **Streaming and I/O stack replaced by upstream 0.39.0's** (`core/src/io/*`, `core/src/moe/*`, the trace and
  metrics sinks). That carries every engine fix upstream made from 0.29 to 0.39 in those files. Among them:
  direct reads aligned to the file's filesystem; a read that runs past the end of a model file is an error
  instead of weights; every tensor buffer keeps a readable guard page; the page two experts share is released
  with the last of the two; the int8 gate mirror's data race on aarch64 is fixed; a pin the platform refuses is
  handled without trimming the cache under one token's cycle.
- **Expert tensors are discovered from the file's shapes** (`bmoe/expert_layout.h`) instead of looked up by
  architecture name. `arch_registry.cpp` and `bmoe/recipe.h` are gone. A MoE that streams the standard split or
  fused expert tensors needs no code (Flint, Qwen3.5/4, Nemotron, LFM2-MoE ...); one that does not is refused at
  load with the reason. Leading dense blocks and shared experts are not routed experts and never bind.
- **Quantized KV cache** (upstream 0.36). K and V types are separate settings: f16, q8_0, q5_0, q4_0. Default
  q8_0, about half the cache memory. A quantized V needs flash attention; if the backend refuses it V falls back
  to f16 by itself and the effective types are recorded in the metrics CSV. **NPU prefill keeps an f16 cache**
  whatever the setting says: that path was only validated with f16.
- **Context checkpoints** (upstream 0.36). Hybrid and recurrent models (Qwen3.5, Nemotron-H, LFM ...) cannot
  drop the tail of their memory, so a chat turn that diverged from the cached text re-read the whole prompt.
  The engine now saves the prompt's state at the end of each prompt (and every 4096 tokens inside a long one)
  and rolls back to the newest checkpoint instead. Default 3 kept, 0 turns it off. Models that can cut anywhere
  never take one: the state they would copy is empty.
- **Lifecycle fixes ported from upstream:** a cancelled or rolled-back turn clears the target and the draft
  context together (they could start the next turn at different positions); session teardown stops the
  router's prediction worker before the gate weights it reads are freed; the model files' read-ahead is handed
  back to the kernel after load when the dense set lives outside the mapping.
- **Route-ahead picks its gate format by timing** (upstream 0.35) instead of always using the int8 mirror; ties
  go to the mirror. The pin floor is set after the stream source starts.
- Config validation (upstream's, plus this app's sampler checks). Messages that name a setting as `{ctx-size}`
  are turned into plain words by the JNI bridge ("context size").
- `SpecConfig::draft_model_path` is now upstream's `mtp_head`; same meaning (a separate MTP-only GGUF).
- Metrics CSV: a `# cache_type_k=... cache_type_v=...` preamble line and two trailing columns,
  `process_footprint_mib` and `process_headroom_mib`. The app only shares the files, it never parses them.
  `dense_weights` is reported as `pinned` where it used to say `ahwb`.

### App
- Settings → Context: **KV cache: keys**, **KV cache: values**, **Prompt checkpoints**. Applied on the next
  model load. `LoadConfig` grows to 48 ints (indices 45–47); `LoadConfigTest` pins them.
- **Automatic compaction of long chats.** When the next round would use more than a set share of the context
  (Settings → Context → *Auto-compact long chats* / *Compact at* 40–70%, default on at 60%), the loaded model
  summarizes the oldest messages in one short hidden generation and the chat continues from that summary plus the
  newest messages (about a quarter of the context, kept word for word), instead of the engine silently dropping the
  oldest turns. The check runs before every round, so a long tool loop is covered too. Nothing is deleted: the summary
  is saved as one extra message (new `MessageRole.SUMMARY`, shown as a tap-to-read card where it happened; no
  database migration, the covered message is named in the message text) and the old messages stay on screen and in
  exports. Later compactions fold the earlier summary into the new one. Editing an earlier message removes the
  summaries made after it, as it removes everything else after it. A failed or unusable summary never stops the turn:
  the old behavior (the engine trims on overflow) applies. Contexts under 1,536 tokens are never compacted. The
  decision uses the chat's last measured context size when known, and a text-length estimate otherwise. Design and
  limits: docs/auto-compaction.md. New: `core/Compaction.kt`, `ui/chat/CompactionCard.kt`, `CompactionTest`,
  `AgentCompactionTest`. No version bump: still 0.7.0, `versionCode` 20.
- **Interface languages** (Settings → Language): English, Arabic, Persian (both right-to-left), German, Spanish, French,
  Hindi, Indonesian, Italian, Japanese, Korean, Portuguese (Brazil), Russian, Turkish, Simplified and Traditional Chinese.
  ~880 texts in `ui/` now go through `tr("…")`; languages are JSON files in `assets/i18n/` (Arabic complete, Spanish
  and French 78%, the other 12 languages 68% (everything except the 110 long engine-tuning explanations), English
  fallback per text). Right-to-left layout, mirrored
  back/open-in-new icons, code blocks kept left-to-right, Android 13+ per-app language list. Written by Claude, **not
  reviewed by native speakers**. Details, limits and how to add a language: docs/localization.md. New: `i18n/I18n.kt`,
  `I18nTest`, `LocalizationTablesTest`. Text direction now follows each text's first strong character (so English
  explanations in an Arabic screen no longer render with the full stop at the wrong end) and Latin values inside Arabic/Persian
  sentences keep their order ("2000 MiB" was shown as "MiB 2000"). The bottom-bar "Settings" label, "off"/"show"/"hide",
  KV-cache and auto-tune names were never wrapped and now are. Also: the auto-tune "Cancel" button no longer reads the English word "Measuring"
  from the status text (a `measuring` flag).
- **CI fixes** (from the Android job log): `ConversationExportTest` used an invalid `\[` escape; `ExternalToolsTest` and
  `WebSearchToolTest` used `com.sun.net.httpserver`, which the Android unit-test classpath does not have; they now use
  `TestHttpServer` (a small socket-based server with the same calls, checked against `HttpURLConnection`).

### Repository and CI
- **New `.github/workflows/build.yml`** (one self-contained file: it needs nothing else under `.github/`, and finds the project either at the repository root or inside a single source `.zip` there): Android APKs (CPU and NPU) + Kotlin unit tests, the engine core's host tests on
  Linux x64/arm64, macOS and Windows, and upstream's `bmoe-cli` / `bmoe-server` / `bmoe-desktop` on Linux
  x64/arm64, macOS arm64/x64 and Windows x64/arm64; a `v*` tag publishes one GitHub release. The old
  `build-1.yml` was a Rust/cargo workflow from another project and could not build this repository: removed.
  The Hexagon/NPU APK build moved into it as the `android-npu` job and `build-npu-fixed-3.yml` is removed (leaving both would build the NPU APK twice per push); `generate-signing-key.yml` is unchanged. The NPU job's output is `BigMoeOnEdge-plus-<version>-android-arm64-v8a-npu.apk`.
- **`upstream/`**: the original project's 0.39.0 source, unchanged, for the desktop builds and so the next merge
  can be diffed against it (see `upstream/FORK_NOTE.md`).
- `ci/core-host/`: a standalone CMake project for the host tests. Nine tests are new under `core/tests/`
  (copied from upstream 0.39.0).
- Engine version reported in logs and CSVs is now 0.39.0.
- Fixed two test files that were already broken in 0.6.5 and stopped the unit-test source set compiling:
  `ConversationExportTest.kt` and the androidTest `ConversationExportJsonTest.kt` had raw line breaks inside
  string literals (now `\n`). The CI unit-test step reports failures without blocking the APK until the suite
  has been seen green once.

### Not merged from upstream, and why
- **`--auto` planner, hardware/model profiles, knob trials, the parameter registry** (`plan/`, `params.*`):
  desktop/CLI machinery. The app has its own settings and does not call them. Their pure-policy headers
  `routing.h`, `measured_knobs.h`, `model_profile.h`, `hardware_profile.h` came along only because the adopted
  router hook includes them.
- **Upstream's restructured `session.cpp`**: it needs a newer llama.cpp than the app vendors (`common_batch`,
  `llama_context_params::moe_cache_size`). This app's session stays its own, with the upstream changes above
  ported into it by hand. **llama.cpp itself is not updated**; that is a separate, larger job.
- **Speculation beside a prefill device (upstream 0.37)**: this app already has its own fix for the same
  failure (docs/NPU_MTP_FIX.md); it is kept as it was.
- **Server, web UI, agent, desktop app, iOS app, catalog, skills**: built from `upstream/` on the desktop
  runners; the Android app has its own equivalents (Compose UI, local API, tools).
- `RunConfig::think` now defaults to false as upstream; only the one-shot CLI path reads it, the app sets it
  per request.

### How this was checked
- All 35 engine sources compile (`g++ -fsyntax-only` against the app's vendored llama.cpp) and link-close: every
  referenced `bmoe::` symbol is defined in the set (158 checked).
- Nine host tests pass (expert layout, tensor names, n-gram draft, cache brake, stall union, file reader,
  mapping release, CSV memory, CSV summary). The bridge's two new helpers were compiled and run on their own.
- **First CI run (2026-11-05, GitHub Actions):** the nine engine host tests pass on Linux x64, Linux arm64, macOS
  arm64 and Windows x64 (gcc, clang, MSVC); `bmoe-cli` and `bmoe-server` built, ran `--version` (0.39.0) and
  packaged on all six desktop targets (Linux x64/arm64, macOS arm64/x64, Windows x64/arm64). The Android job's
  unit-test compile failed on the two broken test files above, before the APK step was reached: fixed, not yet
  re-run.
- The JNI bridge and the engine core also compile with the Android build's macros on (`BMOE_HAVE_EXPERT_READY_HOOK`,
  `BMOE_HAVE_HEXAGON`, `BMOE_PIN_FAST_CORES`), against a stub `jni.h`.
- **Not done:** no APK build yet, no Kotlin compile of the main sources, no model loaded, no device.
- **Auto compaction (added to 0.7.0):** `core/Compaction.kt` was compiled with kotlinc 2.0.21 and its logic run in a
  stand-alone harness (storage format, which summary applies, cut points, thresholds, cleaning); the same cases are in
  `CompactionTest`. The `AgentController`, settings, view-model and Compose changes and `AgentCompactionTest` were
  written against the existing code; the CI run that followed compiled the main sources (the unit-test compile then
  failed on three older test files, fixed above).

## 0.6.5 — 2026-11-02 (source update; covers everything since 0.6.0)

Version 0.6.5, `versionCode` 19. Everything below is new since 0.6.0.

### Chat and interface
- **Native UI cards are chosen by the model.** The system-prompt hint no longer says "only when explicitly requested": it lists when a card fits (comparisons, pros/cons, tables, rankings, timelines, steps, key numbers, slides) and includes a one-row example, so "compare two things" works without saying "use the tool you have". It adds about 450 tokens to the prompt, which is why the setting stays off by default. The parser is forgiving (missing `type`/`title`, rows on the root, `name`/`a`/`b` key aliases, trailing commas, truncated JSON, prose around the object, misspelled or unclosed fences) instead of showing "could not be rendered"; a plain `json` block renders only if it declares a known `type`.
- **Wrench menu** (under the chat input) now also switches **Native UI** and **External** tools on and off, next to Files / Code / Utilities.
- **In-app browser.** Image-search previews, source links and links in answers (every http/https `openUri`) open in a full-screen browser inside the app with close, back, reload and "open in your browser app" buttons; other link types still go to the system.
- **"Liquid glass" is now called "Glass"** in Settings and the palette preview (the stored setting is unchanged).
- **Chat-switch glitch fixed.** While one chat streamed, opening another showed an empty spinner/live bubble there and the list jumped. The shared "a generation is running" flag (which still locks the composer) no longer decides whether the open chat shows a live bubble (`ChatUiState.isGeneratingHere` does), and the previous chat's live text is cleared on switch.
- **Live status line** under the answer: what the model is doing and for how long (`Reading prompt 12.3 s`, `Thinking 8.1 s`, `Using web_search 2.4 s`, `Answering`), `Thought for 18 s`, `Tools took 3.2 s`, prompt-reading speed (`Prefill 42 tok/s (420 tok, 9.8 s)`) and live generation speed. The Thinking header counts up while the model thinks.
- **Timings are saved with each message** (new columns `prefill_tokens`, `thinking_ms`, `tool_ms`; database version 5, `MIGRATION_4_5`, same shape as 3→4): the stats line reads `prefill 42 tok/s (420 tok, 9.8 s)` and `thought 18.0 s`, the Thinking block says `Thought for 18 s`, tool-result cards say `Tool result · 3.2 s`. Older messages keep their old wording. Limit: the engine only reports the prompt size when a round ends, so the prefill *speed* appears after each round.
- Carried over from the earlier 0.6.1 source update: expand/hide of the chat-history pane on wide screens (the menu button in the chat toolbar), Custom Settings, Solid / Gradient / Glass surface styles, a centered max-width composer, removal of the old live-statistics strip, data-only opt-in Native UI components.

### Sampling
- New controls under Top K in Settings: **Min P, Repetition penalty, Repeat window, Frequency penalty, Presence penalty**. All default to off. They apply per request without reloading the model, work at temperature 0 too, and are switched off while Guess ahead (MTP / n-gram) is on, because that mode verifies against plain greedy decoding. Native side: one shared `build_sampler_chain` in `session.cpp` (penalties → top-k → top-p → min-p → temperature → dist); the JNI signatures and load-config arrays gained the new fields (`INT_COUNT` 45, `FLOAT_COUNT` 6). The HTTP API still ignores client-supplied `repeat_penalty` / `min_p` / frequency / presence fields and uses the app's values.

### Tools
- **No tool-use limit.** The old cap of 6 tool rounds ("Tool call limit reached") is gone, and a round may contain up to 16 calls (was 4). Remaining guards: the Stop button, the context size, and one loop guard: the exact same call (same tool, same arguments) 9 times in a row stops the turn with a note.
- **External tools** (Settings → Tools → External tools): HTTP tools (address with `{argument}` placeholders, GET/POST/PUT/DELETE, headers, arguments) and MCP servers (Streamable HTTP; the server's tool list is fetched once and cached; you choose which tools the model may use). Every call asks for approval by default (switchable per entry); results are marked untrusted in the prompt; names are made unique and cannot shadow built-in tools. Not supported: the legacy HTTP+SSE transport, stdio servers, OAuth, MCP resources/prompts. See `docs/tool-calling.md`.
- **Editor-style file tools:** `edit_lines` (replace / insert / delete by line number, several edits per call numbered against the original file, keeps final newline and CRLF), `replace_in_files` (project-wide find & replace, plain or regex with `$1`, one combined diff to approve, max 50 files), `undo_edit` (restores the file to before the last AI edit; up to 10 steps per file, kept in memory only). `rename_file` gained `copy=true`; `search_files` gained `context` (0–5 lines). The tool prompt gained one sentence on which edit tool to use.
- `ToolManager` now keeps its tool list copy-on-write and gained `syncExternalTools` / `externalToolNames`.

### Models and engine
- **LFM3 (text) and LFM3-VL (vision) ported** from upstream llama.cpp PR #31252 (release b11960 / v0.8.0) onto the vendored engine: `lfm3` architecture and graph (`lfm3.cpp`, carrying its own copy of the short-convolution block so the LFM2 / LFM2-MoE code is untouched), quantizer rule, and the `lfm3vl` projector in `tools/mtmd` (graph, token counting, 2D RoPE positions, `smart_resize` preprocessor, `<|vision_start|>`/`<|vision_end|>`). Known differences/limits: image resizing uses plain bilinear/bicubic instead of torchvision-style resizing, so image embeddings differ slightly from the reference; LFM3 audio / omni / decision models and video are not ported; vision needs the matching `mmproj` file. See `docs/LFM3_SUPPORT_PORT.md`.
- **Flint** (`flint`: MoE with leading dense blocks and a shared expert, expert streaming registered; CPU path, NPU unverified) and LFM2 / LFM2.5 (`lfm2`, `lfm2moe`) are supported by the vendored engine; `ModelFamilies` now names them and turns the raw "unknown model architecture" load error into a readable message.
- **NPU prefill no longer kills the app when the device cannot map memory.** Seen on a Xiaomi (Hexagon HTP0) loading Qwen3.5-4B Q4_K_M: `ggml-hex: fastrpc_mmap failed` is thrown as a C++ exception from inside `llama_decode` during `PrefillPath::reserve_on_device`; nothing caught it and the process aborted. It is now caught in `PrefillPath::decode`, around `PrefillPath::open` in `Session::open`, and around `Session::open` in the JNI bridge, and shown as an ordinary load error with a hint (turn off NPU prefill, lower the context, or use a smaller quantisation). The root cause is **not** fixed: with NPU prefill on, a dense model's layer weights and its context state are copied into the NPU session, which has a size ceiling of its own; MoE models stream through two small slots.

### Housekeeping
- Version name 0.6.5. `versionCode` is 19 so a build of this release installs over any of the intermediate test builds.
- `scripts/verify-requested-features.sh`: updated to 0.6.5 and three stale source patterns corrected (Glass surfaces, history-pane button); it now passes all checks.
- New tests: parser repair, load-config wire format, sampling extras, chat-switch state, external tools (fake HTTP and MCP servers), editor tools, timing formatting, agent timing events and the no-cap tool loop.

### Source checks made while writing it
- `g++ -fsyntax-only` on `lfm3.cpp`, `lfm3vl.cpp`, `clip.cpp`, `mtmd.cpp`, `mtmd-image.cpp`, `llama-arch.cpp`, `llama-model.cpp`, `llama-quant.cpp`, `session.cpp`, `config.cpp`, `prefill_path.cpp`; the LFM3 chat template rendered correctly with the vendored Jinja engine; bracket-balance checks on the edited Kotlin; `scripts/verify-requested-features.sh` (27/27). Compiling and running the app and its tests is done by building the project.

## Unreleased — upstream 0.35.0 migration tranche

- Fixed Settings → Appearance to start collapsed, consistent with the other settings groups.
- Added conservative session-level Cache Brake for streamed MoE expert-cache pressure; host policy tests pass, but Android memory-pressure behavior remains unverified.
- Added OpenAI Chat Completions `response_format: {type: "json_object"}` and `json_schema` plumbing through Kotlin/JNI/native generation, with grammar-constrained sampling and final JSON validation. Unsupported/malformed formats fail explicitly. Host native core builds; real-model/template behavior and Android tests remain unverified.
- Added upstream logging and expert-layout/tensor-name helpers. Expert-layout tests pass; automatic fallback for architectures without a registered recipe is not yet connected.
- See `docs/UPSTREAM_0.35_MIGRATION_PROGRESS.md` for exact scope and test boundaries. This is a source migration tranche, not a ready-to-install APK.

## Unreleased - NPU prefill + MTP fix

- NPU prefill now works together with Guess ahead (MTP and n-gram). Before, three independent gates refused the combination: `config.cpp` ("prefill.device does not combine with speculative decoding"), `native-bridge.cpp` (rejected any `I_SPEC_SOURCE`) and the Settings switch (`npuCombinationAllowed`). Removing the gates alone would have been unsafe, so the engine was also fixed: the MTP draft pass during prefill ran while the target's weights were rebound to the device (and with the arena hooked in), and the MTP head's layer, experts and KV were pulled into the device rebind. See docs/NPU_MTP_FIX.md.
- The NPU "minimum prompt tokens" threshold must now exceed the speculative verify width (draft_max + 1); the app raises it automatically and the Settings list only offers valid values.
- A separate MTP sidecar GGUF is loaded CPU-only while NPU prefill is on, so it does not open a second HTP session.
- MTP / n-gram Guess ahead can now be loaded together with an mmproj. Before, `session.cpp` refused both at load and on any image turn. Image turns decode plainly (the engine already disabled drafting for them), and both contexts' KV is cleared around them, so text turns afterwards re-prefill target and draft consistently.
- Not compiled with the NDK/Hexagon toolchain and not run on a device in this environment.

## Signing fix

- Added a stable release signing key mechanism (`app/build.gradle.kts`, env/secrets driven) and updated the NPU CI workflows to require it, so future APKs share one certificate and install as updates. See docs/SIGNING.md.
- One-time limitation: v0.5.5 and earlier were signed with a throwaway CI debug key that no longer exists, so the first build signed with the new key cannot update them; uninstall is required once.

## 0.6.0 — 2026-10-23

- **Auto settings** (Settings → top card): scans RAM, CPU cores/fast cores, SoC, a quick memory-speed test and whether the NPU runtime is available, then builds settings for the chosen model in three tiers: **Fastest**, **Balanced** and **Most accurate (slowest)**. MoE and dense models get different plans (expert cache, dropped/substituted experts, prefetch, guess-ahead, context, threads).
- Each save shows an **estimated tokens/second**; **Measure** loads the model with that save, generates 64 tokens and records the real speed, then restores the model that was loaded before. A "this may take a while" prompt shows a time estimate first, and measuring can be cancelled.
- **Saves**: named, switchable (Use), renamable, deletable, and downloadable/importable as small JSON files. Switching a save only changes the engine settings Auto settings owns; sampling, tools and theme are untouched.
- Measuring is crash-guarded: plans are kept inside a cautious RAM budget, a save that wouldn't fit is skipped instead of loaded, only one big load exists at a time, the screen stays on while measuring, and a crash marker lowers a save's memory use automatically if the app is killed mid-measurement. The Fastest tier no longer uses expert substitution, two-wave reads or a wide prediction window (the settings its first version crashed a 35B-A3B model with), and its expert-count cut is milder (8 → 6); older saves are cleaned automatically. NPU prefill is opt-in (off by default). Each save has a "Lower memory" button.
- Bumped to 0.6.0 (versionCode 11).

## 0.5.9 — 2026-10-22

- Fixed NPU unavailable at runtime ("HTP0 was not registered (devices: CPU)"): the manifest now declares `<uses-native-library android:name="libcdsprpc.so" android:required="false"/>`, which Android 12+ requires before an app can load Qualcomm's FastRPC library that ggml-hexagon dlopen()s.
- Fixed the NPU payload verifier false-failing under `set -o pipefail` (`strings | grep -q` SIGPIPE); it now greps the binary directly.
- Bumped versionCode to 10 so the NPU build installs as an update instead of being mistaken for the CPU-only 0.5.8 APK.

## 0.5.8 — 2026-10-22

- Fixed the Android NPU workflow to run Gradle from the project root and use the correct root-relative APK path.
- Hardened the Hexagon CMake path with explicit SDK/toolchain validation, the existing `PREBUILT_LIB_DIR=android_aarch64` selector, a fresh build directory, and stale-output invalidation. The reported SDK `string(FIND...)` failure is not reproduced here and remains pending a real toolchain CI run.
- Updated the native-build container reference to the documented Snapdragon toolchain `v0.8` image and added ELF/backend-marker/payload validation before packaging and after extracting files back out of the APK.
- Made the Hexagon build script remove only its own staged libraries instead of deleting the entire `jniLibs/arm64-v8a` directory.
- Added a source-level NPU validator and made settings/upstream wiring validators follow the current app version instead of hard-coding 0.5.7.
- Clarified that a successful CI package is not proof of on-device HTP execution; runtime verification on a supported Snapdragon device is still required.

This is an NPU build-pipeline hardening change. It does not claim an APK has been built or benchmarked in this environment.

## 0.5.7 — 2026-10-22

- Reorganized Engine Performance into four grouped cards: Hexagon prefill, MoE streaming/I/O, speed/quality, and CPU compute/memory.
- Added native-wired controls for batch/prefill threads, ubatch width, sampling seed, two-wave I/O, row-stream window, NPU routing thresholds, N-gram matching, drop normalization/prefill, and expert-stream diagnostics.
- Added the upstream decision-prefix-cache policy to the scored-choice API settings.
- Added an explicit force switch for expert-cache sizes below 1500 MiB while keeping the previous BigMoeOnEdge+ default behavior.
- Enabled I/O/compute overlap in fresh-install defaults. The native build still reports overlap inactive when the expert-ready hook is absent or streaming/cache is unavailable.
- Made Hexagon/NPU controls visible in CPU-only builds, disabled with an explanation instead of hiding the settings.
- Added a source-level parity inventory separating supported options from unsupported desktop/GPU/planner/debug-only options.
- Preserved BigMoeOnEdge+ identity, API, database, MTP sidecar flow, and custom UI.

This is a settings/UI/native-wiring update on the existing local engine baseline, not a wholesale merge of upstream 0.33.x.

## 0.5.6 — 2026-10-21

- Fixed host-side handling of routing index tensors whose buffers are owned by a non-host backend.
- Avoided streaming/rebinding device-owned expert weight tensors and restricted route-mutating diagnostics to host-readable tensors.
- Preserved BigMoeOnEdge+ UI, API, multimodal, persistence, split-GGUF, and custom MTP paths.
- Documented the current upstream boundary and verification limits in `docs/UPSTREAM_UPGRADE_0.5.6.md`.

This is a compatibility fix on the existing 0.28.0 engine baseline, revisioned locally as 0.28.1. It is not a wholesale merge of upstream 0.33.x.
- **Localization (added to 0.7.0):** `I18n.kt` was compiled against minimal Android stubs and its logic run (placeholder
  filling, language matching, JSON parsing). The 5,106 translation entries were validated by script (placeholders,
  specifiers, spaces, script, every key present in the source). The `tr(...)` rewrite of `ui/` was done by a script and
  checked for syntax only; types, the settings picker, `MainActivity.attachBaseContext` and the new tests were **not
  compiled or run**, and nothing was seen on a device (no RTL screenshot yet).
