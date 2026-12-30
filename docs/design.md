# The visual language

One look for every UI of this project, native in each toolkit. [screens.md](screens.md) says what
each UI shows; this page says how it looks. It is the bench: an instrument for a machine, laid
on a workbench. Aluminium-grey paper and black ink (near-black by night), a black bezel around
it, keys cut square, the machine's parts drawn in one line on a cutting mat, ink for every
action, and colour only where it carries meaning. The machine has three parts that do the work
(storage, memory, compute), and each keeps one colour on every screen and every platform:
**storage blue, memory cyan, compute yellow**. One face, Onest, sets every word; a dot-matrix
face, Doto, sets the one measured figure a view shows large. The character is the mark, a chip drawn in one stroke with two uneven eyes
(`docs/assets/logo/icon.svg`), which is also **Moe**, the engine's state: its eyes say whether it
is ready, working, in trouble or asleep. It is written for ordinary people: the engine's figures
are one tap away, never the default view.

The rules no screen breaks: no violet, no gradient, no label in tracked capitals, no strings joined
with a middle dot, no card inside a card, no numbered circles over sections. A table comes before
a grid of cards; a figure that matters is set large once, not repeated in a badge.

## One source: `design/`

Nothing about the look is written twice. `design/` holds it once, and `scripts/design.py` writes
every UI's files from it; CI runs `scripts/design.py --check` and fails when a generated file and
`design/` disagree.

| Source | What it holds | What the script writes from it |
|---|---|---|
| `design/palettes.json` | every palette: its id, light or dark, its tokens; which palette the system's light and dark pick; the default | `ui/src/palettes.css`, `ui/src/lib/palettes.ts`, the Android app's `ui/Palettes.kt`, the iOS app's `Design/Palettes.swift` |
| `design/logo.json` | the mark as rectangles on a 64 grid, which palette colour each of its three inks is, the eyes of each of the mascot's moods and how it goes from one to the next, the app icon's ground and size, the wordmark's word and face | `docs/assets/logo/*.svg` (the mascot's too), `ui/public/logo.svg`, `ui/src/lib/logo.ts`, the `--logo-*` inks in `ui/src/palettes.css`, the Android `ic_logo*.xml`, `mascot_*.xml`, `ui/Mood.kt`, launcher layers and `values/colors.xml`, BmoeKit's `Appearance/Mood.swift` and the iOS `Design/LogoMark.swift` (and, through `make-icon.swift` over `app-icon.svg`, its icon) |
| `design/fonts.json` + `design/fonts/` | the faces and the role each takes, with their licences | `ui/src/fonts.css` and `ui/public/fonts/`, the Android `ui/Fonts.kt` and `res/font/`, the iOS `Design/Fonts.swift`, `Resources/Fonts/` and the `UIAppFonts` list |
| `design/mat.json` | the cutting mat: the distance between its lines, the fine and the firm ones, the wash under words laid on it | `ui/src/mat.css` and its masks in `ui/public/mat/` (all but `cells.svg`), the Android `ui/MatSpec.kt`, the iOS `Design/MatSpec.swift` |
| `ui/public/devices/*.svg` | the drawings of the machine's parts the server names in a plan's `picture` (one line, one ink; the web UI shows the files) | the Android `drawable/device_*.xml` and `ui/DevicePictures.kt` (name to drawable), the iOS `Design/DevicePictures.swift` (SwiftUI paths): the same lines, tinted with the text's ink |

A palette added to `palettes.json` is offered by every UI after one run of the script; each UI names
it in its own dictionary (the web UI's `settings.theme.<id>`), and the contrast test below checks it.
No code names a palette, a colour or a family.

## The palettes

Two, each a full set of tokens: **Mist** (light) and **Ink** (dark). A person picks one in Settings
(Appearance), or **System**, the default, which follows the device: Mist by day, Ink by night. A
choice stored by an older UI as "light" or "dark" becomes Mist or Ink. Mist is aluminium-grey
paper (`#E9E9E5`) with sheets a step lighter and black ink; Ink is near-black (`#0C0C0C`) with
light ink; both sit inside the same black bezel, the shell. **Ink is the accent**: the primary
button, the selection and links are the text colour, so nothing competes with the role colours. The values are
in `design/palettes.json`, written from OKLCH; the tokens, and what each is for:

| Token | What it is for |
|---|---|
| `bg` | the desk: the page behind the sheets |
| `surface` | a sheet: an answer, a card, the composer, a dialog |
| `surface-2` | a quiet fill: a track, an inner box |
| `hover` | under the pointer |
| `line` | dividers and a sheet's edge: a hairline |
| `line-strong` | the edge of a field or a switch's track: a control's outline must be seen (3:1) |
| `text` | words |
| `muted` | secondary words, labels, help, the engine's state in words |
| `accent` | marks: a meter's fill, a selected edge |
| `accent-ink` | the accent as words: links, the open tab |
| `accent-fill` / `accent-fill-hover` / `accent-edge` | the one primary button of a view (Send, Apply plan) |
| `on-accent` | words on `accent-fill` |
| `accent-tint` | an information banner, the selected item in a list |
| `focus` | the keyboard focus ring, 2 px, 2 px off the control |
| `shell` / `shell-2` / `shell-hi` | the sidebar (on a phone, the top bar and the drawer), its inner fills, the open conversation |
| `on-shell` / `on-shell-muted` | words on the shell |
| `bubble` / `on-bubble` | the person's own message |
| `seal` | the compute yellow where the shell needs a colour of its own |
| `ok` / `warn` / `err` and their `-tint` | ready or measured; waiting or a lever that changes the reply; an error or a destructive action; the tints behind their words |
| `code-bg` | code blocks, inline code, a diff |
| `series` (six) | the parts of one whole. The first three are the machine's roles and mean the same everywhere: `series-1` **storage** (what streams, blue), `series-2` **memory** (what is held, cyan), `series-3` **compute** (what works, yellow). `series-4..6` (greys) are for parts with no role. Each is 3:1 on `surface` except the compute yellow on Mist, which is a mark never left bare on paper: a key with an ink edge, a wire over an ink casing, a cell edged in ink, each in `shadow` |
| `shadow` | the scheme's darkest ink: the edge a light mark is drawn with (a role's key, the casing under a wire), and the colour of shadows and of a dialog's backdrop, at the strengths the script sets for a light or a dark palette |

The web UI also gets `--logo-line`, the mark's ink on that palette's ground (light or dark), from
`design/logo.json`.

## Contrast

Every pair of a word and what it sits on meets WCAG AA: **4.5:1** for body text, **3:1** for
large text (18.5 px bold or 24 px), the edge of a control and a mark that carries meaning on its
own. The web UI's test (`ui/src/lib/contrast.test.ts`) reads every palette out of the generated
`palettes.css` and fails the build when a pair it lists drops below its bar, on every palette, the
shell's and the bubble's pairs included; a new pair a screen draws is added to that list in the
same change. A palette that cannot meet a pair is changed in `design/palettes.json`, never excused. Colour never says
something alone: a state has its words (and a dot or an icon beside them), a diff has its `+` and `−`.

## Type

Three families, all SIL OFL 1.1 and bundled with their licences (`design/fonts/`):

- **Onest** (display 700 and 800; text 400, 500, 600, 700; caps 500 and 600): every word a person
  reads, the figures and the wordmark "bigmoe" (800). Titles are bold with a tight tracking
  (-0.02 to -0.03 em); a figure that is the point of a screen is set large in 700. Labels, table
  heads and badges are the text face a step smaller, in sentence case and never tracked. Onest
  has no italic: emphasis is weight.
- **JetBrains Mono** (mono): only what a person may paste or a machine wrote: code, a command, a
  path, a key, a diff.
- **Doto** (readout, 800; a static cut of the variable face, Basic Latin only): a dot matrix, the
  look of an instrument's display, for **one figure per view**, the one measured speed (the
  welcome's strip, the Wizard), at reading size only (40 px and up; `.readout`). Its own
  point is a five-dot cross that reads as a plus, so the point is drawn as one cell of the matrix
  (`ui/src/components/Readout.svelte`). Every other figure is Onest, tabular: dot-matrix figures
  everywhere would be wallpaper, and would be another product's look.

Sizes on a 16 px base: 32 to 40 (a screen's question or its one figure), 24 (page title), 18
(section), 16 (body), 13 (help, captions, small buttons, table heads). Line height 1.5 for
reading, 1.1 to 1.25 for titles.
The steps are tokens in `ui/src/app.css` (`--fs-2xs` 11 px, `--fs-xs` 12, `--fs-sm` 13, `--fs-md`
14, `--fs-body` 15, `--fs-base` 16, `--fs-lg` 17, `--fs-xl` 18, `--fs-2xl` 24, `--fs-3xl` 28): a
component names one, and a size off the scale is a deliberate one-off (a title, the readout).
**Tabular digits** for every figure the engine reports, so a value that changes does not shift the
words around it. The person can set the text size (Settings, Appearance: 90 to 125%); every size
is relative to it.

## Geometry

- A **4/8 px grid**: spacing is 4, 8, 12, 16, 24, 32.
- **One corner, a key's 4 px**, on everything: a sheet, the person's message, a button, a chip,
  a badge, a field, a switch and its knob. Send is a square ink key: filled when there is
  something to send, outlined in ink when there is not, never a faded grey.
- **One filled key per region**: in the sidebar the place you are (New conversation is outlined),
  in a view its one primary action.
- **The cutting mat**: a hairline grid in `line` (a fine line every 16 px, a firmer one every 80
  px, centred on its box so a firm line runs through the middle both ways and no edge starts it), measured once in `design/mat.json`: `.mat` on the web,
  drawn through masks so it is a token's colour and never a gradient, `Modifier.mat()` on Android,
  `.mat()` on iOS. The machine's parts lie on it, framed in `line-strong` (the welcome's strip, the
  Wizard's stage), and so does the conversation, on every UI: from under its title to the foot of
  the composer, still while the messages scroll over it. Words of a conversation that have no sheet
  of their own sit on a wash of the ground (`.on-mat`, `onMat()`), so no line runs through them.
- **The parts are drawn**, not photographed: a storage drive, a memory module, a card, a
  processor, a chip that shares its memory, an NPU (`ui/public/devices/*.svg`, chosen by
  `catalog/devices.json`), one 2 px line with square ends and no maker's mark, shown in the
  scheme's ink on a `surface` plate.
- **Meters are cells**: a sidebar meter is a row of 4 px cells, the track and its fill cut by one
  mask, like an instrument's level.
- **Flat**: a sheet is `surface` on `bg` with a 1 px `line` edge and no shadow;
  only what floats over the page (a menu, a dialog, the preview over a narrow window) casts one.
  A field's edge is `line-strong`; the chosen segment of a choice is edged in `line-strong` too; the focused control has a 2 px `focus` ring 2 px outside it,
  always visible from the keyboard.
- **Controls**: 36 px tall (28 px small); a phone layout keeps every touch target at 44 px or more.
- Progress bars are 8 px tracks: `surface-2` track, `accent` fill, or the role colour of what fills. A share the engine measures on
  the Plan is a cell meter: see below.
- Icons are 16 or 20 px line drawings with a 1.5 px stroke, drawn for this UI (the web UI's are
  inline SVG in `ui/src/components/Icon.svelte`); a toolkit's own icons stand in on a platform that
  has a standard set.

## The logo

The mark is the chip as a key: one filled square on its 64 grid with the UI's own 4-unit corners,
two uneven eyes cut out of it (the left one larger, **their centres level**), and four square pins,
two above and two below. Two pins carry the flow the engine is: the **top left in storage's
colour**, where the model comes in, the **bottom right in compute's**, where it comes out worked;
the body and the other pins are the ground's ink. Its three inks are named in `design/logo.json`
and read from the system palettes (`text`, `series-1`, `series-3`): `#111111`, `#2450D6`, `#E3A600`
on a light ground, `#EDEDE8`, `#5B8BFF`, `#F2B705` on a dark one; on the web they are
`--logo-line`, `--logo-storage`, `--logo-compute`. Drawn in one colour (a themed icon) every part takes
that colour. It is never recoloured otherwise, stretched or put on a busy background. It is the
sign in the shell, 24 to 32 px beside the wordmark "bigmoe" in Onest 800, and the tab icon; the
horizontal logo (`docs/assets/logo/horizontal*.svg`) sets the word beside it as outlines, so it
needs no font.

## The app icon

The mark at 62% of the side on flat ink `#111111` (`docs/assets/logo/app-icon.svg`): the body
white, the two pins in their dark-ground colours. Each system rounds the square its own way.
Android draws it as an adaptive icon (`drawable/ic_launcher_background.xml`), with a monochrome
layer for themed icons; iOS renders its one PNG from `app-icon.svg` with
`examples/ios/app/Resources/make-icon.swift`, and the desktop apps take that PNG. That ink is also
the Android window's ground before the app draws.

## The mascot

There is no separate mascot: **Moe is the mark**, and its eyes alone say what is going on (`moods`
in `design/logo.json`, which every UI's faces are written from):

| Mood | When | Eyes |
|---|---|---|
| `idle` | a model is ready | as in the mark |
| `measure` | connecting, or measuring the machine | level, at the far right |
| `load` | a model loads, a download runs in the first run | glancing right |
| `read` | the message is sent and read | low: looking down at it |
| `write` | the model thinks and writes | low and to the right: following the words |
| `ask` | a tool waits for the person's yes or no | one wide, one a slit |
| `glad` | an answer is done, for 2 s | closed, bowed up |
| `alert` | an error | both wide and equal |
| `sleep` | no server, or no model loaded | closed, bowed down |

In `measure`, `load`, `read` and `write` (`works` in the file) the mark breathes: on the web between
full and 75% over 2.4 s, on the phones between full and 55% over 1.6 s. A mood is worn for 1 s at
least, so a quick one is seen; `alert` does not wait. Between two moods Moe blinks (120 ms on the
`blink` eyes). These times are `motion` in the same file. Under reduced motion Moe changes its eyes
and does nothing else.

Moe stands where a person looks for what is going on, always beside the words that say it: the
engine card at the foot of the sidebar (30 px), the phone's top bar (20 px), the end of a
conversation while it is answered (28 px), the welcome of an empty conversation and the first run
(40 px). It is never decoration and never talks. Which state is which mood, web:
`ui/src/lib/mood.ts`, drawn by `ui/src/components/Moe.svelte`; Android: `ConversationStatus.kt` and
`RoundStage.kt`, drawn by `StatusLogo.kt` (the `mascot_*` drawables); iOS: BmoeKit's `StatusWords`
and `RoundStage`, drawn by `Mascot` in `Design/Logo.swift` from `LogoMark.swift`.

## The engine's figures

One quiet line under each finished answer, after its actions: the writing speed and the
prompt-reading speed in words, in `muted`, tabular digits. It opens, as a
disclosure, to every figure of that answer with a line saying what it measures, the speed against
what the plan expected, and the way to the Plan and to Metrics. While the answer streams the same
place shows the live `tg`. Nothing else in a conversation shows a figure.

## The cell meter

On the Plan and in Metrics a share the engine measures is counted in square cells: 20 cells in a row, 2 px apart, 1 px corners, `accent` for the cells filled, `surface-2`
for the rest; a cell for a device the run does not use fills in `line-strong`. A reference value
(what the plan credited) outlines its cell, 2 px in `text`. The figure is always written beside the
cells. The plan's memory pools are cells too, 40 to a row, each part a run of cells in its series
colour and the free part in `surface-2`; every part held keeps at least one cell. The Android and
iOS apps draw these. The web UI's Wizard draws the memory instead as one continuous bar of
the machine's whole memory with the model's file on the same ruler beside it
(`ui/src/components/machine/MemoryBand.svelte`, `memoryBand` and `modelSpan` in
`ui/src/lib/machine.ts`), since the point there is the model against the memory, not a share.

## Disclosures

Whatever opens shows a chevron after its words that turns when it is open; the browser's own
triangle is never shown. A row that lays out its own summary draws the same chevron at its end.

## The preview

A file the agent made lies on the desk beside the conversation: the pane is `bg`, its name and
actions on top, the file itself on a `surface` sheet; full screen, the sheet takes
the whole window without margin or shadow.

## Motion

Short and functional: 120 ms for a hover or a toggle, 200 ms for a pane that opens or a bar that
fills, eased out. Nothing moves on its own except what reports progress (Moe while the engine works
and its blink between two moods, a skeleton's shimmer, a running tool's indicator). With the system's **reduced motion**
setting every transition and animation is cut to nothing.

## What each toolkit does with this

- **Web**: the tokens are CSS custom properties (`ui/src/palettes.css`, imported by `app.css`):
  with no choice made the system's appearance picks Mist or Ink, a choice sets `data-theme` on
  `<html>` to the palette's id. The faces are `@font-face` rules over the bundled files
  (`ui/src/fonts.css`), the roles `--display`, `--ui`, `--caps`, `--mono`. No component library,
  no style attribute (the server's Content-Security-Policy allows none).
- **Android**: a Material 3 colour scheme mapped from the chosen palette's tokens, light or dark by
  the palette, the status bar's icons to match; a `Typography` over the two families; the mark as
  a vector drawable, the mascot as one per mood. Material's ripple stays: a phone's touch feedback is what the toolkit is for.
- **iOS**: the chosen palette's tokens as SwiftUI colours, the faces registered from the app
  bundle, the mark and the mascot drawn from `LogoMark.swift`. The system's bars and sheets stay, tinted with the
  shell.

What is not in the language: gradients (but a skeleton's shimmer), blur, glows, decorative
animation, a mascot that talks, a role colour used for anything but its role, and any colour that
is not a token. A screen that needs another colour has a layout problem.
