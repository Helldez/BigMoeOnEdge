# Source and build status

Last reviewed: 2026-12-24



## Pull request implementation and CI evidence — 2026-12-24

**PR #1:** open Draft, base main; repairs CI workflow naming/configuration, source checks, build documentation and NPU packaging paths. It has not been merged.

**PR #2:** open Draft, based on PR #1's repair branch; adds the Android Adaptive Memory Governor. It has not been merged. The source commit validated below was f432992b41ee6ba101938713a420d767881d4859; documentation updates are being added after that code validation.

| Validation | Result |
|---|---|
| Focused AdaptiveCacheBudgetPolicyTest | Passed |
| Focused EngineControllerTest.adaptiveCacheBudget* | Passed |
| CPU debug APK, :app:assembleDebug | Passed in the focused workflow |
| APK artifact | Uploaded as adaptive-cache-cpu-debug-apk, 18,280,817 bytes; temporary artifact, not a signed release |
| Source-integration checks in the broader workflow | Passed |
| Host C++ tests on Linux | Passed |
| Host C++ tests on Windows | Passed |
| Host C++ tests on macOS | Cancelled; no pass result |
| Android JVM suite in the broader workflow | 602 tests completed, 48 failed; the combined job stopped before its APK build completed |

**Actions runs:** focused tests/build [51586094876](https://github.com/aboud512/Big-Mixture-of-Experts-on-Edge-plus/actions/runs/51586094876); broader build/test [51586094866](https://github.com/aboud512/Big-Mixture-of-Experts-on-Edge-plus/actions/runs/51586094866).

The 48 broad-suite failures occurred across suites including agent compaction/controller, thinking levels, tools, config and palette tests. Their presence does not prove that the governor caused them, but this run alone also does not prove they are pre-existing. A baseline run on the unmodified target branch is needed to establish that distinction.

**Not verified:** no physical Android device run, sustained memory-pressure test, performance benchmark, real NPU execution test, or desktop build of upstream/ is claimed. The focused APK is CPU Debug only.

**Main branch boundary:** main remained at 4598e03fd0639c8339cb376d28a782e827fe084b during this work. Neither PR has been merged.

---

## Current repository state — 2026-12-24

**Android app source:** still version 0.7.1 (`versionCode` 21). The app's native implementation remains under
`app/src/main/cpp/`; no Android source or version bump was included in the latest upstream-only commit.

**Latest repository commit reviewed:** `4598e03fd0639c8339cb376d28a782e827fe084b`
(`Prepare upstream I/O and memory guard improvements`, 2026-12-24). It changes 83 tracked files: the root
`.gitignore` plus 82 files under `upstream/` (CLI, core, docs, scripts and tests). It does **not** change
`app/` or `ci/core-host/`. Therefore the new `io_uring`, quarantine, placement and thread-governor work in
that commit is not automatically compiled into the Android APK.

**Submodule boundary:** `upstream/.gitmodules` declares `third_party/llama.cpp` and `third_party/webview`.
Their contents are excluded by the root `.gitignore` and are not present in the checked-in `upstream/third_party/`
tree. A full upstream CLI/server/desktop build needs those submodules; the Android app CI does not claim to build
those desktop targets.

**Evidence boundary for the 2026-12-24 commit:** its source includes extensive new and modified C++ tests, but no
GitHub Actions run or commit-status result was attached to that SHA when reviewed. The presence of test source files
is not evidence that they compiled or passed. The commit was reviewed statically; no native build, Android Gradle
build, real io_uring run, sanitizer run or device test was performed as part of that review.

**CI configuration added on the repair branch:** `.github/workflows/build.yml` is intended to run source checks,
the `ci/core-host/` C++ suite against the Android app's engine core on Linux/Windows/macOS, and Android JVM unit
tests plus a CPU APK build. `.github/workflows/android-npu.yml` is manual and handles the app's NPU payload
separately. The ZIP import workflow is named `.github/workflows/import-source-zip.yml`; it is not a build or
test workflow.

# Experimental snapshot: 0.7.1 + llama.cpp upgrade + tool routing + update check + DSpark

Date: 2026-12-04. Built on the 0.7.1 source (`versionCode` 21, `versionName` 0.7.1; the version number was not changed). **Not a
release. Nothing here was built with the NDK or Gradle, linked, installed or run on a device. No Kotlin was compiled and no
Kotlin test was run** (no Kotlin compiler, Gradle or network in the sandbox). The upstream llama.cpp snapshot ZIP was not
available in this session; the vendored copy inside this ZIP was used as it is.

| Check | Result |
|---|---|
| 22 llama-dependent core sources compiled to objects with host `g++ -std=c++17 -c` (vendored headers) | 0 errors |
| Undefined `llama_*`, `ggml_*`, `gguf_*`, `mtmd_*` symbols of those objects looked up by grep in the vendored sources | every one has a definition. This is **not a linker run**; `common_*` symbols were not checked; `native-bridge.cpp` was not compiled (no `jni.h`) |
| Source files named by the vendored `src`, `common`, `common/parsers`, `mtmd` CMake lists | all exist (regex check); no CMake feature newer than the pinned 3.22.1 found by grep; CMake itself was **not run** (not installed) |
| `session.cpp`, `chat_parse.cpp`, `ggml-cpu.cpp` after the edits | compile / syntax-check clean on the host |
| Host C++ tests, built with g++ directly (no CMake) and **run**: `expert_layout`, `tensor_names`, `ngram`, `cache_brake`, `stall_union`, `file_reader`, `mapping_release`, `csv_memory`, `csv_summary`, new `dspark_guard` (18 checks) | all pass |
| Patch 0007 with its new `ggml-cpu.cpp` hunk | the new hunk applies (dry run) to the reconstructed original file |
| `python3 kt_lint.py` | 43 problems, the same 43 as the 0.7.1 stable source (nothing new) |
| i18n: 15 tables rewritten in the existing format (round trip checked first); 21 new keys present in all 15, placeholders match, every key found in the Kotlin sources by a script that mirrors `LocalizationTablesTest` | passes in that script; the JUnit test itself was **not run** |
| New Kotlin tests: `ToolRoutingTest` (rewritten), `UpdateCheckerTest`, `DsparkWiringTest`, `CompactionTest` + `AgentCompactionTest` (extended), `AgentThinkingLevelTest`, `ReasoningEffortTest` (extended), `NativeUiVariantsParseTest`, `NativeUiGuideTest`, `ChatListFilterTest` | written, **never compiled or run**; expected results were reasoned by hand. Checked by script instead: every Native UI example is valid JSON of its own type; the Native UI index is 870 characters; the summarizer budget arithmetic (Python port); the i18n tables (all 46 new keys in all 15, no key lost) |
| Smart tool routing (manage_tools), hidden tools, thinking levels, Native UI v2 and streaming, chat list search/filter, compaction rework, draft fix, Check for updates, DSpark settings/UI | **never compiled or run**; the Compose code was never drawn |
| DSpark with a real drafter, the speed guard thresholds, the expert-ready hook now being reachable (overlap actually on) | **not run**; see docs/dspark.md "Not verified" |
| Unverified, unchanged: the llama.cpp upgrade as a whole (NDK build, link, load, every model family), the NPU path, vision, tools with Inkling | not checked |

**Qwen4 (2026-12-05):** patches/0008 backports the Qwen4 changes of upstream llama.cpp 1.1.1 into the vendored tree (tokenizer pre-type `qwen4`,
PLE conv kernel shape, 35B.A3B type, dense-FFN branch, compact-reasoning parser). Verified: the three files compile on the host, the patch
dry-run applies. **Not verified: any load, tokenization or generation with a real Qwen4 GGUF.** Details and gaps in docs/QWEN4.md.

**First device observation (user screenshot, 2026-12-04, Inkling 2 Mini UD-Q3_K_XL, arch `inkling2_loop`, context 32000):** the model
loaded in 21.4 s with expert streaming on and "I/O-compute overlap: active". DSpark failed at load with a layer-bound message; that was a
bug in this snapshot's drafter validation and is fixed in the follow-up ZIP (host-compiled and unit-tested only; not yet run on the device).

Fixes found by reading source in this pass: the expert-ready hook was not registered in the CPU backend's proc-address table (the
engine's lookup returned null; the stable build has the same gap); the chat parser's generation prompt was not tokenized.
Details in CHANGELOG.md.

---

## Current source snapshot: 0.7.1 (`versionCode` 21): the 0.7.0 engine plus Inkling 2 Mini support and reasoning effort

The 0.7.0 engine (upstream BigMoeOnEdge 0.39.0 streaming/I/O stack) is kept. Inkling 2 Mini support was ported into the
vendored llama.cpp and the app (`patches/0007-inkling2-looped-moe-and-vision.patch`, `docs/INKLING_2_MINI.md`). **It has
been compile-checked on a host only: not built with the NDK, not loaded, not run.**

| Check | Result |
|---|---|
| Every changed/new llama.cpp, mtmd and engine source (`g++ -std=c++17 -fsyntax-only`, vendored headers) | 0 errors |
| Patched Jinja engine on Inkling's real template (tools, tool call round trip, image, effort none/high) | renders as expected; the original engine fails on `sort_keys` |
| `core/tests/tensor_names_test.cpp` (slot-to-stored-layer map, 9 new checks) | passes on the host |
| `bash ./verify-requested-features.sh` | 25 passed, 2 failed; the same 2 fail on the unmodified ZIP (stale "Custom settings" / "Glass" patterns) |
| Planner arithmetic for the looped-model tests | mirrored in a script; matches the test expectations |
| Kotlin edits | bracket-balance check only |
| First device run (reported by the user): model loaded, abort in the first decode; cause found in source and fixed (unexpanded logits) | the fix itself is not re-tested on a device |
| Device reports (from the app's owner): both Inkling 2 Mini GGUF layouts load and generate text after the two fixes | not independently checked; vision, tools, effort levels untested |
| Reasoning effort control (chat bar, `effort` think-control mode, JNI/session/settings plumbing) | native files syntax-checked, new Kotlin tests not run |
| **DSpark speculation** | superseded by the experimental section above (wired in the experimental build only); the 0.7.1 stable source does not have it: needs a newer context layer (paired contexts, device state rows) than the vendored llama.cpp has; measured against upstream `9f57b445`, see docs/INKLING_2_MINI.md 1d |
| **llama.cpp upgrade to upstream `9f57b445`** (experimental, this snapshot only) | core sources and the changed llama.cpp files pass `g++ -fsyntax-only`; **no NDK build, link or run**; behaviour of every other model family on the new engine is unchecked |
| **Kotlin compile, JUnit tests, Gradle build** | **not run** (no Kotlin compiler or Gradle available) |

The pre-existing 0.6.5 checks below are kept for history.

---


## Current source snapshot: 0.6.5 (`versionCode` 19)

This ZIP contains the updated Android source. It is not a prebuilt APK. Version 0.6.5 collects everything done since
0.6.0 (see `CHANGELOG.md` and `docs/RELEASE_NOTES_0.6.5.md`). `versionCode` is 19 so a build of this release installs
over any of the intermediate test builds.

### Checks made while writing this source

| Check | Result |
|---|---|
| `bash ./verify-requested-features.sh` | 27 static integration checks passed (three stale source patterns were corrected in the script) |
| Host `g++ -fsyntax-only` | passed for `lfm3.cpp`, `lfm3vl.cpp`, `clip.cpp`, `mtmd.cpp`, `mtmd-image.cpp`, `llama-arch.cpp`, `llama-model.cpp`, `llama-quant.cpp`, `session.cpp`, `config.cpp`, `prefill_path.cpp` |
| LFM3 chat template | rendered correctly by the vendored Jinja engine (image placeholder, reasoning, tools, tool results, thinking on/off) |
| Kotlin edits | bracket-balance check |

The Gradle build, the unit tests, model loading (LFM3 / LFM3-VL, Flint), the NPU path, the database migration 4→5, the in-app browser and MCP against a real server are exercised by building and running the app on a device.
