# The agent

The server runs an agent: a conversation that can work in a folder of this computer, read and change
its files, run commands, use the tools of MCP servers a person configures, follow skills, and run on
a schedule. It is part of `bmoe-server`, like everything else an application needs
([application-framework.md](application-framework.md)), so the web UI and the desktop app get the
same agent through the same API, and an agent run does not depend on a UI staying open. The phone
apps start their server as plain chat ("On a phone"). A conversation may also be worked by another
coding agent the computer has, over the Agent Client Protocol ("Other agents").

This page is the contract: the concepts, the routes, the events, and the rules the server enforces.
The HTTP details, with every error, sit in [server-api.md](server-api.md#agent). The code is
`server/agent*.{h,cpp}` (the run loop, tools, skills, schedule, store, routes, other agents),
`server/json_rpc.*` (the wire of ACP and MCP), `server/mcp.*`, `server/provider_protocol.*` and
`server/connect.*`; `tests/agent_test.cpp` drives the loop with a scripted session and checks every
rule below without a model.

The built-in agent follows llama.cpp's agent design on purpose: the same tool names, parameters and
result shapes as llama.cpp's server tools, MCP servers configured the same way, a short system
prompt and a project's `AGENTS.md`. A model used to one works with the other.

## Concepts

- **Conversation.** Held by the server (`<data>/agent/conversations/<id>.json`, written whole to a
  temporary file and renamed, so a crash leaves the previous version), because a run can outlive
  the page that started it: a scheduled task has no page at all, and an approval can wait for a
  person who closed the tab. A conversation has a title, an optional workspace, an optional system prompt of the person's, a mode, a model
  route, an agent (`builtin`, or another coding agent: see "Other agents") and a list of items. Plain chat in the web UI is a conversation with no workspace, and it is sent as plain chat: the
  person's messages alone, with no system prompt and no tools (see "The run"). A
  conversation that was running when the server stopped reads `idle` on the next start, with a
  notice saying its run ended there.
- **Workspace.** A folder a person added (`<data>/agent/workspaces.json`): `id`, `name`, `path`
  (absolute, made canonical when added; the same folder added twice is the same workspace). It can
  be any folder the server's user can read, an app's own storage included: nothing assumes a home
  folder. File tools resolve every path inside it and refuse anything that leaves it, after
  resolving `..` and symbolic links; a dangling link is refused too, since writing through it would
  create its target wherever it points. A conversation without a workspace has no file or command
  tools. Forgetting a workspace touches no file; its conversations keep their items and lose their
  tools.
- **Mode.** What the agent may do without asking:

  | Mode | Reads | Changes files, runs commands, calls an MCP tool |
  |---|---|---|
  | `ask` (default) | yes | asks first: one approval card, nothing has run when it appears |
  | `read_only` | yes | refused, the model reads why (an MCP tool is not offered) |
  | `full` | yes | yes |

  A command counts as a change unless the server can tell it only reads: every stage of a pipeline
  is a program on a short list (`ls`, `cat`, `head`, `tail`, `wc`, `grep`, `rg`, `find`, ...) with
  no option that writes or runs something (`find -exec`/`-delete`, `sort -o` or `--compress-program`
  and their abbreviations, `rg --pre`, ...) and no argument that may lead out
  of the workspace (absolute, `~`, `..`, a drive), and the line has no redirection, substitution,
  separator or background job. Anything it cannot tell asks, so a read that skips the question
  stays inside the folder the file tools are confined to. `git` always
  asks: a repository's own configuration can make even `git status` run a program (`core.fsmonitor`,
  a clean filter, `diff.external`), and the folder may have come from anyone. An edit's
  approval card carries the diff the edit will make, computed before the card is shown; after a
  yes the edit is computed again, so a file that changed meanwhile is never overwritten blind.
  The mode may change while a run waits (a person can switch to `full` with a card open); the next
  tool call reads the new one.
- **Model route.** `local` (the loaded model) or `<provider id>/<model>` for a saved provider
  ([Providers](#providers)).
- **Item.** One entry of a conversation, upserted by `id`:

  | `kind` | fields |
  |---|---|
  | `user` | `text` |
  | `assistant` | `text`, `reasoning`, `streaming`, `tool_calls` (`[{id, name, arguments}]`, when the round called tools) |
  | `tool` | `tool`, `title` (plain words: "Read src/main.cpp"), `args` (object), `state` (`composing`, `running`, `waiting`, `done`, `denied`, `error`), `bytes` (while composing: how much of the call's arguments the model has written), `result` (text, capped), `diff` (unified, for edits), `file` (workspace-relative path the tool produced or changed, for the preview), `call_id`, `shortened` (true once the context ran short: the model then reads a few lines of `result`, the person still the whole), `mcp` (the server, for an MCP server's tool) |
  | `notice` | `text`, `level` (`info`, `warn`, `error`): why something did not happen, in plain words |

## The run

A message starts a run on a thread of the server: one run per conversation (a second message while
one runs is `409 busy`), and its rounds line up behind the engine's turn line like any chat turn.
A round sends the conversation as it stands: a system prompt naming the workspace (the working
directory), the platform, the date, the mode and the switched-on skills' names and descriptions,
then the items as messages, and only the tools the conversation may use. The prompt is kept short
(under 4,000 characters, about 1,000 tokens, the tool definitions apart; `tests/agent_test.cpp`
prints its size): every token of it is prefilled for every new conversation. When the workspace has
an `AGENTS.md` at its root, the convention coding agents share for a project's own instructions,
its first 8 KiB are appended to it. What the model writes streams as `delta` events; a call
it is writing is its tool's card from the first piece of its arguments, in state `composing`,
its title following the arguments as far as they go ("Write page.html") and `bytes` the size
written so far, updated with the tokens that grow it as the answer's text is: a call can take a
local model minutes to write, and the person sees what it is. The arguments themselves stream on
the card as `delta` events (`arguments`, what each token adds), and the UI shows the newest lines
of the value being written: a page appears line by line instead of as a growing size. A client
that joins mid-call sees the arguments from where it joined. The card is the same whatever the
tool (built-in or MCP) or the route (local model or provider), since it reads only the call. When
the round ends the same card, by its `id`, runs the call; a card whose call will not run (the run
stopped, the answer ended first) ends `denied` or `error` with why, live only, since the stored
conversation keeps what a round decided. Its tool calls run under the mode, their results are appended, and the next round asks again, until an
answer that calls no tool. After the setting Agent rounds before asking (`agent-rounds`, 30 by
default, 0 never asks) the run pauses on a card, a `tool` item with `tool: "keep_going"` in state
`waiting`, answered like any approval: yes runs as many rounds again in the same run, so the
context it built is reused rather than read again, which on a machine without a GPU can take hours
(#947); no stops it with a notice, and another message lets it go on. The card is no call and no
model sees it. A scheduled task has nobody to ask, so it stops at the limit with a warning. The same call failing the same way three times in a row also stops the run,
with a notice: a small model that repeats a refused call would otherwise spend every round on it.
So does the same call, name and arguments alike, asked a fifth time in one message, whatever it
answered: a loop that alternates a call that works with one that fails never fails twice in a row.
A conversation that can reach no folder (none chosen, or a request from beyond loopback, which the
file tools refuse) sends no system prompt and no tools at all, as llama.cpp's own web UI sends none
until the person adds them: an agent prompt there would only spend prefill and the model's thinking
on tools it cannot use, and bend every answer into a report of work done. The system prompt is the same for every round of a message and the
conversation is only appended to, so the engine reuses the prompt its KV cache already holds.

A conversation may also carry the person's own system prompt (`system`, up to 8 KiB), as a
conversation in llama.cpp's web UI does: set when it is made or with a PATCH, never while it runs (a
run's rounds share one prompt). Without a folder it is the whole system prompt; with one it follows
the agent's lines and the workspace's `AGENTS.md`, so it reads as the latest word. A new
conversation starts without one. Nothing the model reads before the conversation is hidden: `GET
/api/conversations/<id>/system` answers it exactly as the next message sends it, with the person's
part apart and what it takes of the context, and every UI shows it beside the field that edits the
person's part (#625). A client of the chat endpoints sends its own as a `system` message, as before.

When the built-in local chat without a workspace fills the context, it leaves out the oldest
complete user turns, keeping the system prompt and the most recent turn. A notice says how many
messages the model no longer sees. They remain visible; editing an old message branches from the
transcript as it stood there. Loading a larger context tries the full transcript again; another
trim is needed only if it still does not fit. The engine aims to leave half the context free,
but keeps even a larger latest turn if it fits. Images go with their turns. Only the retained prompt is prefilled,
from scratch; an answer already in flight still stops at its token limit. If the system prompt and
latest turn alone do not fit, the run says so instead of dropping either.

For a workspace agent whose request no longer fits (the engine refuses it with `context_full`), the oldest
long tool result is marked `shortened` and the round is asked again, one result at a time; a notice
says it once. The person's messages are never dropped: when every result is short and it still does
not fit, the run ends with an error notice that says to start a new conversation or load the model
with a larger context.

A stop raises the run's stop: a waiting approval ends at once as denied, a command's whole process
group is killed, an MCP call ends its server's program (started again by the next call), and a
provider's stream ends at its next piece. For a local-model round, the stop reaches the session
that owns that turn independently of the token callback: the image encoder and prompt prefill
can observe cancellation at the engine's cancellation points before the first generated token.
A round still waiting for the engine withdraws only its own place; stopping it does not cancel
another client's running turn. The engine borrows the run's atomic flag only for that generation,
so resetting its own cancel latch cannot lose the stop, and the flag cannot spill into a later turn.

`POST .../stop` requests the stop and waits up to 30 s for the run to finish. Its `stopped` field
says whether there was a run to stop (`false`: none ran); it is not a completion acknowledgement
if that wait expires. The conversation's state and events say when the run has actually ended.

No model loaded is not a refused message: the message is kept, and the run ends at once with an
error notice ("No model is loaded ...") and the conversation in state `error`. Sending it again
(`edit` with the same item) retries.

## Tools

The names, parameters and results are llama.cpp's server tools' (its `tools/server/server-tools.cpp`),
with every path the workspace's:

| Tool | Parameters | What it does | Needs |
|---|---|---|---|
| `read_file` | `path`, `start_line`, `end_line`, `append_loc` | a text file, or a line range of it, each line `N→` numbered with `append_loc` (files up to 8 MiB; past the result cap it says the line to read on from) | workspace |
| `file_glob_search` | `path`, `include`, `exclude`, `type` (`file`, `dir`, `all`), `max_depth`, `limit` | the entries under a folder that match a glob, relative to it, with the total (at most 100) | workspace |
| `grep_search` | `path`, `pattern`, `include`, `exclude`, `return_line_numbers`, `literal`, `ignore_case`, `context_lines` | the lines matching a regular expression (or a literal) in a file or under a folder, as `path:line:text` (at most 100; files over 2 MiB are not searched) | workspace |
| `get_info` | none | `{os, cwd}`: the platform and the workspace as the working directory | workspace |
| `write_file` | `path`, `content` | create or replace a file, its folders created; answers with the effect (created or replaced, lines, bytes, and for a replaced file how many lines the changed span had and has), not the content, which the model wrote itself | workspace, a change |
| `edit_file` | `path`, `edits: [{old_text, new_text}]` | exact replacements, each `old_text` found once in the original, none overlapping, applied at once; answers with the diff, whose surrounding lines show where each edit landed | workspace, a change |
| `exec_shell_command` | `command`, `timeout` (default 10 s, at most 120), `max_output_size` (at most 12 KiB) | a command in the workspace (`/bin/sh -c`, `cmd /c` on Windows), stdout and stderr together, then `[exit code: N]` | workspace, a change, a platform that may start a process |
| `use_skill` | `name` | a skill's instructions | a skill that is switched on |
| `<server>_<tool>` | the server's own | an MCP server's tool ("MCP servers") | workspace, a change |

A glob's `*` and `?` stay inside one name, `**` crosses folders; an `include` or `exclude` with no
`/` matches an entry's name at any depth, one with a `/` the path relative to the folder searched.
The walks list `.git`, `node_modules`, `.venv`, `build`, `dist` and the like but do not enter them.
Unlike llama.cpp's, the tools do not consult `.gitignore` (asking git runs the repository's own
configuration: see "Mode") and `edit_file` matches exactly, with no whitespace-tolerant fallback.

A call whose arguments are not a JSON object (a model stopped in the middle of one, by its context
or a token limit, leaves a string cut short) is refused with the parser's reason and what to do,
like any other failed call; the record keeps the arguments as written, and the model is shown an
empty object in their place from then on, since a chat template that parsed the original would
reject the conversation at every turn after.

Which tools a conversation is offered follows from its workspace, its mode, the platform and where
the message came from: a tool that could only be refused is not declared (`write_file`,
`edit_file` and the MCP tools in `read_only`; `exec_shell_command` where no process may start). A
result the model reads is capped at 12 KiB. Every limit is a named constant in `server/agent.h`,
`server/agent_tools.h` and `server/mcp.h`.

## MCP servers

The agent can use the tools of [Model Context Protocol](https://modelcontextprotocol.io) servers, the
way llama.cpp's server does: a config file in the common `mcpServers` format,

```json
{"mcpServers": {"docs": {"command": "npx", "args": ["-y", "some-mcp-server"], "env": {"KEY": "value"}}}}
```

at `<data>/mcp.json`, or wherever `--mcp-servers-config PATH` names (an entry may also give `cwd`
and `timeout_ms`, the time one call may take, 30 s by default). Only stdio servers are started; an
entry with a `url` is left out with a warning. Each server is a program started the first time its
tools are wanted (a round that offers them, or `GET /api/agent`), with `initialize` (protocol
`2024-11-05`), `notifications/initialized` and `tools/list`, and kept for the server's life in a
process group of its own (`platform::LineProcess`), ended when the server stops. One that does not
start within 10 s, or fails its handshake, is left out until the server restarts; one that ends
later (a stop, a time limit) is started again by the next call. Its tools reach the model beside the
built-in ones as `<server>_<tool>`, with the server's descriptions and input schemas; a name already
taken (a built-in tool's, or another server's) is left out. A call is `tools/call` with the model's
arguments; the text parts of its `content` are the result, an `isError` result an error.

What an MCP tool does is the server's, unknown here, so it is treated as a change: offered only in a
conversation with a workspace, never to a request from the network, not in `read_only`, an approval
card in `ask` (showing the arguments), run at once in `full`. A web search or a web page read is an
MCP server's job too: the agent has no web tool of its own.

## Skills

A skill is a folder with a `SKILL.md`: front matter with a kebab-case `name` and a `description`
(an optional `title`), then the instructions. They come from three places: the ones the release
ships (`skills/` beside the executable, or `--skills-dir`), the ones a person writes in the app
(`<data>/skills/`), and a workspace's own (`<workspace>/.bmoe/skills/`); a later one replaces an
earlier one of the same name. A file that does not parse, or whose name is not its folder's, is
skipped and the others are listed. Every skill is on until switched off
(`<data>/agent/skills.json` holds the switches). The agent sees every switched-on skill's name and
description, and reads the instructions with `use_skill` when it needs them. The release ships
`review-change`, `write-tests`, `summarize-document` and `explain-codebase`.

## Tasks

A task is a prompt that runs as a conversation on a schedule, in a workspace or none, in
`read_only` mode unless the person picked another. The schedule is local time: `once` at
`"YYYY-MM-DDTHH:MM"`, `interval` every `every_minutes` (at least 5) from the last run (or from `at`
for the first), `daily` at `"HH:MM"`, `weekly` at `"HH:MM"` on `weekdays` (0 = Sunday .. 6 =
Saturday, as a JavaScript `Date` counts them). A time that passed while the server was not running
runs once when it is next seen. Nobody is at the screen: an approval is answered "no" at once, the
model reads that it was not done, and a notice counts what was refused. Every run leaves its
conversation (its `task` field names the task), so the result can be opened like any other; a
`once` task switches itself off after its run. The scheduler is the server's, and runs while the
server runs.

## Providers

A saved connection to an OpenAI-compatible chat service: `id` (made from the name when it is
added), `name`, `base_url`, `models`, and a key that is written once and never read back
(`<data>/credentials.json`, created readable by this user only before the key is written; never
in a listing, a log or a command line: curl reads it from a file only this process writes). A
conversation on a provider's route sends its messages to `<base_url>/chat/completions` with
streaming and the tools as OpenAI tools, and nothing else leaves the computer. `http` is accepted
for a provider on this machine or the local network.

## Connecting other apps

One button per coding agent: **Connect** points the agent at this server, **Disconnect** gives its
settings back as they were. The agents and apps are data, `catalog/clients.json` (beside the model
catalog): Claude Code, Codex CLI, OpenCode, Pi, Oh My Pi, Cline, Hermes Agent and OpenClaw, and
apps set up by hand (an OpenAI client library, Open WebUI). A new agent is a catalog entry, not code.

**What Connect writes.** Each agent entry names its settings files and, in each, the keys Connect
owns (`set`): the provider pointing at this server, the model, its context and the most an answer
asks for, whether it reads images and reasons. Connect changes those keys in place and nothing else
(`server/config_edit`): comments, order and every other key stay as the person wrote them, in
JSON (with comments, trailing commas and JSON5's bare keys), TOML (top-level keys and whole tables)
and YAML (block mappings, and mappings in braces, of the whole file or of one key, where the new key is
written inside them). A file it cannot read is refused with the reason and not touched; a
change to several files is all or none. The first Connect keeps a copy of each file it changes
(`<file>.bmoe-backup-<UTC time>`).

**Never the agent's default.** Connect adds this server beside what the agent already uses and
never makes it the agent's default: the person's other sessions, on a cloud account or another
server, keep their model. Where an agent reads a settings file of its own, Connect writes one
(Claude Code's `~/.claude/bmoe.json`, read with `claude --settings`; a Codex profile,
`~/.codex/bmoe.config.toml`, read with `codex -p bmoe`; an OpenClaw profile under `~/.openclaw-bmoe`);
elsewhere it adds a provider, `bmoe`, and nothing that picks it. Each entry's `start` is the
command that uses this server, shown on the page once connected: `{{file}}` in it is the first file
Connect writes, as a path on this computer, and the model it names is `local`, a fixed id, since the
server answers with whatever model it has loaded, so the command stays right across loads.

**What Disconnect gives back.** What each key held before is kept in the server's own record,
`<data>/connections.json`. Disconnect puts that back, removes what Connect added (the levels it
made too, and a file it created) and leaves a key the person changed since as they set it: theirs,
reported in `kept`. Connect then Disconnect gives back each file byte for byte
(`tests/agent_test.cpp` checks it for every agent in the catalog).

**The model follows the load.** When a model finishes loading, every connected agent whose keys
still hold what Connect wrote is written again for that model and its context, so an agent never
asks for a model the server no longer serves. An agent the person changed by hand is left alone.
The server answers every request with the model it has loaded, whatever model name it is sent.

**Keys and logins.** The server's API key is never written into a file or shown in a snippet. An
agent that can read it from its environment is set up to read `BMOE_API_KEY` (the catalog's
`key_env`), and the list says so; one that cannot gets `needs_key`, and the person adds the key to
its settings. A setting that would replace the agent's own sign-in (Claude Code with an account) is
not written while that sign-in is there (`when: no_login`), and the result says so (`skipped`).

**From another device.** Connect changes files on the computer that runs the server, so it answers
only there (a loopback client, with a home folder: a phone has none). Any other client gets the
same list as settings to type by hand: each `snippet` already carries the server's address as
that client reached it (the request's `Host`), so a laptop on the network copies settings that
work from the laptop. An agent's snippet is made from the same catalog keys Connect writes (each
file, under a comment naming where it goes, then the command that starts it), so the two cannot
disagree; only an app without files (an SDK, a web UI) has a snippet written in the catalog. `network` says whether other devices can reach the server at all.

**From a terminal.** `bmoe-server connect` lists the agents and their state, `bmoe-server connect
<id>` connects one and `bmoe-server connect <id> --off` disconnects it, through the running server
on this computer (`--server URL`, or `--port-file FILE` for a server started with `--port-file`
that may have moved off its port; `--api-key-file FILE` when it has a key): a server with no screen
is set up over SSH the same way.

## Other agents

On a computer that runs programs, a conversation with a workspace may be worked by another coding
agent instead of the built-in one: OpenCode, Claude Code, Codex or Pi, whichever is installed. The
built-in agent stays the default; the other is chosen before the first message (`agent` on
`POST /api/conversations`; a `PATCH` that changes it on a conversation with items is `409`, since
the other agent would not know what was said). `GET /api/agent` lists them with whether each is
installed (`available`, and the programs `missing`), so the UI offers only what runs.

They are spoken to over the [Agent Client Protocol](https://agentclientprotocol.com) (ACP):
JSON-RPC 2.0, one message a line, on the program's stdin and stdout (`server/json_rpc.*`).
How each one starts is data, not code: the `acp` entry of its row in `catalog/clients.json`
(`command` and the programs it `needs` on PATH), pinned to the version the ACP registry lists.
OpenCode speaks ACP itself (`opencode acp`); Claude Code, Codex and Pi run through their published
adapters with `npx`. The program runs in the workspace, in a process group of its own (a job on
Windows) that ends with it (`platform::LineProcess`), one per conversation, kept between its
messages and ended when the conversation is deleted or the server stops.

What it does reaches the conversation as the built-in agent's would (`server/agent_external.cpp`):

- Its text and reasoning are `assistant` items, streamed as `delta` events; each tool call is a
  `tool` item, its `tool` the protocol's kind (`read`, `edit`, `execute`, `fetch`, ...), its
  result the text it reports, its diff shown when it carries one.
- A permission it asks for is the conversation's mode's to answer: `full` allows it, `read_only`
  declines it, `ask` puts it in front of the person as an approval card (with the diff, when the
  agent sent one) and waits. A stop is `session/cancel`; an agent that has not answered ten seconds
  later is ended.
- It reads and writes files through the server (`fs/read_text_file`, `fs/write_text_file`), which
  serves them inside the workspace only, with the same path confinement as the built-in tools; a
  read-only conversation takes no write. It gets no terminal from the server: a command it runs, it
  runs itself, under the permission it asked for.
- The session id is kept with the conversation (`acp_session`); an agent started again (the server
  restarted) resumes it with `session/load` where it can, and says so with a notice where it cannot.
  An `edit` of an earlier message is `409`: another agent's session cannot be rewritten.

The model is the agent's own business: each is set up with Connect (below) to use this server, or
uses its own account. Such a conversation reaches this computer, so it answers to a local client
only (see below).

## Who may use it

Everything that reaches this computer's files, processes or secrets answers only to a client whose
connection comes from loopback, whatever the server's `--host` and whatever key it sends: adding or
removing a workspace (and listing them, or the skills, tasks, providers and clients: a workspace
names a folder here, the rest carries this computer's text and settings; the clients to connect
are listed anywhere, as settings to type by hand), a message (or an edit) in
a conversation that has a workspace or a provider
route, a workspace file's preview, an approval, writing a skill or switching one, saving a
provider, connecting or disconnecting an agent, and creating, changing or running a task. A conversation
with a workspace or a provider route is this computer's alone: from the network it is not listed,
cannot be read, changed, deleted or stopped, and its events (`conversation`, `item`, `delta`) go
to local streams only, as do `task` events. A client on the network may not give a conversation a
workspace or a provider route, nor set `full` access (asking or reading only, it may). From the
network these get `403` with `code: "local_only"`. A conversation without a workspace works from the
network with the key, so the web UI on a phone keeps its chats; a message from the network runs
without file, command or MCP tools, and `GET /api/agent` lists the MCP servers to a local client
only.
The rule is `agent_route_locality()` in `server/access.h`.

## On a phone

The Android and iOS apps are chat apps: they start their server with `--chat-only`, so their
conversations are held by the server (one record, the same API) but are plain chat, with no tools,
no agent prompt, no workspaces and no tasks (`GET /api/agent` answers `tools: false`). A small
model on a phone is not an agent; the agent is the desktop's. On iOS the server runs inside the app
(`run()` on a thread), and its stop (`server::Embedding`) joins every run before `run()` returns.

A server elsewhere decides what it offers from the platform's facts, not from the app:
`exec_shell_command` and the MCP servers are offered only where `platform::can_run_commands()`
holds, and `GET /api/connect` offers no agent to connect where there is no home folder.

## Routes

All JSON; errors are `{"error", "code"}` as everywhere in the API. Times are Unix seconds.

| Route | Body / answer |
|---|---|
| `GET /api/agent` | `{tools, commands, agents: [{id, name, available, missing}], mcp: [{name, command, state, error?, tools: [{name, description}]}], image_limits: {max_images, max_bytes}}`: whether conversations here have tools and commands, the agents one may use (the built-in one first; none where commands cannot run), and the MCP servers with their tools as the model calls them (`state` `running`, `stopped` or `failed`; starting the ones not started; `[]` to a client on the network), and how many images one message may carry and how large each may be |
| `GET /api/workspaces` | `[{id, name, path}]` |
| `POST /api/workspaces` | `{path, name?}` → the workspace; `400 not_a_folder` |
| `DELETE /api/workspaces/<id>` | forgets the folder, touches no file |
| `GET /api/conversations` | `[{id, title, workspace, mode, route, agent, state, created, updated, task}]`, newest first; `state` is `idle`, `running`, `waiting` (an approval) or `error` (the last run ended in one) |
| `POST /api/conversations` | `{workspace?, mode?, route?, agent?, title?, system?, items?}` → the conversation; another `agent` needs a `workspace`. `items`: `[{kind: "user" \| "assistant", text}]`, a conversation the UI kept before the server did |
| `GET /api/conversations/<id>` | the conversation with its `items` |
| `GET /api/conversations/<id>/system` | `{text, own, tokens, external}`: the system prompt the next message sends, exactly as sent, and `own`, the person's part of it (the conversation's `system`) (for a client on the network, the one its own run gets: no workspace). `tokens` is what it takes of the context, counted by the loaded model's tokenizer as `/tokenize` counts; `null` with no model ready or on a provider route. `external`: another agent program writes its own, and `text` is empty. `""` under `--chat-only` |
| `PATCH /api/conversations/<id>` | `{title?, mode?, route?, workspace?, agent?, system?}` → the conversation without items; `system` is the person's own system prompt (`""` for none, at most 8 KiB); `409 busy` for `workspace`, `route` or `system` while it runs, and for `agent` once it has items |
| `DELETE /api/conversations/<id>` | `409 busy` while it runs |
| `POST /api/conversations/<id>/messages` | `{text, think?, images?}` → `202 {item}`; the run goes on in the server and reports on `/api/events`. `409 busy` while one runs. `images`: up to 8 data URLs, kept on the item and shown to the model after the text (`400 no_vision` when the loaded model has no projector, server-api.md "Images") |
| `POST /api/conversations/<id>/edit` | `{item, text, think?}`: drops `item` (a `user` item) and everything after it, then sends `text` → `202 {item}` |
| `POST /api/conversations/<id>/approval` | `{item, decision: "approve" \| "deny"}`; `404 not_found` when that item is not waiting |
| `POST /api/conversations/<id>/stop` | requests a stop and waits up to 30 s; `{stopped}` says whether a run was found (`false`: none ran); state/events report completion |
| `GET /api/conversations/<id>/file?path=` | a workspace file's bytes for the preview, with its content type (16 MiB at most), sandboxed by its own `Content-Security-Policy` |
| `GET /api/skills?workspace=<id>` | `[{name, title, description, source: "bundled" \| "user" \| "workspace", enabled, body}]`; the workspace's own with `workspace` |
| `POST /api/skills`, `PUT /api/skills/<name>` | `{name, description, body, title?}`: a person's own skill (a `PUT` on a bundled one writes the person's version of it); `409 exists` on a `POST` that repeats a name |
| `PATCH /api/skills/<name>` | `{enabled}` |
| `DELETE /api/skills/<name>` | a person's own skill only |
| `GET /api/tasks`, `POST /api/tasks`, `PUT /api/tasks/<id>`, `DELETE /api/tasks/<id>` | `{id, title, prompt, workspace, mode, route, schedule: {kind, at, every_minutes, weekdays}, enabled, created, last_run: {at, conversation, outcome: running \| done \| needs_approval \| error \| stopped, denied}, next_run, running}` |
| `POST /api/tasks/<id>/run` | runs it now → `202` the task; `409 busy` while it runs |
| `GET /api/providers` | `[{id, name, base_url, models, has_key}]` |
| `POST /api/providers`, `PUT /api/providers/<id>` | `{name, base_url, models, api_key?}`: `api_key` absent keeps the key, `""` removes it |
| `DELETE /api/providers/<id>` | forgets it and its key |
| `GET /api/connect` | `{local, home, key, model, network, clients: [{id, name, kind, about, how, snippet, start, install, writable, installed, state, outdated, needs_key, key_env, files}]}`; anywhere, a client on the network gets snippets only |
| `POST /api/connect/<id>` | Connect: `{state, files: [{path, backup, changed}], skipped: [{file, key, why}]}`; `400` for an app set up by hand, `409` for a file that cannot be read |
| `DELETE /api/connect/<id>` | Disconnect: `{state, files, kept: [{file, key}]}` |

## Events

On `/api/events`, beside the existing ones:

| event | data |
|---|---|
| `conversation` | `{id, title, state, updated}`, whenever one of those changes |
| `item` | `{conversation, item}`: an item was added or changed, whole |
| `delta` | `{conversation, item, text?, reasoning?, arguments?}`: what a streaming assistant item adds, or (`arguments`) what a tool call in state `composing` adds to its arguments, a JSON object cut anywhere. When the model's parser takes back text it showed (a closing reasoning tag), an `item` event carries the item whole instead |
| `prefill` | `{conversation, total, cached, processed}`: how far a round on the local model is through reading its prompt, before the answer's first token; once before the first pass and after each. Live only ([server-api.md](server-api.md)) |
| `task` | the task, after it is saved and after a run starts or ends |

An assistant item appears with its first token: a round that fails before one leaves no empty item.
A UI that reconnects reads the whole state with `GET /api/conversations/<id>`.
