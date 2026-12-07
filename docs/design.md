# The visual language

One look for every UI of this project, native in each toolkit. [screens.md](screens.md) says what
each UI shows; this page says how it looks. It is the look of an instrument for a machine: a cool
neutral ground, ink for every action, and colour only where it carries meaning. The machine has
three parts that do the work (storage, memory, compute), and each keeps one colour on every
screen and every platform: **storage amber, memory teal, compute blue**. One face, Onest, sets
every word. The character is the mark, a chip drawn in one stroke with two uneven eyes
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
| `design/logo.json` | the mark as lines, circles and rectangles on a 64 grid, its ink on a light and on a dark ground, its small face (the stamp), the app icon's ground and size, the wordmark's word and face | `docs/assets/logo/*.svg`, `ui/public/logo.svg`, `ui/src/lib/logo.ts`, the Android `ic_logo*.xml`, launcher layers and `values/colors.xml`, the iOS `Design/LogoMark.swift` (and, through `make-icon.swift`, its icon) |
| `design/mascot/` | the mascot, one face per mood of the engine (`idle`, `busy`, `alert`, `sleep`), each an SVG and its PNG | `ui/public/mascot/*.svg`, the Android `drawable-nodpi/mascot_*.png`, the iOS `Resources/Mascot/` |
| `design/fonts.json` + `design/fonts/` | the faces and the role each takes, with their licences | `ui/src/fonts.css` and `ui/public/fonts/`, the Android `ui/Fonts.kt` and `res/font/`, the iOS `Design/Fonts.swift`, `Resources/Fonts/` and the `UIAppFonts` list |

A palette added to `palettes.json` is offered by every UI after one run of the script; each UI names
it in its own dictionary (the web UI's `settings.theme.<id>`), and the contrast test below checks it.
No code names a palette, a colour or a family.

## The palettes

Two, each a full set of tokens: **Mist** (light) and **Ink** (dark). A person picks one in Settings
(Appearance), or **System**, the default, which follows the device: Mist by day, Ink by night. A
choice stored by an older UI as "light" or "dark" becomes Mist or Ink. Both are cool neutrals
(OKLCH hue 240 to 255, chroma under 0.015) with **ink as the accent**: the primary button, the
selection and links are the text colour, so nothing competes with the role colours. The values are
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
| `seal` | the accent where the shell needs one of its own: the focus ring in the sidebar, the bar that fills while a prompt is read |
| `ok` / `warn` / `err` and their `-tint` | ready or measured; waiting or a lever that changes the reply; an error or a destructive action; the tints behind their words |
| `code-bg` | code blocks, inline code, a diff |
| `series` (six) | the parts of one whole, told apart by hue; each one 3:1 on `surface`. The first three are the machine's roles and mean the same everywhere: `series-1` **storage** (what streams, amber), `series-2` **memory** (what is held, teal), `series-3` **compute** (what works, blue). `series-4..6` (red, grey, yellow) are for parts with no role |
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

- **Onest** (display 700 and 800; text 400, 500, 600, 700; caps 500 and 600): every word a person
  reads, the figures and the wordmark "bigmoe" (800). Titles are bold with a tight tracking
  (-0.02 to -0.03 em); a figure that is the point of a screen is set large in 700. Labels, table
  heads and badges are the text face a step smaller, in sentence case and never tracked. Onest
  has no italic: emphasis is weight.
- **JetBrains Mono** (mono): only what a person may paste or a machine wrote: code, a command, a
  path, a key, a diff.

Sizes on a 16 px base: 32 to 40 (a screen's question or its one figure), 24 (page title), 18
(section), 16 (body), 13 (help, captions, small buttons, table heads). Line height 1.5 for
reading, 1.1 to 1.25 for titles.
**Tabular digits** for every figure the engine reports, so a value that changes does not shift the
words around it. The person can set the text size (Settings, Appearance: 90 to 125%); every size
is relative to it.

## Geometry

- A **4/8 px grid**: spacing is 4, 8, 12, 16, 24, 32.
- **Soft corners**: 14 px on sheets and the person's message, 9 px on small parts (a cell of a
  menu, a photo's frame). **Buttons, chips, badges and fields are round-ended**, echoing the mark's
  round pins; Send is a circle. A switch and a progress track are round too.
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

The mark is the chip in one stroke (5 units on its 64 grid): a rounded square, two pins above, two
below and one each side with round ends, and two dot eyes, the left one larger, **their centres
level**. It is drawn **only in the ground's ink**: `#111014` on a light ground, `#F2F2F4` on a dark
one. It is never set in colour, recoloured, stretched or put on a busy background. Below 24 px it
is the **stamp**: the chip filled, its eyes cut out so the ground shows through (the tab icon is
the stamp). It is the sign in the shell, 24 to 28 px beside the wordmark "bigmoe" in Onest 800;
the horizontal logo (`docs/assets/logo/horizontal*.svg`) sets the word beside it as outlines, so it
needs no font. Where an answer is awaited, the mark breathes (full to 45% over 1.4 s).

## The app icon

The mark in white, at 62% of the side, on flat ink `#1A1C22` (`docs/assets/logo/app-icon.svg`); each
system rounds the square its own way. Android draws it as an adaptive icon
(`drawable/ic_launcher_background.xml`), with a monochrome layer for themed icons; iOS renders its
one PNG with `examples/ios/app/Resources/make-icon.swift` from the same `design/logo.json`. That ink
is also the Android window's ground before the app draws.

## The mascot

There is no separate mascot: **Moe is the mark**, and it has four moods, one per state of the
engine, told by the eyes alone (`design/mascot/`, generated from the mark's own geometry):

| Mood | When | Eyes |
|---|---|---|
| `idle` | a model is ready | as in the mark |
| `busy` | waking, measuring, loading, writing | glancing right; the mark fades between full and 55% over 1.6 s |
| `alert` | an error | both wide and equal, in `err` |
| `sleep` | no server, or no model loaded | closed: two short lines |

Moe stands where a person looks for the engine's state, always beside the words that say it: the
engine card at the foot of the sidebar (30 px), the phone's top bar (20 px), the welcome of an
empty conversation and the first run (40 px). It is never decoration and never talks. Web:
`ui/src/components/Moe.svelte` (the SVG as a mask, so it takes the ink of the words around it);
Android: `StatusLogo.kt`; iOS: `SealedLogo` in `Design/Logo.swift` (the PNGs).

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
fills, eased out. Nothing moves on its own except what reports progress (Moe while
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

What is not in the language: gradients (but a skeleton's shimmer), blur, glows, decorative
animation, a mascot that talks, a role colour used for anything but its role, and any colour that
is not a token. A screen that needs another colour has a layout problem.
