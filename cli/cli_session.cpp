// The BMOE_* line protocol (docs/telemetry.md) and the resident session it drives: one JSON
// request per stdin line, one BMOE_* line per event on stdout.
#include "cli.h"

#include "bmoe/params.h"
#include "bmoe/session.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace bmoe::cli {

// An engine message as this front-end's user reads it: the settings it names, as the flags they type.
std::string flags_named(const std::string & engine_message) {
    return name_params(engine_message, ParamNames::Flags);
}

std::string json_escape(const std::string & s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '"':
            o += "\\\"";
            break;
        case '\\':
            o += "\\\\";
            break;
        case '\n':
            o += "\\n";
            break;
        case '\r':
            o += "\\r";
            break;
        case '\t':
            o += "\\t";
            break;
        default:
            if ((unsigned char) c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof(b), "\\u%04x", c);
                o += b;
            } else
                o += c;
        }
    }
    return o;
}

namespace {

bool is_extension(const std::string & full, const std::string & prev) {
    return full.size() >= prev.size() && full.compare(0, prev.size(), prev) == 0;
}

} // namespace

// One token's line-protocol output: the optional BMOE_LOAD, then BMOE_PROGRESS (docs/telemetry.md).
// Both emitters — the one-shot --progress run and the interactive session, which is a superset of it
// — must produce a byte-identical line, since the Android app parses one parser's worth of protocol.
// Keeping the format string in one place is what makes that true rather than merely intended.
//
// The answer travels as a DELTA: sending the cumulative text every token made a generation of n
// tokens write, escape and parse O(n^2) bytes (#119). The common case appends the suffix since the
// last line; when a closing tag makes common_chat_parse retroactively reclassify answer text as
// reasoning, an append cannot express it, so the line carries the full snapshot with "reset":1 and
// the reader replaces instead of appending. The first line of a generation is a plain extension of
// the empty state. The full final text still travels in BMOE_DONE.
void emit_progress_line(const TokenMetrics & m, ProgressDelta & st) {
    if (m.read_bytes || m.io_ms > 0.0)
        std::printf("BMOE_LOAD {\"mb\":%.2f,\"ms\":%.1f}\n", m.read_bytes / (1024.0 * 1024.0), m.io_ms);
    const bool ext = is_extension(m.reasoning, st.reasoning) && is_extension(m.text, st.text);
    const std::string d_reason = ext ? m.reasoning.substr(st.reasoning.size()) : m.reasoning;
    const std::string d_text = ext ? m.text.substr(st.text.size()) : m.text;
    std::printf("BMOE_PROGRESS {\"step\":%d,\"steps\":%d,\"wall_ms\":%.1f,\"io_ms\":%.1f,"
                "\"compute_ms\":%.1f,\"mgmt_ms\":%.1f,\"stall_ms\":%.1f,\"read_mb\":%.2f,"
                "\"cache_hit_pct\":%.1f,\"majflt\":%llu,\"cpu_ms\":%.1f,\"dense_resident_frac\":%.3f,"
                "%s\"delta_reasoning\":\"%s\",\"delta_text\":\"%s\"}\n",
                m.step, m.steps, m.wall_ms, m.io_ms, m.compute_ms, m.mgmt_ms, m.stall_ms,
                m.read_bytes / (1024.0 * 1024.0), m.cache_hit_pct, (unsigned long long) m.majflt, m.cpu_ms,
                m.dense_resident_frac, ext ? "" : "\"reset\":1,", json_escape(d_reason).c_str(),
                json_escape(d_text).c_str());
    st.reasoning = m.reasoning;
    st.text = m.text;
    std::fflush(stdout);
}

// The session's request lines are JSON objects of string, integer and boolean fields (and decide's
// one array of strings), read as JSON: an escape is decoded as JSON decodes it, a character outside
// ASCII included. A field of another type reads as its default, as a key the line leaves out does,
// except a boolean, which only `true` turns on.
std::string parse_session_line(const std::string & line, const RunConfig & cfg, SessionCmd & c) {
    const nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
    if (!j.is_object()) return "";
    const auto str = [&j](const char * key, std::string & out) {
        auto it = j.find(key);
        if (it != j.end() && it->is_string()) out = it->get<std::string>();
    };
    const auto num = [&j](const char * key, int dflt) {
        auto it = j.find(key);
        if (it == j.end()) return dflt;
        return it->is_number() ? (int) it->get<double>() : 0;
    };
    const auto flag = [&j](const char * key, bool dflt) {
        auto it = j.find(key);
        if (it == j.end()) return dflt;
        return it->is_boolean() && it->get<bool>();
    };
    std::string cmd;
    str("cmd", cmd);
    if (cmd == "generate") {
        c.kind = SessionCmd::kGenerate;
        str("prompt", c.prompt);
        c.id = num("id", 0);
        c.n_predict = num("n_predict", cfg.n_predict);
        // A line's own effort decides its thinking unless the line also says think; absent,
        // the process's flags, resolved by the same rule.
        c.reasoning_effort = cfg.reasoning_effort;
        str("reasoning_effort", c.reasoning_effort);
        c.effort_from_settings = j.find("reasoning_effort") == j.end();
        c.think = flag("think", think_with_effort(cfg.think, c.reasoning_effort));
        c.reasoning_budget = num("reasoning_budget", cfg.reasoning_budget);
        c.clear_kv = flag("clear_kv", true);
    } else if (cmd == "decide") {
        c.kind = SessionCmd::kDecide;
        c.id = num("id", 0);
        str("prefix", c.prefix);
        str("suffix", c.suffix);
        // An array of strings, e.g. "choices":["A","B"]; kept only when every element is a string.
        auto it = j.find("choices");
        if (it != j.end() && it->is_array()) {
            std::vector<std::string> choices;
            bool all_strings = true;
            for (const auto & e : *it) {
                if (!e.is_string()) {
                    all_strings = false;
                    break;
                }
                choices.push_back(e.get<std::string>());
            }
            if (all_strings) c.choices = std::move(choices);
        }
        c.reuse_prefix = flag("reuse_prefix", true);
    } else if (cmd == "close") {
        c.kind = SessionCmd::kClose;
    }
    return cmd;
}

namespace {

// Answer one decide request with a BMOE_DECIDE line, or a BMOE_ERROR one. Returns false when the
// session cannot go on (DecideResult::fatal).
bool emit_decide(Session & session, const SessionCmd & cmd) {
    DecideRequest req;
    req.prefix = cmd.prefix;
    req.suffix = cmd.suffix;
    req.choices = cmd.choices;
    req.reuse_prefix = cmd.reuse_prefix;
    const DecideResult r = session.decide(req);
    if (!r.ok && !r.cancelled) {
        std::printf("BMOE_ERROR {\"id\":%d,\"fatal\":%s,\"code\":\"%s\",\"msg\":\"%s\"}\n", cmd.id,
                    r.fatal ? "true" : "false", run_error_name(r.error_kind),
                    json_escape(flags_named(r.error)).c_str());
        std::fflush(stdout);
        return !r.fatal;
    }
    std::string logp = "[";
    for (size_t i = 0; i < r.choice_logp.size(); ++i) {
        char buf[32];
        // A choice the model gives no mass to is -inf, which JSON cannot carry: send null.
        if (std::isfinite(r.choice_logp[i]))
            std::snprintf(buf, sizeof buf, "%s%.6f", i ? "," : "", r.choice_logp[i]);
        else
            std::snprintf(buf, sizeof buf, "%snull", i ? "," : "");
        logp += buf;
    }
    logp += "]";
    const PrefillStats & p = r.prefill;
    std::printf("BMOE_DECIDE {\"id\":%d,\"cancelled\":%s,\"best\":%d,\"choice_logp\":%s,\"n_tokens\":%d,"
                "\"n_reused\":%d,\"n_prefilled\":%d,\"restore_s\":%.3f,\"store_s\":%.3f,\"prefill_s\":%.3f,"
                "\"prefill_cpu_s\":%.3f,\"prefill_read_mib\":%.1f,\"prefill_io_s\":%.3f,\"prefill_stall_s\":%.3f,"
                "\"prefill_mgmt_s\":%.3f,\"prefill_dev_tokens\":%d,\"prefill_dev_read_mib\":%.1f,"
                "\"prefill_dev_stall_s\":%.3f,\"prefill_dev_cache_mib\":%.1f,\"prefill_dev_routed\":%lld,\"prefill_dev_"
                "demand\":%lld,"
                "\"prefix_state_mib\":%.1f}\n",
                cmd.id, r.cancelled ? "true" : "false", r.best, logp.c_str(), r.n_tokens, r.n_reused, r.n_prefilled,
                r.restore_seconds, r.store_seconds, p.seconds, p.cpu_seconds, p.read_mib, p.io_seconds, p.stall_seconds,
                p.mgmt_seconds, p.device_tokens, p.device_read_mib, p.device_stall_seconds, p.device_cache_mib,
                p.device_routed, p.device_demand, (double) r.prefix_state_bytes / (1024.0 * 1024.0));
    std::fflush(stdout);
    return true;
}

} // namespace

int run_session_loop(const RunConfig & cfg, const RunSinks & sinks, RunRecords & routing) {
    const SessionConfig sc = session_config_from(cfg);
    uint32_t routing_kept = 0; // decoded tokens of the record last written
    int knobs_kept = 0;        // verdicts in the knob record last written

    std::string error;
    std::unique_ptr<Session> session = Session::open(sc, error, sinks.route_trace, sinks.compute_trace, sinks.io_trace);
    if (!session) {
        std::printf("BMOE_ERROR {\"id\":0,\"fatal\":true,\"code\":\"%s\",\"msg\":\"%s\"}\n",
                    run_error_name(RunError::Failed), json_escape(flags_named(error)).c_str());
        std::fflush(stdout);
        return 1;
    }
    // What came of the prefill device is known once the session is open: kept now, so a session no
    // request reaches does not leave the record saying it never finished opening.
    {
        const MeasuredKnobs mk = session->measured_knobs();
        if (mk.verdicts() > 0) {
            routing.keep_knobs(mk);
            knobs_kept = mk.verdicts();
        }
    }
    // think_ctl states, once, whether this model can honour a think=false request at all, so a UI
    // can disable its Thinking control instead of leaving one that silently does nothing (#82).
    // n_expert_used is the EFFECTIVE routing width, after any override. A UI needs it to say
    // anything sensible about --drop-cold-experts, whose threshold is a fraction of 1/top-k: the
    // same percentage trims a tail at 8 and takes half the routing at 2. 0 on a non-MoE model.
    std::printf("BMOE_READY {\"load_s\":%.3f,\"arch\":\"%s\",\"n_ctx\":%d,\"think_ctl\":\"%s\","
                "\"n_expert_used\":%d}\n",
                session->load_seconds(), json_escape(session->arch()).c_str(), session->n_ctx(),
                bmoe::think_control_name(session->think_control()), session->n_expert_used());
    std::fflush(stdout);

    std::mutex mtx;
    std::condition_variable cv;
    std::deque<SessionCmd> queue;
    std::atomic<bool> stop{false};

    // Reader thread: parse stdin lines. "cancel" is applied immediately (thread-safe) so it can
    // interrupt an in-flight generate; "generate"/"close" are queued for the main loop. EOF ends
    // the session like an explicit close.
    std::thread reader([&] {
        std::string line;
        while (std::getline(std::cin, line)) {
            SessionCmd c;
            const std::string cmd = parse_session_line(line, cfg, c);
            if (cmd == "cancel") {
                session->cancel();
                continue;
            }
            if (cmd != "close" && cmd != "generate" && cmd != "decide") continue;
            {
                std::lock_guard<std::mutex> lk(mtx);
                queue.push_back(std::move(c));
            }
            cv.notify_one();
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            stop.store(true);
            SessionCmd close;
            close.kind = SessionCmd::kClose;
            queue.push_back(std::move(close));
        }
        cv.notify_one();
    });

    int rc = 0;
    for (;;) {
        SessionCmd cmd;
        {
            std::unique_lock<std::mutex> lk(mtx);
            cv.wait(lk, [&] { return !queue.empty(); });
            cmd = std::move(queue.front());
            queue.pop_front();
        }
        if (cmd.kind == SessionCmd::kClose) break;
        if (cmd.kind == SessionCmd::kDecide) {
            // Framed like a generation, so a front-end's busy state and wake lock need no special case.
            std::printf("BMOE_BEGIN {\"id\":%d}\n", cmd.id);
            std::fflush(stdout);
            if (!emit_decide(*session, cmd)) {
                rc = 1;
                break;
            }
            continue;
        }

        std::printf("BMOE_BEGIN {\"id\":%d}\n", cmd.id);
        std::fflush(stdout);

        GenerateRequest req;
        req.prompt = cmd.prompt;
        req.n_predict = cmd.n_predict;
        req.think = cmd.think;
        req.reasoning_effort = cmd.reasoning_effort;
        req.effort_from_settings = cmd.effort_from_settings;
        req.reasoning_budget = cmd.reasoning_budget;
        req.clear_kv = cmd.clear_kv;
        req.render_text = true; // the line protocol carries the parsed answer on every token

        ProgressDelta pd; // fresh per generation: the first line extends the empty state
        RunResult r = session->generate(req, [&](const TokenMetrics & m) { emit_progress_line(m, pd); }, sinks.metrics);
        if (!r) {
            // A bad request (empty prompt, a full context) leaves the session usable; a decode
            // failure means the context is compromised, so end the loop. The kind decides, and it
            // goes on the line as `code` so a client decides on it too, never on `msg`.
            const bool recoverable = run_error_recoverable(r.error_kind);
            std::printf("BMOE_ERROR {\"id\":%d,\"fatal\":%s,\"code\":\"%s\",\"msg\":\"%s\"}\n", cmd.id,
                        recoverable ? "false" : "true", run_error_name(r.error_kind),
                        json_escape(flags_named(r.error)).c_str());
            std::fflush(stdout);
            // dt:cli.session.error
            if (!recoverable) {
                rc = 1;
                break;
            }
            continue;
        }
        const RunSummary & s = r.summary;
        std::printf(
            "BMOE_DONE {\"id\":%d,\"cancelled\":%s,\"tokens\":%d,\"tok_s\":%.3f,\"prefill_s\":%.3f,"
            "\"prefill_tps\":%.2f,\"load_s\":%.3f,\"cache_hit_pct\":%.1f,\"n_prompt\":%d,\"n_past\":%d,"
            "\"compute_s_tok\":%.4f,\"io_s_tok\":%.4f,\"cache_resident_mib\":%.0f,\"cache_budget_mib\":%.0f,"
            "\"read_mib\":%.1f,\"stall_s_tok\":%.4f,\"flash_wait_s_tok\":%.4f,\"mgmt_s_tok\":%.4f,"
            "\"majflt_tok\":%.2f,\"cpu_s_tok\":%.4f,"
            "\"prefill_cpu_s\":%.3f,\"prefill_read_mib\":%.1f,\"prefill_io_s\":%.3f,"
            "\"prefill_stall_s\":%.3f,\"prefill_mgmt_s\":%.3f,"
            "\"prefill_dev_tokens\":%d,\"prefill_dev_nodes\":%lld,\"prefill_dev_read_mib\":%.1f,"
            "\"prefill_dev_stall_s\":%.3f,\"prefill_dev_cache_mib\":%.1f,"
            "\"token_demand_mib\":%.1f,\"mtp_drafted\":%lld,\"mtp_accepted\":%lld,\"mtp_decodes\":%lld,"
            "\"mtp_draft_s_tok\":%.4f,\"drafted_steps\":%lld,\"loop_overhead_s_tok\":%.4f,"
            "\"reasoning\":\"%s\",\"text\":\"%s\"}\n",
            cmd.id, r.cancelled ? "true" : "false", s.n_generated, s.tokens_per_second, s.prefill_seconds,
            (s.prefill_seconds > 0 ? s.n_prompt / s.prefill_seconds : 0.0), s.load_seconds, s.cache_hit_pct, s.n_prompt,
            s.n_past, s.moe_compute_s_per_token, s.moe_io_s_per_token, s.cache_resident_mib, s.cache_budget_mib,
            s.moe_read_mib, s.moe_stall_s_per_token, s.moe_flash_wait_s_per_token, s.moe_mgmt_s_per_token,
            s.majflt_per_token, s.cpu_s_per_token, s.prefill_cpu_seconds, s.prefill_read_mib, s.prefill_io_seconds,
            s.prefill_stall_seconds, s.prefill_mgmt_seconds, s.prefill_device_tokens, s.prefill_device_nodes,
            s.prefill_device_read_mib, s.prefill_device_stall_seconds, s.prefill_device_cache_mib, s.token_demand_mib,
            s.mtp_drafted, s.mtp_accepted, s.mtp_decodes, s.mtp_draft_s_per_token, s.drafted_steps,
            s.loop_overhead_s_per_token, json_escape(r.reasoning_text).c_str(), json_escape(r.generated_text).c_str());
        std::fflush(stdout);
        // The record grows over the first turns and then stops; it is written each time it grew, so a
        // session ended any way at all has kept what it recorded.
        // dt:cli.session.keep
        if (routing.kept()) {
            const RoutingTrace rec = session->routing_record();
            if (rec.decode_tokens > routing_kept) {
                routing.keep(rec);
                routing_kept = rec.decode_tokens;
            }
            // Likewise the knob trial's verdicts, each written as it comes in.
            const MeasuredKnobs mk = session->measured_knobs();
            const int verdicts = mk.verdicts();
            if (verdicts > knobs_kept) {
                routing.keep_knobs(mk);
                knobs_kept = verdicts;
            }
        }
    }

    // Unblock the reader if it is still waiting on stdin (it exits on EOF; on an explicit close
    // it has usually already returned). Detach so process exit is not held up by a blocking read.
    if (reader.joinable()) reader.detach();
    return rc;
}

} // namespace bmoe::cli
