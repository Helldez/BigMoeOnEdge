// Reading the model's distribution instead of sampling from it: perplexity, decide, and a token's
// log-probabilities.
#include "session_impl.h"

namespace bmoe {

PositionLogprobs session_detail::position_logprobs(
    const float * logits, int n_vocab, const llama_vocab * vocab, llama_token chosen, int n) {
    PositionLogprobs out;
    // The normaliser perplexity and decide share, so a token's reported log-probability agrees with
    // theirs to the last bit.
    const detail::LogNorm z = detail::log_norm(logits, n_vocab);
    if (chosen >= 0 && chosen < n_vocab) out.chosen = (float) z.logp(logits[chosen]);
    std::vector<int32_t> ids((size_t) n_vocab);
    for (int v = 0; v < n_vocab; ++v)
        ids[(size_t) v] = v;
    const size_t k = (size_t) std::min(std::max(n, 0), n_vocab);
    std::partial_sort(ids.begin(), ids.begin() + (ptrdiff_t) k, ids.end(),
                      [&](int32_t a, int32_t b) { return logits[a] > logits[b]; });
    for (size_t i = 0; i < k; ++i)
        out.top.push_back({ids[i], common_token_to_piece(vocab, ids[i], true), (float) z.logp(logits[ids[i]])});
    return out;
}

// Teacher-forced perplexity. See PplRequest for why the batch is labelled decode.
PplResult Session::perplexity(const PplRequest & req) {
    auto & im = *impl_;
    PplResult r;
    const auto t0 = clock_t_::now();
    llama_context * ctx = im.ctx.get();

    std::vector<llama_token> tokens =
        common_tokenize(im.vocab, req.text, /*add_special*/ true, /*parse_special*/ false);
    const int n = (int) tokens.size();
    if (n < 2) {
        r.error = "text too short to score";
        return r;
    }
    if (n > im.cfg.n_ctx) {
        r.error =
            "text of " + std::to_string(n) + " tokens exceeds the session n_ctx (" + std::to_string(im.cfg.n_ctx) + ")";
        return r;
    }
    r.n_tokens = n;

    im.backend_sampler.detach();
    im.clear_memory(ctx);
    im.forget_kv_tokens();

    // Warm-up graph, discarded. Both routing policies decide at the terminal node of each layer's
    // weight chain, and which node that is gets LEARNED from the first graph of a run — so on a
    // single-batch pass they would never fire at all, and every cell would score the baseline. One
    // throwaway decode teaches the hook the shape; the scoring pass then runs with the policy live.
    {
        llama_batch warm = llama_batch_init(1, 0, 1);
        batch_fill(warm, tokens.data(), 1, 0, false);
        im.hook->set_batch_phase(req.as_decode ? 1 : 0);
        const int rc = llama_decode(ctx, warm);
        llama_batch_free(warm);
        if (rc != 0) {
            r.error = "warm-up decode failed";
            return r;
        }
        im.clear_memory(ctx);
    }
    const long long routed0 = im.hook->experts_routed();
    const long long dropped0 = im.hook->experts_dropped();
    const long long reranked0 = im.hook->experts_reranked();
    const long long substituted0 = im.hook->experts_substituted();

    // Logits at EVERY position, so one pass scores every token — llama_batch_get_one would ask for
    // the last position only.
    llama_batch b = llama_batch_init(im.cfg.n_batch, /*embd*/ 0, /*n_seq_max*/ 1);
    struct BatchGuard {
        llama_batch & b;
        ~BatchGuard() { llama_batch_free(b); }
    } guard{b};

    double nll = 0.0;
    int scored = 0, top1 = 0;
    int last_row = 0; // logits row of the text's final position, for the choices
    // Score the logits at row `row` of the last decode against the token at `pos + 1`.
    auto score = [&](int row, int pos) -> bool {
        const float * lg = llama_get_logits_ith(ctx, row);
        if (!lg) {
            r.error = "no logits at position " + std::to_string(pos);
            return false;
        }
        // log softmax at the token that actually follows.
        const double logp = detail::log_norm(lg, im.n_vocab).logp(lg[tokens[pos + 1]]);
        nll -= logp;
        ++scored;
        if (argmax(lg, im.n_vocab) == tokens[pos + 1]) ++top1;
        return true;
    };

    // dt:req.ppl
    if (req.step) {
        // The decode regime, token by token (see PplRequest::step). The unscored prefix goes in as
        // one prefill batch — labelled as such, so a decode-only policy stays out of it exactly as
        // it does in generation — and every scored position is its own one-token decode.
        const int prefix = std::max(1, std::min(req.skip, n - 1));
        batch_fill(b, tokens.data(), prefix, /*pos0*/ 0, /*all_logits*/ false);
        im.hook->set_batch_phase(0);
        if (llama_decode(ctx, b) != 0) {
            r.error = "prefill decode failed";
            return r;
        }
        // With choices the last token is fed too, so the final distribution exists.
        const int last = req.choices.empty() ? n - 1 : n;
        for (int pos = prefix; pos < last; ++pos) {
            batch_fill(b, tokens.data() + pos, 1, pos, /*all_logits*/ true);
            im.hook->set_batch_phase(1);
            if (llama_decode(ctx, b) != 0) {
                r.error = "decode failed at position " + std::to_string(pos);
                return r;
            }
            last_row = 0;
            if (pos < req.skip || pos + 1 >= n) continue;
            if (!score(0, pos)) return r;
        }
    } else {
        // Same placement rule as generate()'s prefill, so --ppl scores exactly the numerics a prompt
        // gets: wide pieces on the prefill device, a narrow tail on the CPU.
        // Every row here wants its logits, so a piece is also capped by the output rows the context
        // reserved (PrefillDeviceConfig::max_outputs), with or without a device.
        const int step =
            std::min(im.prefill ? prefill_piece(im.cfg) : im.cfg.n_batch, PrefillDeviceConfig::max_outputs);
        Impl::PlacementGuard placement_guard{im};
        for (int i = 0; i < n; i += step) {
            const int chunk = std::min(step, n - i);
            im.place_prefill(im.prefill && chunk >= im.cfg.prefill.min_tokens);
            batch_fill(b, tokens.data() + i, chunk, /*pos0*/ i, /*all_logits*/ true);
            im.hook->set_batch_phase(req.as_decode ? 1 : 0);
            if (im.decode_placed(ctx, b) != 0) {
                r.error = "decode failed at position " + std::to_string(i);
                return r;
            }
            // Position p predicts token p+1, so the last token of the whole text is never scored
            // and the last row of a chunk predicts the first token of the next one.
            for (int j = 0; j < chunk; ++j) {
                const int pos = i + j;
                if (pos + 1 >= n || pos < req.skip) continue;
                if (!score(j, pos)) return r;
            }
            last_row = chunk - 1;
        }
    }
    if (!req.choices.empty()) {
        const float * lg = llama_get_logits_ith(ctx, last_row);
        if (!lg) {
            r.error = "no logits after the text";
            return r;
        }
        const detail::LogNorm z = detail::log_norm(lg, im.n_vocab);
        for (const std::string & c : req.choices) {
            const std::vector<llama_token> ct = common_tokenize(im.vocab, c, false, false);
            if (ct.empty()) {
                r.error = "choice '" + c + "' does not tokenize";
                return r;
            }
            r.choice_logp.push_back(z.logp(lg[ct[0]]));
        }
    }
    if (scored == 0 && req.choices.empty()) {
        r.error = "nothing scored — text shorter than skip + 1";
        return r;
    }
    r.nll = scored > 0 ? nll / scored : 0.0;
    r.ppl = std::exp(r.nll);
    r.n_scored = scored;
    r.n_top1 = top1;
    r.experts_routed = im.hook->experts_routed() - routed0;
    r.experts_dropped = im.hook->experts_dropped() - dropped0;
    r.experts_reranked = im.hook->experts_reranked() - reranked0;
    r.experts_substituted = im.hook->experts_substituted() - substituted0;
    r.seconds = clock::seconds_since(t0);
    r.ok = true;
    return r;
}

DecideResult Session::decide(const DecideRequest & req) {
    Impl & im = *impl_;
    if (!im.cfg.decide.enabled) {
        DecideResult off;
        off.error = "decide is off for this session (open it with decide enabled)";
        off.error_kind = RunError::InvalidRequest;
        return off;
    }
    im.cancel_requested.store(false, std::memory_order_relaxed);
    struct CancelQuiet {
        Impl & im;
        ~CancelQuiet() { im.end_cancel_quiet(); }
    } cancel_quiet{im}; // as in generate(): the window ends with the call

    // A decision is not a conversation turn: whatever generate() was continuing is gone once the
    // context is overwritten, so forget it rather than let a later turn diff against stale tokens.
    im.backend_sampler.detach();
    im.chat_history.clear();
    im.forget_kv_tokens();

    detail::LlamaDecideDeps deps;
    deps.ctx = im.ctx.get();
    deps.ctx_dft = im.ctx_dft.get();
    deps.vocab = im.vocab;
    deps.n_vocab = im.n_vocab;
    deps.n_ctx = im.cfg.n_ctx;
    // With a prefill device each piece is one graph whose width we choose, as in generate().
    deps.n_batch = im.prefill ? prefill_piece(im.cfg) : im.cfg.n_batch;
    deps.hook = im.hook.get();
    deps.source = &im.source;
    deps.moe_on = im.cfg.moe.enabled;
    deps.tmpls = im.chat_on ? im.chat_tmpls.get() : nullptr;
    deps.think_ctl = im.think_ctl;
    deps.prefill = im.prefill.get();
    deps.prefill_min_tokens = im.cfg.prefill.min_tokens;
    detail::LlamaDecideBackend backend(deps);

    // dt:req.decide.prefix-cache
    if (!im.decide_cache_chosen) {
        // No kept state with a prefill device: llama.cpp would save and restore it through KV views
        // that still point where the state was before PrefillPath moved it (validation refuses `on`).
        im.decide_cache = detail::make_prefix_cache(im.prefill ? PrefixCacheMode::Off : im.cfg.decide.prefix_cache,
                                                    backend.prefill_cost_scales_with_tokens());
        im.decide_cache_chosen = true;
    }
    if (im.decide_probe) {
        std::vector<int32_t> ids;
        for (const std::string & c : req.choices) {
            const std::vector<detail::Token> t = backend.tokenize_plain(c);
            ids.push_back(t.empty() ? -1 : t[0]);
        }
        im.decide_probe->begin(ids);
    }
    DecideResult r = detail::run_decide(backend, im.decide_cache.get(), req);
    if (im.decide_probe) {
        im.decide_probe->end();
        if (r.ok)
            im.decide_probe->write(im.decide_seq, r.n_tokens, r.prefill.seconds, req.choices, r.choice_logp, r.best);
        ++im.decide_seq;
    }
    // The abort callback turns a cancel into a failed decode; that is a request honoured, not a
    // context gone bad, and run_decide has already emptied the sequence.
    if (!r.ok && r.fatal && im.cancelled()) {
        r.fatal = false;
        r.cancelled = true;
        r.error = "cancelled";
        r.error_kind = RunError::None;
    }
    return r;
}

} // namespace bmoe
