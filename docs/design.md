# The visual language: Secession

One look for every UI of this project, native in each toolkit. [screens.md](screens.md) says what
each UI shows; this page says how it looks. The look is a Vienna print around 1900, kept quiet: an
ink ground, paper sheets, hairlines and square corners, a serif for reading, small capitals for
labels, and gold used only where the name is. The mark is the chip drawn as an emblem: a violet
square with a gold inner frame, two verdigris eyes, six pins (`docs/assets/logo/icon.svg`). It is
written for ordinary people: the engine's figures are one tap away, never the default view.

## One source: `design/`

Nothing about the look is written twice. `design/` holds it once, and `scripts/design.py` writes
every UI's files from it; CI runs `scripts/design.py --check` and fails when a generated file and
`design/` disagree.

| Source | What it holds | What the script writes from it |
|---|---|---|
| `design/palettes.json` | every palette: its id, light or dark, its tokens; which palette the system's light and dark pick; the default | `ui/src/palettes.css`, `ui/src/lib/palettes.ts`, the Android app's `ui/Palettes.kt`, the iOS app's `Design/Palettes.swift` |
| `design/logo.json` | the mark as lines, circles and rectangles on a 120 grid, its colours, the wordmark's words and faces | `docs/assets/logo/*.svg`, `ui/public/logo.svg`, `ui/src/lib/logo.ts`, the Android `ic_logo*.xml` and launcher foreground, the iOS `Design/LogoMark.swift` |
| `design/fonts.json` + `design/fonts/` | the faces and the role each takes, with their licences | `ui/src/fonts.css` and `ui/public/fonts/`, the Android `ui/Fonts.kt` and `res/font/`, the iOS `Design/Fonts.swift`, `Resources/Fonts/` and the `UIAppFonts` list |

A palette added to `palettes.json` is offered by every UI after one run of the script; each UI names
it in its own dictionary (the web UI's `settings.theme.<id>`), and the contrast test below checks it.
No code names a palette, a colour or a family.

## The palettes

Four, each a full set of tokens: **Ink** (dark, the default), **Mist** (light), **Violet** and
**Verdigris** (dark). A person picks one in Settings (Appearance), or **System**, which follows the
device: Mist by day, Ink by night. A choice stored by an older UI as "light" or "dark" becomes Mist
or Ink. The values are in `design/palettes.json`; the tokens, and what each is for:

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
| `seal` | the gold: only the hairline under the mark on the welcome sheet |
| `ok` / `warn` / `err` and their `-tint` | ready or measured; waiting or a lever that changes the reply; an error or a destructive action; the tints behind their words |
| `code-bg` | code blocks, inline code, a diff |
| `series` (six) | the parts of one whole, told apart by hue: part *i* takes `series-(i mod 6 + 1)`; each one 3:1 on `surface` |
| `shadow` | the colour of shadows and of a dialog's backdrop, at the strengths the script sets for a light or a dark palette |

The web UI also gets `--logo-line`, the colour of the mark's lines on that palette (ink on a light
one, paper on a dark one), from `design/logo.json`.

## Contrast

Every pair of a word and what it sits on meets WCAG AA: **4.5:1** for body text, **3:1** for
large text (18.5 px bold or 24 px), the edge of a control and a mark that carries meaning on its
own. The web UI's test (`ui/src/lib/contrast.test.ts`) reads every palette out of the generated
`palettes.css` and fails the build when a pair it lists drops below its bar, on every palette, the
shell's and the bubble's pairs included; a new pair a screen draws is added to that list in the
same change. A palette that cannot meet a pair is changed in `design/palettes.json`, never excused
(Verdigris's ground is a deeper green than the print's for this reason). Colour never says
something alone: a state has its words (and a dot or an icon beside them), a diff has its `+` and `−`.

## Type

Four faces, all SIL OFL 1.1 and bundled with their licences (`design/fonts/`), each with one role:

- **Gloock** (display): page and section titles, the wordmark "BIG MOE".
- **Crimson Pro** (text, 400, 400 italic, 700): every word a person reads: messages, labels of
  rows, buttons, help.
- **Arsenal SC** (caps): small capitals for what names rather than says: badges, the tag "ON EDGE",
  a phone's step markers.
- **JetBrains Mono** (mono): anything a person may paste or a machine wrote: code, a command, a
  path, a key, a diff.

Sizes on a 16 px base (Crimson Pro reads small): 24 (page title), 18 (section), 16 (body), 13
(help, captions, small buttons), 12 (badges). Line height 1.5 for reading, 1.25 for titles.
**Tabular digits** for every figure the engine reports, so a value that changes does not shift the
words around it. The person can set the text size (Settings, Appearance: 90 to 125%); every size
is relative to it.

## Geometry

- A **4/8 px grid**: spacing is 4, 8, 12, 16, 24, 32.
- **Square corners**: 2 px on sheets, controls, badges and the person's message: a sheet's paper
  edge, not a rounded card. Round only what slides or fills: a switch, a progress track, a meter.
- **Flat, like a print**: a sheet is `surface` on `bg` with a 1 px `line` edge and no shadow;
  only what floats over the page (a menu, a dialog, the preview over a narrow window) casts one.
  A field's edge is `line-strong`; the chosen segment of a choice is edged in `line-strong` too; the focused control has a 2 px `focus` ring 2 px outside it,
  always visible from the keyboard.
- **Controls**: 36 px tall (28 px small); a phone layout keeps every touch target at 44 px or more.
- Progress bars are 8 px tracks: `surface-2` track, `accent` fill. A share the engine measures on
  the Plan is a cell meter: see below.
- Icons are 16 or 20 px line drawings with a 1.5 px stroke, drawn for this UI (the web UI's are
  inline SVG in `ui/src/components/Icon.svelte`); a toolkit's own icons stand in on a platform that
  has a standard set.

## The logo and the engine's state

The mark is the app icon, the tab icon and the sign in the shell: 24 px beside the wordmark in
Gloock. Its body, gold and eyes keep their colours on every palette; only its lines follow the
ground (ink on a light palette, paper on a dark one), so it is never recoloured otherwise,
stretched or set on a busy background. The horizontal logo (`docs/assets/logo/horizontal*.svg`)
sets "BIG MOE" in Gloock over "ON EDGE" in Arsenal SC gold, drawn as outlines so it needs no font.
One more place carries the mark, and only this one:

- **The welcome**: on an empty conversation the mark at 64 to 96 px on the ground itself, no sheet
  around it (its frame is its own), with the `seal` gold as a hairline under it, over the engine's state in a few plain words ("Private:
  everything stays on this computer." with a model ready). While the engine works the mark fades
  between full and 45% over 1.4 s; nothing else in the app moves on its own. Web:
  `ui/src/components/ChipBuddy.svelte` (the mark itself is `Logo.svelte`). A conversation that has
  begun carries no strip of the engine's state over it.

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
colour and the free part in `surface-2`; every part held keeps at least one cell. Web:
`ui/src/components/CellMeter.svelte` (`role="meter"`, classes only) and `memoryCells` in
`ui/src/lib/plan.ts`.

## Disclosures

Whatever opens shows a chevron after its words that turns when it is open; the browser's own
triangle is never shown. A row that lays out its own summary draws the same chevron at its end.

## The preview

A file the agent made lies on the desk beside the conversation: the pane is `bg`, its name and
actions on top, the file itself on a `surface` sheet; full screen, the sheet takes
the whole window without margin or shadow.

## Motion

Short and functional: 120 ms for a hover or a toggle, 200 ms for a pane that opens or a bar that
fills, eased out. Nothing moves on its own except what reports progress (the mark while the engine
works, a skeleton's shimmer, a running tool's indicator). With the system's **reduced motion**
setting every transition and animation is cut to nothing.

## What each toolkit does with this

- **Web**: the tokens are CSS custom properties (`ui/src/palettes.css`, imported by `app.css`):
  with no choice made the system's appearance picks Mist or Ink, a choice sets `data-theme` on
  `<html>` to the palette's id. The faces are `@font-face` rules over the bundled files
  (`ui/src/fonts.css`), the roles `--display`, `--ui`, `--caps`, `--mono`. No component library,
  no style attribute (the server's Content-Security-Policy allows none).
- **Android**: a Material 3 colour scheme mapped from the chosen palette's tokens, light or dark by
  the palette, the status bar's icons to match; a `Typography` over the four faces; the mark as a
  vector drawable. Material's ripple stays: a phone's touch feedback is what the toolkit is for.
- **iOS**: the chosen palette's tokens as SwiftUI colours, the faces registered from the app
  bundle, the mark drawn from `LogoMark.swift`. The system's bars and sheets stay, tinted with the
  shell.

What is not in the language: gradients (but a skeleton's shimmer), blur, glows, rounded cards,
decorative animation, mascots that talk, and any colour that is not a token. A screen that needs
another colour has a layout problem.
