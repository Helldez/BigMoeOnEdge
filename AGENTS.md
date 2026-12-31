# Working on BigMoeOnEdge (agent guide)

Read this before making changes. It captures the invariants that keep this project clean.
It follows the [AGENTS.md](https://agents.md) convention, so any coding agent picks it up;
`CLAUDE.md` just points here.

## What this is

A ports-and-adapters engine that streams MoE experts from flash so >RAM models run on
device, built **on top of** llama.cpp's public API. The whole value proposition is that
we do not fork llama.cpp. See `docs/architecture.md` and `docs/seam.md`.

## Project map

- `core/include/bmoe/` — ports (interfaces) + config. Pure policy, no llama.cpp include.
- `core/src/io/` — `platform_io` (cross-platform O_DIRECT reads + reserve/commit/evict VM);
  `file_reader` (pooled positioned reader, per-consumer O_DIRECT — used by both the expert stream
  and the dense loader); `mapping_release` (hands the model file's mapping back after load).
- `core/src/moe/` — `gguf_offsets`, `expert_layout` (which tensors are the routed experts, from the
  file's shapes), `expert_stream_source`, `router_hook`, `gate_gemv` (route-ahead's gate GEMV, float
  and int8, and the timing that picks one);
  `dense_weights` (the non-expert weight policy: mmap / warm / anon, plus the residency sensor);
  `tensor_names` (the one place llama.cpp's tensor and node names are parsed: no ad-hoc sscanf or regex);
  `discardable_entries` (which cached experts are offered to the kernel to drop instead of swap: pure
  policy over a port, `platform_io` implements it).
- `core/src/engine/` — `Session`, the composition root: one `Session` loads the model, binds the
  streamer and runs every generation (`session.cpp` the facade, `session_impl.h` its state, its
  load and bind steps in `session_*.cpp`, a turn in `session_turn.h` / `turn_*.cpp`); `runtime.cpp` is the one-shot wrapper over it. Beside it:
  the prefill device and path, the whole-model check of a device's answers (`device_answer`), the chat
  template and parsers, and `decide/` (`docs/decide.md`).
- `core/src/plan/` — the hardware planner behind `--auto` (`docs/hardware-planning.md`). The rules
  (`planner`, `allocate`, `plan`) are pure functions over `hardware_profile.h` / `model_profile.h`
  and name no platform, vendor, device or architecture; the `*_probe` adapters are the only files
  that may. A rule that needs to know the platform is missing a fact: add the field, not the branch.
  `auto_plan` (`probe_and_plan`) runs the probes in their order and then the rules; every front-end
  plans through it rather than calling the probes itself. `routing` is the model's own routing
  record as a value (the LRU replay behind its hit curve, `docs/measured-planning.md`), and
  `measured_knobs` the verdicts the first answer measured for the lossless knobs; `serving_side` the
  one rule that ranks a device against the cores on a request, used by the load and the plan; `model_records`
  keeps both on disk, keyed by `model_fingerprint` (and a verdict by `hardware_fingerprint`), in the
  folder the front-end names. Every front-end names the same one (`frontend/user_dirs`), so `--auto`
  is one behaviour on the CLI, the server and the apps.
- `core/src/metrics/` — the metrics sinks (per-token CSV, routing and decode traces) and
  `memory_snapshot` (the process's memory per token; `docs/telemetry.md`).
- `core/include/bmoe/params.h` + `core/src/params.cpp` — the parameter table: every tunable of a
  `RunConfig`, described once (its rows in `params_rows_*.cpp`, its JSON in `params_json.cpp`).
  The CLI parses and documents its flags from it; front-ends render their settings from its JSON
  (`bmoe-cli --describe-params`).
- `frontend/`: what every front-end does the same way: `user_dirs` (the per-user data, config and
  home folders), `installed_packs` (the backend packs in the data folder, which the server installs and every
  front-end loads) and `backend_env` (the one table of what the compute backends read from their
  environment, set before any loads; `docs/backends.md`). A backend default is an entry there, measured, never an ad-hoc `setenv`.
- `cli/`: `bmoe-cli`; `cli_env.cpp` is the ONLY place engine environment overrides are read.
- `server/`: `bmoe-server`, the engine behind the desktop web UI (`docs/server-api.md`). A
  front-end like the CLI: HTTP, files and the platform live here, never in `core/`. `server_run.cpp`
  is its composition root: one `App` (`app.h`, loads in `app_load.cpp`) behind one route file per
  group (`routes.h`), its flags one table (`server_options.cpp`). The environment it reads: `PATH`
  (`platform.cpp`, to find the coding agents it may start and the init system's tool), and on POSIX
  the entries that name a person's data, config and home folders (`HOME`, `XDG_DATA_HOME`,
  `XDG_CONFIG_HOME`), and everywhere those that name the Hugging Face cache (`HF_HUB_CACHE`,
  `HF_HOME`, `XDG_CACHE_HOME`), read in `frontend/user_dirs.cpp` alone. Its only env writes are the backend
  defaults of `frontend/backend_env.cpp`, which the CLI applies too. The programs it starts (coding
  agents, MCP servers) inherit its environment as a whole, with the entries their configuration
  adds; that is passed through, never read.
  The init systems are the one other adapter (`service_manager.cpp`): which one answers is asked of
  the machine, and what it is handed is rendered by a pure function (`service_spec.cpp`). The agent (`docs/agent.md`) is the server's too: `agent*.{h,cpp}`,
  `provider_protocol`, `connect` (with `config_edit`, the in-place settings editor Connect writes
  through); its bundled skills are `skills/`.
- `ui/`: the web UI (Svelte + TypeScript). Settings are rendered from `GET /api/params`: never
  name an engine parameter in the UI. `design/`: the look (palettes, the mark, the faces, the mat) once;
  `scripts/design.py` writes every UI's files from it (`docs/design.md`): never hand-edit those. `catalog/models.json`: the model catalog, as data;
  `catalog/sources.json`: the publishers and rules the server discovers more models by, as data;
  `catalog/clients.json`: the apps the server can connect, as data.
- `third_party/llama.cpp` — the pinned submodule: upstream plus the commits on the fork branch hard
  rule 1 describes (`docs/seam.md`): the expert-ready hook `--overlap` needs, the Hexagon backend's
  weight writes and fused-output fix the NPU prefill's streamed slots need, the prefetch skipped for a
  model larger than memory (section 3d), and, since 0.51.0 and by decision, the experimental device
  expert cache with the RPC fix its gates need and a CUDA matrix-vector tuning (section 3c). Everything
  else builds against stock upstream. The backend entry points the engine asks for by name are spelled
  once, in `core/src/util/backend_procs.h`, and the `llama_contract` test holds the pin to them.
- `docs/decision-tree.md` + `scripts/decision-tree.py` — every decision the code makes, as a tree
  held to the code by `// dt:<id>` markers (hard rule 8).
- `tests/` — byte-identity gates. `examples/android/` — the Android app, a client of `bmoe-server`
  (shipped in the APK, run as a child process; no engine logic in Kotlin). `examples/ios/` — the iOS
  app (`app/`: `bmoe_server` run on a thread, since an app there may not start a process, and
  SwiftUI screens over its API; `BmoeKit/`: its client side, `swift test` on a Mac) and the
  harness (`harness/`: the CLI's `bmoe_cli_lib` compiled into an app). No engine logic in Swift.

## Build and test

```bash
git submodule update --init --recursive
scripts/build-host.sh
cd build && ctest --output-on-failure         # byte-identity gates (needs python3 + gguf)
```

Desktop app (Node 22.12+, the floor of `ui/package.json`'s `engines` and what CI pins):
`cd ui && npm ci && npm test && npm run build`, then the CMake build above stages
`ui/dist` and the catalog beside `build/bin/bmoe-server` (run it, open `http://127.0.0.1:8765/`).

Android CLI: `pwsh scripts/build-android.ps1` (needs the NDK), then build the APK in
`examples/android`.

## Hard rules

1. **Never patch llama.cpp in-tree.** Everything goes through the public eval-callback and
   public gguf/model APIs. If a change seems to need a llama.cpp edit, stop and discuss —
   the fallback is a commit on the fork branch on `Helldez/llama.cpp`, one per agreed change
   (`docs/seam.md` lists them), never an in-tree diff, and only after agreement. Upgrading llama.cpp must stay a submodule bump.
2. **Repack stays off.** The engine loads memory-mapped (`load_mode = LLAMA_LOAD_MODE_MMAP`) with
   `use_extra_bufts=false`. The streamer rebinds `tensor->data` to the native gguf layout;
   repacking breaks it. This is load-bearing, not a tunable.
3. **No env vars in the library.** `core/` never calls `getenv`. Config flows through
   `RunConfig`; the CLI resolves any env overrides before building it.
4. **No hardcoding.** A new tunable is a `RunConfig` field plus one row of the parameter table
   (`params_rows_*.cpp`: its flag, bounds from named constants, help); never a hand-written flag,
   usage line or UI control.
   There is no table of architectures: which tensors are the routed experts is read from the file
   (`expert_layout`: a block's 3-D weights indexed by the declared expert count), as are expert
   counts, strides and offsets. A new expert layout gets a byte-identity gate, never a row. No
   model-specific constants in the streaming path.
5. **Gates must pass before merge.** `bmoe_moe_gates` proves streamed == resident. If you
   touch the streamer, the seam, or bump the submodule, run them.
6. **Docs and changelog ship with the change.** Every PR updates `CHANGELOG.md` and the docs
   it invalidates, in the same PR — never as a later sweep. A release gets its own dated
   `## [X.Y.Z] - YYYY-MM-DD` section; nothing accumulates under `[Unreleased]`. Check in
   particular: the README benchmark tables and model list, the `docs/architecture.md` layer
   map, `docs/seam.md` when the llama.cpp boundary moves, `docs/telemetry.md` when CSV
   columns or the `BMOE_*` protocol change, `docs/roadmap.md` when a listed future item
   ships, and `examples/android/README.md` when the catalog, settings or build flow change.
   Docs that name a file the code no longer has are worse than no docs.
7. **Review exactly what is being published, every time.** This repo is public and every push
   is permanent record. Before any commit, push, PR or release: run `git status --short` and
   stage by explicit path only — never `git add -A` / `git add .`; untracked files in the
   working tree are not yours to publish. Logs, CSVs and bench evidence get a scan for
   identifying data (device model codes, local paths, addresses) before landing in `docs/`;
   phrase the test device generically. After a squash-merge, verify the landed tree
   (`git ls-tree`) before pushing anything else.
8. **The decision tree follows the code.** `docs/decision-tree.md` holds every branch the engine
   takes, from the front-ends to one MoE layer. Each node quotes its condition from the code, and a
   `// dt:<id>` marker sits on the line above it. A change that adds, removes or alters a branch
   updates its node and marker in the same PR. A PR states which nodes it touches:
   `scripts/decision-tree.py touched origin/main --mermaid`, pasted into the template's section.
   `scripts/decision-tree.py check` runs in CI and fails on any drift.

## Conventions

- **Commits:** Conventional Commits (`feat:`, `fix:`, `docs:`, `refactor:`, `test:`,
  `build:`, `ci:`, `chore:`). Author is **Helldez only** — do NOT add AI co-author or
  session trailers to commits.
- **Group commits.** One commit = one coherent change. Never a commit for a trivial
  tweak on its own — fold small fixes, doc touches and follow-ups into the change they
  belong to. If several small things accumulate, batch them into one commit.
- **Delete the branch when its PR closes** — merged or rejected, local and remote
  (`git branch -d`, `git push origin --delete`). A branch list should only show work in
  flight. Nothing is lost on a rejected PR: GitHub keeps its commits reachable from the
  closed PR itself.
- **Language:** all code, comments, docs, and commit messages in English.
- **Style:** `.clang-format` (LLVM base, 4-space, 120 col). CI checks with
  **clang-format 18**; match that version locally (`pip install clang-format==18.*`) or
  formatting that looks clean can still fail the check.
- Comments explain *why* / invariants, not *what*.
- **No milestone codenames** (M0…Mn) in docs — describe capabilities thematically.

## Releases

- **Release APKs come from CI, never from a local build.** The `release-apk` workflow runs
  when the tag is pushed: clean checkout of the tag, NDK build, signed with the stable
  key from repository secrets, assets attached to the release's draft. Do not hand-upload an APK.
- **A release is a draft until it is whole; a person drafts and publishes it.** The tag starts
  `release-apk` and `release-host`, which attach everything at the end to the draft; the release is
  published by hand once every asset is on it. No workflow creates or publishes one. Before tagging a
  release that moves llama.cpp, `scripts/gpu-cache-check.sh` must find the GPU modules cached, or the
  release waits hours for them. Steps: `docs/releasing.md`.
- **Every released feature bumps the app version**: `versionCode` + `versionName` in the
  Android app's Gradle config, in the same PR as the change being released, matching the tag.
  The engine's own version (`project(... VERSION ...)` in the top-level `CMakeLists.txt`) moves
  with it. `scripts/check-version.sh` compares the three with the changelog; CI runs it on every
  PR and both release workflows run it against the tag before building.
- **Release title is the bare version** — `vX.Y.Z`, no description after it.
- **Validate on device before releasing.** The host gates prove correctness, not speed or
  app behaviour; a release that changes the engine or the app gets a run on a real phone
  first.

## Where numbers come from

Benchmark figures in the docs are measured (12 GB / UFS 4.x test phone,
Qwen3-30B-A3B-Q4_K_M and friends). Don't invent or round them silently; if you re-measure,
update `docs/benchmark-method.md` and the README table together. Phrase the test device
generically in anything public.
