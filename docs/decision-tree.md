# Decision tree

Every choice the engine makes, from the command line to one MoE layer of one token, as a tree
held to the code. Each node is one branch in the source: its condition is copied from the code,
and a `// dt:<id>` marker sits on the line above it. `scripts/decision-tree.py check` (run in CI)
fails when a node and the code drift apart, so this page cannot describe a branch the code no
longer has.

Use it on every issue and every PR: name the nodes the change touches, and show them.
`scripts/decision-tree.py touched` does that from the diff.

## Reading it

- Six phases, in the order a run meets them. The phases are `cli` (the `bmoe-cli` front-end),
  `srv` (the `bmoe-server` front-end), `plan` (the `--auto` planner), `open` (loading a model),
  `req` (one request) and `tok` (one token, one MoE layer, inside the eval callback and the
  streamer).
- A node: `#### \`id\` — title`, then
  - `parent`, the node it hangs from;
  - `when`, the parent's branch that leads here (the label on the graph's edge);
  - `code`, the file holding its marker, and the function;
  - `condition`, what the code tests, copied verbatim (one line per expression when a node
    names more than one, all within a few lines of the marker);
  - then what each outcome does, and what drives it.
- The graphs are generated from the nodes (`scripts/decision-tree.py render`); never edit them
  by hand.
- `scripts/decision-tree.py tree [id]` prints the tree, or one subtree, as text.

## What is a node

A node is a branch that changes **what runs or what is chosen**: a path taken, a value picked,
a fallback, a mode. Two kinds of branch are not nodes:

- **Checks that only refuse input.** Their only effect is an error message.
  `validate()` (`core/src/config.cpp`) is one node, `cfg.validate`, and so is each request
  parser. The list of refused combinations is in the code and in [settings.md](settings.md).
- **Branches that only log, trace or format output.** Metrics rows, `--plan-explain` text,
  notes in a plan's decisions. Those are covered by [telemetry.md](telemetry.md).

A range guard on its own (`il < 0 || il >= n_layer_`) is not a node either. When a guard sits
at the top of a function that is a node, it is part of that node's outcomes.

## Keeping it true

The tree is part of the code, under the same rule as the docs (AGENTS.md, hard rule 6):

1. **A change that adds, removes or alters a branch updates its node in the same PR.** That
   means the node's text, its `condition` line and its marker. A new branch gets a new node and
   a marker. A removed branch loses both.
2. **A marker moves with its branch.** It always sits on the line directly above the condition
   it names: on a refactor, carry it along.
3. **Run `python3 scripts/decision-tree.py check`** before pushing. It fails when:
   - a node has no marker;
   - a marker has no node;
   - a marker is not in the file the node names;
   - a node's condition is not within 14 lines below its marker;
   - the graphs are stale (run `render`).

   CI runs it on every PR.
4. **Put the touched nodes in the PR.**
   - Run `python3 scripts/decision-tree.py touched origin/main --mermaid`.
   - Paste its output under "Decision tree" in the PR template: the nodes, their path from the
     root, and the graph with them marked.
   - Code it reports "outside every node" is a branch the tree does not have yet, or code that
     decides nothing. Say which in the PR.
5. **IDs are stable.** Rename a node only when its meaning changes, since issues and PRs quote
   the IDs. A node that moves to another file keeps its ID; its `code` line changes.

## The phases

```mermaid
flowchart LR
    cli["cli<br/>bmoe-cli: flags, env, --auto, entry point"]
    srv["srv<br/>bmoe-server: settings layers, load, requests"]
    plan["plan<br/>--auto: probes, then the rules"]
    open["open<br/>Session::open: load, bind, devices"]
    req["req<br/>Session::generate: prompt, prefill, decode"]
    tok["tok<br/>eval callback + streamer, per MoE layer"]
    cli --> plan
    srv --> plan
    cli --> open
    srv --> open
    plan -->|RunConfig| open
    open --> req
    req --> tok
```

`cfg.validate` is the gate between a front-end and `open`. Both front-ends call it:
`run()` and `EngineHost::load` validate, but `Session::open` itself does not.

#### `cfg.validate` — Refuse a configuration that does not combine
- parent: —
- code: `core/src/config.cpp` · `validate`
- condition: `if (cfg.fallback) {`
- Every check in `validate()` is an early `return fail(...)`: the run does not start, and nothing
  else changes. Several `open` branches are safe only because of these refusals. For instance:
  - the answer check (`open.answer-check`) needs `n_gpu_layers > 0` with streaming off, and no
    host buffer or prefill device (a device cache is checked once armed, `open.answer-check-cache`);
  - `expert_host_buffer` needs a device cache with streaming off;
  - a prefill device needs `n_gpu_layers == 0` and no row streaming.

#### `cfg.graph-width` — The graph width a configuration asks for
- parent: —
- code: `core/include/bmoe/config/run_config.h` · `graph_width`
- condition: `int w = n_ubatch > 0 ? n_ubatch : ubatch_auto_max;`
- condition: `if (n_ubatch <= 0 && w < graph_width_floor()) w = graph_width_floor();`
- An `n_ubatch` that was set is the width. Unset, the width is `ubatch_auto_max` (8192).
- An image model's floor is `graph_width_floor()`: `image_max_tokens`, capped at `n_ctx`. It raises
  the default but never a width the caller set.
- The result is capped at `n_ctx`. `session_config_from` (`core/src/engine/runtime.cpp`) makes it
  the session's `n_ubatch`, and makes `n_batch = n_ctx`.

#### `cfg.prompt-device` — One device named for both phases is one placement
- parent: —
- code: `core/src/config.cpp` · `settle_prompt_device`
- condition: `if (cfg.prefill.enabled() && cfg.n_gpu_layers != 0 && cfg.device_split.size() == 1 &&`
- The prompt device holds every placed layer → no prompt device: the layers read the prompt where they
  are. Anything else is left for `validate()`, which refuses a prompt device beside placed layers.
- The planner runs it on the plan it hands over, the server on what a load opens and on what it judges.

#### `cfg.wide-matmuls` — May llama.cpp move a wide host matmul to a device?
- parent: —
- code: `core/src/config.cpp` · `offloads_wide_matmuls`
- condition: `if (prefill_device) return false;`
- condition: `if (moe.enabled && moe.overlap && n_gpu_layers != 0) return false;`
- condition: `if (moe.enabled && n_gpu_layers == 0) return false;`
- false → the context is created with `op_offload = false` (`open.ctx.op-offload`). This happens with
  a prefill device of ours, with overlap streaming next to device layers, or with streaming on
  the CPU alone.
- true → llama.cpp's own op offload stays on. The planner reads this rule too
  (`plan.overlap.prompts`).

## cli — bmoe-cli

`cli/main.cpp`, `main`, over `cli/cli_*.cpp`. The flags are parsed first (`parse_args`): a typed
table parameter becomes a pin.
Front-end flags (`--auto`, `--plan`, `--probe*`, `--session`, `--ppl*`, traces) only set locals.

<!-- dt:graph cli -->
```mermaid
flowchart TD
    cli_switch_exclusive["<b>cli.switch-exclusive</b><br/>Two switches of one parameter"]
    cli_env["<b>cli.env</b><br/>An environment override, unless a flag said it"]
    cli_cache_auto["<b>cli.cache-auto</b><br/>Streaming with no cache given sizes the cache itself"]
    cli_auto["<b>cli.auto</b><br/>Plan the run (--auto, --plan, --probe*)"]
    cli_auto_isolated["<b>cli.auto.isolated</b><br/>Probe each device in a child process"]
    cli_auto_records["<b>cli.auto.records</b><br/>What an earlier run of this model left"]
    cli_auto_prefill_unconfirmed["<b>cli.auto.prefill-unconfirmed</b><br/>Mark a planned prefill device unconfirmed"]
    cli_auto_plan_only["<b>cli.auto.plan-only</b><br/>--plan / --probe: print the plan and stop"]
    cli_dispatch_session["<b>cli.dispatch.session</b><br/>--session: a resident session driven by JSON lines"]
    cli_session_error["<b>cli.session.error</b><br/>A failed turn in a session"]
    cli_session_keep["<b>cli.session.keep</b><br/>Keep the routing record and the verdicts as they grow"]
    cli_dispatch_ppl["<b>cli.dispatch.ppl</b><br/>--ppl / --ppl-list: score a text"]
    cli_auto -->|"planning"| cli_auto_isolated
    cli_auto -->|"planning"| cli_auto_records
    cli_auto -->|"planned"| cli_auto_prefill_unconfirmed
    cli_auto -->|"planned"| cli_auto_plan_only
    cli_dispatch_session -->|"each turn"| cli_session_error
    cli_dispatch_session -->|"each turn"| cli_session_keep
    cli_switch_exclusive -.-> cli_env
    cli_env -.-> cli_cache_auto
    cli_cache_auto -.-> cli_auto
    cli_auto -.-> cli_dispatch_session
    cli_dispatch_session -.-> cli_dispatch_ppl
```
<!-- /dt:graph -->

#### `cli.switch-exclusive` — Two switches of one parameter
- parent: —
- code: `cli/cli_args.cpp` · `parse_args`
- condition: `if (r.via_switch && r.param->exclusive_switches) {`
- The `spec` parameter only, through `--mtp` and `--ngram`. Giving both is an error (exit 2), not a
  precedence. `bmoe-server` has no such check: the last switch wins there.

#### `cli.env` — An environment override, unless a flag said it
- parent: —
- code: `cli/cli_env.cpp` · `apply_env_overrides`
- condition: `if (o.seen.count(e.key) || !v || !*v) continue;`
- The variables are the `k_env_overrides` table: `BMOE_CACHE_MB`, `BMOE_IO_THREADS`, `BMOE_OVERLAP`,
  `BMOE_PREFETCH`, `BMOE_N_EXPERT_USED`, `BMOE_PREDICT_LOG`, `BMOE_PREDICT_PREFETCH` and
  `BMOE_PROGRESS`, each read once.
- A typed flag wins, and an unset or empty variable is skipped.
- Otherwise the value is set through the parameter's own row. A boolean is read as "any non-zero
  integer is on". A value that does not parse is a warning, and the default stays.
- This is the only `getenv` of engine settings in the project (AGENTS.md, hard rule 3).

#### `cli.cache-auto` — Streaming with no cache given sizes the cache itself
- parent: —
- code: `cli/main.cpp` · `main`
- condition: `if (cfg.moe.enabled && !cfg.moe.cache_auto && !seen.count("cache-mb") && !env.defined.count("cache-mb"))`
- yes → `cache_auto = true`. The streamer sizes its cache at load (`open.stream.cache-auto`).
- no → the cache the caller gave, an explicit 0 included.
- A set-but-empty `BMOE_CACHE_MB` is skipped by `cli.env` but still blocks this default. Streaming
  then runs with no cache.

#### `cli.auto` — Plan the run (`--auto`, `--plan`, `--probe*`)
- parent: —
- code: `cli/main.cpp` · `main`
- condition: `if (o.auto_plan && !cfg.model_path.empty()) {`
- yes → the plan's pins are every typed key, plus every env variable that is set (even one that did
  not parse). The run then goes through `probe_and_plan` (`plan.*`), and `cfg = plan.config`
  replaces the whole configuration (`run_auto_plan`, `cli/cli_plan.cpp`).
- no → the flags as given. `--auto` without `-m` plans nothing, silently.

#### `cli.auto.isolated` — Probe each device in a child process
- parent: `cli.auto`
- when: planning
- code: `cli/cli_plan.cpp` · `run_auto_plan`
- condition: `if (o.isolated_probes) {`
- yes (default) → a device is probed by `bmoe-cli -m <model> --probe-device <dev>`, so a driver
  crash costs the child, not the run.
- no (`--no-isolated-probes`) → probed in this process.

#### `cli.auto.records` — What an earlier run of this model left
- parent: `cli.auto`
- when: planning
- code: `cli/cli_plan.cpp` · `run_auto_plan`
- condition: `if (routing.load(kept)) opt.routing = &kept;`
- condition: `if (routing.load_knobs(knobs_kept)) opt.knobs = &knobs_kept;`
- Each record is kept per model fingerprint, in `<data>/routing` (or `--routing-dir`). When it
  loads:
  - the routing record gives the cache its measured hit curve (`plan.facts.routing`);
  - the knob verdicts (`plan.facts.knobs`) come with it.
- `measure_knobs` is on whenever a place to keep the records exists.

#### `cli.auto.prefill-unconfirmed` — Mark a planned prefill device unconfirmed
- parent: `cli.auto`
- when: planned
- code: `cli/cli_plan.cpp` · `run_auto_plan`
- condition: `if (!o.plan_only && !cfg.prefill.device.empty()) {`
- yes → this model's knob record says "armed, unconfirmed" before the session opens.
  `open.prefill-record` replaces the word. A run that dies first leaves it, and after two of those
  the planner stops arming the device (`plan.prefill.survey`).

#### `cli.auto.plan-only` — `--plan` / `--probe`: print the plan and stop
- parent: `cli.auto`
- when: planned
- code: `cli/cli_plan.cpp` · `run_auto_plan`
- condition: `if (o.plan_only) return 0;`

#### `cli.dispatch.session` — `--session`: a resident session driven by JSON lines
- parent: —
- code: `cli/main.cpp` · `main`
- condition: `if (o.session_mode) return run_session_loop(cfg, sinks, routing);`
- yes → `run_session_loop`: one `Session::open`, then one `generate`, `decide` or `cancel` per
  stdin line. This beats `--ppl` and `-p`.

#### `cli.session.error` — A failed turn in a session
- parent: `cli.dispatch.session`
- when: each turn
- code: `cli/cli_session.cpp` · `run_session_loop`
- condition: `if (!recoverable) {`
- `recoverable` comes from `run_error_recoverable(kind)`.
- A recoverable failure (a bad request, a full context) → the session goes on.
- Any other failure → the loop ends with exit code 1.

#### `cli.session.keep` — Keep the routing record and the verdicts as they grow
- parent: `cli.dispatch.session`
- when: each turn
- code: `cli/cli_session.cpp` · `run_session_loop`
- condition: `if (routing.kept()) {`
- The routing record is written whenever it grew, and the knob record whenever it gained a
  verdict. Either way, a session ended any way at all has kept what it measured.

#### `cli.dispatch.ppl` — `--ppl` / `--ppl-list`: score a text
- parent: —
- code: `cli/main.cpp` · `main`
- condition: `if (!o.ppl_path.empty() || !o.ppl_list.empty()) return run_ppl(o, sinks);`
- yes → opens one session and runs `Session::perplexity` per file (`req.ppl`; `cli/cli_ppl.cpp`).
- no → a one-shot generation: `run(cfg, outs)`, which validates, opens and generates. The routing
  record and the knob verdicts are then kept.

## srv — bmoe-server

`server/`. A configuration is built in layers, the later layer winning:

1. `server_defaults()`;
2. the plan;
3. the person's settings (`settings.json`);
4. the launch flags.

A model is loaded by `load_current_locked`. A request then runs on the session that is open.

<!-- dt:graph srv -->
```mermaid
flowchart TD
    srv_start_waiting["<b>srv.start.waiting</b><br/>The server reports startup progress before serving the app"]
    srv_defaults_overlap["<b>srv.defaults.overlap</b><br/>The server's default overlap is what the backend can do"]
    srv_layers["<b>srv.layers</b><br/>Settings layers: defaults #lt; plan #lt; person #lt; launch"]
    srv_api_think["<b>srv.api-think</b><br/>An API client thinks unless the operator said otherwise"]
    srv_config_unmet["<b>srv.config.unmet</b><br/>Which settings the plan could not follow"]
    srv_config_unmet_file["<b>srv.config.unmet-file</b><br/>A file named for another model is said to be unused"]
    srv_forget_missing["<b>srv.forget-missing</b><br/>A saved model that is gone is forgotten"]
    srv_autoload["<b>srv.autoload</b><br/>Load at start"]
    srv_backend_lost["<b>srv.backend-lost</b><br/>A compute backend lost its device: end the server?"]
    srv_config_paths["<b>srv.config.paths</b><br/>Paths that write are launch-only"]
    srv_load_given["<b>srv.load.given</b><br/>A run loaded again opens on its own plan"]
    srv_load_auto["<b>srv.load.auto</b><br/>Plan before loading"]
    srv_load_projector["<b>srv.load.projector</b><br/>A vision model plans with its projector"]
    srv_load_lora["<b>srv.load.lora</b><br/>A LoRA adapter is used with the model it was made for"]
    srv_load_companion_named["<b>srv.load.companion-named</b><br/>The file named where it fits, else the one found"]
    srv_load_companion["<b>srv.load.companion</b><br/>Which file of the folder is used unasked"]
    srv_load_draft_file["<b>srv.load.draft-file</b><br/>A draft file is used only by the source that reads it"]
    srv_load_draft_file_kept["<b>srv.load.draft-file-kept</b><br/>The file named, else the one beside the model"]
    srv_load_draft_file_other["<b>srv.load.draft-file-other</b><br/>Another model's draft file: the model runs without it"]
    srv_load_moot_trial["<b>srv.load.moot-trial</b><br/>A measurement the person's settings rule out is given up"]
    srv_load_plan_ok["<b>srv.load.plan-ok</b><br/>The plan replaces the plan layer"]
    srv_load_other_side["<b>srv.load.other-side</b><br/>A plan that names a side gets its other side"]
    srv_plan_other_same["<b>srv.plan.other-same</b><br/>The re-plan chose the same side: no fallback"]
    srv_load_streamable["<b>srv.load.streamable</b><br/>A dense model loads mapped unless streaming is pinned"]
    srv_load_warm_lists["<b>srv.load.warm-lists</b><br/>The plan's device-cache warm list goes with the load it opens"]
    srv_load_warm_unlisted["<b>srv.load.warm-unlisted</b><br/>A device warm with no list to read says so"]
    srv_load_fallback["<b>srv.load.fallback</b><br/>Give the answer check a configuration to fall back to"]
    srv_load_prefill_unconfirmed["<b>srv.load.prefill-unconfirmed</b><br/>Mark a planned prefill device unconfirmed"]
    srv_load_with_other["<b>srv.load.with-other</b><br/>Load, with the other side as a fallback"]
    srv_loader_fallback["<b>srv.loader.fallback</b><br/>The plan's side would not open: open the other side"]
    srv_loader_taken["<b>srv.loader.taken</b><br/>Count the side that would not open"]
    srv_request_model["<b>srv.request.model</b><br/>A request with no model loaded"]
    srv_chat_window["<b>srv.chat.window</b><br/>A local human conversation may trim its model history"]
    srv_chat_window_size["<b>srv.chat.window-size</b><br/>Restore history when the serving context grows"]
    srv_chat_error["<b>srv.chat.error</b><br/>A failed turn: keep the session or drop it"]
    srv_request_budget["<b>srv.request.budget</b><br/>A request's answer budget"]
    srv_request_think["<b>srv.request.think</b><br/>A chat request's thinking switch"]
    srv_request_thinking_summary["<b>srv.request.thinking-summary</b><br/>Report the reasoning budget fallback"]
    srv_request_thinking_notice["<b>srv.request.thinking-notice</b><br/>Explain the fallback once per conversation"]
    srv_request_sampling["<b>srv.request.sampling</b><br/>A request's own sampling, when it sends any"]
    srv_stream_closed["<b>srv.stream.closed</b><br/>A streamed turn's connection reads closed: a keep-alive at once"]
    srv_watch_closed["<b>srv.watch.closed</b><br/>A turn without a stream: its connection reads closed, its stop goes up"]
    srv_plan_admit["<b>srv.plan.admit</b><br/>Admit one measurement before announcing it"]
    srv_plan_end_current["<b>srv.plan.end-current</b><br/>An old scope cannot end a newer measurement"]
    srv_plan_accept["<b>srv.plan.accept</b><br/>Accept only a current, unstopped result"]
    srv_plan_scope["<b>srv.plan.scope</b><br/>End every admitted HTTP planning scope"]
    srv_plan_stopped["<b>srv.plan.stopped</b><br/>Do not render a cancelled probe as an applicable plan"]
    srv_plan_measure_admitted["<b>srv.plan.measure-admitted</b><br/>A standalone measurement gets its own job"]
    srv_plan_cache["<b>srv.plan.cache</b><br/>Cache only a successful accepted measurement"]
    srv_plan_measure_current["<b>srv.plan.measure-current</b><br/>A stopped standalone measurement is not cached"]
    srv_load_plan_admitted["<b>srv.load.plan-admitted</b><br/>An auto-load requires an admitted measurement"]
    srv_load_plan_stopped["<b>srv.load.plan-stopped</b><br/>A cancelled measurement does not continue the auto-load"]
    srv_load_stopped_code["<b>srv.load.stopped-code</b><br/>A stopped load answers with its own code"]
    srv_load_plan_current["<b>srv.load.plan-current</b><br/>Reject late plan results before applying them"]
    srv_load_record_current["<b>srv.load.record-current</b><br/>Record a planned load's start only for a current job"]
    srv_load_handoff["<b>srv.load.handoff</b><br/>A plan's loader cannot revive a cancelled or obsolete job"]
    srv_load_admit["<b>srv.load.admit</b><br/>A standalone load starts fresh, not an active measurement"]
    srv_load_previous["<b>srv.load.previous</b><br/>Stop the old turn without cancelling the new load"]
    srv_loader_open_current["<b>srv.loader.open-current</b><br/>A stopped job does not start another open"]
    srv_loader_accept_fallback["<b>srv.loader.accept-fallback</b><br/>A late successful fallback cannot commit side effects"]
    srv_loader_stopped["<b>srv.loader.stopped</b><br/>A stopped load ends empty, not in error"]
    srv_plan_end_watch["<b>srv.plan.end-watch</b><br/>A measurement no load took over ends its load as stopped"]
    srv_load_notice_end["<b>srv.load-notice.end</b><br/>How a load ended becomes the last-load notice"]
    srv_load_notice_recover["<b>srv.load-notice.recover</b><br/>A load the last process never saw end is one that ended it"]
    srv_runs_plan_kept["<b>srv.runs.plan-kept</b><br/>A run keeps the plan it opens on"]
    srv_runs_measured_write["<b>srv.runs.measured-write</b><br/>What a run measured is written a few times a run, not a turn's"]
    srv_runs_load_launch_model["<b>srv.runs.load-launch-model</b><br/>A run cannot replace the model the server was launched with"]
    srv_runs_load_settable["<b>srv.runs.load-settable</b><br/>A run sets back only what a person may set"]
    srv_runs_load_stopped["<b>srv.runs.load-stopped</b><br/>A run's load stopped meanwhile answers with its own code"]
    srv_cancel_job["<b>srv.cancel.job</b><br/>Cancellation reaches work that has no session yet"]
    srv_layers -->|"API requests"| srv_api_think
    srv_config_unmet --> srv_config_unmet_file
    srv_load_auto -->|"planning, and again as the load opens"| srv_load_projector
    srv_load_auto -->|"planning, and again as the load opens"| srv_load_lora
    srv_load_projector -->|"a file was named"| srv_load_companion_named
    srv_load_projector -->|"none named, or it does not fit"| srv_load_companion
    srv_load_auto -->|"planning, and again as the load opens"| srv_load_draft_file
    srv_load_draft_file -->|"a draft file is used"| srv_load_draft_file_kept
    srv_load_draft_file_kept -->|"the file named was left out and none found"| srv_load_draft_file_other
    srv_load_auto -->|"the load opens, or the settings are checked"| srv_load_moot_trial
    srv_load_auto -->|"planned"| srv_load_plan_ok
    srv_load_plan_ok -->|"ok"| srv_load_other_side
    srv_load_other_side -->|"names a side"| srv_plan_other_same
    srv_load_with_other -->|"other side"| srv_loader_fallback
    srv_loader_fallback -->|"other side opened"| srv_loader_taken
    srv_chat_window -->|"the newest trim notice has a saved start"| srv_chat_window_size
    srv_request_think -->|"response"| srv_request_thinking_summary
    srv_request_think -->|"built-in agent"| srv_request_thinking_notice
    srv_plan_admit --> srv_plan_end_current
    srv_plan_admit --> srv_plan_accept
    srv_plan_admit --> srv_plan_scope
    srv_plan_admit --> srv_plan_stopped
    srv_plan_admit --> srv_plan_measure_admitted
    srv_plan_accept --> srv_plan_cache
    srv_plan_accept --> srv_plan_measure_current
    srv_load_auto --> srv_load_plan_admitted
    srv_load_auto --> srv_load_plan_stopped
    srv_load_auto --> srv_load_plan_current
    srv_load_auto --> srv_load_record_current
    srv_plan_accept --> srv_load_handoff
    srv_load_admit --> srv_load_previous
    srv_load_admit --> srv_loader_open_current
    srv_loader_fallback --> srv_loader_accept_fallback
    srv_load_admit --> srv_loader_stopped
    srv_plan_end_current --> srv_plan_end_watch
    srv_runs_load_launch_model --> srv_runs_load_settable
    srv_start_waiting -.-> srv_defaults_overlap
    srv_defaults_overlap -.-> srv_layers
    srv_layers -.-> srv_config_unmet
    srv_config_unmet -.-> srv_forget_missing
    srv_forget_missing -.-> srv_autoload
    srv_autoload -.-> srv_backend_lost
    srv_backend_lost -.-> srv_config_paths
    srv_config_paths -.-> srv_load_given
    srv_load_given -.-> srv_load_auto
    srv_load_auto -.-> srv_load_streamable
    srv_load_streamable -.-> srv_load_warm_lists
    srv_load_warm_lists -.-> srv_load_warm_unlisted
    srv_load_warm_unlisted -.-> srv_load_fallback
    srv_load_fallback -.-> srv_load_prefill_unconfirmed
    srv_load_prefill_unconfirmed -.-> srv_load_with_other
    srv_load_with_other -.-> srv_request_model
    srv_request_model -.-> srv_chat_window
    srv_chat_window -.-> srv_chat_error
    srv_chat_error -.-> srv_request_budget
    srv_request_budget -.-> srv_request_think
    srv_request_think -.-> srv_request_sampling
    srv_request_sampling -.-> srv_stream_closed
    srv_stream_closed -.-> srv_watch_closed
    srv_watch_closed -.-> srv_plan_admit
    srv_plan_admit -.-> srv_load_stopped_code
    srv_load_stopped_code -.-> srv_load_admit
    srv_load_admit -.-> srv_load_notice_end
    srv_load_notice_end -.-> srv_load_notice_recover
    srv_load_notice_recover -.-> srv_runs_plan_kept
    srv_runs_plan_kept -.-> srv_runs_measured_write
    srv_runs_measured_write -.-> srv_runs_load_launch_model
    srv_runs_load_launch_model -.-> srv_runs_load_stopped
    srv_runs_load_stopped -.-> srv_cancel_job
```
<!-- /dt:graph -->

#### `srv.start.waiting` — The server reports startup progress before serving the app
- parent: —
- code: `server/server_run.cpp` · `register_guards`
- condition: `if (startup.waiting(res)) return httplib::Server::HandlerResponse::Handled;`
- yes → an allowed request gets HTTP 503 with `starting`. The desktop waits for a new step or
  the end of startup. A repeated step cannot renew the wait.
- no → route the request normally. A server with no model can already serve the UI.

#### `srv.defaults.overlap` — The server's default overlap is what the backend can do
- parent: —
- code: `server/server_options.cpp` · `server_defaults`
- condition: `c.moe.overlap = expert_ready_hook_available();`
- The server's own defaults also differ from the library's in four ways:
  - `chatml`, streaming and `decide` are on;
  - `cache_auto` is always on (the CLI sets it only when streaming is on, `cli.cache-auto`);
  - `n_ctx = ctx_for_clients`;
  - `n_predict` is the chat answer budget.
- Overlap is on only where the loaded CPU backend exposes the fork's expert-ready hook.

#### `srv.layers` — Settings layers: defaults < plan < person < launch
- parent: —
- code: `server/settings_store.cpp` · `SettingsStore::build_locked`
- condition: `if (!plan_in_force_locked(c)) return c;`
- condition: `for (const auto * layer : {&plan_, &user_, &launch_})`
- The plan layer counts only while the other layers name the model it was made for (#718).
- Each layer sets its keys through the parameter table. A value that fails to set is dropped
  silently.
- `planning_config` builds without the plan layer, which is what the planner is given. The keys of
  the person and launch layers are the planner's pins (`operator_keys`).

#### `srv.api-think` — An API client thinks unless the operator said otherwise
- parent: `srv.layers`
- when: API requests
- code: `server/settings_store.cpp` · `SettingsStore::api_config`
- condition: `if (!launch_.count("think") && !user_.count("think")) c.think = true;`

#### `srv.config.unmet` — Which settings the plan could not follow
- parent: —
- code: `server/app.cpp` · `App::config_object`
- condition: `for (const json & d : decisions.is_array() ? decisions : json::array()) {`
- A decision marked `unmet` (`plan.devices.unused`) is listed while the setting still holds the value
  that plan answered. Changed → gone, until the next plan.

#### `srv.config.unmet-file` — A file named for another model is said to be unused
- parent: `srv.config.unmet`
- code: `server/app.cpp` · `App::config_object`
- condition: `if (!named.empty() && p->get(opened) != named)`
- The projector, adapter, and active speculative draft file (`mtp-head` when `spec=mtp`,
  `drafter-file` when `spec=drafter`) that a load of the current model leaves out (`pair_files`)
  are listed beside the settings the plan could not follow.

#### `srv.forget-missing` — A saved model that is gone is forgotten
- parent: —
- code: `server/settings_store.cpp` · `SettingsStore::forget_missing_model`
- condition: `if (it == user_.end() || it->second.empty() || exists(it->second)) return false;`
- A model given at launch is never forgotten. A saved one whose file no longer exists is erased
  from the settings. An unreadable path counts as existing.

#### `srv.autoload` — Load at start
- parent: —
- code: `server/server_run.cpp` · `run`
- condition: `if (o.launch.count(param_key::model) || o.autoload) {`
- yes → `load_current()` at start. A failure only logs.
- no → the server waits for `POST /api/session/load`, or for a request (`srv.request.model`).

#### `srv.backend-lost` — A compute backend lost its device: end the server?
- parent: —
- code: `server/server_run.cpp` · `serve_until_stopped`
- condition: `if (own_process && lost()) {`
- A process of its own → it ends with `k_exit_backend_lost` once the turn is answered (seen on two looks,
  a second apart). The desktop and Android apps and a service manager start it again, as after a crash,
  and the device and the memory left on it come back with the new process.
- Inside an app (`Embedding::listening` set, iOS) → it stays: there is no process to end but the app's. Its
  state says why no model is loaded.

#### `srv.config.paths` — Paths that write are launch-only
- parent: —
- code: `server/system_routes.cpp` · `register_system_routes` (`PUT /api/config`)
- condition: `if (d && !reads && d->type == ParamType::Path)`
- `PUT /api/config` refuses a path parameter the engine writes (a trace file, a records folder). The
  model and the files made for it (a row with a `companion` kind) are only read, and must lie under the
  model roots unless the request comes from loopback.
- Accepted values go to the person's layer. They neither load nor re-plan.

#### `srv.load.given` — A run loaded again opens on its own plan
- parent: —
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (given) {`
- yes (`POST /api/runs/load`, `App::load_run`) → nothing is measured, whatever `auto_plan()` says: the
  run's plan becomes the plan layer in one step with the plan that made it, as an auto load's does
  (`load_plan` and `last_plan` too in auto mode). A plan of this server's life is whole, so the side it
  names gets its other side as a planned load's does; one read back from `runs.json` has no basis and
  names none. A run with no plan clears the plan layer and opens on its settings alone.
- no → `srv.load.auto`.

#### `srv.load.auto` — Plan before loading
- parent: —
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `} else if (auto_plan()) {`
- `auto_plan()` is on unless it was turned off, from the UI or with `--no-auto`.
- yes → the current model is unloaded first, so the probes measure a quiet machine. Then
  `measure_plan` plans on `planning_config()`, with the operator's keys pinned and
  `measure_knobs` on (`plan.*`).
- no → no plan, but the plan layer an earlier load or `/api/plan/apply` left is NOT cleared. It
  keeps shaping the configuration.

#### `srv.load.projector` — A vision model plans with its projector
- parent: `srv.load.auto`
- when: planning, and again as the load opens
- code: `server/app_load.cpp` · `pair_files`
- condition: `cfg.mmproj = lib.companion_used(CompanionKind::Projector, cfg.model_path, cfg.mmproj);`
- The one named, or with none named the one downloaded with the model, where it fits; else the one in the
  model's folder (`srv.load.companion-named`).

#### `srv.load.lora` — A LoRA adapter is used with the model it was made for
- parent: `srv.load.auto`
- when: planning, and again as the load opens
- code: `server/app_load.cpp` · `pair_files`
- condition: `cfg.lora.file = lib.companion_used(CompanionKind::Adapter, cfg.model_path, cfg.lora.file);`
- The one named where its architecture and every weight it changes are the model's (`probe_lora_fits`);
  otherwise none, and the settings say so (`srv.config.unmet-file`).

#### `srv.load.companion-named` — The file named where it fits, else the one found
- parent: `srv.load.projector`
- when: a file was named
- code: `server/model_files.cpp` · `companion_used`
- condition: `if (!named.path.empty() && companion_fits(kind, model, named.header)) return named.path;`
- A projector fits where it writes rows as wide as the model reads, whatever its name.

#### `srv.load.companion` — Which file of the folder is used unasked
- parent: `srv.load.projector`
- when: none named, or it does not fit
- code: `server/model_files.cpp` · `companion_for`
- condition: `if (kind == CompanionKind::Adapter) return "";`
- adapter → never: it changes the answers.
- projector → of those as wide as the model reads, the ones naming the model where any do, else every one
  where the model is alone in its folder, else none: a width alone is shared by many models. The smallest
  where they are one projector's precisions, none where they are different ones.
- a draft file → the one that fits; none or several is no choice. A head file is one by its header: every
  declared block a prediction block, or, in a file not part of a split, no tensor below the first prediction
  block (`file_role`), since a head cut out of its model keeps the model's block count.

#### `srv.load.draft-file` — A draft file is used only by the source that reads it
- parent: `srv.load.auto`
- when: planning, and again as the load opens
- code: `server/app_load.cpp` · `pair_files`
- condition: `if (!drafts && !open) return "";`
- A run that drafts with a draft model or with the model's head gets its file, and so does a plan
  being made with no source named: it weighs each (`plan.facts.drafter`, `plan.facts.head-file`,
  `plan.spec`) and the run keeps one only where the plan arms it. Any other run gets none.

#### `srv.load.draft-file-kept` — The file named, else the one beside the model
- parent: `srv.load.draft-file`
- when: a draft file is used
- code: `server/app_load.cpp` · `pair_files`
- condition: `return used.empty() && drafts && !lib.draft_of_another(cfg.model_path, named) ? named : used;`
- The file the person named is used where it fits the model (`companion_fits`): the same vocabulary
  (token count and hash) and hidden width, target layers within the model's blocks for a draft model,
  the same architecture for a head. Otherwise the one file of the model's folder that fits is
  (`companion_for`); none or several is no choice, and no name decides. A named file that does not fit
  is kept only where the run was told to draft with it and the headers do not prove it another model's
  (`draft_of_another`): a missing file, or one that is no draft, so the load says what is wrong.

#### `srv.load.draft-file-other` — Another model's draft file: the model runs without it
- parent: `srv.load.draft-file-kept`
- when: the file named was left out and none found
- code: `server/app_load.cpp` · `pair_files`
- condition: `if (named && !s.has_draft_file()) {`
- What places the file (its device, on the devices or the host) goes with it. The model's own
  head still drafts under MTP; with no head of its own, or under a draft model, this load drafts with nothing.
  The settings stay the person's, and say the file is not used (`srv.config.unmet-file`).

#### `srv.load.moot-trial` — A measurement the person's settings rule out is given up
- parent: `srv.load.auto`
- when: the load opens, or the settings are checked
- code: `server/app_load.cpp` · `drop_moot_trial`
- condition: `if (validate(cfg).ok) return;`
- The plan times one side a load (`trial-*`). A setting the person changes after it can contradict that
  side, such as another source of drafts: the configuration is then judged without the plan's
  measurement, and opens so where that makes it valid. A measurement the person set is kept.

#### `srv.load.plan-ok` — The plan replaces the plan layer
- parent: `srv.load.auto`
- when: planned
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (p.ok) {`
- Only an accepted, current job enters this callback (`srv.plan.accept`).
- ok → `store.apply_plan(p.values, ...)`, and the plan becomes `load_plan`, `last_plan` and `applied_plan`.
- failed → the previous plan layer is cleared with `load_plan` and `applied_plan`; a cancelled job never
  enters either branch.
- The plan layer and those plans change under one lock, so a load never reads one without the other
  (`srv.load.warm-lists`).

#### `srv.load.other-side` — A plan that names a side gets its other side
- parent: `srv.load.plan-ok`
- when: ok
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (p.ok && p.names_side()) {`
- `names_side` is true when the plan times one side against another: a device tier, a width side,
  or a shared device side. Then `plan_other_side` re-plans on the same facts with the named side
  counted as lost.
- An `other` that differs is passed to the host as the fallback (`srv.loader.fallback`).

#### `srv.plan.other-same` — The re-plan chose the same side: no fallback
- parent: `srv.load.other-side`
- when: names a side
- code: `server/planner_adapter.cpp` · `plan_other_side`
- condition: `if (now.device_tier == named.device_tier && now.width_side == named.width_side &&`
- The four sides compared: the device tier, the width, the shared-memory device, the draft head.

#### `srv.load.streamable` — A dense model loads mapped unless streaming is pinned
- parent: —
- code: `server/app_load.cpp` · `effective_config`
- condition: `if (effective.moe.enabled && !pinned && !facts.arch.empty() && !facts.streamable) effective.moe.enabled = false;`
- condition: `if (!effective.moe.enabled) disable_streaming_only(effective);`
- A file whose header reads as not-MoE turns streaming off. Then `drop_streaming_only` clears:
  overlap, two-wave, the predictors, route-ahead, row streaming and the overlap trial.
- A file that cannot be read (empty arch) keeps streaming on, and the engine decides.

#### `srv.load.warm-lists` — The plan's device-cache warm list goes with the load it opens
- parent: —
- code: `server/app_load.cpp` · `carry_plan_lists`
- condition: `if (plan && to.model_path == plan->model_path && to.moe.device_cache_warm)`
- A load is rebuilt from parameter values, and no parameter holds which experts the device cache starts with
  (`plan.cache-warm`). Every config a load opens passes through this one function, with the plan its values
  came from: the config the load opens (the plan the settings' plan layer holds, `applied_plan`: the auto
  load's, the other side a load fell back to, or one applied by hand for a load without auto planning), its
  fallback half (that plan's `fallback`), and the other side `srv.loader.fallback` opens (the other side's plan).
- That plan's own model, its switch still on → the plan's list goes with it.
- No plan, another model, or the switch turned off → no list: a plan's experts never go to another model.

#### `srv.load.warm-unlisted` — A device warm with no list to read says so
- parent: —
- code: `server/app_load.cpp` · `carry_plan_lists`
- condition: `if (part == LoadPart::opened && to.moe.device_cache_mb > 0 && to.moe.device_cache_warm &&`
- After `srv.load.warm-lists`, on every load, planned or not, for the config the load opens: the condition
  `open.cache-warm` opens the warm on, with the list missing or empty. A warning names it once, and the device
  cache starts cold. A pinned switch on a model no plan has listed, or on another model than the applied
  plan's, ends here.
- The fallback half and the other side are built with the load and open only where its config does not
  serve: no line for them, which would stand for an open that may never happen.

#### `srv.load.fallback` — Give the answer check a configuration to fall back to
- parent: —
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (load_plan.ok && load_plan.has_fallback && !effective.trial.answer_device.empty())`
- yes → `effective.fallback` is the plan's other half (`plan.held-whole`). `open.entry` opens it
  when the device's answers are not confirmed.

#### `srv.load.prefill-unconfirmed` — Mark a planned prefill device unconfirmed
- parent: —
- code: `server/app_load.cpp` · `mark_prefill_unconfirmed`
- condition: `if (c.prefill.device.empty()) return;`
- The same rule as `cli.auto.prefill-unconfirmed`. It applies only where this model's plan names
  the machine.

#### `srv.load.with-other` — Load, with the other side as a fallback
- parent: —
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (!other.ok) return host.load(effective, requested, std::nullopt, planning.job);`
- no other side → a plain load.
- other side → `host.load(..., fallback_for(named, other), planning.job)`.
- Both carry the measurement's job through the atomic handoff; neither resets its stop flag.

#### `srv.loader.fallback` — The plan's side would not open: open the other side
- parent: `srv.load.with-other`
- when: other side
- code: `server/engine_host.cpp` · `EngineHost::start_loader`
- condition: `if (!s && fallback && !job->load()) {`
- The other side opens on the engine thread with the same stop flag. Only an accepted successful
  fallback runs `taken` (`srv.loader.accept-fallback`, then `srv.loader.taken`).
- When both fail, the first error is the one reported.

#### `srv.loader.taken` — Count the side that would not open
- parent: `srv.loader.fallback`
- when: other side opened
- code: `server/app_load.cpp` · `fallback_for`
- condition: `if (named.names_side() && !model.empty() && !named.hardware.empty()) {`
- The failure goes on the model's knob record for this machine (`*_unviable`). From
  `MeasuredKnobs::unviable_max` (2) failures on, the side loses in every plan
  (`plan.tier.measured`, `plan.width.loads`, `plan.shared.sides`, `plan.spec.sides`). The other plan becomes the
  plan layer.

#### `srv.request.model` — A request with no model loaded
- parent: —
- code: `server/app_load.cpp` · `model_for_request`
- condition: `if (host.model_coming()) return "";`
- condition: `if (!opt.autoload) return "no model is loaded: load one from the Models page";`
- A model that is loaded, loading or planning → the request waits its turn.
- With `--autoload` → the selected model is loaded now.
- Otherwise → refused.

#### `srv.chat.window` — A local human conversation may trim its model history
- parent: —
- code: `server/agent.cpp` · `local_plain_chat`
- condition: `return !conversation_reaches(conv) && conv.value("task", json(nullptr)).is_null();`
- Only the built-in local conversation without a workspace or scheduled task opts in. The public
  protocol endpoints do not go through this path and continue reporting context errors.

#### `srv.chat.window-size` — Restore history when the serving context grows
- parent: `srv.chat.window`
- when: the newest trim notice has a saved start
- code: `server/agent.cpp` · `conversation_messages`
- condition: `if (n_ctx <= 0 || size == it->end() || !size->is_number_integer() || *size < n_ctx) break;`
- The full transcript is tried again if the serving window grew or the notice has no known size.
  Otherwise keep the saved start. Never fall back past this notice to an older boundary.

#### `srv.chat.error` — A failed turn: keep the session or drop it
- parent: —
- code: `server/engine_host.cpp` · `EngineHost::chat`
- condition: `if (run_error_recoverable(r.error_kind)) {`
- recoverable → 400 (500 for output that broke the grammar), and the session stays.
- not recoverable → 500, the session is dropped and the host goes to Error. A failed decode leaves
  the context in an unknown state. What the session measured is kept first, a device's failure among
  it (`req.backend-failed`).

#### `srv.request.budget` — A request's answer budget
- parent: —
- code: `server/openai_chat.cpp` · `read_token_budget`
- condition: `if (n == 0) return true;`
- condition: `const unsigned long long top = (unsigned long long) (budget && budget->bounded ? budget->max : cfg.n_predict);`
- Missing, null or 0 → the configured `n_predict`.
- Otherwise → the request's number, capped at the `n-predict` row's bound (`tokens_max`). The
  request may ask for more than the configured budget.

#### `srv.request.think` — A chat request's thinking switch
- parent: —
- code: `server/openai_chat.cpp` · `parse_chat_request`
- condition: `if (body.contains("think") && body["think"].is_boolean()) {`
- The first of these that is given wins:
  1. `think`;
  2. `chat_template_kwargs.enable_thinking`;
  3. `reasoning_effort` (or `chat_template_kwargs.reasoning_effort`): `none`/`off` is off, any other
     value on (`think_with_effort`).
- Otherwise → `api_config().think` with the `reasoning-effort` parameter over it (`srv.api-think`).
  The effort sent, or else the parameter, goes to the template (`req.render.effort`). The Anthropic
  dialect reads `thinking.type`; the Responses dialect reads `reasoning.effort`.

#### `srv.request.thinking-summary` — Report the reasoning budget fallback
- parent: `srv.request.think`
- when: response
- code: `server/json_util.cpp` · `summary_json`
- condition: `if (const auto & f = s.thinking_fallback) {`
- Only a fallback turn adds its budget, level and whether the sampler was armed to the summary.

#### `srv.request.thinking-notice` — Explain the fallback once per conversation
- parent: `srv.request.think`
- when: built-in agent
- code: `server/agent.cpp` · `Agent::run_rounds`
- condition: `if (const auto & f = r.summary.thinking_fallback; f && !r.cancelled) {`
- condition: `if (!has_notice(conv, text))`
- A completed fallback round says what Thinking off did, unless the conversation already says it in the
  same words: a new limit is told, a repeated one is not. It warns where the switch had no effect.

#### `srv.request.sampling` — A request's own sampling, when it sends any
- parent: —
- code: `server/request_sampling.cpp` · `parse_request_sampling`
- condition: `if (any) turn.sampling = r;`
- Only a request that sends a sampling field gets an override. The session applies it in
  `req.sampler`, with a draft armed as well: its drafts are checked against the request's draws
  (`req.accept`).

#### `srv.stream.closed` — A streamed turn's connection reads closed: a keep-alive at once
- parent: —
- code: `server/stream_keepalive.h` · `StreamKeepalive::run`
- condition: `if (closed_()) {`
- Looked at once a second, until it has read closed `k_probes` times.
- Reads closed (an end of stream or an error) → the keep-alive goes out now. A client that left
  resets the first, so the second fails, and a failed write raises the turn's own stop: the engine
  ends the turn at its next cancellation point, inside a prefill too. A client that only closed its
  sending side reads them, and its turn runs on.
- Reads open → nothing: the keep-alive waits for its interval of silence.

#### `srv.watch.closed` — A turn without a stream: its connection reads closed, its stop goes up
- parent: —
- code: `server/client_watch.h` · `ClientWatch::run`
- condition: `if (closed_()) {`
- Looked at once a second, from the turn's wait in line to its end, until it reads closed.
- Reads closed (an end of stream or an error) → the turn's own stop goes up: the engine ends the
  turn at its next cancellation point, inside a prefill too, and the request is answered
  `499 client_gone`. A client that only closed its sending side reads closed as well and counts as
  gone: before the answer nothing is written that could tell the two apart.
- Reads open → looked at again a second later.

### Cancellation lifecycle

#### `srv.plan.admit` — Admit one measurement before announcing it
- parent: —
- code: `server/engine_host.cpp` · `EngineHost::begin_planning`
- condition: `if (planning_.load() || state_ == State::Loading) return nullptr;`
- The caller owns `measure_m`; admission under the lifecycle/job/state locks creates a fresh stop
  flag before publishing planning. A queued measurement never resets an active job's flag.

#### `srv.plan.end-current` — An old scope cannot end a newer measurement
- parent: `srv.plan.admit`
- code: `server/engine_host.cpp` · `EngineHost::end_planning`
- condition: `if (job != job_) return;`
- Only the current scope clears planning and wakes turns; unload may have already cleared it.

#### `srv.plan.accept` — Accept only a current, unstopped result
- parent: `srv.plan.admit`
- code: `server/engine_host.cpp` · `EngineHost::accept_plan`
- condition: `if (!job || job != job_ || job->load()) return false;`
- Under the same job lock as cancellation, accept settings/cache/record effects or reject them.
  The callback can read host state, but cannot start/end a lifecycle operation. Already accepted
  effects are not rolled back by a later cancel.

#### `srv.plan.scope` — End every admitted HTTP planning scope
- parent: `srv.plan.admit`
- code: `server/app_load.cpp` · `Planning`
- condition: `if (job) host.end_planning(job);`
- The scope ends on success and every early exit, including cancellation.

#### `srv.plan.stopped` — Do not render a cancelled probe as an applicable plan
- parent: `srv.plan.admit`
- code: `server/planner_adapter.cpp` · `make_plan`
- condition: `if (in.stop && in.stop->load(std::memory_order_relaxed)) {`
- Return not-ok with an available, cancelled, declined body and "the measurement was stopped".

#### `srv.plan.measure-admitted` — A standalone measurement gets its own job
- parent: `srv.plan.admit`
- code: `server/plan_routes.cpp` · `register_plan_routes`
- condition: `if (!planning.job) return send_error(res, 409, "busy: a model is loading or being measured");`
- Admission follows `measure_m`, including a second loading check. The scope remains admitted
  until the measurement result is accepted or discarded.

#### `srv.plan.cache` — Cache only a successful accepted measurement
- parent: `srv.plan.accept`
- code: `server/plan_routes.cpp` · `register_plan_routes`
- condition: `if (p.ok) {`
- `last_plan` changes only inside acceptance; this never applies settings or starts a loader.

#### `srv.plan.measure-current` — A stopped standalone measurement is not cached
- parent: `srv.plan.accept`
- code: `server/plan_routes.cpp` · `register_plan_routes`
- condition: `if (!accepted)`
- Return 200 with `available`, `cancelled`, `declined` true and the stop reason. Keep the prior cache.

#### `srv.load.plan-admitted` — An auto-load requires an admitted measurement
- parent: `srv.load.auto`
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (!planning.job) return "a model is already loading or being measured";`
- Hold `measure_m` through plan-to-load handoff; internal unload precedes fresh job admission.

#### `srv.load.plan-stopped` — A cancelled measurement does not continue the auto-load
- parent: `srv.load.auto`
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (planning.job->load()) return k_load_stopped;`
- Check before re-planning an alternative; the later acceptance/handoff checks close the races.

#### `srv.load.stopped-code` — A stopped load answers with its own code
- parent: —
- code: `server/system_routes.cpp` · `register_system_routes` (`POST /api/session/load`)
- condition: `if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);`
- A load the person stopped (`POST /api/cancel` while it measured or loaded) is refused with code
  `stopped`, so every UI says it was stopped and shows no error; any other refusal has no code.

#### `srv.load.plan-current` — Reject late plan results before applying them
- parent: `srv.load.auto`
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (!accepted) return k_load_stopped;`
- A cancelled/obsolete result changes no settings, cache or records and starts no loader.

#### `srv.load.record-current` — Record a planned load's start only for a current job
- parent: `srv.load.auto`
- code: `server/app_load.cpp` · `load_current_locked`
- condition: `if (planning.job) {`
- condition: `if (!host.accept_plan(planning.job, records)) return k_load_stopped;`
- Cancelled → return before the record writes (the prefill mark and the run's start in the runs
  log). No auto plan → the existing direct-load record path.

#### `srv.load.handoff` — A plan's loader cannot revive a cancelled or obsolete job
- parent: `srv.plan.accept`
- code: `server/engine_host.cpp` · `EngineHost::load`
- condition: `if (job && (job != job_ || job->load())) return k_load_stopped;`
- Check under the job/state locks before Loading is observable. The loader captures this same job.

#### `srv.load.admit` — A standalone load starts fresh, not an active measurement
- parent: —
- code: `server/engine_host.cpp` · `EngineHost::load`
- condition: `if (!job) {`
- condition: `if (planning_.load()) return "a plan is already being measured";`
- No supplied measurement → create a fresh job before announcing Loading. No reset in the loader.

#### `srv.load.previous` — Stop the old turn without cancelling the new load
- parent: `srv.load.admit`
- code: `server/engine_host.cpp` · `EngineHost::load`
- condition: `if (previous) previous->cancel();`
- Cancels only the old session; the host-wide cancel would also stop the newly admitted job.

#### `srv.loader.open-current` — A stopped job does not start another open
- parent: `srv.load.admit`
- code: `server/engine_host.cpp` · `EngineHost::start_loader`
- condition: `if (job->load()) return nullptr;`
- Both host placements borrow this job's flag as `SessionConfig::stop` on the engine thread.

#### `srv.loader.accept-fallback` — A late successful fallback cannot commit side effects
- parent: `srv.loader.fallback`
- code: `server/engine_host.cpp` · `EngineHost::start_loader`
- condition: `if (!job->load() && used_fallback) {`
- Acceptance shares the job lock with cancel/unload. Only then change requested settings and call
  `taken`, outside the state lock so the callback may read the host.

#### `srv.loader.stopped` — A stopped load ends empty, not in error
- parent: `srv.load.admit`
- code: `server/engine_host.cpp` · `EngineHost::start_loader`
- condition: `if (outcome == LoadEnd::Outcome::stopped) {`
- The outcome is `job->load()` read under the job lock: discard even a successfully opened session;
  clear model/error state. An ordinary failed open still ends in error, and an accepted successful one
  ends ready. The load watch is told the outcome before the state is set.

#### `srv.plan.end-watch` — A measurement no load took over ends its load as stopped
- parent: `srv.plan.end-current`
- code: `server/engine_host.cpp` · `EngineHost::end_planning`
- condition: `if (state_ != State::Loading) tell = take_watch_locked(job, LoadEnd::Outcome::stopped, "", told);`
- The load watch (`set_load_watch`) is told once per admitted load. A load's measurement whose load
  started leaves the telling to the loader (`srv.loader.stopped`, a failure, or ready); one whose load
  never started was stopped, or its load refused to start and told the watch why itself. A
  measurement alone (`begin_planning` with no model) is never watched.

#### `srv.load-notice.end` — How a load ended becomes the last-load notice
- parent: —
- code: `server/app.cpp` · `App::App`
- condition: `if (e.outcome == EngineHost::LoadEnd::Outcome::failed)`
- yes → `last_load` says the model and why (`GET /api/info`), kept in `last-load.json` until the next
  load or `POST /api/last-load/dismiss`, which also takes the host out of `error`. Told before the
  loader sets the state, so a client that reads the new state reads its notice with it.
- no (opened, or stopped by a person) → the record the load's start wrote is taken away: nothing to say.

#### `srv.load-notice.recover` — A load the last process never saw end is one that ended it
- parent: —
- code: `server/load_notice.cpp` · `LoadNotice::keep_in`
- condition: `if (record_.is_object() && record_.value("outcome", "") == k_loading) {`
- At start, before any load. yes → `last_load` says `ended_engine`: the engine stopped while the model
  loaded (a crash, the system ending the process, the process killed outright). A stop the process is
  asked for (SIGTERM, SIGINT: an app ending its engine, a service manager, Ctrl-C) takes the record away
  first (`LoadNotice::forget_loading_on_stop`, in `server/main.cpp`), so it is not one. no → what the
  record said (a failure not yet dismissed, or nothing). A record not of the kind this build writes is
  dropped.

#### `srv.runs.plan-kept` — A run keeps the plan it opens on
- parent: —
- code: `server/app.cpp` · `App::log_run_start`
- condition: `const bool planned = applied_plan.ok && applied_plan.body.value("model", "") == requested.model_path &&`
- The plan layer in force for the run's model (an auto load's, or one applied by hand): kept in
  `runs.json` as values and decisions (`plan_record`) and, for the server's life, whole
  (`App::run_plans`). Without it the run loads again on its settings alone (`srv.load.given`).

#### `srv.runs.measured-write` — What a run measured is written a few times a run, not a turn's
- parent: —
- code: `server/run_log.cpp` · `RunLog::measured`
- condition: `if (!dirty_ || (keep == Keep::when_read && !first_timed)) return;`
- Called when the runs are read (`when_read`), and before a load replaces the model, at unload and at
  shutdown (`at_end`). The list always reads the latest turn; the file (on flash) is written as the
  list is read only for the run's first turn of `k_timed_tokens` or more, and as the run ends when
  anything changed since: a few writes a run, never a turn's or a token's.

#### `srv.runs.load-launch-model` — A run cannot replace the model the server was launched with
- parent: —
- code: `server/app.cpp` · `App::load_run`
- condition: `if (launched(param_key::model) && store.config().model_path != path)`
- yes → `400`, nothing changed. no → the run's settings are set back (what the launch named stays the
  launch's) and it loads (`srv.load.given`).

#### `srv.runs.load-settable` — A run sets back only what a person may set
- parent: `srv.runs.load-launch-model`
- code: `server/app.cpp` · `App::load_run`
- condition: `if (!d || launched(k) || k == param_key::model) return false;`
- A key the parameter table no longer has, one the server was launched with, and the model (set apart)
  are not the run's to set or drop. Nor is a file the engine writes (`srv.config.paths`): a run launched
  with a trace file does not make it the person's setting. Everything else the run had is set again, and
  what the person set since is dropped.

#### `srv.runs.load-stopped` — A run's load stopped meanwhile answers with its own code
- parent: —
- code: `server/plan_routes.cpp` · `register_plan_routes` (`POST /api/runs/load`)
- condition: `if (err == k_load_stopped) return send_error(res, 400, err, error_code::stopped);`
- As `srv.load.stopped-code`: a UI says it was stopped, not that it failed.

#### `srv.cancel.job` — Cancellation reaches work that has no session yet
- parent: —
- code: `server/engine_host.cpp` · `EngineHost::cancel`
- condition: `if (job_) job_->store(true);`
- Signal the admitted measurement/load under the job lock, then cancel the session's turn as before.
  Unload signals both before and after taking lifecycle ownership, joins any loader, then empties
  the host. It does not wait out an active measurement or permit its later handoff.

## plan — the hardware planner (`--auto`)

`core/src/plan/`. `probe_and_plan` first measures the facts:

1. devices;
2. model;
3. compute;
4. storage;
5. memory;
6. placement.

It then runs the rules: `plan_on_facts` = `give_way(plan_layout(...))`. `plan_layout` calls
`plan_run`, which calls `plan_from`, which calls `plan_once`, whose stages run in the order of the
nodes below. One plan can run `plan_once` several times: a narrower width, a shorter context, the
model held whole, the dense layers sent home, a prior hit curve.

A pinned key (a flag, a setting, an env variable) is never changed by a rule. Each rule's first
check is its own pin.

<!-- dt:graph plan -->
```mermaid
flowchart TD
    plan_facts_settle["<b>plan.facts.settle</b><br/>Read available memory once it has stopped rising"]
    plan_facts_isolated["<b>plan.facts.isolated</b><br/>Devices probed out of process"]
    plan_facts_isolated_alive["<b>plan.facts.isolated.alive</b><br/>The device still computes after its probe"]
    plan_facts_routing["<b>plan.facts.routing</b><br/>The model's own hit curve, when a routing record fits"]
    plan_facts_knobs["<b>plan.facts.knobs</b><br/>Verdicts measured on this machine, this engine version"]
    plan_facts_drafter["<b>plan.facts.drafter</b><br/>A draft model named without --drafter is a paired one"]
    plan_facts_head_file["<b>plan.facts.head-file</b><br/>An MTP head's file named without --mtp is a paired one"]
    plan_facts_gate["<b>plan.facts.gate</b><br/>Time the gate GEMV (route-ahead only)"]
    plan_facts_stop["<b>plan.facts.stop</b><br/>A cancelled measurement stops at a stage boundary"]
    plan_facts_storage["<b>plan.facts.storage</b><br/>Measure the storage"]
    plan_facts_storage_known["<b>plan.facts.storage.known</b><br/>Storage facts the front-end already measured"]
    plan_facts_backend_probe["<b>plan.facts.backend-probe</b><br/>Check a backend module before entering its loader"]
    plan_facts_backend_variant["<b>plan.facts.backend-variant</b><br/>Pick a scored backend variant or the base module"]
    plan_facts_backends["<b>plan.facts.backends</b><br/>Which backend of a card the fitter sees"]
    plan_fit_host_only["<b>plan.fit.host-only</b><br/>A run on the cores is fitted on the cores"]
    plan_layout_narrow["<b>plan.layout.narrow</b><br/>Re-place at the narrower width the plan chose"]
    plan_layout_dense["<b>plan.layout.dense</b><br/>A dense model split with a card: the width a request takes least time on"]
    plan_layout_whole["<b>plan.layout.whole</b><br/>Narrow the graph until the whole model fits the device"]
    plan_layout_draft["<b>plan.layout.draft</b><br/>Place again with the draft the rules armed"]
    plan_give_way["<b>plan.give-way</b><br/>Shrink checkpoints, then context, until the cache holds one token cycle"]
    plan_give_way_checkpoints["<b>plan.give-way.checkpoints</b><br/>Halve the context checkpoints"]
    plan_give_way_ctx["<b>plan.give-way.ctx</b><br/>Halve the context"]
    plan_prior_curve["<b>plan.prior-curve</b><br/>No measured curve: price the cache on the prior"]
    plan_backends["<b>plan.backends</b><br/>One backend per card"]
    plan_held_whole["<b>plan.held-whole</b><br/>Shared memory: hold the whole model on the device, streaming as the fallback"]
    plan_shared_cache["<b>plan.shared-cache</b><br/>Shared memory: a streamed model's experts computed on the device, from a cache filled in place [EXPERIMENTAL]"]
    plan_shared_cache_draft["<b>plan.shared-cache.draft</b><br/>The device side is weighed with the draft it would serve with"]
    plan_shared_cache_prompt_lag["<b>plan.shared-cache.prompt-lag</b><br/>A device slower on prompts, before any load timed one there"]
    plan_shared_cache_copied["<b>plan.shared-cache.copied</b><br/>No fill lanes: the cache's misses priced as the copy they are"]
    plan_shared_cache_staged["<b>plan.shared-cache.staged</b><br/>A device the host cannot write in place: its misses staged and uploaded"]
    plan_record_unstreamed["<b>plan.record-unstreamed</b><br/>A run that does not stream records its routing where no record exists"]
    plan_cache_warm["<b>plan.cache-warm</b><br/>A device expert cache warmed at load from the model's routing record [EXPERIMENTAL]"]
    plan_failed_width["<b>plan.failed-width</b><br/>A device that failed under the graph is handed half its width"]
    plan_unplannable["<b>plan.unplannable</b><br/>Nothing to plan: unknown model, dense model, unknown memory"]
    plan_tier["<b>plan.tier</b><br/>Device memory as a tier of the expert cache"]
    plan_tier_rates["<b>plan.tier.rates</b><br/>The device must read experts faster than the host"]
    plan_tier_measured["<b>plan.tier.measured</b><br/>Cache on the device or not: priced, then measured"]
    plan_tier_arm["<b>plan.tier.arm</b><br/>Arm the device cache"]
    plan_width["<b>plan.width</b><br/>The graph width (n_ubatch)"]
    plan_draft_home["<b>plan.draft-home</b><br/>A draft file goes on the device that computes it fastest"]
    plan_width_bound["<b>plan.width.bound</b><br/>The device bound or the full width: weigh across loads"]
    plan_width_loads["<b>plan.width.loads</b><br/>Narrow (layers on the device) or wide (prompts faster)"]
    plan_regime["<b>plan.regime</b><br/>Does the model fit, stream its experts, or not even hold its dense part?"]
    plan_placement["<b>plan.placement</b><br/>Apply the fitter's placement"]
    plan_layers_home["<b>plan.layers-home</b><br/>Price bringing the split layers home to the host"]
    plan_staging["<b>plan.staging</b><br/>Copy the experts into the device's host buffer"]
    plan_staging_drafting["<b>plan.staging.drafting</b><br/>A draft armed after the copy's rule times nothing for the copy or width"]
    plan_resident["<b>plan.resident</b><br/>The model is held resident: no streaming"]
    plan_shared["<b>plan.shared</b><br/>A shared-memory device computes the whole resident model"]
    plan_shared_named["<b>plan.shared.named</b><br/>A device named to write the answer is not weighed"]
    plan_shared_sides["<b>plan.shared.sides</b><br/>Device or cores: lost, unmeasured, priced"]
    plan_dense["<b>plan.dense</b><br/>How the dense weights are held"]
    plan_decode_cost["<b>plan.decode-cost</b><br/>Calibrate the price on what an earlier load measured"]
    plan_read_rate["<b>plan.read-rate</b><br/>Price flash at the rate a decode here read it"]
    plan_prefill["<b>plan.prefill</b><br/>A prefill device (prompts on a device, answers on the cores)"]
    plan_prefill_survey["<b>plan.prefill.survey</b><br/>Which device, if any, prefills faster"]
    plan_prefill_fit["<b>plan.prefill.fit</b><br/>Fit the prefill device's slots"]
    plan_layers_home_funded["<b>plan.layers-home.funded</b><br/>The ledger funds the layers' move: re-plan on it"]
    plan_ledger["<b>plan.ledger</b><br/>Spend the memory: the allocator"]
    plan_dense_over["<b>plan.dense.over</b><br/>A plan over its ceiling pins nothing"]
    plan_dense_settle["<b>plan.dense.settle</b><br/>Keep the dense pin only if the ledger could pin it"]
    plan_tables["<b>plan.tables</b><br/>Leave the embedding tables mapped"]
    plan_cache_lock["<b>plan.cache-lock</b><br/>Lock the cache only if the ledger could lock it"]
    plan_cache["<b>plan.cache</b><br/>Stream, and with what cache"]
    plan_io_lanes["<b>plan.io-lanes</b><br/>Read lanes"]
    plan_direct_io["<b>plan.direct-io</b><br/>Direct I/O"]
    plan_release_mmap["<b>plan.release-mmap</b><br/>Hand the model's mapping back"]
    plan_lossy["<b>plan.lossy</b><br/>Lossy knobs stay off"]
    plan_gate_mirror["<b>plan.gate-mirror</b><br/>Route-ahead's gate: int8 or float, as timed"]
    plan_devices["<b>plan.devices</b><br/>Leave out failed devices; no device in use → CPU only"]
    plan_devices_unused["<b>plan.devices.unused</b><br/>A device named to write the answer that got no layer"]
    plan_overlap["<b>plan.overlap</b><br/>Overlap I/O with compute"]
    plan_overlap_prompts["<b>plan.overlap.prompts</b><br/>Overlap would keep prompts off the device"]
    plan_threads["<b>plan.threads</b><br/>Threads"]
    plan_threads_trial["<b>plan.threads.trial</b><br/>Time other thread counts on this load"]
    plan_spec["<b>plan.spec</b><br/>A model drafts where its verify is priced faster than no draft"]
    plan_spec_sides["<b>plan.spec.sides</b><br/>Which draft, or none: lost, untimed, measured"]
    plan_spec_off_windows["<b>plan.spec.off-windows</b><br/>The decode without a draft is timed in a drafting load's windows"]
    plan_facts_isolated -->|"in the child"| plan_facts_isolated_alive
    plan_facts_storage --> plan_facts_storage_known
    plan_give_way -->|"cache under one cycle"| plan_give_way_checkpoints
    plan_give_way -->|"still under one cycle"| plan_give_way_ctx
    plan_shared_cache -->|"no draft typed, the cache not sized by hand"| plan_shared_cache_draft
    plan_shared_cache -->|"no two timed prompts to weigh"| plan_shared_cache_prompt_lag
    plan_shared_cache -->|"the cache side is priced (and wherever a draft's step cost reads a device cache's miss path)"| plan_shared_cache_copied
    plan_shared_cache -->|"the cache side is priced on fill lanes"| plan_shared_cache_staged
    plan_tier -->|"a device qualifies"| plan_tier_rates
    plan_tier_rates -->|"faster"| plan_tier_measured
    plan_tier_measured -->|"cache wins"| plan_tier_arm
    plan_width -->|"not pinned"| plan_width_bound
    plan_width_bound -->|"bound or full"| plan_width_loads
    plan_staging --> plan_staging_drafting
    plan_resident -->|"resident"| plan_shared
    plan_shared -->|"a candidate"| plan_shared_named
    plan_shared -->|"a candidate"| plan_shared_sides
    plan_prefill -->|"not pinned"| plan_prefill_survey
    plan_prefill_survey -->|"a faster device"| plan_prefill_fit
    plan_layers_home -->|"priced"| plan_layers_home_funded
    plan_dense -->|"Pinned candidate"| plan_dense_over
    plan_dense -->|"Pinned candidate, within the ceiling"| plan_dense_settle
    plan_devices -->|"devices named by hand"| plan_devices_unused
    plan_overlap -->|"not pinned"| plan_overlap_prompts
    plan_threads -->|"unmeasured"| plan_threads_trial
    plan_spec -->|"asked"| plan_spec_sides
    plan_spec_sides -->|"every draft timed, not the decode without one"| plan_spec_off_windows
    plan_facts_settle -.-> plan_facts_isolated
    plan_facts_isolated -.-> plan_facts_routing
    plan_facts_routing -.-> plan_facts_knobs
    plan_facts_knobs -.-> plan_facts_drafter
    plan_facts_drafter -.-> plan_facts_head_file
    plan_facts_head_file -.-> plan_facts_gate
    plan_facts_gate -.-> plan_facts_stop
    plan_facts_stop -.-> plan_facts_storage
    plan_facts_storage -.-> plan_facts_backend_probe
    plan_facts_backend_probe -.-> plan_facts_backend_variant
    plan_facts_backend_variant -.-> plan_facts_backends
    plan_facts_backends -.-> plan_fit_host_only
    plan_fit_host_only -.-> plan_layout_narrow
    plan_layout_narrow -.-> plan_layout_dense
    plan_layout_dense -.-> plan_layout_whole
    plan_layout_whole -.-> plan_layout_draft
    plan_layout_draft -.-> plan_give_way
    plan_give_way -.-> plan_prior_curve
    plan_prior_curve -.-> plan_backends
    plan_backends -.-> plan_held_whole
    plan_held_whole -.-> plan_shared_cache
    plan_shared_cache -.-> plan_record_unstreamed
    plan_record_unstreamed -.-> plan_cache_warm
    plan_cache_warm -.-> plan_failed_width
    plan_failed_width -.-> plan_unplannable
    plan_unplannable -.-> plan_tier
    plan_tier -.-> plan_width
    plan_width -.-> plan_draft_home
    plan_draft_home -.-> plan_regime
    plan_regime -.-> plan_placement
    plan_placement -.-> plan_layers_home
    plan_layers_home -.-> plan_staging
    plan_staging -.-> plan_resident
    plan_resident -.-> plan_dense
    plan_dense -.-> plan_decode_cost
    plan_decode_cost -.-> plan_read_rate
    plan_read_rate -.-> plan_prefill
    plan_prefill -.-> plan_ledger
    plan_ledger -.-> plan_tables
    plan_tables -.-> plan_cache_lock
    plan_cache_lock -.-> plan_cache
    plan_cache -.-> plan_io_lanes
    plan_io_lanes -.-> plan_direct_io
    plan_direct_io -.-> plan_release_mmap
    plan_release_mmap -.-> plan_lossy
    plan_lossy -.-> plan_gate_mirror
    plan_gate_mirror -.-> plan_devices
    plan_devices -.-> plan_overlap
    plan_overlap -.-> plan_threads
    plan_threads -.-> plan_spec
```
<!-- /dt:graph -->

### The facts

#### `plan.facts.settle` — Read available memory once it has stopped rising
- parent: —
- code: `core/src/io/memory_settle.cpp` · `settle_available`
- condition: `if (!rising) return r;`
- Before the probes, available memory is read every 150 ms while it still gains more than the
  larger of 64 MiB and 0.5% of the machine's memory, for at most 4 s. Every probe after it, the
  devices' free memory included, reads a machine that is no longer being handed memory back.
- A settled machine → one more reading, 150 ms. A machine still rising after 4 s → the plan runs
  on the latest reading, and the log says it was still rising.
- A falling reading is taken as it is.

#### `plan.facts.isolated` — Devices probed out of process
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (opt.isolated_probe_args)`
- yes → each non-host device is probed in a child (`cli.auto.isolated`). A device that crashes it
  is `usable = No`.

#### `plan.facts.isolated.alive` — The device still computes after its probe
- parent: `plan.facts.isolated`
- when: in the child
- code: `core/src/plan/isolated_probe.cpp` · `probe_one_device`
- condition: `if (!detail::device_computes(ggml_backend_dev_by_name(d.name.c_str()))) return false;`
- One addition on a backend opened anew. It fails → the child fails, and the device is `usable = No`:
  a backend can fail each graph of a lost device and leave the process running, with nothing measured.

#### `plan.facts.routing` — The model's own hit curve, when a routing record fits
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (opt.routing)`
- `attach_routing` (`core/src/plan/routing.cpp`) rejects a record in any of these cases, and the
  cache is then priced on the prior curve (`plan.prior-curve`):
  - it is empty;
  - it is from another model shape or top-k;
  - it has under 32 decode tokens;
  - its expert bytes are off by more than 1%.

#### `plan.facts.knobs` — Verdicts measured on this machine, this engine version
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (const MeasuredKnobs * k = find_measured_knobs(*opt.knobs, hardware_fingerprint(r.hw), version()))`
- found → `model.knobs` holds the earlier loads' rates and verdicts. Every rule that names a
  "measured" side reads them.
- not found → every knob is unmeasured.
- The match is exact: the hardware fingerprint and the engine version.

#### `plan.facts.drafter` — A draft model named without `--drafter` is a paired one
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `plan_on_facts`
- condition: `const bool paired_drafter = !cfg.spec.drafter_file.empty() && !cfg.spec.is_drafter();`
- A `drafter-file` with no `spec=drafter` (typed with `--auto`, or paired by the server) → the plan
  starts from a configuration without it, and `ModelProfile::drafter` (its size, blocks and
  `target_layers` from its header) makes it a side of `plan.spec`. The engine never looks for a file.

#### `plan.facts.head-file` — An MTP head's file named without `--mtp` is a paired one
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `plan_on_facts`
- condition: `const bool paired_head = !cfg.spec.mtp_head.empty() && !cfg.spec.is_mtp();`
- An `mtp-head` with no `spec=mtp` (typed with `--auto`, or named by a server's settings) → the plan
  starts from a configuration without it, and `ModelProfile::mtp_head_file` (its path and size) makes
  it the head side of `plan.spec`, which names the file again only where it arms it.

#### `plan.facts.gate` — Time the gate GEMV (route-ahead only)
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (cfg.moe.route_ahead > 0) probe_gate_gemv(r.hw, r.model);`
- It feeds `plan.gate-mirror`.

#### `plan.facts.stop` — A cancelled measurement stops at a stage boundary
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (!opt.stop || !opt.stop->load(std::memory_order_relaxed)) return false;`
- Check before each stage and after the rules. A running probe finishes; no next stage starts.
  Return a declined plan with the request unchanged and no partial rule decisions. The caller
  must not continue an auto-load after cancellation.

#### `plan.facts.storage` — Measure the storage
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (opt.probe_io) {`
- yes → the probe measures, on the expert file (unless `plan.facts.storage.known`):
  - the read rate per lane and slice;
  - whether direct I/O works;
  - whether the mapping serialises reads;
  - the refault rate.
- no (`--no-probe-io`) → storage is unprobed, and the rules that need it keep their defaults.
- The server always probes, or takes what it measured itself.

#### `plan.facts.storage.known` — Storage facts the front-end already measured
- parent: `plan.facts.storage`
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `if (opt.known_storage && opt.known_storage(file, known))`
- yes → those facts are used and the drive is not read.
- no → the probe measures.
- The server answers yes on an auto load, for a file it measured while running whose size and
  modification time have not changed (`server/storage_memo.h`). A plan a person asks for
  (`GET /api/plan`) always measures, and its result replaces the kept one. `bmoe-cli` always measures.

#### `plan.facts.backend-probe` — Check a backend module before entering its loader
- parent: —
- code: `core/src/plan/hardware_probe.cpp` · `load_module_logged`
- condition: `if (guard && !guard->begin(path, step)) return;`
- yes → skip this module and say why. The front-end remembers a timeout or crash. A child
  that could not start leaves no verdict.
- no → keep the registration order and the CPU variant choice. A parent load interrupted before
  it returned leaves a marker that makes the next start check the module again.

#### `plan.facts.backend-variant` — Pick a scored backend variant or the base module
- parent: —
- code: `core/src/plan/hardware_probe.cpp` · `choose_backend_module`
- condition: `if (variant.score > winner.score) winner = variant;`
- A bundled module family starts with its base file, if any. A higher positive score replaces it.
  Equal scores keep the first variant returned by the directory, as in ggml.
- If no supported variant or base exists, the family contributes no backend. A base file is
  opened only for the actual load. A variant the loader refuses or whose init export is missing
  does not take part in the choice.

#### `plan.facts.backends` — Which backend of a card the fitter sees
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `probe_and_plan`
- condition: `const BackendChoice backends = req.is_pinned("device-list") || req.is_pinned("devices") ? BackendChoice{}`
- pinned → the fitter sees what was pinned: the list (`--device-list`, or devices named in `--devices`),
  else llama.cpp's own.
- otherwise → `choose_backends`: one backend per physical card, the one at least 10% faster than
  the first (`plan.backends`).

#### `plan.fit.host-only` — A run on the cores is fitted on the cores
- parent: —
- code: `core/src/plan/placement_probe.cpp` · `probe_placement`
- condition: `if (host_only) {`
- `--devices cpu` pinned → the fitter is handed an empty device list, as the session's
  `open.load.cpu-only`: it projects the host alone and asks no device anything.
- otherwise → the backends of `plan.facts.backends`, or every device when that list is empty.
- Either way, where a device the fitter may put a layer on cannot write the KV cache's rows in its
  types (`SET_ROWS`, asked of the backend), the cache is fitted on the host (`offload_kqv` off), as
  `open.ctx.kv-host` opens it, and the outcome says which device refused.

### The rules

#### `plan.layout.narrow` — Re-place at the narrower width the plan chose
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `plan_layout`
- condition: `if (!req.is_pinned("ubatch") && placement.fitted && !placement.shared_memory_placement &&`
- The first plan narrowed the graph below the width the fitter placed. The fitter is asked again at
  that width, since a narrower graph frees device memory.
- fitted → `plan_run` again on that placement. The first plan's `ubatch` decision is carried over,
  and so is its width trial unless the second plan armed the device tier's, the shared-memory
  device's or the draft's side; the experts' copy's side yields to it.
- not fitted → the first plan stands.
- Either way the plan handed to the load times one side (`one_trial_a_load`, in validate()'s order:
  device tier, graph width, shared-memory device, draft, the experts' copy), its fallback too.

#### `plan.layout.dense` — A dense model split with a card: the width a request takes least time on
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `plan_layout`
- condition: `else if (plan.regime == Regime::NotMoe && !req.is_pinned("ubatch") && placement.fitted &&`
- It runs when some layer stays on the host. The fitter is asked at each halving of the width, down to
  `max(512, image floor)`, and each placement is priced on the request mix (`dense_split_seconds`): the
  host's layers copied to the card once a pass of the prompt, and every weight read once a decoded token.
- The widest width no other beats by 10% is taken: a narrower one → re-plan there, with `ubatch`
  Derived.
- The probed width is, or a rate was not measured → the wide graph, as placed first.

#### `plan.layout.whole` — Narrow the graph until the whole model fits the device
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `plan_layout`
- condition: `else if (!req.is_pinned("ubatch") && placement.fitted && !placement.shared_memory_placement &&`
- It runs when some expert layers stay on the host. The width is halved down to
  `max(512, image floor)`.
- The first width where every layer fits → re-plan there, with `ubatch` Measured.
- No progress, or no fit → the first plan.

#### `plan.layout.draft` — Place again with the draft the rules armed
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `plan_layout`
- condition: `if (!cfg.spec.enabled() && plan.config.spec.enabled() && placement.fitted) {`
- The rules armed a draft (`plan.spec`) on a placement the fitter made without it. The fitter is asked
  again with the draft armed, as for a draft typed for the run, so its block, its context and the
  target's hidden rows it reads have room on every device and are charged wherever the memory is.
- fitted → `plan_run` again on that placement; the draft, its decisions and the first plan's trial are
  carried over.
- not fitted → no draft: `spec` none, the trial's draft side cleared.

#### `plan.give-way` — Shrink checkpoints, then context, until the cache holds one token cycle
- parent: —
- code: `core/src/plan/auto_plan.cpp` · `give_way`
- condition: `if (plan.streaming_declined || !plan.config.moe.enabled || cycle == 0 || plan.cache_budget_bytes >= cycle)`
- The cache holds a token cycle, or nothing streams → the plan is unchanged.

#### `plan.give-way.checkpoints` — Halve the context checkpoints
- parent: `plan.give-way`
- when: cache under one cycle
- code: `core/src/plan/auto_plan.cpp` · `give_way`
- condition: `if (!req.is_pinned("ctx-checkpoints") && cfg.chatml && kept > 1) {`
- Halve the count down to 1, re-planning each time. The first plan whose cache clears one cycle
  wins.

#### `plan.give-way.ctx` — Halve the context
- parent: `plan.give-way`
- when: still under one cycle
- code: `core/src/plan/auto_plan.cpp` · `give_way`
- condition: `if (req.is_pinned("ctx-size") || given / 2 < (int) floor) return plan;`
- Halve `n_ctx` down to `max(4096, ctx_for_clients)` (16384), re-probing the placement each time.
  In effect only a context of 32768 or more shrinks.
- The first plan that clears wins. Nothing clears → the original plan, and the halved checkpoints
  are discarded too.

#### `plan.prior-curve` — No measured curve: price the cache on the prior
- parent: —
- code: `core/src/plan/planner.cpp` · `plan_run`
- condition: `if (!model.hit_curve.credited() && model.is_moe && model.expert_bytes > 0 && model.token_cycle_bytes > 0) {`
- The prior is `hit = max(held, 0.92 (1 - exp(-cycles / 2.25)))`. The rest of the plan is the same.

#### `plan.backends` — One backend per card
- parent: —
- code: `core/src/plan/planner.cpp` · `plan_run`
- condition: `if (req.is_pinned("device-list") || req.is_pinned("devices"))`
- pinned → every device.
- otherwise → the backends `choose_backends` leaves out are dropped from the facts. `device_list`
  is set, Measured.

#### `plan.held-whole` — Shared memory: hold the whole model on the device, streaming as the fallback
- parent: —
- code: `core/src/plan/planner.cpp` · `plan_from`
- condition: `if (!devices_share_host_memory(hw) || projected.fitted || room == 0) return shared_device_cache(std::move(p), base, hw, model, projected, req, pol);`
- It runs after a plan that streams experts, on a machine whose devices share host memory
  (Apple, an iGPU), when the model fits the memory it can hold.
- A second `plan_once` with the whole room → when it places everything on one device without
  streaming, that plan wins, with `fallback` = the streaming plan. `open.entry` falls back to the
  streaming plan if the device's answers are not confirmed. When it places the model on no device,
  the streaming plan carries a `held-whole off` line: the memory the plan read, the streaming
  plan's ceiling, why the whole-model pass refused, and the rates earlier loads measured.
- Pinned `moe-stream` or `cache-mb` → the streaming plan.
- Wherever this node keeps the streaming plan, `plan.shared-cache` weighs it next.

#### `plan.shared-cache` — Shared memory: a streamed model's experts computed on the device, from a cache filled in place [EXPERIMENTAL]
- parent: —
- code: `core/src/plan/rule_shared_device.cpp` · `shared_device_cache`
- condition: `if (p.regime != Regime::ExpertsStream || !p.config.moe.enabled || p.streaming_declined || !m.is_moe) return p;`
- It runs on a plan that streams experts, on a machine whose devices read the host's memory, when no
  whole-model placement was taken (`plan.held-whole`).
- The device must execute the model's expert matmul, also over a view of a larger tensor as the cache
  binds its slots (`computes_cached_experts`), with the cores' result, not have differed from
  the cores on this model before (`device_answer`), and have measured dense and expert rates; nothing is pinned among `moe-stream`, `gpu-layers`, `tensor-overrides`,
  `device-cache-mb`, `device-split`, `cache-mb`; no other cross-load decision is pending.
- Where the only device left out refuses just the view, the plan says so on `device-cache-mb` and the
  stream stays on the cores.
- Devices named to write the answer are the only candidates, and the one taken is not weighed: the
  device side wins unless its loads failed here. A prompt device pinned elsewhere leaves none.
- Each device left out is recorded with why (`Plan::kept_out`), which `plan.devices.unused` reads.
- Both sides are priced: the stream at its own allocation, the device from its rates, the model's hit
  curve at the stream's cache size and the storage rate at the expert slice. A side a load measured
  (`device_cache_tps`, `no_device_cache_tps`) stands at its measurement; where the caller typed a draft,
  at what its drafting loads decoded (`device_cache_draft_tps`, `no_device_cache_draft_tps`), and the
  device's price is then the draft's verify (`drafting_rate`).
- The device side counts the draft it would serve with: `plan.shared-cache.draft`.
- Where both sides served prompts here (`device_cache_prompt_tps`, `no_device_cache_prompt_tps`), each
  side is a request's time instead: its decoded tokens at the side's decode rate and the prompt tokens
  this machine's requests bring with each (`request_mix`) at its prompt rate (`request_costs`,
  `bmoe/serving_side.h`), but only where the two prompt rates were measured on prompts alike in
  length (`prompt_lengths_alike`, `*_prompt_at`, within a doubling) and alike to a request's
  (`prompt_rate_answers`); otherwise the decode decides, less what the device's prompt lags by
  (`plan.shared-cache.prompt-lag`).
- The cache is the stream's cache, less what the ceiling was raised by for offering it to the kernel
  (`Ledger::offered_raise`: a device buffer cannot be dropped, so the margin stands whole), plus the
  device's private share, held to what the device's backend
  says it can take (`device_bound`: `memory_free` less the fitter's margin; 0 states nothing) less what
  every layer holds there beside it: the weights the experts leave, the context and the compute buffer
  (`held_with_every_layer`). Held below a token cycle by that bound → the stream, with a line that says so.
- The device wins past the stream by `min_backend_win` once a side is measured, and on two prices alone
  the faster price wins → every layer on it, the experts
  overridden to the host, the stream's cache becomes `device_cache_mb`, `device_cache_fill_lanes` =
  the storage's best lanes and `device_cache_read_ahead` = the model's top-k (each unless pinned),
  `device_cache_lend` (unless pinned) where the cache plus the small batches' device buffers fit in the
  device's largest buffer (`buffer_max_bytes`; unread → off), with `n_ubatch` widened to the widest graph
  whose buffers fit in the cache plus the small batches' buffers (unless `ubatch` is pinned), `trial.device_tier = 1`,
  `trial.answer_device` unless confirmed, `fallback` = the streaming plan. The ledger follows: the
  cache's row is its share of this pool, locked, and the prefill device's rows leave it (#927).
- Otherwise the stream stays, timed as it serves (`trial.device_tier = 0`).

#### `plan.shared-cache.draft` — The device side is weighed with the draft it would serve with
- parent: `plan.shared-cache`
- when: no draft typed, the cache not sized by hand
- code: `core/src/plan/rule_shared_device.cpp` · `shared_device_cache`
- condition: `if (!typed && !sized_by_caller) {`
- condition: `with_draft = choose_spec(drafting, base, hw, m, projected, req, pol);`
- `plan.spec` is asked on the device side as it would serve. Where it arms a draft, this side is weighed
  at that draft's rate: measured by a load here (`spec_tps`, `drafter_tps`), else priced from the routing
  record. An untimed pair that wins on its price is served by one load, which times it; measured slower
  than the stream, the stream is back on the next.
- The stream has no such rate: a verify widens the reads from the file, and `plan.spec` arms none there.
- No draft, one that failed to open twice, a session that samples, or a draft with no price → the side
  stands at its rate alone.
- A plan made again with a draft file armed (`plan.draft-home`) reads that draft's rate the same way.

#### `plan.shared-cache.prompt-lag` — A device slower on prompts, before any load timed one there
- parent: `plan.shared-cache`
- when: no two timed prompts to weigh
- code: `core/src/plan/rule_shared_device.cpp` · `shared_device_cache`
- condition: `const RequestCosts rc = add_prompt_lag(`
- The device computes every prompt there. The stream's prompts are computed by the prefill device the
  streaming plan armed, else by the cores (`prompt_rate`). Both rates are the probe's, on a real layer of
  this model as wide as a prompt (`wide_matmul_gibs`, `host_wide_matmul_gibs`).
- The device is slower → a request there costs the difference more, for the prompt tokens this machine's
  requests bring with each decoded one (`prompt_lag_seconds`, `add_prompt_lag`, `bmoe/serving_side.h`).
- As fast or faster, or a rate not probed → nothing is added: a price of the compute alone is the least a
  prompt can take, so it rules a side out and never recommends one.
- Two prompts timed here on alike lengths are weighed as timed, and this is not read.

#### `plan.shared-cache.copied` — No fill lanes: the cache's misses priced as the copy they are
- parent: `plan.shared-cache`
- when: the cache side is priced (and wherever a draft's step cost reads a device cache's miss path)
- code: `core/src/plan/cost_model.cpp` · `miss_read`
- condition: `if (fill_lanes == 0) {`
- No fill from the file (`device_cache_fill_lanes` 0, typed by hand): the cache copies each miss out of
  the model's mapping, whose expert pages were handed back → a miss is priced at what a decode here
  measured (`decode_fault_s` over `mapped_copy_fault_bytes`, `plan.read-rate`), else at the storage
  probe's timing of that copy (`mapped_copy_mibs`), else at the storage's one-lane rate at the expert
  slice, and the plan's words say which. No read-ahead.
- Otherwise the misses are priced on the fill's lanes (the storage's best count, or the count a
  configuration sets): in place, or staged (`plan.shared-cache.staged`).

#### `plan.shared-cache.staged` — A device the host cannot write in place: its misses staged and uploaded
- parent: `plan.shared-cache`
- when: the cache side is priced on fill lanes
- code: `core/src/plan/cost_model.cpp` · `miss_read`
- condition: `if (dev.miss_fill == MissFill::Staged) {`
- The device's backend exports no in-place write of its buffers (`miss_fill`, asked of its registry in
  `probe_devices`): llama.cpp reads each miss into host staging on the fill's lanes and uploads it →
  priced at the lanes' rate and the device's upload rate from its own host memory
  (`upload_rate_gibs`, measured for such a device even on a shared pool), one after the other; with
  the upload unmeasured, at the read alone, said so. No read-ahead (only a cache filled in place reads
  ahead).
- InPlace or Unknown → the lanes' rate into the slots, with read-ahead.

#### `plan.record-unstreamed` — A run that does not stream records its routing where no record exists
- parent: —
- code: `core/src/plan/rule_cache_warm.cpp` · `choose_record_unstreamed`
- condition: `if (!req.measure_knobs || !m.is_moe || c.moe.enabled || c.moe.routing_record_tokens <= 0) return;`
- Asked by `plan_run` last. Only the streamer observes the routing by itself, so a run that serves
  from a device expert cache or holds the model whole records nothing. Where the front-end keeps
  records and the model has no record of its own (`hit_curve.measured` false) → `record_unstreamed`
  on: one barrier per MoE layer per token until the record is full. The next plan prices the cache
  and the drafts (`plan.spec`) on it. A pinned `record-unstreamed` is kept.
- Only on a load that times nothing (no trial of any kind and no answer check): a rate measured beside
  the barriers would carry them. Until then the loads that time a side decide unpriced.

#### `plan.cache-warm` — A device expert cache warmed at load from the model's routing record [EXPERIMENTAL]
- parent: —
- code: `core/src/plan/rule_cache_warm.cpp` · `choose_cache_warm`
- condition: `if (c.moe.device_cache_mb <= 0 || m.hottest.empty() || !m.hit_curve.measured) return;`
- Asked by `plan_run` on any plan with a device expert cache and a routing record
  of the model's own (`ModelProfile::hottest`, `hottest_experts`). `device-cache-warm` pinned → the
  caller's, with the record's experts where it is on.
- The cache lent to prompts (`device_cache_lend`) → off: a wide pass empties it before the first answer.
- The miss path unpriced (`step_rates`) → off.
- Priced: the hottest experts the cache holds, filled at load at the last warm's measured rate
  (`MeasuredKnobs::warm_experts`, `warm_s`), or on the miss path before any, against the same bytes on
  the miss path at the share of the record's cold misses that are first touches (its decoded experts'
  bytes over its missed bytes, capped at 1). The saving is never priced below the fill's measured rate
  per byte: a miss moves the same bytes from the same place. The fill inside the margin of what it saves → on, with
  the record's list (`device_cache_warm_experts`), on the load that times the cache's side too.
  Otherwise → off.

#### `plan.failed-width` — A device that failed under the graph is handed half its width
- parent: —
- code: `core/src/plan/rule_graph_width.cpp` · `cap_failed_width`
- condition: `if (failed <= 0 || req.is_pinned("ubatch")) return;`
- Asked by `plan_run` right after the placed plan, before every later rule, so none widens past it.
- An earlier load of this model on this machine recorded a compute backend failing while a device ran
  its graph (`MeasuredKnobs::device_failed_width`, the narrowest such width; `req.backend-failed`) →
  where a device computes part of the graph (layers on a device, a prefill device or a device expert
  cache) and the graph is wider than half that width → `ubatch` is half of it, a Measured decision that
  says so. The placement is taken at the narrower width (`Placement::at_width`): narrower only gives
  compute buffers back. A width trial armed against the wider width is disarmed: neither side runs.
- A `ubatch` typed by hand stands. Nothing recorded → nothing changes.

#### `plan.unplannable` — Nothing to plan: unknown model, dense model, unknown memory
- parent: —
- code: `core/src/plan/rule_residency.cpp` · `declines_unplannable`
- condition: `if (!s.model.ok) {`
- condition: `if (!s.model.is_moe) {`
- condition: `if (s.hw.residency_budget == 0) {`
- An unreadable model or unknown memory → regime Unknown, streaming declined.
- A dense model → regime NotMoe, streaming declined, and the fitter's placement is applied
  (`place_dense`). The shared device then gets its chance (`plan.shared`).
- Declining clears every streaming-only knob: overlap, the predictors, route-ahead and row
  streaming. Nothing past this node runs for these plans: no threads, no device checks.

#### `plan.tier` — Device memory as a tier of the expert cache
- parent: —
- code: `core/src/plan/rule_device_tier.cpp` · `device_tier_eligible`
- condition: `if (!pl.fitted || pl.n_gpu_layers <= 0 || !m.is_moe || m.n_moe_layer == 0) return false;`
- It applies to a device with memory of its own, once every layer's dense part is on it. The
  device's spare memory then holds experts (`device_cache_mb`, llama.cpp's MoE cache), less a typed
  draft's bytes and what the backend takes for itself: what a pass as wide as the graph takes while it is
  computed (`ComputeDevice::pass_work_bytes`, probed), and what the device kept after a context on an
  earlier load (`MeasuredKnobs::device_pool_residue_mb`, left as `device_cache_headroom_mb`).
- It returns early in any of these cases:
  - `device-cache-mb`, `gpu-layers` or `tensor-overrides` is pinned;
  - overlap is pinned on;
  - some dense layers are on the host;
  - no expert layer is left on the host;
  - the budget is under one token cycle;
  - no device runs the expert op correctly.
- A draft typed for the run (`spec`) is charged before the budget (`draft_device_bytes`: its weights, KV
  and compute at its width), since it opens on the device after the fitter's placement.

#### `plan.tier.rates` — The device must read experts faster than the host
- parent: `plan.tier`
- when: a device qualifies
- code: `core/src/plan/rule_device_tier.cpp` · `choose_device_tier`
- condition: `if (rates.device <= rates.host * (1.0 + (double) s.pol.min_backend_win)) {`
- not 10% faster → `device_cache_mb = 0`, Measured.

#### `plan.tier.measured` — Cache on the device or not: priced, then measured
- parent: `plan.tier.rates`
- when: faster
- code: `core/src/plan/rule_device_tier.cpp` · `device_tier_priced`
- condition: `if (fitter_wins && lost(mk.device_cache_unviable)) {`
- condition: `if (fitter_wins) {`
- Each side's rate is the measured tps where one exists, else the price. The cache is the side in
  force and the fitter's placement the challenger (`challenger_wins`, `bmoe/serving_side.h`).
- Each side is a request's time (`request_costs`): its decode, and where both sides served prompts
  here (`device_cache_prompt_tps`, `no_device_cache_prompt_tps`) the prompt tokens this machine's
  requests bring per decoded token (`request_mix`) at its prompt rate, where the two prompt rates were
  measured on prompts alike in length (`prompt_lengths_alike`) and to a request's (`prompt_rate_answers`);
  otherwise the decode alone.
- Device cache lost to failures (2 or more), the fitter's placement not → off.
- The fitter's own placement serves a request 10% faster → off. With no measured tps for it,
  `trial.device_tier = 0` times it on this load.
- Both lost → the cache stands.
- Otherwise → the cache is armed. With no measured tps for it, `trial.device_tier = 1`.

#### `plan.tier.arm` — Arm the device cache
- parent: `plan.tier.measured`
- when: cache wins
- code: `core/src/plan/rule_device_tier.cpp` · `arm_device_tier`
- condition: `if (tier.resplit) {`
- Every expert layer goes to the host overrides, and the cache is armed on the device.
- A better split across cards is applied when it holds more.
- A draft file the run names is placed later, by `plan.draft-home`.
- Overlap, two-wave and the overlap trial go off: they do not combine with a device cache.

#### `plan.width` — The graph width (`n_ubatch`)
- parent: —
- code: `core/src/plan/rule_graph_width.cpp` · `choose_graph_width`
- condition: `if (s.req.is_pinned("ubatch")) {`
- The width is the widest graph whose compute buffers fit two limits:
  - 10% of the holdable memory;
  - on a device short of memory, its share.
- It is bounded at 8192 when a device computes the graph, and never narrower than 512 or an
  image's floor.
- Pinned, or the placement unprobed → the default.

#### `plan.draft-home` — A draft file goes on the device that computes it fastest
- parent: —
- code: `core/src/plan/rule_draft_home.cpp` · `place_draft_file`
- condition: `if (!knob.on_devices || s.req.is_pinned(knob.param)) return;`
- Asked after `plan.width`, on any side that serves, where the run names a draft file (an MTP head
  file, a draft model) and its placement (`mtp-head-on-devices`, `drafter-on-devices`) is not pinned.
  Where every device reads the host's memory → nothing: one pool.
- The devices weighed: with memory of their own, faster than the host on dense weights (the measured
  rates, `dense_rates`), fastest first; a pinned `draft-device` is the only one.
- The pass on each home (`draft_pass_seconds`): what a load that drafted there measured at this width
  (`MeasuredKnobs::drafter_pass_*`), else the slower of reading its weights one token wide and
  computing the block (`1 + draft` positions) at the processor's wide rate. A host pass with neither
  → not weighed: the fastest device that holds the draft takes it.
- Beside a device expert cache: the cache gives the weights and the draft's KV (on several cards, by
  that card's share) and keeps one token cycle. With a routing record, the verify at the cache that is
  left is priced against the faster pass, and where it costs more → the host. Without one → the device.
- Elsewhere: a device with the room the plan leaves free (`Placement::device_spare`) → the fastest such,
  unpriced. Short of it, whole layers' experts there move to the host, lowest first, priced as a
  verify's share of them read on the host (and from flash where the host would hold more than it may).
  The cheapest device whose pass and room cost less than the host's pass → there; otherwise → the host.
- Several devices of their own → `draft-device` names the one chosen.

#### `plan.width.bound` — The device bound or the full width: weigh across loads
- parent: `plan.width`
- when: not pinned
- code: `core/src/plan/rule_graph_width.cpp` · `choose_graph_width`
- condition: `if (bound > 0 && w == top && top < full) {`
- condition: `if (w == full) {`
- At the device bound, or at the full width → `plan.width.loads` may still pick the narrow side.
- Narrowed for memory → that width, and the loads are not weighed.

#### `plan.width.loads` — Narrow (layers on the device) or wide (prompts faster)
- parent: `plan.width.bound`
- when: bound or full
- code: `core/src/plan/rule_graph_width.cpp` · `width_across_loads`
- condition: `if (s.req.is_pinned("ubatch") || devices_share_host_memory(s.hw) || !pl.fitted || pl.n_gpu_layers == 0 ||`
- condition: `if (same && (lost(mk.narrow_unviable) || lost(mk.wide_unviable))) {`
- The narrow width frees device memory for more layers or cache. The wide one prefills faster.
- A side lost twice loses.
- Otherwise each side is priced on the request mix this model has served (a prior of 4096-token
  prompts and 300-token answers, until measured), and measured rates correct the prices.
- Unless the device tier is timing (`trial.device_tier >= 0`), `trial.width_narrow` is set; an
  unmeasured winner sets `trial.width_side`.

#### `plan.regime` — Does the model fit, stream its experts, or not even hold its dense part?
- parent: —
- code: `core/src/plan/rule_residency.cpp` · `residency_regime`
- condition: `s.held_all() <= s.usable ? Regime::Fits : s.held_dense() <= s.usable ? Regime::ExpertsStream : Regime::DenseOversized;`
- `usable` is the holdable memory less a margin. The margin depends on how the system overflows:
  10% when it compresses, 4% when it swaps, 20% when it kills, 15% otherwise, and never under
  256 MiB.
- A whole-room pass (`plan.held-whole`) is Fits.
- Fits, but reclaim is cheap (compress, refault) and the air left is under a fifth of what the model
  holds (`fits_air_ratio`) → demoted to ExpertsStream or DenseOversized.

#### `plan.placement` — Apply the fitter's placement
- parent: —
- code: `core/src/plan/rule_residency.cpp` · `apply_placement`
- condition: `if (!placement.fitted) {`
- fitted → `n_gpu_layers`, `buft_overrides` and `device_split` come from the placement (or from
  `plan.tier.arm`), and `n_ctx` comes from the placement unless pinned.
- not fitted → the configuration as given.

#### `plan.layers-home` — Price bringing the split layers home to the host
- parent: —
- code: `core/src/plan/rule_layers_home.cpp` · `price_layers_home`
- condition: `if (!s.home.considered || !pl.fitted || pl.n_gpu_layers == 0 || m.n_layer == 0) return;`
- It looks at split layers: the fitter put their dense part on a device and their experts on the
  host, so each costs two crossings a token.
- Unmeasured, or the device side (its matmuls plus the hops) costs at most 10% more than the same
  matmuls on the host → the split stands.
- The device side costs more than that, and each device can hold its whole layers at the top → bringing the split layers onto the host whole is a ledger candidate
  (`plan.ledger`).
- When the ledger funds it → the whole plan is made again on that placement (`plan.layers-home.funded`).

#### `plan.staging` — Copy the experts into the device's host buffer
- parent: —
- code: `core/src/plan/rule_expert_staging.cpp` · `choose_expert_staging`
- condition: `if (moe.device_cache_mb <= 0 || s.p.regime != Regime::Fits || s.req.is_pinned("expert-host-buffer")) return;`
- It applies to a resident model with a device cache, where the device has host memory of its own
  and the copy fits.
- Both sides timed by loads (`staging_tps`, `no_staging_tps`) → the faster serves, whatever the
  probe reads.
- One side timed → this load serves the other, with `trial.staging_side` set, unless another side is
  being timed or the load drafts (`spec.enabled()`), which then serves the timed side again. A side
  another stage arms later on the same load wins over it (`one_trial_a_load`): the copy's waits.
- Nothing timed → the copy (`expert_host_buffer = <device>`), unless the mapping uploaded 10% faster;
  the load times its side, unless another side is being timed or it drafts.

#### `plan.staging.drafting` — A draft armed after the copy's rule times nothing for the copy or width
- parent: `plan.staging`
- code: `core/src/plan/planner.cpp` · `plan_run`
- condition: `if (p.config.spec.enabled()) {`
- The draft is decided last (`plan.spec`), after the copy's and width's rules armed their trials. A load that drafts
  keeps no rate for those sides (`record_side_rate`) → both trials are dropped, and the load
  serves the sides those rules chose. Left armed, the trial came back on every load and never
  closed.

#### `plan.resident` — The model is held resident: no streaming
- parent: —
- code: `core/src/plan/rule_residency.cpp` · `declines_residency`
- condition: `if (s.placement.fitted && s.host_layers == 0) {`
- condition: `if (s.p.regime == Regime::Fits) {`
- Every expert layer is on devices, or the model fits → streaming is declined. Three stages then run
  and end the plan: `plan.shared`, `plan.devices` and `plan.threads`. `plan.spec` asks after it, on
  every plan.

#### `plan.shared` — A shared-memory device computes the whole resident model
- parent: `plan.resident`
- when: resident
- code: `core/src/plan/rule_shared_device.cpp` · `choose_shared_device`
- condition: `if (s.placement.fitted || !s.devices_share_host_memory) return;`
- It is for an iGPU or Metal, when no other side is being timed. A candidate is refused in any of
  these cases:
  - its answers differed before;
  - it is unusable;
  - it fails the identity checks;
  - it needs repacking;
  - it lacks the expert op;
  - the model plus its compute does not fit with air;
  - the model whole, its context and compute buffer are past what its backend says it can take
    (`memory_free`, less the fitter's margin: `device_bound`; a backend that states 0 is not asked).
- The fastest candidate left is the one weighed.
- Pinned `devices` or `device-list` → kept, except devices named to write the answer: they are the
  only candidates.

#### `plan.shared.named` — A device named to write the answer is not weighed
- parent: `plan.shared`
- when: a candidate
- code: `core/src/plan/rule_shared_device.cpp` · `choose_shared_device`
- condition: `if (named) {`
- It runs after the test for a device whose loads failed here, which keeps the cores for a named device
  too. Named → every layer on it, its answers checked at load as for any device not yet confirmed.

#### `plan.shared.sides` — Device or cores: lost, unmeasured, priced
- parent: `plan.shared`
- when: a candidate
- code: `core/src/plan/rule_shared_device.cpp` · `choose_shared_device`
- condition: `if (challenger_wins({0.0, device_lost}, {0.0, cores_lost}, m)) {`
- The device is the side in force (`challenger_wins`). The device lost twice and the cores not →
  cores, until it reports more free memory than at the failure by
  `PlannerPolicy::shared_device_regrowth`. The cores lost twice → device, both lost included.
- Not both measured → device, with `trial.shared_device_side = 1`, so this load times it. The answer
  is checked too (`trial.answer_device`, `open.answer-check`).
- Both measured, or priced → the faster by 10%. On the device, `n_gpu_layers = all` and
  `device_split = {dev}`. Unless already confirmed, the device's answers are checked at load.

#### `plan.dense` — How the dense weights are held
- parent: —
- code: `core/src/plan/rule_ledger.cpp` · `choose_dense_policy`
- condition: `if (hw.reclaim_exempt_max > 0 && hw.lockable_bytes_known && hw.anon_overflow == Overflow::Compress) {`
- On a system that compresses, with lockable memory known → Pinned, as a candidate settled by the
  ledger (`plan.dense.settle`).
- Otherwise → Anonymous: read once into private memory. The planner never picks Mmap.

#### `plan.decode-cost` — Calibrate the price on what an earlier load measured
- parent: —
- code: `core/src/plan/rule_ledger.cpp` · `calibrate_decode_cost`
- condition: `if (mk.decode_gpu_layers != c.n_gpu_layers || (mk.decode_device_cache_mb > 0) != (c.moe.device_cache_mb > 0)) {`
- Measured on the same placement → the compute price and the hit credit are scaled to the measured
  ones (`compute_scale`, `hit_scale`).
- Another placement → unchanged.

#### `plan.read-rate` — Price flash at the rate a decode here read it
- parent: —
- code: `core/src/plan/planner.cpp` · `calibrate_storage`
- condition: `if (best == 0 || probe <= 0.0 || lanes != mk.decode_io_lanes) {`
- Only where an earlier load read on lanes (`MeasuredKnobs::decode_read_mibs`).
- Another lane count than this plan's, or no probed rate → the probe's rate stands.
- Same lanes → `StorageFacts::rate_scale` = the decode's rate over the probe's, never above 1 (a decode
  faster than the probe was served from the file cache). Every flash price reads it.
- The decode's fault cost (`decode_fault_s`) is carried to `StorageFacts`, where `miss_read` prices a
  copied miss at it.

#### `plan.prefill` — A prefill device (prompts on a device, answers on the cores)
- parent: —
- code: `core/src/plan/rule_prefill.cpp` · `plan_prefill`
- condition: `if (s.req.is_pinned("prefill-device")) {`
- condition: `if (p.config.moe.device_cache_mb > 0) {`
- Pinned, or a device cache armed → off.

#### `plan.prefill.survey` — Which device, if any, prefills faster
- parent: `plan.prefill`
- when: not pinned
- code: `core/src/plan/rule_prefill.cpp` · `plan_prefill`
- condition: `if (v.n_accel == 0) {`
- The first of these that applies decides:
  1. no device, or all broken → off;
  2. refused for this model (it failed its check, or was armed unconfirmed twice) → off;
  3. cannot address one expert at a time (buffer layout pads or re-lays out an expert tensor) → off;
  4. wide matmuls unmeasured → off;
  5. wrong results → off;
  6. not 10% faster than the host on a long prompt (the layer timed 512 tokens wide, the
     narrowest graph a plan computes one in) → off;
  7. a conflict: device layers, row streaming, a draft as wide as the prefill floor, decide's
     prefix cache, a width or context under the floor → off;
  8. otherwise → `plan.prefill.fit`.

#### `plan.prefill.fit` — Fit the prefill device's slots
- parent: `plan.prefill.survey`
- when: a faster device
- code: `core/src/plan/rule_prefill.cpp` · `fit_prefill_device`
- condition: `if (!own_short && keeps_cache && keeps_dense && fits_held && armed.turn_fits) {`
- It tries 2 expert slots, then 1. The first count kept is the one that:
  - keeps the expert cache;
  - keeps the dense pin and cache lock;
  - fits the memory it can hold.
- A count that only fits by giving up cache is a trade. It is priced on the model's request mix,
  and taken only if it wins by 10%.
- None → off.
- Armed → `prefill.device`, best-effort, the slot count, and slots taken per prefill. The width is
  bounded to the device's pass.

#### `plan.layers-home.funded` — The ledger funds the layers' move: re-plan on it
- parent: `plan.layers-home`
- when: priced
- code: `core/src/plan/planner.cpp` · `plan_once`
- condition: `if (alloc.layers_home) {`

#### `plan.ledger` — Spend the memory: the allocator
- parent: —
- code: `core/src/plan/allocate.cpp` · `spend_ranking`
- condition: `if (k.curve_piece > 0 && !curve_open) continue;`
- Every group is priced: experts on the stream, embeddings, tables, layers home. Its seconds saved
  per byte held give its density.
- The budget is spent densest first. The expert cache takes concave pieces of its hit curve, never
  under one token cycle. Whole groups go in only if they fit.
- `bound_cache` then gives the cache the remainder. It may lock the cache (`cache_pin`), or offer it
  as discardable memory. A cache the ranking left off stays off (under one token cycle), unless the
  lock or offer raise carries it past the floor (`cache-raised`). A person's `--cache-ceil-mb`
  bounds the cache the plan sizes (`cache-ceil-mb`); a pinned `--cache-mb` is left whole.

#### `plan.dense.over` — A plan over its ceiling pins nothing
- parent: `plan.dense`
- when: Pinned candidate
- code: `core/src/plan/rule_cache.cpp` · `settle_dense_pin`
- condition: `if (alloc.dense_pinned && ledger.held > ledger.holdable_cap && !s.req.is_pinned("dense-weights")) {`
- The ledger holds more than `holdable_cap` (the dense policy copies what the budget had no room for,
  a prefill device the caller set, a context that takes the ceiling) → Anonymous, the dense rows unlocked:
  the difference can then be compressed or reclaimed from this run instead of taken from the rest of
  the system (#927). A dense policy the caller set is kept.
- Otherwise `plan.dense.settle`.

#### `plan.dense.settle` — Keep the dense pin only if the ledger could pin it
- parent: `plan.dense`
- when: Pinned candidate, within the ceiling
- code: `core/src/plan/rule_cache.cpp` · `settle_dense_pin`
- condition: `if (alloc.dense_pinned) {`
- pinned → Pinned. not → Anonymous.

#### `plan.tables` — Leave the embedding tables mapped
- parent: —
- code: `core/src/plan/rule_cache.cpp` · `settle_mapped_tables`
- condition: `if (ranked_resident && (charged || fits_uncharged)) return;`
- Under Anonymous/Pinned, the tables are copied only when the ledger ranked them resident and
  funded them. Otherwise `dense_mapped` = the embedding tables, which stay mapped.

#### `plan.cache-lock` — Lock the cache only if the ledger could lock it
- parent: —
- code: `core/src/plan/rule_cache.cpp` · `settle_cache_lock`
- condition: `if (!s.req.is_pinned("cache-pin") && c.moe.cache_pin && !attempt && !cache_by_caller) {`
- A discardable cache → unchanged. Otherwise `cache_pin_fit` follows the ledger's attempt, and
  `cache_pin` goes off when no lock was attempted.

#### `plan.cache` — Stream, and with what cache
- parent: —
- code: `core/src/plan/rule_cache.cpp` · `size_cache`
- condition: `if (cycle == 0) {`
- condition: `if (s.req.is_pinned("moe-stream") && !p.config.moe.enabled) {`
- condition: `} else if (budget < cycle) {`
- No token cycle → decline (nothing to stream).
- Streaming pinned off by the caller → decline, priced as the mapped file.
- Budget under one cycle:
  - unpriced storage → decline;
  - otherwise → stream with no cache (`cache_mb = 0`).
- Otherwise → `moe.enabled`, with `cache_mb` = the ledger's budget, forced past the 1500 MiB floor
  when smaller.
- A pinned `cache-mb` is kept.

#### `plan.io-lanes` — Read lanes
- parent: —
- code: `core/src/plan/rule_io_runtime.cpp` · `choose_io_lanes`
- condition: `if (want > 0) {`
- measured → the fewest lanes within 95% of the best rate for an expert slice, from 1 to 8.
- unmeasured → the default.

#### `plan.direct-io` — Direct I/O
- parent: —
- code: `core/src/plan/rule_io_runtime.cpp` · `choose_direct_io`
- condition: `if (s.hw.storage.direct_ok == Tri::Yes) {`
- It works → on. It failed → off. Unprobed → unchanged.

#### `plan.release-mmap` — Hand the model's mapping back
- parent: —
- code: `core/src/plan/rule_io_runtime.cpp` · `choose_release_mmap`
- condition: `if (!safe_shape) {`
- condition: `} else if (card_holds_model(s)) {`
- condition: `} else if (storage.mapping_serialises_reads == Tri::Yes) {`
- Unsafe shape (a tied output head, MTP in use, dense under Mmap or some tables mapped) → a note.
  The field is not written.
- A card with memory of its own holds part of the model (layers placed on it, or a device expert
  cache; a prefill device alone does not count) → a note: the mapping stays. The field is not written.
- The mapping serialises reads → `release_mmap = true`.

#### `plan.lossy` — Lossy knobs stay off
- parent: —
- code: `core/src/plan/rule_io_runtime.cpp` · `disarm_lossy`
- condition: `if (lossy_pinned) {`
- Pinned → kept. Otherwise → `drop_cold_frac`, `substitute_lambda` and `route_ahead` are 0. The
  planner never arms a lossy knob.

#### `plan.gate-mirror` — Route-ahead's gate: int8 or float, as timed
- parent: —
- code: `core/src/plan/rule_io_runtime.cpp` · `choose_gate_mirror`
- condition: `if (f > 0.0 && q > 0.0) {`
- It is reached only with a pinned route-ahead. Both timed → int8 when it is no slower. Otherwise
  → auto, timed at load (`open.hook.gate-mirror`).

#### `plan.devices` — Leave out failed devices; no device in use → CPU only
- parent: —
- code: `core/src/plan/rule_devices.cpp` · `leave_out_failed_devices`
- condition: `if (!broken.empty()) {`
- A device whose probe failed:
  - pinned devices → a note;
  - layers on devices and survivors left → `device_list` = the survivors;
  - otherwise → `device_use = cpu` (unless a prefill device is set), and no device layers.
- With no device used at all (no layers, no prefill device, devices not pinned) →
  `device_use = cpu`.

#### `plan.devices.unused` — A device named to write the answer that got no layer
- parent: `plan.devices`
- when: devices named by hand
- code: `core/src/plan/rule_devices.cpp` · `note_unused_named_devices`
- condition: `if (!answer_devices_named(req, c) || (c.n_gpu_layers != 0 && c.device_split.empty())) return;`
- It runs last, on the finished plan. A named device with no layer → the `devices` line, marked
  `unmet`: why, and what writes the answer instead. Why, in order: the layers are on another device; it
  failed its check; a prompt device named elsewhere; a setting of the person's that keeps the model with
  the cores; what the rule that weighed it recorded (`Plan::kept_out`).

#### `plan.overlap` — Overlap I/O with compute
- parent: —
- code: `core/src/plan/rule_io_runtime.cpp` · `note_overlap`
- condition: `if (c.moe.device_cache_mb > 0) return;`
- condition: `if (mk.overlap >= 0 && overlap_switchable(c)) {`
- Pinned → kept. With a device cache → unchanged (already off).
- A measured verdict on the CPU alone → that verdict.
- Not measured, and the run can keep records → `trial.overlap = true`, so this load times both.
- The plan never turns overlap on without a verdict.

#### `plan.overlap.prompts` — Overlap would keep prompts off the device
- parent: `plan.overlap`
- when: not pinned
- code: `core/src/plan/rule_io_runtime.cpp` · `overlap_keeps_prompts_on_host`
- condition: `if (!c.moe.overlap || offloads_wide_matmuls(c)) return false;`
- Overlap streaming next to device layers, with no prefill device, would disable llama.cpp's op
  offload (`cfg.wide-matmuls`) → overlap off.

#### `plan.threads` — Threads
- parent: —
- code: `core/src/plan/rule_threads.cpp` · `choose_threads`
- condition: `if (s.model.knobs.threads > 0) {`
- measured verdict → those threads. The batch threads stay at the sweep's best when that differs.
- unmeasured → the bandwidth sweep's best count, else the default.

#### `plan.threads.trial` — Time other thread counts on this load
- parent: `plan.threads`
- when: unmeasured
- code: `core/src/plan/rule_threads.cpp` · `arm_thread_trial`
- condition: `if (!s.req.measure_knobs || s.req.is_pinned("trial-threads") || !c.trial.threads.empty()) return;`
- Up to 2 candidates nearest the incumbent, from the core classes' running sums. Candidates the
  sweep already answered are left out.

#### `plan.spec` — A model drafts where its verify is priced faster than no draft
- parent: —
- code: `core/src/plan/rule_spec.cpp` · `choose_spec`
- condition: `if (all.empty() || !req.measure_knobs) return 0.0;`
- condition: `} else if (!verify_reads_held(a.config, m, d, a.where)) {`
- condition: `if (armed.spec.enabled() && (armed.sampling.temp > 0.0f || armed.sampling.penalized())) {`
- Asked by `plan_run` on the plan as it will serve. The model has a draft
  (`draft_options`: its own MTP head, inside the file or a paired file, `ModelProfile::mtp_head_file`,
  and a draft model the front-end paired with it, `ModelProfile::drafter`), the front-end keeps
  records, `spec` and `trial-spec` are not pinned, no draft is armed, and this load times no other side
  (the copy's and width's trials yield to it, and on a device expert cache `device_tier == 1` also yields;
  on an unconfirmed `answer_device` check, only an inline MTP head arms on Load 1 while external head/drafter
  files wait for Load 2).
  Otherwise → nothing.
- Each draft is armed as it would run, at each width it may run at (a typed `--draft`; the width its
  load was measured at; else `draft_tokens` 3 and `draft_tokens_wide` 5): a draft model names the
  paired file and goes where `plan.draft-home` would put it (unless `drafter-on-devices` is pinned).
  Beside a card's device expert cache both homes are priced, the device's pass with the cache that is
  left and the host's with the whole cache, and the faster kept (unpriced → the device); the cache
  gives the draft its bytes (`draft_device_bytes`). Elsewhere, on a machine with a device of its own,
  the plan is made again with the draft model armed, and that plan serves where it put the draft on
  a device.
- Priced (`step_rates`, `step_seconds`): the verify step of `1 + draft` positions from the routing
  record replayed as verifies (`ModelProfile::verify_curves`; without a record, the bound of `1 + draft`
  token cycles), its hits at the device's expert rate and its misses through the miss path, the draft's
  own pass, and the tokens a verify yields at the acceptance its load measured or the prior
  (`draft_accept_prior`). The faster width is kept. An untimed draft priced inside the margin over no
  draft is out.
- Unpriced (a rate unmeasured) → the coarse bound, `verify_reads_held`: the model held whole, or a
  device expert cache of `1 + draft` token cycles. Streamed on the cores → no price and no draft.
- A session that samples (`temp` above 0, or a penalty) → no draft from the plan: under a chain a
  draft is armed by `--spec`. An armed draft that `validate()` refuses → off. The plan says why.

#### `plan.spec.sides` — Which draft, or none: lost, untimed, measured
- parent: `plan.spec`
- when: asked
- code: `core/src/plan/rule_spec.cpp` · `pick_and_arm`
- condition: `if (alive.empty()) {`
- condition: `if (a->o.tps <= 0.0) {`
- condition: `if (off > 0.0) {`
- condition: `if (lost(mk.no_spec_unviable)) {`
- Every draft failed to open twice → off.
- A draft not timed → this load arms it (`spec = mtp` or `drafter`, `trial.spec_side` 1 or 2) and
  times it: one draft a load, the head first. Its load also times the decode without a draft, in windows
  that skip the draft (`open.trials.draft-off`): no load is spent on the decode without one.
- Every draft timed and the decode without one too → each side is a request's time (`request_costs`):
  its decode, and where every draft and the decode without one served prompts here
  (`spec_prompt_tps`, `drafter_prompt_tps`, `no_spec_prompt_tps`) the prompt tokens this machine's
  requests bring per decoded token (`request_mix`). The fastest draft only where it serves a request
  faster than none by `PlannerPolicy::min_draft_win` (10%); otherwise off. The prompts count only
  where every side's prompt rate was measured on prompts alike in length (`prompt_lengths_alike`) and
  to a request's (`prompt_rate_answers`); otherwise the decode alone decides, and no load is opened to
  time a prompt.
- Every draft timed, not the decode without one → `plan.spec.off-windows`, unless loads without a draft
  failed twice (→ the fastest draft).

#### `plan.spec.off-windows` — The decode without a draft is timed in a drafting load's windows
- parent: `plan.spec.sides`
- when: every draft timed, not the decode without one
- code: `core/src/plan/rule_spec.cpp` · `pick_and_arm`
- condition: `with_draft(*best, Source::Derived, "This load drafts, and times it against no draft.",`
- The fastest draft is served and timed again (`trial.spec_side` 1 or 2), and its load's windows time
  the decode without it (`open.trials.draft-off`). A record kept before loads timed it in windows, or a
  load whose answers ended before its windows did, lands here. No load is armed without a draft
  (`trial.spec_side = 0`): it would serve every answer on the side the drafts' own numbers expect to
  lose, as on a rented 32 GB card where the head decoded 341 and 279 tok/s and that load 204.

## open — loading a model

`core/src/engine/session.cpp`. `Session::open` wraps `Session::open_placed`, whose steps run in a
fixed order:

1. `load_model`;
2. `read_model`;
3. `build_hook`;
4. `create_contexts`;
5. the answer check;
6. the sampler;
7. speculation;
8. streaming;
9. the unstreamed record;
10. the host buffer;
11. the device cache;
12. the prefill device, then its check;
13. the trials.

A failing step ends the open with an error.

<!-- dt:graph open -->
```mermaid
flowchart TD
    open_entry["<b>open.entry</b><br/>Open; when the device's answers were checked, act on the verdict"]
    open_unopened["<b>open.unopened</b><br/>The model would not open on the device: open the plan's other part"]
    open_verdict["<b>open.verdict</b><br/>Confirmed and not slower: keep the device"]
    open_reopen["<b>open.reopen</b><br/>Not confirmed, or the cores are faster: open elsewhere"]
    open_load_cpu_only["<b>open.load.cpu-only</b><br/>CPU only: no device in the model"]
    open_load_lazy["<b>open.load.lazy</b><br/>Lazy mapping"]
    open_load_overrides["<b>open.load.overrides</b><br/>Tensors pinned to the CPU"]
    open_load_prefill_device["<b>open.load.prefill-device</b><br/>Find the prefill device"]
    open_load_drop_unmappable["<b>open.load.drop-unmappable</b><br/>Leave out devices that cannot map host memory"]
    open_load_device_list["<b>open.load.device-list</b><br/>The devices the plan named"]
    open_load_top_k["<b>open.load.top-k</b><br/>Override the experts per token"]
    open_load_mtp_head["<b>open.load.mtp-head</b><br/>A draft file of its own (an MTP head or a drafter)"]
    open_read_layout["<b>open.read.layout</b><br/>Which tensors are the routed experts"]
    open_read_layout_rule["<b>open.read.layout.rule</b><br/>An expert tensor: a block's 3-D weight indexed by the expert count"]
    open_read_chat["<b>open.read.chat</b><br/>Chat template"]
    open_load_lora["<b>open.load.lora</b><br/>Load the LoRA adapter beside the model"]
    open_read_vision["<b>open.read.vision</b><br/>Vision projector"]
    open_hook_gate_mirror["<b>open.hook.gate-mirror</b><br/>Route-ahead's gate: int8 or float"]
    open_hook_gate_mirror_auto["<b>open.hook.gate-mirror.auto</b><br/>Auto: time both kernels, int8 when no slower"]
    open_hook_decide_probe["<b>open.hook.decide-probe</b><br/>Decide's probe file"]
    open_ctx_callback["<b>open.ctx.callback</b><br/>Install the eval callback?"]
    open_ctx_op_offload["<b>open.ctx.op-offload</b><br/>llama.cpp's op offload"]
    open_ctx_kv_host["<b>open.ctx.kv-host</b><br/>A device that cannot write the cache's rows keeps the KV on the host"]
    open_ctx_host_refused["<b>open.ctx.host-refused</b><br/>The host refused the context: free host memory first"]
    open_ctx_refused_by["<b>open.ctx.refused-by</b><br/>Which memory refused the context"]
    open_ctx_cache_shrink["<b>open.ctx.cache-shrink</b><br/>The context would not fit: shrink the device cache"]
    open_ctx_v_f16["<b>open.ctx.v-f16</b><br/>Still no context: V cache to F16"]
    open_ctx_ubatch_halve["<b>open.ctx.ubatch-halve</b><br/>Still no context: halve the graph width"]
    open_ctx_mtp["<b>open.ctx.mtp</b><br/>The MTP draft context"]
    open_answer_check["<b>open.answer-check</b><br/>Compare the device's answers with the cores'"]
    open_cache_warm["<b>open.cache-warm</b><br/>A device expert cache filled at load [EXPERIMENTAL]"]
    open_answer_check_cache["<b>open.answer-check-cache</b><br/>The same comparison, once a device expert cache is armed"]
    open_answer_reference["<b>open.answer.reference</b><br/>The reference: held whole, or streamed"]
    open_answer_verdict["<b>open.answer.verdict</b><br/>Confirmed, differs, or could not compare"]
    open_answer_lost["<b>open.answer.lost</b><br/>Differs, or a device lost under the check?"]
    open_answer_weigh["<b>open.answer.weigh</b><br/>Confirmed, but are the cores faster for this model's requests?"]
    open_sampler["<b>open.sampler</b><br/>The session's sampler"]
    open_spec["<b>open.spec</b><br/>Speculation and checkpoints"]
    open_stream["<b>open.stream</b><br/>Bind the streamer"]
    open_stream_bind["<b>open.stream.bind</b><br/>Which layers stream"]
    open_stream_servable["<b>open.stream.servable</b><br/>An expert tensor the host can serve"]
    open_stream_rows["<b>open.stream.rows</b><br/>Tables to gather by row"]
    open_stream_direct["<b>open.stream.direct</b><br/>Direct reads, or buffered"]
    open_stream_pin_or_discard["<b>open.stream.pin-or-discard</b><br/>Discardable memory beats locking"]
    open_stream_cache_auto["<b>open.stream.cache-auto</b><br/>Size the cache from available memory"]
    open_stream_cache_mode["<b>open.stream.cache-mode</b><br/>Shared slots (no cache) or an LRU cache"]
    open_stream_eviction["<b>open.stream.eviction</b><br/>LRU, or decayed frequency"]
    open_stream_overlap_map["<b>open.stream.overlap-map</b><br/>The overlap ready map"]
    open_stream_dense["<b>open.stream.dense</b><br/>How the dense weights are held"]
    open_stream_dense_held_back["<b>open.stream.dense.held-back</b><br/>Oversized or named tensors stay mapped"]
    open_stream_dense_pin_fit["<b>open.stream.dense.pin-fit</b><br/>Pinned whole, or copied whole"]
    open_stream_dense_rows["<b>open.stream.dense.rows</b><br/>Row tables that qualify"]
    open_stream_release["<b>open.stream.release</b><br/>Hand the model's mapping back"]
    open_stream_drop_page_cache["<b>open.stream.drop-page-cache</b><br/>Hand the page cache back"]
    open_stream_hand_back_experts["<b>open.stream.hand-back-experts</b><br/>Hand the experts' mapped pages back"]
    open_stream_overlap_hook["<b>open.stream.overlap-hook</b><br/>Overlap needs the fork's hook"]
    open_unstreamed_record["<b>open.unstreamed-record</b><br/>Record the routing of a resident model"]
    open_host_buffer["<b>open.host-buffer</b><br/>Copy the experts into a device's host buffer"]
    open_host_buffer_room["<b>open.host-buffer.room</b><br/>The copy must fit"]
    open_host_buffer_commit["<b>open.host-buffer.commit</b><br/>The copy must leave the commit limit room"]
    open_host_buffer_register["<b>open.host-buffer.register</b><br/>Register our own copy, or let the backend allocate"]
    open_device_cache["<b>open.device-cache</b><br/>llama.cpp's MoE cache on the device"]
    open_prefill_open["<b>open.prefill.open</b><br/>Open the prefill device"]
    open_prefill_layer_weights["<b>open.prefill.layer-weights</b><br/>The layers' weights: per layer through the arena, or resident"]
    open_prefill_slots["<b>open.prefill.slots</b><br/>Expert slots: held for the session or taken per prefill"]
    open_prefill_confirm["<b>open.prefill.confirm</b><br/>Check the prefill device's answers"]
    open_prefill_record["<b>open.prefill-record</b><br/>What came of the prefill device, for this model's record"]
    open_cache_fit["<b>open.cache-fit</b><br/>The cache is fitted to what is free once open"]
    open_trials["<b>open.trials</b><br/>Which knobs this load times"]
    open_trials_draft_off["<b>open.trials.draft-off</b><br/>A load that times a draft times the decode without it, in windows"]
    open_stopped["<b>open.stopped</b><br/>One stop predicate for every placement and opening stage"]
    open_attempt_before["<b>open.attempt.before</b><br/>Native fallbacks inherit the outer open's flag"]
    open_attempt_after["<b>open.attempt.after</b><br/>Discard a placement that succeeds after cancellation"]
    open_entry_stopped["<b>open.entry.stopped</b><br/>A cancelled primary never becomes a fallback verdict"]
    open_unopened_stopped["<b>open.unopened.stopped</b><br/>A cancelled explicit fallback has no device-failure record"]
    open_reopen_stopped["<b>open.reopen.stopped</b><br/>A cancelled answer-check fallback has no verdict"]
    open_placed_admit["<b>open.placed.admit</b><br/>A stopped placement starts no native opening"]
    open_load_admit["<b>open.load.admit</b><br/>Check before loading the model or the answer-check reference"]
    open_load_stop["<b>open.load.stop</b><br/>The public progress callback aborts weight loading"]
    open_load_failed["<b>open.load.failed</b><br/>A stopped weight load is not a file error"]
    open_load_completed["<b>open.load.completed</b><br/>Free weights that arrive after the stop"]
    open_load_mtp_head_failed["<b>open.load.mtp-head.failed</b><br/>A cancelled MTP-head load keeps the stop reason"]
    open_steps["<b>open.steps</b><br/>Check between the initial opening stages"]
    open_steps_spec["<b>open.steps.spec</b><br/>Do not initialize speculation after cancellation"]
    open_steps_device_cache["<b>open.steps.device-cache</b><br/>The device-cache stage also checks stop"]
    open_steps_prefill["<b>open.steps.prefill</b><br/>Check before opening the prefill device"]
    open_steps_prefill_check["<b>open.steps.prefill-check</b><br/>Check before confirming the prefill device"]
    open_steps_ready["<b>open.steps.ready</b><br/>Check before describing the completed placement"]
    open_entry -->|"no check ran"| open_unopened
    open_entry -->|"check ran"| open_verdict
    open_verdict -->|"not kept"| open_reopen
    open_load_prefill_device -->|"no prefill device"| open_load_drop_unmappable
    open_load_prefill_device -->|"no prefill device"| open_load_device_list
    open_read_layout -->|"discovering"| open_read_layout_rule
    open_hook_gate_mirror -->|"route-ahead"| open_hook_gate_mirror_auto
    open_ctx_host_refused --> open_ctx_refused_by
    open_ctx_cache_shrink -->|"still no context"| open_ctx_v_f16
    open_ctx_v_f16 -->|"still no context"| open_ctx_ubatch_halve
    open_answer_check -->|"checking"| open_answer_reference
    open_answer_check -->|"checking"| open_answer_verdict
    open_answer_verdict -->|"differs"| open_answer_lost
    open_answer_check -->|"confirmed"| open_answer_weigh
    open_stream -->|"streaming"| open_stream_bind
    open_stream_bind -->|"capturing"| open_stream_servable
    open_stream -->|"streaming"| open_stream_rows
    open_stream -->|"streaming"| open_stream_direct
    open_stream -->|"streaming"| open_stream_pin_or_discard
    open_stream -->|"streaming"| open_stream_cache_auto
    open_stream_cache_auto -->|"sized"| open_stream_cache_mode
    open_stream_cache_mode -->|"cache"| open_stream_eviction
    open_stream_cache_mode -->|"sized"| open_stream_overlap_map
    open_stream -->|"streaming"| open_stream_dense
    open_stream_dense -->|"Anonymous / Pinned"| open_stream_dense_held_back
    open_stream_dense -->|"Pinned"| open_stream_dense_pin_fit
    open_stream_dense -->|"row streaming"| open_stream_dense_rows
    open_stream -->|"streaming"| open_stream_release
    open_stream -->|"streaming"| open_stream_drop_page_cache
    open_stream -->|"streaming"| open_stream_hand_back_experts
    open_stream -->|"streaming"| open_stream_overlap_hook
    open_host_buffer -->|"a device buffer"| open_host_buffer_room
    open_host_buffer_room -->|"a commit limit"| open_host_buffer_commit
    open_host_buffer_room -->|"fits"| open_host_buffer_register
    open_prefill_open -->|"opening"| open_prefill_layer_weights
    open_prefill_open -->|"opening"| open_prefill_slots
    open_prefill_open -->|"opened"| open_prefill_confirm
    open_trials -->|"a load times a draft"| open_trials_draft_off
    open_stopped --> open_attempt_before
    open_stopped --> open_attempt_after
    open_entry --> open_entry_stopped
    open_unopened --> open_unopened_stopped
    open_reopen --> open_reopen_stopped
    open_stopped --> open_placed_admit
    open_stopped --> open_load_admit
    open_stopped --> open_load_stop
    open_load_stop --> open_load_failed
    open_load_stop --> open_load_completed
    open_load_mtp_head --> open_load_mtp_head_failed
    open_steps --> open_steps_spec
    open_steps --> open_steps_device_cache
    open_steps --> open_steps_prefill
    open_steps --> open_steps_prefill_check
    open_steps --> open_steps_ready
    open_entry -.-> open_load_cpu_only
    open_load_cpu_only -.-> open_load_lazy
    open_load_lazy -.-> open_load_overrides
    open_load_overrides -.-> open_load_prefill_device
    open_load_prefill_device -.-> open_load_top_k
    open_load_top_k -.-> open_load_mtp_head
    open_load_mtp_head -.-> open_read_layout
    open_read_layout -.-> open_read_chat
    open_read_chat -.-> open_load_lora
    open_load_lora -.-> open_read_vision
    open_read_vision -.-> open_hook_gate_mirror
    open_hook_gate_mirror -.-> open_hook_decide_probe
    open_hook_decide_probe -.-> open_ctx_callback
    open_ctx_callback -.-> open_ctx_op_offload
    open_ctx_op_offload -.-> open_ctx_kv_host
    open_ctx_kv_host -.-> open_ctx_host_refused
    open_ctx_host_refused -.-> open_ctx_cache_shrink
    open_ctx_cache_shrink -.-> open_ctx_mtp
    open_ctx_mtp -.-> open_answer_check
    open_answer_check -.-> open_cache_warm
    open_cache_warm -.-> open_answer_check_cache
    open_answer_check_cache -.-> open_sampler
    open_sampler -.-> open_spec
    open_spec -.-> open_stream
    open_stream -.-> open_unstreamed_record
    open_unstreamed_record -.-> open_host_buffer
    open_host_buffer -.-> open_device_cache
    open_device_cache -.-> open_prefill_open
    open_prefill_open -.-> open_prefill_record
    open_prefill_record -.-> open_cache_fit
    open_cache_fit -.-> open_trials
    open_trials -.-> open_stopped
    open_stopped -.-> open_steps
```
<!-- /dt:graph -->

#### `open.entry` — Open; when the device's answers were checked, act on the verdict
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `if (!check.ran) {`
- The check did not run → `open.unopened`.
- The check ran → `open.verdict`.

#### `open.unopened` — The model would not open on the device: open the plan's other part
- parent: `open.entry`
- when: no check ran
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `if (self || !cfg.fallback || cfg.device_split.empty()) return self;`
- Opened, or no fallback, or no device placement → as is.
- Otherwise → `cfg.fallback` opens. The device is marked unviable for this model
  (`shared_device_unviable = max`), with what it reported free (`shared_device_unviable_free_mib`).

#### `open.verdict` — Confirmed and not slower: keep the device
- parent: `open.entry`
- when: check ran
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `if (check.result.verdict == Verdict::Confirmed && !check.cores_faster) {`
- yes → the session stays on the device. The answer is recorded `+1`, with both rates.
- no → `open.reopen`.

#### `open.reopen` — Not confirmed, or the cores are faster: open elsewhere
- parent: `open.verdict`
- when: not kept
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `self = place(cfg.fallback ? *cfg.fallback : detail::on_cores(cfg), nullptr);`
- `cfg.fallback` (the streaming plan) where there is one. Otherwise the same configuration on the
  cores (`on_cores`: no device layers, CPU only).
- Answers that differed → the device's answer is recorded `-1`. Cores faster → `+1` and both rates.
  Could not compare → nothing is kept, and the next load asks again.

#### `open.load.cpu-only` — CPU only: no device in the model
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `cfg.device_use == DeviceUse::CpuOnly || (cfg.device_use == DeviceUse::Auto && cfg.n_gpu_layers == 0);`
- yes → `mparams.devices` is empty: no GPU backend joins the run.
- Always: memory-mapped, `use_extra_bufts = false` (hard rule 2) and `n_gpu_layers` from the
  configuration.

#### `open.load.lazy` — Lazy mapping
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `cfg.moe.row_stream || !cfg.moe.dense_mapped.empty() ? LLAMA_LAZY_MODE_OFF : LLAMA_LAZY_MODE_AUTO;`
- Row streaming, or tables left mapped → off. Otherwise → llama.cpp's auto.

#### `open.load.overrides` — Tensors pinned to the CPU
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (!cfg.buft_overrides.empty()) {`
- Each pattern goes to the CPU buffer type. These are the plan's host expert layers.

#### `open.load.prefill-device` — Find the prefill device
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (cfg.prefill.enabled()) {`
- found and opens → the model's only device is the prefill device, with `no_host`.
- not found → a warning, and the prefill stays on the CPU (`prefill.device` cleared in the session).

#### `open.load.drop-unmappable` — Leave out devices that cannot map host memory
- parent: `open.load.prefill-device`
- when: no prefill device
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (!prefill && !cpu_only) {`
- A GPU without host buffers or host-pointer buffers (the Hexagon NPU) is dropped from the model's
  devices. Only then are the GPUs kept, or else the first backend's iGPUs. Nothing dropped →
  llama.cpp's own choice.

#### `open.load.device-list` — The devices the plan named
- parent: `open.load.prefill-device`
- when: no prefill device
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (!prefill && !cpu_only && !cfg.device_list.empty()) {`
- condition: `if (!prefill && !cpu_only && !cfg.device_split.empty()) {`
- `device_list` → those devices. A name that is not here fails the open ("plan again").
- `device_split` → those devices, each with its layer count. It overrides `device_list`.

#### `open.load.top-k` — Override the experts per token
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (cfg.n_expert_used > 0) {`
- yes → a llama.cpp kv override `<arch>.expert_used_count`, checked against the file's expert count.

#### `open.load.mtp-head` — A draft file of its own (an MTP head or a drafter)
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (cfg.spec.has_draft_file()) {`
- yes → its kind is read from its header by llama.cpp's speculative driver; a file the driver has no
  draft for, or a drafter whose vocabulary is not the model's, fails the open. Otherwise it loads as a
  second model, on the devices if `draft_file_on_devices()` (on the one `draft-device` names, where
  set; a name this build has no device for fails the open).

#### `open.read.layout` — Which tensors are the routed experts
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::read_model`
- condition: `if (cfg.moe.enabled) {`
- condition: `} else if (!cfg.moe.expert_host_buffer.empty()) {`
- Streaming → `discover_expert_layout` must succeed, else the open fails ("not a MoE this engine
  streams").
- Host buffer only → the same discovery, with failure tolerated.
- Neither → no layout, so the hook binds no experts.

#### `open.read.layout.rule` — An expert tensor: a block's 3-D weight indexed by the expert count
- parent: `open.read.layout`
- when: discovering
- code: `core/src/moe/expert_layout.cpp` · `discover_expert_layout`
- condition: `if (t.third != (uint64_t) n_expert) continue;`
- The rule has no table of architectures (hard rule 4). A layout fails in four cases:
  - a dense model (`n_expert <= 1`);
  - no such tensor;
  - layers that disagree;
  - more slots than the engine streams.

#### `open.read.chat` — Chat template
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::read_model`
- condition: `if (cfg.chatml) {`
- yes → the GGUF's template. Its thinking control is probed once here, and whether it takes several
  tool calls in one turn is read (`req.render.parallel`).
- A template that does not load → a warning, and raw prompts.

#### `open.load.lora` — Load the LoRA adapter beside the model
- parent: —
- code: `core/src/engine/lora_adapter.cpp` · `load_lora_adapter`
- condition: `if (!cfg.enabled()) return true;`
- An adapter llama.cpp refuses for this model fails the open, and so does one that switches on at a
  phrase in the prompt. Applied to the model's contexts and to the answer check's reference.

#### `open.read.vision` — Vision projector
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::read_model`
- condition: `if (!cfg.mmproj.empty()) {`
- yes → `MediaInput::open`, on devices if the run uses them. A projector without a vision encoder
  fails the open.

#### `open.hook.gate-mirror` — Route-ahead's gate: int8 or float
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::build_hook`
- condition: `if (cfg.moe.route_ahead > 0) hook->set_gate_mirror(resolve_gate_mirror(cfg.moe.gate_mirror, o));`
- Only with route-ahead armed → `open.hook.gate-mirror.auto`.

#### `open.hook.gate-mirror.auto` — Auto: time both kernels, int8 when no slower
- parent: `open.hook.gate-mirror`
- when: route-ahead
- code: `core/src/engine/session_load.cpp` · `Session::Impl::resolve_gate_mirror`
- condition: `if (m != GateMirror::Auto) return m == GateMirror::On;`
- condition: `const bool mirror = t.int8_us <= t.f32_us;`
- An explicit setting wins. Auto → `gate_gemv::measure`; unmeasured → float.

#### `open.hook.decide-probe` — Decide's probe file
- parent: —
- code: `core/src/engine/session_load.cpp` · `Session::Impl::build_hook`
- condition: `if (cfg.decide.enabled && !cfg.decide.probe_path.empty()) {`

#### `open.ctx.callback` — Install the eval callback?
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::create_contexts`
- condition: `if (cfg.moe.enabled || o.compute_trace || prefill || records_unstreamed(cfg) || copy_capture) {`
- yes → `RouterHook::c_eval` sees every node (`tok.*`).
- no → llama.cpp runs with no callback at all: a resident model, nothing traced.

#### `open.ctx.op-offload` — llama.cpp's op offload
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::create_contexts`
- condition: `if (!offloads_wide_matmuls(cfg.moe, cfg.n_gpu_layers, prefill != nullptr)) cparams.op_offload = false;`
- The rule is `cfg.wide-matmuls`.

#### `open.ctx.kv-host` — A device that cannot write the cache's rows keeps the KV on the host
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::create_contexts`
- condition: `if (!detail::kv_offload_writable(layer_devices, cparams.type_k, cparams.type_v, &kv_refused_by)) {`
- The devices are those the load may put a layer on: none on the cores alone or with a prefill device,
  else the list handed to llama.cpp, else its default (the discrete GPUs, or the integrated ones).
- one cannot write `type_k` or `type_v` rows → `offload_kqv` off: the KV cache and the attention over
  it run on the host, the layers stay where they were placed, and the log says which device refused.
  Without it the scheduler aborts at the first reservation (#831).
- all can → llama.cpp's default (the cache with its layer).

#### `open.ctx.host-refused` — The host refused the context: free host memory first
- parent: —
- code: `core/src/engine/context_fallback.cpp` · `open_with_fallbacks`
- condition: `if (host_refused()) {`
- A smaller device cache frees nothing the host was short of. The experts' host copy is let go of
  and the context asked for as planned; still the host → the graph halves with the cache as planned.
  Still no context → the steps below, as for a device refusal (#759, #806).

#### `open.ctx.refused-by` — Which memory refused the context
- parent: `open.ctx.host-refused`
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::create_contexts`
- condition: `if (!device_cache_armed) return detail::ContextRefusal::Device;`
- The host only where the system has a commit limit (`pio::mem_commit_left_bytes`) and the device had
  free, before the ask, what the first context took there plus the cache, by a sixteenth more
  (`Session::Impl::refusal_after`). Anywhere else the device: the order the retries had before.

#### `open.ctx.cache-shrink` — The context would not fit: shrink the device cache
- parent: —
- code: `core/src/engine/context_fallback.cpp` · `open_with_fallbacks`
- condition: `if (largest_cache(first, ContextRetry::SmallerCache)) return out;`
- The device cache alone steps down by a quarter each try, never below one token cycle: the largest
  size that opens. What opened (cache, V type, width) becomes the session's configuration.

#### `open.ctx.v-f16` — Still no context: V cache to F16
- parent: `open.ctx.cache-shrink`
- when: still no context
- code: `core/src/engine/context_fallback.cpp` · `open_with_fallbacks`
- condition: `if (first.v_quantized && with_cache(unquantized, ContextRetry::UnquantizedV)) return out;`
- A quantized V cache needs flash attention. Refused → F16, asked with the cache as planned first;
  where the cache was in the way too, the largest cache that opens beside F16.

#### `open.ctx.ubatch-halve` — Still no context: halve the graph width
- parent: `open.ctx.v-f16`
- when: still no context
- code: `core/src/engine/context_fallback.cpp` · `open_with_fallbacks`
- condition: `for (uint32_t width = first.width / 2; width >= width_floor; width /= 2) {`
- It halves down to llama.cpp's default width, or the image floor: each width with V as planned,
  then F16, the cache as planned first. Still nothing → the open fails.

#### `open.ctx.mtp` — The MTP draft context
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::create_contexts`
- condition: `if (!c || !cfg.spec.uses_driver()) return c != nullptr;`
- A draft context of at least `draft_max + 1` width (`detail::draft_context_params`): of the MTP type
  for a head, with the per-sequence output cap the driver needs for a drafter. A separate head file has no eval callback, so it
  is not streamed. A head inside the model streams with it.
- Opened in the same ask as the target (`open_with_fallbacks`), with the room the speculative driver then
  takes on the target's output device checked beside it (the MTP head's hidden-state rows, a draft
  model's layer input, `draft_driver_device_bytes`). A draft that does not fit is a refused ask: the
  cache gives a quarter, then the V cache and the graph are asked, and at their floors the open fails
  saying so.

#### `open.answer-check` — Compare the device's answers with the cores'
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (check && !cfg.trial.answer_device.empty() && !check_after_cache && !run_answer_check()) return nullptr;`
- It runs when the plan put the whole resident model on a shared device (`plan.shared`), right after
  the contexts are created; with a device expert cache it runs later (`open.answer-check-cache`). A
  reference copy is loaded on the cores. A probe text is decoded on both, row by row, then once
  wide.
- Not confirmed → this opening ends (`open.reopen`).

#### `open.cache-warm` — A device expert cache filled at load [EXPERIMENTAL]
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (cfg.moe.device_cache_mb > 0 && cfg.moe.device_cache_warm && cfg.moe.device_cache_warm_experts &&`
- Right after the cache is armed: `llama_moe_cache_warm` fills its free slots with the plan's experts,
  hottest first, on the path its misses take (an upload, or the file into the slots in place), and
  stops where it is full. The experts filled and the seconds go in the record
  (`MeasuredKnobs::warm_experts`, `warm_s`).

#### `open.answer-check-cache` — The same comparison, once a device expert cache is armed
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (check && !cfg.trial.answer_device.empty() && check_after_cache) {`
- With `device_cache_mb > 0` (`plan.shared-cache`) the comparison waits for the cache, so the device
  is checked computing the experts from it. Not confirmed → `open.reopen`. Confirmed → the context's
  memory is cleared with its data, since no context is made again after the check.

#### `open.answer.reference` — The reference: held whole, or streamed
- parent: `open.answer-check`
- when: checking
- code: `core/src/engine/session_open.cpp` · `Session::Impl::compare_device_answer`
- condition: `if (host.moe.enabled) {`
- `host` = the configuration the load reopens with where the device does not keep the model
  (`fallback`, else `on_cores`). It streams → a child session opened as that stream
  (`answer_reference_config`: no expert cache, dense weights mapped, no draft, projector, prefill
  device or trial). Otherwise → the same file loaded mapped with no layer on any device
  (`held_answer_reference`). Either way it is freed before the session serves.

#### `open.answer.verdict` — Confirmed, differs, or could not compare
- parent: `open.answer-check`
- when: checking
- code: `core/src/engine/device_answer.cpp` · `check_device_answer`
- condition: `a.verdict = a.agreement.matches() ? DeviceAnswer::Verdict::Confirmed : DeviceAnswer::Verdict::Differs;`
- `matches` = the rows' next tokens agree at `verify_min_agree`.
- The context too narrow, the probe not tokenizing, or a decode or copy failing → Unchecked.

#### `open.answer.lost` — Differs, or a device lost under the check?
- parent: `open.answer.verdict`
- when: differs
- code: `core/src/engine/device_answer.cpp` · `check_device_answer`
- condition: `if (a.verdict == DeviceAnswer::Verdict::Differs && !decode_probe(placed, probe, widths, n_vocab, dev_rows)) {`
- The sequence is decoded on the device once more. It fails → Unchecked: a device lost on its last piece
  left rows nobody computed, and no word is kept against its answers.
- It decodes → Differs stands.

#### `open.answer.weigh` — Confirmed, but are the cores faster for this model's requests?
- parent: `open.answer-check`
- when: confirmed
- code: `core/src/engine/device_answer.cpp` · `weigh_answer_sides`
- condition: `w.side = s.cores_sooner ? AnswerSide::Cores : AnswerSide::Device;`
- Both sides are timed per request, at the plan's prompt-to-answer ratio, the prompt at the widest
  width the climb reached (`answer_prompt_widths`), by `weigh_sides` (`bmoe/serving_side.h`), the
  rule later plans use too. The cores win by 10% → `open.reopen` on the cores.
- Not timed → the device.

#### `open.sampler` — The session's sampler
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::build_sampler`
- condition: `if (c.sampling.temp > 0.0f) {`
- `temp > 0` → top-k, top-p, temperature, then a seeded draw. Otherwise → none, which is argmax.

#### `open.spec` — Speculation and checkpoints
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::init_speculation`
- condition: `if (cfg.spec.uses_driver() && !init_draft_driver(o)) return false;`
- condition: `const bool recurrent_state = llama_model_is_recurrent(model.get()) || llama_model_is_hybrid(model.get());`
- MTP → the upstream speculative driver. Any draft → a batch wide enough to verify it.
- Checkpoints are configured from `ctx_checkpoints`:
  - a recurrent or hybrid model keeps whole state, with no SWA window;
  - otherwise the model's SWA window.

#### `open.stream` — Bind the streamer
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (cfg.moe.enabled && (o.stopped() || !im.bind_streaming(o))) return nullptr;`
- Streaming on → a one-token warm-up decode, during which the hook captures every expert tensor.
  The steps below then run in order.

#### `open.stream.bind` — Which layers stream
- parent: `open.stream`
- when: streaming
- code: `core/src/engine/session_bind.cpp` · `Session::Impl::bind_expert_offsets`
- condition: `if (!L.bound) continue;`
- condition: `if (L.on_device)`
- A layer whose experts all sit in a device buffer → not streamed.
- A layer whose experts sit partly on a device and partly on the host → the open fails.
- No bound layer at all → the open fails.

#### `open.stream.servable` — An expert tensor the host can serve
- parent: `open.stream.bind`
- when: capturing
- code: `core/src/moe/router_hook.cpp` · `RouterHook::capture_sources`
- condition: `const bool servable = !in_device_memory(src);`
- A host buffer, or none → bound for streaming. A device buffer → the layer is `on_device`.

#### `open.stream.rows` — Tables to gather by row
- parent: `open.stream`
- when: streaming
- code: `core/src/engine/session_bind.cpp` · `Session::Impl::hand_over_dense_weights`
- condition: `const std::unordered_set<std::string> row_names =`
- With row streaming on, the tables the graph only `GET_ROWS` from are handed to the row stream
  (`tok.rows`). Every other host weight is the streamer's dense set (`open.stream.dense`).

#### `open.stream.direct` — Direct reads, or buffered
- parent: `open.stream`
- when: streaming
- code: `core/src/io/file_reader.cpp` · `FileReader::open`
- condition: `if (!pio::fd_ok(primary) && direct) {`
- condition: `if (bad) {`
- The platform refuses the direct open → buffered.
- One block read direct must match the buffered read, else that file reads buffered. The block
  check runs where direct needs alignment; Apple's `F_NOCACHE` needs none.

#### `open.stream.pin-or-discard` — Discardable memory beats locking
- parent: `open.stream`
- when: streaming
- code: `core/src/moe/expert_stream_source.cpp` · `ExpertStreamSource::apply_config`
- condition: `if (discard_wanted_ && platform_span_ops().supported()) pin_ = false;`
- `cache_discard` on a platform that can offer spans → the cache is offered to the kernel, not
  locked.

#### `open.stream.cache-auto` — Size the cache from available memory
- parent: `open.stream`
- when: streaming
- code: `core/src/moe/expert_stream_source.cpp` · `ExpertStreamSource::init`
- condition: `if (cfg.cache_auto) size_auto_budget(cfg);`
- `size_auto_budget`: the budget is the available memory, less the dense weights still to be copied and the row
  budget. It is clamped between the cache floor and the ceiling (or all the experts).
- Memory unknown → the floor.

#### `open.stream.cache-mode` — Shared slots (no cache) or an LRU cache
- parent: `open.stream.cache-auto`
- when: sized
- code: `core/src/moe/expert_stream_source.cpp` · `ExpertStreamSource::allocate_cache`
- condition: `if (cache_max_ == 0) {`
- 0 → one shared slot per projection. Every routed expert is re-read every token.
- Otherwise → a reserved span per (layer, projection), with each expert tensor's data rebound into
  it. A hit reads nothing.

#### `open.stream.eviction` — LRU, or decayed frequency
- parent: `open.stream.cache-mode`
- when: cache
- code: `core/src/moe/expert_stream_source.cpp` · `ExpertStreamSource::allocate_cache`
- condition: `if (freq_half_life_ > 0) {`
- `cache_freq_half_life > 0` → eviction by a frequency that decays per token pass. Otherwise
  → LRU.

#### `open.stream.overlap-map` — The overlap ready map
- parent: `open.stream.cache-mode`
- when: sized
- code: `core/src/moe/expert_stream_source.cpp` · `ExpertStreamSource::start_workers`
- condition: `if (overlap_) build_ready_map();`

#### `open.stream.dense` — How the dense weights are held
- parent: `open.stream`
- when: streaming
- code: `core/src/moe/dense_weights.cpp` · `DenseWeights::init`
- condition: `if (mode_ == DenseWeightsMode::Anonymous || mode_ == DenseWeightsMode::Pinned) {`
- condition: `} else if (mode_ == DenseWeightsMode::Warmed) {`
- Anonymous / Pinned → read once with direct I/O into private memory, and the tensors are rebound.
  Pinned on a platform with no reclaim-exempt memory fails the open.
- Warmed → the mapping is read through once, best effort.
- Mmap → nothing; llama.cpp's mapping serves.

#### `open.stream.dense.held-back` — Oversized or named tensors stay mapped
- parent: `open.stream.dense`
- when: Anonymous / Pinned
- code: `core/src/moe/dense_weights.cpp` · `DenseWeights::hold_back_oversized`
- condition: `const bool too_large = avail && d.size > avail;`
- A tensor larger than the memory available, or named in `dense_mapped` → left mapped.

#### `open.stream.dense.pin-fit` — Pinned whole, or copied whole
- parent: `open.stream.dense`
- when: Pinned
- code: `core/src/moe/dense_weights.cpp` · `DenseWeights::read_anonymous`
- condition: `const bool too_big = pinned && held > pio::pinned_max_bytes();`
- A tensor past the platform's pinned maximum → ordinary private memory, that tensor alone.
- A pinned allocation is refused → every pinned buffer is freed and the whole set is read again as
  Anonymous.

#### `open.stream.dense.rows` — Row tables that qualify
- parent: `open.stream.dense`
- when: row streaming
- code: `core/src/moe/dense_weights.cpp` · `DenseWeights::take_row_gathered`
- condition: `if (!rows_->init(take, paths_, row_budget_) || rows_->empty()) {`
- The row stream opens → those tables leave the resident set. Otherwise → they keep the asked mode.

#### `open.stream.release` — Hand the model's mapping back
- parent: `open.stream`
- when: streaming
- code: `core/src/engine/session_bind.cpp` · `Session::Impl::release_mapping`
- condition: `if (!cfg.moe.release_mmap) return;`
- condition: `if (still_mapped) {`
- condition: `} else if (!unaccounted.empty() && cfg.spec.is_mtp()) {`
- A weight still reading the mapping → kept. MTP with untouched tensors → kept.
- Otherwise → unmapped (`mapping_release.cpp`), and the readers reopen.

#### `open.stream.drop-page-cache` — Hand the page cache back
- parent: `open.stream`
- when: streaming
- code: `core/src/engine/session_bind.cpp` · `Session::Impl::bind_streaming`
- condition: `if (cfg.moe.dense_weights == DenseWeightsMode::Anonymous || cfg.moe.dense_weights == DenseWeightsMode::Pinned) {`
- The dense copy is private now, so the read-ahead pages are dropped.

#### `open.stream.hand-back-experts` — Hand the experts' mapped pages back
- parent: `open.stream`
- when: streaming
- code: `core/src/moe/expert_stream_source.cpp` · `ExpertStreamSource::hand_back_mapped`
- condition: `if (effective_direct_ && s.file_idx >= 0 && (size_t) s.file_idx < shard_paths.size())`
- The bound experts' pages leave the mapping always (nothing reads them there once rebound); the
  file's cached pages too where reads bypass the cache, kept where buffered reads are served from it (#837).

#### `open.stream.overlap-hook` — Overlap needs the fork's hook
- parent: `open.stream`
- when: streaming
- code: `core/src/engine/session_bind.cpp` · `Session::Impl::bind_streaming`
- condition: `if (cfg.moe.overlap && !source.enable_overlap_hook())`
- No `ggml_cpu_set_expert_ready_hook` in the CPU backend → the open fails ([seam.md](seam.md)).

#### `open.unstreamed-record` — Record the routing of a resident model
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (records_unstreamed(cfg) && (o.stopped() || !im.arm_unstreamed_record(o))) return nullptr;`
- Streaming off, `record_unstreamed`, a token budget → a warm-up capture arms the routing record.

#### `open.host-buffer` — Copy the experts into a device's host buffer
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (!cfg.moe.expert_host_buffer.empty() && (o.stopped() || !im.stage_experts_in_host_buffer(o))) return nullptr;`
- No such device or buffer, or no expert tensor → kept on the mapping.

#### `open.host-buffer.room` — The copy must fit
- parent: `open.host-buffer`
- when: a device buffer
- code: `core/src/engine/session_device.cpp` · `Session::Impl::stage_experts_in_host_buffer`
- condition: `if (room > 0 && (uint64_t) total > room) {`
- Larger than the memory available (or the cgroup's) → kept on the mapping.

#### `open.host-buffer.commit` — The copy must leave the commit limit room
- parent: `open.host-buffer.room`
- when: a commit limit
- code: `core/src/engine/session_device.cpp` · `Session::Impl::stage_experts_in_host_buffer`
- condition: `if (const uint64_t commit_left = pio::mem_commit_left_bytes()) {`
- condition: `if (need > commit_left) {`
- Where the system refuses what it cannot commit, the copy, the device cache's share the limit pays
  for (measured once, `Session::Impl::commit_charge_of`) and 1 GiB kept for the run must fit what
  can still be committed → else kept on the mapping.

#### `open.host-buffer.register` — Register our own copy, or let the backend allocate
- parent: `open.host-buffer.room`
- when: fits
- code: `core/src/engine/session_device.cpp` · `Session::Impl::stage_experts_in_host_buffer`
- condition: `if (fits && do_register && do_unregister && pins()) {`
- condition: `if (!buf) {`
- The backend registers and pins host memory → copy into our pages and register them.
- Otherwise → the backend's own host buffer. Not allocated → kept on the mapping.

#### `open.device-cache` — llama.cpp's MoE cache on the device
- parent: —
- code: `core/src/engine/session_device.cpp` · `Session::Impl::arm_device_cache`
- condition: `if (cfg.moe.overlap)`
- `device_cache_mb > 0` → the contexts are made again with the cache (`open.ctx.cache-shrink`).
- It fails the open with overlap, with a prefill device, or with no device layers.

#### `open.prefill.open` — Open the prefill device
- parent: —
- code: `core/src/engine/session_device.cpp` · `Session::Impl::open_prefill_device`
- condition: `if (!cfg.prefill.best_effort) return o.fail(perr);`
- It fails to open:
  - best-effort (the plan's) → handed back; prompts run on the CPU;
  - otherwise → the open fails.

#### `open.prefill.layer-weights` — The layers' weights: per layer through the arena, or resident
- parent: `open.prefill.open`
- when: opening
- code: `core/src/engine/prefill_path.cpp` · `PrefillPath::open`
- condition: `if (moe.enabled && hook.learned_layer_ends()) {`
- Streaming, with layer ends learnt at capture → uploaded per layer through the arena.
- Streaming without them → resident on the device.

#### `open.prefill.slots` — Expert slots: held for the session or taken per prefill
- parent: `open.prefill.open`
- when: opening
- code: `core/src/moe/device_arena.cpp` · `DeviceExpertArena::init`
- condition: `if (!on_demand_ && !build_slots(err)) return false;`
- `slots_on_demand` → slots taken per prefill, with the host cache lent while they are held
  (`req.prefill.place`). Otherwise → held from the open.

#### `open.prefill.confirm` — Check the prefill device's answers
- parent: `open.prefill.open`
- when: opened
- code: `core/src/engine/session_device.cpp` · `Session::Impl::confirm_prefill_device`
- condition: `if (!unchecked.empty()) {`
- condition: `if (!why.empty()) {`
- It runs when `prefill.verify` is set.
- Could not check (no tokens, no graph as wide) → kept as set.
- Disagrees, no room or failed → refused (`prefill_check_refused`). Then:
  - best-effort → handed back;
  - otherwise → the open fails.

#### `open.prefill-record` — What came of the prefill device, for this model's record
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (!cfg.prefill.device.empty())`
- The record holds one of three words:
  - `+1` → kept;
  - `-1` → refused by its check;
  - `0` → it would not open. That is one more load that did not keep it, not a verdict.

#### `open.cache-fit` — The cache is fitted to what is free once open
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::Impl::fit_cache_to_free`
- condition: `if (!moe.enabled || !moe.cache_brake || source.cache_budget() == 0) return;`
- Whether or not the kernel may drop the cache's entries, the budget becomes what the cache holds plus what is free less the plan's minimum margin, never under the floor (`CacheBrake::fitted`), before the first prompt fills it (#817).

#### `open.trials` — Which knobs this load times
- parent: —
- code: `core/src/engine/session_trials.cpp` · `Session::Impl::arm_trials`
- condition: `if (!t.enabled()) return;`
- The stages run in order, each when armed:
  1. threads (the incumbent and the candidates);
  2. overlap (both sides, when the hook exists);
  3. the decode without a draft, on a load that times one (`open.trials.draft-off`);
  4. rate, timing one side (`device_tier`, `width_side`, `shared_device_side` or `spec_side`); on a load that drafts, only `spec_side` (`record_side_rate`).
- A cost probe always measures the plain decode cost (`req.trial`).
- The side a load times is kept at what it decoded over its turns, less the rate probe's settling
  window, on every side alike: a side is compared once its cache is warm, not on the first touches of a
  cache that started empty.

#### `open.trials.draft-off` — A load that times a draft times the decode without it, in windows
- parent: `open.trials`
- when: a load times a draft
- code: `core/src/engine/session_trials.cpp` · `Session::Impl::arm_trials`
- condition: `trials.draft_off = trials.rate && t.spec_side > 0 && cfg.spec.uses_driver();`
- The side timed is the head or a draft model (`trial.spec_side` 1 or 2) → a stage between overlap and
  the rate: windows of the answer alternate drafting (the incumbent) and skipping the draft
  (`Impl::draft_paused`), as the thread count's do. A skipped step decodes one token and the draft
  context still catches up, so nothing reopens; it is timed as the target's pass alone.
- The verdict is a speed ratio, without against with (`finish_draft_off_stage`); the load goes on
  drafting whatever it says. The steps it skipped are left out of the drafting side's rate.
- Its prompts are timed without the draft's walk of them (`RunSummary::prefill_draft_seconds`), waited
  for only on this load.

### Opening cancellation

#### `open.stopped` — One stop predicate for every placement and opening stage
- parent: —
- code: `core/src/engine/opening_stop.h` · `opening_stopped`
- condition: `if (!cfg.stop || !cfg.stop->load(std::memory_order_relaxed)) return false;`
- Raised → report "the load was stopped", not a model/device failure. The flag is borrowed only
  until open returns. Checks are cooperative; an in-flight driver, metadata, warm-up or copy stage
  may finish before the next check.

#### `open.attempt.before` — Native fallbacks inherit the outer open's flag
- parent: `open.stopped`
- code: `core/src/engine/opening_stop.h` · `open_attempt`
- condition: `if (opening_stopped(attempt, error)) return {};`
- Replace the attempt's flag with the outer caller's, including an explicit fallback. Do not
  start the placement when stopped.

#### `open.attempt.after` — Discard a placement that succeeds after cancellation
- parent: `open.stopped`
- code: `core/src/engine/opening_stop.h` · `open_attempt`
- condition: `if (opening_stopped(attempt, error)) return {};`
- Return no session; normal ownership destroys the attempt's result.

#### `open.entry.stopped` — A cancelled primary never becomes a fallback verdict
- parent: `open.entry`
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `if (opening_stopped(cfg, error)) return nullptr;`
- Stop before examining the answer check or deciding whether to reopen.

#### `open.unopened.stopped` — A cancelled explicit fallback has no device-failure record
- parent: `open.unopened`
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `if (opening_stopped(cfg, error)) return nullptr;`
- Preserve the stop reason; never mark the primary device unviable for this cancelled open.

#### `open.reopen.stopped` — A cancelled answer-check fallback has no verdict
- parent: `open.reopen`
- code: `core/src/engine/session_open.cpp` · `Session::open`
- condition: `if (opening_stopped(cfg, error)) return nullptr;`
- Preserve the stop reason and skip the check's verdict/rate records.

#### `open.placed.admit` — A stopped placement starts no native opening
- parent: `open.stopped`
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (opening_stopped(cfg, error)) return nullptr;`

#### `open.load.admit` — Check before loading the model or the answer-check reference
- parent: `open.stopped`
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (o.stopped()) return false;`

#### `open.load.stop` — The public progress callback aborts weight loading
- parent: `open.stopped`
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (p->stop && p->stop->load(std::memory_order_relaxed)) return false;`
- The callback (the one that also logs the weights' copy) returns false after the flag is raised.
  The main model, answer-check reference and a separate draft file or MTP head use the same flag; llama.cpp owns cleanup of an aborted weight load.

#### `open.load.failed` — A stopped weight load is not a file error
- parent: `open.load.stop`
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (!m) {`
- condition: `if (o.stopped()) return false;`
- Cancellation keeps the stop reason; an ordinary failure keeps the model-load error, with the
  first error line llama.cpp logged while it loaded (`LlamaErrorCapture`): the cause, which the null
  pointer it returns does not carry.

#### `open.load.completed` — Free weights that arrive after the stop
- parent: `open.load.stop`
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (o.stopped()) {`
- Free the successfully returned model before handing it to the session or reference caller.

#### `open.load.mtp-head.failed` — A cancelled MTP-head load keeps the stop reason
- parent: `open.load.mtp-head`
- code: `core/src/engine/session_load.cpp` · `Session::Impl::load_model`
- condition: `if (!h) {`
- condition: `if (o.stopped()) return false;`
- The head borrows the main model's progress callback; a late success is owned and then discarded.

#### `open.steps` — Check between the initial opening stages
- parent: —
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (o.stopped() || !im.load_model(o)) return nullptr;`
- condition: `if (o.stopped() || !im.read_model(o)) return nullptr;`
- condition: `if (o.stopped() || !im.build_hook(o)) return nullptr;`
- condition: `if (o.stopped() || !im.create_contexts(o)) return nullptr;`
- condition: `if (o.stopped()) return nullptr;`
- No next stage begins after the flag is observed. In-flight work is allowed to finish safely.

#### `open.steps.spec` — Do not initialize speculation after cancellation
- parent: `open.steps`
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (o.stopped() || !im.init_speculation(o)) return nullptr;`

#### `open.steps.device-cache` — The device-cache stage also checks stop
- parent: `open.steps`
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (cfg.moe.device_cache_mb > 0 && (o.stopped() || !im.arm_device_cache(o))) return nullptr;`

#### `open.steps.prefill` — Check before opening the prefill device
- parent: `open.steps`
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (im.prefill && (o.stopped() || !im.open_prefill_device(o))) return nullptr;`

#### `open.steps.prefill-check` — Check before confirming the prefill device
- parent: `open.steps`
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (im.prefill && cfg.prefill.verify && (o.stopped() || !im.confirm_prefill_device(o))) return nullptr;`

#### `open.steps.ready` — Check before describing the completed placement
- parent: `open.steps`
- code: `core/src/engine/session_open.cpp` · `Session::open_placed`
- condition: `if (o.stopped()) return nullptr;`
- The outer attempt checks once more before returning the session to its caller.

## req — one request

`core/src/engine/session.cpp`, `Session::generate`. The steps run in this order:

1. `begin_generate`;
2. render the prompt;
3. tokenize it;
4. reuse the KV prefix;
5. prefill;
6. decode;
7. parse the answer;
8. trim the speculative KV;
9. finish.

`Session::perplexity` and `Session::decide` are the two other entry points.

<!-- dt:graph req -->
```mermaid
flowchart TD
    req_new_chat["<b>req.new-chat</b><br/>A new chat forgets the conversation"]
    req_render["<b>req.render</b><br/>Messages or a raw prompt"]
    req_render_no_think["<b>req.render.no-think</b><br/>Thinking off on a template that cannot switch it: prefill an empty reasoning"]
    req_render_fallback["<b>req.render.fallback</b><br/>Thinking off when neither the flag nor a prefill works"]
    req_render_thinking_summary["<b>req.render.thinking-summary</b><br/>Record how the fallback was applied"]
    req_render_effort["<b>req.render.effort</b><br/>The reasoning effort passed to the template, or not"]
    req_render_effort_setting["<b>req.render.effort.setting</b><br/>A saved level the template is known to refuse"]
    req_render_effort_saved["<b>req.render.effort.saved</b><br/>A saved level the template raised on"]
    req_render_effort_refusal["<b>req.render.effort-refusal</b><br/>Reject an unsupported level before rendering"]
    req_render_effort_raised["<b>req.render.effort-raised</b><br/>Identify a level the analyzer did not try"]
    req_render_grammar["<b>req.render.grammar</b><br/>The request's grammar, or the template's tool grammar"]
    req_render_parallel["<b>req.render.parallel</b><br/>Several tool calls in one turn: the request's, or the template's"]
    req_tokenize["<b>req.tokenize</b><br/>Text or images"]
    req_budget["<b>req.budget</b><br/>The answer budget"]
    req_trim_history["<b>req.trim-history</b><br/>Keep a window of complete turns for human chat"]
    req_reuse["<b>req.reuse</b><br/>Reuse the KV prefix this conversation already holds"]
    req_reuse_cut["<b>req.reuse.cut</b><br/>Cut the KV, or restore a checkpoint"]
    req_checkpoint_restore["<b>req.checkpoint.restore</b><br/>Which checkpoint can be restored"]
    req_media_spec_off["<b>req.media-spec-off</b><br/>An image in the conversation turns speculation off"]
    req_prefill_chunk["<b>req.prefill.chunk</b><br/>The prefill's pieces"]
    req_checkpoint_create["<b>req.checkpoint.create</b><br/>Where a checkpoint is taken"]
    req_prefill_place["<b>req.prefill.place</b><br/>This piece on the prefill device?"]
    req_prefill_batch["<b>req.prefill.batch</b><br/>How a piece is decoded"]
    req_prefill_fail["<b>req.prefill.fail</b><br/>A prefill decode failed"]
    req_trial_resume["<b>req.trial.resume</b><br/>Resume this load's trial before decoding"]
    req_sampler["<b>req.sampler</b><br/>The request's sampling, or the session's"]
    req_sampler_backend["<b>req.sampler.backend</b><br/>Sample greedy tokens on the backend device"]
    req_reasoning_budget["<b>req.reasoning-budget</b><br/>A reasoning span past its budget: its close is forced"]
    req_grammar["<b>req.grammar</b><br/>A token the grammar refuses"]
    req_decode_eog["<b>req.decode.eog</b><br/>End of generation"]
    req_draft["<b>req.draft</b><br/>Draft tokens to verify"]
    req_draft_ngram["<b>req.draft.ngram</b><br/>An n-gram draft from the context"]
    req_verify["<b>req.verify</b><br/>One decode: the token, or the token and its drafts"]
    req_decode_fail["<b>req.decode.fail</b><br/>A decode failed"]
    req_accept["<b>req.accept</b><br/>Accept drafts while they match"]
    req_stop_text["<b>req.stop-text</b><br/>A stop string in the answer"]
    req_brake["<b>req.brake</b><br/>A token stalled on a lost cache: brake the cache budget"]
    req_trial["<b>req.trial</b><br/>Feed the trial, or the cost probe"]
    req_trial_draft_off["<b>req.trial.draft-off</b><br/>The decode without a draft, recorded from the drafting load's windows"]
    req_trial_window["<b>req.trial.window</b><br/>A trial window closes: settle, cut, decide"]
    req_trial_overlap_flip["<b>req.trial.overlap-flip</b><br/>Overlap can be switched only where the hook exists"]
    req_end_check["<b>req.end-check</b><br/>Stop the loop"]
    req_parse["<b>req.parse</b><br/>Parse the answer"]
    req_trim["<b>req.trim</b><br/>Trim the KV past what was emitted"]
    req_backend_failed["<b>req.backend-failed</b><br/>A compute backend fails in the middle of a turn"]
    req_backend_failed_width["<b>req.backend-failed.width</b><br/>Keep the width the device failed at"]
    req_backend_failed_lost["<b>req.backend-failed.lost</b><br/>A graph that failed, or a device lost?"]
    req_backend_failed_close["<b>req.backend-failed.close</b><br/>Close the contexts, or leave them?"]
    req_finish["<b>req.finish</b><br/>Keep the turn, or roll it back"]
    req_abort["<b>req.abort</b><br/>Abort a graph"]
    req_ppl["<b>req.ppl</b><br/>Perplexity: stepped, or in pieces"]
    req_decide_prefix_cache["<b>req.decide.prefix-cache</b><br/>decide(): keep the shared prefix's state"]
    req_render -->|"chat"| req_render_no_think
    req_render -->|"chat"| req_render_fallback
    req_render_fallback -->|"rendered"| req_render_thinking_summary
    req_render -->|"chat"| req_render_effort
    req_render_effort --> req_render_effort_setting
    req_render_effort -->|"the template raised"| req_render_effort_saved
    req_render_effort -->|"before render"| req_render_effort_refusal
    req_render_effort -->|"render failed"| req_render_effort_raised
    req_render -->|"chat"| req_render_grammar
    req_render -->|"tools"| req_render_parallel
    req_tokenize -->|"tokenized"| req_budget
    req_tokenize -->|"prompt does not fit"| req_trim_history
    req_reuse -->|"prefix shorter than the KV"| req_reuse_cut
    req_reuse_cut -->|"cannot cut"| req_checkpoint_restore
    req_prefill_chunk -->|"each piece"| req_checkpoint_create
    req_prefill_chunk -->|"each piece"| req_prefill_place
    req_prefill_chunk -->|"each piece"| req_prefill_batch
    req_prefill_chunk -->|"decode failed"| req_prefill_fail
    req_sampler -->|"greedy, plain logits"| req_sampler_backend
    req_draft -->|"n-gram"| req_draft_ngram
    req_verify -->|"failed"| req_decode_fail
    req_verify -->|"decoded"| req_accept
    req_accept -->|"emitting"| req_stop_text
    req_trial -->|"draft-off windows timed"| req_trial_draft_off
    req_trial -->|"trial running"| req_trial_window
    req_trial -->|"overlap stage"| req_trial_overlap_flip
    req_backend_failed -->|"failed"| req_backend_failed_width
    req_backend_failed_width -->|"the error was returned"| req_backend_failed_lost
    req_backend_failed -->|"a context is freed"| req_backend_failed_close
    req_new_chat -.-> req_render
    req_render -.-> req_tokenize
    req_tokenize -.-> req_reuse
    req_reuse -.-> req_media_spec_off
    req_media_spec_off -.-> req_prefill_chunk
    req_prefill_chunk -.-> req_trial_resume
    req_trial_resume -.-> req_sampler
    req_sampler -.-> req_reasoning_budget
    req_reasoning_budget -.-> req_grammar
    req_grammar -.-> req_decode_eog
    req_decode_eog -.-> req_draft
    req_draft -.-> req_verify
    req_verify -.-> req_brake
    req_brake -.-> req_trial
    req_trial -.-> req_end_check
    req_end_check -.-> req_parse
    req_parse -.-> req_trim
    req_trim -.-> req_backend_failed
    req_backend_failed -.-> req_finish
    req_finish -.-> req_abort
    req_abort -.-> req_ppl
    req_ppl -.-> req_decide_prefix_cache
```
<!-- /dt:graph -->

#### `req.new-chat` — A new chat forgets the conversation
- parent: —
- code: `core/src/engine/session_turn.cpp` · `Session::Impl::begin_generate`
- condition: `if (req.clear_kv) {`
- yes → the KV cells are cleared (not the data), along with the draft context, the history, the
  checkpoints and the sampler.
- Always: the cancel latch is reset, and a kept `decide()` prefix is dropped.

#### `req.render` — Messages or a raw prompt
- parent: —
- code: `core/src/engine/turn_prompt.cpp` · `Turn::render_prompt`
- condition: `if (!chat_on) {`
- No chat template, or a raw request (`req.raw`, a text completion, which takes no messages, tools,
  schema or grammar) → the prompt as given. A raw request on a chat session still reuses the KV
  (`req.reuse`).
- Otherwise → messages replace the history, or a user message is pushed. The template is then
  applied.
- A template that throws:
  - with a structured request → refused;
  - otherwise → raw for this turn.

#### `req.render.no-think` — Thinking off on a template that cannot switch it: prefill an empty reasoning
- parent: `req.render`
- when: chat
- code: `core/src/engine/thinking_control.cpp` · `build_turn_inputs`
- condition: `if (!think && ctl == ThinkControl::Prefill) {`
- The answer then starts after an empty reasoning block.

#### `req.render.fallback` — Thinking off when neither the flag nor a prefill works
- parent: `req.render`
- when: chat
- code: `core/src/engine/thinking_control.cpp` · `resolve_thinking`
- condition: `if (!req.think && ctl == ThinkControl::None) {`
- condition: `if (out.budget == RunConfig::reasoning_budget_unlimited) out.budget = 0;`
- condition: `if (!effort.empty() && (!off || listed(caps.levels, effort))) {`
- Keep an explicit budget and level. Otherwise close the span immediately and pass a supported
  off level or the lowest listed effort. A grammar alone does not request this fallback.

#### `req.render.thinking-summary` — Record how the fallback was applied
- parent: `req.render.fallback`
- when: rendered
- code: `core/src/engine/turn_prompt.cpp` · `Turn::render_prompt`
- condition: `if (thinking.fallback)`
- Record the resolved budget and level and whether the turn's reasoning sampler is active.

#### `req.render.effort` — The reasoning effort passed to the template, or not
- parent: `req.render`
- when: chat
- code: `core/src/engine/thinking_control.cpp` · `build_turn_inputs`
- condition: `if (!effort.empty())`
- Pass the resolved level to the template. Outside `req.render.fallback`, only a thinking turn
  gets a non-off level and only a non-thinking turn gets a supported off level.

#### `req.render.effort.setting` — A saved level the template is known to refuse
- parent: `req.render.effort`
- code: `core/src/engine/thinking_control.cpp` · `resolve_thinking`
- condition: `if (req.effort_from_settings) {`
- The person's setting, one for every model → the level is left out with a line in the log: the template's
  default holds, or the least level in `req.render.fallback`.
- The request's own level → `req.render.effort-refusal`.

#### `req.render.effort.saved` — A saved level the template raised on
- parent: `req.render.effort`
- when: the template raised
- code: `core/src/engine/thinking_control.cpp` · `render_with_effort`
- condition: `if (raised.empty()) throw;`
- llama.cpp tries the levels it knows, and a setting is free text. The level is the setting's and is what the
  template refused (`effort_raised`) → the turn is rendered again without it.
- The request's own level, or another cause → the turn is refused.

#### `req.render.effort-refusal` — Reject an unsupported level before rendering
- parent: `req.render.effort`
- when: before render
- code: `core/src/engine/thinking_control.cpp` · `effort_refusal`
- condition: `if (effort.empty() || reasoning_effort_off(effort) || !listed(caps.rejected, effort)) return {};`
- Validate only the resolved effort. A rejected level is an invalid request even during fallback.

#### `req.render.effort-raised` — Identify a level the analyzer did not try
- parent: `req.render.effort`
- when: render failed
- code: `core/src/engine/thinking_control.cpp` · `effort_raised`
- condition: `if (effort.empty() || reasoning_effort_off(effort) || caps.levels.empty() || listed(caps.levels, effort)) return {};`
- Attribute a render error to the resolved non-off effort only when the template lists other levels.

#### `req.render.grammar` — The request's grammar, or the template's tool grammar
- parent: `req.render`
- when: chat
- code: `core/src/engine/turn_prompt.cpp` · `Turn::render_prompt`
- condition: `if (!req.grammar.empty()) {`
- condition: `if (!prefilled_answer || constrained()) {`
- A request GBNF replaces the template's grammar (not lazy).
- A constrained request whose grammar will not load → refused. A tool grammar that will not load
  → a warning, and the turn runs unconstrained.

#### `req.render.parallel` — Several tool calls in one turn: the request's, or the template's
- parent: `req.render`
- when: tools
- code: `core/src/engine/chat_messages.cpp` · `add_tools`
- condition: `inputs.parallel_tool_calls = parallel.value_or(template_parallel);`
- The request's `parallel_tool_calls` when it sends one (on `/v1/messages`,
  `disable_parallel_tool_use: true` is false). Otherwise what the template supports
  (`supports_parallel_tool_calls`, read at open), as llama-server decides it.
- false → on a parser that holds to it (Qwen3.5's), the tool grammar refuses a second call and the
  parser keeps the first. The rendered prompt is the same either way.

#### `req.tokenize` — Text or images
- parent: —
- code: `core/src/engine/turn_prompt.cpp` · `Turn::tokenize_prompt`
- condition: `if (!images.empty()) {`
- Images → `MediaInput::tokenize`.
- A non-causal image wider than the graph → refused (`width_refusal`).

#### `req.budget` — The answer budget
- parent: `req.tokenize`
- when: tokenized
- code: `core/src/engine/turn_prompt.cpp` · `Turn::tokenize_prompt`
- condition: `n_predict = req.n_predict > 0 ? std::min(req.n_predict, ctx_room) : ctx_room;`
- No room left (8 tokens are kept for the turn's end) → ContextFull.
- Otherwise → the request's budget, capped at the room, or the whole room.

#### `req.trim-history` — Keep a window of complete turns for human chat
- parent: `req.tokenize`
- when: prompt does not fit
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prepare`
- condition: `if (!req.trim_chat_history || res.error_kind != RunError::ContextFull) return false;`
- A protocol request returns its original error. A local plain chat tries suffixes beginning at a user
  message with all system messages retained. After a successful trim, forget every old checkpoint
  and prefill the selected prompt once from an empty memory.

#### `req.reuse` — Reuse the KV prefix this conversation already holds
- parent: —
- code: `core/src/engine/turn_prompt.cpp` · `Turn::reuse_kv_prefix`
- condition: `if (!keeps_kv || im.kv.empty()) return;`
- A session opened without chat turns (no token record), or an empty KV → prefill everything. A
  raw prompt on a chat session is diffed like any other turn: a repeated text completion prefills
  only what changed.
- Otherwise → the common prefix is kept, but at least one token is always prefilled. An image must
  be the same span at the same place.

#### `req.reuse.cut` — Cut the KV, or restore a checkpoint
- parent: `req.reuse`
- when: prefix shorter than the KV
- code: `core/src/engine/session_impl.h` · `Session::Impl::keep_kv_prefix`
- condition: `if (!checkpoints.memory_covers(checkpoint_contexts(), (int64_t) n) ||`
- A cut inside an image moves to the image's start.
- The memory covers the cut (no SWA hole), and llama.cpp removes the tail → kept to the cut.
- Otherwise → the newest checkpoint at or before the cut is restored (`req.checkpoint.restore`).
  None → the KV is cleared.

#### `req.checkpoint.restore` — Which checkpoint can be restored
- parent: `req.reuse.cut`
- when: cannot cut
- code: `core/src/engine/context_checkpoints.cpp` · `ContextCheckpoints::restore`
- condition: `if (k.pos_max >= pos_eval || !(k.pos_min < thold || k.pos_min == 0)) continue;`
- It walks the checkpoints newest first. One within the SWA window rule restores, and the
  checkpoints after it are dropped.

#### `req.media-spec-off` — An image in the conversation turns speculation off
- parent: —
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prefill`
- condition: `if (im.media_in_conversation && (spec_on || driver_on)) {`
- Speculation stays off until the next new chat.

#### `req.prefill.chunk` — The prefill's pieces
- parent: —
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prefill`
- condition: `int chunk = span ? (int) span->n_tokens : std::min(pf_step, run_end - i);`
- An image → its whole span.
- Text → up to `pf_step`, which is the device's piece with a prefill device, else `n_batch`. Text
  never runs past the next image. With chat, it is cut again at a checkpoint stop.

#### `req.checkpoint.create` — Where a checkpoint is taken
- parent: `req.prefill.chunk`
- when: each piece
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prefill`
- condition: `if (keeps_kv && i > (int) n_common && im.checkpoints.wanted_at(stops, i, chunk))`
- At user turn starts, and near the prompt's end (`k_checkpoint_tail_tokens + n_ubatch`, and 4),
  each spaced at least `checkpoint_min_step` apart. Then one at the end of an image, and one at
  the prompt's end.
- When the store is full, older near-duplicates are pruned first, then the oldest unheld entry.

#### `req.prefill.place` — This piece on the prefill device?
- parent: `req.prefill.chunk`
- when: each piece
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prefill`
- condition: `const bool on_dev = im.place_prefill(chunk >= im.cfg.prefill.min_tokens);`
- At least `prefill.min_tokens` wide → on the device. The arena takes its slots (lending the host
  cache with on-demand slots), and the hook switches to `tok.arena`.
- Slots that cannot be taken → this piece runs on the host.
- Narrower → the host.

#### `req.prefill.batch` — How a piece is decoded
- parent: `req.prefill.chunk`
- when: each piece
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prefill`
- condition: `if (span) {`
- An image → `MediaInput::decode_media` (non-causal attention where the model asks for it).
- MTP → its batch, so the head sees it.
- Media in the conversation → positions from the stream's map.
- Otherwise → a plain batch.

#### `req.prefill.fail` — A prefill decode failed
- parent: `req.prefill.chunk`
- when: decode failed
- code: `core/src/engine/turn_prompt.cpp` · `Turn::prefill`
- condition: `if (im.cancelled()) {`
- condition: `if (im.source.fatal())`
- Cancelled → the turn rolls back, and the answer is a cancel.
- The expert stream failed → an I/O error.
- Otherwise → a decode error.

#### `req.trial.resume` — Resume this load's trial before decoding
- parent: —
- code: `core/src/engine/session_trials.cpp` · `Session::Impl::resume_trial`
- condition: `if (trials.stage == stage_done && !costing) return;`
- A trial in progress → its current arm is applied: a thread count, or overlap on/off.

#### `req.sampler` — The request's sampling, or the session's
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::arm_sampler`
- condition: `if (!req.sampling && !d.penalized()) return true;`
- No override and no session penalty → the session's chain (`open.sampler`).
- Otherwise → a chain of its own, the request's values over the session's. A session penalty
  (`--presence-penalty` and the rest) is only ever in this chain: the session's chain is never
  reset between the turns of a chat, so a penalty there would count every earlier conversation.
  Zero temperature with no penalties or bias is argmax.

#### `req.sampler.backend` — Sample greedy tokens on the backend device
- parent: `req.sampler`
- when: greedy, plain logits
- code: `core/src/engine/backend_sampler.cpp` · `classify_backend_sampler`
- condition: `if (grammar_active || req.n_probs > 0) return out;`
- condition: `if (!r.logit_bias.empty()) return out;`
- condition: `if (repeat != 1.0f || frequency != 0.0f || presence != 0.0f) return out;`
- condition: `if (temp > 0.0f) return out;`
- Eligible (`temp <= 0`, no grammar, no `n_probs`, no `logit_bias`, no penalties) → attach a greedy
  chain via `llama_set_sampler` and read tokens via `llama_get_sampled_token_ith` on plain and
  speculative verify batches, skipping the full-vocabulary D2H logits copy.
- Otherwise, or if the backend refuses or returns `LLAMA_TOKEN_NULL` → fall back to the host path
  (`llama_get_logits_ith`).

#### `req.reasoning-budget` — A reasoning span past its budget: its close is forced
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::sample`
- condition: `if (reasoning_budget.active()) {`
- Armed when the request's `reasoning_budget` is 0 or more and the template declares a reasoning
  span (`thinking_start_tag`, `thinking_end_tags`). A generation prompt that opens the span and does
  not close it starts the count at the model's first token.
- Past the budget → the template's first close is forced token by token (llama.cpp's
  reasoning-budget sampler); a draft that is not the forced token ends the verified group.

#### `req.grammar` — A token the grammar refuses
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::sample`
- condition: `if (!grammar.allows(t)) {`
- The vocabulary is masked, and the token re-drawn from what is allowed. With nothing allowed:
  - constrained → InvalidOutput;
  - a tool guide → the token stands.

#### `req.decode.eog` — End of generation
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::decode`
- condition: `if (llama_vocab_is_eog(im.vocab, tok)) break;`
- The EOG token is never decoded or emitted.

#### `req.draft` — Draft tokens to verify
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::draft`
- condition: `if (!spec_on || room <= 0) return true;`
- condition: `if (driver_on) {`
- A head or a drafter → the upstream driver's draft, capped at the room.
- n-gram → `req.draft.ngram`.

#### `req.draft.ngram` — An n-gram draft from the context
- parent: `req.draft`
- when: n-gram
- code: `core/src/engine/ngram_draft.cpp` · `ngram_draft`
- condition: `if (best_m < min_match) return 0;`
- The longest earlier match of the context's tail is found. When it is at least `ngram_min_match`
  long, the tokens that followed it are drafted.

#### `req.verify` — One decode: the token, or the token and its drafts
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::verify_decode`
- condition: `s.wide = spec_on && s.n_draft > 0;`
- With drafts → one wide batch with every row's logits. Otherwise → one token.
- A decode never goes to the prefill device.

#### `req.decode.fail` — A decode failed
- parent: `req.verify`
- when: failed
- code: `core/src/engine/turn_decode.cpp` · `Turn::decode`
- condition: `if (rc != 0) {`
- Cancelled → the loop ends, and `finish` rolls back.
- The stream failed → an I/O error. Otherwise → a decode error.

#### `req.accept` — Accept drafts while they match
- parent: `req.verify`
- when: decoded
- code: `core/src/engine/turn_decode.cpp` · `Turn::accept`
- condition: `if (want != im.draft_buf[i]) break;`
- Greedy (no chain) → each draft is accepted while it is the target's argmax and the grammar allows
  it.
- Under a sampling chain → each draft is accepted while it equals a draw from that chain at its row
  (`Turn::draw_draft`, held to the grammar by `Turn::sample`), one draw per emitted token. The draw
  that rejects a draft is the next token and is not drawn again.
- An EOG ends the run, counted but not emitted.
- After a partial accept → the target KV is cut after the accepted tokens.

#### `req.stop-text` — A stop string in the answer
- parent: `req.accept`
- when: emitting
- code: `core/src/engine/turn_decode.cpp` · `Turn::emit`
- condition: `if (!req.stop_text.empty()) {`
- A stop is searched only once the answer has started (after any reasoning). When found → the
  answer is cut there and the turn ends. A tail that could still begin a stop is held back.

#### `req.brake` — A token stalled on a lost cache: brake the cache budget
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::brake_cache`
- condition: `if (!im.brake.stalled(last_compute_s)) return;`
- A stall is twice the median of the recent tokens. When one happens and the kernel took cache
  pages back, the budget halves, down to the floor (`tok.budget`).
- Off without `cache_brake`, with no cache, or under a trial candidate.

#### `req.trial` — Feed the trial, or the cost probe
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::decode`
- condition: `if (im.trials.stage != im.stage_done)`
- A trial running → `req.trial.window`. Otherwise → the cost probe records the plain decode cost
  for the next plan (`plan.decode-cost`).

#### `req.trial.draft-off` — The decode without a draft, recorded from the drafting load's windows
- parent: `req.trial`
- when: draft-off windows timed
- code: `core/src/engine/session_trials.cpp` · `Session::Impl::note_request_mix`
- condition: `if (trials.draft_off_ratio > 0.0) {`
- Recorded where the drafting side's rate is (`record_side_rate`): `no_spec_tps` = that rate times the
  windows' ratio, so both are a whole load's rate alike; `no_spec_prompt_tps` from the prompts less the
  draft's walk. On a device expert cache, `device_cache_tps`, `device_cache_draft_tps`, and the
  undrafted cache prompt rate are also recorded from the same load. The plan after weighs the sides
  with no load of its own without a draft (`plan.spec.sides`).

#### `req.trial.window` — A trial window closes: settle, cut, decide
- parent: `req.trial`
- when: trial running
- code: `core/src/engine/knob_trial.cpp` · `KnobTrial::close_window`
- condition: `if (phase_ == Phase::Settle) {`
- The trial alternates its arms over windows:
  - it settles first, until the hit rate holds;
  - a candidate clearly slower is cut early, or after losing most rounds;
  - once every round is in, the winner is the candidate faster by 10%, else the incumbent.
- The winner is recorded (threads, overlap), and the next stage starts.

#### `req.trial.overlap-flip` — Overlap can be switched only where the hook exists
- parent: `req.trial`
- when: overlap stage
- code: `core/src/engine/session_trials.cpp` · `Session::Impl::apply_trial_arm`
- condition: `if (source.overlap() == on || source.set_overlap(on)) return true;`
- The switch fails → the configured setting stays, and the stage is abandoned.

#### `req.end-check` — Stop the loop
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::decode`
- condition: `if (s.eog_hit || stop_hit || (constrained() && n_gen >= n_predict)) break;`
- Under a grammar, a cancel is checked here too. Unconstrained, a cancel arrives through the abort
  callback (`req.abort`).

#### `req.parse` — Parse the answer
- parent: —
- code: `core/src/engine/session_turn.cpp` · `Turn::parse_result`
- condition: `if (structured() && complete) {`
- Structured and complete → it must parse and validate against the schema, else InvalidOutput.
- An unstructured parse that finds nothing → the raw text.

#### `req.trim` — Trim the KV past what was emitted
- parent: —
- code: `core/src/engine/turn_decode.cpp` · `Turn::trim_speculative_kv`
- condition: `if (!spec_on) return;`
- With speculation, rejected drafts may sit in the KV past the answer. They are cut:
  - with chat → to the kept prefix;
  - otherwise → removed (cleared if that fails).

#### `req.backend-failed` — A compute backend fails in the middle of a turn
- parent: —
- code: `core/src/engine/session_turn.cpp` · `Session::generate`
- condition: `} catch (const std::exception & e) {`
- A backend that loses its device fails the graph, and `llama_decode` returns an error (ggml's Vulkan
  backend), or throws from inside it. A throw is caught around the prefill and the decode → the turn
  fails as a failed decode does (`RunError::Failed`, not recoverable: `srv.chat.error` closes the
  session).

#### `req.backend-failed.width` — Keep the width the device failed at
- parent: `req.backend-failed`
- when: failed
- code: `core/src/engine/session_turn.cpp` · `Impl::keep_failed_width`
- condition: `if (!trials.result.keep_failed_width(prompt_widest_pass, (int) llama_n_ubatch(ctx.get()))) return;`
- It failed under a prompt pass (`Impl::prompt_pass`, around every prefill decode), or on the first
  graph after the prompt, and a device computes part of the graph → the width of the prompt's widest
  pass is recorded (`MeasuredKnobs::device_failed_width`, the narrowest of the record's), and
  `plan.failed-width` halves it on the next plan. The widest, not the one that reported it: a device's
  graph is queued, so a loss shows on a later one.
- A widest pass narrower than both the run's graph and the narrowest a plan chooses → nothing recorded:
  a loss under a few tokens says nothing about the width.
- Anything else (a later decode step, a host allocation, an encoder) → nothing recorded.

#### `req.backend-failed.lost` — A graph that failed, or a device lost?
- parent: `req.backend-failed.width`
- when: the error was returned
- code: `core/src/engine/session_turn.cpp` · `Impl::keep_failed_width_if_lost`
- condition: `if (rc == decode_backend_failed && device_lost()) keep_failed_width();`
- A device of the run cannot compute one addition on a backend opened anew → it is lost, and the width is
  recorded.
- They all can → the graph failed for the moment (Metal, out of memory another program held): the turn
  failed, and nothing is recorded, since the record narrows every later plan.

#### `req.backend-failed.close` — Close the contexts, or leave them?
- parent: `req.backend-failed`
- when: a context is freed
- code: `core/src/engine/context_close.cpp` · `contexts_can_close`
- condition: `for (llama_context * c : contexts) {`
- llama.cpp waits for a context's backends inside its destructor, and a backend that lost its device may
  throw there, which ends the process. The wait is asked for first, where the throw is caught. The
  target's context and the draft's are asked together, since one is opened on the other.
- Every backend answers → they are freed.
- One throws → they are left as they are, with an error in the log, and the rest of the session closes.
  `bmoe::backend_lost` is true from then on, and a server ends (`srv.backend-lost`).

#### `req.finish` — Keep the turn, or roll it back
- parent: —
- code: `core/src/engine/session_turn.cpp` · `Turn::finish`
- condition: `if (res.cancelled) {`
- Cancelled → rolled back to before the turn.
- Chat → the assistant's message joins the history.

#### `req.abort` — Abort a graph
- parent: —
- code: `core/src/engine/session_contexts.cpp` · `Session::Impl::install_abort_callback`
- condition: `if (p->cancelled()) {`
- A cancel (or the caller's stop) aborts the running graph. So does a fatal stream error:
  - an I/O error;
  - a row-stream failure;
  - an overlap failure.

#### `req.ppl` — Perplexity: stepped, or in pieces
- parent: —
- code: `core/src/engine/session_eval.cpp` · `Session::perplexity`
- condition: `if (req.step) {`
- Stepped → one token per decode, as a decode would.
- Otherwise → prefill pieces, each placed on the prefill device when wide enough.
- The conversation is dropped first.

#### `req.decide.prefix-cache` — `decide()`: keep the shared prefix's state
- parent: —
- code: `core/src/engine/session_eval.cpp` · `Session::decide`
- condition: `if (!im.decide_cache_chosen) {`
- Chosen once per session. With a prefill device → off. Otherwise → `decide.prefix_cache` (auto is
  on).

## tok — one token, one MoE layer

`core/src/moe/router_hook.cpp` (`RouterHook::on_eval`, called twice per node: once to ask whether
to observe it, once to observe it) and `core/src/moe/expert_stream_source.cpp` (the streamer).
On each MoE layer, the top-k node (the router's choice) is where experts are read.

<!-- dt:graph tok -->
```mermaid
flowchart TD
    tok_capture["<b>tok.capture</b><br/>Load-time capture"]
    tok_arena["<b>tok.arena</b><br/>A prefill piece on the device"]
    tok_rows["<b>tok.rows</b><br/>Serve table rows the graph gathers"]
    tok_ask["<b>tok.ask</b><br/>Which nodes the hook observes"]
    tok_topk["<b>tok.topk</b><br/>The router chose: per MoE layer"]
    tok_drop_close["<b>tok.drop.close</b><br/>The previous layer's drop never saw its last weight node: load it now"]
    tok_device_ids["<b>tok.device-ids</b><br/>Router ids on a device"]
    tok_device_ids_lost["<b>tok.device-ids.lost</b><br/>An id no expert has"]
    tok_substitute["<b>tok.substitute</b><br/>Prefer resident experts (lossy)"]
    tok_route_ahead["<b>tok.route-ahead</b><br/>Route-ahead (lossy): predict and override a later layer's choice"]
    tok_route_ahead_watchdog["<b>tok.route-ahead.watchdog</b><br/>Route-ahead disarms itself when it drifts"]
    tok_predict_prefetch["<b>tok.predict-prefetch</b><br/>Predict layer il+2 and prefetch it"]
    tok_drop_defer["<b>tok.drop.defer</b><br/>Drop cold experts (lossy): wait for the routing weights"]
    tok_drop_apply["<b>tok.drop.apply</b><br/>Drop a slot: not the best, not resident, light"]
    tok_prefetch_temporal["<b>tok.prefetch.temporal</b><br/>Prefetch the next layers' previous experts"]
    tok_load["<b>tok.load</b><br/>Load a layer's routed experts"]
    tok_load_cold["<b>tok.load.cold</b><br/>A wide prefill batch is admitted cold"]
    tok_load_stage["<b>tok.load.stage</b><br/>No cache: re-read; cache: hit or miss"]
    tok_cache_touch["<b>tok.cache.touch</b><br/>Hit, miss, or a page the kernel took back"]
    tok_load_read["<b>tok.load.read</b><br/>Read inline or across lanes"]
    tok_load_async["<b>tok.load.async</b><br/>Overlap: queue the reads, let the matmul wait per expert"]
    tok_evict["<b>tok.evict</b><br/>Over budget: evict"]
    tok_spec_quiesce["<b>tok.spec.quiesce</b><br/>Speculative reads before a load: adopt or cancel"]
    tok_prefetch["<b>tok.prefetch</b><br/>Queue a prefetch"]
    tok_pin["<b>tok.pin</b><br/>Lock the cache's pages while the lock fits"]
    tok_budget["<b>tok.budget</b><br/>Move the cache budget between tokens"]
    tok_topk -->|"streaming"| tok_drop_close
    tok_topk -->|"streaming"| tok_device_ids
    tok_device_ids -->|"copied"| tok_device_ids_lost
    tok_topk -->|"streaming"| tok_substitute
    tok_topk -->|"streaming"| tok_route_ahead
    tok_route_ahead -->|"submitting"| tok_route_ahead_watchdog
    tok_topk -->|"streaming"| tok_predict_prefetch
    tok_topk -->|"streaming"| tok_drop_defer
    tok_drop_defer -->|"deferred"| tok_drop_apply
    tok_topk -->|"streaming"| tok_prefetch_temporal
    tok_load -->|"each load"| tok_load_cold
    tok_load -->|"each load"| tok_load_stage
    tok_load_stage -->|"cache"| tok_cache_touch
    tok_load_stage -->|"misses"| tok_load_read
    tok_load -->|"overlap"| tok_load_async
    tok_load -->|"after the reads"| tok_evict
    tok_load -->|"each load"| tok_spec_quiesce
    tok_capture -.-> tok_arena
    tok_arena -.-> tok_rows
    tok_rows -.-> tok_ask
    tok_ask -.-> tok_topk
    tok_topk -.-> tok_load
    tok_load -.-> tok_prefetch
    tok_prefetch -.-> tok_pin
    tok_pin -.-> tok_budget
```
<!-- /dt:graph -->

#### `tok.capture` — Load-time capture
- parent: —
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_eval`
- condition: `if (capturing_) {`
- Only during a warm-up decode at open: every node's sources are recorded (`open.stream.servable`).

#### `tok.arena` — A prefill piece on the device
- parent: —
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_eval`
- condition: `if (device_arena_) return arena_eval(t, ask, probe_ask);`
- While a piece is placed (`req.prefill.place`) → only the arena's barriers. The routed experts are
  uploaded per layer, and the dense weights at each layer's end.
- None of the host streaming below runs.

#### `tok.rows` — Serve table rows the graph gathers
- parent: —
- code: `core/src/moe/router_hook.cpp` · `RouterHook::serve_rows`
- condition: `if (table && row_source_->serves(table)) {`
- A `GET_ROWS` on a streamed table → only the rows the indices name are read (`RowStream::gather`).
  Any other reader → the whole table.
- A failure marks the stream fatal, and the graph aborts.

#### `tok.ask` — Which nodes the hook observes
- parent: —
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_eval`
- condition: `return ctrace_iso || want_topk || weights_iso || (is_logits && predict_log_) || probe_ask;`
- Five kinds of node are observed:
  - the top-k node, when streaming or recording;
  - the routing weights, while dropping is armed (until the chain's last weight node is learnt);
  - the gate logits, for the prediction log;
  - decide's probe nodes;
  - the compute trace.
- Route-ahead and prefetch do not isolate the gate matmul.

#### `tok.topk` — The router chose: per MoE layer
- parent: —
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_eval`
- condition: `if (is_topk && t->data && t->type == GGML_TYPE_I32) {`
- Streaming → `RouterHook::on_topk`, whose steps follow in order.
- Not streaming → the routing record only.

#### `tok.drop.close` — The previous layer's drop never saw its last weight node: load it now
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_drop.cpp` · `RouterHook::close_drop_layer`
- condition: `if (D.deferred && source_) {`
- A layer deferred for dropping whose terminal node never came → loaded undropped, and its
  terminal is forgotten.

#### `tok.device-ids` — Router ids on a device
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_topk`
- condition: `if (!on_host) {`
- The ids are copied to the host. Such a layer skips substitution, route-ahead and drop. It still
  loads.

#### `tok.device-ids.lost` — An id no expert has
- parent: `tok.device-ids`
- when: copied
- code: `core/src/moe/router_hook.cpp` · `RouterHook::check_device_routing`
- condition: `if (e < 0 || e >= n)`
- The device failed under the graph and its copy was never made. Thrown → the turn fails
  (`req.backend-failed`), before the experts' matmul reads the id.

#### `tok.substitute` — Prefer resident experts (lossy)
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_topk`
- condition: `if (on_host && substitute_armed()) apply_substitute(t, il, nu, nt);`
- It runs on decode, with `substitute_lambda > 0`. The scores of resident experts are boosted by
  `lambda × spread`, and the top-k is re-ranked. Changed ids are written into the graph.

#### `tok.route-ahead` — Route-ahead (lossy): predict and override a later layer's choice
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_topk`
- condition: `if (on_host && route_ahead_ > 0 && batch_phase_ == 1) {`
- It runs on decode, in three parts:
  1. A worker's finished prediction is collected. Its resident experts are retained, and the rest
     are prefetched.
  2. This layer's input is submitted to predict layer `il + route_ahead`.
  3. When this layer was predicted and the batch is one token → its ids are overwritten with the
     prediction. A wide batch keeps the router's choice.

#### `tok.route-ahead.watchdog` — Route-ahead disarms itself when it drifts
- parent: `tok.route-ahead`
- when: submitting
- code: `core/src/moe/router_route_ahead.cpp` · `RouterHook::route_ahead_submit`
- condition: `if (wd_slots_ >= wd_min_slots && (double) wd_hits_ < wd_min_frac * (double) wd_slots_) {`
- Every 512 routings, the prediction is checked against the router. Under 98% agreement over 2048
  slots → route-ahead is off for the session.

#### `tok.predict-prefetch` — Predict layer il+2 and prefetch it
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_predict.cpp` · `RouterHook::predict_at_topk`
- condition: `if (!predict_prefetch_ || wd_tripped_ || batch_phase_ != 1 || !source_) return;`
- It runs on decode, with its own watchdog. The prediction's resident experts are retained after
  the load, and the rest are prefetched.

#### `tok.drop.defer` — Drop cold experts (lossy): wait for the routing weights
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_topk`
- condition: `if (defer) {`
- With dropping armed and the layer's terminal weight node known → the load waits for that node
  (`tok.drop.apply`).
- Otherwise → `tok.load` now, then the predictors' prefetch.

#### `tok.drop.apply` — Drop a slot: not the best, not resident, light
- parent: `tok.drop.defer`
- when: deferred
- code: `core/src/moe/router_drop.cpp` · `RouterHook::apply_drop`
- condition: `const bool drop = k != best && drop_res_[idx] == route_miss && drop_w_[idx] < thr;`
- A slot is dropped when it is not the token's heaviest, would be a miss, and weighs under
  `drop_cold_frac / k`. Its weight goes to 0 and its id to the best one. The survivors are
  renormalized when `drop_renorm` is set. Then `tok.load`.

#### `tok.prefetch.temporal` — Prefetch the next layers' previous experts
- parent: `tok.topk`
- when: streaming
- code: `core/src/moe/router_hook.cpp` · `RouterHook::on_topk`
- condition: `if (prefetch_layers_ > 0 && il >= 0 && il < n_layer_) {`
- For the next `prefetch_layers` layers, the experts the last token used there are prefetched. Not
  phase-gated: it runs during prefill too.

#### `tok.load` — Load a layer's routed experts
- parent: —
- code: `core/src/moe/expert_stream_io.cpp` · `ExpertStreamSource::load_layer`
- condition: `if (!active_ || il < 0 || il >= n_layer_ || !layers_[il].bound || !ids || n_ids <= 0) return false;`
- An unbound layer (experts on a device) → nothing; it stays as mapped.
- Overlap → `tok.load.async`. Otherwise the read is synchronous, here.

#### `tok.load.cold` — A wide prefill batch is admitted cold
- parent: `tok.load`
- when: each load
- code: `core/src/moe/expert_stream_io.cpp` · `ExpertStreamSource::load_layer`
- condition: `cold_batch_ = prefill_cold_ && cache_max_ && top_k_ > 0 && n_ids >= top_k_ * cold_min_tokens_;`
- A batch of at least 32 tokens' worth of ids → its misses go to the cache's cold end, and its hits
  do not bump frequency. A long prompt then does not flush the decode's working set.

#### `tok.load.stage` — No cache: re-read; cache: hit or miss
- parent: `tok.load`
- when: each load
- code: `core/src/moe/expert_stream_io.cpp` · `ExpertStreamSource::load_layer`
- condition: `if (cache_max_ == 0) {`
- No cache → every routed expert is read into the shared slot.
- Cache → `tok.cache.touch`. Only the misses are read.

#### `tok.cache.touch` — Hit, miss, or a page the kernel took back
- parent: `tok.load.stage`
- when: cache
- code: `core/src/moe/expert_cache.cpp` · `ExpertStreamSource::touch_entry`
- condition: `const bool lost = cvalid_[id] && !disc_.take_back(id);`
- condition: `if (cvalid_[id]) {`
- Resident and intact → a hit, moved to the LRU front.
- Resident but discarded by the kernel → re-read in place, and the budget follows the drop down.
- Not resident → the pages are committed (pinned while the lock fits, `tok.pin`), then read.
  Admitted at the front, or the cold end for a cold batch.

#### `tok.load.read` — Read inline or across lanes
- parent: `tok.load.stage`
- when: misses
- code: `core/src/moe/expert_stream_io.cpp` · `ExpertStreamSource::load_layer`
- condition: `if (io_threads_ <= 1 || njobs <= 1) {`
- One lane, or one job → read on the eval thread.
- Otherwise → the batch is published. The eval thread reads as lane 0 next to the workers.

#### `tok.load.async` — Overlap: queue the reads, let the matmul wait per expert
- parent: `tok.load`
- when: overlap
- code: `core/src/moe/expert_stream_io.cpp` · `ExpertStreamSource::load_layer_async`
- condition: `const bool two_wave = two_wave_ && !load_all_ && p0 >= 0;`
- The reads are queued per projection, with hits marked ready. Two-wave reads the first projection
  first. The fork's expert-ready hook ([seam.md](seam.md)) makes each expert's matmul wait for its
  bytes.

#### `tok.evict` — Over budget: evict
- parent: `tok.load`
- when: after the reads
- code: `core/src/moe/expert_cache.cpp` · `ExpertStreamSource::evict_to_budget`
- condition: `if (freq_half_life_ <= 0) {`
- LRU → from the tail, never an entry this load staged. A cold batch evicts older entries first.
- Decayed frequency → the lowest scores.

#### `tok.spec.quiesce` — Speculative reads before a load: adopt or cancel
- parent: `tok.load`
- when: each load
- code: `core/src/moe/expert_stream_spec.cpp` · `ExpertStreamSource::quiesce_spec`
- condition: `if (spec_adopt_ && adopt_il >= 0) {`
- Route-ahead → this layer's queued prefetches are finished and adopted at the front. Other
  layers' prefetches keep running.
- Otherwise → the queue is cancelled. Finished reads join at the cold end, and unfinished ones
  release their pages.

#### `tok.prefetch` — Queue a prefetch
- parent: —
- code: `core/src/moe/expert_stream_spec.cpp` · `ExpertStreamSource::prefetch`
- condition: `if (cvalid_[id] || spec_remaining_[id] != 0) continue;`
- Only experts neither resident nor queued. The worker lanes read them after the real batch, and
  stop quietly when a commit fails. With one lane, no worker exists: they wait for the next
  quiesce.

#### `tok.pin` — Lock the cache's pages while the lock fits
- parent: —
- code: `core/src/moe/expert_cache.cpp` · `ExpertStreamSource::pin_pages`
- condition: `if (!pin_ || cache_max_ == 0) return;`
- A lock refused at the first slice, or under the one-cycle floor → locking stops.
- Past the lock's room → locking stops unless `cache_pin_fit`. With it, the cache shrinks to what is
  locked.

#### `tok.budget` — Move the cache budget between tokens
- parent: —
- code: `core/src/moe/expert_cache.cpp` · `ExpertStreamSource::brake_cache_budget`
- condition: `if (!disc_.enabled()) return set_cache_budget(bytes);`
- The brake (`req.brake`) and the prefill device's loan move the budget. A shrink quiesces and
  evicts. With discardable memory, the budget follows what the kernel dropped and grows back when
  quiet.
