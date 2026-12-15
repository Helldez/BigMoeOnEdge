# N-gram drafting on a resident model (2026-11-30)

`docs/ngram.md` measures n-gram drafting on a phone that **streams** its experts, and it loses there:
the widened verify batch is 96.3 % of what speculation costs in bytes, because every verify position
routes experts that are then read from flash. This session asks the other question: what does the same
source cost when nothing is streamed, and the verify batch is a wider graph on a device that is not
working hard?

Phone: 16 GB, Hexagon v85, Android 17, 0.50.1 debug build. Model: **Qwen3-8B Q4_K_M, dense, 5.0 GB,
fully resident on the NPU** (`--device-list HTP0 --gpu-layers 99`, `HTP0 model buffer size =
4894.49 MiB`, `offloaded 37/37 layers`). Greedy (`--temp 0 --top-k 1`), `-c 2048`, 4 compute threads,
one run per cell.

## Copy prompt (the shape the source is for)

The prompt carries a passage twice and asks for it back word for word, so the answer repeats text the
source can look up. 24 tokens generated.

| cell | tok/s | vs off | acceptance | tokens per verify | drafted steps |
|---|---:|---:|---:|---:|---:|
| off | 12.9 | 1.0x | — | — | — |
| `--ngram --draft 3` | 28.8 | 2.2x | 16/16 | 3.00 | 6 of 8 |
| `--ngram --draft 6` | 35.6 | 2.8x | 18/18 | 4.00 | 3 of 6 |
| `--ngram --draft 8` | 43.0 | 3.3x | 19/19 | 4.80 | 3 of 5 |

A second baseline cell read 12.4 tok/s and a second draft-8 cell 40.5, so the off cell is 12.4-12.9 and
draft 8 is 40.5-43.0. The off and draft-8 cells generated the same 24 tokens.

The engine's own counter says the drafting is free:

```
ngram: drafting costs 0.0000 s/token on top of decode -> 40.45 tok/s effective (vs 40.45 reported)
```

## Prose prompt (the shape it declines)

"Explain how a phone NPU differs from its GPU", 48 tokens. Nothing repeats, so the source mostly
declines and the loop is a plain decode:

| cell | tok/s | acceptance | tokens per verify | drafted steps |
|---|---:|---:|---:|---:|
| off | 13.5 | — | — | — |
| `--ngram --draft 3` | 14.3 | 6/9 | 1.14 | 3 of 42 |

Within the run-to-run band of the off cell (12.4-12.9 on the copy prompt, 13.5 here): no cost and no
gain, which is the property the source was built for.

## What the greedy requirement costs

Speculation is greedy-only in this engine, and the models disagree about whether that is acceptable:

- **Qwen3-8B** forbids it in thinking mode. Its card: "For thinking mode, use Temperature=0.6,
  TopP=0.95, TopK=20, and MinP=0 ... **DO NOT use greedy decoding**, as it can lead to performance
  degradation and endless repetitions", and it suggests `presence_penalty` 0-2 against loops, which
  speculation rejects along with any temperature (`--mtp needs greedy decoding (--temp at 0)`).
  Non-thinking mode is only a suggestion (0.7 / 0.8 / 20), not a prohibition.
- **Inkling 2 Mini** publishes no sampler settings, but its card's limitation section names the
  failure mode greedy amplifies: "the model sometimes became stuck in long reasoning loops, or
  repeatedly re-checked its own work without making progress, particularly when debugging code."

Sampling itself costs nothing here: 192 tokens of thinking ran at 12.86 tok/s greedy against 12.74 at
the card's thinking sampler, and neither showed measurable looping at that length (3.8 % against
4.1 % of 8-grams repeated). So the trade is not "speed against sampling cost", it is "the model's
recommended sampler against 2-3x on text that repeats". That bounds where the cell above applies:
echoing files, quoting, tool-call JSON and code transcription, not open conversation.

## Why this does not contradict the streamed measurement

`docs/ngram.md` attributes its device loss to flash: "of 38832 MiB streamed at draft 3, 1446 (3.7 %)
was the head's own routing and 96.3 % the widened verify batch". Nothing here is streamed, so that
cost is absent: the verify batch is more HVX/HMX work on a part that decodes at 11-13 tok/s, and the
same session reserved a 424 MiB compute buffer whether it drafted or not. The rollback snapshots the
page blames for the copy-prompt fault storm are real but small at a 114-token context on a machine
with 3.2 GiB free (`0.00 major faults/token`, reported by the run itself).

## Flags, for reproduction

```
--device-list HTP0 --gpu-layers 99 --temp 0 --top-k 1 -c 2048 --ngram --draft 8
```

`--draft` accepts 1..8 (`config error: --draft must be between 1 and 8`); 8 is the ceiling measured
here. Speculation needs greedy decoding, and `docs/ngram.md` explains why neither source may sit in a
byte-identity gate.
