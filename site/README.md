# The showcase site

One static page that shows what the engine does, in the same look as every app (the bench,
[docs/design.md](../docs/design.md)), published at <https://helldez.github.io/BigMoeOnEdge/>.
The `site` workflow builds and deploys it on every push to `main` that touches `site/` or the
UI files it copies.

```bash
node site/build.mjs                       # writes site/dist
python3 -m http.server -d site/dist 8080  # open http://127.0.0.1:8080/
```

`build.mjs` copies `site/src` and the files `scripts/design.py` already writes for the web UI
(`ui/src/palettes.css`, `ui/src/fonts.css`, `ui/public/fonts`, `devices`, `mat`, `logo.svg`), so a
palette, a face or a drawing changed in `design/` reaches the site on the next build. `site.css`
names only the roles in `tokens.css`, which read the bench's tokens: Mist by day, Ink by night.

## What is on it, and where it comes from

- **The plan figure** (`src/plan.js`, `src/numbers.json`): machines, models and, for each choice of
  where the prompt and the tokens run, the speed. `--auto`'s own choice opens first. A number is
  **measured** when the README's tables, `docs/benchmarks.md`, `docs/npu-prefill.md` or a plan
  record has it; otherwise it is the planner's **estimate** from `bmoe-planlab simulate` on the
  machine's record, shown with its likely range. Placements the engine does not offer are left out,
  and a choice with neither shows "Not measured yet". A new release that re-measures a row updates
  it here too. Without JavaScript the page shows the two-card plan as a still drawing.
- **The range on a measured speed**: the measured run is the bottom and 1.5 times its top is the
  top (`HEADROOM` in `plan.js`), since the engine gets faster release by release and a measurement
  ages. The page does not explain the range. Re-measure a row and its bottom moves.
- **The sliders and the chart**: memory, graphics card, expert cache and drive. Off a machine's own
  values the number becomes a **rough guide**: the bytes one token reads (the layers' weights, plus
  the experts it picks) over the bandwidth of where they sit, the hottest experts on the card, the
  next in memory, the rest on the drive. Its four constants (the hit curve, and the share of card,
  memory and drive bandwidth reached) are fitted on the twelve measured `--auto` runs; it lands
  within about 40% of each. The chart places every catalog model (`catalog/models.json`) at the
  sliders' values, as the app's model chart does: speed across, parameters up, the reading pace
  (8 tokens a second, the server's `k_reading_tok_s`) marked. Each model's weights and experts come
  from its GGUF header (expert tensors, expert count and experts per token); Ornith-1.5 uses
  Qwen3.6's shape scaled to its file (both 35B-A3B), as no header of it was at hand.
- **The video** (`src/explainer.mp4`, poster `explainer.jpg`): what auto measures, the Wizard and
  Qwen4's speeds, narrated, with its captions in the picture. It loads only when played. Each speed
  is the best `--auto` run measured, rounded down: the cards from
  `docs/bench-data/2026-12-06-rented-qwen4`, the 16 GB Mac on a first load with 0.55.1. A file
  replaced here stays in the git history, so keep it small (1600 px wide, under 10 MB).
- **The examples' files**: each machine's number is for the file measured there, named beside it
  (quantization and size, from the README's Performance table and docs/benchmarks.md). The note
  above the controls says they are examples: the engine runs any MoE GGUF in any quantization.
- **Any machine, any model, How it works**: the README's What it does, How it works and The planner.
- **What it has been used for**: one row per use, with the release that shipped it, from
  CHANGELOG.md. A new use gets a row when its release ships.
- **Platforms**: the README's Platforms table.
- **Links**: the GitHub repository, its latest release and the TestFlight beta.
