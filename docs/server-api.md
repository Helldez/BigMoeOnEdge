# bmoe-server HTTP API

`bmoe-server` is the engine behind a local web UI. It keeps one model loaded in one `Session`,
serves the UI's static files, and exposes a small JSON API plus an OpenAI-compatible chat
endpoint, so any OpenAI client can use it too, the Anthropic Messages and OpenAI Responses
APIs that Claude Code and Codex CLI speak, and the parts of llama.cpp's own server that its clients
read ([llama-server compatibility](#llama-server-compatibility)).

It binds to `127.0.0.1` on port 8765 by default (`--port N` to change it; `--port 0` takes any free
port and prints the one it took) and, unless started with a key (`--api-key-file` or
`--api-key`), has no authentication:
it is a local program, like the CLI. See [Security model](#security-model) for exactly what that
does and does not protect. On a machine that stays on it runs as a service of the person's init
system, started at login and back after a failure: [Running as a service](#running-as-a-service).

**The port, when another program holds it.** Remote-access tools and other servers often sit on
8765 too. `--port-fallback` lets the server take the next free port instead (up to 20 from the one
asked for, the one asked for included), and `--port-file PATH` writes the port it took to `PATH`
(the digits and a newline, through a temporary file and a rename) as soon as the socket is bound,
before the slow start-up. That is how a program that starts the server learns where it listens: the
desktop app, the phone apps and a supervisor of your own pass both, remove the file before a start,
and read the port from it rather than assume one. Without `--port-fallback` a port in use stops the
server at start, as before. The code is `server/listen_port.h`.

It is also the application framework of this project: the same server, reached the same way,
stands behind every UI, on the desktop and on a phone ([application-framework.md](application-framework.md)).

All request and response bodies are JSON (UTF-8). Errors are `{"error": "<message>", "code": "<code>"}`
with a 4xx or 5xx status: `error` is for a person and may change, `code` is what a client decides
on, and is present wherever the failure has one. A chat or decide turn carries the engine's failure
kind (`context_full`, `empty_prompt`, `template_rejected`, `needs_chat_mode`, `invalid_request`,
`invalid_output`, `failed`, as in [telemetry.md](telemetry.md)) or the server's own refusal (`busy`, `no_model`,
`outside_models_dir`, `streams_full`). A body that is not JSON, not a JSON object, or carries a field of the wrong
type (a `role` that is a number, an `id` that is an object) is a `400` with `code:
"invalid_request"`, never a `500`: the server's own faults are the only `500`s.
Inside a stream that had already answered `200`, the same pair arrives as one
`data: {"error": {"message": ..., "code": ...}}` chunk. Every `POST`, `PUT` and `DELETE` must carry `Content-Type: application/json`, body
or no body (`curl -X POST -H 'Content-Type: application/json' .../api/cancel`); one that does not
gets `415`. The agent protocols, `/v1/messages` and `/v1/responses`, answer every error in their
own protocol's shape instead ([Agent protocols](#agent-protocols-what-the-two-below-share)).
A message from the engine (a config `validate()` refuses, a model that will not load, a failed
turn) names a setting by its label in the settings form (`"Batch width"`, `"Context"`), never by a
command-line flag or an internal field: the engine writes `{key}` placeholders from the parameter
table and the server renders them once, where the message leaves it (`bmoe-cli` renders the same
placeholders as flags).

## Security model

The server is a local program for one person, and it is protected as one. What it defends against
is the browser: other web pages open on the same machine. What it does not defend against is
other software, or other people, on that machine or on a network it was told to listen on.

**What is enforced**

- It binds to `127.0.0.1` unless `--host` says otherwise. There is no environment variable that
  widens it. A `--host` beyond loopback is refused at start unless a key is set (`--api-key-file`
  or `--api-key`) or `--no-api-key` says the open server is meant, and the server prints a warning
  in that case.
- The port is the server's alone. Its listening socket is bound exclusively (`SO_EXCLUSIVEADDRUSE`
  where the stack has it, otherwise only `SO_REUSEADDR`, never the `SO_REUSEPORT` the HTTP library
  sets by default), so no program started after it can bind the same port and be handed part of its
  connections, keys and all (up to 0.43.2, one running as the same user could, and on Windows any). Before it binds, the
  server checks that nothing already answers on the port (a stack may let a specific address be
  bound beside a wildcard one), and a port something answers on counts as taken. A front-end talks
  only to the port its own server wrote to `--port-file`, never to one it assumed.
- With a key, every request to `/api/*` or `/v1/*` must carry `Authorization: Bearer KEY` (or
  `X-Api-Key: KEY`, as Anthropic clients send it), whatever its origin, or is refused with `401` and a `WWW-Authenticate: Bearer` header. The key is
  compared in constant time. The UI's own files are served without it: the UI asks for the key
  when it gets a `401`, keeps it in the browser, and sends it on every request, the event stream
  included. `--api-key-file PATH` reads the key from a file (trailing line breaks and blanks
  ignored; an empty file refuses to start), and is the way to pass one: a command line, and so
  `--api-key KEY`, is visible to every local user in the process list. `--api-key` stays for
  compatibility; the two together are refused.
- One exception to the key, as llama-server makes it: `GET` and `HEAD` on `/health` and
  `/v1/health` answer without it, since a supervisor asks before it holds the key and the answer
  reports startup progress or whether a model is ready. The host and origin rules below still apply.
- On loopback it answers only to loopback host names, so a DNS-rebinding page cannot reach it
  through a name of its own.
- A browser request to `/api/*` or `/v1/*` from anywhere but the UI's own page is refused with
  `403`, whatever the method: one that carries an `Origin` other than the server's own (its loopback
  origins, and the address the request was sent to, so the UI opened through the machine's LAN
  address on a server bound beyond loopback is its own page, and through its name too where an API
  key is set: without a key a name could be a DNS-rebinding page's, so it needs `--allow-origin`),
  or, with no
  `Origin`, one the browser marks with any `Sec-Fetch-Site` but `same-origin` or `none` (the person
  typed the URL). `same-site` is refused too: another port on the same host is the same site, and
  that is exactly where a hostile local page is served from. No CORS header is ever sent.
  `--allow-origin URL` admits one more origin, for a UI dev server: an exact origin, `*` is not a
  wildcard.
- A request to `/api/*` or `/v1/*` that is not a `GET` must declare `Content-Type:
  application/json` (any case, a `; charset=` parameter allowed), whether or not it has a body;
  anything else is refused with `415` before it reaches a handler. An HTML form cannot send that
  type, so markup that ends up inside the UI's own page cannot post to the API.
- Model output is rendered as sanitised Markdown with no scripts, no form controls (`form`,
  `input`, `button`, `textarea`, `select`, `option`) and no styles (`style` blocks and
  attributes): an answer cannot carry something to click that submits, or restyle the page. It
  fetches nothing either: an image is kept only when its bytes are inline (`data:image/png`,
  `gif`, `jpeg`, `webp`) and is otherwise shown as its alt text, and media (`video`, `audio`,
  `picture`, `source`), `srcset`, `poster` and `background` are dropped. Text that talks the
  model into writing an image can no longer send what its URL carries anywhere, or have the
  browser GET one of the server's own endpoints.
- Every response carries `Content-Security-Policy: default-src 'self'; script-src 'self';
  style-src 'self'; img-src 'self' data:; font-src 'self'; connect-src 'self'; media-src 'none';
  object-src 'none'; frame-src 'self' blob:; base-uri 'none'; form-action 'none';
  frame-ancestors 'none'`, with `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer`
  and `X-Frame-Options: DENY`. The UI is one script and one stylesheet from its own origin with no
  inline script or style, so nothing needs `'unsafe-inline'`; whatever slips past the sanitiser
  still cannot load from another host, run inline, submit a form or put the page in a frame. The
  page may frame two things only, both for the preview of a workspace file: this server's own
  responses and a `blob:` the page made from bytes it fetched.
- A workspace file served for that preview (`GET /api/conversations/<id>/file`, answered `200`) is
  the agent's work, not the UI, and may be a page with script of its own. It carries a policy of
  its own instead, with `X-Frame-Options: SAMEORIGIN` and the same `nosniff` and referrer rules. The
  `sandbox` directive gives the document an opaque origin however it is opened (framed by the UI
  with `sandbox="allow-scripts"` and no `allow-same-origin`, or opened directly), so its script runs
  but cannot read the UI, its storage or the key, cannot reach this server's API (an `http` origin
  on this machine, which no source in either policy names), cannot submit a form or frame a page,
  and only the UI's own page may frame it. Whether it may also reach the internet is
  `--preview-network`:
  - **off**: `sandbox allow-scripts; default-src 'none'; script-src 'unsafe-inline'; style-src
    'unsafe-inline'; img-src data: blob:; font-src data:; media-src data: blob:; connect-src 'none';
    object-src 'none'; base-uri 'none'; form-action 'none'; frame-ancestors 'self'`. The page loads
    nothing from anywhere: anything it takes from the network (a library, a font, data it fetches)
    is missing. It is not a seal on what leaves: a policy does not govern navigation, so a script
    that sets `location`, or a link a person follows, can still carry what the page holds to another
    site. What a preview holds is the agent's own work, so read a page the agent wrote before you
    preview it when the conversation handled anything private.
  - **on**: the same, with `https:` added to every kind of load (`script-src 'unsafe-inline'
    'unsafe-eval' blob: https:`, `style-src`, `img-src`, `font-src`, `media-src`, `connect-src
    https: wss:`, `worker-src blob: https:`). The page reaches https hosts as any page a person opens
    does, whatever it loads them for; what it can send there is what the page holds, which is the
    agent's own work.
  - **auto** (the default): on when the server listens on loopback only, where the person
    previewing is the one at this machine; off beyond loopback. With a key set, the
  frame's own request could not carry it: the UI then fetches the bytes with the key and frames a
  `blob:` of them, where the UI's own policy holds and the page's inline script does not run.
- `max_tokens` on a chat request is clamped to the `n-predict` parameter's upper bound, and one
  that is not a non-negative integer is refused with `400`.
- Downloads take a catalog id, never a URL or a path. `DELETE` on a download cancels it and
  removes no model. Deleting a partial download (`DELETE /api/models/partial/<id>`) takes a catalog
  id too: the server deletes the `<name>.part` of each file that entry names, in the models
  directory only (never a scan directory), and refuses a file name that is not a plain name, so a
  client can name an entry but never a file. An entry added from a Hugging Face repository (`POST /api/hf/add`) is built by
  the server from a repository id and file names it validated (letters, digits, `.`, `_`, `-`,
  `+`, folders, no `..`), on the one endpoint it was started with (`--hf-endpoint`, the site or a
  mirror); a repository request never makes the server fetch a URL a client wrote. A token sent with those requests goes to
  that endpoint as a bearer token through a file only this process reads, never on a command line
  or in a log, and is kept nowhere. The one URL a client writes is a direct link to a gguf
  (`POST /api/models/url`), and only a local client may send one: it must be `https`, carry no
  user name or password, and end in a file name of letters, digits, `.`, `_`, `-`, `+`; curl is
  held to https on every redirect, and the link becomes a catalog entry downloaded like the others.
- Deleting a model (`DELETE /api/models/local/<name>`) is for a local client only, and takes the
  name the listing gives (`<folder>/<file>` or `<file>`), never a path: the server deletes the files
  its own scan of the models directory groups under that name, a split set whole. A folder the
  person added on Models (`?dir=`, one of `chosen_scan_dirs`) is theirs to delete from too; never a
  file in a folder the server was launched with (`--scan-dir`), never the model loaded or loading (`409`), never a file a running download is
  writing (`409`); a link is removed as the link, its target kept.
- Some routes answer only a client whose connection comes from this machine, whatever `--host`
  and the key say: they install software, read the network on the person's behalf, or change
  files. They are one list, `local_only_routes()` in `server/access.h`, enforced before routing
  (`403`, `code: "local_only"`): deleting a model, adding one from a link, choosing the folders
  models are kept in, and the backend-pack and update routes ([Backend packs and updates](#backend-packs-and-updates)).
- A server started by an app with `--parent-pid PID` stops when that process ends, so an app that
  crashes leaves no server holding the port and a model's memory.
- A server whose compute backend lost its device (a GPU reset by its driver, for one) answers the request
  that lost it with its error, then ends with exit code 3: the device and the memory held on it come back
  only with a new process. The desktop and Android apps and `bmoe-server service` start it again. A
  server inside an app's own process (iOS) stays up, with no model loaded.
- Over the API a client may name the files an engine opens, the model and those made for it (its projector, a
  LoRA adapter, a draft model, a head file), and they are only read (what it may delete is a model as the listing names it, above). Parameters that make
  the engine write a file are set at launch and are refused over `PUT /api/config`.
- A client on the network (a connection whose peer address is not loopback) may name a model, or a file
  made for one, only in a folder the server lists models from: the models directory and each `--scan-dir`. The path is
  made canonical first, with every `..` and symbolic link resolved, a relative one taken inside the
  models directory, and anything that resolves elsewhere, but for a Hugging Face cache's link from a
  listed snapshot to that cache's own blobs,
  is refused: `403` with `code: "outside_models_dir"` on `POST /api/session/load`, a `rejected`
  entry on `PUT /api/config`. A local client is the person at the machine and may still open a
  model anywhere (the Android app reads models from shared storage), unless `--models-only`
  confines every client. Behind a reverse proxy on the same machine every request arrives from
  loopback, so start such a server with `--models-only`. The `-m` given at launch is the
  operator's and is not confined.
- Request bodies are capped at 8 MiB. Loads, unloads and plan measurements are serialised; a
  second measurement while one runs gets `409`.
- No one client can take every worker. The server answers with 32 workers, and each request holds
  one for its whole life, so what holds one for long is bounded: at most 8 event streams
  (`GET /api/events`; the next gets `503` with `code: "streams_full"`), one running chat or decide
  turn and 16 waiting behind it (the next gets `503` with `code: "busy"`). That leaves 7 workers for
  everything else, the UI's own requests included. Connections that arrive while every worker is
  busy wait in a queue of 64; past that the server closes the next one at once.
- The agent's routes that reach this computer's files, processes or secrets answer only to a
  connection from loopback, whatever `--host` and whatever key: listing, adding or removing a
  workspace, listing the skills, the tasks or the providers, a
  message or an edit in a conversation that has a workspace or a provider route, a workspace
  file's preview, an approval, writing or switching a skill, creating, changing or running a task,
  saving a provider, connecting or disconnecting a coding agent (`GET /api/connect` answers anywhere,
  with settings to type by hand on the client's own device). A conversation with a workspace or a provider
  route is not listed, read, changed, deleted or stopped from the network, and its events (and
  every `task` event) reach loopback streams only; nor may the network give a conversation a
  workspace, a provider route or `full` access. From the network they get `403` with
  `code: "local_only"`. A message from the network to a conversation without a workspace runs, with
  no file, command or MCP tools, and `GET /api/agent` lists the MCP servers to loopback only. The
  agent's file tools resolve every path inside the workspace (`..` and links resolved, dangling
  links refused); its commands run in the workspace through the platform's shell, as one process
  group killed at the time limit or a stop; provider keys never appear in a listing, a log or a
  command line ([agent.md](agent.md#who-may-use-it)).
- `--open` starts the system's opener (`open` on macOS, `xdg-open` elsewhere; the shell's own call
  on Windows) directly, with the URL as one argument: no shell is involved.

**What is not**

- **Without a key, any local process, and any local user, can drive it.** A request without an
  `Origin` is a local program and is accepted; loopback is not per-user. On a phone every installed
  app is such a process, so the Android app never starts the server without one: a random key per
  launch, which only the app holds, or the shown key when it serves the network. On a shared machine another
  account can chat, read `/api/config` (which contains paths), and have the server open any file its
  user can read as a model (`--models-only` limits that to the folders models are listed from). With a key, a
  local program needs the key too, and whoever can read where a client keeps it (the browser's
  storage, a shell history, the key file if its permissions allow) has it.
- **`--host` with a non-loopback address removes the host-name check; the key is what stands in
  its place.** No TLS: prompts, answers and the key cross the network in clear, and anyone who can
  reach the port and has the key has everything in the previous point. Use it on a network you
  trust, or put a reverse proxy that terminates TLS in front.
- **Model output can still offer a link.** A link goes where it says, in a new tab with no
  referrer, once the person clicks it: text that talks the model into writing one can leak what its
  URL carries to whoever follows it.
- **Downloads run the system's `curl`**, found on `PATH`, against the URLs in the catalog file
  beside the executable. Both are trusted as installed.

## Running as a service

A home server is a process that starts with the machine, comes back with its model, and serves
whoever reaches it on a box nobody looks at. `bmoe-server service` registers the server as a
service of the person's own init system, and two flags give it what a service needs of the server.

```bash
bmoe-server service install --host 0.0.0.0 -m /models/Qwen3.8-Flash-Next-Q2_K.gguf -c 65536
bmoe-server service status
bmoe-server service stop      # and start, without changing the registration
bmoe-server service uninstall # settings, models and the key file stay in the data folder
```

**What `install` registers.** A per-user service, started at the person's login and started again
after a failure (not after a stop asked for): a systemd user unit (`~/.config/systemd/user/`), a
launchd agent (`~/Library/LaunchAgents/`) or a Windows scheduled task (registered from an XML kept in
the data folder), whichever of the three tools answers on the machine (`systemctl`, `launchctl`,
`schtasks`); the init system's name is `io.bigmoeonedge.server` on all three. No administrator
rights. On Linux the install also asks `loginctl` to let the user linger, so the service survives
the last session ending; where that needs an administrator, the install says what to run. On
Windows the task runs as the person with no password stored (S4U), so it starts whether or not they
sign in at the desktop. The server runs from the executable's own folder, where its backends, the
UI and the catalog sit, so an archive extracted anywhere is a service from there; an installed
desktop app's server is the same.

**The arguments.** Everything after `install` is the server's own command line, options and
engine parameters alike, parsed exactly as a start would parse them: a mistake is refused at
install with its reason, not at the next login with nobody reading. A path typed relative to the
shell (`-m model.gguf`, a models folder) is made absolute, since the service starts from the
executable's folder, not from that shell. To them the install adds what a service needs and the
person did not say: `--data-dir`, made explicit so the service and the person's shell agree on it;
`--log-file`; `--autoload`; and, when `--host` reaches beyond loopback
with no key given and no `--no-api-key`, a key of the install's own making, written to `api-key`
in the data folder (readable by its owner only), named with `--api-key-file` and printed once. A
key file an earlier install wrote is kept, so the clients that hold its key keep working. `--open`
is dropped: a service has no browser to open. The launch rules in [Security model](#security-model)
hold unchanged: an install that would be refused at start is refused at install.

**`--autoload`.** Loads the model the settings name at start, and again whenever a request finds
none loaded: the request waits for the load instead of being refused, as a request that arrives
during a load already does. With auto-plan on, that load measures the machine first, as a load
from the Models page does, so the first answer after a start or an unload is some seconds away. With
no model selected yet, a start says so in the log and a request gets `503` with
`code: "no_model"` and a message that says to choose one. Without the flag the server behaves as
before: nothing is loaded at start unless `-m` says so, and a request with nothing loaded is a
`503 no_model`. The desktop app does not set it.

**`--log-file PATH`.** Everything the console would have shown, the server's lines and the
engine's, appended to `PATH` in the order written, line by line. At start the file is moved to
`PATH.1` once it is 16 MiB or more, replacing an earlier `.1`, so a service's log never grows past
two of those. The init system keeps the rest: systemd's journal has what a crash leaves
(`journalctl --user -u io.bigmoeonedge.server`), and the launchd agent sends the server's own
output to the same file.

Every answer leaves one line there, whichever client asked for it, with the figures the UI's
metrics show for that answer: tokens generated and the decode speed, prompt tokens prefilled and
in how long, the context length after the turn, the expert bytes read and the cache hit rate.
A server that served an agent for a day answers "how much did it read" from its log.

**With the desktop app.** The app starts its server with `--port-fallback`, so a service on 8765 and
the app's own server live side by side, the app's on the next free port; the app's conversations and tasks are the app's. A service
listening beyond loopback is what the phone and the apps connect to over the network, with the
key, under the same security statement.

## Concepts

- **Parameters** come from the engine's parameter table (`bmoe/params.h`). `GET /api/params`
  returns the schema; values travel as `{key: value}` objects, where a value has the JSON type the
  schema's `type` says (`bool`, `int`, `float`) or is a string (`path`, `text`, `choice`, and the literal
  `"auto"` for a parameter with `accepts_auto`).
- **Scope.** A `request`-scoped parameter (`n-predict`, `think`, `reasoning-effort`,
  `reasoning-budget`) applies to the next message. A `session`-scoped one is fixed while a model
  is loaded: changing it marks the config
  `reload_required` and takes effect on the next `POST /api/session/load`.
- **User-set keys.** The server remembers which keys the user set explicitly (`user_keys`).
  Everything else follows the server's defaults, so improving a default reaches existing users.
  The same set is what the planner treats as pinned: a value a person chose is never overruled.
- **One generation at a time.** A chat request that arrives while one runs waits its turn.
- **A request needs a model.** With nothing loaded it is refused (`503`, `code: "no_model"`), unless
  the server runs with `--autoload`, which loads the model the settings name and lets the request
  wait for it ([Running as a service](#running-as-a-service)).

## Server and session state

### `GET /api/info`

```json
{
  "version": "0.24.0",
  "overlap_available": true,
  "planner_available": false,
  "host": {"name": "studio", "ram_total_mib": 15820, "ram_available_mib": 9120, "cpu_threads": 16},
  "state": "ready",
  "error": "",
  "model": {"path": "C:/models/Qwen3-30B-A3B-Q4_K_M.gguf", "name": "Qwen3-30B-A3B-Q4_K_M.gguf",
            "arch": "qwen3moe", "n_ctx": 16384, "n_expert_used": 8, "think_ctl": "template",
            "load_s": 12.4, "streaming": true, "vision": true, "projector": "mmproj-Qwen3-30B-A3B-Q8_0.gguf",
            "lora": "",
            "compute_threads": 8, "busy_threads": 12,
            "ctx_advice": {"recommended": 16384, "short": true, "param": "ctx-size", "refused": false,
                           "warn": false}},
  "generating": false,
  "load_elapsed_s": 12.4,
  "load_model": "C:/models/Qwen3-30B-A3B-Q4_K_M.gguf",
  "last_load": null
}
```

`host.name` is the name the computer's owner gave it, where the system keeps one (macOS's computer name,
`PRETTY_HOSTNAME` in Linux's `/etc/machine-info`), else its network name up to the first dot. It is `""` where
neither tells it from another. The web UI shows it under the app's name and in the tab's title,
with a `●` before it while `generating` is true.

`host.backend_warnings`, when present, lists the backend modules skipped at startup, with the
reason and how to try each again. The same messages go to the log.

`load_model` is the model a load would open now: the configured `model` setting, `""` when none is
set.

`last_load` is what came of the last load that did not open the model, `null` for none:
`{"model", "outcome", "message", "at"}`, `model` the file's name, `at` a Unix time. `outcome` is
`failed` (the load ended with an error, `message` says why, naming the file but not its path) or `ended_engine` (the engine itself stopped
while the model loaded: a crash in a driver, the system ending the process for memory, or the process
killed outright. The server keeps a small record in its data folder (`last-load.json`) while a load runs
and takes it away when the load ends in any way it sees, so the next start finds one that ended the
process. A stop the process is asked for, `SIGTERM` or `SIGINT` (an app ending its engine, a service
manager, Ctrl-C), takes it away too: that is a load stopped, not one that ended the engine).
`last_load` is set before the `state` it goes with, so a client never reads the new state beside the
notice of the load before. It stays across restarts until the next load begins or a person dismisses it
(`POST /api/last-load/dismiss`), so a UI says it wherever the person is, even after the engine was
started again. A measurement alone (`GET /api/plan?measure=1`) is no load and leaves no record.

`load_elapsed_s` is present while `state` is `planning` or `loading`: the seconds since that load
began, planning included. A UI that shows them counts on from the value and the moment it received
it, so the count is the server's, the same on every screen and after a screen change.

`state` is one of `empty` (no model), `planning` (a load in auto mode is measuring the machine
before it loads: tens of seconds on a phone, nothing loaded meanwhile; also a `GET /api/plan`
measurement while no model is loaded), `loading`, `ready`, `error`
(the last load failed; `error` says why). A request that needs the model while one is loading or a
load in auto mode is measuring first, whoever started it, waits for it rather than being refused,
and is answered with the loaded model's name.
`model` is `null` unless `state` is `ready`. `streaming` is whether expert streaming is
on for the loaded session: with it off the engine is plain llama.cpp on mmap, and the UI must say so.
Whether a model will stream is only known once it has loaded (a dense model, a plan that declines),
so a UI says nothing about it before. `compute_threads` and `busy_threads` are what a CPU figure is
read against: the session's compute threads, and every thread busy in a decode (the compute threads
plus the read lanes when they run beside compute, under overlap). A UI that divides `cpu_ms` by
threads reads these, never the parameters.

`ctx_advice` compares the session's context with what a client of the server sends: `recommended`
is the engine's `RunConfig::ctx_for_clients` (16384 tokens: a coding agent's first request, its
system prompt and tool schemas alone, measured at 9911 tokens for opencode, plus room for the
answer), `short` is whether `n_ctx` is below it, `param` is the parameter that raises it, `refused`
is whether a request has been refused with `context_full` since the load, and `warn` is `short`
on a server bound beyond loopback (`--host`, whose clients are other devices) or after a refusal:
a UI shows the warning only when `warn` is true, links the setting from these, and names neither
the number nor the key. A refusal publishes a `state` event, so an open UI learns of it at once. When
the context is short, the server also logs a `warn` line at load (on stderr and as a `log` event)
naming the flag that raises it, and a `warn` line every time a request is refused with
`context_full`, so the person at the server learns why even when the client hides the error.
See [Sizing the context for a client](#sizing-the-context-for-a-client).

### `POST /api/session/load`

Opens a session with the current config (unloading any loaded one first). Body: optional
`{"model": "<path>"}`, which sets the `model` parameter first; it is saved, and stays the model a
load opens (and the Plan page plans for while nothing is loaded) until its file is gone: the server
forgets a saved model whose file no longer exists, at start and after a delete, while one given
with `-m` at launch stays. Returns `202` once the load is under
way; progress arrives as `state` events. `400` if the config does not validate (body carries the
error). With `auto_plan` on, the previous session is unloaded, the machine is measured and the plan
applied before the load starts, which adds the planner's probes (about 15 s) to the request. When
streaming ends up off (a dense model, or a plan that declines), every setting that only means
something on a stream (overlap, prefetchers, row streaming) is turned off with it.

### `POST /api/session/unload`

Cancels any generation, signals the admitted measurement/load, and closes the session. `state`
becomes `empty`. An in-flight loader is joined after it sees the stop at a cooperative boundary;
even a session that finishes opening after the signal is discarded. A measurement may still be
finishing its current stage when unload returns, but its result cannot apply settings, update the
cached plan, or start a delayed load.

### `POST /api/last-load/dismiss`

The person read `last_load` (`GET /api/info`): it is dropped, here and from the data folder, and the
next `state` event says so. A host left in `error` by that load goes back to `empty`, so no client says the
same failure again. A load under way is not dismissed. Returns `/api/info`.

### `POST /api/cancel`

Stops the running generation at the next decode boundary, or where an image's encoder is when one
is being encoded. Always `200`.

Since 0.54.0 it also signals the currently admitted model load or measurement (#746). Model weight
loading reads the flag through llama.cpp's public `progress_callback`; native placement fallbacks
and a separate MTP head borrow that same flag. Opening checks between its other stages. A stopped
load ends with `state: empty`, no model and no sticky model error. Planning checks before stages
and after the rules: cancelling an auto-plan makes the pending `POST /api/session/load` return
`400` with `{"error": "the load was stopped", "code": "stopped"}`, without applying that result or
starting its loader: a UI reads the code and says the load was stopped, not that it failed. A standalone
`GET /api/plan` measurement returns `200` with `available`, `cancelled` and `declined` true and
`decline_reason: "the measurement was stopped"`; it does not replace the cached plan.

Cancellation is cooperative, not a forced interruption: an in-flight probe (including an isolated
device probe), metadata read, driver call, context creation, warm-up or dense-weight copy can finish
before the next check. `cancel` signals without joining that work. Cancellation and result
acceptance are ordered, so settings/records already accepted before the signal are not rolled back.
Each admitted job keeps its stop state through the plan-to-load handoff; the next job starts with
a fresh flag. Requests still queued before admission are not the active job that `cancel` targets.

Every UI offers this as Stop while `state` is `planning` or `loading`, or while a measurement it
asked for runs (docs/screens.md, "The status line"); the engine is back where it was once the state
leaves `planning`/`loading` (`empty` after a load it stopped), and a load can be asked for again at once.

## Parameters and config

### `GET /api/params`

The parameter table as a JSON array, exactly `bmoe-cli --describe-params`, except that `default`
is the server's default (the server turns on streaming, the auto-sized cache and the chat
template) and that the rows of the machine's devices list them (below). Each element:

```json
{"key": "cache-mb", "label": "Expert cache", "type": "int", "group": "cache",
 "group_label": "Expert cache", "group_help": "RAM that keeps experts once read, ...",
 "group_order": 6, "group_place": "machine", "level": "basic", "form": true, "scope": "session", "help": "...",
 "flag": "--cache-mb", "min": 0, "unit": "MiB", "typical": {"min": 1500, "max": 8192},
 "special": [{"value": 0, "label": "off"}], "accepts_auto": true,
 "choices": [{"value": "auto", "label": "Sized at load"}, {"value": "0", "label": "off"}, {"value": "2048", "label": "2 GiB"}],
 "custom": true, "automatic_label": "Automatic",
 "effects": [{"label": "Higher", "text": "Faster answers, less memory for other apps."},
             {"label": "Lower", "text": "More memory for other apps, more reads from storage."}],
 "default": "auto"}
```

Optional fields: `details`, `short`, `switches` (`[{flag, value, deprecated?}]`), `choices`
(`[{value, label, card?, verdict?}]`), `custom`, `file`, `multiple`, `empty_value`,
`empty_label`, `effects`, `automatic_label`, `min` and `max`, `unit`, `typical`, `special`, `lossy`,
`accepts_auto`.
`choices` is what a form's menu offers, on numbers too: the values that fit this machine (its bounds,
its threads, its memory), each `value` as the text a person would type. `custom: true` says another
value may be typed. `file: true` says the row names a file made for the model in use (a draft model, an
MTP head): its `choices` are the ones found in the model's folder and the folders models are listed
from, as paths with the file's name for a label, absent with none found; a form offers to pick another
with the system's file dialog. They are the model's own, so read the table again when the `model` value
or the files change. `automatic_label` ("Automatic" on the machine's rows, "Default" on the
answer's) is the menu's first entry and no value: it is selected while the key is not in `user_keys`,
and choosing it sends `{"reset": [key]}`. `effects` says what raising the value does and what lowering
it does (On and Off for a switch), a short sentence each.
`details` is what a form folds under `help`: a sentence or two of plain words on when to change the
setting and what it costs. Every row with `form: true` has one, and so do the rows the plan decides.
`min` and `max` are limits: `max` is absent where the only upper limit is the type's, which is no
range to show a person. `typical` is guidance, not a limit: what a person usually sets, which a form
shows as the range. `special` names the values that mean something other than their number (`0` is
`off`, `4294967295` is `random per run`), with `value` in the row's own JSON type; a form shows the
label in place of the number.
`level` is `basic | advanced | experimental | debug`. `form: true` marks a row a settings form
offers: every basic row and the few deeper ones a person picks rather than the plan; the others are
folded. A plan decision's `value_text` names a special value the same way ("as wide as the context", not "0
tokens"). A form shows the groups in `group_order` (a
row's place in the array is not its group's: a group's rows need not be contiguous), each under its
short `group_label` and its one-line `group_help`. `group_read_only: true` marks a group a client
sets with a control of its own (the model file, from the model list), which a settings form shows
without editing; the field is absent otherwise. `group_place` says where a front-end shows the
group: `answer` (what the reply is: the files used beside the model, its length, thinking, sampling, quality trades) in Settings,
`machine` (how this machine runs it: devices and threads, streaming, cache, memory, speculation,
diagnostics) on the Wizard beside the plan. `group_part` (`compute`, `memory` or `storage`;
absent otherwise) names the part of the machine a `machine` group is about, whose picture a front-end
shows beside it. The prompt's reads are their own group, `prefill`;
the devices the prompt and the answer run on are `devices` ("Where it runs").

A row whose choices are the machine's own devices (`devices`, "Writing the answer"; `prefill-device`,
"Reading your message"; `device-list`, `draft-device` and `trial-device-answer`) is sent as
`"type": "choice"` with `choices` built from the devices this server's backends registered (what each
declares; none is opened to list it):

```json
{"key": "prefill-device", "label": "Reading your message", "type": "choice", "group": "devices",
 "choices": [{"value": "cpu", "label": "Same as writing the answer"},
             {"value": "CUDA0", "label": "NVIDIA GeForce RTX 3060 (1), CUDA"},
             {"value": "Vulkan0", "label": "NVIDIA GeForce RTX 3060 (1), Vulkan"},
             {"value": "CUDA1", "label": "NVIDIA GeForce RTX 3060 (2), CUDA"}],
 "automatic_label": "Automatic", "default": "cpu", "...": "..."}
```

The labels are the words the devices declare (no table of names: a device's description from its
backend, the backend's own registry name, the processor's brand string as ggml reads it). A card two
backends drive is one choice per backend, and cards a person would read alike are numbered in
registration order ("(1)", "(2)"). Where the plan in force found a device `refused` or `unusable`
(`/api/plan` `devices`), its choice carries `"verdict": {"badge", "why"}`, the plan's own words, for a
form to show beside it. With one card, `devices` offers `cpu` ("Processor only") and the card
beside the processor; with two or more it is `"multiple": true`, with `"empty_value": "cpu"` and
`"empty_label": "Processor only"`: its choices are the cards, a form ticks them, and the value is
their names joined by `,`, or `empty_value` with none. Entries that are one card on two backends carry
the same `card`, and ticking one clears the other. `device-list` is `multiple` over every device a
backend registered, from two up, with `empty_value` `""` ("Every device it finds"). `prefill-device` offers `cpu`, "Same as writing the answer" (no prompt
device: where cards hold layers they read the prompt, otherwise the processor does), and each card.
`draft-device` and `trial-device-answer` start with a choice `""` that says what none means ("Spread
over the model's devices", "No check"). A form adds to Automatic what it comes to now: the decision's
`now_text` where the plan gives one (below), else the words of the value in force.

The plan's decisions on these two rows (in `/api/plan` and `/api/config`'s `plan`) carry `now_text`:
who computes that phase in this plan, the prompt's lane for `prefill-device` and the tokens' lane for
`devices` (`summary.lanes`), named as the rows name the devices. With no prompt device on a machine
whose cards hold layers, that is the cards, not the processor.
`bmoe-cli --describe-params` lists the same rows as the table has them (`devices` with its
`auto|all|cpu` choices, `prefill-device`, `device-list`, `draft-device` and `trial-device-answer` as
text), without the machine's devices.

### `GET /api/config`

```json
{
  "values": {"model": "...", "cache-mb": "auto", "threads": 8, "moe-stream": true},
  "user_keys": ["threads"],
  "launch_keys": [],
  "args": ["--model", "...", "--threads", "8", "--moe-stream", "--cache-mb", "auto"],
  "valid": true,
  "error": "",
  "reload_required": false,
  "reload_keys": [],
  "flags": {"cache-mb": "--cache-mb auto", "threads": "--threads 8"},
  "unmet": {},
  "plan": null
}
```

`agent_think` is the default Thinking switch for the built-in agent after applying the configured
effort. Its presence tells the composers, web and phone, that the server supports the thinking-off budget fallback.

`values` holds every parameter. `user_keys` are the operator's keys (the launch flags and the
values a client set); `launch_keys` are the ones of them the server was launched with, which a
client's "reset all my values" leaves alone. A launch flag outranks the value an earlier run saved
for its key, so `-m` and `-c` given at start are what loads; a value a client sets while the server
runs replaces the flag's. `args` is the equivalent `bmoe-cli` command line (for "copy as
command"). `reload_required` is true when a session-scoped value differs from the loaded
session's, and `reload_keys` names those parameters in table order (empty with no session). `flags` is each parameter at its value
as a person types it for `bmoe-cli`, for the ones that have a flag. `unmet` names the operator's settings
the last plan could not follow, each with one sentence on why and on what runs instead (a device named
to write the answer that cannot hold the layers); an entry goes once the value changes. `plan` is the last applied plan's decisions (see below), or `null`. `auto_plan` is
whether every load plans first: on by default in a build with the planner, always false without
one; `PUT /api/config` with `{"auto_plan": false}` turns it off, and the choice is saved. The
server's `--auto` and `--no-auto` set it for one run, over the saved choice and without saving it,
as engine parameters given at launch do; a choice made through `PUT /api/config` replaces theirs.

### `PUT /api/config`

Body: `{"values": {key: value, ...}, "reset": [key, ...]}`. Sets the given keys (they join
`user_keys`) and resets the listed keys to the server default (they leave `user_keys`), then
validates. Returns the same object as `GET /api/config`, plus `"rejected": {key: reason}` for
values that did not parse. A config that fails `validate()` is still stored (a form mid-edit is
often briefly invalid); `valid`/`error` say so, and `load` refuses it. The config is judged, and
`args` written, as a load opens it: with streaming off, the knobs that only act on a stream (overlap,
which the server turns on by default, among them) are dropped first, as the load drops them.

Persisted to `settings.json` in the data directory, so it survives a restart.

## Chat

### `POST /v1/chat/completions`

OpenAI-compatible, and tested against a coding agent (opencode) that drives it with tools.

Request fields that are read:

| field | meaning |
|---|---|
| `messages` | the whole conversation. `role` is `system` (or `developer`), `user`, `assistant` or `tool`; `content` is a string, an array of `{type: "text", text}` and `{type: "image_url", image_url: {url}}` parts (the URL a `data:<type>;base64,...` one; see Images below), or `null` on an assistant turn that only calls tools. An assistant message may carry `tool_calls` and `reasoning_content`; a tool message carries `tool_call_id`. The last message must be from the user or a tool. |
| `tools` | functions the model may call: `{type: "function", function: {name, description, parameters}}`. Any other tool type is refused with `400`. |
| `tool_choice` | `"auto"` (default), `"none"`, `"required"`. A named function is honoured as `"required"`: the engine can require a call, not choose which. |
| `parallel_tool_calls` | `false` holds a template such as Qwen3.5's to one call per turn (its tool grammar refuses a second, and the parser keeps the first); `true` allows several. Absent (as agent clients send it), what the model's chat template supports (`supports_parallel_tool_calls`), as llama-server decides it. The prompt is the same either way, so the KV is reused across a switch. |
| `stream`, `stream_options.include_usage` | streaming, and a last chunk with the token counts. |
| `return_progress` | llama-server's field: while the prompt is prefilled, streamed chunks with an empty assistant delta and `prompt_progress: {total, cache, processed, time_ms}`, one before the first piece and one after each. `cache` is the part the context already held; `processed` reaches `total - cache`. |
| `max_tokens` / `max_completion_tokens` | default: the `n-predict` parameter (also for `null` and `0`), whose server default `0` means no ceiling but the context. Clamped to that parameter's upper bound; a negative or non-integer value is refused with `400`. It is a ceiling, not a reservation: the answer gets at most what the context has left after the prompt and then stops with `finish_reason: "length"`. Only a conversation that leaves no room at all is refused, with `400`. |
| `think`, `chat_template_kwargs.enable_thinking`, `reasoning_effort` | thinking on or off, most specific first: this server's own `think` (bool), the template argument llama.cpp clients send, then `reasoning_effort` (or `chat_template_kwargs.reasoning_effort`), where `"none"` or `"off"` turns it off and any other level turns it on. Default: on, unless the person set the `think` parameter (a launch flag or a saved setting), which then holds; a `reasoning-effort` parameter the person set decides it the same way. A client that never asks gets the model's own reasoning, as from a llama.cpp server. |
| `reasoning_effort` (the level) | passed to the chat template as `reasoning_effort`, as typed: templates that read it use it, others ignore it. Absent, the `reasoning-effort` parameter; outside the fallback below, empty leaves the template default. Normally a level goes only to a turn that thinks; `"none"` and `"off"` go only to one that does not, and only where the template lists them among its own levels, as llama-server does. A level the request sends and the template is known to raise on is a `400` naming the levels it takes (the `reasoning-effort` parameter's level is left out of the turn instead, with a line in the log: it was saved for every model), and so is a level the request sends that the template's analyzer never tried and the template then raises on (in a stream, the same words as its `error` event). |
| `reasoning_budget_tokens` (or `thinking_budget_tokens`) | llama-server's field: the most tokens the reasoning span may take before the server closes it with the template's own close and the model answers. `0`: no reasoning tokens; `-1` or absent: the `reasoning-budget` parameter (no limit by default). Below `-1` or not an integer is a `400`. A model whose template declares no reasoning span is unaffected. |
| `response_format` | `{"type":"json_object"}` requests JSON object output; `{"type":"json_schema","json_schema":{"schema":{...}}}` supplies a schema. Omitted, `null` or `{"type":"text"}` leaves the top-level `json_schema` unchanged; without one, output is ordinary text. See the support boundary below. |
| `json_schema` | llama.cpp-compatible top-level schema for this request. A JSON object supplies schema keywords; `null` or omission adds no constraint. An empty object defaults to `{"type":"object"}`. |
| `temperature`, `top_p`, `top_k`, `min_p`, `seed` | this request's sampling. A field left out keeps the session's (the `temp`, `top-k`, `top-p` and `seed` parameters); `temperature: 0` is greedy, `seed: -1` a fresh seed. A request that sets none samples exactly as the session does. Bounds: `temperature` 0 to 100, `top_p` and `min_p` 0 to 1, `top_k` a non-negative integer. |
| `presence_penalty`, `frequency_penalty`, `repeat_penalty`, `repeat_last_n` | the penalties of llama.cpp's sampler (-2 to 2, -2 to 2, 0.001 to 100, and the tokens looked back over, `-1` the whole context), counted over the prompt too, at any temperature. A field left out keeps the session's: the `presence-penalty`, `frequency-penalty`, `repeat-penalty` and `repeat-last-n` parameters, which are off with a window of 64 unless the person sets them, so a client that sends no penalty still gets the one a model card recommends. |
| `logit_bias` | `{"<token id>": bias}` (OpenAI's) or `[[id, bias], ...]` (llama-server's); a bias of `false` forbids the token. Ids only: a token named by its text is refused. An id outside the vocabulary is a `400`. |
| `stop` | a string or a list of them: the answer stops before the first that appears (`finish_reason: "stop"`). While the text ends partway into one, that part is held back from the stream, so a client never sees a stop the server then takes back. Matched in the answer only, as the model wrote it (a tool call's syntax included): the reasoning before the answer is not searched, so a stop that appears there does not end the turn with an empty answer. |
| `grammar` | a GBNF grammar (llama.cpp's grammar language, rule `root`) the whole answer must follow. Not with `tools` or `response_format`, which build their own (`400`). The model is asked not to reason first; a grammar that does not parse is a `400`. |
| `logprobs`, `top_logprobs` (or llama-server's `n_probs`) | each token's log-probability and up to 20 candidates at its position, from the model's own distribution before sampling, in `choices[0].logprobs.content` (`token`, `logprob`, `bytes`, `top_logprobs` with `id`, `token`, `logprob`, `bytes`). Streamed, each token's chunk carries its own. |
| `n` | must be 1 (or absent): one choice per request. |

`model` is not read: the loaded model answers. With speculation armed (`mtp`, `ngram` or `drafter`)
a request's sampling applies as without it: a draft is checked against a draw from the request's
chain, one draw per emitted token ([mtp.md](mtp.md#under-a-sampling-chain)). An audio or file content
part is refused with `400` rather than dropped.

**Thinking off with `think_ctl: "none"`.** If the template cannot disable reasoning, the engine
defaults to a zero-token reasoning budget. It keeps an explicit budget and effort level. Otherwise
it passes a supported off value or the lowest listed effort, omitting the keyword if there are no levels.
Chat Completions, Responses and Messages report this in the regular response or final stream summary,
for example `bmoe.summary.thinking_fallback` is
`{"budget_tokens":0,"effort":"low","budget_applied":true}`. An empty effort means no keyword was
sent. A false `budget_applied` means the sampler could not enforce the limit because the turn lacked
usable reasoning tags. Other turns omit this field.

**Images.** A model loaded with its projector reads them (`GET /api/info` says so: `model.vision`,
and `model.projector` names the file). The projector is the `mmproj` GGUF the model's own conversion
writes. A model added from a Hugging Face repository downloads its own ([below](#post-apihfmodels)); one
put in the model's folder by hand is paired by its headers and its folder, both at once. It fits: its
output (`clip.vision.projection_dim`) is as wide as the model's hidden state (`<arch>.embedding_length`),
the check llama.cpp makes when it opens the pair, and it has an encoder for images, the input the engine
reads (an audio-only projector is never paired: it would only cost its memory). And it belongs, since
many models share one width: its `general.name` names the model (the same letters and digits, or the
words of one starting the other, where what the longer adds is not a number carrying the version on:
`gemma-4-26B-A4B-it` belongs to `gemma-4-26B-A4B-it-qat`, `Qwen3` not to `Qwen3.6`), or the model is
alone in its folder (other quantizations of it aside), where whatever sits beside it was put there for
it. Those naming the model come first; among them the smallest where they are one projector's
precisions, and none where they are different projectors, which is the person's choice. One that only
fits is never paired by itself: name it with the `mmproj` parameter (Settings lists every one that fits
the model), or keep the one downloaded with the model.

**LoRA adapters.** The `lora` parameter names one adapter (a gguf whose `general.type` is `adapter`) and
`lora-scale` how strongly it is applied, `1` as it was trained. It is made for one model: the same
`general.architecture`, and every weight it changes is one the model has, at its size. It changes the
answers, so none is ever applied unasked, however alone it is in the folder. Its weights stay in memory
beside the model and a streamed expert's delta is added after the expert is read, so the model still
streams. An adapter that switches on at a phrase in the prompt (an activated LoRA) is refused at load.

**A file named for another model** does not stop a load. The settings are shared by every model, so a
projector, an adapter or a draft file that does not fit the model being loaded is left out, and
`GET /api/config` says so in `unmet`; it is used again with the model it fits.

**Draft models and head files.** A file drafts for a model by the facts llama.cpp's speculative driver
checks the pair by, read from both headers: the model's vocabulary (the same token count and the same
hash of every token's text) and its hidden width, and then, for a draft model, layers of another model it
reads (`<arch>.target_layers`), all of them layers this model has; for an MTP head in a file of its own,
the model's architecture and nothing but prediction blocks (its tensors start at the first one, whatever
block count it kept from its model). No name decides: a drafter's `general.name` is
whatever its conversion wrote. A run that drafts with one, and a plan being made with no source of
drafts named, uses the file the person named where it fits the model, else the one such file in the
model's folder; none or several is no choice, and a model that carries its head gets no head file. A
file named for a source the run does not draft with is kept in the settings and not used. The plan times
what it was given against no draft, and arms it only where it decodes faster
([hardware-planning.md](hardware-planning.md#a-model-held-in-memory-drafting-with-its-own-head)).

**Image limits.** Any model llama.cpp's projector library knows, in any quantization of either
file: nothing here names a family. An image travels inline, as a data URL on every protocol; a URL
to fetch is refused with `400`, since a server on a network must not be made to fetch what a client
names. Only a user message carries images, at most 8 of them and each at most 16 MiB decoded
(`GET /api/agent` says so: `image_limits`), and one declaring more than 64 megapixels is refused with the reason before it is decoded; each is `400`. What an image costs is
its tokens, each prefilled like a prompt token: a fixed-size projector takes the same few hundred
from any image, one whose count follows the image's size takes thousands from a photo at its own
cap, and the `image-max-tokens` parameter lowers that cap (the projector sizes the image down to
fit), which a host that prefills image tokens slowly wants. An image part placed between text parts
keeps its place in the prompt. The same image sent
again in the same conversation is not encoded or prefilled again: the KV prefix is reused through
it, and a different image at the same place is where the reuse ends. A request with images to a
model loaded without a projector is `400` with `code: "no_vision"`. While a conversation holds an
image, speculative decoding is off for it (the draft reads tokens, and an image's are
embeddings); it is back with a new conversation. The body limit is 64 MiB, for a few screenshots.

**Tools.** The server does not run tools and knows no tool syntax. The tools go to the model's own
chat template, which writes them the way that model was trained to read them, and the same
llama.cpp layer parses the model's calls back out of the generated text; the client runs them and
sends the results back as `tool` messages. A call's text never appears in `content`. Once the model
opens a call, sampling is held to the grammar the template ships with its tools, as llama.cpp's own
server does: the call names a tool the request offered and its arguments are JSON. Without an
output schema, free text is not constrained, nor is the reasoning, up to a call the model opens
inside it: the template's parser ends the reasoning there and reads a call, so the grammar holds it
as it holds any other. On an
ordinary request, if the parser still finds no answer, reasoning or call in what was generated,
the raw text comes back as `content` and the server logs a warning, instead of an empty message
that ends with `stop`.

**Structured output.** Set `response_format` on the request, not in `/api/config`:

```json
{
  "messages": [{"role": "user", "content": "Return a JSON object describing Paris."}],
  "chat_template_kwargs": {"enable_thinking": false},
  "response_format": {"type": "json_object"}
}
```

For a schema, place it in `response_format.json_schema.schema`:

```json
{
  "messages": [{"role": "user", "content": "What is the capital of France?"}],
  "chat_template_kwargs": {"enable_thinking": false},
  "response_format": {
    "type": "json_schema",
    "json_schema": {
      "name": "capital",
      "schema": {
        "type": "object",
        "properties": {"city": {"type": "string"}},
        "required": ["city"],
        "additionalProperties": false
      }
    }
  }
}
```

The schema is passed to llama.cpp's chat template machinery, which builds the grammar and
parser together. `json_object` defaults to `{"type":"object"}`. For llama.cpp compatibility,
`json_object.schema` can supply a schema; otherwise a nonempty top-level `json_schema` is
retained. `json_schema` format takes its schema from the nested wrapper and overrides the
top-level field. If no schema is selected, or the selected schema is `null` or empty, either
response-format form defaults to `{"type":"object"}`. Schema values must be JSON objects;
boolean schemas are refused, but an object-valued schema may describe an array or scalar root. The wrapper's optional `name`
and `description` are strings, and `strict` is a boolean (`null` leaves these unset); they are
metadata and do not enable an additional validation pass. Unknown metadata is tolerated. Malformed known field types
and unsupported format types return `400` with `code: "invalid_request"`.

The pinned llama.cpp implementation supports a subset of JSON Schema. This endpoint does not
add a second, full JSON Schema validator after generation;
unsupported keywords do not gain a guarantee merely because they appear in the request.
JSON syntax and a schema cannot guarantee that the generated values are factually correct.

Thinking and speculative decoding use the existing template grammar path. Tool combinations
are template-dependent. A response schema with offered tools and `tool_choice: "auto"` produces a
JSON answer with both tested parsers (the differential Qwen3 one and the specialized Qwen3.5 one,
whose grammar llama.cpp could not build before the pin of 0.47.0: that request returned `400` with
`code: "template_rejected"`, as any template whose grammar cannot be built still does, before
inference). Both tested parsers give JSON precedence over required
tool calls, so a response schema with `tool_choice: "required"` (including a named-function choice)
is explicitly refused with `400` / `invalid_request`, instead of silently ignoring the requirement.
These cases are covered by vendored-template regressions; tools are not universally disabled.
Reasoning is returned separately in `reasoning_content`. To request thinking
off, use `chat_template_kwargs.enable_thinking` as in the examples. The existing `think` alias
and precedence remain available. The output constraint belongs to one turn: a following
request without it generates normally without reloading the model.

A JSON answer that completes with `finish_reason: "stop"` must parse as JSON in
`message.content`. A malformed completed answer returns `invalid_output` and HTTP `500`, or
an error chunk if streaming has already started. The turn is rolled back and the model stays
loaded for the next request. This check is performed on the parsed answer, apart from reasoning
and tool-call data; a turn containing only tool calls is not required to contain a JSON answer.

A token limit (`length`), cancellation (`cancelled`) or disconnection can leave partial JSON;
partial output is not repaired by appending delimiters or relabelled as successful completion.
Individual SSE chunks need not be valid JSON. Reconstruct `delta.content` using the streaming
rules below, including `bmoe.reset`, and inspect the final finish reason. Clients must handle
an error event even after content has arrived. HTTP `200` or `[DONE]` alone is not a completeness
guarantee.

**The conversation is the client's.** Every request carries the whole history and the server keeps
none. The engine tokenizes it, keeps the leading tokens that match what its KV cache already holds
and prefills only the rest: resending a conversation with one more message costs that message, an
edited or regenerated history prefills from its first differing token, and a different conversation
prefills in full. `usage.prompt_tokens_details.cached_tokens` says how much was reused. There is one
KV, so two conversations taking turns (an agent's session title beside its main thread) evict each
other. This endpoint, Responses and Anthropic Messages still return a context error when a prompt
does not fit. Only the built-in local plain [conversation](agent.md#the-run) trims its history;
its persisted `notice` item includes `dropped_messages`, `context_start` (the first retained user
item id) and `context_size` (the loaded session capacity in tokens). The saved start applies only
to a session no larger than this. A larger context, or an older notice without a size, tries the
full transcript again. A partial answer stopped after generation began can report the count but
does not commit a new window. Nothing is removed from the transcript.

**One generation at a time, in order.** A request that arrives while another runs waits its turn;
while it waits, a streaming response receives SSE comment lines (`: waiting for a turn`) so the
connection stays open. Once its turn runs, any 15 s with nothing to send (a long prefill, a
stretch the parser holds back) gets a keep-alive on every streaming endpoint (a `: ping`
comment; `event: ping` on `/v1/messages`): a client or proxy that drops a silent stream never sees
one, however slow the machine or long the call. A client that disconnects while it waits gives its place up and stops
nothing else. A client that disconnects during its own turn stops that turn, its prefill included.
Without streaming the server looks at the connection once a second, and one that reads closed ends
the turn with `499 client_gone`; a half-close (a client that closes its sending side once its
request is sent) reads the same and counts as leaving, without streaming as while waiting. A
stream looks once a second too, and when its connection reads closed the keep-alive goes out at
once, so the write that fails comes a second or two after the client left, not at the next ping; a
client that half-closes once its stream has begun reads those keep-alives and keeps its turn, and a
stream whose connection already reads closed when it would begin is ended by the HTTP library. How
soon a prefill then ends depends on where it runs; one fully on a GPU is untested. A disconnect
never ends another client's turn. With 16 requests already waiting the next gets `429`.

Streaming response: `text/event-stream`, one `data: <chunk>` per token, then `data: [DONE]`.
Chunks are OpenAI `chat.completion.chunk` objects; the delta carries `content` and, for
reasoning models, `reasoning_content`. When the chat parser reclassifies already-sent text (a
closing reasoning tag), a chunk carries `"bmoe": {"reset": true}` and its delta holds the FULL
`content` / `reasoning_content` so far, which the client must use to replace, not append; a client
that does not know the extension appends it. Tool calls stream while the model writes them, as
the protocol has it: a call's first delta carries its `index`, `id`, `type` and `function.name`,
and the following ones pieces of `function.arguments` by `index`, which a client appends. The
same per-token parse that separates the reasoning reads the calls, with the model's own template,
so this holds for every tool, model and call format; a call opens once its arguments begin (its
name is whole by then), keeps the id it opened with, and its arguments are only ever appended to,
held back to the last whole UTF-8 character. A call no token showed (a template the partial parse
cannot read) arrives whole after the text, as before. The last choice chunk has `finish_reason` (`stop`, `length`,
`tool_calls`, or `cancelled`), `"bmoe": {"summary": {...}}` with the run summary (same keys as
the `done` event) and llama-server's `timings` object. With `stream_options.include_usage`, one more chunk follows with empty `choices`
and `usage`.

Non-streaming response: a `chat.completion` object with `message.content` (`null` on a turn that
only calls tools), `message.reasoning_content`, `message.tool_calls`, `usage` and `bmoe.summary`.
`usage.prompt_tokens` is the whole prompt the answer was conditioned on. Both forms carry
llama-server's `timings`: `cache_n` (prompt tokens the context held), `prompt_n`, `prompt_ms`,
`prompt_per_token_ms`, `prompt_per_second`, `predicted_n`, `predicted_ms`,
`predicted_per_token_ms`, `predicted_per_second`.

The route answers at `/chat/completions` too, as llama-server's does.

Not implemented: `/v1/embeddings`, and `n` above 1. A plain text completion is
[`/v1/completions`](#text-completion-completion-and-v1completions).

### Text completion: `/completion` and `/v1/completions`

The prompt continued as written, with no chat template: llama-server's `/completion` (also at
`/completions`) and OpenAI's legacy `/v1/completions`, in each one's own shape
(`server/text_completion.h`).

- **Request.** `prompt` is a string, or an array holding one string; several prompts (several
  choices) and a prompt of token ids are a `400`. The budget is `n_predict` (`/completion`, `-1` is
  the session's) or `max_tokens`; `stream`, `stop` and the sampling fields read as on
  [`/v1/chat/completions`](#post-v1chatcompletions). A grammar or response format, logprobs
  (`logprobs`, `n_probs`, `top_logprobs`), `echo`, `suffix` and `n`/`best_of` above 1 are refused
  rather than ignored.
- **`/completion` answers** `{content, stop: true, stop_type ("eos" | "limit" | "none"),
  tokens_predicted, tokens_evaluated, tokens_cached, prompt, model, timings, ...}`. Streamed, each
  piece is `data: {content, stop: false}` and the stream ends with the whole object (`content`
  empty, `stop: true`), with no `[DONE]`, as llama-server's does.
- **`/v1/completions` answers** a `text_completion` object (`choices[0].text`, `finish_reason`,
  `usage`, and llama-server's `timings`). Streamed, `text_completion` chunks, the last with the
  `finish_reason` (and `usage` with `stream_options.include_usage`), then `data: [DONE]`.
- **The context.** A completion neither reads nor keeps the conversation (`GenerateRequest::raw`),
  but its tokens are diffed against what the context holds, as llama-server's `cache_prompt` does: a
  prompt sent again (a regenerate) or extended prefills only what changed, and `tokens_cached` /
  `timings.cache_n` say how much was reused. A chat turn after it keeps whatever prefix still
  matches. Decoded greedily on the cores the answer is the one a fresh context gives; on a GPU the
  reused part can round differently, as with llama-server's `cache_prompt`. The session's random
  stream runs on across completions as across chat turns: for the same draw twice, send a `seed`.

### Sizing the context for a client

The server's default context is 16384 tokens: room for a long answer in the web UI, and the least
a coding agent needs. An agent sends its system prompt and every tool schema with each request;
opencode's first request alone is 9911 tokens, so under about 10k every request it makes is refused
with `400` `context_full` before it has done anything, and some clients show that only as an
unknown error. A long agent session grows past 16384 (`-c` on the server's command line, or the
Context setting), and one six-step opencode run that
fixed two bugs fit in 32768. An agent also needs room at the end of the context: when its
conversation nears the limit it asks for a summary of it, and that request is served with only the
tokens the prompt left, so a context sized to the prompt alone gives a cut or empty summary and an
agent that compacts again and again. A client whose first request is ~17k tokens failed that way at
32768 on every question after its first, and answered ten consecutive questions over three
compactions at 65536. Size the context to a few times the agent's first request. When an answer
stops because the context ran out before the budget it asked for, the server logs a `warn` line
(on stderr and as a `log` event) with both numbers, so the person at the server sees why. The cost is memory: the KV cache and the compute buffers are reserved
for the whole context, and they come out of the same RAM as the expert cache, so a larger context
leaves a smaller cache and a slower decode on a machine that is short of memory. The plan's
`kv-budget` note (`GET /api/plan`) says what the loaded context takes. `ctx_advice` in
`GET /api/info` and a `warn` log line at load say when the context is below the recommendation.

### `GET /v1/models`

`{"object": "list", "data": [{"id": "<model file name>", "object": "model", "owned_by": "local",
"modalities": ["text", "image"]}]}` with the loaded model, or an empty list. Also at `/models`. `modalities` is this
server's addition: `["text"]` without a projector, so a client knows whether to send an image.

### Agent protocols: what the two below share

`POST /v1/messages` (Anthropic Messages, what Claude Code speaks) and `POST /v1/responses` (OpenAI
Responses, what Codex CLI speaks) are two more front doors on the same turn: each request becomes
the conversation, tools, budget and thinking switch `/v1/chat/completions` builds, and runs in the
same line, with the same context checks, cancel-on-disconnect and key. The README says how to point
each agent at the server. What they share:

- **Errors** come in the protocol's own shape, so the client can read them: on these paths every
  refusal, the access checks' included, is `{"type": "error", "error": {"type", "message"}}` for
  Messages and `{"error": {"message", "type", "param", "code"}}` for Responses. A full context is
  said the way each protocol says it, so an agent compacts its conversation instead of failing:
  Messages answers `invalid_request_error` with a message that starts `prompt is too long:`, and
  Responses has `code: "context_length_exceeded"`. Responses' other codes are this server's own
  (`no_model`, `busy`, `invalid_request`, ...). Inside a stream that already answered `200`, a
  failed turn ends with an `error` event (Messages) or `response.failed` (Responses).
- **System messages.** A chat template takes one system message, at the start, and most raise on
  any other. The leading system text (Messages' `system`, Responses' `instructions` and leading
  `system`/`developer` items) becomes one system message; a system message later in the
  conversation (Claude Code adds them, so does Codex) is passed as a user message in its place,
  which also leaves the prompt before it unchanged, so the KV is reused.
- **Streams are append-only.** Neither protocol can take back text it sent, so there is no `reset`
  as on the chat endpoint: the text and the reasoning are each sent only as far as the chat
  parser's view extends what was already sent, held back to the last whole UTF-8 character, and a
  snapshot that reclassifies earlier text is not sent until a later one extends it again. The
  parser holds back markup it cannot classify yet, so in practice the stream carries the whole
  answer; if a final answer does not extend what was sent, the client keeps what it holds. Tool
  calls stream the same way while the model writes them: a call opens as a `tool_use` block
  (Messages) or a `function_call` item (Responses) once its arguments begin, its input arriving as
  `input_json_delta` / `function_call_arguments.delta` pieces under the id the final answer uses.
  Blocks and items are sequential, so the open text block closes first, and text the model writes
  while a call is open waits for it. The pieces are what the model wrote; a call whose arguments do
  not end as a JSON object reaches the client as written (sent before the turn ended, it cannot be
  replaced by `{}`). A call no token showed arrives whole after the text, as before.
  A reasoning model's thinking is sent as thinking (Messages) or reasoning items (Responses)
  whether or not the client asked to see it, so that the client returns it in the next request
  and the prompt still matches the KV.
- **Images** are read as on the chat endpoint (Images, above): inline as base64, on a model loaded
  with its projector. **Files** are refused with `400` rather than dropped.
- **Sampling**: `temperature` and `top_p` on both, and `top_k` on Messages, are this request's, as
  on the chat endpoint (with its bounds).
- **Ignored**: `model` (the loaded one answers), and the fields that only mean something to a hosted
  service (prompt caching, metadata, `store`, `include`, `prompt_cache_key`).

### `POST /v1/messages`

The Anthropic Messages API. Request fields that are read:

| field | meaning |
|---|---|
| `system` | a string or an array of `{type: "text", text}` blocks, joined. The per-request `x-anthropic-billing-header:` block Claude Code puts first is client metadata that changes on every request, and is dropped, or no request could reuse the KV. |
| `messages` | `role` is `user`, `assistant` or `system`; `content` a string or blocks. `user`: `text`, `image` (`source: {type: "base64", media_type, data}`; a `url` source is refused) and `tool_result` (`tool_use_id`, content a string or `text` blocks; a `tool_reference` from Claude Code's tool search reads as `Tool loaded: <name>`). `assistant`: `text`, `thinking` (the reasoning, sent back), `redacted_thinking` (skipped) and `tool_use` (`id`, `name`, `input`). Any other block type is refused with `400`. The last message must be from the user or carry tool results: a prefilled assistant answer is refused, since the engine does not continue one. |
| `tools` | client tools, `{name, description, input_schema}`. A tool with `defer_loading: true` is not described to the model (tool search loads it later). A server tool (one with a `type` such as `web_search_20250305`) is refused with `400`: nothing here runs it. |
| `tool_choice` | `{type: "auto"}` (default), `"any"` or `"tool"` (both required: the engine can require a call, not choose which), `"none"`. `disable_parallel_tool_use: true` allows one call per turn; otherwise the template decides, as for `parallel_tool_calls` on the chat endpoint. |
| `max_tokens` | the budget, read as `max_tokens` on the chat endpoint. Required by the protocol; absent, the `n-predict` parameter. |
| `thinking` | `{type: "enabled"}` or `"adaptive"` turns thinking on, `"disabled"` off; absent, on unless the person set the `think` parameter. `budget_tokens` is the turn's reasoning budget, as `reasoning_budget_tokens` on the chat endpoint; absent, the `reasoning-budget` parameter. `display` is not read. |
| `output_config.format` | `{type: "json_schema", schema}`: the answer must match the schema, as `response_format` on the chat endpoint. |
| `temperature`, `top_p`, `top_k` | this request's sampling, as on the chat endpoint. |
| `stop_sequences` | the answer stops before the first that appears, as `stop` on the chat endpoint; `stop_reason` is then `stop_sequence` and `stop_sequence` names it. |
| `stream` | stream the answer as events. |

Also accepted and not read: `metadata`,
`cache_control`, `context_management`, `output_config.effort`.

Non-streaming response: a `message` with `content` blocks in order, a `thinking` block (with an
empty `signature`: a local model has none to give), a `text` block, then a `tool_use` block per call
with its `input` as an object; `stop_reason` `end_turn`, `max_tokens`, `tool_use` or `stop_sequence` (a cancelled
turn is `end_turn`); `usage` with `input_tokens` (the part of the prompt prefilled for this turn),
`cache_read_input_tokens` (the part the KV already held) and `output_tokens`; and `bmoe.summary`.

Streaming response: `event: message_start` (usage zero: the counts are known once the turn has
run), then content blocks, each `content_block_start` / `content_block_delta` / `content_block_stop`:
thinking (`thinking_delta`, closed by an empty `signature_delta`), text (`text_delta`), and one
`tool_use` block per call with its whole input in one `input_json_delta`. Then `message_delta` with
the `stop_reason` and the full `usage` (and `bmoe.summary`), and `message_stop`. While the request
waits its place in line, and after any 15 s of its turn with nothing else to send, `event: ping`.

### `POST /v1/messages/count_tokens`

The same body as `/v1/messages`, answered with `{"input_tokens": N}`. With a model ready, N is the
prompt the request renders to, by the model's own template, counted by its tokenizer: what a turn
would decode from an empty context. With no model ready, or for a request carrying images (the
projector sizes those), it is an estimate from the request's length (about 3 bytes of text per
token, on the high side for an agent's prompt of code and JSON schemas). Counting never waits for
a running turn.

### `POST /v1/responses`

The OpenAI Responses API, stateless: every request carries its whole conversation in `input`, as
Codex sends it with `store: false`. Nothing is stored, so `previous_response_id`, `conversation`,
an `item_reference` and `background: true` are refused with `400` rather than answered without the
state they name; `store` itself is accepted and not read. Request fields that are read:

| field | meaning |
|---|---|
| `instructions` | the system prompt. |
| `input` | a string (one user message) or items: `message` (`role` `user`, `system`, `developer` or `assistant`; content a string or `input_text` / `output_text` / `refusal` parts, and on a user message `input_image` with `image_url` a data URL; a `file_id` is refused), `function_call` (`call_id`, `name`, `arguments`), `function_call_output` (`call_id`, `output` a string or `input_text` parts) and `reasoning` (its `content` text; a summary or an encrypted content is not the reasoning, and is not read). The items of one model turn (reasoning, text, calls) become one assistant message. A file or audio part, or another item type, is refused with `400`. The last item must be from the user or a `function_call_output`. |
| `tools` | `{type: "function", name, description, parameters}` tools are described to the model. Every other tool type (`web_search`, `namespace`, `custom`, `local_shell`, ...) is dropped, not refused: nothing here runs it, and Codex sends some whatever the provider has. |
| `tool_choice` | `"auto"` (default), `"none"`, `"required"`, or `{type: "function", name}`, honoured as required. |
| `parallel_tool_calls` | as on the chat endpoint. |
| `max_output_tokens` | the budget, read as `max_tokens` on the chat endpoint. |
| `reasoning.effort` | passed to the chat template as `reasoning_effort`, as `reasoning_effort` on the chat endpoint: `"none"` or `"off"` turns thinking off, any other level on; absent, the `reasoning-effort` parameter, and thinking on unless the person set the `think` parameter. |
| `text.format` | `{type: "json_schema", schema}` or `{type: "json_object"}` constrains the answer, as `response_format` on the chat endpoint. |
| `temperature`, `top_p` | this request's sampling, as on the chat endpoint. |
| `stream` | stream the answer as events. |

Non-streaming response: a `response` object with `status` `completed`, or `incomplete` with
`incomplete_details.reason` `max_output_tokens` (or `cancelled`); `output` items in order, a
`reasoning` item (`content: [{type: "reasoning_text", text}]`), a `message` item
(`content: [{type: "output_text", text}]`) and a `function_call` item per call (`call_id`, `name`,
`arguments`); `usage` with `input_tokens` (the whole prompt), `input_tokens_details.cached_tokens`
(the part the KV already held), `output_tokens`, `total_tokens`; and `bmoe.summary`.

Streaming response: each event named in `event:` and in its data's `type`, numbered by
`sequence_number`. `response.created` and `response.in_progress`; then per item
`response.output_item.added`, its deltas (`response.reasoning_text.delta` for reasoning;
`response.content_part.added`, `response.output_text.delta`, `.done` and
`response.content_part.done` for a message; `response.function_call_arguments.delta` and `.done`
for a call, the arguments in pieces while the model writes them) and `response.output_item.done` with the item whole;
and last `response.completed` (or `response.incomplete`) with the response object, its `output`
and `usage`. While the request waits its place in line, and after any 15 s of its turn with
nothing else to send, an SSE comment.

## llama-server compatibility

Clients written for llama.cpp's own server (`llama-server`) read more than the OpenAI protocol: its
answer timings, its prompt progress, and a handful of endpoints of its own. These answer here in
llama-server's shapes (`server/llama_compat.h`), copied as a wire format: nothing of llama-server
is linked, so a llama.cpp upgrade does not touch them. None of them runs a turn, and none waits for
one. Each answers `503` `no_model` when it needs a model and none is ready. They are the engine,
under the same key and origin rules as `/api/*` and `/v1/*`, except that `/health` (and
`/v1/health`) answers without the key.

While a host checks backend modules, requests that pass the access checks receive HTTP 503
with `code: "starting"`, `Retry-After: 1` and a `step` number that advances as work progresses.
During a check, `module` is the file name and `probing` says whether the child is running.
These two fields disappear when module loading finishes. Wait for `starting` to clear before
opening the UI. A later `no_model` or `loading` response from `/health` concerns the model only.

| route | answer |
|---|---|
| `GET /health` (and `/v1/health`) | answered without the API key (`GET` and `HEAD`), as llama-server does. `{"status": "ok"}` with a model ready; `503` with `code: "loading"` while one loads or the plan measures, `no_model` with none (after a load that failed, its message says why). |
| `GET /props` | `default_generation_settings` (`n_ctx`, and `params` with `n_predict`, `temperature`, `top_k`, `top_p`, `seed`, `presence_penalty`, `frequency_penalty`, `repeat_penalty`, `repeat_last_n`: the session's sampling), `total_slots: 1`, `model_alias`, `model_path`, `modalities` (`vision`), `build_info`. |
| `GET /metrics` | Prometheus text under llama-server's names: the counters `llamacpp:prompt_tokens_total` (decoded, the cached part excluded), `prompt_tokens_cached_total`, `prompt_seconds_total`, `tokens_predicted_total`, `tokens_predicted_seconds_total`, `n_tokens_max`, and the gauges `prompt_tokens_seconds` and `predicted_tokens_seconds` (rates over the turns since the previous scrape) and `requests_processing`, `requests_deferred`. Always on: there is no `--metrics` flag. |
| `GET /slots` | the one slot: `[{"id": 0, "n_ctx": ..., "is_processing": ...}]`, and from the first turn on llama-server's counters for the running turn, or the last one once it has ended: `id_task` (turns since the server started), `n_prompt_tokens` (the whole prompt), `n_prompt_tokens_processed` (decoded so far this turn, updated after every prompt chunk), `n_prompt_tokens_cache` (what the context already held), `n_past`, and `next_token: [{"has_next_token", "n_decoded", "n_remain"}]` (`n_remain` is `-1` until the answer's first token). A client polls it for a progress bar while a long prompt goes in. Saving and restoring a slot is not implemented. |
| `POST /tokenize` | `{"content": "...", "add_special": false, "parse_special": true, "with_pieces": false}` (llama-server's defaults) to `{"tokens": [ids]}`, or `[{"id", "piece"}]` with `with_pieces`; a piece that is not whole UTF-8 is its bytes. `content` must be a string. |
| `POST /detokenize` | `{"tokens": [ids]}` to `{"content": "..."}`, special tokens spelled out. An id outside the vocabulary is a `400`. |
| `POST /apply-template` | a chat completions body (messages, tools, `think`, `reasoning_effort`, `response_format`) to `{"prompt": "..."}`: what a turn would decode, by the model's own template. |
| `POST /chat/completions/input_tokens` (and `/v1/...`) | a chat completions body to `{"input_tokens": N}`, counted as `count_tokens` counts. |
| `POST /responses/input_tokens` (and `/v1/...`) | a Responses body to `{"object": "response.input_tokens", "input_tokens": N}`. |

`/chat/completions`, `/responses` and `/models` answer as their `/v1` routes; `/completion` is
[the text completion](#text-completion-completion-and-v1completions). Not implemented, from
llama-server: `/infill`, embeddings and
reranking, changing LoRA adapters per request (`/lora-adapters`; one is applied at load, `lora`), slot save and restore, serving several models (`/models/load`), and
parallel slots: this server answers one turn at a time.

## Decide

### `POST /api/decide`

A decision: which of a list of choices the model would answer next, read from one prefill with no
decode ([decide.md](decide.md)). On a model streamed from flash that is the difference between
seconds and minutes. Body:

```json
{"prefix": "You are choosing the next action.\nTask: ...", "suffix": "\nScreen: ...\nAnswer with the letter.",
 "choices": ["A", "B", "C"], "reuse_prefix": true}
```

`prefix` + `suffix` is rendered as one user message through the model's own chat template, with
reasoning off; the split only says which part is worth keeping (`reuse_prefix`, default `true`:
the state after the prefix is kept and restored when the next prefix extends it). `choices` are
scored by their first token, so two sharing one are refused with `400`, as is an empty list or a
prompt past the context; `503` with no model loaded. The request waits its turn like a chat turn.

```json
{"cancelled": false, "best": 1, "choice_logp": [-3.2, -0.1, null], "n_tokens": 212, "n_reused": 180,
 "n_prefilled": 32, "restore_s": 0.02, "store_s": 0.01, "prefill_s": 0.9, "prefill_cpu_s": 3.1,
 "prefill_read_mib": 410.0, "prefill_io_s": 0.3, "prefill_stall_s": 0.1, "prefill_mgmt_s": 0.0,
 "prefill_dev_tokens": 0, "prefill_dev_read_mib": 0.0, "prefill_dev_stall_s": 0.0,
 "prefill_dev_cache_mib": 0.0, "prefill_dev_routed": 0, "prefill_dev_demand": 0, "prefix_state_mib": 48.0}
```

`choice_logp[i]` is the log-probability of the first token of `choices[i]` over the whole
vocabulary, in request order (`null` where it is minus infinity), not renormalised over the
choices: the mass outside them says how unsure the model is. `best` is the index of the highest.
The keys are the CLI's `BMOE_DECIDE` keys; `POST /api/cancel` stops a decision between prefill
chunks, and the answer then carries `cancelled: true`. The `decide` parameter (on by default in
the server) is what lets a session accept these; off, every decision is refused.

## Agent

The agent's conversations, workspaces, skills, tasks, providers and client settings
([agent.md](agent.md), which is the contract: concepts, modes, tools, item and event shapes, the
route table). What follows is what a client needs beyond it on the wire.

**State.** The server keeps it in `<data>/agent/` (`conversations/<id>.json`, `workspaces.json`,
`tasks.json`, `providers.json`, `skills.json`), each written to a temporary file and renamed, and
provider keys in `<data>/credentials.json`, created readable by its owner only. A person's skills
are folders in `<data>/skills/`; the bundled ones are `skills/` beside the binary (`--skills-dir`
names another folder). The client catalog is `clients.json` beside the model catalog. The MCP
servers the agent may use are `<data>/mcp.json` (`--mcp-servers-config PATH` names another file), in
the `{"mcpServers": {...}}` format ([agent.md](agent.md#mcp-servers)).

**What it can do.** `GET /api/agent` answers `{tools, commands, agents, mcp, image_limits}`: whether conversations
here have the agent's tools at all, whether `exec_shell_command` is among them, the agents a
conversation may use (the built-in one and the other coding agents of the client catalog, each with
whether its program is installed; [agent.md](agent.md), "Other agents"), and the MCP servers with
their state and tools (to a client on loopback; `[]` to one on the network). `image_limits` is
`{max_images, max_bytes}`: how many images one message may carry and how large each may be, decoded.
A server started with
`--chat-only` (the phone apps start theirs so) answers `tools: false`: its conversations are plain
chat, sent to the model with no system prompt and no tools, as before the agent, and adding a
workspace or a task is `409` with `code: "chat_only"`. A UI reads this and shows only what works.

**The system prompt.** A conversation's `system` is the person's own system prompt, set on `POST
/api/conversations` or `PATCH /api/conversations/<id>` (`""` for none, at most 8 KiB, `409 busy`
while a run goes): the whole prompt in a conversation with no folder, after the agent's lines in one
with a folder. `GET /api/conversations/<id>/system` answers what the model reads before the
conversation, exactly as sent (`text`), the person's part (`own`), and `tokens`, its size counted by
the loaded model's tokenizer (the count [`/tokenize`](#llama-server-compatibility) gives; `null` with
no model ready or on a provider route). A client of `/v1/chat/completions`, `/v1/messages`
(`system`) or `/v1/responses` (`instructions`) sends its own, which reaches the model as written.

<a id="serving"></a>**What this server serves.** `GET /api/serving` answers `{origin, base_url,
key_required, model, apis}`: where the server answers, the OpenAI-style base URL (`<origin>/v1`),
whether a client must send the API key, the model a request gets ("" with none loaded), and each
protocol it speaks as `{id, label, path}` (OpenAI-compatible at `/v1`, Anthropic Messages at
`/v1/messages`, [llama-server](#llama-server-compatibility) at `/completion`). A UI shows this
instead of a list of its own; the clients set up for it are `GET /api/connect`.

**Runs.** `POST /api/conversations/<id>/messages` (`text`, optional `images` and `think`) answers
`202 {item}` as soon as the person's item is stored. `think` turns the model's reasoning on or off for
this message; absent, the `think` parameter decides, with a `reasoning-effort` the person set over
it (`none`/`off` off, any other level on): off unless the person turned it on (the API routes
below default to on, as llama.cpp's server does). Each round passes the `reasoning-effort` and
`reasoning-budget` parameters as they stand. `POST .../edit` takes the same fields and
`item`, the message it replaces. Everything after that arrives on `/api/events` (`conversation`,
`item`, `delta`) and is in the stored conversation. A UI that reconnects reads
`GET /api/conversations/<id>`. An approval card is a `tool` item in state `waiting`, answered with
`POST .../approval` on its conversation. One with `tool: "keep_going"` is no call: the run has made
its `agent-rounds` on this message and asks whether to go on (docs/agent.md).

`POST /api/conversations/<id>/stop` requests cancellation for that conversation and waits up to
30 s for its run to finish. The response is `{stopped}`: `false` when no run was found, `true`
when a stop was requested, including if that wait expires before completion. Read the
conversation's state or follow its events to observe the end of the run. For the local-model
route, cancellation reaches the session that owns the turn independently of generated-token
callbacks, so an image encoder or prompt prefill can stop at the engine's cancellation points
before any answer token. Stopping a round still queued for the engine withdraws only its own
place, leaving another client's active turn running. The engine reads the run's own atomic flag
alongside its cancel latch, only during that turn, so a latch reset cannot drop the stop and it
cannot carry over to the next. `POST /api/cancel` remains the route for cancelling the server's
current generation.

**Errors.** `{"error", "code"}`, with these codes:

| status | `code` | when |
|---|---|---|
| 400 | `invalid_request` | a field of the wrong type or value (a mode, a route naming no saved provider, a schedule that cannot run, an imported item that is not `user` / `assistant`) |
| 400 | `not_a_folder` | `POST /api/workspaces` with a path that is not an absolute, existing folder |
| 400 | `no_vision` | a message with `images` while the loaded model has no projector (`GET /api/info` `model.vision`), or on a conversation routed to a provider (a provider route carries text only) |
| 403 | `local_only` | a route that reaches this computer, from a client not on loopback (below) |
| 403 | `outside_workspace` | a preview path that resolves outside the workspace |
| 404 | `not_found` | no such conversation, workspace, skill, task, provider or client; an approval for an item that is not waiting |
| 409 | `busy` | a message, an edit, a delete, or a change of workspace or route while the conversation runs; a task run while it runs |
| 409 | `exists` | `POST /api/skills` with the name of one of the person's skills |
| 409 | `conflict` | `POST`/`DELETE /api/connect/<id>` with an agent's settings file the server cannot read (it is not touched) |
| 413 | `too_large` | a preview of a file over 16 MiB |
| 503 | `stopping` | a message while the server stops |

A run's own failures are not HTTP errors: they arrive as `notice` items (no model loaded, a context
that no longer fits, a provider that answered with an error) and leave the conversation in state
`error`.

## Live events

### `GET /api/events`

`text/event-stream`. Every event is `event: <name>` + `data: <json>`. A comment line (`: ping`)
is sent every 15 s, and an empty one (`:`) 50 ms after a burst of events ends: WebKit's fetch
stream can hold a burst's last chunk until more bytes arrive. Ignore comments, as SSE says. On connect the server sends one `state` event with the current info.

At most 8 streams are open at once, since each holds one of the server's workers for as long as it
is open: one more gets `503` with `code: "streams_full"` and should retry later, as the UI and the
apps do (with back-off). A client that closes its connection gives its place back within a second,
so a reloaded page finds it free; one that keeps the connection open but stops reading is let go
when a ping cannot be written (the server's write timeout, 5 s, once the connection's buffer is
full). A client that vanishes without closing (a phone that drops off Wi-Fi) is bounded by TCP:
the server enables keep-alive probes (after 15 s idle, every 5 s, 3 of them) and gives up on data
left unacknowledged for 60 s. These are set on the listening socket, the one place the HTTP library
offers, so they reach a connection where the system copies a listener's options to the connections
it accepts: Linux, and so Android, clones the listener's TCP state into each one; macOS was
measured to copy keep-alive itself, the probe interval and the count, but not the idle time or the
retransmission bound, so there such a client keeps its place until the system's own retransmission
limit.

| event | data |
|---|---|
| `state` | the `GET /api/info` object, on every state change |
| `token` | per generated token: `step`, `steps`, `wall_ms`, `io_ms`, `compute_ms`, `mgmt_ms`, `stall_ms`, `flash_wait_ms`, `read_mib`, `cache_hit_pct` (-1 without a cache), `cache_budget_mib`, `rss_mib`, `mem_available_mib`, `majflt`, `cpu_ms`, `dense_resident_frac` (-1 unmeasured), `mtp_batch`, `mtp_draft_ms` (the time a pass spent drafting beside its decode, on its first token; the server's `wall_ms` includes it, unlike the CLI's), `cpu_temp_c` (the mean of the CPU's thermal sensors in °C, sampled every 1.5 s; absent where the platform publishes none a process may read: macOS, iOS, Windows) |
| `done` | per generation, the CLI's `BMOE_DONE` keys (`docs/telemetry.md`): `cancelled`, `tokens`, `tok_s` (the drafting included, so it is the rate a person waits at; the CLI's is the decode's alone), `load_s`, `prefill_s`, `prefill_tps`, `prefill_read_mib`, `prefill_dev_tokens`, `n_prompt`, `n_past`, `cache_hit_pct`, `read_mib`, `io_s_tok`, `compute_s_tok`, `stall_s_tok`, `flash_wait_s_tok`, `mgmt_s_tok`, `majflt_tok`, `cpu_s_tok`, `loop_overhead_s_tok`, `cache_resident_mib`, `cache_budget_mib`, `cache_evictions`, `cache_rereads`, `cache_discarded`, `token_demand_mib`, `mtp_drafted`, `mtp_accepted`, `mtp_decodes`, `drafted_steps`, `mtp_draft_s_tok`, `ttft_s` |
| `decide` | per decision: the `POST /api/decide` answer |
| `download` | a download's progress: `id`, `file`, `received`, `total`, `state` (`running`, `done`, `error`, `cancelled`), `error` (with `running`: why the last attempt failed while the server waits to resume) |
| `discover` | a refresh of the discovered models ended ([`GET /api/discover`](#get-apidiscover)): ask for the list again. An empty object |
| `backend` | a backend pack's install: `id` (the pack), `kind` (`backend`), `file`, `received`, `total`, `state` (`running`, `done`, `error`, `cancelled`), `error` (with `running`: the step, such as `unpacking`); with `done`, `restart_required` and `in_place` (false when the pack replaces one in use and takes its place at the next start) |
| `update` | the installer's download: the same fields with `id` `update`, and with `done` its `path` and `version` |
| `config` | the `GET /api/config` object, after any change |
| `plan_progress` | a measurement (`GET /api/plan?measure=1`, or an auto load) entering a stage: `step` (`devices`, `model`, `compute`, `storage`, `memory`, `placement`, `rules`), its words `label`, `index` from 0 and `count`; then `{"step": "done"}` when it ends. A UI shows `label`; `step` is the protocol |
| `conversation` | an agent conversation's `{id, title, state, updated}`, whenever one of those changes ([agent.md](agent.md#events)) |
| `item` | `{conversation, item}`: an agent item added or changed, whole |
| `delta` | `{conversation, item, text?, reasoning?, arguments?}`: what a streaming assistant item adds, or (`arguments`) what a `composing` tool call adds to its arguments |
| `prefill` | `{conversation, total, cached, processed}`: how far a round on the local model is through reading its prompt, before its answer's first token; once before the first pass and after each. `cached` is what the context already held; `processed` reaches `total - cached`. Live only, never stored. The UIs draw it as a bar beside the working logo, never as a figure |
| `task` | an agent task, after it is saved and after a run of it starts or ends |
| `log` | one engine diagnostic (`bmoe/log.h`): `level` (`info`, `warn`, `error`) and `message`, the line the server also writes to stderr after `bmoe: `. For a person to read; a client decides nothing on its wording |

`flash_wait_ms` (per token) and `flash_wait_s_tok` (the run's average) are the flash term that is a
share of the wall, already chosen for the run's mode: the blocking read (`io_*`) in serial, the stall
(`stall_*`) under overlap, where `io_*` is summed lane time and can exceed the wall
([telemetry.md](telemetry.md)). They are the term the engine subtracts for its compute residual, so
a UI shows "flash" from them without knowing whether the session overlaps.

## Models

### `GET /api/models`

```json
{
  "models_dir": "C:/Users/me/AppData/Local/BigMoeOnEdge/models",
  "scan_dirs": [],
  "folders": {"default_models_dir": "C:/Users/me/AppData/Local/BigMoeOnEdge/models", "chosen_models_dir": "",
              "models_dir_at_launch": false, "launch_scan_dirs": [], "chosen_scan_dirs": [], "hf_cache": ""},
  "recent": ["C:/Users/me/AppData/Local/BigMoeOnEdge/models/Qwen3-30B-A3B-Q4_K_M.gguf"],
  "local": [{"name": "Qwen3-30B-A3B-Q4_K_M.gguf", "path": "...", "dir": "C:/Users/me/AppData/Local/BigMoeOnEdge/models",
             "folder": "", "repo": "", "bytes": 18556686912, "shards": 1, "files": ["..."], "arch": "qwen3moe",
             "role": "model", "streamable": true, "complete": true}],
  "catalog": [{"id": "qwen3-30b-a3b-q4_k_m", "title": "Qwen3-30B-A3B", "quant": "Q4_K_M",
               "file": "Qwen3-30B-A3B-Q4_K_M.gguf", "bytes": 18556686912,
               "files": [{"name": "Qwen3-30B-A3B-Q4_K_M.gguf", "bytes": 18556686912, "url": "https://...",
                          "sha256": "..."}],
               "blurb": "...", "status": "available", "received": 12884901888, "partial": true,
               "note": ""}]
}
```

`recent` is the models loaded here, newest first, at most six, by path (kept in `settings.json`, one
small write a load): what a folded list shows first.

`local` lists every gguf in the models directory, then in each directory given with `--scan-dir
PATH` (repeatable; `scan_dirs` lists them), in that order: a split set once, by its first shard, with
`complete: false` while shards are missing. Each of these directories is read one level deep: its
own files, then those of every folder directly inside it, which is where a split set kept in a
folder of its own sits (`<dir>/<model>/<model>-00001-of-00003.gguf`). No deeper, and a link to a
folder is not followed, so a scan cannot loop or leave the directory through a name inside it; what
a client may open is still decided by the confinement above, whatever the listing shows. The one
layout read deeper is the Hugging Face cache's (`server/hf_cache.h`), whether the directory is the
cache (`.../huggingface/hub`), one repository's folder in it or that folder's `snapshots`: the files
of every commit, and of the folders directly inside it, are listed by name, the commit `main` is at
first, and `repo` is the repository's id (`unsloth/...`; "" for a model anywhere else). `dir` is
the directory a model was found in, `folder` the folder inside it ("" for the directory itself),
and `files`
every file of it that is present, in shard order, so a client that deletes a model deletes the set
and never has to know how shards are named. A scan directory is only read: downloads land in the
models directory, and a model in a scan directory is loaded in place by its `path`. A file reachable
from two of the listed places (a scan directory inside the models directory, a link) is one row, from
the first place that listed it. The host app is
what knows where else models sit (the phone's adb-pushed and shared-storage folders); the server is
what says what they are. `streamable` is whether this build streams the
architecture, `arch` the header's (`""` when it could not be read, as for a split set missing a
shard: the reading takes every shard's header). The reading is kept with each present shard's size
and modification time, so a shard that lands or changes later retakes it on the next listing; a UI
says how a model runs only once `complete` and `arch` are set. `role` is what the file is for, read from its header and never from its name:
`model`; `projector` (a multimodal projector: `general.type` is `mmproj`, or the projector
architecture `clip`; a model entry's own `projector` is the name of the one in its folder that goes
with it, by `general.name`, "" when none does); `draft` (a draft head for speculative decoding: it names another model's
`<arch>.target_layers`, or every one of its `<arch>.block_count` blocks is a prediction head,
`<arch>.nextn_predict_layers`, or, in a file that is not part of a split, none of its tensors sits below
the first prediction block: a head cut out of its model often keeps the model's block count); `adapter` (a LoRA adapter: `general.type` is `adapter`); `other` (another `general.type`, or no `<arch>.block_count` at
all); `""` when the header could not be read. A UI lists anything but `model` and `""` apart from
the models, as files that are not loaded on their own. A `projector`, `draft` or `adapter` carries `goes_with`, the
names of the models listed that it fits (a projector: that a load of them uses, [Images](#chat)), a
projector `fits` where it fits others no load pairs it with by itself (chosen in Settings), and one that is used only where the person chooses it (an
adapter) `setting`: `{"key", "chosen"}`, the parameter that names it and whether it names this file, so a
UI offers Use and Stop using without knowing the parameter. Catalog `status`: `on_disk`, `downloading`, `available`. `files` is every file of the
entry with its URL, in order, for a client that downloads for itself (a phone, where the server
has no `curl`), its `sha256` when the catalog names one (64 lowercase hex digits; absent
otherwise), and `beside: true` on a file that is not the model's own but downloaded with it (its projector,
last in the list). The digest is what the Android app checks its download against as the server does, and the iOS
app too; `file` and `bytes` are the first file's name and the whole entry's size. A catalog row is held to what its fields
become: `name` a bare file name (no separator, no `.` or `..`, no drive colon), `url` an https
URL (plain http only under an http mirror named with `--hf-endpoint`), `sha256` a digest when present. An entry with a file that fails this is not listed, and the
reason is in the server's start-up log; the Android and iOS apps drop such an entry too.
The shipped catalog names every file at a repository commit (`resolve/<40-hex commit>/`), never at
a branch: a branch moves when the repository's owner uploads again, and the row's `bytes` and
`sha256` would then refuse the new file at the end of its download, on every release already out
(#663). `bmoe_server_test` fails a row that names a branch or carries no `sha256`.
`received` is what of the entry is already in the models directory, complete files and `.part`
files alike, and `partial` is true when the entry is `available` with a `.part` on disk: a download
stopped by a failure, a cancel or a restart of the server (jobs live in memory, the `.part` files do
not), which downloading again resumes. A UI labels that action **Resume (X of Y GB)** (decimal GB,
`received` of `bytes`) and offers **Delete partial download** beside it. The phone's app downloads
into the server's models directory, so the same two fields describe its downloads too.

`folders` says where the two lists come from. The models directory is `--models-dir` when the server
was started with one (`models_dir_at_launch`), otherwise the one a person chose
(`chosen_models_dir`, "" for none), otherwise `default_models_dir` (`<data dir>/models`). The scan
directories are those of `--scan-dir` (`launch_scan_dirs`) followed by the chosen ones
(`chosen_scan_dirs`). `hf_cache` is this computer's Hugging Face cache (`$HF_HUB_CACHE`,
`$HF_HOME/hub`, or `huggingface/hub` in `$XDG_CACHE_HOME` or `~/.cache`) where it holds gguf models
and is not listed yet, for a UI to offer as a scan directory; "" otherwise. It is never listed
unasked. A chosen folder that is gone when the server starts (a drive unplugged) is set
aside for that run, with a warning in the log, and comes back with the drive.

### `PUT /api/models/folders`

```json
{"models_dir": "D:/models", "scan_dirs": ["E:/gguf"]}
```

Chooses where models are kept, as a person would in a settings screen, and keeps the choice in
`settings.json` (`model_folders`). `models_dir` is the folder downloads land in, "" for the default;
`scan_dirs` the other folders listed, each read only, replacing the chosen ones (the launch's stay).
A field left out is left as it is. The change applies at once and the answer is the new
`GET /api/models`, and a `models_folders` event is published for clients that list on events. Every path must be
absolute, the models folder is created when missing and must take a new file, each scan folder must
exist (`400` with the reason otherwise). `409` while a download runs (its files are being written to
the folder it started in), and for a models folder when the server was started with `--models-dir`.
Models and partial downloads in the old folder stay where they are, and are listed again only when
that folder is among the scan folders. Local-only (`403`, `code: "local_only"`, from the network):
it names a folder the server writes to.

### `POST /api/models/inspect`

Body `{"id": "<catalog id>"}`, the id of a family [`GET /api/discover`](#get-apidiscover) found
(`hf:<repo>`), or of one of its `variants` (the id it will have once added). What a catalog entry is on this machine before a byte of it is
downloaded: the check [`POST /api/hf/inspect`](#post-apihfinspect) makes of a repository's model,
asked by the entry's id and read from the entry's own files (the first tens of megabytes of each,
through a range request), so a client never takes a URL apart to ask it.

```json
{"id": "gemma-4-26b-a4b-it-q4_0", "title": "Gemma-4-26B-A4B-it", "quant": "Q4_0", "bytes": 14618145824, "files": 1,
 "model": {...}, "machine": {...},
 "verdict": {"downloadable": true, "mode": "streams", "fit": "fits",
             "headline": "Fits here: the experts stream from flash",
             "summary": "Runs here. It is larger than the memory free now, so it reads the parts it needs from storage as it answers.",
             "tone": "ok", "runs_here": true, "good_here": true, "disk": "...", "memory": "..."}}
```

`model`, `machine` and `verdict` are those of `/api/hf/inspect`, field for field. `model` also
carries `n_params` and `n_params_active` (as in `/api/plan`'s `model_facts`) and `size_text`, the
two and the bits each weight takes in words ("35B parameters, 3.5B of them used for each token, 4.9
bits each"). Once this machine has been measured, `estimate` is what the plan's rules make of the
model here before a byte is downloaded: `regime`, `s_per_token`, `tok_s`, `text` ("About 17 tokens a
second here") and `scope`: `machine` when the price is the whole machine's, `host` when it is the
processor's alone because a device with memory of its own could change it (`scope_text` says so).
A model with no routed experts (`regime` `not-moe`) has no allocation to price: its token is every
group's per-token bytes at the host's measured rate on dense weights, the same measured facts.
`estimate.reading_tok_s` is the reader's pace the server judges by: 8 tokens a second, one constant
(`k_reading_tok_s`, `server/model_pick.h`), the same on every machine, a phone's included, since it is a
property of the person reading and not of the hardware or the model. `verdict.runs_here` is true when
the model can be downloaded and its verdict is that it fits or runs whole from its file;
`verdict.good_here` when, on top, the estimate is at that pace or faster (false before any
measurement). A client orders and filters by these and keeps no threshold of its own.

Two rules decide whether a list offers a model here at all (`verdict.offered`, with the reason in
`verdict.offered_why`; `server/model_pick.h`, `offer_here`), and a model not offered neither runs
nor is good here for the lists, whatever its fit says. The bits a weight it is kept at - a MoE's
routed experts' (their tensors' bytes over their parameters), a dense model's whole file's - are no
fewer than 2 (`k_min_bits_per_weight`), wherever the same model is offered at 2 or more: a family's
1-bit variants go when the family has 2-bit or wider ones, and a model that exists only below 2 bits,
made that way, stays. And a dense model is offered only where its whole file fits in what this
process may hold (`machine.budget_if_loaded`): past that every token would read it whole from
storage, where a MoE streams only the experts a token routes to. Every UI's list of models to get
leaves a model not offered out entirely, not behind its "Show more".

The rules' price is set right by what this machine measured: each run records what the list priced
its model at (`priced_tok_s` in `GET /api/runs`), and once an answer of 32 tokens or more was timed,
every estimate is multiplied by the median of measured over priced across the runs (those of the
same `regime` where there are any, else every run; bounded to 0.25-4 so one odd turn does not
reprice every model). Such an estimate carries `planned_tok_s` (the rules' own price) and
`calibration` (the factor), and its `tok_s`, `s_per_token`, `text` and the verdict follow it; the
variant a family offers is picked on it too. The factor is this machine's own, from its runs, never
a constant. Each priced check is kept in the data folder (`model-checks.json`): after a restart,
before anything is measured again, a model's last priced check is the answer, with `estimate.kept`
true; a check priced again replaces it. What was read from each model's header is kept in the data
folder too (`model-facts/`, one JSON file of the probes' facts per model, a few KB, named by its
files' URLs and sizes and read only by the engine version that wrote it), so a model checked again,
after a restart as well, is answered from there and not from the network.
`/api/hf/inspect` carries the same.

For a family id the answer is the check of the variant this machine should take, with `picked`
(`id`, `name`, `quant`, `bytes`: the entry to add and download), `weighed` (the variants priced) and
`headers_read`. The pick reads one header, the median-size variant's, scales its byte figures to each
variant's size (its parameter count kept: a quantization changes the bytes, not the weights) and
runs the same verdict and estimate on each. It takes the largest variant that is good here; where
none is, the fastest that runs; where nothing is priced yet (no measured machine), the largest that
runs and fits the disk. The picked variant is then confirmed on its own header; if that check moves
it out of the pick, the rule answers again on what is now known, and the next is confirmed in turn,
at most once per variant. No quantization, vendor, architecture or device is named in the rule.
Headers are kept in memory per file at its commit, so a family is read once per run of the server.
Where nothing runs here, the answer is the smallest variant's own check, which says why. The first run of
every front-end asks this when a model is picked, the suggested one included, and shows
`verdict.summary` in the colour of `verdict.tone`, with Download held while the answer is on its way
and where `downloadable` is false. No token goes with the request, whatever the entry: an entry
added from a link may be on any host, and a repository's token is for the repository alone, so an
entry of a gated repository is not checked here (`502`). `404` (`code: "not_found"`) for an id no
entry has, `502` (`code: "upstream"`) when a header could not be fetched: a client then says the
check could not be made and lets the download go ahead, which has its own checks.

### `POST /api/models/download`

Body `{"id": "<catalog id>"}`. Starts (or resumes) the download of every file of the entry into
the models directory. `202`; progress arrives as `download` events. Each file is written to
`<name>.part` and renamed once whole; a start resumes whatever `.part` is there. Before a byte
moves, the bytes still needed (the entry's size less what is already on disk) are checked against
the free space of the models directory: `507` with `needs X GB more, only Y GB free` when they do not
fit. A dropped connection (curl's exit 6, 7, 16, 18, 28, 35, 52, 55, 56, 92: the line failed, not the
request) is retried on its own, resuming from the `.part`, up to six attempts per file with a wait
that starts at 2 s and doubles to at most 60 s (`server/download_policy.h`); while it waits the
`download` event stays `running` and carries the failure in `error`. Any other failure, or the last
attempt, ends in `error` with the `.part` kept. curl is run with `--proto =https --proto-redir
=https` for an https URL (a redirect cannot downgrade it; only a plain-http mirror named with
`--hf-endpoint` may use http), and `--` before the URL, so no URL is read as an option. When the
file has a `sha256`, a complete `.part` is read back and checked before it is renamed (the event
stays `running`, its `error` saying so); a digest that differs ends in `error` and deletes the
`.part`, since resuming it could only reproduce the same bytes.

### `DELETE /api/models/download/<id>`

Cancels a running download. The partial file is kept so a later download resumes it.

### `DELETE /api/models/partial/<id>`

Deletes the partial files a stopped download of entry `<id>` left: `{"ok": true, "freed": <bytes>}`
(`freed` 0 when there were none). Only the `.part` of each file the entry names, in the models
directory; complete files stay. `404` for an unknown entry, `409` while it downloads (cancel it
first).

### `DELETE /api/models/local/<name>`

Deletes a model from the models directory, or with `?dir=<folder>` from a folder the person added
(one of `folders.chosen_scan_dirs`, matched as the same folder, never used as spelled), named as `GET /api/models` lists it: `<folder>/<name>`
for one in a folder directly inside the directory, `<name>` otherwise, with `name` the first file
(shard 1 of a split set). Every file the scan groups under it goes, and the folder with them once it
is empty: `{"ok": true, "freed": <bytes>}`. A symbolic link is removed as the link. A set goes
whole or not at all: every file is first renamed aside, and one that cannot be (a file held open on
Windows) puts the others back, deletes nothing and answers `500` naming it. `400` for a name
that is not one (a separator, `..`, a drive), `403` for a `dir` that is not a folder the person
added (a folder the launch named, `--scan-dir`, is the operator's and is never deleted from),
`404` when the folder has no such model, `409` with `code: "in_use"`
while it is loaded or loading (unload it first) or while a running download writes one of its
files, `403` with `code: "local_only"` from a client whose connection is not loopback. When the
deleted model was the saved `model` setting, that setting is forgotten too and a `config` event says
so: there is nothing left to load or plan for under that name.

### `POST /api/models/url`

Body `{"url": "https://.../<name>.gguf"}`. A direct link to a gguf becomes a catalog entry, as a
repository's model does with `POST /api/hf/add`, and is then downloaded by id with resume, cancel
and progress like every other: id `url:<name>`, titled by the file name, listed with
`"added": true`, kept between runs, forgotten with `DELETE /api/hf/entry/<id>`. The file name is
the link's last path segment (percent-escapes decoded), which must be a `.gguf` name made of
letters, digits, `.`, `_`, `-`, `+`, not starting with `.` or `-`; the query is kept, the fragment
dropped. A link to any shard of a split set (`<stem>-00002-of-00003.gguf`) names the whole set: the
other shards are the same link with the name changed, and a link may name at most 128 of them
(`k_max_url_shards` in `server/url_entry.h`: the largest sets published are under 50 shards). Each
file's size comes from a `HEAD` request that follows redirects (on https only), asked shard by
shard within 120 s in all (`k_url_size_deadline`); a host that answers no size leaves it unknown (`0`)
and the download runs without a total, and so does a server with no `curl` to ask with (a phone's,
whose app downloads for itself and counts a file of unknown size whole once it is there). Without
`curl` nothing checks the link here, so any https gguf link becomes an entry; on a desktop server
with no `curl` the link is then refused at download, not at add. `201` with `{"id", "title", "quant", "bytes"}`; `400` with
`code: "invalid_url"` for a link that is not one of these, `502` when the host answers a `HEAD`
with an HTTP error, `504` when the sizes took longer than the deadline (no entry is made), `409` for an id the shipped catalog has, `403` with `code: "local_only"` from a
client whose connection is not loopback. Adding the same file again replaces the entry. A client
that downloads for itself does what it does for `POST /api/hf/add`: it fetches the entry's
`files[].url` from `GET /api/models` (the Android app, whose download ends at once, with the host's
status on its row, when the host answers a definite `4xx`; a refusal here is shown as the server
words it).

### `GET /api/discover`

Models offered beyond the shipped catalog, with nobody editing a list. `catalog/sources.json`
(beside `models.json`, or `--sources PATH`) names the publishers trusted for gguf and the rules
how much of the site to ask, as data: `rules.sort` (a field the site sorts by),
`repos_per_publisher`, `max_entries`, `pipeline_tags` (a repository naming another task, an
embedding model say, is left out; one naming none is kept) and `originals_only` (default true), and
per publisher an optional `repos` and `sort`. With `originals_only`, a repository is kept only when
it is a quantization of a model released by the account that made it: its `base_model` tag names the
model it was quantized from, that model's own page (`/api/models/<repo>?expand[]=tags`, asked once
per refresh) names what it was made from in turn (a fine-tune's, an adapter's or a merge's bases),
and every step, up to four, must belong to one account. A fine-tune, an uncensored re-release, a
merge or a re-upload by anyone else is left out whoever quantized it, a repository naming no base
model is left out (no maker is known), and a new maker appears with no list to edit; a base whose
page cannot be read is named in `error`. A model page that names no parent reads as trained by its
own account. `max_age_days` (1-3650, absent for any age) keeps the list to what to run now: a
repository whose base model was created on the site (its release, `createdAt` on the same page)
longer ago than that is left out; one whose date cannot be read is kept. The same base model from
several publishers is one family, the first publisher's in the
file's order. The rest bound the requests and the list; none of them chooses a model. A file of an older form
may carry `quants`, `min_gib` and `max_gib`: they are ignored. For each publisher the server lists
its gguf repositories (`/api/models?author=…&filter=gguf&sort=…`, with each repository's commit
`sha` and tags), skips gated ones and those `originals_only` leaves out, lists each repository's files at that commit, and keeps the repository as
one family: every model of it that is complete, a model by its name (no projector) and named as the
repository is once its quantization and the publisher's "-GGUF" are set aside (a draft head or
another model kept beside them is not a variant; a repository none of whose files bear its name is
skipped), smallest first. Publishers are merged round-robin up to `max_entries` families. Which variant a machine is
offered is the family's check's to say ([`POST /api/models/inspect`](#post-apimodelsinspect)).

```json
{"configured": true, "fetched_at": 1796680372, "stale": false, "refreshing": false, "error": "",
 "ttl_s": 21600,
 "models": [{"id": "hf:ggml-org/gpt-oss-20b-GGUF", "title": "gpt-oss-20b-MXFP4",
             "quant": "MXFP4", "bytes": 12109566624, "blurb": "Found on Hugging Face: ggml-org/gpt-oss-20b-GGUF",
             "files": [{"name": "gpt-oss-20b-MXFP4.gguf",
                        "url": "https://huggingface.co/ggml-org/gpt-oss-20b-GGUF/resolve/<sha>/gpt-oss-20b-MXFP4.gguf?download=true",
                        "bytes": 12109566624, "sha256": "…"}],
             "publisher": "ggml-org", "repo": "ggml-org/gpt-oss-20b-GGUF", "revision": "<sha>",
             "name": "gpt-oss-20b-MXFP4.gguf",
             "variants": [{"id": "hf:ggml-org/gpt-oss-20b-GGUF/gpt-oss-20b-MXFP4.gguf", "name": "gpt-oss-20b-MXFP4.gguf",
                           "quant": "MXFP4", "bytes": 12109566624}],
             "downloads": 0, "likes": 0,
             "modified": "…", "pipeline_tag": "text-generation"}]}
```

How it stays fresh: the answer is kept in memory and in the data folder
(`discovered-models.json`), and a request is always answered at once from it. When it is older than
`ttl_s` (six hours), or `?refresh=1` asks, a refresh starts in the background and `refreshing` says
so; when it ends a `discover` event goes out on [`/api/events`](#get-apievents) and the next request
has the new list. A refresh that finds nothing (no network) keeps the last answer, says why in
`error`, and is not tried again for ten minutes. An answer kept for other sources is shown as
`stale` and refreshed at once. `configured` is false when no sources file was read: nothing is
discovered, and `models` is empty. A family the catalog already lists a variant of (by id, or by its
first file's name) is left out. The cached record has its own version (2: variants per repository);
a record of another version is dropped and the list asked again.

`title`, `quant`, `bytes`, `name` and `files` are the shown variant's, the median one, until the
family is checked. What a model is (MoE or dense, whether it streams, whether it fits here, its
speed) and which variant suits this machine are not read from names: ask
[`POST /api/models/inspect`](#post-apimodelsinspect) with the family's `id` (the web UI's advisor
store asks two at a time). To add the picked variant, `POST /api/hf/add` with
`{"repo": "<repo>/tree/<revision>", "name": "<picked.name>"}`: the entry is pinned to the commit the
family was found at, and the download is then the catalog's, by `picked.id`.

### `POST /api/hf/search`

Body `{"query": "<a model's name>", "token": "<optional>"}`. The repositories on the site with gguf
files whose name matches, the most downloaded first, twenty at most: `{"query", "repos": [{"id",
"downloads", "likes", "modified", "gated"}]}`. `gated` is a repository that needs a token, and
`modified` when it last changed, as the site gives it (ISO 8601); the server asks the site for each
of these fields by name (`expand[]`), since its search leaves the last two out otherwise. A UI
calls it when `POST /api/hf/models` refused the text with the code `not_a_repo`.

### `POST /api/hf/models`

Body `{"repo": "<owner/name, or a huggingface.co URL>", "token": "<optional>"}`. The gguf files
of the repository, as models: a split set is one model named by its first shard. A URL to a tree,
a blob or a resolve link names its revision, and a file where it has one (`file`), so a UI can
preselect it.

```json
{"repo": "ggml-org/gemma-4-26B-A4B-it-GGUF", "revision": "main", "file": "",
 "models": [{"name": "gemma-4-26B-A4B-it-Q4_0.gguf", "quant": "Q4_0", "bytes": 14618145824, "role": "model",
             "count": 1, "complete": true, "files": [{"path": "gemma-4-26B-A4B-it-Q4_0.gguf", "bytes": 14618145824}],
             "projector": {"path": "mmproj-gemma-4-26B-A4B-it-F16.gguf", "bytes": 1194000000}}]}
```

`projector` is the one downloaded with the model, absent where the repository has none. It is chosen from
the listing: among the projectors in the model's folder or one above it, the one whose name holds the
model's, then the nearest folder, then the smallest, since they differ in precision. `POST /api/hf/inspect`
counts it in the disk and the speed it gives, and `POST /api/hf/add` downloads it after the model;
`"projector": false` in either leaves it out. It is saved as `<owner>_<repository>-<its name>`, because
repositories give their projectors the same few names and one folder holds every model; two
quantizations of one repository share the file, fetched once.

A set missing shards is completed from the same repository where it can be: one shard may be kept
once under another name and shared by several sets (a table every quantization of a model reads),
which the name cannot say and the header can. So when a set is missing shards, the server reads the
first bytes of each lone gguf of the repository (at most 16, one range request each) for the keys
gguf-split writes into every file of a set, `split.no` and `split.count`; a file that declares itself
file *k* of *N* completes the sets of *N* files missing file *k*. Each way of completing a set is a
model of its own, named `<first shard>+<stand-in path>`, with the stand-in's quantization added to
`quant` (`"IQ3_XXS + Q8_0"`) and `complete: true`; its catalog entry (`POST /api/hf/add`) downloads the
stand-in under the missing shard's name, so the set loads as gguf-split wrote it. A file used this way
is no longer listed as a model of its own. A listing with no incomplete set reads no header.

`role` here comes from the file NAME, because the listing reads no header: `projector` for a name
with `mmproj` in it, `adapter` for one with the word `lora`, `draft` for one starting `mtp-`, `dflash-` or
`draft-`, `model` otherwise. Names
are a convention and not the format, so this only orders the listing (what the names suggest are
models first, then the companion files) and lets a UI group them; `POST /api/hf/inspect` reads the
header and decides.

`400` with the code `not_a_repo` for text that is not a repository id or a URL on the site (a
name to search for, `POST /api/hf/search`); `502` when the listing could
not be fetched (the server runs the system `curl`, as for downloads; a repository that does not
exist or needs a token answers through it as `401`); `404` when the site answers with an error.

### `POST /api/hf/inspect`

Body `{"repo", "name": "<a model's name from the listing>", "token", "projector"}`. What the model is before
a byte of it is downloaded: its header, read through a range request (the first tens of
megabytes of each shard) and parsed by the planner's own model probe, set against this machine.

```json
{"repo": "...", "revision": "main", "name": "gemma-4-26B-A4B-it-Q4_0.gguf", "quant": "Q4_0",
 "bytes": 14618145824, "files": 1, "complete": true,
 "model": {"readable": true, "arch": "gemma4", "role": "model", "type": "model", "block_count": 30, "is_moe": true, "n_expert": 128, "n_expert_used": 8,
           "n_layer": 30, "n_moe_layer": 30, "n_embd": 2816, "dense_bytes": 1755954296, "resident_bytes": 1755954296,
           "expert_bytes": 12846366720, "token_cycle_bytes": 802897920, "largest_dense_tensor": 784334848,
           "has_mtp": false, "streamable": true, "refusal": ""},
 "machine": {"residency_budget": 5736517632, "budget_if_loaded": 5736517632, "loaded_model": "", "loaded_held": 0,
             "memory_total": 15919931392, "disk_free": 38495465472, "present_bytes": 0},
 "verdict": {"downloadable": true, "mode": "streams", "fit": "fits",
             "headline": "Fits here: the experts stream from flash",
             "disk": "needs 13940 MiB of disk; the models folder has 36712 MiB free",
             "memory": "the experts stream from flash and 1674 MiB stays resident, plus a cache of at least one token cycle (765 MiB); that fits in the 5470 MiB this process may hold, and the plan sizes the cache from the rest"}}
```

`model.resident_bytes` is what stays in memory while the experts stream: `dense_bytes` less the
tables the graph only reads a row at a time (an embedding table not tied to the head, and a
per-layer one, which on some models is most of the dense bytes), since the plan leaves them mapped;
the verdict weighs it, not `dense_bytes`. `model.readable` false means the header did not parse, and the rest of `model` is empty; a MoE
whose experts this engine does not stream carries the reason in `refusal` and `streamable` false.
`model.role` is what the file is for, by its header, as `GET /api/models` has it; `type` and
`block_count` are the header's `general.type` and `<arch>.block_count` it was read from. A file
that is not a model (a projector, a LoRA adapter, a draft head, or no language model at all) is
`verdict.mode` `not a model`, with a sentence saying what it is. A projector, an adapter and a draft
file (an MTP head or a draft model) may still be downloaded, for the models they were made for; for a
file that is no language model `downloadable` is false. Otherwise `verdict.mode` is `streams`, `plain mmap` or `not readable`, and `downloadable` is
false only when the disk cannot take what is still to download (`present_bytes` is what is
already there, complete).

`verdict.fit` is the answer as a code a UI colours by, and `verdict.headline` the server's line for
it, shown as the verdict's headline: `fits` (it streams and its resident floor fits what this process
may hold), `no_streaming` (a dense model,
or a MoE this build does not stream: it runs whole from the file), `will_not_fit` (its resident
floor is more than this process may hold), `no_disk` (the disk cannot take it), `companion` (a projector, a LoRA
adapter or a draft file: no model, but a file one uses), `not_a_model`,
`unknown` (the header did not parse, or it streams and the memory free here could not be read,
which the headline says). A UI keeps no threshold of its own; it shows the line and
colours by the code, and a code it does not know gets no colour.

`verdict.summary` and `verdict.tone` are the same answer for a person who is not choosing an
engine: one sentence with no engine term in it ("Runs here, whole in memory: the fastest answers.",
"Runs here. It is larger than the memory free now, so it reads the parts it needs from storage as
it answers.", "Too large for the memory free here now: it may not start, or answer very slowly.",
"Not enough free storage here to download it."), and the tone it is said in: `ok`, `warn`, `err`,
or `""` where nothing is claimed (the free memory could not be read, or the header did not parse).
A first run shows these two, maps the tone to a colour and nothing else, and keeps `headline` and
`memory` behind them for whoever asks how it was checked. The memory in question is what is free
when the check is made, so the same model can read differently an hour later.

The memory verdict answers "what happens if I load this", and a load unloads the model loaded now
first. `residency_budget` is what this process may hold as measured now, with that model still
resident; the verdict is set against `budget_if_loaded`, which adds back `loaded_held`, what the
plan the loaded model was loaded with charged in its memory ledger (no more than `memory_total`),
and the sentence names the model and how much of the figure it holds. A model loaded without a plan
has no such account (`loaded_held` 0): the figure stays the measured one, and the sentence says it
was measured with that model loaded. No second measurement is made for this. The two sentences are
the facts in words, for a UI to show as they are. `404` when the listing
has no such model, `502` when a header could not be fetched.

### `POST /api/hf/add`

Body `{"repo", "name", "token"}`. The model becomes a catalog entry, id
`hf:<repo>/<name>`, one file per shard with its resolve URL and, where the repository's listing
gives it, its LFS object id as `sha256` (the SHA-256 of the file), listed by `GET /api/models` with
`"added": true` and kept between runs (`added-models.json` beside the settings). `201` with
`{"id", "title", "quant", "bytes"}`; the download is then `POST /api/models/download` with that
id, or, on a host that downloads for itself, the entry's `files[].url`. Adding a model that was
already added is a `201` too, and replaces that entry (a repository's files change). `409` for a
split set with shards missing, or for an id the shipped catalog (`catalog/models.json`) already
has, which an addition never replaces.

### `DELETE /api/hf/entry/<id>`

Forgets an added entry, from a repository (`hf:`) or a link (`url:`). Files on disk stay. `404` for
an id that is not an added entry.

## Plan

### `GET /api/plan`

`{"available": false, "reason": "..."}` in a build without the hardware planner, and
`{"available": true, "error": "..."}` when there is nothing to plan (no model selected).
Otherwise the planner's proposal for the configured model on this machine. It runs the planner's
probes (a second or two of storage reads and a bandwidth run, never the intrusive memory probe)
without loading the model; `409` while a generation runs, since that would skew the measurement,
and while a model loads, since the probes run on the engine's one thread it holds.
Each compute device beyond the host is first asked in a process of its own (the server started
again with `--probe-device`), so a driver that ends the process it is used from marks the device
unusable instead of ending the server; `--no-isolated-probes` runs them in-process.
The storage is read every time here. An auto load instead takes what this server last measured on the
same model file, while the file's size and modification time are unchanged; a new server measures afresh.

```json
{"available": true, "model": "C:/models/Qwen3.6-35B-A3B-Q4_K_M.gguf",
 "machine": "16 cores, 3388 MiB available of 15182 MiB, 33 GiB/s on this model's matmul",
 "regime": "experts-stream", "streaming_declined": false, "decline_reason": "",
 "decisions": [{"knob": "cache-mb", "label": "Expert cache", "group": "set", "value": "703",
                "source": "derived", "brief": "703 MiB: what the cache earns most with, after the dense weights.",
                "reason": "..."}],
 "values": {"cache-mb": 703, "threads": 8}, "settled": ["threads", "cache-mb"],
 "args": ["--moe-stream", "--cache-mb", "703"],
 "not_applicable": [],
 "summary": {"sentence": "Experts stream from flash, with a 0.7 GiB cache.",
             "lanes": [{"phase": "prompt", "label": "Prompt", "on": ["CPU"]},
                       {"phase": "tokens", "label": "Tokens", "on": ["CPU"]}]},
 "predicted": {"s_per_token": 0.302, "cache_hit_pct": 38.0, "s_per_token_worst": 1.69},
 "memory": {"pools": [{"name": "host", "label": "This process", "cap_bytes": 3552575488,
                       "lockable_cap_bytes": 0, "held_bytes": 3322400768, "locked_bytes": 0,
                       "rows": [{"name": "dense", "label": "Dense", "bytes": 1932735283,
                                 "locked": false, "in_turn": false}]}]},
 "devices": [{"name": "CPU", "description": "...", "cpu": true, "own_memory": false, "memory_total": 0,
              "prompt_ratio": 1.0, "token_ratio": 1.0, "rate_text": "The reference",
              "uses": ["prompt", "tokens"], "status": "used", "badge": "Prompt and tokens",
              "why": "The host: every rate is measured against it."}],
 "devices_none": "build", "devices_none_text": "No other device: this build carries no backend for one.",
 "explain": "..."}
```

`source` is `measured | derived | policy | operator | unprobed`. Keys in `user_keys` come back as
`operator`: the planner never touches them. A decision's `brief` is one plain sentence for a
person (at most 120 characters, the number that decided it, no flag names; the `reason` where a
decision has none), and `reason` the full account `explain` prints, for a "why" a UI folds away.
`value_text` is `value` as a person reads it: a choice by its settings label ("pinned in memory"),
a size in GiB or MiB, a number with its unit, a planner word as words; `value` stays the raw one.
Its `label` is its knob's settings label from the parameter table, or, for a knob that is not a
parameter, the name of the note (`regime` is "Streaming mode", `storage-rate` "Storage speed",
`memory-ledger` "Memory use"; a topic the server does not know is titled from its key), so a UI
shows "label: brief". `group` is how a UI reads it: `set` (a parameter the plan decided from a
fact, whether or not the value changed), `kept` (a parameter it left: the caller's own, or one
nothing measured), `notes` (what is not a parameter: the regime, the placement, the ledger, and
each of the cost model's notes under its own topic - `storage-rate`, `cache-floor`,
`shared-memory`, ... - with its key number as `value`, or `-`; there is no `cost` knob any more).

The rest describes the plan for a person (`server/plan_view.h`), so a UI shows it without knowing
any device, system or knob. Every list is as long as the machine makes it, and every word a UI
shows is here: `label`, `badge`, `rate_text`, `why`, the sentences. A code beside a word
(`phase`, `uses`, `status`, `devices_none`) is for a UI to pick a colour by, never to word itself,
so a stage or a role the server adds reaches every UI with no UI change:

- `summary.sentence` is what the plan decided, in a sentence, in the regime's words (a plan that
  declines streaming because the model fits says so, and `decline_reason` keeps the planner's
  reason); `summary.lanes` which device names
  compute the prompt and the tokens (a device holding layers in memory of its own is on the
  tokens lane beside the host, and its `uses` and badge name `tokens` too; a device that shares the host's memory and runs the whole model, the
  plan's `shared-device` decision, is on both lanes alone). The prompt lane is the prefill device
  where one is armed; else that whole-model device; else the devices holding layers, where the run
  lets the backends take a wide graph's matmuls (`offloads_wide_matmuls`, the rule the session loads
  by); else the host.
- `predicted` is decode as the plan priced it, the figures `bmoe-cli --auto` prints after a run:
  `s_per_token`; `cache_hit_pct` where there is a cache, the hit rate the cost model credited the
  cache with (`Allocation::cache_hit_credited`), not the cache's share of the experts: read off
  the model's own hit curve when the server kept a routing record for that file (`routing/` in the
  data folder, one file per model; see `docs/hardware-planning.md`), else the prior in token cycles every model without a record
  starts from (`docs/measured-planning.md`); and
  `s_per_token_worst`, the same token with nothing resident and every byte read again, a bound
  beside the prediction and never divided into it. Each is absent when not predicted.
- `memory.pools` is the ledger the plan charged: the host's pool (`name` `host`; `cap_bytes`
  what the process may hold, `lockable_cap_bytes` what it may hold locked) with one row per thing
  held for the whole run, and one pool for each device with memory of its own that holds layers.
  The host pool's `lockable_cap_known` distinguishes a measured ceiling (including zero) from an
  unread one; when false, `lockable_cap_bytes` preserves an upper bound rather than a measured
  grant. `cache_lock_unverified` means cache pinning is a runtime request: that cache is not counted
  in `locked_bytes` or marked as a locked row. Neither field changes the ordinary process capacity.
  A row with `in_turn` is not held beside the expert cache but in its place while a prompt runs.
  A device pool with `estimated` is an even share of a sum the placement reports over several
  devices; with one device its figures are that device's own.
- `devices` is every device the plan saw, the host included: its rate against the host on a
  prompt-wide matmul (`prompt_ratio`, in words `rate_text`) and on one token (`token_ratio`), 0
  when unmeasured; `uses`, which of `prompt`, `tokens`, `layers` it does in this run; `status`,
  `used`, `unused`, `refused` (its results did not match the host's) or `unusable` (its probe did
  not come back); `badge`, the two in words; `why` in a sentence.
- `devices_none` says why there is no device beyond the host, when there is none: `build` (this
  build carries no backend that could offer a local one), `machine` (it carries one and this
  machine gave it no device) or `not_probed`; empty otherwise. `devices_none_text` is the same
  in words. A remote backend (RPC) and a library the host calls into (BLAS) are not counted as
  backends that could offer a device, so a build that carries only those reads `build`.

- `host` is the machine itself, for a screen that starts from it: `memory_total` (what the system
  reports usable), `memory_installed`, `holdable` (what a model may hold now: the host pool's ceiling),
  `cores`, `storage_mibs` (the storage's measured read rate, 0 unmeasured) and `text`, the start of
  the plan's reasoning in a sentence ("This computer has 16.0 GiB of memory; 8.6 GiB of it is free
  for a model now."). `memory_picture` and `storage_picture` are the pictures of the machine's
  own parts (below).
- `model_facts` is the model the plan is for, read from its header, with the facts its check gave
  before the download (`/api/hf/inspect`'s `model`): `file_bytes`, `arch`, `n_layer`, `n_moe_layer`,
  `dense_bytes`, `resident_bytes` (the dense bytes less the tables read a row at a time: what stays in
  memory while the experts stream), `expert_bytes`, `token_cycle_bytes`, `is_moe`, `n_expert`, `n_expert_used`, `n_params` (tensor
  elements, an MTP block left out) and `n_params_active` (those one token computes with: everything
  outside the routed experts and the embedding tables, plus the routed share of the experts).
- Each device also carries `backend` (the backend that drives it, as the engine names it) and `kind`,
  a code for a UI to draw it by: `cpu` (the host), `card` (memory of its own) or `shared` (it computes
  from the host's memory). `picture` is the picture it is shown with: `{"src", "alt", "credit",
  "source", "license"}`, `src` a path under the web UI's folder, credit and licence present for a
  photograph. The pictures are data, `catalog/devices.json` beside `models.json`: a row matches a
  device on its `kind`, a case-insensitive pattern on its description or name and a pattern on its
  backend, the first row that matches wins, and a row naming a kind alone is that kind's fallback.
  A picture for a new card is a row and a file, never a code change; a missing or broken table only
  leaves `picture` out. The shipped rows are drawings, one per kind (`cpu`, `card`, `shared`, the
  NPU by its backend, `memory`, `storage`), with no credit. A row may still name a photograph,
  which a UI then shows with its credit; one comes from Wikimedia Commons, and naming the file is
  the only hand work: `python3 scripts/device-photo.py "File:<name>" <out>.jpg --id <id> --alt "<text>"
  --kind <kind> --description '<pattern>' --before <row>` reads its author, licence and source page,
  refuses any licence but CC0, public domain, CC BY and CC BY-SA, strips the file's metadata, scales
  it to the photographs' width, and writes the row's credit and the line in `THIRD_PARTY_LICENSES`.
  Run again, it changes nothing; for a photo that already has its row, the title and name are enough.
  `--crop LEFT,TOP,RIGHT,BOTTOM` (fractions of the original) keeps the part the device fills; the row
  keeps it as `crop`, which the server does not read, and the next run uses it again.
- A memory row with `weights` holds the model's weights (the dense weights, the expert cache, a
  device's layers), so a UI can set what the run keeps in memory against the model's file.

`values` are the parameters the plan changes, read
through the parameter table; `settled` lists the keys a UI shows in the open: those in `values`, those
a decision sets or keeps, and those the person pinned, debug rows left out; `args` are the arguments that reproduce the plan, one per element
and unquoted, and empty when the plan declines streaming; `not_applicable` names anything the plan
decided that the table cannot hold (a tensor-placement pattern, say), so it is shown rather than
silently dropped.
Until the model's lossless knobs are measured on this machine, a plan's `values` include
`trial-threads` and `trial-overlap`: the first answer after the load decodes in alternating windows
to measure them (`docs/hardware-planning.md`), and the server keeps the verdict beside the model's
routing record under `routing/`. The next plan of that model reads it, its `threads` and `overlap`
decisions say `measured on this model`, and those two values are gone. Every load also keeps what
its decode cost there (compute per token, the thread count, the cache's hits at its budget); the
next plan of the same configuration prices `predicted` with it and says so in a `decode-cost` note
(`docs/measured-planning.md`, Step 5). The plan a loaded model runs is answered as it was made, so
the new figure shows on the next measurement or load.
With a model loaded that an auto load planned, `GET /api/plan` answers at once with that plan and
`"from_last_load": true`, without measuring, as long as nothing was measured after that load; once
the model has answered it also carries `measured`: what its last complete turn measured for decode
(`s_per_token`, `cache_hit_pct` over that turn's decode alone, -1 without a cache, and `tokens`), to
set beside `predicted`; a cancelled turn does not count. Beside it, `speed_check` says the
comparison in words, so every UI shows the same thing without working it out:
`{"badge": "+26%", "against": "against the 3.3 expected", "tone": "ok"}` while measured and expected
are within 2x of each other, and a ratio once they are further apart either way
(`{"badge": "84x", "against": "the 0.020 expected", ...}`, where a percentage would read +8314%).
`tone` is `ok` when the turn met or beat the plan and `warn` when not, a code that only picks the
badge's colour; the expected rate keeps two significant digits below 0.1 tok/s, so it never reads
0.0. `speed_check` comes only with the plan the model runs (`from_last_load`) and only when both
figures are there; the numbers stay in `predicted` and `measured`. `GET /api/plan?cached=1` never measures:
it answers the last plan this server holds (the last measurement, else the last load's) with
`"cached": true`, or `{"available": true, "none": true}` when it holds none, so a screen can open on
it at no cost; with a model loaded and that plan measured for it by hand after the load, the plan
the person saw last is what Apply applies, so it is the one answered, with `measured` beside it
too (the figures are the running model's, under the load's settings, so a UI shows them without
comparing them to this plan's prediction). `GET /api/plan?measure=1` measures again regardless; a
plan computed while a model is loaded carries a `warning`, because that model's memory reads as
taken and the plan is sized for a smaller machine. Auto mode avoids this by planning with nothing
loaded.

### `POST /api/plan/try`

Body `{"values": {"<key>": <value>, ...}}`: one or more parameters as a person would set them, `null`
to give a key back to the plan. The planner's rules run again on the facts the last plan measured,
with those keys pinned, and the answer is the plan they make: the body of `GET /api/plan`, plus
`tried` (the values asked) and `effects`, what changes against the plan they were tried on, in
words. Nothing is measured, nothing is stored and the settings are not touched: a UI keeps a value
with `PUT /api/config`. Every effect is `{"code", "tone", "text"}`; `code` is `speed` (with
`before` and `after`, tokens a second as each plan prices them; no `after`, and a text that says so,
where the price does not read the change), `memory` (what the tried plan holds
against what is free, and any device it overfills), `quality` (a setting that changes the answers,
the parameter table's `lossy`) or `moved` (with `moved`: `[{"knob", "label", "before", "after"}]`,
the settings the rules took again to fit the change). `tone` (`ok`, `warn`, `err`) only picks a
colour. The plan it is tried against is the one the loaded model runs, else the last one measured
for the model the settings name: `409` (`code: "no_plan"`) when there is none, `409` while a plan
is measured, `400` (`code: "invalid_value"`) for a key the table does not have or a value it
refuses.

### `GET /api/runs`

The runs this server started, newest first, the last 24: `{"runs": [{"id", "model", "started", "auto",
"sentence", "regime", "predicted_tok_s", "priced_tok_s", "measured_tok_s", "tokens", "cache_hit_pct",
"changed", "non_default", "current", "loadable"}]}`. They are kept in the data folder (`runs.json`), so the
list outlives a restart of the
engine: written when a run begins, once when it first has an answer of 32 tokens or more, and when it
ends (the model unloaded or replaced, shutdown) if it measured more since; a few writes a run, never a
turn's. The list always reads the latest answer.
`id` is what `POST /api/runs/load` takes, `current` whether it is the run the loaded model is, `loadable`
whether its model's file is still there. `model` is the file's name, `started` a Unix time, `auto` whether the load was planned,
`sentence` and `predicted_tok_s` the plan's (absent for a run with no plan), `priced_tok_s` and
`regime` what the model list priced the model at (`POST /api/models/inspect`'s estimate, the base
of its calibration), `measured_tok_s` and
`tokens` the last complete answer's decode (0 until one), `cache_hit_pct` that answer's (absent until
measured), and `changed` the person's own settings for that load (`[{"key", "label", "value_text"}]`).
`non_default` is every setting the model opened with that is not the server's default, and every one a
person set: `[{"key", "label", "group", "group_label", "value_text", "default_text", "source"}]`, `source`
one of `user` (set by the person), `plan`, `launch` (a flag the server was started with) and `auto` (the
server's own rules for the load); absent from a run an older server kept. A setting that is a file is shown
by its name, never its folder. The model's path, the settings and the plan a run
loads again with are kept by the server and never listed.

### `POST /api/runs/load`

Loads a run again as it was, measuring nothing: `{"id": "..."}` from `GET /api/runs`. The person's
settings go back to the ones the run had (those set since are dropped; what the server was launched with
stays the launch's), and the plan the run opened on is applied as made, whatever `auto_plan` says, with
the same plan layer and records a planned load writes. A run of this server's life opens on its plan
whole (the side it names and the experts it warms its device cache with); one read back after a restart
opens on the plan's values and decisions, without the facts it was made from: it is the plan
`GET /api/plan` shows, the model list goes on pricing from the machine this server last measured (none
before a first measurement), and a change to the plan waits for a measurement. A run with no plan opens on its settings alone. A run asked for while a load or
a measurement is under way is refused before any setting changes. Returns `202`
with `/api/info` once the load is under way; `404` for an unknown id, `409` when the model's file is
gone, `403` (`outside_models_dir`) for a client on the network and a model outside the listed folders,
`400` when the server was launched with another model or the load cannot start, and `400` with code
`stopped` for a load stopped meanwhile.

### `POST /api/plan/apply`

Applies the current plan's `values` to the config without adding them to `user_keys`, and records
the decisions so `GET /api/config` returns them under `plan`. Returns the config object. A plan is
made from the configuration without the plan layer (defaults, launch flags, the person's values),
so its `values` are complete on their own and replace the previous plan whole.

With a body `{"load": true}` it also puts the plan to use, and the server decides whether that needs
a load: the plan's model is loaded when no model or another model is open, or reloaded when a value
taken only at load moved (the config's `reload_required`). The answer then comes after the load, as
`POST /api/load`'s does, and a load stopped meanwhile answers `400` with code `stopped` (the plan
is applied all the same). Without a body, or with `load` false, nothing is loaded. Every client
asks for `load`, so this rule is written once, here.

The plan layer belongs to the model it was made for. Its values are placement for that one file on
this machine: layer counts, tensor overrides, a device split, a cache budget. While the settings
name another model, the layer is left out of the config and `plan` is `null`, with Auto on or off.
Returning to the plan's model brings the layer back. A load whose plan fails drops the layer, so no
earlier plan opens in its place.

## Metrics records and the engine log

What the server keeps of its runs for a person to read. Every UI shows the same: the web and desktop
UI in Settings → Metrics, the phone apps on their Metrics screen.

### `GET /api/metrics/records`

`{"recording": bool, "records": [{"name", "bytes", "modified", "current"}]}`, newest first.
`modified` is unix seconds; `current` marks the record being written now. A record is one CSV per
model loaded, written while recording is on: it starts when a model becomes ready (or when
recording is turned on with one ready) and ends when the model stops being ready. Kept in
`metrics/` in the data folder, named `bmoe-YYYYMMDD-HHMMSS.csv` by its start time. The shape is the
one the phone apps wrote before the server did, read by the same parsers
([telemetry.md](telemetry.md#server-records)): a first line
`# bmoe_metrics v=server engine=<version> model=<file> arch=… n_ctx=… n_expert_used=… streaming=0|1
compute_threads=… busy_threads=…`, a second line with every configuration value (`# key=value`, the
parameter's key with `_` for `-`), the column header, one row per token with the
[`token` event](#get-apievents)'s columns and `turn`, and a `# summary turn=… tokens=… tok/s=…
prefill_s=… n_prompt=… n_past=… cache_hit_pct=… read_mib=… majflt_tok=… cpu_s_tok=…` line per answer
(` cancelled=1` when it was stopped).

### `POST /api/metrics/recording`

`{"on": bool}` turns recording on or off and keeps the choice in the data folder
(`metrics.json`). Off by default: a record is a write to storage per token. Answers
`{"recording": bool}`.

### `GET /api/metrics/records/<name>`

The record, `text/csv`, as an attachment. The rows of the current record written so far are
included. `404` for a name the server did not give a record: a name never reaches outside the
records folder.

### `DELETE /api/metrics/records/<name>`

Deletes the record (the current one is ended first). `{"ok": true}`, or `404`.

### `GET /api/log`

`{"lines": [string]}`: the last lines the engine logged (`?lines=N`, default 400, at most 4000),
oldest first, as its stderr has them (`bmoe: …`). Kept in memory for the server's life, the last
4000, so a long-running server writes nothing for it. The same lines arrive live as
[`log` events](#get-apievents).

### `GET /api/log/text`

The same lines (all that are kept) as `text/plain`, an attachment named `bmoe-engine.log`, for a
report.

## Backend packs and updates

The desktop app's side of the release ([desktop-app.md](desktop-app.md)): the signed feed, read
when a person asks and never otherwise, backend packs installed into `<data>/backends/<id>/`, and
the installer of a newer release. Every route here answers a local client only (`403`,
`code: "local_only"` from the network). A build that carries no feed key answers `503` with
`code: "no_feed_key"` where it would read the feed. `--feed-url URL` (https) reads the feed from
elsewhere, for testing.

### `GET /api/backends`

`{version, registered, graphics, target, feed, packs, installed, restart_required, feed_error?}`.
`version` is this engine's release. `registered`
is every backend that registered at start (`CPU`, `MTL`, `Vulkan`, ...); `graphics` the local
graphics cards they offer, discrete or integrated, `{backend, description}` with the device's own
description, read from each device's type and never from a backend's name (a remote backend's
devices are not local, and the processor's are not graphics); `target` the build's
(`macos-arm64`, ...); `feed` `{version, published}` of the verified feed known, or `null`. `packs`
is that feed's packs for this target: `{id, title, size, applies, installed, installed_version,
current, loads}`, `applies` when one of the pack's driver libraries loads here, `current` when the
installed copy is this feed's file, `loads` when the installed copy is of this engine's release, so
the engine uses it (`installed` alone is true for a copy another release left, which it does not). `installed` lists every pack on disk (`{id, version, offered,
loaded}`): `loaded` is false for a pack another release left, which the engine does not load, since a
backend module is built against one llama.cpp; installing it again replaces it. An install is
refused (`409`, `code: "version_mismatch"`) while the feed's packs are a newer release's than the
server: the update comes first.
`restart_required` is true once a pack was installed since the server started. With `?refresh=1`
the feed is read from the network first; a feed that cannot be read or does not verify is said in
`feed_error`, and the rest of the answer stands. Without it, the feed kept from the last read
answers (checked again), or none.

### `POST /api/backends/<id>/install`

Body `{}` or `{"force": true}` (install a pack that does not apply here). Downloads the pack of the
last feed read, checks its size and SHA-256, lists the archive with the system's `tar` and refuses
it if an entry would leave the folder (an absolute path, a drive, a backslash, `..`, a hard link, a
device, an entry under a link), unpacks it into a staging folder, checks the files again (every link
points inside), and moves it to `<data>/backends/<id>/` with a `pack.json` marker. The answer comes
when it is done: `200` with `{ok, id, restart_required: true}`; progress meanwhile as `backend`
events. `409` with `no_feed` (no feed read yet), `not_applicable` (no driver library loads; `force`
overrides), `busy` (another download runs); `404` `not_found` (no such pack for this target); `502`
`failed` with the reason when the download, the checks or the unpacking fail, in which case nothing
is installed. The engine loads the pack at the next start of the server.

### `GET /api/update`

Reads the feed and answers `{current, latest, available, notes, published, target, installer}`:
`available` when the feed's version is newer than this server's, `installer` this target's
`{url, sha256, size, file}`, or `null` where the feed carries none (a phone: its app ships beside
the feed on the release, and the app sends the person to `notes` for it). `502` `feed` when the feed cannot be read
or does not verify.

### `POST /api/update/download`

Downloads the installer of the feed last read into `<data>/updates/`, checks its size and SHA-256,
and answers once it is there: `200` with `{ok, version, path}`; progress as `update` events. The
desktop app runs `path` (`bmoeDesktop.applyUpdate`), which accepts nothing outside that folder.
`409` with `no_feed`, `up_to_date` or `no_installer` (the feed has none for this target), or `busy`; `502` `failed` when it does not arrive whole.
