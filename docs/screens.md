# One experience, three native UIs: the screens

Every UI of this project (the web UI the desktop app and the server show, the Android app, the iOS
app) is a client of the same `bmoe-server` API ([server-api.md](server-api.md), the agent's routes in
[agent.md](agent.md)) and shows the same screens: conversations, Models, Plan and Settings (with
Metrics inside it), and a first-run setup; the desktop's conversations are the agent's, with Skills, Tasks and
Connect apps beside them, and the phone apps are chat apps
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
are in English; the web UI keeps its words in one dictionary, and a key the code names that the
dictionary lacks fails its tests.

## Layout

- **The sidebar** (on a phone, a drawer behind a menu button in the top bar): the mark and the name;
  New conversation, the column's one filled button; a search over conversation titles; the way to
  every other screen, one column, the machine first: Machine, Models, Skills, Tasks, Connect apps,
  Settings; the conversations the server holds, each
  workspace's together under its folder name, then the plain chats by date (today, yesterday, the
  previous 7 and 30 days, older), each row with its title, when it was last updated, and its state
  (working, needs you, stopped with an error) instead of the time while it is not idle; rename and
  delete on each row, delete asked twice. At its foot, the engine card: Moe in the engine's mood
  ([design.md](design.md), "The mascot"), the loaded model and the engine's state in words (it leads
  to Models). On the desktop it folds to a rail of icons, remembered.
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
model's name, a running download; ready, "private, on this computer"; no figure), with a banner over the screen for what asks for attention: an unreachable server,
a load under way (with its seconds, the only place a load is announced) or failed, the context
warning below. On a phone app it is one line over the screen only while there is something to
know or act on (the rows below); a model ready shows nothing there, and no line at the top of a
conversation says what the engine does. An answer being written that the screen shows has its Stop
in the composer and nothing over the screen; one the screen does not show (a network client's, or
the open conversation's while another screen is up) is said, with Stop, on every UI: the banner on
the desktop, the line on a phone.

| State | Shown as | What the UI offers |
|---|---|---|
| server unreachable | "Engine not running" (phone: with the first line of why) | start it (phone), wait (desktop reconnects) |
| `empty` | "No model loaded" | the way to Models |
| any, a download running | "Downloading 42%" (or "2 downloads 42%"), beside the state | the way to Models |
| `loading` | "Loading model…" (with auto-plan: "Planning, then loading…" where the UI can tell) | nothing; a load is not cancelled |
| `ready` | desktop: the model's name, "ready"; phone: nothing | everything |
| `ready`, `generating`, an answer the screen shows | desktop: the model's name, "generating"; phone: nothing | Stop, in the composer |
| `ready`, `generating`, an answer the screen does not show | "Writing an answer" | Stop |
| `error` | "Engine error", the message | the way to Models, to load again |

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
  its reasoning folded above it ("Reasoning", open while it streams). Under a finished answer: Copy,
  Answer again on the last one (the last question sent again), and, on the local model, **the
  answer's figures** from the turn's own summary as one quiet line after those actions:
  `tg 12.4 tok/s · pp 140 tok/s` (the writing speed and the prompt-reading speed). It opens to every
  figure in plain words with a line saying what it measures: Answer speed (against the rate the plan
  expected, when it predicts one), Found in memory, Waiting for disk, Reading the message, Context
  used `900 of 16,384 tokens`, Guesses kept under speculation, Stopped; then links to the Plan and to
  Metrics. A disclosure, never a tooltip: a finger and a keyboard reach it. The answer itself sits on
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
  one message rather than the conversation is behind one **+**: **Reasoning** where the local model
  has a switch for it, **Attach an image** (below), and **Pick from options** (below, "Choose");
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
- **The live line.** While an answer streams on the local model, under that answer, where its
  figures will land: the live `tg`. When the answer ends its line takes over in the same place. The
  full card is in Metrics.
- **The head.** Over the conversation only what it adds: the folder, the mode, the system prompt
  and the preview, after the conversation's title (cut with an ellipsis when long). No line of what
  the engine is doing (the model card says it). On a phone the top bar names the conversation, since
  the drawer is closed there; on the Android and iPhone apps, while the open conversation is being
  answered, the loaded model's name (its file's, without `.gguf` or a shard suffix) sits under the
  title in small muted words.
- **Before the first word.** Where the answer will be, while a round runs and nothing of it shows:
  the logo breathing (still when the person asked for less motion) beside a few words on the stage,
  "Reading your message…", "Still reading: a long message takes a while…" after 10 s, then
  "Thinking…", and while the prompt is read a thin bar in the `seal` colour that fills with the
  engine's own count (the `prefill` event, docs/server-api.md). No figure, and no bar for a prompt
  under 256 tokens, read in a blink. The same on the web UI, Android and iOS.
- **An empty conversation** reads from the left: who answers (Moe in the engine's mood, the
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
answer, in the steps the screen marks as such (1 Pick a model · 2 Download · 3 Start, after a Graphics card step where one applies; the current
one filled, the done ones checked), the step following the model's state, never a button. Over them
the mascot, "A private AI on this computer" (on a phone, "this
phone"), one line on what it is ("Big models run here, and nothing you write leaves this computer.
Setting up is one download."), and the machine in one muted line (memory, processor threads, the
graphics the plan saw).

0. **Graphics card**, only where a graphics pack applies to this computer and is not installed
   (`GET /api/backends?refresh=1`, read when the screen opens: a first run is online anyway). It
   becomes the first step: what the card gives (faster answers than the processor alone), the pack
   by name with its size, one button to install it, and "Skip: use the processor". The app restarts
   the engine by itself after the install; a browser says to restart it. Elsewhere a line under the
   machine says what the graphics are: ready, with the backends in use and nothing to install; a
   pack installed; or no card found, with where to get a driver (the maker's site) for an NVIDIA or
   AMD card the engine could not see. The phone apps carry their backends inside and skip it.
1. **Pick a model**: first that any gguf model runs here, with two buttons, one for gguf files the
   person already has and one to find a model on Hugging Face; then, under "Suggested for a first
   run", every model the catalog ships in the model advisor (below, under Models): each checked
   against this machine, two at a time, and ordered by fit and the balance of size and speed; the
   largest whose file is no larger than the memory is picked, or the smallest where none is. With
   one model in the catalog, that one alone. The model picked is checked by the server first
   (`POST /api/models/inspect`: its header against this machine, the check the Models screen runs
   before a Hugging Face download), and the answer stands under the list in the server's words and
   colour: "Checking <model>…", then one plain sentence (`verdict.summary`, coloured by
   `verdict.tone`), the disk it needs, and "How it was checked" opening the engine's own line and
   memory sentence. A card whose model was checked keeps a mark in that colour. No size is turned
   into a claim on the screen; a speed appears only where the machine has been measured (the
   check's `estimate`), and on a first run it has not. Download waits for the answer and stays off where the server says the model cannot be
   downloaded; a check that could not be made (no connection) says so and holds nothing back. The graphics backend pack shows here only where one
   applies (`GET /api/backends`). One primary button: Download, with the size (Resume, for a
   partial file).
2. **Download**: its progress, the time left and the rate, measured over the last 20 seconds of the
   download's events ("about 12 min left · 9.8 MiB/s"; "Measuring the speed…" until it can say), a
   line saying the model loads by itself when it ends, and Pause. A paused download stays on this step,
   reopened as such (the screen picks a running download, then a paused one, before its
   suggestion): what is already here, Resume, and "Pick another model". A download started from
   Hugging Face in Models shows here the same way.
3. **Start**: when the file is on disk the model loads by itself (once per visit) and the screen
   says so; the conversation opens when the engine reports the model ready, not before. A failed
   load says why, with Try again.

Under the steps, always: "Already have gguf files? Add their folder" (Models, on adding a folder),
"More models, or one from Hugging Face", and Skip. The first conversation then offers three
questions to try, each sent with one click.

## Models

What it is: what is on this device, how to get a model onto it, and which one is loaded. One
list, a guided way to add to it, and nothing else. Once a model is on the device, the way to add
one (Get another model, the Hugging Face field) comes first, above the list: finding a model is
what a person opens this screen for.

- **For this computer: the model advisor** (web UI and desktop app), first. Every catalog entry
  checked against this machine before any download (`POST /api/models/inspect`, two at a time,
  answers kept for the visit and shared with the first run): one row each with its size in words
  (`model.size_text`), the server's verdict in its colour, and, once this machine has been measured,
  the words a second the plan's rules price it at here (`estimate`). Three orders: Balanced (what
  runs here first; among those, the ones at reading pace or faster, the largest first; then the rest
  by speed), Best answers (the largest first: more parameters, then more bits each, a rule of thumb
  the screen says is not a score) and Fastest. Over the list, where speeds are priced, a chart of the
  same rows: across, words a second here; up, parameters; both on log scales, with the reading pace
  marked; a point in its verdict's colour, a tap selects the row. Each row carries its action
  (Download, the size; On this computer; Downloading).
  Beyond the shipped catalog, the advisor's store also asks the server for the models it discovered
  at the publishers `catalog/sources.json` names (`GET /api/discover`: fresh within six hours,
  refreshed in the background, the last answer kept offline, with no list edited by hand) and
  queues each for the same check, by its id; one is added with `POST /api/hf/add` at the commit it
  was found at (`docs/server-api.md`, `GET /api/discover`).
- **Your models: one list.** What the server lists (`GET /api/models`): the models on the device
  (`local`) and the catalog's entries, merged by file, so a model the catalog downloaded is one row,
  not a file row and a catalog card. A row has one state and one primary action for it:

  | State | Shown with | Primary action |
  |---|---|---|
  | Available | size, quantisation, why you would pick it | Download |
  | Downloading | one progress bar over the whole entry, shards included | Cancel |
  | Partly downloaded | what is already here, of the whole | Resume (X of Y GB), Delete partial |
  | On this device | size, architecture, whether this build streams it | Load |
  | Loaded | the same | Reload, Unload, Go to the conversation |
  | Shards missing | which set, how many shards it should have | Download, where an entry has the rest |

  Beside it, Delete for a model in the server's models directory (never while loaded or
  downloading; a split set deletes as a unit, every file the server listed for it; asked twice), and
  Forget for an entry added from a repository or a link (its files stay). The other places a model
  can sit on the phone (adb-pushed, shared storage) are directories the app hands the server at
  launch (`--scan-dir`), listed the same way and loaded in place, with the folders directly inside
  each (a split set in a folder of its own); the server deletes nothing there, and the phone's app
  deletes what it may write. Catalog entries with nothing on the device and nothing started are
  suggestions, at the bottom of the same list, not a second grid; an entry whose model and
  quantization are already on disk under another publisher's file name (the end of the name
  matches) is not suggested. Files the server says are not
  models (`role`: a projector, a draft head) are listed apart, after the models, with what they are
  and no Load. Where the models directory is, and which scan directories are listed, sits behind a
  "where models live" disclosure.
- **Nothing here yet.** With no model on the device and none coming, the screen opens on "Already
  have gguf files? Add the folder that holds them", which opens the folders on adding one (the
  system's folder dialog in the desktop app, a focused path field elsewhere; `#/models/add-folder`
  links there, as the first-run setup does), then three steps:
  1 Find a model, 2 Check it fits here, 3 Download, then Load; with the Hugging Face field inline,
  the catalog's suggestions as one-click Downloads and the direct link below. A first visit with
  nothing on the device opens on the first-run setup instead ([First run](#first-run)).
- **From Hugging Face: Find, Pick, Check, Download.** A model's name, or a repository id or its
  URL, in one field, and the steps shown as such, the current one marked (`docs/server-api.md`,
  "Models"). Find: a name searches the site and the repositories found are offered, the most
  downloaded first, a gated one marked, with the date it last changed; a repository is listed.
  Opening a result keeps the search: "Back to the results" returns to the same list, with the
  field still holding what was searched, so another repository is one tap away.
  Pick: every gguf it holds, split sets as one model, with quantisation, size and whether every
  shard is there, and the files whose names suggest a projector or a draft head folded apart after
  the models. Check: the model's header read through a range request before any download, and the
  verdict as a headline, the server's own line coloured by its code (`verdict.headline`,
  `verdict.fit`: fits here, runs without streaming, will not fit, not a model), then the facts:
  architecture, experts and top-k, layers, what stays resident and what streams, the disk needed
  against what is free, the resident floor against what this process may hold with the loaded model
  given back. Download: one button, the model becomes a catalog entry and its download starts; its
  row in Your models is scrolled into view, carries the progress, and turns to Load when it lands.
  A token field for a gated or private repository, used for the requests and kept nowhere.
- **Loading.** A load started here ends in the conversation once the model is ready (not after a
  failure); while it runs the screen shows the measuring stages, and the one banner over every
  screen says what is happening and for how many seconds. The UI
  shows what the server answered, reads no gguf and keeps no threshold of its own.
- **Any other model.** A direct https link to a gguf (or to any shard of a split set), which the
  server makes a catalog entry downloaded like the others (`POST /api/models/url`); on the phone,
  also a file picked from the device and imported.
- **Downloads everywhere.** A running download shows in the status line on every screen (how many,
  and the share done), and leads back here. The desktop server downloads for itself; the phone's
  app does the transfers, resumable, surviving the app being killed.
- **Loading.** With auto-plan on (the default where the planner is built in), Load unloads the
  previous model, measures the machine, applies the plan, then loads; the status line follows.
  A model this build does not stream loads with streaming off, and says so.

## Machine (the plan)

What it is: the machine, the model and every decision the hardware planner took between them, told
as a chain a person can follow and change. The navigation calls it Machine; the route is still
`#/plan`. Under the title, "For <model file>" names the model (the plan's own `model` while one is
shown, else the one a load would open, else the loaded one), with Change leading to Models.

The web UI and the desktop app show it as below. The Android and iOS apps still show the earlier
layout (the summary, the memory cells, the device rows and the grouped decisions, kept further down
this section) until their screens follow.

One layout for every machine. A phone with an NPU, a laptop with shared graphics, a desktop with a
card and a server with only cores show the same blocks in the same order; what changes is what the
lists hold. No block has a case for a device, a system or a vendor, and every word comes from the
server beside a code a UI colours by.

- **Opening it measures nothing**, as before: the plan lives in the engine state, read with
  `GET /api/plan?cached=1`; Measure is always the person's tap. One banner for what went wrong, the
  stages of a running measurement, the Auto switch, and a badge saying which plan this is (the one
  the model runs, the last one measured) beside Measure again.
- **1. Why it runs like this.** Four cards in a chain, each leading to the next: the free memory
  (`host.text`: what the machine has and what a model may hold now), the model (`model_facts`: its
  size, its parameters and those each word uses, the bits each takes), the plan's verdict
  (`summary.sentence`, with the decline reason or the regime's reason under it) and the speed
  (expected from `predicted`, measured from `measured` with `speed_check` once the model has
  answered). Under them, two bars on one ruler: the machine's whole memory (what the system and
  other apps hold, each ledger row of the host pool, what stays free) and the model's file (the
  part the run keeps in memory, the rows marked `weights` on every pool, and the part read from
  storage as it writes), with a mark where the memory ends, so a model larger than the memory reads
  as longer than it.
- **2. What does the work.** The machine as plates, left to right: the storage (its measured rate,
  that it holds the model, and whether the model streams from it or loads once), an arrow saying
  which, the memory (its size, what is free, each row the plan holds there), the lanes (which device
  reads the prompt, which writes the tokens), and one plate per device: its picture, its name as the
  system gives it, its backend and rate in words, its badge and why. A picture is the server's
  (`picture`, from `catalog/devices.json`): a photograph of the family where one is listed (the
  credit and licence under it, linked to the source), else a drawing of its kind; the storage and
  the memory have photographs too. Photographs are added with `scripts/device-photo.py`
  ([server-api.md](server-api.md#get-apiplan)). A device the run does not use is drawn faded.
- **3. Every decision, yours to change.** The plan's decisions that are parameters, numbered, in the
  plan's order: those a settings form offers first, then the deeper ones folded. A step shows the
  setting's label, its value in words, where it came from (Measured here, Worked out, Rule, Your
  setting, Not measured yet) and the brief. Change opens the setting's own control, drawn from the
  parameter table (a switch, choices, a slider with the number beside it, the table's special
  values), and every change is priced as it is made (`POST /api/plan/try`): the plan it would make,
  in a sentence, and its effects, speed against the automatic plan with two bars, memory against
  what is free, a warning for a setting that changes the answers and the settings the rules moved
  around it. The panel's edge takes the worst tone. Keep this stores the value as the person's
  (`PUT /api/config`), Back to automatic gives it back to the plan; both apply at the next load.
  Under the steps, folded, the notes that are no setting, and Apply plan.
- **4. Recent runs.** The runs this server made (`GET /api/runs`): the model, automatic or by hand
  with the settings the person changed, the speed expected and the speed measured.
- **For developers**, folded: anything the table cannot hold, the command line, Copy diagnostic and
  the link to how the planner decides.

### The earlier layout (the phone apps)


What it is: what the hardware planner measured on this machine and what it decided for the
chosen model, with the fact behind each knob. Under the title, "For <model file>" names that model
(the plan's own `model` while one is shown, else the one a load would open, else the loaded one),
with Change leading to Models; with none, the screen says to choose one first.

One layout for every machine. A phone with an NPU, a laptop with an integrated GPU, a desktop with
a discrete card and a server with only cores show the same blocks in the same order; what changes is
what the lists hold. Device names are shown as the plan reports them, and no block has a case for
a device, a system or a vendor: a badge's colour follows a device's role, a bar's colour a row's
position. Every word on the screen, down to a badge and a stage of the measurement, comes from the
server beside a code; a UI reads the code for a colour and shows the word, so the three UIs say
the same thing and a stage or role added later reaches them all unchanged.

- **Opening it measures nothing.** The plan lives in the UI's engine state, not in the screen:
  read (`GET /api/plan?cached=1`) when the server is reached, again when a session opens and
  again when a turn ends, whichever screen is open. So the screen opens on the plan the loaded
  model runs with, else the last one the server holds, marked as the last measured, and its
  measured figures land when the answer does; with none it says so, with Measure. Measuring is
  always the person's tap.
- **One banner for what went wrong**, first: a failed read, a failed Apply, or a plan the server
  could not make, with Measure again beside it. Then the stages of a running measurement.
- **Auto-plan.** A switch, above the plan: plan before every load. Off, a load uses the settings
  as they are.
- **Summary.** The plan's verdict (`summary.sentence`: "Experts stream from flash, with a
  7.1 GiB cache"), the machine line, the lanes (which device computes the prompt and which the
  tokens) in one line, and three figures side by side under a rule (no box inside the card): answer
  speed, expected from `predicted` and, once the
  loaded model has answered, measured from `measured`, with the server's comparison
  (`speed_check`: `+26%` against the expected rate while close, `84x` once more than 2x apart) when
  the model runs this plan (`from_last_load`) and the expected figure as a plain line otherwise (the last plan
  measured by hand is not the one running); the cache hit rate the plan credited
  (`predicted.cache_hit_pct`, the cost model's own), measured with a mark at the credited one; and
  the memory held against what the process may hold (the host pool of `memory.pools`). The API's
  `predicted.s_per_token_worst`, the cost model's bound with nothing resident, is not drawn: it is
  in the diagnostic. Apply and Measure again sit together under the figures, the only place they
  are, and Apply lists what it changed, each row linked to its setting. A plan measured with a
  model loaded carries the server's warning: it is sized for a smaller machine.
- **Memory.** One row of 40 cells per pool (`memory.pools`, [design.md](design.md), "The
  signature"): every row the ledger holds, then what is free,
  against what the process may hold; each row named, sized and marked when locked, and coloured
  by its place from the series palette ([design.md](design.md)), so neighbouring parts stay apart. A row held in
  turn with the cache is a sentence under the bar, not a segment.
- **Devices.** One row per device the plan saw, the host first among equals: named as the system
  names it (`description`), its engine id under it; its rate on a prompt as cells scaled to the
  fastest device measured, a caption over the list saying what the cells measure, the rate in words
  under them, a badge for what it does (`Prompt`, `Tokens`,
  `Layers`, combined) or why it does nothing (`Not used`, `Wrong results`, `Unusable`), and the
  reason in a sentence. With no device beyond the host, one line says which of the three it is: the
  build carries no backend for one, the backends it carries found none here, or nobody looked.
- **Decisions, grouped.** The settings the plan decided (open), the ones it left (the person's
  own, or unmeasured), and the notes that are no setting: regime, placement, memory use and each
  of the cost model's notes under its own name, from the server's `label` (folded), each with a
  count. A row shows the knob's settings label, its value and where it came from, in words
  (Measured, Worked out, By rule, Set by you for a value the person set and the planner left alone,
  Not measured: `measured`, `derived`, `policy`, `operator`, `unprobed`), and a chevron that says
  it opens; opening it shows the decision in one short line (`brief`), the full account
  behind Why, and a link that lands on the setting itself (`#/settings/<key>`: its card and fold
  open, the field focused). The two folded groups say in a line what they hold. A plan that set
  nothing says so in a sentence under the heading.
- **Measuring.** While the probes run (Measure, or an auto load), the stages from `plan_progress`:
  done, running, how many to go. Never a blind wait.
- **Actions.** Measure again (the probes run again: storage reads, a matmul on every device; on a
  phone it takes a while and never starts on its own), Apply (the plan's values go to the settings
  without becoming the person's), the command line, and Copy diagnostic: the command and the
  planner's whole account (`explain`) on the clipboard, for a bug report. The account is not shown:
  every line of it has a worded twin on the screen. Beside it, a link to how the planner decides
  ([hardware-planning.md](hardware-planning.md)). With nothing loaded and no plan to show, the
  decisions the settings carry from the last applied plan, grouped the same way.
- **With nothing loaded**, the decisions the configuration carries from the last applied plan are
  shown, grouped the same way, so the screen is never empty after a plan has been made.

## Skills

What it is: the instructions the agent follows when a job calls for them ([agent.md](agent.md#skills)).
One row per skill: its title, what it is for, where it comes from (Included, Yours, From a folder),
and a switch. A person's own skill can be written (name in kebab-case, when to use it, the
instructions), changed and deleted (asked twice); the others can be read. Empty, the screen says
what a skill is for and offers New skill.

## Tasks

What it is: a prompt that runs on a schedule as a conversation ([agent.md](agent.md#tasks)). One
row per task: its name, its folder and mode, its schedule in words ("Every weekday at 08:30",
"Every 2 hours", "Once, 3 Nov 2026, 09:00"), when it runs next, when it last ran with its outcome
and a way into that run's conversation, a switch to pause it, Run now, Edit and Delete. The editor:
name, what to do, when (Once with a date and time; Repeat every so many minutes, hours or days;
Every day at a time; Some days, picked, at a time), the folder, the mode (Read only by default, and
a line on what each mode means with nobody there to approve) and the model. The schedule is said
back in words as it is set, and a schedule that cannot run says what is missing. Runs update the
list live (`task` events).

## Connect apps

What it is: the coding agents and apps the server can serve, with the exact settings for this
server ([agent.md](agent.md#connecting-other-apps)). One card per client: how to connect it, the
settings file when there is one, the snippet with Copy, and, where the server may write the file,
Write settings, asked once, then the file written and the backup kept beside it.

## Settings

What it is: the engine tunables a person sets, rendered from the parameter table, and the settings
that are the UI's own. Five sections, each a tab (`#/settings/<section>`), the fifth Metrics, always
there on every front-end (#465):

- **General.** Appearance: the theme (System, which follows the device, or one of the palettes: Mist,
  Ink; [design.md](design.md)) and the text size (90 to 125%), kept on
  the device. Inside the desktop app, the app's own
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
- **Engine.** The parameter table, below. A link to one parameter (`#/settings/<key>`) opens it here.

- **From the table** (`GET /api/params`): one card per group, in the table's order
  (`group_order`), titled with `group_label` and its one line of `group_help`. Each row has its
  label, its help text, its control by type (a switch for `bool`, a menu for `choice`, a field
  with its unit for `int` and `float`, `auto` accepted where the row says so). A group marked
  `group_read_only` (the model file, chosen on the Models screen) shows its value with no control.
  Under a number: its unit, the name of a special value when the field holds one ("= off"), and
  the typical range ("usually 2 to 8"), never the type's limit; the limits appear only when a value
  is refused. The help's first sentence is always shown, the rest and the special values on demand.
- **No Save button for the form.** A value is saved as it is set: a switch or a menu at once. A
  typed one: on the web when typing pauses (400 ms, a value that already parses); in the apps by
  the check beside the field, shown while the text differs from the saved value, by Done/Return,
  or on leaving the field. The apps do not save on a pause: the field is rebuilt from the saved
  value, so a pause that saved "0" on the way to "0.5" took the text from under the person typing.
- **Only what a person sets.** A form shows the rows the table marks `form`: every basic row,
  every advanced row of a group that decides the answer rather than its speed (Sampling and Quality
  trades: top-k, top-p, the context's precision, the active experts, cold-expert dropping),
  and the few deeper ones a person picks rather than the plan (which devices, speculative drafts).
  No level filter and no search: every card starts closed, with its row count.
- **Advanced settings.** Below the group cards, one fold, closed, with its row count: every other
  row a client may set (all but a path, given at launch), the ones the plan usually decides, in
  the same group cards and the same order: the prefill device, the compute devices and backends,
  layers per device, the caches, the reads, the experimental and debug rows. An experimental or
  debug row says so with a chip. A link to one of these rows opens the fold and its card.
- **Set by you.** First among the cards, shown while there is any: every value the person set, in
  or out of the form, in table order, each with its way back (to the plan's value or the default).
  A row the person set lives there and leaves its group, so each row appears once; a reset sends it
  back.
- **Deep links.** `#/settings/<key>` lands on that row: its card opened, the field scrolled into
  view and focused. The Plan screen's decisions and the
  context warning link this way.
- **Where a value came from.** One chip per row: `default`, `from the plan`, or `set by you`. A
  value the person set can be reset; where the plan decided a different value, the row offers
  "Use plan value" instead, which removes the person's value so the plan's applies. "Reset all my
  values" removes them after a confirmation: `user_keys` less the server's launch flags
  (`launch_keys`) and less a read-only group's rows (the model a load chose), counted as such. A row whose value changes the reply
  is marked as such, a per-request row says "per message", and "needs reload" marks only a row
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
  Then **This app**: Stop/Start engine. Then **Metrics**, always. Never an engine parameter.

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
- **Records.** The desktop server writes its own per-token CSV when launched with one, which the
  web UI does not read yet; the phone writes one per loaded model from the same events, in the
  same shape, once **Record** is on (off by default, the switch at the top of the phone's Records,
beside the files it writes). The phone's screen lists them,
  shows one with its configuration preamble and per-turn summaries, correlates columns of one
  file, compares one column of two files on one axis, and shares a file. A glossary names every
  column and every configuration key.
- **Engine log (phone).** Under the switch, a **Share** for the engine's own log: every line the
  server wrote during this start and the one before, kept in a file whether or not Record is on. A
  model that never finished loading leaves no CSV, and a phone that went down while loading leaves no
  in-memory tail; the start after is the one that comes next, so it keeps the earlier file beside its own.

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
  approvals or file preview in the transcript; no Skills, Tasks or Connect apps screens,
  and no notification of a run. The conversation list is by date, its rows marked while they are
  being answered or after an error.
- **Messages as above.** The person's text with Copy and Edit and send again (on a long press),
  the answer as Markdown with its reasoning folded above it, a Copy on each code block (above the
  code, with its language), Copy under it and Answer again on the last one, the server's notices, Stop, and the System prompt from the top bar (none under
  `--chat-only`, and it says so). Choose from options stays, in the composer, and so does
  Image: the composer's + offers an image from the photos or the camera, disabled with the reason
  while the loaded model reads none, and a message shows the images it carried.
- **The empty chat** says the model runs on the phone and leads to Models while none is loaded.
- **Serve on the network** (Settings) is the address and key a client of the phone needs; there is
  no client configuration to write on a phone.
- **The conversations the apps used to keep** are handed to the server once, on the first launch
  that reaches it, and the local copy is deleted only once the server's answer holds every message.
