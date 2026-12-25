// A turn's end: the run summary, the parsed answer and the conversation committed; and generate(),
// which runs a turn's steps in order.
#include "session_turn.h"

#include "../plan/open_device.h"

namespace bmoe {

// ── summary ──
void Session::Impl::Turn::summarize(IMetricsSink * sink) {
    RunSummary & s = res.summary;
    s.arch = im.arch;
    s.n_expert = im.info.n_expert;
    s.device_cache_mb = im.cfg.moe.device_cache_mb;
    s.n_generated = n_gen;
    s.n_predict = n_predict;
    s.gen_seconds = gen_seconds;
    s.s_per_token = n_gen ? gen_seconds / n_gen : 0.0;
    s.tokens_per_second = gen_seconds > 0 ? n_gen / gen_seconds : 0.0;
    // Close the accounting: the tail after the last decode belongs to no row, so add it here.
    loop_overhead_s += clock::seconds_since(loop_mark);
    s.loop_overhead_s_per_token = n_gen ? loop_overhead_s / n_gen : 0.0;
    s.n_prompt = n_prompt - (int) n_common;                      // tokens actually prefilled this turn (after KV reuse)
    s.n_past = keeps_kv ? (int) im.kv.size() : n_prompt + n_gen; // total context length now
    s.load_seconds = im.load_seconds;
    s.prefill_seconds = prefill_seconds;
    s.prefill_draft_seconds = prefill_draft_seconds;
    s.prefill_device_tokens = prefill_device_tokens;
    s.prefill_device_nodes = prefill_device_nodes;
    if (im.prefill) {
        s.prefill_device_read_mib = units::to_mib((double) (im.prefill->arena_read_bytes() - arena_read0));
        s.prefill_device_stall_seconds = im.prefill->arena_stall_seconds() - arena_stall0;
        s.prefill_device_cache_mib = units::to_mib((double) (im.prefill->arena_cache_bytes() - arena_cache0));
    }
    s.prefill_cpu_seconds = prefill_tally.cpu_seconds;
    s.prefill_read_mib = prefill_tally.read_mib;
    s.prefill_io_seconds = prefill_tally.io_seconds;
    s.prefill_stall_seconds = prefill_tally.stall_seconds;
    s.prefill_mgmt_seconds = prefill_tally.mgmt_seconds;
    s.majflt_per_token = !pio::major_faults_counted() ? -1.0 : n_gen ? (double) tally.majflt / n_gen : 0.0;
    s.cpu_s_per_token = n_gen ? tally.cpu_seconds / n_gen : 0.0;
    if (moe.enabled) {
        IExpertSource::Stats st = im.source.stats();
        s.moe_read_mib = units::to_mib(tally.read_bytes);
        s.moe_io_seconds = tally.io_seconds;
        s.moe_io_s_per_token = n_gen ? tally.io_seconds / n_gen : 0.0;
        s.moe_mgmt_s_per_token = n_gen ? tally.mgmt_seconds / n_gen : 0.0;
        s.moe_stall_s_per_token = n_gen ? tally.stall_seconds / n_gen : 0.0;
        s.moe_flash_wait_s_per_token = tally.overlap ? s.moe_stall_s_per_token : s.moe_io_s_per_token;
        s.cache_hit_pct = st.cache_lookups > 0 ? 100.0 * st.cache_hits / st.cache_lookups : -1.0;
        const long long dec_lookups = st.cache_lookups - prev_cache_lookups;
        s.cache_hit_decode_pct =
            dec_lookups > 0 ? 100.0 * (double) (st.cache_hits - prev_cache_hits) / (double) dec_lookups : -1.0;
        s.cache_resident_mib = units::to_mib(st.cache_resident_bytes);
        s.cache_budget_mib = units::to_mib(st.cache_budget_bytes);
        s.dense_weights = dense_weights_mode_name(im.source.dense_weights_mode());
        s.cache_resizes = st.cache_resizes;
        s.cache_evictions = st.evictions;
        s.cache_rereads = st.rereads;
        s.cache_cold_admits = st.cold_admits;
        s.cache_discarded = st.discarded;
        s.cache_discarded_on_hit = st.discarded_on_hit;
        const RowSourceStats rs = im.source.row_stats();
        s.row_table_mib = units::to_mib(rs.table_bytes);
        s.row_resident_mib = units::to_mib(rs.resident_bytes);
        s.row_read_mib = units::to_mib(rs.bytes_read);
        s.row_rows = (long long) rs.rows;
        s.row_slab_reads = (long long) rs.slab_reads;
        s.row_evictions = (long long) rs.evictions;
        s.row_io_errors = (long long) rs.io_errors;
        s.moe_drain_s_per_token = n_gen ? tally.drain_seconds / n_gen : 0.0;
        s.moe_adopt_s_per_token = n_gen ? tally.adopt_seconds / n_gen : 0.0;
        s.token_demand_mib = units::to_mib(st.token_demand_bytes);
        s.layer_demand_mib = units::to_mib(st.layer_demand_bytes);
        s.moe_spec_read_mib = units::to_mib((long long) st.spec_read_bytes - prev_spec_bytes);
        s.moe_spec_experts = st.spec_experts - prev_spec_experts;
        s.moe_spec_useful = st.spec_useful - prev_spec_useful;
    }
    // Outside the streaming block: a resident model's token is all compute by the same residual
    // (its flash and cache terms are zero), as each token event already says.
    s.moe_compute_s_per_token = std::max(0.0, s.s_per_token - s.moe_flash_wait_s_per_token - s.moe_mgmt_s_per_token);
    s.experts_routed = im.hook->experts_routed() - prev_routed;
    s.experts_dropped = im.hook->experts_dropped() - prev_dropped;
    s.experts_reranked = im.hook->experts_reranked() - prev_reranked;
    s.experts_substituted = im.hook->experts_substituted() - prev_substituted;
    // Per-turn deltas, like every other generation figure here: a warm session's counters are
    // cumulative, and an acceptance rate averaged over earlier prompts would describe none of them.
    s.mtp_drafted = im.mtp_drafted - mtp0_drafted;
    s.mtp_accepted = im.mtp_accepted - mtp0_accepted;
    s.mtp_decodes = im.mtp_decodes - mtp0_decodes;
    s.drafted_steps = im.drafted_steps - mtp0_drafted_steps;
    s.mtp_draft_s_per_token = n_gen > 0 ? (im.mtp_draft_seconds - mtp0_draft_s) / n_gen : 0.0;
    s.mtp_draft_read_mib = units::to_mib((double) (im.mtp_draft_read_bytes - mtp0_draft_bytes));
    if (moe.predict_log) {
        // Session totals, not a per-generation delta: these are an accuracy estimate, and every
        // turn's routings are equally valid samples of it. See RunSummary.
        s.predict_stale = im.hook->predict_stale();
        s.predict_stale2 = im.hook->predict_stale2();
        s.predict_prev = im.hook->predict_prev();
        s.predict_self = im.hook->predict_self();
        s.predict_stale_by_layer = im.hook->predict_stale_by_layer();
        s.predict_prev_by_layer = im.hook->predict_prev_by_layer();
        s.predict_self_by_layer = im.hook->predict_self_by_layer();
        s.predict_unscored = im.hook->predict_unscored();
    }
    if (moe.route_ahead > 0) {
        // Session totals, like the probe's: every overridden routing is an equally valid sample of
        // the perturbation the flag buys, whichever turn produced it.
        s.route_ahead_overridden = im.hook->route_ahead_overridden();
        s.route_ahead_passthrough = im.hook->route_ahead_passthrough();
        s.route_ahead_slots = im.hook->route_ahead_slots();
        s.route_ahead_hits = im.hook->route_ahead_hits();
        s.route_ahead_gemv_ns = im.hook->route_ahead_gemv_ns();
        s.route_ahead_gemv_jobs = im.hook->route_ahead_gemv_jobs();
        s.route_ahead_issue_ns = im.hook->route_ahead_issue_ns();
        s.route_ahead_wd_ns = im.hook->route_ahead_wd_ns();
    }
    if (sink) sink->on_summary(s);
}

// Parse before committing history or publishing a successful summary. A length/cancel stop
// keeps the parser's partial content; only a completed answer promises valid JSON.
bool Session::Impl::Turn::parse_result() {
    const bool complete = !res.cancelled && n_gen < n_predict;
    if (chat_on) {
        try {
            final_msg = common_chat_parse(gen_in, structured() && !complete, parse_params);
            forget_prefilled_reasoning(final_msg);
            final_parsed = true;
        } catch (const std::exception & e) {
            if (structured() && complete) {
                rollback_turn();
                return fail(RunError::InvalidOutput,
                            std::string("the completed response could not be parsed: ") + e.what());
            }
            if (!structured()) detail::warn_parse_failed_once(e.what());
        }
    }
    // dt:req.parse
    if (structured() && complete) {
        std::string error;
        if (!final_parsed || !detail::validate_json_response(final_msg, error)) {
            rollback_turn();
            return fail(RunError::InvalidOutput, error.empty() ? "the completed response could not be parsed" : error);
        }
    }
    // Preserve the ordinary chat fallback (#334). An explicit response format must never
    // silently replace a failed parse with raw text.
    if (!structured() && final_parsed && !gen.empty() && detail::parsed_nothing(final_msg)) {
        log_printf(LogLevel::Warn,
                   "the chat parser found no answer, reasoning or call in %d generated tokens; "
                   "returning the raw output",
                   n_gen);
        final_parsed = false;
    }
    if (final_parsed) {
        res.generated_text = final_msg.content;
        res.reasoning_text = final_msg.reasoning_content;
        res.tool_calls = detail::from_common_tool_calls(final_msg.tool_calls);
    } else if (!structured()) {
        res.generated_text = gen;
    }
    return true;
}

// The conversation is committed after its output has passed the requested contract.
void Session::Impl::Turn::finish() {
    // dt:req.finish
    if (res.cancelled) {
        // Undo the whole turn (KV, fed tokens, and the pushed user message) so the conversation
        // is left exactly as it was before this prompt and stays continuable.
        rollback_turn();
    } else if (chat_on) {
        // Commit the assistant turn to the running conversation. Parsing separates a thinking
        // model's reasoning from the answer; the next turn re-renders history from these
        // messages. Reuses the parse above. A prefilled turn has no turn header in the stream to
        // parse — the generation is the answer verbatim — and is committed without the prefill,
        // so history holds a normal assistant message and the next turn re-renders cleanly
        // whatever this turn's think setting was. A parse that threw or found nothing falls back the same way.
        common_chat_msg assistant;
        if (final_parsed)
            assistant = std::move(final_msg);
        else
            assistant.content = gen;
        assistant.role = "assistant";
        im.chat_history.push_back(assistant);
    }
}

// Before a turn touches the context: say what the run is, reset the cancel latch, drop a kept
// decide() prefix, and — on a new chat — the conversation.
void Session::Impl::begin_generate(const GenerateRequest & req, IMetricsSink * sink) {
    // Before anything is written about what this run did, say what it was.
    if (sink && !info_sent) {
        sink->on_run_info(info);
        info_sent = true;
    }

    // Fresh cancel latch for this generation; a stale request from a prior aborted call must
    // not carry over. (cancel() sets it; the abort callback reads it.)
    cancel_requested.store(false, std::memory_order_relaxed);

    // A kept decide() prefix is worth its RAM only while decisions follow one another. Back in a
    // conversation it would sit, until close, in the memory the expert cache lives in, so it goes
    // now; the next decide() builds a fresh one.
    decide_cache.reset();
    decide_cache_chosen = false;

    // clear_kv = "new chat": drop the KV and the engine-held conversation. Otherwise this turn
    // continues the conversation, reusing the KV prefix already decoded from earlier turns.
    // dt:req.new-chat
    if (req.clear_kv) {
        clear_memory(ctx.get());
        // The draft context tracks the target's positions and must be dropped with it, or the first
        // draft of the new conversation is conditioned on the previous one.
        if (ctx_dft) llama_memory_clear(llama_get_memory(ctx_dft.get()), true);
        chat_history.clear();
        forget_kv_tokens();
        // A new chat resets the sampler RNG, so a fixed seed reproduces the same transcript from a
        // fresh conversation. A continued turn (clear_kv=false) keeps the stream going, matching the
        // KV it decodes against.
        if (smpl) llama_sampler_reset(smpl);
    }
}

// Whether a device this run computes on has stopped computing: the layers' devices, or the prompt's.
bool Session::Impl::device_lost() const {
    std::vector<ggml_backend_dev_t> devs = layer_devices;
    if (prefill) devs.push_back(ggml_backend_dev_by_name(cfg.prefill.device.c_str()));
    return std::any_of(devs.begin(), devs.end(), [](ggml_backend_dev_t d) { return d && !detail::device_computes(d); });
}

void Session::Impl::keep_failed_width() {
    if (cfg.n_gpu_layers == 0 && !prefill && !device_cache_armed) return;
    // dt:req.backend-failed.width
    if (!trials.result.keep_failed_width(prompt_widest_pass, (int) llama_n_ubatch(ctx.get()))) return;
    log_printf(LogLevel::Warn,
               "a device failed under a %d-token graph: the next plan of this model on this machine "
               "computes a prompt in narrower graphs",
               prompt_widest_pass);
}

void Session::Impl::keep_failed_width_if_lost(int rc) {
    // dt:req.backend-failed.lost
    if (rc == decode_backend_failed && device_lost()) keep_failed_width();
}

RunResult Session::generate(const GenerateRequest & req,
                            const std::function<void(const TokenMetrics &)> & on_token,
                            IMetricsSink * sink) {
    Impl & im = *impl_;
    RunResult res;
    Impl::Turn turn(im, req, res);
    if (!req.json_schema.empty() && !im.chat_on) {
        res.error_kind = RunError::NeedsChatMode;
        res.error = "a response schema needs a session opened with the chat template on";
        return res;
    }
    // The pinned specialized and differential parsers give a response schema precedence
    // over required tool calls. Refuse this specific conflict rather than silently dropping it.
    if (!req.json_schema.empty() && req.tool_choice == ToolChoice::Required) {
        res.error_kind = RunError::InvalidRequest;
        res.error = "response schemas cannot be combined with tool_choice required in the current template parser";
        return res;
    }
    // Callbacks can run on backend workers, but all finish before this serialized call returns.
    // Clear both borrowed pointers on every exit, before the caller may destroy its flag.
    struct CallerStop {
        Impl & im;
        CallerStop(Impl & owner, const std::atomic<bool> * stop) : im(owner) {
            im.caller_stop = stop;
            if (im.media) im.media->set_stop(stop);
        }
        ~CallerStop() {
            im.caller_stop = nullptr;
            if (im.media) im.media->set_stop(nullptr);
        }
    } caller_stop{im, req.stop};
    im.begin_generate(req, sink);
    // Whichever way this call returns, a cancel's quiet window ends with it.
    struct CancelQuiet {
        Impl & im;
        ~CancelQuiet() { im.end_cancel_quiet(); }
    } cancel_quiet{im};

    if (!turn.render_prompt()) return res;
    if (!turn.tokenize_prompt()) return res;
    turn.reuse_kv_prefix();
    // Every exit from here on leaves the weights on the host (see PlacementGuard), and a knob trial
    // in progress on its incumbent: the next prefill is not part of the trial.
    Impl::PlacementGuard placement_guard{im};
    struct TrialPause {
        Impl & im;
        ~TrialPause() { im.pause_trial(); }
    } trial_pause{im};
    // A compute backend reports a device it lost in one of two ways: the graph fails and llama_decode
    // returns an error (ggml's Vulkan backend), or it throws from inside llama_decode, and nothing between
    // there and here catches. Left to climb, a throw ended the request without a result while its caller
    // still counted the turn as running, and the next request computed on the same lost device (#775).
    // Caught here it is what the returned error is, a failed decode: the context is in an unknown state, so
    // the turn fails (RunError::Failed, not recoverable) and the caller closes the session.
    // dt:req.backend-failed
    im.prompt_pass_width = 0;
    im.prompt_widest_pass = 0;
    try {
        if (!turn.prefill()) return res; // a failure, or a cancel already rolled back
        if (!turn.decode(on_token, sink)) return res;
    } catch (const std::exception & e) {
        res.ok = false;
        res.error_kind = RunError::Failed;
        res.error = std::string("the compute backend failed while computing this turn: ") + e.what();
        log_printf(LogLevel::Error, "%s", res.error.c_str());
        // Thrown from inside a prompt pass. A decode step, a host allocation or an encoder that threw leaves the
        // record alone: the width the plan narrows is the prompt's.
        if (im.prompt_pass_width > 0) im.keep_failed_width();
        return res;
    }
    if (!turn.parse_result()) return res;
    turn.trim_speculative_kv();
    ++im.turn; // this turn is written; label the next one apart
    turn.summarize(sink);
    im.note_width_turn(res.summary.n_prompt, res.summary.prefill_seconds, res.summary.n_generated);
    im.note_request_mix(res.summary);
    turn.finish();
    return res;
}

} // namespace bmoe
