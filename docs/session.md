# Session mode

A fresh `bmoe-cli` process per prompt re-pays two fixed costs every time: the model load (tens
of seconds for a >RAM model) and the expert-cache warm-up ramp (the LRU cache starts empty, so
the first tokens miss often and read far more from flash than the steady state — see
[benchmarks.md](benchmarks.md)). Streaming was meant to avoid exactly this kind of repeated work.

Session mode amortises both. `Session` (`core/include/bmoe/session.h`) loads the model, discovers
the MoE expert tensors, and initialises the expert source **once**; each `generate()` then runs a
prompt against that resident state, and the expert LRU cache **survives between calls**, so a
second prompt starts warm.

```cpp
std::string err;
auto s = Session::open(cfg, err);      // model load + capture + source.init — once
s->generate({.prompt = "..."});        // prefill + decode; cache filled
s->generate({.prompt = "..."});        // starts warm — no reload, no cold ramp
```

`run()` (`runtime.h`) is a thin one-shot wrapper over `Session` — open, one generate, close — so
the byte-identity gates exercise the same machinery an interactive session uses. Gates **S1/S2**
assert that a second, warm generate produces output identical to the cold one-shot reference:
warming the cache changes latency, never the bytes.

## Independent prompts vs multi-turn chat

`GenerateRequest::clear_kv` selects between two modes:

- **`true` (new chat / independent prompt):** the KV cache and the engine-held conversation are
  dropped before the prompt runs. The expert cache stays warm. This is the one-shot path — `run()`
  always uses it, and the byte-identity gates exercise it.
- **`false` (continue):** the prompt continues the current conversation. In chat mode the Session
  owns the conversation (`chat_history`) and re-renders the model's chat template over the *whole*
  history each turn, so the caller sends only the new user message — not the running transcript.

**A conversation handed over whole.** A front-end that keeps its own record of a chat - a protocol
whose client resends the history on every request, an edited or regenerated turn - sets
`GenerateRequest::messages` instead of `prompt`. The list replaces the engine-held conversation and
its last message is the one answered; with `clear_kv = false` the KV is kept and reused by the
prefix rule below, so resending what the session already holds costs only the new turn. A turn that
fails or is cancelled puts the previous conversation back. `GenerateRequest::tools` and
`tool_choice` describe functions the model may call: they are rendered by the model's own chat
template and the calls come back in `RunResult::tool_calls`, parsed by llama.cpp's chat layer
(`core/src/engine/chat_messages.h` is the one adapter between `bmoe/chat.h` and that layer). Once
a call opens, sampling is held to the grammar the template ships with its tools
(`detail::ToolGrammar`, `core/src/engine/chat_parse.h`), outside any reasoning span. Whether that
grammar and the parser take more than one call in the turn is `GenerateRequest::parallel_tool_calls`;
unset, what the template supports, as llama-server decides it. The prompt is the same either way. A
finished turn the parser reads as nothing comes back as the raw generation.

**KV prefix reuse.** Re-rendering the full history would re-tokenize the entire conversation, but
most of it is already decoded into the KV. Each turn the engine diffs the freshly rendered tokens
against the stream currently in the KV (`prompt_stream.h`: the tokens in order, with an image as a
span of placeholders identified by its content hash), keeps the common prefix, removes the
divergent tail with `llama_memory_seq_rm`, and prefills only the suffix. So a follow-up turn pays
for its own tokens, not a full re-prefill — which matters because prefill is the slow phase on
device. An image is shared whole or not at all, and a cut never lands inside one. Under M-RoPE an
image takes fewer positions than tokens, so every cut and every batch after one is placed by the
stream's position map, not by its index. `BMOE_DONE.n_prompt` reports the tokens actually prefilled
this turn; `n_past` is the total context length after it.

**Context checkpoints.** Not every memory can be cut at an arbitrary position: a recurrent state
(Mamba, Gated DeltaNet) holds only its latest step, and `llama_memory_seq_rm` refuses a cut inside it.
A sliding-window cache keeps its window and one ubatch of cells, not the whole context (the session
opens it so, as llama.cpp's server does), and has dropped what fell out of it, yet accepts any cut: so
before a cut the session also checks that the window still holds what the first token after it reads
(`llama_memory_seq_pos_min`, the server's test), and treats a cut it does not as refused (gate G22c).
The engine keeps
checkpoints the way llama.cpp's server does (`--ctx-checkpoints`, default 8 where the server keeps 32,
since their memory is the expert cache's; `--checkpoint-min-step`, 8192 as there): the part of the state that cannot be cut is copied out through the public
state API (`llama_state_seq_get_data_ext` with `LLAMA_STATE_SEQ_FLAGS_PARTIAL_ONLY`, into `common`'s own
`common_prompt_checkpoint`) where the server takes them: at the start of a user message (the last one
always, an earlier one only `min_step` past the newest checkpoint), and `n_ubatch` + 4 and 4 tokens
before the end of the prompt, the prefill stopping at each of those points; and at the end of every
prompt and of every image. The user messages are found by the template's own message delimiters,
which llama.cpp reads off the template by rendering variants of it (`common_chat_params::message_delimiters`,
split into `common_chat_msg_spans`), so no model or family is named; a template that gives none keeps
the older rule, a checkpoint every `min_step` tokens of a prompt prefilled in pieces. The two near the
end are there because a template renders a past answer again differently from how it was sampled
(Qwen3.6 drops its think block), so the next request diverges a few tokens before the end of this
prompt, past a checkpoint taken only at the end: on 0.43.1 a follow-up on Qwen3.6 reused 0 tokens of 4447
with the prefill on the CPU, 1024 of 7015 on the GPU. The one at the first user message is the end of the system prompt
and tools, which a new conversation shares. When the list is full, a checkpoint an earlier request
took within `min_step` of the one before it goes first, then the oldest, as in the server, except the
preamble's: the checkpoint at the first user message goes last, when the list holds more than it and
the two a turn needs at its end. The oldest-first rule dropped it first, and a follow-up longer than a
ubatch takes four checkpoints of its own: with 4 kept, a new conversation after one prefilled the whole
system prompt again (#603, reported on two phones and an ARM server with a 4.3k-token preamble). With 2
kept nothing is held back. A refused cut restores the newest checkpoint at or before the divergence and
prefills from there (`core/src/engine/context_checkpoints.{h,cpp}`, the same position rule as the
server's). This is what an agent needs: a client resends the model's answer as text, the template
renders it back into tokens that need not be the ones sampled, and on a hybrid model the prompt then
diverged inside the recurrent state on most requests. Nothing asks what kind of model this is: a memory
that cuts anywhere has no partial state, keeps no checkpoint and never needs one. The cost is memory, the
size of that state per checkpoint; the first one of a session logs it (`context checkpoints: X MiB each`),
and `--ctx-checkpoints 0` turns them off. The plan charges that memory before it sizes the expert cache
(`checkpoint-budget`, [hardware-planning.md](hardware-planning.md#the-memory-ledger)), so a chat that
fills its checkpoints does not take it from what the cache already holds. A restored state is the state the same tokens computed, so it
is lossless; gate G22 checks it on the three memory kinds the tiny models cover, G22c a cut past a
window, and G27 a new conversation with the same system message, a follow-up, and a new conversation after a
long follow-up with 4 kept.

**Fallbacks and costs.** With no checkpoint to restore (none taken yet, or off), a memory that refuses
the cut is cleared and the whole prompt is prefilled again for that turn (correct, just slower). With
thinking **on**, the template strips the previous turn's reasoning on re-render, so the rendered
prefix diverges at the last answer and up to one answer's worth of tokens is re-prefilled per turn;
with thinking **off** (the default) the re-fed suffix is just the new user turn plus a few
wrapper tokens.

**A drop forgets the cells, not the buffers.** A new chat (`clear_kv = true`, or a prefix nothing
stands in for), a rollback with no checkpoint, perplexity and a discarded capture or warm-up all
drop the target context through one function, `clear_memory()`, which calls
`llama_memory_clear(..., data = false)`: the cells are freed and the buffers keep their bytes. A
free cell is masked out of attention, and the graph zeroes the recurrent state of a cell with no
source before reading it, so a stale byte never reaches the output. Clearing the data as well
memsets the whole KV, and the positions a conversation never reached are the zero pages of
llama.cpp's clear at allocation, which a kernel with compressed memory (zram on Android, the memory
compressor on macOS) keeps at almost no cost: the memset faults all of them back in at once, when a
new chat arrives on a device that has little room left. A prefill device changes nothing here: the
mask and the zeroing are read from the cells, wherever the device moved the bytes
([npu-prefill.md](npu-prefill.md)), so its state is not zeroed either, nor after the reservation
decode at load, nor between `decide()` calls. Gate G29 runs a new chat after a longer conversation
and compares it with the same chat in a fresh session, resident, streamed and with a prefill
device, and compares perplexity there with a fresh session bit for bit, which reads every
position's logits. Without compressed memory the change saves a memset and little memory.

**Reasoning is returned, not discarded.** On a thinking model the Session parses the reasoning span
out of the raw stream and carries it in its own field (`TokenMetrics`/`RunResult::reasoning`,
`delta_reasoning` on `BMOE_PROGRESS`, `reasoning` on `BMOE_DONE`) rather than dropping it. The answer text stays free of
it either way, so the byte-identity gates are unaffected; a caller that wants to show the thinking
reads the separate field. The parser wiring lives in `core/src/engine/chat_parse.cpp`
(see [seam.md](seam.md)). A turn whose answer was opened in the prompt (thinking off on a template
that ignores the flag, `thinking_control.cpp`) goes through the same parse: llama.cpp hands the parser
that opening as the generation prompt, so whatever the format closes an answer with is cut there too,
where the vocabulary does not stop on it.

## Cancel

`SessionConfig::stop` optionally borrows a caller-owned `std::atomic<bool>` until `open()` returns.
Every placement attempt, including an explicit fallback, uses the outer open's flag; a cancelled
placement is not retried or recorded as a device failure. Model weight loading (including a separate
MTP head and the answer-check reference) reads it through llama.cpp's public progress callback.
Opening also checks between its stages and drops an attempt that succeeded after cancellation.
It returns no session and sets `error` to "the load was stopped". In-flight metadata reads, context
creation, driver calls, warm-ups and weight-copy stages can finish before the next boundary; this
is cooperative cancellation, not a guarantee of immediate return. The flag is not used by later
generation. The fallback/late-success policy is covered without a model by `tests/opening_stop_test.cpp`.

`Session::cancel()` is thread-safe and interrupts an in-flight `generate()` at the next decode
boundary via llama's abort callback (installed unconditionally at open, so it works in serial and
overlap alike). It leaves the model and cache intact; the returned `RunResult` has `cancelled =
true`. In chat mode a cancel **rolls the turn back** to the reused prefix (dropping this turn's KV
and un-appending the user message) so prior turns stay usable and the conversation can continue.
Cancel is distinct from a fatal streaming error, which is sticky and ends the session: a read of an
expert or of a row-gathered table that fails stops the graph through the same abort callback, in
serial and overlap alike, and every later `generate()` fails with "expert stream I/O failed"
(`tests/expert_read_failure_test.cpp`). The cache then holds entries whose bytes never arrived, so
the session is closed and opened again rather than continued.

`GenerateRequest::stop` optionally borrows a caller-owned `std::atomic<bool>` until `generate()`
returns. The decoder's abort callback and the image encoder's eval callback read it alongside the
session's own cancel latch. The session resets its latch at the start of each generation, but never
resets the caller's flag: a stop raised before entry or during prefill is preserved. The borrowed
flag is detached on every exit, so it cannot cancel a later generation or `decide()` call. No polling
thread is involved. A caller that reuses its flag must clear it before submitting another request.

## Fixed context

`n_ctx` and `n_batch` are baked into the llama context at `open()`, before any prompt is known, so
size them for the longest prompt + generation the session will serve. A request that would overflow
`n_ctx` is rejected without tearing the session down.

## CLI and app

`bmoe-cli --session` exposes this over a line protocol (requests on stdin, `BMOE_*` responses on
stdout — see [telemetry.md](telemetry.md)). The Android example runs one such process per model:
the first prompt loads the model, later prompts reuse the warm process, and the session is freed on
an explicit **Unload** or after an idle timeout. Changing the model or any streaming setting
reopens the session; changing only the prompt, `n_predict`, or the thinking toggle does not.
