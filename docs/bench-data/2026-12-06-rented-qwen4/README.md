# Qwen4-35B-A3B and Inkling 2 Mini on rented NVIDIA cards (2026-12-04 to 2026-12-07)

Rented Linux boxes, one card or two, each run through the same harness:
`bmoe-server --ctx-size N -m <model>` with no other flag, so every plan is `--auto`. Two loads on one
data dir: the second plans from the first's record. The client streams `/v1/chat/completions`,
greedy, thinking off, 512 tokens for a prose and a code prompt; decode is the client's own
(tokens - 1) over the time from the first streamed token to the last, the median of the rounds after
the first. The page cache was dropped before every load.

Builds: 0.52.0 (2026-12-04), 0.52.3 built from its tag (2026-12-06), 0.53.0's release archive
(2026-12-07, the GTX 1650).

## Qwen4-35B-A3B, Unsloth UD-IQ3_XXS (28.7 GB in two files)

| Card | Host RAM | Experts from (the plan) | Decode tok/s, prose / code |
|---|---:|---|---:|
| RTX 5090 32 GB | 108 GiB | GPU, its multi-token-prediction head drafting | 239 / 307 |
| RTX 4090 24 GB | 108 GiB | GPU, drafting | 168 / 225 |
| RTX 3090 24 GB | 251-472 GiB | GPU, drafting | 126-130 / 166-172 |
| RTX 5070 Ti 16 GB | 125 GiB | RAM, a 9.5 GiB cache on the card | 114 / 111 |
| RTX 5070 12 GB | 126 GiB | RAM, a 5.6 GiB cache on the card | 92 / 91 |
| RTX 3060 12 GB | 251 GiB | RAM, a 5.8 GiB cache on the card | 55 / 55 |
| 2x RTX 3060 12 GB | 251 GiB | both cards, drafting | 76 / 100 |
| 2x RTX 3070 8 GB | 503 GiB | RAM, a 5.9 GiB cache split over the cards | 60 / 59 |

The same 5090 with Unsloth UD-Q4_K_XL (36.2 GB): 227 / 268 (1024-token answers).

On the 3060 and the 5070 Ti the plan left drafting off; `--mtp` pinned gave 66 / 85 and 113 / 150.
On 0.52.3 the second load of the 3090 and of the two 3060s planned drafting off and decoded
10-33% slower than the first; the table gives the first load.

## Qwen4-35B-A3B, MACaQ-R 3-bit (25.0 GB)

| Card | Host | Experts from | Decode tok/s, prose / code | Prefill, 6k-token prompt |
|---|---|---|---:|---:|
| GTX 1650 4 GB | 62 GiB, a Xeon without AVX2 | RAM | 9 / 13 | 71-92 |

## Inkling 2 Mini, IQ4_NL (17.6 GB)

| Card | Experts from | Decode tok/s |
|---|---|---:|
| RTX 3090 24 GB | GPU | 87 |
| 2x RTX 3060 12 GB | both cards | 29 |
| RTX 5070 12 GB | RAM, every layer's experts on the cores | 24 |

## Against Strata, same box and file (2026-12-04)

Strata ran the same UD-IQ3_XXS through `strata launch --family qwen4-35b-a3b --model ud-iq3_xxs
--model-path <dir>`; its GGUF path drafts with n-grams even with drafting off.

| Card | BigMoeOnEdge | Strata |
|---|---:|---:|
| RTX 5090 32 GB | 239 / 307 | 297 / 328 |
| RTX 4090 24 GB | 168 / 225 | 225 / 256 |
| RTX 3090 24 GB | 126 / 166 | 166 / 188 |
| RTX 5070 Ti 16 GB | 114 / 111 | 169 / 191 |
| RTX 3060 12 GB | 55 / 55 | 78 / 87 |
