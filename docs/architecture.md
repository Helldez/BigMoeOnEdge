# Architecture

BigMoeOnEdge is a small ports-and-adapters engine that sits **on top of** llama.cpp's
public API. Its guiding constraint: drive streaming through the public API so upstream
updates cost a submodule pointer bump and nothing else. The serial streamer holds to this
against stock upstream; the one exception is the optional `--overlap` feature, which carries
a single ~25-line hook on a fork branch with an explicit sunset (see below and
[seam.md § 3](seam.md)).

## Layers

```
frontend/       what every front-end does the same way: user_dirs (the per-user data, config and
                home folders, and the folder each model's measurements are kept in), so what one measured is
                the others', and backend_env (what the compute backends read from their environment,
                one table set before any loads). The CLI and server also share backend_start,
                which checks modules in a child and remembers each result in the data folder, and
                installed_packs (the backend packs the app installed, loaded by both)
cli/            bmoe-cli: main.cpp runs a command line and reports the run, over the bmoe_cli_lib
                library (cli.h): cli_args (the flags, the parameter table's and its own, and the
                usage), cli_env (the engine's env overrides, the only place they are read),
                cli_session (the BMOE_* line protocol and --session, its requests read as JSON),
                cli_ppl (--ppl), cli_plan (--auto and the plan it explains)
server/         bmoe-server: the application framework every UI speaks to (docs/application-framework.md),
                and the engine behind the desktop web UI (docs/server-api.md)
                openai_chat (the chat protocol), anthropic_messages and openai_responses (the
                agent protocols, over agent_protocol's append-only stream), llama_compat (llama.cpp
                server's timings, prompt progress, metrics and tokenizer routes, as a wire format),
                text_completion (/completion and /v1/completions: a raw prompt in llama-server's and
                OpenAI's shapes), image_part (an image as
                a protocol carries it, inline, to the engine's ChatImage), turn_queue,
                server_seams (what a test puts in place of the engine and the planner),
                settings_store, event_bus, json_util, text_util and fs_util (string and file helpers),
                adapter_util (what the protocol adapters read the same way: a string field, a
                tool_choice), param_keys (the parameter keys the server names, written once),
                model_files (which gguf names make one model, the one-level folder scan, and what a
                file is for by its header: model, projector, LoRA adapter, draft; and which go together), hf_cache (the Hugging Face
                cache's layout: where its models are and where its links may lead), plan_view (the plan as the Wizard draws it, every word included, and a tried change's effects in words),
                device_pictures (which picture shows a device: rules read from catalog/devices.json),
                run_log (the last runs, expected against measured, kept in the data folder), load_notice (the last load
                that did not open the model, a failure or one that ended the process), download_policy (which download failures
                are retried and when, what a resume needs on disk, where a .part may be deleted,
                what a catalog file's name, URL and digest may be, the protocols curl may use),
                sha256 (the digest a finished download is checked against),
                url_entry (which direct gguf links are taken and the catalog entry they become),
                model_delete (which files deleting a listed model removes, inside the models folder),
                the agent's rules (docs/agent.md): agent_tools (path confinement, the read-only
                command classifier, diffs, globs, the workspace tools that read, edits), agent_skills,
                agent_schedule (a task's next run), agent_store (conversations, workspaces, tasks,
                providers and their keys, on disk), provider_protocol (an OpenAI-compatible
                service's request and streamed answer), connect (Connect and Disconnect: a coding
                agent's own keys in its settings, edited in place by config_edit and given back,
                and the catalog's coding agents), connect_command (`bmoe-server connect`),
                json_rpc (the JSON-RPC line wire the Agent Client Protocol and MCP speak, over a
                transport a test replaces), mcp (the
                MCP servers: config, lazy start, their tools and calls),
                feed (the signed release feed: Ed25519 over Monocypher, its shape held to its rules),
                backend_packs (which packs apply, where installed ones live, which archives may be
                unpacked), update_service (packs and updates downloaded, checked, put in place):
                pure policy (bmoe_server_core), with curl_fetch beside it, the system curl behind the
                HttpFetch port: the library's one adapter, there so its no-curl answer is tested
                engine_thread: the one thread every computation of the engine runs on (a backend
                may keep a worker team per calling thread, as ggml's OpenMP CPU backend does);
                engine_host: the one Session, loads, the turn line, over the HostedSession seam
                (hosted_session.h) its test drives with a scripted session; model_library: files, catalog,
                downloads; planner_adapter: /api/plan, a change tried against it (/api/plan/try), a
                model priced before download; storage_memo: the storage measurements an auto load takes again;
                hf_repo (a Hugging Face repository as a source of models, pure rules),
                model_discover (models found at the publishers catalog/sources.json names, kept
                and refreshed in the background: GET /api/discover),
                model_inspect (a model's gguf header read before download, against this machine),
                request_sampling (the sampling fields every protocol may carry, read once),
                decide_protocol (the decide request and answer at the server's edge, docs/decide.md),
                log_file (--log-file and its rotation), service_spec and service_manager (the
                server as a login service of the person's init system), cpu_thermal (the CPU temperature from the kernel's thermal zones);
                agent: the agent's runs (one thread each, approvals, stop, MCP tools) and its task
                scheduler, over EngineHost::chat or a provider; agent_external: a conversation
                another coding agent works, over ACP; agent_routes: its HTTP routes;
                access: who may reach the API (host, origin, key, content type, the local-only
                routes), pure and tested;
                platform: the only file with platform #ifs, a library of its own
                (bmoe_server_platform) the desktop app links too, with listen_port (the port the
                server takes, the fallback past ports in use, the port file a launcher reads, and
                run_captured, the one way a program is run for its output);
                server_options (the flags, one table, and the defaults the server starts from);
                api_paths (every route path, written once); app (the App the routes share: the
                engine host, the library, the settings; app_load its loads and plans); one file per
                group of routes (routes.h: system_routes, chat_routes, llama_routes, model_routes,
                plan_routes), answering through http_reply (JSON, errors, SSE and its keepalive);
                server_run: run(), the composition root; the whole is the bmoe_server library,
                main.cpp the process around it
desktop/        bmoe-desktop (docs/desktop-app.md): the native window over the system's web view
                (third_party/webview), bmoe-server as its child process (supervisor), the app's
                rules apart from any window (app_core: preferences, server arguments, bridge guard,
                update file), and os.h with one file per system (os_macos.mm, os_windows.cpp,
                os_linux.cpp): tray, notifications, folder dialog, close-to-tray, one instance
ui/             the web UI (Svelte + TypeScript); settings rendered from the parameter table
design/         the look, once: palettes.json, logo.json, fonts.json, mat.json and the font files;
                scripts/design.py writes every UI's palettes, mark, faces and mat from it (docs/design.md)
catalog/        models.json: the curated model catalog, as data; clients.json: the apps the server can
                serve and their settings (GET /api/connect); devices.json: the pictures a device is
                shown with, a drawing of its kind (ui/public/devices/)
skills/         the agent's bundled skills (SKILL.md each), staged beside bmoe-server
packaging/      the installers release-host builds from the staged app folder: macos/
                BigMoeOnEdge.app (bmoe-desktop its main executable) and its .dmg, windows/ the Inno
                Setup script of the per-user installer, linux/ the AppImage (bmoe-desktop its entry);
                packs.json, the backend packs as data, which scripts/make-feed.py writes into the
                release's signed feed.json
core/
  include/bmoe/ ports (interfaces) + config, pure policy, no llama.cpp dependency
    config.h        RunConfig + validate(), the umbrella over config/: sampling.h, moe_stream.h
                    (the expert streamer), spec.h (drafting), prefill_device.h, trial.h (the knobs a
                    load measures) and run_config.h (the run, the checks over it)
    params.h        the parameter table: every RunConfig tunable described once (flag, type,
                    bounds, help); the CLI parses from it, front-ends render settings from its JSON
    expert_source.h IExpertSource — the residency strategy port
    row_source.h    IRowSource - the row-gathered residency port
    expert_layout.h ExpertLayout: which tensors are the routed experts, read from the file's shapes
    metrics.h       TokenMetrics / RunSummary + IMetricsSink
    runtime.h       run() entry point
    session.h       Session: load once, then serve many prompts against the resident state
    chat.h          a conversation as a front-end hands it over: messages, tools, the calls made
    decide.h        a decision over a fixed set of choices from one prefill (decide.md)
    ngram_draft.h   prompt-lookup drafting, the --ngram draft source (ngram.md)
    route_trace.h, decode_trace.h, predict_stats.h
                    the analysis instruments: per-layer routing, what a token's time is made of,
                    expert-prediction accuracy (telemetry.md, expert-prediction.md)
    version.h       the engine's version string, so a benchmark file names its build
    run_error.h     RunError: why a request failed, as a kind every front-end decides on, and its
                    stable name, the `code` of the CLI protocol and the server API
    log.h           the log port: where the engine's diagnostics go (set_log_sink, a level). The
                    default sink writes `bmoe: <line>` to stderr as the engine always has; bmoe-server
                    also publishes each line as a `log` event. Protocol lines never pass through it
    hardware_profile.h, model_profile.h, placement.h
                    the planner's inputs: a machine, a model and llama.cpp's capacity placement as
                    facts, with no platform, vendor or architecture name in them
    planner.h, allocate.h, plan.h
                    the planning rules: (machine, model, request) -> a resolved RunConfig with the
                    reason for each knob; the cost model and the memory ledger; the plan as a value
    routing.h       a model's own routing as a value: the record a session keeps, its text form,
                    the LRU replay that gives the model's hit curve, and its hottest experts
    measured_knobs.h
                    the lossless knobs' verdicts as a value (what the first answer measured), their
                    text form, and the hardware fingerprint a verdict is kept against
    serving_side.h  which of two processors serves a request sooner, from each one's decode and
                    prompt rates on the model: one rule for the load that times both and the plans
                    made on what it recorded
    model_records.h a model's routing record and verdicts kept on disk between loads, by content
                    fingerprint, in a folder the front-end names: one store for every front-end
    probe.h         the adapters' entry points: what fills the two profiles
    auto_plan.h     probe_and_plan: the one probe-and-plan sequence every front-end calls, the
                    adapters in their order and then the rules; the options are what differs
  src/
    io/         platform_io — O_DIRECT reads and their per-file alignment, reserve/commit/evict VM,
                  offer/reclaim of discardable spans, the spin-wait pause: the OS and ISA branches
                  the streaming path needs. One header; the implementation is split by topic, each
                  file with its own platform branches: pio_file (descriptors, reads, direct
                  alignment), pio_vm (address space, discardable spans, residency), pio_memory
                  (machine and process memory figures, file mappings), pio_process (fault and CPU
                  counters, running a second copy of this executable), pio_cgroup (container
                  limits), pio_lock (locked and reclaim-exempt memory), over pio_internal.h
                file_reader — pooled positioned reader, per-consumer O_DIRECT
                mapping_release - releases the model file's mapping after load (--release-mmap)
                parallel_copy - memory copies spread across the plan's threads, landing exactly
                  where one memcpy would (the experts' host copy behind a device cache)
    moe/        discardable_entries — which cached experts are offered to the kernel to drop, and what a
                  lookup finds after a drop; pure policy over a SpanOps port (platform_io underneath)
                gguf_offsets (tensor → (shard, offset), split ggufs included), expert_layout,
                expert_stream_source (one reader per shard): its lifecycle (init, overlap hook,
                  stats, shutdown); expert_stream_io - the I/O lanes and both load paths;
                  expert_stream_spec - speculative reads and their integration; expert_cache - the
                  cache's budget, LRU/frequency order, eviction, pages and pins
                router_hook - the eval callback's dispatch, the capture, the arena's rows; its
                  policies in router_drop (drop, substitution), router_predict (prediction worker,
                  gate scores, ranking), router_route_ahead, router_trace (route trace, routing
                  record, compute trace), sharing router_hook_internal.h
                tensor_place - where a tensor's bytes live, asked of its buffer: the placement
                  questions, each under its own name
                cache_fill - reads a device expert cache's misses from the file straight into its
                  slots, where the host writes the device's memory in place (experimental)
                gate_gemv - the router-gate GEMV over float gates and over an int8 mirror, and the
                  timing of both that --gate-mirror auto reads
                stall_union - the wall time at least one thread was stalled, not the sum of stalls
                tensor_names - how llama.cpp's tensor and graph-node names, and the capacity
                  fitter's override patterns, are read: the one place (the planner's probes
                  included: token table, output head, MTP blocks), no regex, unit-tested
                dense_weights — non-expert weight policy + the residency sensor
                row_stream - row-gathered tables served from flash (see row-gathered-tables.md)
                device_arena - one or two layer slots on a prefill device, held for the session or
                  only during a prefill, filled from flash, whole layers or only the routed experts
                  (npu-prefill.md)
                weight_matmul - the matmul the probes and the arena build outside the model's
                  graph, with a unit scale for a type that keeps its scale outside its blocks
                  (FP8, NVFP4), which ggml refuses to multiply without one
                decide_probe - experimental per-decision expert usage and layer-exit answers (decide.md)
    engine/     session — composition + the generation loop (open/generate/close); open() and
                  generate() are short sequences of named steps (see "The generation loop").
                  session.cpp is the facade; Session::Impl and what open()'s steps share are in
                  session_impl.h; the steps are in session_load (load, read, hook, warm-up),
                  session_contexts (contexts and their fallbacks, draft, sampler), session_bind
                  (streamer binding, traces, run description), session_device (device cache, host
                  copy, prefill device), session_trials (knob trials, rates), session_open (open,
                  the answer check), session_eval (perplexity, decide, logprobs); a turn is
                  Session::Impl::Turn (session_turn.h) in turn_prompt, turn_decode and session_turn
                cache_brake - the expert cache's brake: halves the budget when the run stalls and
                  the cache's own pages are being taken back, and never grows it again (pressure.md)
                backend_sampler - on-device greedy sampling adapter over llama.cpp's public
                  backend sampler API (llama_set_sampler / llama_get_sampled_token_ith)
                context_fallback - what a refused context is asked for again with (a smaller device
                  cache, an unquantized V cache, a narrower graph), one remedy at a time
                image_probe - an encoded image's size from its header alone (mtmd's own reader),
                  so an image too large to decode is refused before any pixel is allocated
                kv_cache_type - the KV cache type to the ggml type llama.cpp's context takes
                prefill_device - moves layer weights and model state onto a device per graph
                prefill_path - the prefill device for one session: setup, placement, device decode
                compute_reservation - the one request that makes a context reserve its compute
                  buffers again, at its next decode
                device_answer - a model open on devices compared with the cores, once per model
                logit_agreement - the rule two sets of next-token rows are compared by
                runtime — the one-shot run() wrapper over a Session
                llama_log — what of llama.cpp's own log reaches stderr: DEBUG dropped unless
                  asked for, a requested cancel's decode errors demoted while it is in flight
                chat_messages — bmoe/chat.h to and from llama.cpp's chat types, in one place
                prompt_stream — the prompt as the KV sees it: tokens, with an image as a span of
                  placeholders over fewer positions than tokens (prefix reuse, cuts, positions)
                lora_adapter — a LoRA adapter loaded beside the model and applied to its contexts
                media_input — the one adapter over llama.cpp's projector library (mtmd): the
                  projector beside the model, images into chunks, an image's embeddings as batches
                chat_parse — reasoning-parser wiring (llama.cpp `common`, see seam.md)
                context_checkpoints — the cut-resistant part of the context state, copied at prompt
                  ends and restored when a chat turn diverges inside it (session.md)
                ngram_draft — the prompt-lookup draft source (see ngram_draft.h)
                draft_driver — a draft made by weights (the model's head, or a draft model in a
                  file of its own): what the file is, from its header, and the model, context and
                  llama.cpp speculative driver that follow from it (drafter.md)
                thinking_control — how "thinking off" is honoured, probed per model
                logits, prefill_support — log-softmax, batch filling and prefill attribution,
                  shared by generate / perplexity / decide
                knob_trial — the A/B of a lossless knob on the first answer: interleaved windows,
                  the median of per-round ratios, a margin to win (measured-planning.md, Step 2)
                decide/ — Session::decide() (see decide.md): pure policy over an IDecideBackend
                  port (prompt split, choice scoring, IPrefixCache), plus one llama.cpp adapter
    plan/       the hardware planner (hardware-planning.md). Two halves that must not mix:
                planner, allocate, plan - pure rules over the profiles; no I/O, no platform names.
                  planner is the order the rules run in; planning.h the state they share;
                  cost_model the prices they compare sides on; rule_* one file per rule family
                  (device_tier, expert_staging, layers_home, residency, graph_width, shared_device,
                  devices, ledger, prefill, cache, cache_warm, io_runtime, threads, draft_home, spec)
                backend_choice - which backend drives each card where two can (CUDA and Vulkan,
                  HIP and Vulkan), the faster measured; pure as the rules
                routing - the routing record's text form, the LRU replay over it, the hit curve
                  and the hottest experts (measured-planning.md, Step 1); pure as the rules
                measured_knobs - the knob verdicts' text form and the hardware fingerprint (Step 2)
                serving_side - the request weighing a device and the cores are ranked by, shared
                  by the load's answer check and the shared-device rule; pure as the rules
                model_records - ModelRecords: the routing record and verdicts per model on disk
                hardware_probe, model_probe, storage_probe, headroom_probe, bandwidth_probe,
                  layer_probe (one real layer of the model, its experts and its dense matrices, on
                  every backend: measured-planning.md, Step 3), gate_probe,
                  device_probe, placement_probe, isolated_probe (a device asked in a second
                  process, so a driver that ends it ends only that), native_memory_probe,
                  metal_memory_probe, opencl_memory_probe and memory_topology (whether a device
                  shares the host's memory, from its own API) - the adapters that
                  measure a machine and read a gguf; the only place in the planner where a platform
                  or llama.cpp may appear
                auto_plan - the composition of the two: the probes in the order a plan is
                  measured in, then plan_run(). With the adapters because it starts the backends;
                  it decides nothing, and bmoe-cli --auto and the server's /api/plan both call it.
                  replan() runs its planning half again on the same facts, which is what the
                  server plans a plan's other side with (the side a load opens when the one the
                  plan names does not)
    params.cpp  the parameter table (see params.h): built from its rows, searched, parsed into a
                  RunConfig and spelled back as flags
    params_rows_model, params_rows_streaming, params_rows_prefill, params_rows_lossy - the
                  table's rows, one function per section, appended in form order
    params_json the table as a settings form describes it, and a run's values (config_json)
    config.cpp  validate(): plain ranges read from the table's rows, then the rules that
                  relate knobs, one function per family
    log.cpp     the log port's default sink and level filter (see log.h)
    metrics/    csv_metrics_sink, route_trace_sink, decode_trace_sink; memory_snapshot (the
                  process's memory on each token's row, and diagnostics in the log that never move a
                  budget)
third_party/
  llama.cpp     upstream submodule; public-API consumer, plus the fork commits docs/seam.md lists
tests/          byte-identity gates
examples/android the Android app: bmoe-server from the APK as a child process, five screens over its API
examples/ios    app/: the iOS app, bmoe_server linked and run on a thread, five SwiftUI screens over
                its API; BmoeKit/: the app's client side (API, chat, downloads, metrics), a Swift
                package tested on the host; harness/: bmoe-cli compiled into an app
```

Dependencies point inward: adapters depend on the port headers, the CLI and the server compose
them. The server and the web UI meet only at the HTTP API; the UI knows no engine parameter by
name, it renders whatever `GET /api/params` describes.
The pure-policy code (`config.cpp`, `expert_layout.cpp`, `tensor_names.cpp`) compiles with no native
dependency, so a subset of the project builds and is testable before llama.cpp is
fetched.

## Why the streaming seam needs no fork

Streaming experts serially needs three things from the inference engine. All three are
already public in llama.cpp:

1. **A hook at routing time.** `llama_context_params.cb_eval` is called for every graph
   node. We ask for the routing nodes (`ffn_moe_topk-<il>`); ggml computes and
   synchronizes each alone, then calls us back with the selected expert ids materialized.
   The route trace and [cache-aware dropping](expert-dropping.md) additionally ask for each
   layer's `ffn_moe_weights*-<il>` chain — and dropping and
   [substitution](cache-aware-substitution.md) are the two paths that *write into* a graph
   tensor's contents (the weights, and the ids) rather than only rebinding `->data`. See
   [seam.md](seam.md).
2. **The expert tensor pointers.** During a one-token warm-up we scan each graph node's
   sources for tensors named `blk.<il>.ffn_{gate,up,down}_exps.weight` and record the
   live `ggml_tensor*`. We then rebind their `->data`.
3. **The file layout.** `gguf_get_tensor_offset` (public) gives each tensor's byte offset
   so we can `pread` individual expert slices.

Loading memory-mapped (`load_mode = LLAMA_LOAD_MODE_MMAP`) with `use_extra_bufts=false` keeps the
weights in their native gguf layout (a repacked buffer would break the rebind). That is a public model
parameter.

Because none of this touches llama.cpp internals, the serial streaming path runs against
the unmodified upstream repository. Contrast with approaches that patch the model files:
those must be rebased on every release. Here, `git submodule update --remote` and a rebuild
is the whole upgrade.

The one place we do carry an extension is the optional `--overlap` feature. Overlapping a
token's expert reads with its expert matmuls needs a per-expert wait point *inside* the CPU
MoE kernel, which no public API exposes, so the submodule pins a fork branch adding one
~25-line readiness hook on top of the upstream commit. It is zero-cost when unregistered,
the serial path still builds against stock upstream, and it is dropped the moment upstream
ships an equivalent callback. Details and the sunset condition are in
[seam.md § 3](seam.md).

See [seam.md](seam.md) for the exact callback contract and the ggml behaviour it relies
on.

## The generation loop

The composition root is `Session` (core/src/engine/session.cpp, its steps in the session_* and turn_* files beside it):

1. `open()` — load model (mmap on, repack off, experts on CPU); if streaming, read the
   expert layout off the file, install the router hook, do the capture warm-up, bind the expert
   source, clear the warm-up KV. Done **once** per model. It reads as its steps, in order —
   `load_model`, `read_model`, `build_hook`, `create_contexts`, `build_sampler`,
   `install_abort_callback`, `init_speculation`, `bind_streaming` (capture, offsets, dense
   weights, source init, release-mmap, traces), `open_prefill_device`, `arm_decode_traces`,
   `describe_run`, `warn_about_load` — each a method of the session's `Impl` that fails through
   one `Opening` context, so the order is visible in one screen and every early return is kept.
   `SessionConfig::stop` cancels weight loading through llama.cpp's public progress callback and
   is checked between opening stages. `engine/opening_stop.h` makes every placement, including
   a native fallback, borrow the same flag and discard a late success; it is tested without a model.
   In-flight driver calls, warm-ups and dense copies may finish before the next cooperative check.
2. `generate()` — prefill the prompt, then greedily decode `n_predict` tokens, reporting
   per-token metrics. Callable repeatedly; the expert cache stays warm between calls (see
   [session.md](session.md)). Cancellable mid-flight via the abort callback. One call is a
   `Turn` (the turn's state and what it may have to undo) run through `render_prompt`,
   `tokenize_prompt`, `reuse_kv_prefix`, `prefill`, `decode` (each step: `draft`,
   `verify_decode`, `accept`, `emit`), `trim_speculative_kv`, `summarize` and `finish`.
   `decide()` is the other way to use an open session: one prefill and no decode, reading which of
   a list of choices the model would answer (off unless the session is opened with it; see
   [decide.md](decide.md)).
3. Destructor — tear down in order: I/O pool, context, hook, model, backend.

`run()` (core/src/engine/runtime.cpp) is a thin one-shot wrapper — open, one generate, close —
so the gates and the interactive session share the same code path.

Greedy sampling makes the output a deterministic function of the graph — the property the
[byte-identity gates](../tests/moe_gates.cpp) assert. That holds with the lossy knobs off. Under
[`--drop-cold-experts`](expert-dropping.md) and
[`--expert-substitute`](cache-aware-substitution.md) the hook edits routing weights or ids from
live cache state, which is not in the graph, so output becomes a function of the graph *and* the
run's history.
