# One experience, three native UIs: the screens

Every UI of this project (the web UI the desktop app and the server show, the Android app, the iOS
app) is a client of the same `bmoe-server` API ([server-api.md](server-api.md), the agent's routes in
[agent.md](agent.md)) and shows the same screens: conversations, the Wizard (the plan), Models and Settings (with
Metrics inside it), and a first-run setup; the desktop's conversations are the agent's, with Skills, Tasks and
Server & apps beside them, and the phone apps are chat apps
([below](#the-phone-apps-chat-not-the-agent)). This page says what each screen shows, what a
person can do on it, and what every state means, so the three toolkits render
the same thing their own way. It describes behaviour, not pixels: a phone puts the navigation in a
drawer and the prompt under a thumb, a desktop puts it in a sidebar and the prompt at the foot of a
wide column. Alike in what they show and in what a setting means; native in how they feel. How it
all looks is [design.md](design.md).

The rule behind every screen: **a UI knows no engine parameter by name.** Settings, the plan's
decisions, the metrics columns and the model list come from the API, and a knob added to the engine
appears in every UI with no UI change. The exceptions are the one the composer itself needs
(whether to think) and the handful of figures the live panel draws.

**Words.** Every word on a screen is plain: what a thing does, never a bare term of art. A figure
says what it measures ("Answer speed 12 tok/s"), with a tooltip, or a line under it on a phone,
that explains the unit ("a token is a piece of a word"). Every error says what to do next. The UIs
are in English, in one dictionary for every UI (`ui/src/lib/text/en.ts`, with the phones' own few in
`phone.ts`: "this phone" where the web says "this computer"). The phone apps' dictionaries are
written from it by `scripts/words.py`; a key any UI names that the dictionary lacks fails its checks.

## Layout

- **The sidebar** (on a phone, a drawer behind a menu button in the top bar): the mark and the name,
  with the computer that answers under it (and first in the browser tab's title, after a `●` while
  the engine is answering anyone, this page or another program);
  New conversation, the column's one filled button; a search over conversation titles; the way to
  every other screen, one column, the machine first: Wizard, Models, Skills, Tasks, Server & apps,
  Settings; the conversations the server holds, each
  workspace's together under its folder name, then the plain chats by date (today, yesterday, the
  previous 7 and 30 days, older), each row with its title, when it was last updated, and its state
  (working, needs you, stopped with an error) instead of the time while it is not idle; rename and
  delete on each row, delete asked twice. At its foot, the engine card: Moe in the engine's mood
  ([design.md](design.md), "The mascot"), the loaded model and the engine's state in words (it leads
  to Models), and under it the engine's version, as `GET /api/info` gives it (the phone apps show the
  same in Settings). On the desktop it folds to a rail of icons, remembered, and the version is left
  out of the rail.
- **The screen**, in the middle: the open conversation, or the screen picked in the sidebar, in a
  readable column.
- **The preview pane**, on the right beside a conversation, for a file the agent produced or
  changed (`GET /api/conversations/<id>/file`): a page or a drawing (HTML, SVG) runs in a sandboxed
  frame apart from the app; Markdown is rendered; code is highlighted; an image is shown; any other
  text is shown as text, cut past 512 KiB with its size said; anything else says what it is and its
  size. The file lies as a sheet on the pane, the desk beside the conversation
  ([design.md](design.md), "The preview"); its name heads the pane, its path beside it only when
  different. Refresh, full screen, close; its width is dragged (or set with the arrow keys) and
  remembered. Where there is no room beside the conversation (a phone, a narrow window) it covers
  the screen. Opening another conversation closes it.
- **Keyboard.** Every control is reached and used from the keyboard, with a visible focus ring;
  Ctrl or Cmd+K goes to the conversation search; Escape closes a menu, a dialog, the drawer or the
  full-screen preview. Reduced motion is honoured.

## The status line

Present on every screen: what the engine is doing, from `GET /api/info` and the `state` events. On
the desktop it is the engine card at the foot of the sidebar (Moe in the engine's mood and the state in words, the
model's name, a running download; ready, "private, on this computer"; no figure), with Unload on its corner
while a model is loaded and Stop while one is measured for or loads, and a banner over the screen for what asks
for attention: an unreachable server, a load under way (with its seconds, the only place a load is announced),
a load that did not open the model (below), the context warning below. On a phone app it is one line over
the screen while there is something to know or act on (the rows below); a model ready and quiet is named
there with Unload, so the model in use is one tap from unloading on every screen, and no line at the top
of a conversation says what the engine does.

A load that did not open the model is said wherever the person is, in the server's words
(`last_load` in `GET /api/info`): "Qwen3 30B A3B did not load: out of memory", or, when the engine itself
stopped while the model loaded and was started again, "The engine stopped while Qwen3 30B A3B was
loading, so it is not loaded". The server keeps it across restarts until the next load or a dismissal,
so a phone that restarted its engine after a crash still says why nothing is loaded; ✕ (Dismiss on a
phone) sends `POST /api/last-load/dismiss`. An answer being written that the screen shows has its Stop
in the composer and nothing over the screen; one the screen does not show (a network client's, or
the open conversation's while another screen is up) is said, with Stop, on every UI: the banner on
the desktop, the line on a phone.

A measurement or a load that starts opens the Wizard, on every UI and whoever started it
(a Load on Models, an auto load a chat request set off, another client, Measure): its progress and
the plan it runs on are shown there. The first run is the one exception: it keeps its own steps and
opens the conversation once the model can answer.

A measurement or a load under way has Stop there too, on every UI: an auto load's measuring and
loading, a load on the settings as they are, and a measurement asked for in the Wizard (said "Measuring
this computer for the plan", with a model loaded or not). Stop sends `POST /api/cancel`, which
reaches all of them (docs/server-api.md); the button reads "Stopping…" until the engine settles.
Once it has, the line says what Stop ended, like a failed load but not as an error ("The load was
stopped" with the way to Models, or "The measurement was stopped", the plan shown being the one
held before it), until it is dismissed or the next load or measurement starts. A load the engine
finished before the stop reached it opens as usual and nothing is said. The first run's start step
says the same and offers Load it again instead of starting by itself.

| State | Shown as | What the UI offers |
|---|---|---|
| server unreachable | "Engine not running" (phone: with the first line of why) | start it (phone), wait (desktop reconnects) |
| `empty` | "No model loaded" | the way to Models |
| any, a download running | "Downloading 42%" (or "2 downloads 42%"), beside the state | the way to Models |
| `planning`, `loading`, or a measurement asked for in the Wizard | "Loading model…" (with auto-plan: "Measuring, then loading…"; a measurement alone: "Measuring this computer for the plan") | Stop |
| `empty` after a Stop | "The load was stopped" / "The measurement was stopped" | dismiss; the way to Models |
| `ready` | desktop: the model's name, "ready"; phone: "Qwen3-30B-A3B-Q4_K_M is loaded" | Unload |
| `ready`, `generating`, an answer the screen shows | desktop: the model's name, "generating"; phone: nothing | Stop, in the composer |
| `ready`, `generating`, an answer the screen does not show | "Writing an answer" | Stop |
| `last_load` set (a failed load, or one the engine ended) | "… did not load: why" / "The engine stopped while … was loading" | dismiss; the way to Models (desktop) |
| `error` from a server that keeps no `last_load` | "Engine error", the message | the way to Models, to load again |

A model that loaded with streaming off (a dense model, or a plan that declined) is marked as such
wherever the model's name is shown: the live metrics then have no flash column, and the UI says why.
Every other figure stays: the answer and prompt speeds under each answer and in Metrics, the time to
the first word, and where a token's time went (all of it computing, with nothing read from the disk).

A loaded model whose context is below what a client of the server sends gets a warning beside its
name when the server says to (`model.ctx_advice.warn`): while the server serves the network, where
such clients are, and on any server once a request has been refused for the context
(`ctx_advice.refused`), since the client may show that refusal only as an unknown error. A server
only its own device reaches, with nothing refused, warns of nothing. The warning says what happened
or what will ("A request was refused: it did not fit the context of 4096 tokens" / "Coding agents
need a larger context: 16384 tokens, this model has 4096"), that a larger context takes memory from
the expert cache, and links the setting `ctx_advice.param` names, labelled from the parameter
table. A ✕ (a full-size touch target on a phone) dismisses it, remembered on the device for that
model and context; another model, another context or a first refusal brings it back. In the apps,
the same line stays under "Serve on the network", where the clients are switched on, dismissed or
not. Every UI does this.

## Conversation

What it is: a conversation with the agent, held by the server ([agent.md](agent.md)), so a run goes
on whether the screen is open or not and every UI shows the same one. A plain chat is a
conversation with no folder.

- **Messages.** Drawn from the server's items, kept current by the `conversation`, `item` and
  `delta` events; after a lost connection the open conversation is read again. The person's text
  verbatim, with Copy and Edit: editing a past question and sending it again removes it and
  everything after it (`/edit`), and the screen says so before. The model's answer as sanitised
  Markdown (no scripts, forms or styles from the model), code blocks highlighted with a Copy button;
  its thinking folded above it ("Thinking", open while it streams). While it streams the view
  stays pinned to the bottom until the reader scrolls up; then it stays where they are and **Jump
  to latest** pins it again. The same on every UI. Under a finished answer: Copy,
  Answer again on the last one (the last question sent again), and, on the local model, **the
  answer's figures** from the turn's own summary. On the web UI they sit behind one closed
  disclosure, "How it ran", with no figure showing until it is opened: then the writing speed, the
  time split by role (storage, compute, the rest) as a row of cells, the prompt-reading speed, and
  every figure in plain words with a line saying what it measures: Answer speed (against the rate the plan
  expected, when it predicts one), Found in memory, Waiting for disk, Reading the message, Context
  used `900 of 16,384 tokens`, Guesses kept under speculation, Stopped; then links to the plan (See the plan, in the Wizard) and
  to Metrics. A disclosure, never a tooltip: a finger and a keyboard reach it. The answer itself sits on
  a paper sheet with no header: the model's name is in the composer and the model card, not on
  every answer. Before the first word: "Reading
  your message…".
- **System prompt.** A button in the conversation's header, on a new chat too, opens the person's
  own system prompt for this conversation in a text field with Save (empty for none; a new chat
  sends it with its first message, and starts without one). Below it, where the folder's agent adds
  lines, what the model reads before the conversation exactly as sent, and how many tokens of the
  context it takes (`GET /api/conversations/<id>/system`). The same on the web UI, the desktop app,
  Android and iOS.
- **Tool calls.** One card each, with the tool's plain title ("Read src/main.cpp"), its state in
  words, the lines an edit added and removed, and on demand what it was given (the command, the
  address, the arguments) and what it answered, an edit as a diff whose `+` and `−` stay in the
  text. A file it produced or changed opens in the preview. Consecutive calls between two messages
  are one run, summarised in a line ("Read 3 files, edited 2 files · +14 −3") that is open while the
  run works and folded once it is done; a call alone is shown as itself.
- **Approvals.** A call that waits for the person is a card that says nothing has happened yet,
  shows what would run (the command, the diff, the text to write, an MCP tool's arguments), and
  offers Allow and Deny. It is never folded away inside a run. In the desktop app a notification
  says so when the window is in the background.
- **Notices.** A notice says in plain words why something did not happen.
- **The composer.** The text (Enter sends, Shift+Enter starts a line), and chips: the **agent**,
  where the server offers more than its own (a computer that runs programs; `GET /api/agent`): the
  built-in agent, or OpenCode, Claude Code, Codex or Pi, each saying whether it is installed and
  which program it needs when it is not; it is chosen before the first message and not offered
  after it, another agent needs a folder (the line under the composer says so), and with
  another agent the model chip is not shown, since that agent uses its own. Then the **folder** (none,
  one of the saved workspaces, or Add a folder: the system's folder dialog in the desktop app, a
  typed path elsewhere), the **mode** (Ask first, Read only, Full access, each with a line saying
  what it allows; Full access warns above the composer while a folder is set), the **model**
  (the local model, or a saved provider's model, saying that messages then go there). What changes
  one message rather than the conversation is behind one **+**: **Thinking** for a local model
  (when its template cannot switch reasoning off, the built-in agent explains the budget in the
  menu and reports the applied limit or a warning once per message), **Attach an image** (below), and **Pick from options** (below, "Choose");
  one that is on is said in words beside the +. Under a finger every chip is 44 px and the
  placeholder does not mention keys; at a phone's width the bar is one row: the agent, folder and
  mode as their icons (their words kept for a screen reader), the model's name (without its file
  extension) taking the rest, then +, then Send, always last. Send, or
  Stop while a run works. Before the first message the chips are the new conversation's; after it they change the
  open one. With no model loaded and the local model picked, Send is disabled and the line under
  the composer says why and leads to Models.
- **Image.** The same on every UI: when the loaded model reads images (`GET /api/info`,
  `model.vision`: a projector is loaded beside it) the composer attaches them, from the files (or a
  paste) on the desktop, from the photos or the camera on a phone, at most 8 in a message and 16 MB
  each, shown as small removable thumbnails above the text until sent; a message may be images
  alone. Where the model does not read images the control is still there, disabled, saying that a
  model with its projector file reads them, so the feature is found before it can be used. A
  message shows the images it carried above its text, and Edit and send again sends them again
  unchanged. The count is the server's limit and the size the UIs' own convention, each named
  once per UI; the server refuses what it will not take with the reason (`400`: `no_vision`, the
  count, an image over 64 megapixels), and the UI shows that reason and keeps the message. A
  photo from the iOS camera is encoded once as JPEG by the app, since iOS hands it decoded;
  everything else goes as picked.
- **Choose.** Where the server offers `POST /api/decide`: a mode in which the text is a question
  and a second field holds options, one per line; the model picks one without writing an answer,
  and each option comes back with the probability the model put on it, the picked one marked. A
  decision is not a conversation turn: it is shown under the conversation and not kept.
- **Errors.** Decided on by the error's `code`, never its wording, each with the next step: a run
  already going (`busy`: wait or Stop), no model (`no_model`: Models), a full context
  (`context_full`: New conversation, and the setting that raises the context from `ctx_advice`),
  something only the computer that runs the engine may do (`local_only`), a path that is not a
  folder (`not_a_folder`). The text of a message that was refused stays in the composer.
- **While an answer is written.** No figure under it on the web UI: its end carries a ticking
  block in the compute yellow (still for a person who asked for less motion), and the sidebar's
  meters show the machine at work. The full card is in Metrics.
- **The head.** Over the conversation only what it adds: the folder, the mode, the system prompt
  and the preview, after the conversation's title (cut with an ellipsis when long). No line of what
  the engine is doing (the model card says it). On a phone the top bar names the conversation, since
  the drawer is closed there; on the Android and iPhone apps, while the open conversation is being
  answered, the loaded model's name (its file's, without `.gguf` or a shard suffix) sits under the
  title in small muted words.
- **On the cutting mat.** The messages and the composer lie on the same mat as the Wizard's machine,
  on every UI ([design.md](design.md#geometry)): it stays still while the messages scroll over it, and
  words with no sheet of their own sit on a wash of the ground.
- **Moe at the end of the conversation.** While a round runs, under the last message: Moe in the
  mood of the stage ([design.md](design.md), "The mascot") beside a few words for it, "Sending…",
  "Reading your message…" ("Still reading: a long message takes a while…" after 10 s), "Thinking…",
  "Writing an answer" once its words show, "Waiting for you" when a tool needs a yes, and "Loading
  the model…" before any of them while it loads. While the prompt is read a thin bar in the `seal`
  colour fills with the engine's own count (the `prefill` event, docs/server-api.md); no figure, and
  no bar for a prompt under 256 tokens, read in a blink. An answer not begun yet has no sheet of its
  own. Once the answer is done Moe is glad for 2 s ("Done."), then goes, its place kept so the answer
  being read does not jump; a stop or a failure ends on its notice instead. The same on the web UI,
  Android and iOS.
- **An empty conversation** on the web UI, once a local model is ready and the plan has seen the
  machine, opens on the machine itself: a strip of its parts on the cutting mat, drawn and wired as
  in the Wizard (storage, memory, every device that computes, the speed of the last answer
  as the view's one readout; the whole strip leads to the Wizard), then "Everything runs on this
  computer.", the loaded model by name and what the conversation can do, and three questions to
  try. Otherwise, and on the phones, it reads from the left: who answers (Moe in the engine's mood, the
  model's name and the engine's state in words; with a model ready: "Private: everything stays on
  this computer."), "What shall we do?" set large, what the conversation can do (a folder, or
  none), and, once a model can answer, three questions to try as rows of a list, each sent with one
  click. While a model loads, the line under the
  composer says so.
- **Earlier conversations.** A UI that kept conversations on the device before the server held them
  sends them to the server once (`POST /api/conversations` with their messages), says how many
  moved, and removes its own copy of each once the server has it.

## First run

With no model on the device and none coming, the first screen is the way to the first private
answer. Over it, Moe in the engine's mood beside "A private AI on this computer", and the three steps
the screen marks as such, This machine, A model, Download: the current one set in ink, the done ones
checked. The step follows the model's state, never a button, and the screen reopens where the person
left it (a running download, then one paused, before a new pick).

1. **This machine**, as the planner found it (the plan the server holds; opening the screen measures
   nothing). One sentence from the planner's own figure, "This computer can hold <size> of a model
   in memory." (`host.holdable`), or that this is not measured yet; under it the server's line on
   the memory (`host.text`), that a larger mixture-of-experts model streams the experts it needs
   from storage while it writes, and what the app is ("Big models run here, and nothing you write
   leaves this computer. Setting up is one download."). Then the machine's parts as tiles, each with
   the server's picture (a drawing of its kind, or a photograph with its credit where a row names
   one): every device the plan saw, its name as the system gives it and its memory or backend; the
   memory, its size and what is free; the storage, its measured read rate. With no plan, one muted
   line instead (memory, processor threads, the graphics). Under the tiles, what the graphics are:
   ready, with the cards in use and nothing to install; a pack installed (restart where the app
   cannot); or no card found, with where to get a driver (the maker's site). Where a graphics pack
   applies to this computer and is not installed (`GET /api/backends?refresh=1`, read when the
   screen opens: a first run is online anyway), the step holds it: what the card gives (faster
   answers than the processor alone), the pack by name with its size, one button to install it with
   its progress, and "Skip: use the processor". The app restarts the engine by itself after the
   install; a browser says to restart it. Otherwise two buttons: Choose a model, and I already have
   one (Models, on adding a folder).
2. **A model**: first that any gguf model runs here, with two buttons, one for gguf files the
   person already has and one to find a model on Hugging Face; then, under "Suggested for a first
   run", the models the catalog ships in the same table the Models screen shows (below, under
   Models), without the panel beside it: each checked against this machine, with its fit bar and
   word, its speed where the machine has been measured, its parameters, in the same three orders.
   The largest whose file is no larger than the memory is picked, or the smallest where none is;
   with one model in the catalog, that one alone. The model picked is checked by the server first
   (`POST /api/models/inspect`: its header against this machine), and the answer stands under the
   table in the server's words and colour: "Checking <model> on this computer…", then one plain
   sentence (`verdict.summary`, coloured by `verdict.tone`), the disk it needs, and "How it was
   checked" opening the engine's own line and memory sentence. No size is turned into a claim on the
   screen; a speed appears only where the machine has been measured (the check's `estimate`).
   Download waits for the answer and stays off where the server says the model cannot be
   downloaded; a check that could not be made (no connection) says so and holds nothing back. One
   primary button: Download, with the size (Resume, for a partial file), and Back to the machine.
3. **Download**: its progress, the time left and the rate, measured over the last 20 seconds of the
   download's events ("about 12 min left, 9.8 MiB/s"; "Measuring the speed…" until it can say), a line
   saying the model loads by itself when it ends, and Pause. A paused download stays on this step:
   what is already here, Resume, and "Pick another model". A download started from Hugging Face in
   Models shows here the same way. When the file is on disk the model loads by itself (once per
   visit) and the screen says so; the conversation opens when the engine reports the model ready,
   not before. A failed load says why, with Try again.

Skip is always there; on the download step, also "Already have gguf files? Add their folder"
(Models, on adding a folder) and "More models, or one from Hugging Face". The first conversation
then offers three questions to try, each sent with one click.

The phone apps keep their own three steps (Pick a model, Download, Start), with the phone's memory
and processor threads in one line over them and no graphics step: they carry their backends inside.

## Models

What it is: which model to run on this machine, what is on the device, and how to get another.
Under the title, one button, Add a folder of models, and one line on what the screen holds. Then,
top to bottom: your models, the last runs, the search of any model on Hugging Face (so the list after it
never reads as all there is), the models for this computer, and where models live.

- **Last runs**, after your models (on the phones, after your models and their companion files): the runs
  this server made (`GET /api/runs`, kept in the data folder so the list outlives a restart), newest first,
  each with the speed expected and the speed measured and one action: Load again, which opens the run as
  it was, with its settings and the plan it ran with, without measuring the machine again
  (`POST /api/runs/load`); "Loaded" on the run the model in use is; "File gone" when its model was deleted.
  The same list, with the same action, stays on the Wizard's Last runs.

- **Add a folder of models** opens a dialog in place: what a folder does (its models are listed and
  loaded where they are; nothing is copied or written there), the folder (the system's picker in
  the desktop app, a path typed in a browser), and then how many models the server found in it, or
  that it found none and the folder stays listed. Where this computer's Hugging Face cache holds
  models and is not listed yet, the dialog offers it first, by its path, with one button; the
  first-model card says those models are there. The same dialog answers "Already have models?"
  on the first-model card, Add a folder under Where models live, and the link
  `#/models/add-folder`.

- **For this computer: the models, set against this machine**, first after the search. The
  Android and iOS apps show it as "For this phone" with only what a phone needs: the same rows in
  the balanced order, the same hidden rows and "Show N more", each row its name, its quantization,
  bits a weight and size, the fit word, the speed and one action, a tap opening the server's
  sentence and the lines on how the speed was set in place; no chart and no choice of order. The
  rules are one port each of `ui/src/lib/machine.ts` (`Advisor.kt`, `Advisor.swift`), with the same
  tests. A table fed by the catalog the server ships and, after it, the models the server
  discovered at the publishers `catalog/sources.json` names (`GET /api/discover`: fresh within six
  hours, refreshed in the background, the last answer kept offline, with no list edited by hand). Every row is checked by the server against this
  machine before any download (`POST /api/models/inspect`, four at a time, answers kept for the
  visit and shared with the first run); while checks run the screen says so and a row's cells wait
  as placeholders. One row per model:

  | Column | What it shows |
  |---|---|
  | Model | its name, then its quantisation, the bits each weight comes to (size over parameters) and its size, the file's name on hover; a discovered model is one row per repository, shown as the variant the server picked for this machine (its file, quantisation and size); a tap picks the row |
  | On this machine | a bar of the file against the memory it may use, the part held in memory in memory's colour and the part read from storage in storage's colour, and the server's verdict as a word: Fits whole, Streams, Reads from storage, Too large, No room on disk, Memory unknown, Not a model (Not checked where the check failed); the server's sentence on hover |
  | Speed | the tokens a second the plan's rules price it at here (`estimate`), set large, once this machine has been measured; "After a first load" before (loading a model measures the machine, and the list is checked again then) |
  | Parameters | its parameter count, as people say it ("35B") |
  | (action) | the row's one action: Loaded; Load; On this computer; the share downloaded while it downloads; Get, or Resume for a partial file. Get on a discovered model adds the picked variant with `POST /api/hf/add` at the commit it was found at, then downloads it |

  Three orders, a segmented control over the table: Balanced (what runs here first; among those,
  the ones the server calls good here, `verdict.good_here`, the largest first; then the rest by
  speed), Best answers (the largest first: more parameters, then more bits each) and Fastest. A
  model the server says will not run here sorts last in every order. A row another row that runs
  here beats at once on speed, parameters and bits each (as good on all three, better on one) is
  left out of this table, never out of Your models; rows without a priced speed or a parameter count
  are never left out, and one model is one row however many entries offer it (by its name, its
  quantization aside: the row the balanced order puts first stays). Before the machine is priced,
  Balanced puts the smaller first. Of the rest, the table
  shows the ones good here (`verdict.good_here`; before the machine is priced, the ones that run
  here) and the rows still being checked; the others wait behind one button, "Show N more that
  would be slow or not fit here". The reading pace is the server's (`estimate.reading_tok_s`),
  never the UI's.
- **Size against speed.** A panel beside the table from a laptop's width (the content 50rem wide;
  under it in a narrower window). Once speeds are
  priced, a chart of the same rows: across, tokens a second here; up, parameters; both on log
  scales, with the server's reading pace marked; a point in the colour of the part of the machine that
  carries the model (memory where it is held whole, storage where it streams, the error colour where
  it will not run), the picked one marked; a tap on a point picks its row. Before any measurement it
  says that speeds appear once this machine has been measured, which loading any model does; no
  empty chart is drawn while the checks run. Only another measurement forgets the checks: a plan
  missing for a moment (refreshed, a load that failed) does not, or every refresh would check every
  model again. The list is checked again after an answer, once it is shown, so the factor follows
  the runs. Under the chart, the picked row: its name and the server's sentence for it, nothing
  more; **How this was worked out**, folded, holds the rest: its size in words (`model.size_text`),
  what the estimate covers and, where the server set the price right by this computer's answers
  (`estimate.calibration`) or answers from the last measurement (`estimate.kept`), a line that says
  so.
- **Your models: one sheet, first.** A list longer than five folds to five rows: the loaded model
  and any still arriving or incomplete, never folded away, then the ones loaded lately, newest first
  (`recent`), then the list from the top; "Loaded lately" beside the title says so, and Show all
  opens the rest for as long as the screen is open. What the server lists (`GET /api/models`): the models on the device
  (`local`) and the catalog's entries, merged by file, so a model the catalog downloaded is one row,
  not a file row and a catalog row. The rows sit on one sheet, a hairline between them. A row shows
  the name, its quantisation, its state, how it runs (streams from disk, or runs mapped where this
  build does not stream the architecture), whether it reads images (a projector beside it), whether
  it was added from a repository or a link, then its size, architecture, shard count, file and
  folder in one muted line. It has one state and one primary action for it:

  | State | Shown with | Primary action |
  |---|---|---|
  | Available | size, quantisation, why you would pick it | Download |
  | Downloading | one progress bar over the whole entry, shards included | Cancel |
  | Partly downloaded | what is already here, of the whole | Resume (X of Y GB), Delete partial |
  | On this device | size, architecture, whether this build streams it | Load |
  | Loaded | the same | Reload, Unload, Go to Chat |
  | Shards missing | which set, how many shards it should have | Download, where an entry has the rest |

  Beside it, Delete for a model in the server's models directory (never while loaded or
  downloading; a split set deletes as a unit, every file the server listed for it; asked twice), and
  Forget for an entry added from a repository or a link (its files stay). The other places a model
  can sit on the phone (adb-pushed, shared storage) are directories the app hands the server at
  launch (`--scan-dir`), listed the same way and loaded in place, with the folders directly inside
  each (a split set in a folder of its own); the server deletes nothing there, and the phone's app
  deletes what it may write. Catalog entries with nothing on the device are rows of the list
  for this computer (or phone), not a second list of suggestions. Files the server says are not models (`role`: a
  projector, a LoRA adapter, a draft head) are folded apart, after the models, with what they are, the
  models they go with (`goes_with`, two by name and the rest counted) and no Load. One used only where it
  is chosen (`setting`: an adapter) has Use, or Stop using and an "In use" badge, and says it changes
  the answers from the next load.
- **Nothing here yet.** With no model on the device and none coming, "Get your first model" takes
  the place of the list: "Already have gguf files? Add the folder that holds them", which opens the
  folders on adding one (the system's folder dialog in the desktop app, a focused path field
  elsewhere; `#/models/add-folder` links there, as the first-run setup does), then three steps in a
  list (find a model; check it fits here; download, then load), the Hugging Face field inline and
  the direct link folded below; the catalog's models are rows of For this computer, as always. A first visit
  with nothing on the device opens on the first-run setup instead ([First run](#first-run)).
- **Search any model on Hugging Face: Find, Pick, Check, Download.** First on the page. A model's
  name, or a repository id or its URL, in one field, and the steps shown as such, the current one
  marked (`docs/server-api.md`, "Models"). Find: a name searches the site and the repositories
  found are offered, the most downloaded first, a gated one marked, with the date it last changed;
  a repository is listed. Opening a result keeps the search: "Back to the results" returns to the
  same list, with the field still holding what was searched, so another repository is one tap away.
  Pick: every gguf it holds, split sets as one model, with quantisation, size and whether every
  shard is there, and the files whose names suggest a projector, an adapter or a draft head folded apart after
  the models. Check: the model's header read through a range request before any download, and the
  verdict as a headline, the server's own line coloured by its code (`verdict.headline`,
  `verdict.fit`: fits here, runs without streaming, will not fit, not a model), then the facts:
  architecture, experts and top-k, layers, what stays resident and what streams, the disk needed
  against what is free, the resident floor against what this process may hold with the loaded model
  given back. Where the repository has a projector for
  the model, a tick (a switch on iOS), on by default, downloads it too, with its size; changing it checks
  again, so the disk needed is right. Download: one button, the model becomes a catalog entry and its download starts; its
  row in Your models is scrolled into view, carries the progress, and turns to Load when it lands.
  A token field for a gated or private repository, used for the requests and kept nowhere.
- **Any other model.** Folded under the search: a direct https link to a gguf (or to any shard of a
  split set), which the server makes a catalog entry downloaded like the others
  (`POST /api/models/url`); on the phone, also a file picked from the device and imported.
- **Where models live**, folded at the foot: the models directory and the scan directories listed,
  and Add a folder, which opens the dialog above. Delete is offered for a model in the models
  directory and in a folder the person added; a folder the server was launched with is the
  operator's and its models are never deleted from here, and neither are those of the Hugging Face
  cache, which other programs share: their row names the repository instead of the folder.
- **Loading.** A load started here ends in the conversation once the model is ready (not after a
  failure); while it runs the screen shows the measuring stages, and the one banner over every
  screen says what is happening and for how many seconds. A model loaded from outside the listed
  folders has no row: a banner over the screen carries it, with Unload and Go to Chat. The UI
  shows what the server answered, reads no gguf and keeps no threshold of its own.
- **Downloads everywhere.** A running download shows in the status line on every screen (how many,
  and the share done), and leads back here. The desktop server downloads for itself; the phone's
  app does the transfers, resumable, surviving the app being killed.
- **Loading with auto-plan.** With auto-plan on (the default where the planner is built in), Load
  unloads the previous model, measures the machine, applies the plan, then loads; the status line
  follows. A model this build does not stream loads with streaming off, and says so.

The phone apps show Your models, Hugging Face and the link the same way; they do not show the table
for this computer.

## Wizard (the plan)

What it is: the machine, the model and every decision the hardware planner took between them, drawn
as the hardware it runs on and told as choices a person can follow and change. The navigation calls
it the Wizard: the place where how the model runs on this machine is set, by the plan and by
hand. The route is still `#/plan`, and the code calls it the machine view.

The web UI and the desktop app show it as below; the Android and iOS apps show the same plan in one
column ([below](#on-a-phone-the-android-and-ios-apps)).

One layout for every machine. A phone with an NPU, a laptop with shared graphics, a desktop with a
card and a server with only cores show the same blocks in the same order; what changes is what the
lists hold. No block has a case for a device, a system or a vendor, and every word comes from the
server beside a code a UI colours by.

- **Opening it measures nothing.** The plan lives in the UI's engine state, not in the screen: read
  (`GET /api/plan?cached=1`) when the server is reached, again when a session opens and again when
  a turn ends, whichever screen is open. So the screen opens on the plan the loaded model runs
  with, else the last one the server holds, marked as such; with none it says "Not measured yet."
  with Measure. Measuring is always the person's tap.
- **The head.** The title, and under it the plan's verdict in one sentence (`summary.sentence`:
  "Experts stream from flash, with a 7.1 GiB cache"). Then "For <model file>" (the plan's own
  `model` while one is shown, else the one a load would open, else the loaded one) with Change
  leading to Models, and a badge saying which plan this is: the one the loaded model runs, the last
  one measured, or one from before the load under way. With none chosen, it says to choose a model
  first. At the head's end, the two actions: Measure again, and Apply plan, the screen's one primary
  button (the plan's values go to the settings without becoming the person's; values the person set
  are never changed), then loads the plan's model on them: with nothing open or another model open
  it loads, and the same model reloads only when a value it takes at load moved. Apply then lists
  what it changed, each row linked to its setting, from and to.
- **The model.** Under the head, a card with the model's characteristics: its parameters in words
  (`model_facts.size_text`), then the list its Hugging Face check showed before the download, one
  component for both: architecture, experts and how many a token uses, layers, what stays in memory,
  what streams and how much of it a token reads, the size on disk.
- **Under the head**: the Auto switch ("Plan before every load", on a quiet machine: the previous
  model is unloaded first; off, a load uses the settings as they are); one banner for what went
  wrong (a failed read, a failed Apply, a plan the server could not make), with Measure again beside
  it; the stages of a running measurement (`plan_progress`: done, running, how many to go, never a
  blind wait); and the server's warning for a plan measured with a model loaded (it is sized for a
  smaller machine).
- **The stage.** The machine as the bytes travel through it, left to right, each part a plate in
  its role's colour (storage amber, memory teal, compute blue; [design.md](design.md)) joined by
  flows in the colour of the part they leave: the storage (its measured read rate set large, that it
  holds the model and its size, and whether the parts not in memory are read from it while the
  model writes or the model is read once as it loads); a flow to the memory, thick while the model
  streams and labelled with what it carries ("<size> read as it writes", or "loads once"), thin and
  dashed when it loads once; the memory (its size, what the plan holds there set large, what is free
  for a model now, the rows the plan holds); a flow to every device that computes; one plate per
  device (its name as the system gives it, its backend, its own memory, its rate in words, its badge
  and why), faded when the run does not use it, with a line when the machine has no device beyond
  the host saying why (`devices_none_text`); and from each device a flow to the result: the speed of
  the last answer, set large, with the server's comparison to what the plan expected
  (`speed_check`), or, before a measurement, the speed the plan expects in a sentence, or that none
  is known yet. Under the stage, the lanes: which device reads the prompt and which writes the
  tokens. A narrow window stacks the same parts and flows top to bottom. Each plate carries the
  server's picture (`picture`, from `catalog/devices.json`): a drawing of its kind in the scheme's
  ink, the storage and the memory too; a row may name a photograph instead, shown with its credit
  and licence linked to the source (`scripts/device-photo.py`,
  [server-api.md](server-api.md#get-apiplan)). The parts and their flows lie on the cutting mat
  ([design.md](design.md#geometry)), the compute flows yellow over an ink casing, and the speed is
  the view's one readout.
- **Why this plan**, under the stage, always in view: the planner's reasoning in its order (below).
- **The plan in detail**, two tabs under it:
  - **Choices.** A walk through the parts of the machine, one step per group the table places on
    the machine (`group_place: machine`), in `group_order`, which is the order `--auto` settles them in:
    where it runs and its threads, memory, prefill, the expert cache, expert streaming, prefetch,
    speculative decoding, then diagnostics. The
    steps sit in a row of numbered buttons, each with the picture of its part (`group_part`: the
    device that writes the answer, the memory or the storage, as the stage draws them, or an icon for
    diagnostics) and how many of its rows the person set. The open step shows the picture large, its
    `group_help`, and Back and Next naming the step on either side. A link to a machine row
    (`#/plan/<key>`, or `#/settings/<key>` for such a row) opens its step. A step
    lists the group's settings in the table's order, each drawn as Settings draws it (below) with the
    plan's one-line reason for its value ("Why:"). The rows a form offers and every row the plan
    settled (`settled`: changed, decided on, or kept for the person, experimental ones too) are in
    view; the rest, the debug rows among them, are in one closed fold at the foot of the step. Setting a value never moves its row. After the walk: "The
    plan also chose", its settings about the answer (the context), and folded, what the planner
    found: the notes that are no setting, each with its value and brief.
  - **Last runs.** The runs this server made (`GET /api/runs`), newest first, as a table: the model
    and when, Automatic or By hand with the settings the person changed, the speed expected and the
    speed measured, with the difference as a share, and Load again (as on Models).
- **Why this plan**, what it holds: the memory this machine has free, of
  its total, in the server's sentence (`host.text`); the model (`model_facts`: its file size and
  what its parameters are); what follows from the two (`summary.sentence`, with the regime's
  reason); and the speed, measured or expected, with `speed_check`. Under it, two bars on one
  ruler: the machine's whole memory (what the system and other apps hold, each row the plan holds
  in steps of the memory colour, what stays free) and the model's file (the part kept in memory
  and the part left on storage, read as it writes), with a mark where the memory ends, so a model
  larger than the memory reads as longer than it; a legend names and sizes every part.
- **For developers**, folded: what was decided but no setting can hold, the command line, Copy
  diagnostic (the command and the planner's whole account, `explain`, on the clipboard for a bug
  report; the account is not shown, every line of it has a worded twin on the screen) and the link
  to how the planner decides ([hardware-planning.md](hardware-planning.md)).
- **With nothing loaded** and no plan to show, the decisions the configuration carries from the
  last applied plan, so the screen is never empty after a plan has been made.

### On a phone (the Android and iOS apps)

The Android and iOS apps reach this screen from the tab bar (Chat, Wizard, Models, Settings) and
show the same plan as the web UI, stacked in one column for a phone. Every word is still the
server's, beside a code the app reads for a colour.

- **The head.** "For <model file>" with Change (to Models), or, with no model chosen, that a plan
  is for one model and Models is where to choose it. Then a banner for what went wrong with Measure
  again beside it, the stages of a running measurement, a line while a model loads (the plan of this
  load shows once the session opens; the one below is the previous), and the "Plan before every
  load" switch. With nothing measured, "Not measured yet." and Measure. Which plan this is (the one
  the loaded model runs, the last one measured, or from before this load), the plan's sentence and
  the machine in one line; then Measure again and Apply plan side by side, with "Values you set
  yourself are never changed." and, after Apply, the settings it changed, each a link to its row
  in Settings.
- **The machine on the mat**, top to bottom as the bytes travel: storage, memory, the devices in
  use, the speed, on the same cutting mat as the web UI (a hairline grid centred on the screen, in the
  line colour). Each part is its picture on a plate (the server's `picture`, `host.storage_picture`
  and `host.memory_picture`, drawn in the text's ink from the app's own copy of the drawing; a
  picture the app does not carry leaves the plate empty) and beside it its role's key, its name and
  one figure set large with its unit small: Storage, its measured read rate in GB/s
  (`host.storage_mibs`) and that it holds the model and its size; Memory, its size, what the plan
  holds there and one bar (every row held in memory's colour, parted by a gap, then what is free);
  each device the run uses, its name as the system gives it, its badge in compute's colour, its rate
  in words and why. Between the parts, connectors in the colour of the part they leave: storage's
  says whether the parts not in memory are read from it while the model writes or it is read once,
  memory's carries the lanes (which device reads the prompt, which writes the tokens). At the mat's
  foot the speed in the dot-matrix readout face: tokens a second on the last answer, else expected,
  with the server's comparison (`speed_check`) or the expected rate under it. A tap on Memory opens
  its rows (each named and sized, marked when locked, what stays free, a row held in turn with the
  cache as a sentence) and the pools of devices with memory of their own; it opens closed.
- **Other devices**, folded under the mat with how many the run does not use: each a faded plate,
  its name, its description and rate, and its badge in its state's colour (red for one whose
  results did not match); a tap says why.
- **Cache hits**: the rate measured, with a mark at the one the plan credited, or the credited one
  alone.
- **Choices**: the same walk as the web's, one step per machine group, the steps a row of chips
  that scrolls sideways, each with its part's picture, and the open step on a sheet with Back and
  Next. A step holds the same rows as the web's, drawn the same way, the deeper ones folded; the
  settings about the answer the plan decided and the planner's notes follow the walk. The recent runs
  come after.
- **Why this plan**, after the other devices: the free memory of the whole (`host.holdable`,
  `host.text`), the model (its size and `model_facts.size_text`), and what follows (the plan's
  sentence with the regime's brief), as a chain; the speed is the mat's foot, just above.
- **The command**, folded, Copy diagnostic and the link to how the planner decides. With nothing
  loaded and no plan to show, the decisions the configuration carries from the last applied plan.

The drawings are generated from the web UI's (`ui/public/devices/*.svg`) by `scripts/design.py`:
VectorDrawables on Android, SwiftUI paths on iOS, so a new drawing is a file and a run of the script.

## Skills

What it is: the instructions the agent follows when a job calls for them ([agent.md](agent.md#skills)).
The skills are rows on one sheet, a hairline between them, one per skill: its title, what it is for, where it comes from (Included, Yours, From a folder),
and a switch. A person's own skill can be written (name in kebab-case, when to use it, the
instructions), changed and deleted (asked twice); the others can be read. Empty, the screen says
what a skill is for and offers New skill.

## Tasks

What it is: a prompt that runs on a schedule as a conversation ([agent.md](agent.md#tasks)). The tasks
are rows on one sheet, a hairline between them, one per task: its name, its folder and mode, its schedule in words ("Every weekday at 08:30",
"Every 2 hours", "Once, 3 Nov 2026, 09:00"), when it runs next, when it last ran with its outcome
and a way into that run's conversation, a switch to pause it, Run now, Edit and Delete. The editor:
name, what to do, when (Once with a date and time; Repeat every so many minutes, hours or days;
Every day at a time; Some days, picked, at a time), the folder, the mode (Read only by default, and
a line on what each mode means with nobody there to approve) and the model. The schedule is said
back in words as it is set, and a schedule that cannot run says what is missing. Runs update the
list live (`task` events).

## Server & apps

What it is: the engine as a server any app may use, said first, then the coding agents and apps the
server can serve, with the exact settings for this server ([agent.md](agent.md#connecting-other-apps)).

- **The server, first** (`GET /api/serving`): the base URL with Copy, the protocols it speaks as the
  server names them (OpenAI-compatible, Anthropic Messages, llama-server), whether a key is asked
  and, from another device, the model a request gets; in the desktop app, Serve on the network
  itself, the same card as in Settings.
- **On the computer that runs the engine.** Two lines first: which model connected agents use
  (they follow each load) and whether other devices can reach the engine (on the desktop, a link
  to Serve on the network). Then one card per coding agent found on the computer, with its state
  (Not connected, Connected, Connected out of date, Connected changed by you) and one action:
  **Connect**, or **Disconnect** (with **Update** when out of date). Connect never makes this
  engine the agent's default: while connected, the card shows the command that starts the agent on
  it, with Copy (`claude --settings ...`, `codex -p bmoe`, `pi --model bmoe/local`, ...), and the
  person's other sessions of the agent keep their own model. After Connect, the card says so and
  where the copy of each changed file is kept; after Disconnect, that its settings are back and
  which ones it kept because the person changed them. A key note says where the engine's key is
  read from, never the key. Folded: **What Connect changes** (the files) and **Set it up by hand**
  (the snippet with Copy). The agents not found are one compact list below (Get it, Connect), and
  the apps set up by hand come last, as cards with their snippet.
- **From any other device.** A banner says the page is used from another device, that Connect
  changes settings only on the engine's computer, and that the settings shown already point at
  the address this device reaches it at. Every agent is a card with its snippet, Copy, where to
  get it and, with a key, the variable to set. No button changes anything.
- **On a device with no home folder** (a phone's own server): a note, and the settings to copy.

## Settings

What it is: the engine tunables a person sets, rendered from the parameter table, and the settings
that are the UI's own. On the web and the desktop, five sections (`#/settings/<section>`), the
fifth Metrics, which every front-end always has (#465): a list of the sections at the left, the
open one beside it (in a narrow window the list becomes a row above it). The phone apps show one
page of cards instead (below). Every setting is a row that
reads as a sentence, its label and its help, with its control at the end: a switch for on and off,
a menu for a number or a choice, a field for free text (a path, a name). The menu and the field go
under the words.

- **General.** Appearance: the theme, a segmented control (System, which follows the device, or one
  of the palettes: Mist, Ink; [design.md](design.md)), and the text size (90, 100, 110 or 125%), kept
  on the device. Inside the desktop app, the app's own
  preferences through its bridge ([desktop-app.md](desktop-app.md)): keep running in the tray when
  the window closes, notifications, the interface size, and the port (a new one restarts the
  engine).
- **Providers.** The saved online chat services ([agent.md](agent.md#providers)): name, address,
  model names, whether a key is saved. Add, edit and remove (asked once). The key field is
  write-only: it is never filled from the server, and left empty it keeps the saved key.
- **Graphics and updates.** The graphics backends this engine registered, the packs the release
  offers that apply to this machine (Install, with progress, then a restart: by the app, or by the
  person in a browser) and the others folded; and Check for updates, which reads the release feed
  only when pressed and, in the app, downloads the checked installer and installs it. The phone
  apps have the same button at the end of Settings (Android's sideloaded build only: a store
  updates the Play one); a newer release opens its page, since the feed carries no installer for a
  phone.
- **Engine.** The rows of the parameter table about the answer (`group_place: answer`), below. The
  rows about how this machine runs it are in the Wizard's Choices, which a card here opens, and in
  Advanced settings. A link to one of them opens its step in the Wizard on the phones and its row here on the web.

- **From the table** (`GET /api/params`): one fold per group, in the table's order
  (`group_order`), titled with `group_label`, its row count and its one line of `group_help`; on
  the web the folds lie on the page with a hairline between them, on the phones each is a card.
  A row is its label, a "?", and its control: no line of help on the page. The "?" opens a dialog (a
  sheet on iOS) with what the setting does, what the value does (Higher and Lower for a number, On and
  Off for a switch: `effects`), the longer `details`, why the plan chose the value in force, and the
  setting as the command line takes it (`flags`). A Wizard step's "?" does the same for its group. A
  row the person set shows what it adds to the command line under its label. Other words on a row say
  only what is wrong: a refused value, a device with a verdict, or why the plan could not follow the
  choice and what runs instead (`unmet`). A switch is a switch. Every row that lists `choices` is a menu, numbers included: Automatic first with what it
  comes to now ("Automatic (now: 4 GiB)"; Default on the rows about the answer), then the values that
  fit this machine, then Custom to type another (`custom`). A row that names a file made for the model
  (`file`: a projector, a LoRA adapter, a draft model, an MTP head) lists the ones found, by their names, then "Choose a file…", which
  opens the system's file picker; the phones copy the picked file where the engine can open it. Only a
  browser, which cannot name a file of the machine that runs the engine, takes a path there. A row whose
  choices may hold together (`multiple`: the cards the answer is written on, the devices the engine may
  use) is a list of ticks: Automatic ticked leaves them to the plan and shows what it holds; cleared,
  they are the person's. A row with no `choices` is a field.
  A group marked `group_read_only` (the model file, chosen on the
  Models screen) shows its value with no control.
- **No words in a narrow column.** A row's name and "?" stay on one line; a control that does not fit
  beside them goes under them whole, and every other word on the row (the command, a warning) has the
  row's full width. The Wizard's map and its "Why this plan" steps stand side by side only where each has
  a line worth reading, and stack otherwise. On Android two shared pieces hold the rule for every
  screen (`ui/Components.kt`): `TextWithAction`, a text whose one button goes under it when the text
  would keep less than half the width, and `Actions`, several buttons on wrapping lines of their own.
- **No Save button for the form.** A switch or a menu saves at once. A typed value saves by the
  check (Save on the web) beside the field, shown while the text differs from the saved value, by
  Enter or Done, or on leaving the field. Never on a pause: a pause saves a value still being typed
  ("0" on the way to "0.5"). A text that is no number, or is outside the row's bounds, is not sent,
  and the reason shows under the field. The same on the web, the desktop and the phones.
- **Only what a person sets.** A form shows the rows the table marks `form`: every basic row,
  every advanced row of a group that decides the answer rather than its speed (Sampling and Quality
  trades: top-k, top-p, the context's precision, the active experts, cold-expert dropping),
  and the few deeper ones a person picks rather than the plan (which devices, speculative drafts).
  No level filter and no search: every group starts closed, with its row count.
- **Set by you.** First of the engine's cards, closed, with its row count, there only while the person
  has set a value: every one of them, the Wizard's included, drawn with the same row as everywhere, to
  change or give back; "Reset all my values" is at its foot. The list is taken as the card opens, so a
  row set or reset while it is open stays where it is.
- **Advanced settings.** Below the groups, one fold, closed, with its row count: every other row a
  client may set (all but a path, given at launch), in the same groups and the same order, the rows
  about how this machine runs the model among them. With the cards above it, the page holds every
  setting once. An experimental or debug row says so with a chip. A link to one of these rows opens the
  fold and its group.
- **A row keeps its place.** Setting a value never takes its row from its card: Set by you lists it
  as well. A closed card says how many of its rows the person set ("2 set by you").
- **Deep links.** `#/settings/<key>` lands on that row: its group opened, the field scrolled into
  view and focused. The Wizard's decisions and the
  context warning link this way.
- **Whose value it is.** A chip on the rows the person set, Set by you; the others say Automatic
  (Default on the rows about the answer) in their menu. A value the person set has one way back, "Back to automatic", which removes it so the
  plan's or the default applies. "Reset all my values" removes them after a confirmation: `user_keys` less the server's launch flags
  (`launch_keys`) and less a read-only group's rows (the model a load chose), counted as such. A row whose value changes the reply
  is marked as such, and "needs reload" marks only a row
  whose value differs from the loaded session's (`reload_keys`); any such change raises a banner
  with Reload.
- **A configuration that does not validate** is kept (a form mid-edit is often briefly invalid),
  shown with the server's reason, and a load is refused until it does.
- **The UI's own** (besides General; inside the desktop app, Serve on the network is General's first
  card, the same card), on the phone: **Serve on the network** first, a card of its
  own whose closed header says whether it is on and at which address; open, the switch, each
  address on the local network to copy, with the port the server took, the key (hidden until shown,
  copyable, replaceable with New key, which restarts the engine), the line a client needs (base URL
  and key), a Port field (empty for the server's default; it says where the engine went when the
  port chosen is in use; a change restarts the engine) and a warning that the traffic is unencrypted. Then **Appearance**: the theme (System or one of the palettes, as on the web).
  Then the engine's cards, **This app** (Stop/Start engine), the updates, and **Metrics**, always.
  Never an engine parameter.

## Metrics

What it is: what the engine measured about its own work, live and recorded: a section of Settings,
always there. A calm monitor: four
figures with their recent history (answer speed, disk reads, memory in use against what is free,
how often what a token needed was already in memory, with the cache's size), where a token's time
goes as one bar, then the last answer's account, and what each figure means (a folded list, not
tooltips). With streaming on, the account carries the cache's own figures: how much it holds against
the most it may hold, the parts it let go and read again per token (`cache_rereads` over `tokens`),
and the disk wait per token in milliseconds (`flash_wait_s_tok`), the three that told a slow run's
cause from the command line alone. Before any answer it says so, with the rate the plan expects, instead of empty figures.
With no model loaded it says so and leads to Models; a model loaded without streaming says which
figures it cannot have.

- **The live card.** For the current or last generation: the rate (the last token's while
  generating, the run's average after), and each token's wall time split into the four terms the
  engine measures or leaves unclaimed: compute, flash wait, cache management, unattributed
  ([telemetry.md](telemetry.md)); CPU busy share and major faults per token; the cache hit rate;
  after the run, the prefill rate, time to first token, the bytes streamed and the cache's
  resident size against its budget; under speculation, what the guesses bought. The figures come
  from the `token` and `done` events and nowhere else.
- **Records.** The server writes one per-token CSV per loaded model once **Record** is on (off by
  default, the switch at the top of Records, beside the files it writes;
  [server-api.md](server-api.md#metrics-records-and-the-engine-log)). Every UI lists them, shows one
  with its configuration preamble and per-turn summaries, correlates columns of one file, compares
  one column of two files on one axis, and downloads or shares a file. A glossary names every
  column and every configuration key.
- **Engine log.** The engine's last lines, as the server keeps them (`GET /api/log`), with Copy and
  Download on the web and Share on a phone. The Android app also keeps every line its server wrote
  during this start and the one before in a file, whether or not Record is on, and shares those: its
  server is a process of its own, and a phone that went down while loading leaves no in-memory
  tail; the start after is the one that comes next, so it keeps the earlier file beside its own.

## What is deliberately not a screen

- **A login.** The server is a local program for one person; on the network it is one key.
- **A model editor.** The catalog is data in the repository; a model is a file.
- **An engine console.** What the engine prints goes to the server's log; the UI shows the
  state, the error and the figures, which is what a person acts on.

## The phone apps: chat, not the agent

The Android and iOS apps start their server with `--chat-only` ([agent.md](agent.md)): their
conversations are the server's, through the same routes and events, but plain chat. A small model on
a phone is not an agent; the agent is the desktop's. What that leaves out of the screens above, and
only that:

- **No agent.** No workspaces, mode, model route or providers in the composer; no tool calls,
  approvals or file preview in the transcript; no Skills, Tasks or Server & apps screens,
  and no notification of a run. The conversation list is by date, with the same title search, its
  rows marked while they are being answered or after an error.
- **Messages as above.** The person's text with Copy and Edit and send again (on a long press),
  the answer as Markdown with its reasoning folded above it, a Copy on each code block (above the
  code, with its language), Copy under it and Answer again on the last one, the server's notices, Stop, Thinking per message behind the composer's + where the model can think, and the System prompt from the top bar (none under
  `--chat-only`, and it says so). Choose from options stays, in the composer, and so does
  Image: the composer's + offers an image from the photos or the camera, disabled with the reason
  while the loaded model reads none, and a message shows the images it carried.
- **The empty chat** says the model runs on the phone and leads to Models while none is loaded.
- **Serve on the network** (Settings) is the address and key a client of the phone needs; there is
  no client configuration to write on a phone.
- **The conversations the apps used to keep** are handed to the server once, on the first launch
  that reaches it, and the local copy is deleted only once the server's answer holds every message.
