// A turn's prompt: render it through the chat template, tokenize it, reuse what the KV already
// holds, and prefill the rest (Session::Impl::Turn, session_turn.h).
#include "session_turn.h"

namespace bmoe {

// Format the prompt. With chat on, render the model's OWN chat template (real Jinja) over the
// WHOLE conversation so far, and set up reasoning parsing so a thinking model's internal
// reasoning is stripped from the shown answer. req.think drives enable_thinking, per prompt.
bool Session::Impl::Turn::render_prompt(size_t first_kept) {
    // A message list replaces the engine-held conversation instead of adding one user turn to it.
    const bool replace = !req.messages.empty();
    // A raw turn is fed as text; anything that speaks through the template is refused. Its tokens
    // are diffed against what the context holds like any other turn's (reuse_kv_prefix).
    if (req.raw && (replace || !req.tools.empty() || structured() || !req.grammar.empty()))
        return fail(RunError::InvalidRequest, "a raw prompt takes no messages, tools, response format or grammar");
    if (replace && !chat_on)
        return fail(RunError::NeedsChatMode, "a message list needs chat turns: open the session with {chatml} on");
    // The images, in the order the rendered prompt places their markers: a message list renders
    // its messages in order, so their images concatenate.
    std::vector<common_chat_msg> replacement;
    if (replace)
        replacement = detail::to_common_messages(req.messages, first_kept, &images);
    else
        images = req.images;
    if (!images.empty() && !im.media)
        return fail(RunError::NoVision, "the request carries " + std::to_string(images.size()) +
                                            " image(s) and this model was loaded without a projector: load it "
                                            "with {mmproj} (the mmproj file of the same conversion) to read them");
    if (!req.grammar.empty() && (!chat_on || !req.tools.empty() || structured()))
        return fail(RunError::InvalidRequest,
                    !chat_on ? "a grammar needs chat turns: open the session with {chatml} on"
                             : "a grammar cannot be combined with tools or a response format, which build their own");
    // dt:req.render
    if (!chat_on) {
        prompt = req.prompt;
        return true;
    }
    auto thinking = detail::resolve_thinking(req, im.think_ctl, im.effort_levels);
    // A level the template is known to raise on is the request's to fix, said before anything changes; a
    // saved one is already left out (resolve_thinking).
    const std::string effort_err = detail::effort_refusal(thinking.effort, im.effort_levels);
    if (!effort_err.empty()) return fail(RunError::InvalidRequest, effort_err);
    try {
        if (replace) {
            history_before = std::move(im.chat_history);
            im.chat_history = std::move(replacement);
            history_replaced = true;
        } else {
            common_chat_msg user_msg;
            user_msg.role = "user";
            user_msg.content = req.prompt;
            im.chat_history.push_back(user_msg);
            history_pushed = true;
        }

        // The full conversation, not just this turn. The reasoning span and the turn header a
        // prefilled turn resumes after are rendered by llama.cpp's own handler for this
        // template, so no marker for any family is spelled out here. See thinking_control.h.
        const auto render = [&](const std::string & effort) {
            common_chat_templates_inputs inputs;
            // A grammar holds the answer from its first token, so the model is asked not to reason first.
            prefilled_answer = detail::build_turn_inputs(inputs, im.chat_history, thinking.think, im.think_ctl, effort);
            // The tools go to the template, which writes them in the syntax this model was trained
            // on, and the parser built from the same call reads the model's calls back out.
            if (replace)
                detail::add_tools(inputs, req.tools, req.tool_choice, req.parallel_tool_calls, im.parallel_tool_calls);

            inputs.json_schema = req.json_schema;
            return common_chat_templates_apply(im.chat_tmpls.get(), inputs);
        };
        common_chat_params cp =
            detail::render_with_effort(thinking, req.effort_from_settings, im.effort_levels, render);
        prompt = cp.prompt.str();
        parse_params = detail::build_parse_params(cp, im.vocab);
        message_delimiters = cp.message_delimiters;
        message_delimiters.tokenize(im.vocab);
        // Armed over the template's own span before a request grammar takes the generation prompt
        // away: a turn the prompt opens inside the span counts from its first token.
        reasoning_budget.init(cp, im.vocab, thinking.budget);
        // The request's own grammar stands for the template's: whole, from the answer's first
        // token, which is where the generation prompt ends.
        // dt:req.render.grammar
        if (!req.grammar.empty()) {
            cp.grammar = req.grammar;
            cp.grammar_lazy = false;
            cp.grammar_triggers.clear();
            cp.generation_prompt.clear();
        }
        // An explicit response format also constrains a prefilled answer: the template
        // owns the grammar and its generation prefix, including any reasoning envelope.
        std::string grammar_err;
        if (!prefilled_answer || constrained()) {
            const bool ready = grammar.init(cp, im.vocab, grammar_err);
            if (constrained() && (!ready || !grammar.active())) {
                undo_history();
                // grammar_err speaks of the template's grammar; this one is the request's.
                if (!req.grammar.empty())
                    return fail(RunError::InvalidRequest, "the grammar does not parse as GBNF with a root rule");
                return fail(RunError::TemplateRejected,
                            "the template cannot apply the response schema: " +
                                (grammar_err.empty() ? "no grammar was produced" : grammar_err));
            }
            if (!ready) log_printf(LogLevel::Warn, "tool-call grammar not applied (%s)", grammar_err.c_str());
        }
        // dt:req.render.thinking-summary
        if (thinking.fallback)
            res.summary.thinking_fallback =
                ThinkingFallback{thinking.budget, thinking.effort, reasoning_budget.active()};
    } catch (const std::exception & e) {
        // A lone prompt can still be fed raw. A message list cannot: there is no single string
        // to fall back to, and a conversation the template refuses is the caller's to fix.
        const bool was_replace = history_replaced;
        undo_history();
        if (was_replace || structured()) {
            const std::string level = detail::effort_raised(thinking.effort, im.effort_levels);
            if (!level.empty()) return fail(RunError::InvalidRequest, level);
            return fail(RunError::TemplateRejected,
                        std::string("the chat template rejected the conversation: ") + e.what());
        }
        log_printf(LogLevel::Warn, "chat template apply failed (%s); using raw prompt", e.what());
        chat_on = false;
    }
    return true;
}

// Tokenize the prompt and settle the answer's budget against the room the context has left.
bool Session::Impl::Turn::tokenize_prompt() {
    // dt:req.tokenize
    if (!images.empty()) {
        // Text and images together: the projector's tokenizer splits the prompt at its markers
        // and sizes each image in tokens and positions. The text-only path below stays as it
        // was, byte for byte, for every prompt without an image.
        std::string err;
        bool invalid = false;
        if (!im.media->tokenize(prompt, images, /*add_special*/ true, tk, err, invalid)) {
            undo_history();
            // Nothing was decoded yet: a request at fault (a marker count, an image the
            // projector cannot read or one too large) leaves the session usable.
            return fail(invalid ? RunError::InvalidRequest : RunError::Failed, err);
        }
        // An image that must go in one pass and is wider than the graph: refused here, with the
        // context untouched, rather than failing half way through the prefill.
        const std::string too_wide = im.media->width_refusal(tk, (int) llama_n_ubatch(im.ctx.get()));
        if (!too_wide.empty()) {
            undo_history();
            return fail(RunError::InvalidRequest, too_wide);
        }
        n_prompt = (int) tokens.size();
    } else {
        tokens = common_tokenize(im.vocab, prompt, /*add_special*/ true, /*parse_special*/ true);
        n_prompt = (int) tokens.size();
    }
    if (n_prompt < 1) {
        undo_history();
        return fail(RunError::EmptyPrompt, "empty prompt after tokenization");
    }
    // n_predict is a ceiling on the answer, not a reservation: the answer gets what the context
    // has left after the prompt, and stops there with the budget spent, as a length stop. Only a
    // prompt that leaves no room at all is refused. Reserving the whole ceiling refused a
    // two-word prompt whenever the ceiling was set near the context size (#138).
    const int ctx_room = im.cfg.n_ctx - n_prompt - k_turn_end_reserve;
    if (ctx_room < 1) {
        undo_history();
        return fail(RunError::ContextFull,
                    "the conversation (" + std::to_string(n_prompt) + " tokens) is longer than {ctx-size} (" +
                        std::to_string(im.cfg.n_ctx) +
                        " tokens): start a new conversation, or load the model with a larger {ctx-size}");
    }
    // No ceiling at all (0) is the context's room: the budget then grows with the context.
    // dt:req.budget
    n_predict = req.n_predict > 0 ? std::min(req.n_predict, ctx_room) : ctx_room;
    user_starts.clear();
    if (chat_on && !message_delimiters.delimiters.empty()) {
        // An image's placeholders are no tokens a delimiter could match: stepped over, as the server does.
        std::map<size_t, size_t> skips;
        for (const detail::MediaSpan & m : tk.stream.media)
            skips[m.begin] = m.n_tokens;
        for (const common_chat_msg_span & sp : message_delimiters.split(tokens, skips).spans)
            if (sp.role == COMMON_CHAT_ROLE_USER) user_starts.push_back(sp.pos);
    }
    return true;
}

// Probe candidate prompts without decoding: template overhead, the retained system messages and
// the projector's actual image spans all count. Only the selected suffix is ever prefilled.
bool Session::Impl::Turn::prepare(std::optional<Turn> & out, Impl & im, const GenerateRequest & req, RunResult & res) {
    const auto try_from = [&](size_t first) {
        res = {};
        Turn & t = out.emplace(im, req, res);
        return t.render_prompt(first) && t.tokenize_prompt();
    };
    if (try_from(0)) return true;
    // dt:req.trim-history
    if (!req.trim_chat_history || res.error_kind != RunError::ContextFull) return false;

    // A boundary is a USER message: every assistant call and every result of a turn is kept or
    // dropped together, including the replies after the latest user. System messages always stay.
    std::vector<size_t> users;
    for (size_t i = 0; i < req.messages.size(); ++i)
        if (req.messages[i].role == "user") users.push_back(i);
    if (users.empty()) return false;
    // An imported transcript may open with an assistant greeting, without a preceding user.
    const bool preface = std::any_of(req.messages.begin(), req.messages.begin() + users.front(),
                                     [](const ChatMessage & m) { return m.role != "system"; });
    size_t lo = preface ? 0 : 1, hi = users.size() - 1;
    if (lo > hi) return false;
    while (lo < hi) {
        if (im.cancelled()) {
            res = {};
            res.ok = res.cancelled = true;
            return false;
        }
        const size_t mid = lo + (hi - lo) / 2;
        const bool fits = try_from(users[mid]);
        // A template may reject a particular suffix. It need not reject a shorter one.
        if (!fits && res.error_kind != RunError::ContextFull && res.error_kind != RunError::TemplateRejected)
            return false;
        const bool headroom = fits && out->n_prompt <= im.cfg.n_ctx / 2;
        if (fits) out->undo_history(); // a sizing probe does not commit a history
        if (headroom)
            hi = mid;
        else
            lo = mid + 1;
    }
    // The latest turn alone may take more than half: keep it if it fits the actual window.
    if (!try_from(users[lo])) return false;
    im.clear_chat_memory();
    res.dropped_turns = lo;
    for (size_t i = 0; i < users[lo]; ++i)
        if (req.messages[i].role != "system") ++res.dropped_messages;
    return true;
}

Session::Impl::Turn::ShownView Session::Impl::Turn::shown_view(const common_chat_input & in, bool partial) const {
    const std::string & raw = in.text;
    if (!chat_on) return {raw, ""};
    // A prefilled turn resumes mid-answer, and is read by the same parse: llama.cpp hands the
    // parser the prefill as the generation prompt (continue_final_message), so the turn header it
    // anchors on is there, and what the format closes the answer with is cut as in any turn. The
    // raw stream is the answer only where that close is an end-of-generation token; where it is
    // text (a block that ends with a marker the vocabulary does not stop on), it showed.
    try {
        common_chat_msg msg = common_chat_parse(in, partial, parse_params);
        forget_prefilled_reasoning(msg);
        if (prefilled_answer && !structured() && detail::parsed_nothing(msg) && !raw.empty() && !partial)
            return {raw, ""};
        return {msg.content, msg.reasoning_content, detail::from_common_tool_calls(msg.tool_calls)};
    } catch (const std::exception & e) {
        if (structured()) return {}; // never leak an unparsed reasoning/tool envelope as JSON
        detail::warn_parse_failed_once(e.what());
        return {raw, ""};
    }
}

// Reuse the KV prefix already decoded from earlier turns (on a chat session, a raw prompt's turn
// included: the diff is over tokens, whatever rendered them): find how many
// leading tokens still match the cache, drop the divergent tail, and prefill only the suffix.
// Keeping at least one token to decode means a turn is never a no-op. clear_kv leaves
// kv_tokens empty, so n_common = 0 and this reduces to a full prefill — the one-shot path the
// byte-identity gates exercise stays unchanged.
void Session::Impl::Turn::reuse_kv_prefix() {
    // dt:req.reuse
    if (!keeps_kv || im.kv.empty()) return;
    const size_t max_common = tokens.size() > 0 ? tokens.size() - 1 : 0;
    n_common = im.kv.common_prefix(tk.stream, max_common);
    // A memory that cannot be cut here (a recurrent state, a sliding window) goes back to the
    // newest checkpoint before the divergence, and only a context with none starts again.
    if (n_common < im.kv.size()) n_common = im.keep_kv_prefix(n_common);
    // The draft context mirrors the target's positions, so it has to be rewound to the SAME
    // point — including when n_common did not move, since the previous turn left it holding
    // everything it generated. Miss this and the first prefill batch of the turn starts at a
    // position the draft context already has, which llama.cpp rejects outright: the second
    // message of a conversation fails while the first always works.
    if (im.ctx_dft && !llama_memory_seq_rm(llama_get_memory(im.ctx_dft.get()), 0, im.kv.pos_at(n_common), -1))
        llama_memory_clear(llama_get_memory(im.ctx_dft.get()), true);
}

// Roll this turn back to the state before it started: drop the KV added this turn, forget the
// tokens we fed, and un-append the user message. Used on cancel so prior turns stay usable.
void Session::Impl::Turn::rollback_turn() {
    if (keeps_kv) {
        // A cleared context cannot leave a reusable prefix in the bookkeeping: n_common follows it.
        n_common = im.keep_kv_prefix(n_common);
        undo_history();
    } else {
        im.clear_memory(ctx);
    }
    // Whatever the target rolled back to, the draft context follows: a cancelled turn that left
    // the two at different positions would fail the NEXT turn, not this one.
    if (im.ctx_dft) {
        const llama_pos keep = keeps_kv ? im.kv.pos_at(n_common) : 0;
        if (!llama_memory_seq_rm(llama_get_memory(im.ctx_dft.get()), 0, keep, -1)) {
            llama_memory_clear(llama_get_memory(im.ctx_dft.get()), true);
            // Both contexts must resume at the same prefix after an aborted turn.
            im.clear_memory(ctx);
            im.forget_kv_tokens();
            n_common = 0;
        }
    }
}

// Route trace: frame one decode's rows, then hand them to the sink once it has returned —
// never from inside the callback, which runs on a compute thread mid-graph. `base_pos` is
// the context position of the batch's first token, so prefill rows carry real step numbers.
void Session::Impl::Turn::trace_begin(int base_pos, int n_tokens, int phase) {
    // Not a trace concern, but the same per-decode frame: the drop policy is decode-only
    // unless armed for prefill, so it has to be told which phase this batch is.
    im.hook->set_batch_phase(phase);
    if (im.route_trace) im.hook->begin_trace_batch(base_pos, n_tokens, phase, im.turn);
    im.hook->begin_record_batch(phase, n_tokens);
    // A node is computed once for the whole batch, not per token, so a prefill chunk's graph is
    // attributed to its last position rather than pretending to split across the chunk.
    if (im.compute_trace) im.hook->begin_compute_batch(base_pos + n_tokens - 1, phase, im.turn);
    trace_phase = phase;
    trace_step = base_pos + n_tokens - 1;
}

void Session::Impl::Turn::trace_flush() {
    // Close the compute trace's dangling interval FIRST: at layer granularity the "post" row
    // is charged the wall since the last boundary, and everything trace_flush does before the
    // close would be billed to the LM head.
    if (im.compute_trace) im.hook->end_compute_batch();
    im.hook->end_record_batch();
    if (im.route_trace) {
        im.hook->end_trace_batch();
        std::vector<RouteTraceRow> & rows = im.hook->trace_rows();
        if (!rows.empty()) im.route_trace->on_rows(rows.data(), rows.size());
        rows.clear();
    }
    if (im.compute_trace) {
        std::vector<ComputeTraceRow> & rows = im.hook->compute_rows();
        if (!rows.empty()) im.compute_trace->on_rows(rows.data(), rows.size());
        rows.clear();
    }
    if (im.io_trace) {
        // The reads carry no frame of their own — a lane does not know which token it serves —
        // so stamp them with the decode they were drained after.
        im.source.take_io_trace_rows(im.io_rows_scratch);
        for (IoTraceRow & r : im.io_rows_scratch) {
            r.turn = im.turn;
            r.phase = trace_phase;
            r.step = trace_step;
        }
        if (!im.io_rows_scratch.empty()) im.io_trace->on_rows(im.io_rows_scratch.data(), im.io_rows_scratch.size());
        im.io_rows_scratch.clear();
    }
}

// ── prefill (chunked by n_batch; positions auto-continue from the reused prefix) ──
// The caller holds the PlacementGuard for the rest of the turn.
bool Session::Impl::Turn::prefill() {
    // Prefill attribution (#173): the cumulative counters are pinned before the prompt chunks so
    // their deltas across prefill carry the same wall-additive terms the decode phase reports.
    // The session layer already holds everything needed; the streamer is untouched.
    prefill_tally.begin(moe.enabled, im.source);
    const auto t_prefill0 = clock_t_::now();
    spec_on = im.cfg.spec.enabled();
    driver_on = im.draft_driver != nullptr;
    if (tk.stream.has_media()) im.media_in_conversation = true;
    // dt:req.media-spec-off
    if (im.media_in_conversation && (spec_on || driver_on)) {
        if (!im.media_spec_logged) {
            im.media_spec_logged = true;
            log_printf(LogLevel::Info, "speculation is off for a conversation holding an image: the draft "
                                       "reads tokens, and an image's are embeddings. It is back with a new "
                                       "conversation");
        }
        spec_on = false;
        driver_on = false;
    }
    // Sync the on-device backend sampler before prefill runs so even the prompt's final decode
    // skips transferring full-vocabulary FP32 logits to host memory when eligible.
    im.backend_sampler.sync(ctx, detail::classify_backend_sampler(req, im.cfg.sampling, grammar.active(), spec_on));
    // With a prefill device the prompt goes in one ubatch per decode, so each graph's width is one
    // we chose and can place: wide pieces on the device, a narrow tail on the CPU. Left to
    // llama_decode, a batch would be split into ubatches whose last one could be one token wide —
    // the shape of the decode graph that follows, which llama.cpp would then reuse without
    // re-scheduling it.
    const int pf_step = im.prefill ? prefill_piece(im.cfg) : im.cfg.n_batch;
    arena_read0 = im.prefill ? im.prefill->arena_read_bytes() : 0;
    arena_cache0 = im.prefill ? im.prefill->arena_cache_bytes() : 0;
    arena_stall0 = im.prefill ? im.prefill->arena_stall_seconds() : 0.0;
    const long long device_nodes0 = im.hook->device_nodes();
    const int turn = ++im.checkpoint_turn;
    const detail::ContextCheckpoints::Stops stops{&user_starts, n_prompt, pf_step, (int) llama_n_ubatch(ctx)};
    size_t next_media = 0; // the first span at or after i
    // Where the prefill stands, for a front-end to show while no token exists yet.
    const auto progress = [&](int i) {
        if (req.on_prefill)
            req.on_prefill(
                PrefillProgress{n_prompt, (int) n_common, i - (int) n_common, clock::seconds_since(t_prefill0)});
    };
    progress((int) n_common);
    for (int i = (int) n_common; i < n_prompt;) {
        while (next_media < tk.stream.media.size() && tk.stream.media[next_media].begin < (size_t) i)
            ++next_media;
        const detail::MediaSpan * span =
            next_media < tk.stream.media.size() && tk.stream.media[next_media].begin == (size_t) i
                ? &tk.stream.media[next_media]
                : nullptr;
        // A text run ends where the next image begins; an image goes in whole, as its own graphs.
        const int run_end = next_media < tk.stream.media.size() ? (int) tk.stream.media[next_media].begin : n_prompt;
        // dt:req.prefill.chunk
        int chunk = span ? (int) span->n_tokens : std::min(pf_step, run_end - i);
        // A text piece stops where a checkpoint is due (a user message's start, the prompt's last
        // tokens), and the checkpoint is taken at the start of the piece, before it is decoded.
        if (keeps_kv && !span) chunk = (int) (im.checkpoints.next_stop(stops, i, chunk) - i);
        // dt:req.checkpoint.create
        if (keeps_kv && i > (int) n_common && im.checkpoints.wanted_at(stops, i, chunk))
            im.checkpoints.create(im.checkpoint_contexts(), i, turn,
                                  !user_starts.empty() && (size_t) i == user_starts.front());
        if (im.prefill) {
            // dt:req.prefill.place
            const bool on_dev = im.place_prefill(chunk >= im.cfg.prefill.min_tokens);
            if (on_dev) prefill_device_tokens += chunk;
        }
        trace_begin(i, chunk, /*phase*/ 0);
        int rc;
        llama_batch pf{};
        // dt:req.prefill.batch
        if (span) {
            // The image: encoded by the projector, decoded as embeddings at the positions the
            // projector gives it, through the same placed decode as a text batch.
            rc = im.media->decode_media(ctx, tk, next_media, tk.stream.pos_at((size_t) i), pf_step,
                                        [&](llama_batch_ext * b) { return im.decode_placed_ext(ctx, b); });
        } else {
            if (driver_on) {
                // Positions are absolute here — the prompt token at index i sits at position i,
                // reused prefix included — which is exactly what llama_batch_get_one would have
                // inferred.
                batch_fill(im.mtp_batch, tokens.data() + i, chunk, /*pos0*/ i, /*all_logits*/ false);
                pf = im.mtp_batch;
            } else if (tk.stream.has_media() || im.kv.has_media()) {
                // After an image the positions no longer equal the indices: spelled out.
                batch_fill(im.media_batch, tokens.data() + i, chunk, tk.stream.pos_at((size_t) i), false);
                pf = im.media_batch;
            } else {
                pf = llama_batch_get_one(tokens.data() + i, chunk);
            }
            rc = im.decode_placed(ctx, pf);
        }
        i += chunk;
        if (rc != 0) {
            // dt:req.prefill.fail
            if (im.cancelled()) {
                rollback_turn();
                res.ok = true;
                res.cancelled = true;
                return false;
            }
            if (im.source.fatal()) return fail(RunError::Failed, "expert stream I/O failed during prefill");
            im.keep_failed_width_if_lost(rc);
            return fail(RunError::Failed, "prefill decode failed");
        }
        trace_flush();
        progress(i);
        // The end of an image is a prompt end's equal: it is what costs the most to redo, and the
        // next turn can diverge a few tokens past it (a template drops a past turn's empty think
        // block), where a memory that cannot be cut falls back to the newest checkpoint before the
        // divergence. Without one here that was the one before the image, and the image was
        // encoded and prefilled again on every turn after it.
        if (keeps_kv && span) im.checkpoints.create(im.checkpoint_contexts(), i, turn);
        // The draft context has to walk the prompt too: its KV must reach the last prompt position
        // or the first draft is made from a hidden state that never saw the prompt. It is a second
        // context on the host's backends, so the weights go home for its walk, slots kept, and the
        // next wide chunk takes them out again.
        if (driver_on) {
            const auto d0 = clock_t_::now();
            if (im.prefill) im.place_prefill(false, /*hold_slots*/ true);
            if (!common_speculative_process(im.draft_driver.get(), to_common_batch(pf)))
                return fail(RunError::Failed, "MTP draft context failed to process the prefill batch");
            // Timed only where a load times the decode without a draft (Trials::draft_off): queued on a device
            // like the target's chunks, it is waited for here so its time is its own, a wait no other load
            // pays.
            if (im.trials.draft_off && im.ctx_dft) {
                llama_synchronize(im.ctx_dft.get());
                prefill_draft_seconds += clock::seconds_since(d0);
            }
        }
    }
    im.place_prefill(false); // decode reads the host bindings
    prefill_device_nodes = im.hook->device_nodes() - device_nodes0;
    // The suffix is now in the KV; record it so the next turn can diff against it.
    if (keeps_kv) im.kv.append(tk.stream, n_common, (size_t) n_prompt);
    // The end of this prompt is where the next request most often diverges: a client sends the
    // answer back as text, and the template's tokens for it need not be the ones sampled.
    if (keeps_kv && im.checkpoints.create(im.checkpoint_contexts(), n_prompt, turn) && !im.checkpoint_size_logged) {
        im.checkpoint_size_logged = true;
        log_printf(LogLevel::Info, "context checkpoints: %.1f MiB each, up to %d kept",
                   units::to_mib((double) im.checkpoints.bytes() / im.checkpoints.count()), im.cfg.ctx_checkpoints);
    }
    // Announced only once the prompt is in both contexts: begin() checks how far the draft context
    // has actually got, so calling it before prefill would warn about a gap that is about to close.
    if (driver_on) common_speculative_begin(im.draft_driver.get(), /*seq_id*/ 0, tokens);
    llama_synchronize(ctx); // the last chunk may still be queued on a device, as in the decode bracket
    prefill_seconds = clock::seconds_since(t_prefill0);
    // Prefill attribution, closed here (the begin() snapshot sits above the chunk loop): deltas
    // of the cumulative counters across the prompt, the quantities the decode phase reports per
    // token. Read with the same rules: io is summed lane busy time under overlap, stall is the
    // union of stalled intervals, cpu is whole-process (upper bound on compute-thread time).
    prefill_tally.end(moe.enabled, im.source);
    logits = im.backend_sampler.active() ? nullptr : llama_get_logits_ith(ctx, -1);
    return true;
}

} // namespace bmoe
