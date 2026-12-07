# The visual language

One look for every UI of this project, native in each toolkit. [screens.md](screens.md) says what
each UI shows; this page says how it looks. It is quiet on purpose: black and white, one violet
accent, white or dark sheets with hairline edges and soft corners, Inter for words. Two things
carry the character: the mark, a chip drawn in one stroke with two uneven eyes
(`docs/assets/logo/icon.svg`), and the mascot, the same chip as a hand-drawn sticker, which greets
a person on an empty conversation. It is written for ordinary people: the engine's figures are
one tap away, never the default view.

## One source: `design/`

Nothing about the look is written twice. `design/` holds it once, and `scripts/design.py` writes
every UI's files from it; CI runs `scripts/design.py --check` and fails when a generated file and
`design/` disagree.

| Source | What it holds | What the script writes from it |
|---|---|---|
| `design/palettes.json` | every palette: its id, light or dark, its tokens; which palette the system's light and dark pick; the default | `ui/src/palettes.css`, `ui/src/lib/palettes.ts`, the Android app's `ui/Palettes.kt`, the iOS app's `Design/Palettes.swift` |
| `design/logo.json` | the mark as lines, circles and rectangles on a 64 grid, its ink on a light and on a dark ground, its small face (the stamp), the app icon's ground and size, the wordmark's word and face | `docs/assets/logo/*.svg`, `ui/public/logo.svg`, `ui/src/lib/logo.ts`, the Android `ic_logo*.xml`, launcher layers and `values/colors.xml`, the iOS `Design/LogoMark.swift` (and, through `make-icon.swift`, its icon) |
| `design/mascot/` | the mascot, one face per mood of the engine (`idle`, `busy`, `alert`, `sleep`), each an SVG and its PNG | `ui/public/mascot/*.svg`, the Android `drawable-nodpi/mascot_*.png`, the iOS `Resources/Mascot/` |
| `design/fonts.json` + `design/fonts/` | the faces and the role each takes, with their licences | `ui/src/fonts.css` and `ui/public/fonts/`, the Android `ui/Fonts.kt` and `res/font/`, the iOS `Design/Fonts.swift`, `Resources/Fonts/` and the `UIAppFonts` list |

A palette added to `palettes.json` is offered by every UI after one run of the script; each UI names
it in its own dictionary (the web UI's `settings.theme.<id>`), and the contrast test below checks it.
No code names a palette, a colour or a family.

## The palettes

Two, each a full set of tokens: **Mist** (light) and **Ink** (dark). A person picks one in Settings
(Appearance), or **System**, the default, which follows the device: Mist by day, Ink by night. A
choice stored by an older UI as "light" or "dark" becomes Mist or Ink. Both are neutral greys with
one accent, the violet `#5E17EB` (lifted to `#A586FF` on Ink, so it reads on the dark ground); the
primary button is ink, not violet, so the accent stays for what it marks. The values are in
`design/palettes.json`; the tokens, and what each is for:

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
| `seal` | the accent where the shell needs one of its own: the focus ring in the sidebar, the bar that fills while a prompt is read |
| `ok` / `warn` / `err` and their `-tint` | ready or measured; waiting or a lever that changes the reply; an error or a destructive action; the tints behind their words |
| `code-bg` | code blocks, inline code, a diff |
| `series` (six) | the parts of one whole, told apart by hue: part *i* takes `series-(i mod 6 + 1)`; each one 3:1 on `surface` |
| `shadow` | the colour of shadows and of a dialog's backdrop, at the strengths the script sets for a light or a dark palette |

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

Two families, both SIL OFL 1.1 and bundled with their licences (`design/fonts/`):

- **Inter** (display 700; text 400, 400 italic, 600, 700; caps 600): every word a person reads,
  titles in bold with a slightly tight tracking, labels and badges in semibold.
- **JetBrains Mono** (mono): anything a person may paste or a machine wrote: code, a command, a
  path, a key, a diff; the engine's figures; and the wordmark "bigmoe", in bold, the name as a
  machine would write it.

Sizes on a 16 px base: 24 (page title), 18 (section), 16 (body), 13
(help, captions, small buttons), 12 (badges). Line height 1.5 for reading, 1.25 for titles.
**Tabular digits** for every figure the engine reports, so a value that changes does not shift the
words around it. The person can set the text size (Settings, Appearance: 90 to 125%); every size
is relative to it.

## Geometry

- A **4/8 px grid**: spacing is 4, 8, 12, 16, 24, 32.
- **Soft corners**: 10 px on sheets, controls and the person's message, 7 px on small parts
  (badges, chips, a cell of a menu). Fully round only what slides or fills: a switch, a progress
  track.
- **Flat**: a sheet is `surface` on `bg` with a 1 px `line` edge and no shadow;
  only what floats over the page (a menu, a dialog, the preview over a narrow window) casts one.
  A field's edge is `line-strong`; the chosen segment of a choice is edged in `line-strong` too; the focused control has a 2 px `focus` ring 2 px outside it,
  always visible from the keyboard.
- **Controls**: 36 px tall (28 px small); a phone layout keeps every touch target at 44 px or more.
- Progress bars are 8 px tracks: `surface-2` track, `accent` fill. A share the engine measures on
  the Plan is a cell meter: see below.
- Icons are 16 or 20 px line drawings with a 1.5 px stroke, drawn for this UI (the web UI's are
  inline SVG in `ui/src/components/Icon.svelte`); a toolkit's own icons stand in on a platform that
  has a standard set.

## The logo

The mark is the chip in one stroke (5 units on its 64 grid): a rounded square, two pins above, two
below and one each side with round ends, and two dot eyes, the left one larger and lower, like the
mascot's. It is drawn **only in the ground's ink**: `#111014` on a light ground, `#F2F2F4` on a dark
one. It is never set in colour, recoloured, stretched or put on a busy background. Below 24 px it
is the **stamp**: the chip filled, its eyes cut out so the ground shows through (the tab icon is
the stamp). It is the sign in the shell, 28 px beside the wordmark "bigmoe" in JetBrains Mono bold;
the horizontal logo (`docs/assets/logo/horizontal*.svg`) sets the word beside it as outlines, so it
needs no font. Where an answer is awaited, the mark breathes (full to 45% over 1.4 s).

## The app icon

The mark in white, at 62% of the side, on a gradient from night blue `#1E3A8A` at the bottom left
to the violet `#5E17EB` at the top right (`docs/assets/logo/app-icon.svg`); each system rounds the
square its own way. Android draws it as an adaptive icon (the gradient is
`drawable/ic_launcher_background.xml`), with a monochrome layer for themed icons; iOS renders its
one PNG with `examples/ios/app/Resources/make-icon.swift` from the same `design/logo.json`. The
same mark on near-black `#111014` (`app-icon-dark.svg`) is kept for places where colour does not
fit; that near-black is also the Android window's ground before the app draws.

## The mascot

The same chip, drawn by hand like a 90s cartoon: a violet body (`#5E17EB` face, `#8149F2` rim),
yellow pins (`#FFC53D`), a doubled, scratchy ink line, cream eyes and no mouth, on a white die-cut
sticker edge that frames it on either ground. It has four faces, one per mood of the engine
(`design/mascot/`):

| Mood | When | Face |
|---|---|---|
| `idle` | a model is ready | drowsy, half-closed eyes |
| `busy` | waking, measuring, loading | glancing aside; it fades between full and 45% over 1.4 s |
| `alert` | an error | one brow up |
| `sleep` | no server, or no model loaded | lost, eyes apart |

It appears in one place: **the welcome**, on an empty conversation (and on the first run), at 96
to 112 px over the engine's state in a few plain words ("Private: everything stays on this
computer." with a model ready). Web: `ui/src/components/ChipBuddy.svelte`; Android:
`StatusLogo.kt`; iOS: `SealedLogo` in `Design/Logo.swift`. It never talks, never sits in a
conversation that has begun, and is never redrawn in code: its faces are the files in
`design/mascot/`.

## The engine's figures

One quiet line under each finished answer, after its actions: `tg 12.4 tok/s · pp 140 tok/s`
(the writing speed and the prompt-reading speed), in `muted`, tabular digits. It opens, as a
disclosure, to every figure of that answer with a line saying what it measures, the speed against
what the plan expected, and the way to the Plan and to Metrics. While the answer streams the same
place shows the live `tg`. Nothing else in a conversation shows a figure.

## The cell meter

On the Plan and in Metrics a share the engine measures is counted in square cells: 20 cells in a row, 2 px apart, 1 px corners, `accent` for the cells filled, `surface-2`
for the rest; a cell for a device the run does not use fills in `line-strong`. A reference value
(what the plan credited) outlines its cell, 2 px in `text`. The figure is always written beside the
cells. The plan's memory pools are cells too, 40 to a row, each part a run of cells in its series
colour and the free part in `surface-2`; every part held keeps at least one cell. The Android and
iOS apps draw these. The web UI's Machine screen draws the memory instead as one continuous bar of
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
fills, eased out. Nothing moves on its own except what reports progress (the mascot and the mark while
the engine works, a skeleton's shimmer, a running tool's indicator). With the system's **reduced motion**
setting every transition and animation is cut to nothing.

## What each toolkit does with this

- **Web**: the tokens are CSS custom properties (`ui/src/palettes.css`, imported by `app.css`):
  with no choice made the system's appearance picks Mist or Ink, a choice sets `data-theme` on
  `<html>` to the palette's id. The faces are `@font-face` rules over the bundled files
  (`ui/src/fonts.css`), the roles `--display`, `--ui`, `--caps`, `--mono`. No component library,
  no style attribute (the server's Content-Security-Policy allows none).
- **Android**: a Material 3 colour scheme mapped from the chosen palette's tokens, light or dark by
  the palette, the status bar's icons to match; a `Typography` over the two families; the mark as
  a vector drawable, the mascot as its PNGs. Material's ripple stays: a phone's touch feedback is what the toolkit is for.
- **iOS**: the chosen palette's tokens as SwiftUI colours, the faces registered from the app
  bundle, the mark drawn from `LogoMark.swift`, the mascot from its PNGs. The system's bars and sheets stay, tinted with the
  shell.

What is not in the language: gradients (but a skeleton's shimmer and the alternative icon ground),
blur, glows, decorative animation, a mascot that talks, and any colour that is not a token or the
mascot's own. A screen that needs
another colour has a layout problem.
