// A turn's decode loop: sampling, drafting, the verify decode, acceptance, and what each token
// emits and costs (Session::Impl::Turn, session_turn.h).
#include "session_turn.h"

namespace bmoe {

// Build the request's chain over the session's settings, before the first token is sampled. The
// penalties look back over the prompt too, as llama.cpp's server feeds them. A session penalty
// builds it for a request that sets no sampling as well: the session's own chain is never reset
// between the turns of a chat, so a penalty there would count every earlier conversation. False
// for a request the vocabulary cannot honour.
bool Session::Impl::Turn::arm_sampler() {
    const SamplingConfig & d = im.cfg.sampling;
    // dt:req.sampler
    if (!req.sampling && !d.penalized()) return true;
    static const RequestSampling unset{};
    const RequestSampling & r = req.sampling ? *req.sampling : unset;
    for (const auto & b : r.logit_bias)
        if (b.first < 0 || b.first >= im.n_vocab) {
            rollback_turn();
            return fail(RunError::InvalidRequest,
                        "logit_bias names token " + std::to_string(b.first) + ", outside the model's vocabulary");
        }
    const float temp = r.temp.value_or(d.temp);
    const float repeat = r.repeat_penalty.value_or(d.repeat_penalty);
    const float frequency = r.frequency_penalty.value_or(d.frequency_penalty);
    const float presence = r.presence_penalty.value_or(d.presence_penalty);
    const bool penalties = repeat != 1.0f || frequency != 0.0f || presence != 0.0f;
    own_sampling = true;
    if (temp <= 0.0f && !penalties && r.logit_bias.empty()) return true; // argmax
    llama_sampler * c = llama_sampler_chain_init(llama_sampler_chain_default_params());
    turn_chain.reset(c);
    if (!r.logit_bias.empty()) {
        std::vector<llama_logit_bias> bias;
        for (const auto & b : r.logit_bias)
            bias.push_back({b.first, b.second});
        llama_sampler_chain_add(c, llama_sampler_init_logit_bias(im.n_vocab, (int32_t) bias.size(), bias.data()));
    }
    const int window = r.penalty_last_n.value_or(d.penalty_last_n);
    const int last_n = window < 0 ? im.cfg.n_ctx : window;
    if (penalties)
        llama_sampler_chain_add(c, llama_sampler_init_penalties(im.n_vocab, last_n, repeat, frequency, presence));
    if (temp <= 0.0f) {
        llama_sampler_chain_add(c, llama_sampler_init_greedy());
    } else {
        llama_sampler_chain_add(c, llama_sampler_init_top_k(r.top_k.value_or(d.top_k)));
        llama_sampler_chain_add(c, llama_sampler_init_top_p(r.top_p.value_or(d.top_p), /*min_keep*/ 1));
        if (r.min_p.value_or(0.0f) > 0.0f) llama_sampler_chain_add(c, llama_sampler_init_min_p(*r.min_p, 1));
        llama_sampler_chain_add(c, llama_sampler_init_temp(temp));
        llama_sampler_chain_add(c, llama_sampler_init_dist(r.seed.value_or(d.seed)));
    }
    if (penalties)
        for (int i = std::max(0, n_prompt - last_n); i < n_prompt; ++i)
            if (tokens[(size_t) i] >= 0) llama_sampler_accept(c, tokens[(size_t) i]);
    return true;
}

// Under a sampling chain a draft is checked against a draw, not the argmax: the token the
// unspeculated run would emit at row i, drawn by the same chain in the same order (sample(), which
// also holds it to the grammar). A draw that differs is the next token: it is kept in s.drawn and
// not drawn again from that row, so every emitted token costs exactly one draw and the chain's RNG,
// penalty window and grammar move as they do without speculation. The one exception is a turn that
// ends while it holds draws not yet emitted (a stop inside an accepted group, a cancel): the chain
// is then a few draws ahead. llama.cpp's common_sampler_sample_and_accept_n, on the public
// llama_sampler API.
// LLAMA_TOKEN_NULL: the draw failed the turn (sample_next said why).
llama_token Session::Impl::Turn::draw_draft(Step & s, int i) {
    const llama_token kept = tok; // the token being verified; sample_next writes tok
    if (!sample_next(i)) return LLAMA_TOKEN_NULL;
    const llama_token want = tok;
    tok = kept;
    if (want != im.draft_buf[i]) s.drawn = want;
    return want;
}

bool Session::Impl::Turn::sample_next(int32_t row) {
    try {
        tok = sample(row);
        if (tok == LLAMA_TOKEN_NULL || (constrained() && !grammar.active())) {
            rollback_turn();
            return fail(constrained() ? RunError::InvalidOutput : RunError::Failed,
                        "the response grammar could not select a valid token");
        }
        return true;
    } catch (const std::exception & e) {
        rollback_turn();
        return fail(constrained() ? RunError::InvalidOutput : RunError::Failed,
                    std::string("sampling failed: ") + e.what());
    }
}

// The decode phase's baselines, taken where prefill left off, and the first token.
bool Session::Impl::Turn::begin_decode() {
    // Baseline seeded from prefill's closing sample: the summary reports the generation phase
    // only, from real per-token deltas (prefill routes near the whole bank, so folding it into a
    // per-token average would badly inflate the flash-I/O figure). Nothing runs between the two
    // phases, so end()'s snapshot IS the decode baseline — one reading of the counters at the
    // boundary instead of two that could drift apart. In a warm session these counters carry the
    // prior prompts' totals; the deltas make each prompt self-relative.
    tally.overlap = moe.enabled && im.source.overlap();
    if (moe.enabled) {
        const IExpertSource::Stats & st0 = prefill_tally.post;
        tally.prev_bytes = (long long) st0.read_bytes;
        tally.prev_io_s = st0.read_seconds;
        tally.prev_mgmt_s = st0.mgmt_seconds;
        tally.prev_stall_s = st0.stall_seconds;
        tally.prev_drain_s = st0.drain_wait_seconds;
        tally.prev_adopt_s = st0.adopt_wait_seconds;
    }
    const IExpertSource::Stats st_spec0 = moe.enabled ? im.source.stats() : IExpertSource::Stats{};
    prev_spec_bytes = (long long) st_spec0.spec_read_bytes;
    prev_spec_experts = st_spec0.spec_experts;
    prev_spec_useful = st_spec0.spec_useful;
    prev_cache_lookups = st_spec0.cache_lookups;
    prev_cache_hits = st_spec0.cache_hits;
    // Taken after prefill, so the drop counters describe generation — the phase the policy is
    // armed for and the one the tok/s number is about.
    prev_routed = im.hook->experts_routed();
    prev_dropped = im.hook->experts_dropped();
    prev_reranked = im.hook->experts_reranked();
    prev_substituted = im.hook->experts_substituted();
    // Per-token cursors for the hook's own eval-thread meters (route-ahead issue + watchdog): the
    // hook accumulates for the session, the rows want this token's share.
    prev_ra_issue_ns = im.hook->route_ahead_issue_ns();
    prev_ra_wd_ns = im.hook->route_ahead_wd_ns();

    // The decode bracket below measures llama_decode and nothing else, which is what makes
    // compute_ms a clean residual — but it also means everything BETWEEN two decodes (sampling,
    // detokenization, rendering, the sinks) is charged to nobody and disappears from tok/s. Mark
    // where the last decode ended so each token can report the gap it actually waited through.
    loop_mark = clock_t_::now();

    // Absolute position the next decoded token occupies. Prefill left the context filled up to
    // n_prompt-1; without speculation this simply tracks n_prompt + n_gen, but a verify decode
    // advances it by a whole accepted group, so it is carried explicitly.
    n_past = tk.stream.pos_at((size_t) n_prompt);
    // The token sequence the draft source conditions on: the prompt plus everything confirmed
    // since. Only built when speculating — the plain path has no use for it. The head reads it as
    // the sequence to seed from; the n-gram source searches it, and it IS the whole corpus.
    if (spec_on) mtp_ctx = tokens;
    mtp0_drafted = im.mtp_drafted;
    mtp0_accepted = im.mtp_accepted;
    mtp0_decodes = im.mtp_decodes;
    mtp0_drafted_steps = im.drafted_steps;
    mtp0_draft_s = im.mtp_draft_seconds;
    mtp0_draft_bytes = im.mtp_draft_read_bytes;

    // The token the last decode settled on, not yet in the KV. Greedy stays argmax (byte-identical
    // to the resident reference the gates check); with a sampling chain, draw from the context's
    // last-position logits, which llama_sampler_sample reads at index -1 — the same logits argmax
    // would have read.
    if (!arm_sampler()) return false;
    return sample_next(-1);
}

// The next token from logits row `row`: argmax, or a draw from the sampling chain, and then held
// to the tool-call grammar when the turn has one. The first choice is checked alone and kept when
// the grammar takes it, so free text and well-formed calls cost one check; only a refused token
// pays for masking the whole vocabulary and choosing again. Greedy, that is still argmax over what
// the grammar allows, and with no grammar it is exactly the old path.
llama_token Session::Impl::Turn::sample(int32_t row) {
    llama_token t = LLAMA_TOKEN_NULL;
    const float * lg = nullptr;
    llama_sampler * chain = sampler();
    if (im.backend_sampler.active()) {
        t = im.backend_sampler.read_token(ctx, row);
        if (t != LLAMA_TOKEN_NULL) {
            if (reasoning_budget.active()) {
                const llama_token f = reasoning_budget.forced();
                if (f != LLAMA_TOKEN_NULL) t = f;
            }
            reasoning_budget.accept(t);
            return t;
        }
    }
    lg = llama_get_logits_ith(ctx, row);
    t = chain ? llama_sampler_sample(chain, ctx, row) : argmax(lg, im.n_vocab);
    // A reasoning span past its budget is closed by the template's own close, one token at a time,
    // whatever the model would have chosen (common_sampler's reasoning-budget sampler). The draw
    // above still ran, so a seeded chain advances as it would have.
    // dt:req.reasoning-budget
    if (reasoning_budget.active()) {
        const llama_token f = reasoning_budget.forced();
        if (f != LLAMA_TOKEN_NULL) t = f;
    }
    if (!grammar.active()) {
        reasoning_budget.accept(t);
        if (req.n_probs > 0) tok_probs = position_logprobs(lg, im.n_vocab, im.vocab, t, req.n_probs);
        return t;
    }
    // dt:req.grammar
    if (!grammar.allows(t)) {
        cand.resize((size_t) im.n_vocab);
        for (llama_token v = 0; v < im.n_vocab; ++v)
            cand[v] = {v, lg[v], 0.0f};
        llama_token_data_array cur = {cand.data(), cand.size(), -1, false};
        grammar.constrain(&cur);
        const bool dead_end = std::none_of(cur.data, cur.data + cur.size,
                                           [](const llama_token_data & c) { return std::isfinite(c.logit); });
        if (!dead_end && chain) {
            llama_sampler_apply(chain, &cur);
            if (cur.selected >= 0 && (size_t) cur.selected < cur.size && std::isfinite(cur.data[cur.selected].logit))
                t = cur.data[cur.selected].id;
        } else if (!dead_end) {
            size_t best = 0;
            for (size_t i = 1; i < cur.size; ++i)
                if (cur.data[i].logit > cur.data[best].logit) best = i;
            t = cur.data[best].id;
        }
    }
    // A grammar that takes no token is a broken contract for a response schema: the caller fails
    // the turn. A tool grammar is a guide, not a contract (#334): the unconstrained pick stands,
    // and accept() switches the grammar off with a warning while the parser fallback still holds.
    if (constrained() && !grammar.allows(t)) return LLAMA_TOKEN_NULL;
    grammar.accept(t);
    reasoning_budget.accept(t);
    if (req.n_probs > 0) tok_probs = position_logprobs(lg, im.n_vocab, im.vocab, t, req.n_probs);
    return t;
}

// ── draft ──
// The source proposes a continuation of `tok`, capped at the caller's remaining budget: a
// draft accepted past n_predict would be verified, charged for, and then discarded. The cap
// goes in BEFORE drafting, so no source is ever asked for tokens with nowhere to go.
bool Session::Impl::Turn::draft(Step & s) {
    const int room = n_predict - n_gen - 1; // tokens still wanted after `tok` itself
    // dt:req.draft
    if (!spec_on || room <= 0) return true;
    // A window timing the decode without the draft (stage_draft_off): the step proposes nothing, the plain
    // single-token path below, as when p_min stops the head; accept() still catches the draft context up,
    // so the next drafting step starts from where it would have.
    if (im.draft_paused()) {
        s.undrafted = true;
        return true;
    }
    const auto d0 = clock_t_::now();
    const uint64_t db0 = moe.enabled ? im.source.stats().read_bytes : 0;
    im.draft_buf.clear();
    if (driver_on) {
        common_speculative_draft_params & dp = common_speculative_get_draft_params(im.draft_driver.get(), /*seq*/ 0);
        dp.drafting = true;
        dp.n_max = std::min(im.cfg.spec.draft_max, room);
        dp.pos0 = n_past; // upstream renamed n_past -> pos0 (#28715); text-only, so the same value
        dp.id_last = tok;
        dp.prompt = &mtp_ctx;
        dp.result = &im.draft_buf;
        common_speculative_draft(im.draft_driver.get());
        if ((int) im.draft_buf.size() > room) im.draft_buf.resize((size_t) room);
        s.n_draft = (int) im.draft_buf.size();

        // Drafting WROTE into the draft context's KV at the very positions the catch-up
        // below is about to occupy. Rewind to where the draft started, or the second decode
        // collides with the first (llama.cpp requires a batch to begin strictly after the
        // last stored position). The catch-up is what replaces those rows with ones
        // conditioned on the target's own hidden states instead of the head's guesses.
        if (!llama_memory_seq_rm(llama_get_memory(im.ctx_dft.get()), /*seq*/ 0, n_past, -1))
            return fail(RunError::Failed, "the draft context does not support rewinding its KV cache");
    } else {
        // The n-gram source reads the text and nothing else: no draft context, no decode, no
        // expert read, so the bytes bracketed around this arm are zero by construction. When
        // it finds no confident match it returns 0 and the step below is an ordinary
        // single-token decode — the property the head does not have, and the reason the
        // floor of this source is the baseline rather than a loss.
        s.n_draft = ngram_draft(mtp_ctx, tok, std::min(im.cfg.spec.draft_max, room), im.cfg.spec.ngram_min_match,
                                im.cfg.spec.ngram_max_match, im.draft_buf);
    }
    im.mtp_drafted += s.n_draft;
    if (s.n_draft > 0) ++im.drafted_steps;
    s.draft_s += clock::seconds_since(d0);
    if (moe.enabled) im.mtp_draft_read_bytes += im.source.stats().read_bytes - db0;
    return true;
}

// ── verify batch: the confirmed token, then every draft, all asking for logits ──
//
// With nothing drafted there is nothing to verify, so the step takes the plain path — one
// token, one logits row, no rollback. That is not an optimisation of the speculative loop,
// it IS the loop's floor: a step that drafts nothing must cost exactly what it would have
// cost with speculation off, or a source that abstains would still be paying for the
// scaffolding. It applies to the head too, whenever p_min stops it drafting.
//
// Returns llama_decode's result.
int Session::Impl::Turn::verify_decode(Step & s) {
    // dt:req.verify
    s.wide = spec_on && s.n_draft > 0;
    llama_batch step;
    if (spec_on) {
        verify_toks.clear();
        verify_toks.push_back(tok);
        // n_draft, not draft_buf.size(): on the last token of a run there is no room to draft
        // and the buffer still holds the previous step's proposal.
        verify_toks.insert(verify_toks.end(), im.draft_buf.begin(), im.draft_buf.begin() + s.n_draft);
    }
    if (s.wide) {
        batch_fill(im.mtp_batch, verify_toks.data(), (int) verify_toks.size(), n_past, /*all_logits*/ true);
        step = im.mtp_batch;
    } else {
        step = llama_batch_get_one(&tok, 1);
    }

    // Bracket ONLY the decode: major faults and CPU-time deltas here decompose this token's
    // compute residual into flash-fault stalls vs. genuine (or throttled) computation.
    s.f0 = pio::major_faults();
    s.c0 = pio::process_cpu_seconds();
    s.s0 = clock_t_::now();
    s.overhead = secs(loop_mark, s.s0); // everything since the previous decode returned
    loop_overhead_s += s.overhead;
    trace_begin(n_past, /*n_tokens*/ 1 + s.n_draft, /*phase*/ 1);
    const int dec = llama_decode(ctx, step);
    // On a device backend llama_decode returns once the graph is queued, not computed: the wait
    // would land in the next logits read and be billed to loop overhead, and a two-GPU run read
    // 1777 tok/s for 241. On the CPU the graph is already done and this returns at once.
    llama_synchronize(ctx);
    s.s1 = clock_t_::now();
    loop_mark = s.s1; // the next token's overhead is measured from here
    s.f1 = pio::major_faults();
    s.c1 = pio::process_cpu_seconds();
    return dec;
}

// ── accept ──
// `tok` was settled before the decode, so it is confirmed unconditionally. Each draft is
// confirmed only while it matches what the target itself would have produced at that
// position: its argmax, or under a sampling chain a draw from it (draw_draft). No approximation
// enters here. The batch's arithmetic is still not bit-identical to a single-token pass, so a
// near-tie can land differently, and under a chain so can a draw; see docs/mtp.md.
bool Session::Impl::Turn::accept(Step & s) {
    confirmed.clear();
    confirmed.push_back(tok);
    confirmed_probs.clear();
    if (req.n_probs > 0) confirmed_probs.push_back(tok_probs);
    llama_sampler * const chain = sampler(); // null: greedy, a draft is checked against the argmax
    for (int i = 0; i < s.n_draft; ++i) {
        llama_token want = chain                         ? draw_draft(s, i)
                           : im.backend_sampler.active() ? im.backend_sampler.read_token(ctx, i)
                                                         : argmax(llama_get_logits_ith(ctx, i), im.n_vocab);
        if (want == LLAMA_TOKEN_NULL && !chain && im.backend_sampler.active())
            want = argmax(llama_get_logits_ith(ctx, i), im.n_vocab);
        if (want == LLAMA_TOKEN_NULL) return false; // the draw failed the turn
        // dt:req.accept
        if (want != im.draft_buf[i]) break;
        // Greedy, a draft the budget would not have let through (its close is being forced) ends the
        // group, and the next token is the forced one, sampled from this row as without speculation.
        // A draw already went through the budget, forced close and count included (sample()).
        if (!chain && !reasoning_budget.allows(want)) break;
        // Greedy, a draft the grammar refuses ends the group here, and the next token is sampled
        // from this same row under the grammar, exactly as it would have been without speculation.
        // A draw was held to the grammar when it was drawn (sample()).
        if (!chain && grammar.active()) {
            if (!grammar.allows(want)) break;
            grammar.accept(want);
            if (constrained() && !grammar.active()) {
                rollback_turn();
                return fail(RunError::InvalidOutput, "the response grammar rejected a drafted token");
            }
        }
        if (!chain) reasoning_budget.accept(want);
        ++s.n_acc; // accepted: it is in the KV whether or not the caller gets to see it
        if (llama_vocab_is_eog(im.vocab, want)) {
            s.eog_hit = true; // end-of-generation is never emitted, here as on the plain path
            break;
        }
        confirmed.push_back(want);
        if (req.n_probs > 0)
            confirmed_probs.push_back(
                position_logprobs(llama_get_logits_ith(ctx, i), im.n_vocab, im.vocab, want, req.n_probs));
    }
    if (!spec_on) return true;
    im.mtp_accepted += s.n_acc;

    // Catch the draft context up on the ACCEPTED PREFIX ONLY.
    //
    // The catch-up re-runs the MTP block over the batch so the draft context holds rows
    // conditioned on the target's own hidden states, and accept() below seeds the next draft
    // from the row at index n_acc. Handing it the whole verify batch — the obvious ordering,
    // and the one upstream's own loop uses — computes the rejected tail as well, and that
    // tail is deleted a few statements later: those drafts were wrong and nothing ever reads
    // their rows. Acceptance depends only on the target's logits, which are already in hand
    // by this point, so the tail simply never has to be submitted.
    //
    // Identical state, strictly less work. accept() seeds from row min(n_acc, n_rows-1),
    // which is row n_acc under either batch, and the KV this leaves behind is exactly the
    // range the rollback used to carve out. What it saves is (n_draft - n_acc) positions
    // through the MTP block — and that block routes experts of its own, so on a streamed
    // device the saving is flash reads, not just arithmetic.
    //
    // The n-gram source has no state to catch up: its next draft is read off the token
    // history the emit block appends to, which is already correct by the time it is read.
    if (driver_on) {
        const auto p0 = clock_t_::now();
        const uint64_t pb0 = moe.enabled ? im.source.stats().read_bytes : 0;
        batch_fill(im.mtp_batch, verify_toks.data(), 1 + s.n_acc, n_past, /*all_logits*/ false);
        if (!common_speculative_process(im.draft_driver.get(), to_common_batch(im.mtp_batch)))
            return fail(RunError::Failed, "the draft context failed to process the verify batch");
        s.draft_s += clock::seconds_since(p0);
        if (moe.enabled) im.mtp_draft_read_bytes += im.source.stats().read_bytes - pb0;
    }
    im.mtp_draft_seconds += s.draft_s;

    // Drop the rejected tail from the target; the bounded-rollback snapshots asked for at
    // context creation are what make this a restore rather than a replay. The draft context
    // needs no rollback of its own — it was never given the tail.
    if (s.n_acc < s.n_draft) {
        const llama_pos keep = n_past + 1 + s.n_acc;
        if (!llama_memory_seq_rm(llama_get_memory(ctx), /*seq*/ 0, keep, -1))
            return fail(RunError::Failed, "failed to roll back the rejected draft tokens from the KV cache");
    }
    if (driver_on) common_speculative_accept(im.draft_driver.get(), /*seq*/ 0, (uint16_t) s.n_acc);
    return true;
}

// ── emit ──
// One metrics row per confirmed token, but ONE decode produced them all: its cost goes to
// the first row and the rest carry zeros (see TokenMetrics::mtp_batch). Splitting the wall
// evenly would read as several equally-cheap tokens, which is not what happened.
void Session::Impl::Turn::emit(const Step & s,
                               const std::function<void(const TokenMetrics &)> & on_token,
                               IMetricsSink * sink) {
    const double wall = secs(s.s0, s.s1);
    gen_seconds += wall;
    const IExpertSource::Stats st = moe.enabled ? im.source.stats() : IExpertSource::Stats{};
    // Route-ahead's eval-thread meters accumulate per DECODE, and one decode can confirm a whole
    // group, so they are read once here and charged to the group's first row like every other
    // group cost. Reading them inside the loop would advance the cursors once per token and
    // credit the second and later rows with a delta of zero for the wrong reason.
    double ra_issue_ms = 0.0, ra_wd_ms = 0.0;
    {
        const long long ri = im.hook->route_ahead_issue_ns(), rw = im.hook->route_ahead_wd_ns();
        ra_issue_ms = (ri - prev_ra_issue_ns) / 1e6;
        ra_wd_ms = (rw - prev_ra_wd_ns) / 1e6;
        prev_ra_issue_ns = ri;
        prev_ra_wd_ns = rw;
    }
    for (size_t e = 0; e < confirmed.size() && n_gen < n_predict; ++e) {
        const llama_token out = confirmed[e];
        const std::string delta = common_token_to_piece(im.vocab, out, true);
        const size_t before = gen.size();
        gen += delta;
        if (!delta.empty()) gen_in.append(delta, out);
        // A stop ends the answer where it begins; text that may yet become one is not shown.
        size_t shown = gen.size();
        // dt:req.stop-text
        if (!req.stop_text.empty()) {
            // Only the answer is searched (AnswerStart): the parse that splits the reasoning off says
            // where it begins, and is asked until it has begun.
            if (!answer_start.open) {
                const ShownView sv = shown_view(gen_in, /*partial*/ true);
                answer_start.note(gen, !sv.content.empty() || sv.tool_calls.empty() ? sv.content : gen);
            }
            const size_t floor = answer_start.from;
            const size_t at =
                answer_start.open ? detail::find_stop(gen, req.stop_text, before, floor) : std::string::npos;
            if (at != std::string::npos) {
                for (const std::string & st : req.stop_text)
                    if (!st.empty() && gen.compare(at, st.size(), st) == 0) {
                        res.stop_text = st;
                        break;
                    }
                gen.resize(at);
                gen_in.truncate(at);
                shown = at;
                stop_hit = true;
            } else if (answer_start.open) {
                shown -= detail::stop_prefix_tail(gen, req.stop_text, floor);
            }
        }
        if (keeps_kv) im.kv.push_token(out); // this token is now in the KV
        if (spec_on) mtp_ctx.push_back(out);
        ++n_gen;

        TokenMetrics m;
        m.step = n_gen;
        m.steps = n_predict;
        m.mtp_batch = (int) confirmed.size();
        m.loop_overhead_ms = e == 0 ? s.overhead * 1000.0 : 0.0;
        // Charged to the group's first row like every other group cost. This is a SLICE of
        // loop_overhead_ms, not an addition to it: both measure time outside the decode.
        m.mtp_draft_ms = e == 0 ? s.draft_s * 1000.0 : 0.0;
        m.ra_issue_ms = e == 0 ? ra_issue_ms : 0.0;
        m.ra_wd_ms = e == 0 ? ra_wd_ms : 0.0;
        m.piece = delta;
        // Only when someone will read it: the parser cannot resume, so this re-parses everything
        // generated so far on every token, and off the chat path it is a full copy of the same.
        if (req.render_text) {
            ShownView sv = shown_view(shown == gen.size() ? gen_in : gen_in.substr(0, shown), /*partial*/ true);
            m.text = std::move(sv.content);
            m.reasoning = std::move(sv.reasoning);
            m.tool_calls = std::move(sv.tool_calls);
        }
        if (e == 0) {
            tally.record(m, wall, s.f1 - s.f0, s.c1 - s.c0, im.turn, moe.enabled ? &st : nullptr);
            last_compute_s = m.compute_ms / 1000.0;
            last_io_s = m.io_ms / 1000.0;
            last_read_bytes = m.read_bytes;
            last_majflt = m.majflt;
        } else
            tally.record(m, 0.0, 0, 0.0, im.turn, moe.enabled ? &st : nullptr);
        if (req.n_probs > 0 && e < confirmed_probs.size()) {
            m.has_logprobs = true;
            m.logprob = confirmed_probs[e].chosen;
            m.top_logprobs = confirmed_probs[e].top;
        }
        if (on_token) on_token(m);
        if (sink) sink->on_token(m);
        if (stop_hit) break; // what the decode confirmed past the stop is not the answer
    }
}

// ── the cache brake (cache_brake.h) ──
// Between two decodes, which is the only time the budget may move. A stalled token is asked
// about first, because it is the cheap signal; the residency sample is the expensive one and runs
// only to confirm it, so a run that never stalls never pays for it.
void Session::Impl::Turn::brake_cache() {
    if (!moe.enabled || !moe.cache_brake || im.source.cache_budget() == 0) return;
    // A token decoded under a knob trial's candidate is slow by choice, not by reclaim: eight
    // threads on four fast cores ran one at ten times the reference, the sample found a page
    // out, and the cache was halved for the rest of the session (a phone: 18.8 tok/s to 10.7).
    // Neither the stall test nor the reference reads such a token.
    if (im.trials.stage < im.stage_rate && im.trials.cur && im.trials.cur->arm() != 0) return;
    const double ref = im.brake.reference();
    // dt:req.brake
    if (!im.brake.stalled(last_compute_s)) return;
    const double lost = im.source.cache_lost_frac(k_brake_sample);
    if (lost <= 0.0) return; // slow, but not because memory went: the cores, the clock, a neighbour
    const size_t budget = im.source.cache_budget();
    const size_t next = CacheBrake::braked(budget, im.source.cache_floor());
    if (next >= budget) return;
    im.source.brake_cache_budget(next);
    log_printf(LogLevel::Info,
               "cache brake: a token took %.0f ms of compute against %.0f, and %.0f%% of the cache's sampled "
               "pages were no longer in RAM; cache %zu -> %zu MiB",
               last_compute_s * 1000.0, ref * 1000.0, lost * 100.0, budget >> 20, next >> 20);
}

// ── greedy generation ──
// Returns false only on a failure; a cancel ends the loop with res.cancelled set.
bool Session::Impl::Turn::decode(const std::function<void(const TokenMetrics &)> & on_token, IMetricsSink * sink) {
    res.ok = true;
    if (!begin_decode()) return false;
    // A knob trial in progress takes up where the last turn left it.
    trial_guarded([&] { im.resume_trial(); });
    bool after_prompt = true; // the first graph since the prompt's: where a loss under its last pass shows
    while (n_gen < n_predict) {
        // dt:req.decode.eog
        if (llama_vocab_is_eog(im.vocab, tok)) break;
        Step s;
        if (!draft(s)) return false;
        // dt:req.decode.fail
        const int rc = verify_decode(s);
        if (rc != 0) {
            if (im.cancelled()) {
                res.cancelled = true;
                break;
            }
            if (im.source.fatal()) return fail(RunError::Failed, "expert stream I/O failed during decode");
            if (after_prompt) im.keep_failed_width_if_lost(rc);
            return fail(RunError::Failed, "decode failed during generation");
        }
        after_prompt = false;
        trace_flush(); // outside the s0..s1 bracket: the trace's own writes must not bill wall_ms
        ++im.mtp_decodes;
        if (!accept(s)) return false;
        emit(s, on_token, sink);
        brake_cache();
        // dt:req.trial
        if (im.trials.stage != im.stage_done) {
            // The decode as the knob changes it: the target's and the draft's passes, not the
            // emission around them, which a person's own client paces.
            // A step that skipped the draft is timed as a load without one decodes it: the target's pass
            // alone, not the catch-up that keeps the draft context in step (its draft_s).
            const double step_s = secs(s.s0, s.s1) + (s.undrafted ? 0.0 : s.draft_s);
            if (s.undrafted) {
                im.trials.undrafted_tokens += (double) confirmed.size();
                im.trials.undrafted_seconds += secs(s.s0, s.s1) + s.draft_s;
            }
            trial_guarded([&] { im.trial_step(step_s, (int) confirmed.size()); });
        } else {
            im.cost_step(last_compute_s, (int) confirmed.size(), last_io_s, last_read_bytes, last_majflt);
        }

        if (constrained() && im.cancelled()) {
            res.cancelled = true;
            break;
        }
        // dt:req.end-check
        if (s.eog_hit || stop_hit || (constrained() && n_gen >= n_predict)) break;
        // The accepted group is now KV-resident, and the logits at the first unverified position
        // hold the target's own continuation — the next token, arrived at for free. Off the
        // speculative path the row index stays -1, exactly as before: one token, one row. A draw
        // that rejected a draft already took that row's token, and it is not drawn twice.
        n_past += 1 + s.n_acc;
        const int32_t row = s.wide ? s.n_acc : -1;
        logits = im.backend_sampler.active() ? nullptr : llama_get_logits_ith(ctx, row);
        if (s.drawn != LLAMA_TOKEN_NULL)
            tok = s.drawn;
        else if (!sample_next(row))
            return false;
    }
    return true;
}

// Speculation can leave the KV ahead of what the caller received: an accepted end-of-generation
// token is decoded but never emitted, and a group can be cut short by n_predict. The KV and
// kv_tokens must agree exactly or the next turn's prefix reuse decodes from a state that never
// produced this answer, so trim back to what was actually emitted.
void Session::Impl::Turn::trim_speculative_kv() {
    // dt:req.trim
    if (!spec_on) return;
    const llama_pos emitted_end = (llama_pos) n_prompt + n_gen;
    // A memory that refuses the cut keeps what a checkpoint still describes, at worst nothing,
    // rather than leave kv_tokens asserting a prefix the context no longer holds. The
    // bookkeeping is kept on a chat session only: outside it the cut goes to the memory directly,
    // or the prefix clamp would read an empty record as "keep nothing".
    if (keeps_kv)
        im.keep_kv_prefix((size_t) emitted_end);
    else if (!llama_memory_seq_rm(llama_get_memory(ctx), 0, emitted_end, -1))
        im.clear_memory(ctx);
    // The draft context mirrors the target's positions (process() decodes the same batches into
    // it), so it is trimmed to the same point — not cleared, or a continued chat turn would
    // feed it only the new suffix and draft from a state that never saw the conversation.
    if (driver_on && !llama_memory_seq_rm(llama_get_memory(im.ctx_dft.get()), 0, emitted_end, -1))
        llama_memory_clear(llama_get_memory(im.ctx_dft.get()), true);
}

} // namespace bmoe
