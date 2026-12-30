#pragma once

// One generate() call as its own object (Session::Impl::Turn): its state is declared here, its steps
// are implemented in turn_prompt.cpp (render, tokenize, prefill), turn_decode.cpp (sample, draft,
// verify, emit) and session_turn.cpp (summary, parse, commit).

#include "session_impl.h"

namespace bmoe {

namespace session_detail {

// Tokens kept free in n_ctx past the answer's budget: the end-of-turn tokens a chat template
// appends after the answer must still fit, or the next turn's prompt would not.
constexpr int k_turn_end_reserve = 8;

// The generation phase's running measurement state, and the one place a generated token's cost is
// written down. The cursors hold the source's absolute totals as of the previous token — its stats
// are cumulative across a warm session, so every per-token flash figure is a delta against these —
// and the totals are what the summary averages over n_gen. Grouped into one object so the per-token
// metrics block can be a method instead of ten more locals threaded through generate().
struct GenTally {
    // Fixed for the run; kept here so record() needs only the token's own measurements.
    bool overlap = false;

    long long prev_bytes = 0;
    double prev_io_s = 0.0;
    double prev_mgmt_s = 0.0;
    double prev_stall_s = 0.0;

    uint64_t read_bytes = 0;
    double io_seconds = 0.0;
    double mgmt_seconds = 0.0;
    double stall_seconds = 0.0;
    double drain_seconds = 0.0;
    double adopt_seconds = 0.0;
    double prev_drain_s = 0.0;
    double prev_adopt_s = 0.0;
    uint64_t majflt = 0;
    double cpu_seconds = 0.0;

    // Fill in everything a generated token is measured by — its wall/fault/CPU decomposition, the
    // memory picture, and (when streaming) the flash figures taken as deltas against the cursors
    // above — then advance those cursors and the run totals. The token's TEXT stays with the
    // caller: what a token says depends on chat state, what it cost does not.
    //
    // `wall` is the decode's wall time in seconds and `faults`/`cpu_s` the deltas measured around
    // that same decode; `st` is the expert source's stats, or null when streaming is off.
    void
    record(TokenMetrics & m, double wall, uint64_t faults, double cpu_s, int turn, const IExpertSource::Stats * st) {
        m.wall_ms = wall * 1000.0;
        // Fault/CPU decomposition is independent of streaming — dense-weight faults show up in the
        // mmap baseline too — so record it for every token before the moe/no-moe split below.
        m.majflt = faults;
        m.cpu_ms = cpu_s * 1000.0;
        m.majflt_mib = units::to_mib((double) m.majflt * (double) pio::fault_bytes());
        m.turn = turn;
        majflt += m.majflt;
        cpu_seconds += cpu_s;

        // Read the memory picture AFTER the decode, outside the caller's timing bracket: two /proc
        // reads are cheap but they are not this token's work, and billing them to wall_ms would
        // corrupt the very number the reader is here to trust.
        pio::ProcessMemory pm;
        if (pio::process_memory(&pm)) detail::record_process_memory(m, pm);
        pio::DeviceMemory dm;
        if (pio::device_memory(&dm)) {
            m.mem_available_mib = units::to_mib(dm.available_bytes);
            m.mem_free_mib = units::to_mib(dm.free_bytes);
            m.swap_free_mib = units::to_mib(dm.swap_free_bytes);
        }
        if (!st) {
            m.compute_ms = m.wall_ms;
            m.cache_hit_pct = -1.0;
            return;
        }

        m.dense_resident_frac = st->dense_resident_frac;
        m.cache_budget_mib = units::to_mib(st->cache_budget_bytes);
        m.read_bytes = (uint64_t) ((long long) st->read_bytes - prev_bytes);
        m.io_ms = (st->read_seconds - prev_io_s) * 1000.0;
        m.mgmt_ms = (st->mgmt_seconds - prev_mgmt_s) * 1000.0;
        if (overlap) {
            // stall is already wall-additive (the union of stalled intervals), so no thread-count
            // normalization: dividing summed thread time by n_threads was a mean that understated
            // the stall whenever a minority of threads did the waiting, and the difference quietly
            // became "compute".
            m.stall_ms = (st->stall_seconds - prev_stall_s) * 1000.0;
            m.flash_wait_ms = m.stall_ms;
        } else {
            m.flash_wait_ms = m.io_ms;
        }
        m.compute_ms = m.wall_ms - m.flash_wait_ms - m.mgmt_ms;
        if (m.compute_ms < 0) m.compute_ms = 0;
        m.cache_hit_pct = st->cache_lookups > 0 ? 100.0 * st->cache_hits / st->cache_lookups : -1.0;
        m.drain_ms = (st->drain_wait_seconds - prev_drain_s) * 1000.0;
        m.adopt_ms = (st->adopt_wait_seconds - prev_adopt_s) * 1000.0;

        prev_bytes = (long long) st->read_bytes;
        prev_io_s = st->read_seconds;
        prev_mgmt_s = st->mgmt_seconds;
        prev_stall_s = st->stall_seconds;
        prev_drain_s = st->drain_wait_seconds;
        prev_adopt_s = st->adopt_wait_seconds;
        read_bytes += m.read_bytes;
        io_seconds += m.io_ms / 1000.0;
        mgmt_seconds += m.mgmt_ms / 1000.0;
        stall_seconds += m.stall_ms / 1000.0;
        drain_seconds += m.drain_ms / 1000.0;
        adopt_seconds += m.adopt_ms / 1000.0;
    }
};

} // namespace session_detail

// One generate() call: everything the turn decides, measures and may have to undo, and the steps
// that run it in order — render the prompt, tokenize it, reuse the KV prefix, prefill, decode,
// account, and commit (or roll back) the conversation. A step that ends the turn early returns
// false with `res` already holding the answer: an error kind, or a cancellation.
struct Session::Impl::Turn {
    Impl & im;
    const GenerateRequest & req;
    RunResult & res;
    const MoeStreamConfig & moe;
    llama_context * ctx;

    // ── the prompt ──
    std::string prompt;
    // The turn speaks through the chat template (parsing, the conversation, delimiters).
    bool chat_on;
    // The session keeps its record of the tokens the context holds (Impl::kv): what a turn reuses,
    // cuts back to and checkpoints. A raw prompt on a chat session keeps it too, though it uses no
    // template, so a text completion that repeats a prompt prefills only what changed.
    const bool keeps_kv;
    bool history_pushed = false;                 // did we append this turn's user message to chat_history?
    bool history_replaced = false;               // did we swap chat_history for the request's messages?
    std::vector<common_chat_msg> history_before; // what a replaced conversation goes back to
    bool prefilled_answer = false;               // closed the reasoning span in the prompt (parsed all the same)
    common_chat_parser_params parse_params;
    detail::ToolGrammar grammar;        // the template's grammar, off when it has none
    std::vector<llama_token_data> cand; // the full candidate list, built only when the grammar refuses
    // GenerateRequest::reasoning_budget over the template's reasoning span; off when unlimited.
    detail::ReasoningBudget reasoning_budget;
    // The prompt as tokens, images included as spans of placeholders (prompt_stream.h); `tokens`
    // is the flat list the text paths read, the same storage.
    detail::MediaInput::Tokenized tk;
    std::vector<llama_token> & tokens = tk.stream.tokens;
    std::vector<ChatImage> images; // the turn's, in marker order
    int n_prompt = 0;
    int n_predict = 0;
    size_t n_common = 0; // leading prompt tokens the KV already held
    // Where each user message starts in `tokens`, from the template's own message delimiters, which
    // llama.cpp reads off the template by rendering variants of it: the prefill stops there for a
    // checkpoint (ContextCheckpoints::Stops). Empty when the template gave no delimiters.
    common_chat_msg_delimiters message_delimiters;
    std::vector<size_t> user_starts;

    // The frame the I/O rows are stamped with at flush; the other traces carry their own.
    int trace_phase = 0, trace_step = 0;

    // ── prefill ──
    PrefillTally prefill_tally;
    // Two predicates, deliberately distinct. spec_on is "the verify loop runs" — a wide batch, an
    // accept pass, a rollback — and every source needs all of it. driver_on is "the draft comes
    // from weights" (the head or a draft model), which is the only thing that needs the second
    // context and llama.cpp's `common` speculative driver. Conflating them is what would make the
    // n-gram source pay for a draft context it never uses.
    bool spec_on = false;
    bool driver_on = false;
    int prefill_device_tokens = 0;
    uint64_t arena_read0 = 0;
    uint64_t arena_cache0 = 0;
    double arena_stall0 = 0.0;
    long long prefill_device_nodes = 0;
    double prefill_seconds = 0.0;
    double prefill_draft_seconds = 0.0; // of it, the draft context's walk (RunSummary::prefill_draft_seconds)
    const float * logits = nullptr;

    // ── decode ──
    std::string gen;
    // `gen` with the id of each token it came from, the input the template's parser reads: its
    // special markers are matched by id (chat_parse.h). Kept in step with `gen`.
    common_chat_input gen_in;
    int n_gen = 0;
    double gen_seconds = 0.0;
    double last_compute_s = 0.0; // the last decode's compute, what the cache brake reads
    double last_io_s = 0.0;      // and its flash: the seconds the lanes read, the bytes, the major faults
    uint64_t last_read_bytes = 0;
    uint64_t last_majflt = 0;
    GenTally tally;
    long long prev_spec_bytes = 0, prev_spec_experts = 0, prev_spec_useful = 0;
    long long prev_cache_lookups = 0, prev_cache_hits = 0; // at the start of the decode
    long long prev_routed = 0, prev_dropped = 0, prev_reranked = 0, prev_substituted = 0;
    long long prev_ra_issue_ns = 0, prev_ra_wd_ns = 0;
    clock_t_::time_point loop_mark;
    double loop_overhead_s = 0.0;
    llama_pos n_past = 0;
    std::vector<llama_token> mtp_ctx;
    std::vector<llama_token> verify_toks; // [confirmed token, drafts...] for the verify batch
    std::vector<llama_token> confirmed;   // what one decode confirmed, in order
    double mtp0_graph_ms = 0.0;           // the draft context's graph time before this turn's decode
    long long mtp0_drafted = 0, mtp0_accepted = 0, mtp0_decodes = 0, mtp0_drafted_steps = 0;
    double mtp0_draft_s = 0.0;
    uint64_t mtp0_draft_bytes = 0;
    llama_token tok = 0;
    common_chat_msg final_msg;
    bool final_parsed = false;

    // One decode of the loop: the confirmed token and whatever was drafted after it, verified in
    // one batch, and what that decode cost.
    struct Step {
        int n_draft = 0;
        double draft_s = 0.0;   // this group's drafting + catch-up
        bool undrafted = false; // a draft-off window's step: nothing drafted, by choice (Impl::draft_paused)
        bool wide = false;
        double overhead = 0.0; // everything since the previous decode returned
        clock_t_::time_point s0, s1;
        uint64_t f0 = 0, f1 = 0;
        double c0 = 0.0, c1 = 0.0;
        int n_acc = 0;
        bool eog_hit = false;
        // Under a sampling chain, the draw that rejected a draft: the next token, already drawn from
        // row n_acc (draw_draft). LLAMA_TOKEN_NULL while the next token is still to be drawn.
        llama_token drawn = LLAMA_TOKEN_NULL;
    };

    Turn(Impl & im_, const GenerateRequest & req_, RunResult & res_)
        : im(im_), req(req_), res(res_), moe(im_.cfg.moe), ctx(im_.ctx.get()), prompt(req_.prompt),
          chat_on(im_.chat_on && !req_.raw), keeps_kv(im_.chat_on) {}

    bool fail(RunError kind, std::string msg) {
        res.ok = false;
        res.error = std::move(msg);
        res.error_kind = kind;
        return false;
    }

    bool structured() const { return !req.json_schema.empty(); }
    // Held to a grammar that is a contract, not a guide: a response schema or the request's own GBNF.
    bool constrained() const { return structured() || !req.grammar.empty(); }

    // ── this request's sampling (GenerateRequest::sampling) ──
    struct SamplerFree {
        void operator()(llama_sampler * p) const {
            if (p) llama_sampler_free(p);
        }
    };
    std::unique_ptr<llama_sampler, SamplerFree> turn_chain;
    bool own_sampling = false; // the request's sampling stands for the session's this turn
    // The chain this turn samples with; null is argmax.
    llama_sampler * sampler() const { return own_sampling ? turn_chain.get() : im.smpl; }

    bool arm_sampler();

    // ── logprobs (GenerateRequest::n_probs) ──
    PositionLogprobs tok_probs;                    // for `tok`, taken when it was sampled
    std::vector<PositionLogprobs> confirmed_probs; // parallel to `confirmed`

    // ── stop text (GenerateRequest::stop) ──
    bool stop_hit = false;
    detail::AnswerStart answer_start; // a stop is matched in the answer, never in the reasoning before it

    llama_token draw_draft(Step & s, int i);
    bool sample_next(int32_t row);

    // Put the conversation back as it was before this turn touched it. Every way out that is not a
    // finished turn goes through here, or the next turn renders a history this one never answered.
    void undo_history() {
        if (history_replaced) im.chat_history = std::move(history_before);
        if (history_pushed) im.chat_history.pop_back();
        history_replaced = history_pushed = false;
    }

    static bool prepare(std::optional<Turn> & out, Impl & im, const GenerateRequest & req, RunResult & result);
    bool render_prompt(size_t first_kept);
    bool tokenize_prompt();

    // The text to surface: with chat on, parse the raw output so a reasoning model's internal
    // thinking is separated from the answer. The answer is shown inline; the reasoning is handed to
    // the UI as a distinct thinking block rather than dropped, so a Thinking-on run does not sit on a
    // blank screen while the model reasons. Generation always uses the raw tokens.
    struct ShownView {
        std::string content;   // the answer, reasoning stripped
        std::string reasoning; // the thinking span, empty unless the parser split one out
        // The calls written so far, read by the same parse: whichever tool and whatever format the
        // template uses, a call that is still being written is visible (TokenMetrics::tool_calls).
        std::vector<ChatToolCall> tool_calls{};
    };
    // The empty reasoning span a prefill closed is the prompt's, not the model's: a parse that reads
    // the prefill back finds it, and it is no reasoning to show.
    void forget_prefilled_reasoning(common_chat_msg & msg) const {
        if (prefilled_answer && msg.reasoning_content.find_first_not_of(" \t\r\n") == std::string::npos)
            msg.reasoning_content.clear();
    }
    ShownView shown_view(const common_chat_input & in, bool partial) const;
    void reuse_kv_prefix();
    void rollback_turn();
    void trace_begin(int base_pos, int n_tokens, int phase);
    void trace_flush();
    bool prefill();
    bool begin_decode();
    llama_token sample(int32_t row);
    bool draft(Step & s);
    int verify_decode(Step & s);
    bool accept(Step & s);
    void emit(const Step & s, const std::function<void(const TokenMetrics &)> & on_token, IMetricsSink * sink);
    void brake_cache();
    // Entries sampled per stall: enough that a system holding back a tenth of the cache is seen,
    // few enough to be a few dozen syscalls on a token that already took seconds.
    static constexpr int k_brake_sample = 64;

    // A trial's switch of overlap changes what the streamer's read counter measures (time the eval
    // thread was blocked serially, lane time under overlap), so the cursor the next token's delta is
    // taken against moves to the new counter at the switch: no token is charged the difference
    // between two different clocks.
    template <typename F> void trial_guarded(F && f) {
        const bool before = moe.enabled && im.source.overlap();
        f();
        const bool after = moe.enabled && im.source.overlap();
        if (after == before) return;
        tally.overlap = after;
        tally.prev_io_s = im.source.stats().read_seconds;
    }

    bool decode(const std::function<void(const TokenMetrics &)> & on_token, IMetricsSink * sink);
    void trim_speculative_kv();
    void summarize(IMetricsSink * sink);
    bool parse_result();
    void finish();
};

} // namespace bmoe
