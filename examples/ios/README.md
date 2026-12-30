# BigMoeOnEdge on iOS

Two apps, one engine:

- **The app** (`app/`, `BmoeKit/`): the screens every UI of this project has (chat, machine,
  models, settings with metrics inside it, [docs/screens.md](../../docs/screens.md)) in SwiftUI, over
  `bmoe-server`. An app on iOS may not start a process, so the app links the server as a library
  (`server/server.h`) and runs it on a thread of its own, then speaks the same HTTP API to it on
  loopback that the web UI and the Android app speak ([docs/application-framework.md](../../docs/application-framework.md)).
- **The harness** (`harness/`): `bmoe-cli` compiled into an app, one field for the command line
  and the CLI's own output. A measuring instrument, not a chat app.

**Status: both build and run in the simulator (CI compiles them there), and both have run on a
12 GB iPhone.** A contributor built the app from the v0.33.0 tag, signed by a free Personal Team with
the memory limit entitlement alone, and on the phone it loaded Qwen3.6-35B-A3B Q4_K_M with the plan
(about 65 s), drew the plan screen and chatted at 2.6-3.0 tok/s against the 2.9 the plan predicted,
with no crash (#235). Earlier harness runs on the same phone are what #304, #312, #318 and #320
corrected. It is experimental: two turns of chat are not a pressure-stability guarantee.

**TestFlight.** A contributor builds the app from chosen release tags on their own Apple account
and ships it as a [TestFlight beta](https://testflight.apple.com/join/fKks3qjJ), the first from
v0.47.2 (#235): the way to install it without Xcode.

## The app

```
app/
  Bridge/       EngineBridge.mm: run() on a thread, stop(), and the server's network for
                Hugging Face and a link's size on URLSession (the desktop runs curl). The only
                Objective-C++.
  Sources/
    App/        the entry point, the four tabs and the links between them, the status line
    Engine/     the server's life in the app: paths, launch, key, the state the screens observe
    Chat/       the conversations over the server, the transcript, the composer and the images it
                attaches, the answer's Markdown theme, choose-from-options
    Models/     one list of what is here and what the catalog offers, Hugging Face, a link, a file
    Plan/       the Wizard tab: the machine on the mat with the speed, the planner's decisions
    Settings/   the engine parameters a form offers, one card per group of GET /api/params, and
                the app's own
    Metrics/    the live card, the recorded runs with their Record switch, the engine's log:
                opened from Settings, where it always is
    Design/     the visual language (docs/design.md): the tokens over the palettes, the faces,
                the sheets, the mark (Palettes, Fonts, LogoMark, MatSpec and DevicePictures are generated
                by scripts/design.py from design/ and ui/public/devices; never edited by hand)
  MarkdownUI/   the image providers that load nothing, compiled into the vendored MarkdownUI
                in place of its network ones
  Resources/    the app icon, rendered from the mark by make-icon.swift; Fonts/, the bundled
                faces with their SIL OFL licences (put there by scripts/design.py)
BmoeKit/        the client side with no UI: the API client, the event stream, the conversations'
                shapes, the transcript the events build and Answer again, the move of the old
                local conversations, the decide request, downloads and their check, the models
                list, the settings cards, the plan's figures, metrics files, the theme choice and
                its migration. `swift test` runs it.
```

The screens follow [docs/screens.md](../../docs/screens.md) as the web UI does: Models is one list
where the files the server lists and the catalog's entries are merged by file, each row with one
state and one primary action. With nothing on the device and nothing coming, a first visit opens
there on the first run (`Models/SetupView.swift`, docs/screens.md "First run"): 1 Pick a model (every
catalog entry, the one picked checked by the server before its download), 2 its download with
the time left (`ETA` in BmoeKit), 3 the model loads by itself and the conversation opens once the
engine is ready, with three questions to try; Import a file, More models and Skip stay under it; Hugging Face is Find, Pick, Check, Download with the server's verdict as the headline; a
direct https link becomes a catalog entry on the server (`POST /api/models/url`, its sizes from a
`HEAD` the bridge asks) and its files download here like any other entry's. Delete goes through the
server (`DELETE /api/models/local/<name>`), which removes a split set whole. The status line shows
the running downloads and, when the context is below what a client of the server sends and the
server serves the network or has refused a request, a warning with a link that lands on that
setting and a ✕ that dismisses it for that model and context (a refusal brings it back); the same
line stays in the "Serve on the network" card. The tab bar reads Chat, Wizard, Models, Settings.
The Wizard opens on "For <model file>" with Change (to Models), the plan's own model or else the one a
load would open, then reads top down as the Android app does (docs/screens.md, "Wizard (the plan)"): the plan's sentence, Measure again and Apply, the machine on the cutting mat (storage,
memory with its rows on a tap, the devices in use, each on its picture's plate in its role's
colour, and the speed at its foot in the dot-matrix face), the other devices folded under it, the
cache hits, and the Choices: a walk through the machine's parts, one step per group the server
places on the machine (`group_place: machine`), numbered in a row that scrolls sideways, each with its
part's picture. The open step lists the group's settings as Settings draws them, each with the plan's
reason for its value, the deeper ones folded, with Back and Next. Settings opens with **Serve on the network**, a card whose header says the
state even while it is closed (Off, or On and the first address, or On but not on a network); inside
are the switch, each address with Copy, the API key masked in blocks of four on its own line, with Show, Copy and New key (which
restarts the engine on the new key), the base URL a client takes, and that prompts and answers
cross the network unencrypted. Then **Appearance**: the theme, System or one of the palettes (Ink,
Mist), each shown in its own colours and applied at once; System follows the
device, Mist by day and Ink by night, and Ink is what a person who never chose sees. A choice
stored by an older version as Light or Dark becomes Mist or Ink (`ThemeChoices` in BmoeKit). Then one
card, **Set by you**, with every value of the person's, the Wizard's included; one card per engine group about the answer holding the rows the parameter table offers on a form (`form`),
each saying how many of its rows the person set; then a
card that opens the Wizard, which walks through the rows about how this machine runs the model; then **Advanced
settings**, one fold holding every other row a client may set, those included, in the same group cards,
experimental and debug rows marked. Every card is closed until opened. A row is a name, a "?" that
opens what the setting does, why it holds its value and its command line, and a control: it is set with a switch or a menu (Automatic, the values that
fit this machine, Custom to type one, or a file to pick where the row names one). A switch or a menu saves at once, a typed value with the check
beside the field, Return, or leaving the field, never on a pause; setting a value never moves its row. A
link to a row opens its card and lands on it; a link to a row about the machine opens its step in the Wizard.
After them, "This app" (which starts and stops the engine), the updates, and **Metrics**, always
at the end of Settings; its **Record** switch (off by default) records a per-token CSV for every
loaded model.

### The chat

The app starts its server with `--chat-only`: the conversations are the server's
(`/api/conversations`, [docs/agent.md](../../docs/agent.md)), the answer is written in the server,
and the screen follows it on the event stream (`conversation`, `item`, `delta`), but they are plain
chat, with no tools, no workspaces and no tasks. The agent is the desktop's: a small model on a
phone is not one. The transcript shows the person's messages, the model's answers as Markdown with
their thinking folded above, and the server's notices. The Markdown is GitHub-flavoured (tables,
task lists, strikethrough, autolinks), rendered by [MarkdownUI](https://github.com/gonzalezreal/swift-markdown-ui)
over cmark-gfm in the app's tokens: Onest, headings in its display weight, JetBrains Mono for code on the code ground, tables
with borders in the line token that scroll sideways when wider than the screen, as code blocks do,
each code block under a bar with its language and Copy.
Nothing in an answer runs or fetches: raw HTML is shown as text, an image is not loaded (MarkdownUI
is built without its NetworkImage dependency; `app/MarkdownUI/` draws images as nothing, their alt
text kept for VoiceOver), and a link opens only when tapped. Holding a message offers Copy and Edit and
send again; under each answer is Copy, and under the last one **Answer again**, which sends the
last question again as it was (the server drops the old answer). Stop stops the answer. The
conversations sheet lists them newest first; swipe a row to rename or delete it. With no model
loaded the empty chat says to load one, with the way to Models. The composer's **Add** menu
attaches an image from the library or the camera (`NSCameraUsageDescription`; the photo picker
needs no entry), up to 8 a message of at most 16 MB each, as the web UI's composer does. A photo
from the camera is encoded once as JPEG by the app (the camera hands over a decoded image, not a
file); everything else goes as picked (data URLs in `images`, docs/server-api.md "Images"), the
engine decodes them and the projector downsizes. With a model that has no projector loaded the two entries stay in the menu,
disabled, with the reason (`GET /api/info` `model.vision`). A message shows the images it carried
above its words, and Edit and send again resends them unchanged. Choose from options stays: the
model picks one option from one read of the prompt, shown as a card under the conversation and not
kept, since a decision is not a turn. An answer holds the background time iOS grants, so one nearly
done when the person switches apps still finishes.

- **The conversations this app used to keep** on the device are moved to the server once, at the
  first start that reaches it (`POST /api/conversations` with their messages as items); a local
  copy is deleted only when the server's answer carries every item, so nothing is lost on a server
  that does not take them.

What the app does itself, and why: it downloads the catalog's files with the system's background
transfers (they go on while the app is away; the server has no `curl` here and only lists what
lands; a stopped one keeps the system's resume data, so its row reads Resume (X of Y GB) beside
Delete partial download), checks a finished file against its catalog `sha256` before it becomes the
model (read back in chunks, off the transfers' queue; the file waits under a name of its check's own
meanwhile, and a mismatch deletes it and says so; a start is refused when the entry does not fit in
the free space), writes a metrics CSV per loaded model from the event stream while Record (in Metrics) is on,
and keeps the network key in the keychain. Nothing in it names an engine parameter: the settings
are rendered from the parameter table, the plan from the planner.

Where things live: models and metrics files in the app's documents folder, which the Files app and
the Finder show (copy a `.gguf` in, a CSV out; it is kept out of the device backup); the server's
settings and its conversations in the app's private Application Support.

### The look

One look every UI shares ([docs/design.md](../../docs/design.md)): a cool neutral ground with ink
as the accent, and colour only where it carries meaning, above all the machine's three roles
(storage amber, memory teal, compute blue). Two palettes, Mist (light) and Ink (dark), chosen in
Settings, or System, which follows the device. Every colour, face, the mark and Moe's moods
come from `design/` at the repository's root through `scripts/design.py`, which writes
`Sources/Design/Palettes.swift`, `Fonts.swift`, `LogoMark.swift` (the mark and Moe's moods) and
`MatSpec.swift` (the cutting mat's measures),
and the drawings of the machine's parts from the web UI's (`DevicePictures.swift`);
`Theme.swift` names tokens and roles, never a colour or a family. Onest for every word, titles and
the name in its heavier cuts, labels, the tab bar and badges in sentence case; JetBrains Mono for
code, paths and keys; both bundled with their SIL OFL licences. Sheets (an answer, a card, the
composer, the person's message) have a soft 14-point corner and a hairline edge, an inner box 9
points; buttons, chips, badges and fields are round-ended; only what floats over the page casts a
shadow. The top bars and the conversations list are the shell, the open conversation raised in it;
the person's message is a bubble of its own colour. The one primary button of a screen, Send among
them, is filled in ink.

The status line over every screen shows only while there is something to know or act on (the
engine unreachable, measuring or loading (with Stop, and once stopped what was stopped, not as an
error), without a model, a model ready (named, with Unload), a download, an answer the screen does not
show, with Stop), in a few plain words, never a figure. A load that did not open the model (its error,
or that the engine stopped while it loaded, `last_load` from the server) is said there with Dismiss,
across restarts, until the next load. Models lists the last runs after your models, each with Load
again, which opens the run with the settings and the plan it ran with, measuring nothing. An empty chat is the welcome: Moe, in the
engine's mood, over the name, the engine's state ("Private: everything stays on this
phone." with a model ready), "What shall we do?"; Moe breathes while the engine works,
unless the system asks for less motion. While an answer is on its way Moe stands at the end of the
conversation too, in the mood of its stage (`RoundStage`) beside the words for it. Under each
answer this app saw finish is one quiet line, `tg 12.4 tok/s · pp 140 tok/s` (the answer speed and
the speed the message was read at), which opens to each figure with what it measures (the answer speed against
what the plan expected; where each token's time went, in whole shares that add up to 100; what
was found in memory, as "N of every 100 parts"), with the way to the plan (See the plan, in the Wizard) and to Metrics; while an answer streams, its live
`tg` is in the same place. The server keeps no figures, so an answer from an earlier launch has
none. The words and the figures are BmoeKit's (`TurnFigures`, `StatusWords`), tested there.

The server listens on loopback, on the server's default port (8765) or the next free one when another
app holds it, with a random key per launch, since every app on the device can reach loopback. The
app learns the port from the file the server writes (`--port-file`) and talks to no other. **Serve on the network** in Settings restarts it on all addresses
with a key kept in the keychain and shown there, for an OpenAI client on another machine; it
serves while the app is open, since iOS suspends an app in the background. A coding agent needs a
larger Context than a chat (its first request alone is about 10k tokens): set Context to 16384 or
more before pointing one at the phone, at the cost of expert cache
([sizing the context](../../docs/server-api.md#sizing-the-context-for-a-client)). That address and
key are what another app needs to connect; the desktop's settings writer for coding agents is not
offered on a phone.

## Build

Needs Xcode (the command line tools alone carry no iOS SDK) and CMake.

```bash
scripts/build-ios.sh            # the simulator, unsigned: BigMoeOnEdge.app and bmoe-harness.app
BMOE_IOS_TEAM=<team id> BMOE_IOS_APP_BUNDLE_ID=<your.own.id> scripts/build-ios.sh device
swift test --package-path examples/ios/BmoeKit   # the app's client side, on the Mac
```

The chat's Markdown libraries are vendored and built as CMake targets beside the app, since the app
is not a SwiftPM package: MarkdownUI 2.4.1 (`third_party/swift-markdown-ui`, MIT) as a Swift static
library, and swift-cmark 0.5.0 (`third_party/swift-cmark`, cmark-gfm, BSD-2-Clause) as a C static
library whose module maps MarkdownUI imports. Both are upstream's files unmodified, at the tags and
commits `app/CMakeLists.txt` records; `THIRD_PARTY_LICENSES` carries their licences.

With Apple Swift 6.4.x, the MarkdownUI target alone is compiled with `-Onone`. Its optimized
build aborts when the tested iOS runtime resolves `Markdown.Body`, including in a minimal app
without the engine or a model. Disabling linker dead stripping did not avoid the abort. This
workaround keeps the app and the C++ engine optimized and leaves the vendored sources unchanged;
Markdown rendering performance has not yet been compared. It is scoped to the compiler version
family until an upstream fix is known: the failure was reproduced with Swift 6.4, not with
every 6.4.x patch release or iOS version.

The script generates an Xcode project (`build-ios-sim/bigmoeonedge.xcodeproj`), which opens in
Xcode to run, debug and profile either app. `BMOE_IOS_TARGETS=bmoe-app` builds one of the two.

A device build is signed by your own Apple development team, and each bundle identifier
(`BMOE_IOS_APP_BUNDLE_ID`, `BMOE_IOS_BUNDLE_ID` for the harness) has to be unique to it.
Entitlements must be granted to the team, or the build does not sign; the app and the harness ask
for the same ones:

- `BMOE_IOS_MEMORY_ENTITLEMENTS=ON` asks for the increased memory limit (`memory.entitlements`). A
  free Personal Team is granted it (with a seven-day profile), and it is what a streamed 35B needed
  on a 12 GB phone.
- `BMOE_IOS_EXTENDED_ADDRESSING=ON` also asks for the extended address space
  (`memory-extended.entitlements`), which a Personal Team is refused. Nothing measured so far has
  needed it.

The iOS sandbox can deny the wire-limit queries available on macOS. An unreadable limit now stays
unmeasured: the automatic plan keeps its ordinary memory budget and margin, requests cache locks,
and enables fitting to the kernel's actual grants. Known finite limits, including zero, still apply.
The plan reports the pending request separately from a protected cache. A refused lock can still
leave ordinary memory; the plan alone does not establish that a run will stay resident.

The model-derived cache floor is initialized before startup's complete prefill-device confirmation,
so fitting can handle a partial grant there as well as during generation.

## Run in the simulator

```bash
xcrun simctl boot <device>                        # one of `xcrun simctl list devices`
xcrun simctl install booted <BigMoeOnEdge.app>    # the path the build script printed
cp model.gguf "$(xcrun simctl get_app_container booted io.bigmoeonedge.app data)/Documents/"
xcrun simctl launch --console-pty booted io.bigmoeonedge.app
```

The simulator shares the Mac's loopback: if a desktop `bmoe-server` holds port 8765, the app's
server takes the next free one. Launch it on a port of your choice with `-BmoePort 8799` after the
bundle id (the same preference as the Port field in Settings).

**The simulator proves that it builds and runs, not what a device would do.** It runs on the Mac's
kernel with the Mac's memory, storage and GPU, and the planner reads that kernel's facts (no
per-process share, a compressor): it plans for the Mac. Do not read a plan or a throughput figure
from it.

## The harness

```bash
cp model.gguf "$(xcrun simctl get_app_container booted io.bigmoeonedge.harness data)/Documents/"
# Everything after --bmoe goes to bmoe-cli; relative paths resolve against the documents folder.
xcrun simctl launch --console booted io.bigmoeonedge.harness --bmoe --auto --plan -m model.gguf
```

On a device, install the signed build from Xcode or with `xcrun devicectl device install app`,
copy a model in with the Files app or the Finder, and type the command line in the app or script
it: `xcrun devicectl device process launch --console --device <id> <your.own.id> --bmoe --auto --plan -m model.gguf`.

## The runs a report needs, in one command

`scripts/ios-runs.sh` runs the plan, a run of it, and the same run with the dense set left mapped,
each in a fresh process of the harness, and brings the console output and per-token CSV of each
back to the Mac with a `summary.txt` on top (tok/s, the decode split, major faults, dense residency):

```bash
BMOE_IOS_DEVICE=<id> BMOE_IOS_BUNDLE_ID=<your.own.id> scripts/ios-runs.sh device model.gguf
RUNS="plan auto mmap t2 t4" ...   # add the same run at 2 and 4 threads
RUNS="c1000 c1500 c2000" N_PREDICT=128 ...   # the plan's run with the cache fixed at each size
```

A `c<MiB>` run keeps everything the plan chose except the expert cache, which it sets to that size
(`--cache-mb`, `--force-cache`). Run at a few sizes, it shows where a larger cache stops paying and
where the device starts taking memory back.

`scripts/ios-runs.sh sim model.gguf` does the same in the booted simulator, which checks the
harness and nothing else.

The batch continues through every requested run, including attempts to retrieve partial CSVs after
a launch failure, then exits `1` if any launch command failed and `0` if all launches succeeded.
Each run's exact launch exit status remains in its console log and `summary.txt`. CSV retrieval
is best effort and does not set the batch status; a plan-only run needs no CSV. The status is the
launcher command's result, so inspect the console log for the harness's own exit marker as well.

## Limits

- One process: the device probes run in it (there is no second process to isolate a failing
  driver in), and an engine crash ends the app.
- The harness: `--session` reads requests from a standard input an app does not have, and a
  command line the CLI rejects by exiting (a flag with its value missing) ends the app.
- The process's region list is not offered to an app, so the dense residency sensor reads the
  mapping at each tensor's own address instead, which works here as everywhere else.
