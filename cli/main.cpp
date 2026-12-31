// bmoe-cli — host driver for BigMoeOnEdge.
//
// Parses flags into a RunConfig and runs the engine. Two output modes:
//   * default: streams the generated text inline, per-token timing to stderr;
//   * --progress: one machine-readable JSON line per token (docs/telemetry.md), which
//     the Android example app parses for its live panel.
//
// Environment variables are read ONLY here (cli_env.cpp), as overrides for the matching flags, so
// the engine stays env-free. The flag always wins over the env value.
#include "cli.h"

#include "bmoe/config.h"
#include "bmoe/params.h"
#include "bmoe/probe.h"
#include "bmoe/auto_plan.h"
#include "bmoe/runtime.h"
#include "bmoe/metrics.h"
#include "bmoe/route_trace.h"
#include "bmoe/decode_trace.h"
#include "backend_env.h"
#include "backend_start.h"
#include "installed_packs.h"
#include "user_dirs.h"

#include <cstdio>
#include <memory>
#include <string>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace bmoe;
using namespace bmoe::cli;

// True when Explorer (a double click) created this console for us alone, so it will vanish the
// instant we return and nothing we printed gets read. A terminal the user already had open also
// holds the console and stays; the process count tells the two apart.
static bool console_is_ours_alone() {
#if defined(_WIN32)
    DWORD pid;
    return GetConsoleProcessList(&pid, 1) == 1;
#else
    return false;
#endif
}

// The prediction probe's report (see MoeStreamConfig::predict_log).
//
// Read the two predictors against the CONTROL rather than against 100%: the control ranks the same
// way with no staleness at all, so it is the ceiling this measurement can show on this model, and
// any gap below it is the ranking's approximation rather than the prediction's difficulty.
//
// The per-layer table is the substantive half. An aggregate flatters a prefetch: what a prefetch
// costs is set by the layers it gets wrong, and the first layers of a MoE model are reliably the
// worst — their routing scores sit close together, so a slightly stale input reorders them.
static void print_predict_report(const RunSummary & s) {
    const PredictorStats & st = s.predict_stale;
    const PredictorStats & pv = s.predict_prev;
    const PredictorStats & sf = s.predict_self;
    std::printf("moe-predict: stale-gate %.1f%% of routed slots (%.1f%% whole routings) | prev-token %.1f%% (%.1f%%)"
                " | fresh-gate control %.1f%% (%.1f%%)\n",
                100.0 * st.hit_frac(), 100.0 * st.exact_frac(), 100.0 * pv.hit_frac(), 100.0 * pv.exact_frac(),
                100.0 * sf.hit_frac(), 100.0 * sf.exact_frac());
    // The two-layer horizon, aggregate only: the staleness --predict-prefetch actually runs at.
    if (s.predict_stale2.rows > 0)
        std::printf("moe-predict: stale-2 (two layers early) %.1f%% of routed slots (%.1f%% whole routings)\n",
                    100.0 * s.predict_stale2.hit_frac(), 100.0 * s.predict_stale2.exact_frac());
    // Per predictor, because their denominators genuinely differ: the stale one cannot speak for
    // layer 0 (nothing precedes it) nor for the first token of a run, and quoting one row count for
    // all three would misread those structural gaps as agreement.
    std::printf("moe-predict: scored — stale-gate %lld routings/%lld slots, prev-token %lld/%lld, control %lld/%lld;"
                " %lld routings the stale-gate could not rank\n",
                st.rows, st.slots, pv.rows, pv.slots, sf.rows, sf.slots, s.predict_unscored);
    // Say it rather than let the reader assume staleness cost what the ranking did. The bound is the
    // byte-identity gate's (G9b): the probe sums in scalar float where ggml does not, so a top-k that
    // straddles a near-tie may order two experts differently, and that is not a ranking it lacks.
    if (sf.rows > 0 && sf.hit_frac() < 0.99)
        std::printf("moe-predict: the control is below 99%%, so this model's expert selection is not the one\n"
                    "             the probe reproduces (group-limited routing, or a gating function it does not\n"
                    "             read). The stale-gate figure understates the method by about the control's gap.\n");

    const size_t n = s.predict_stale_by_layer.size();
    if (n == 0) return;
    // A predictor with no routings at this layer prints "-", never 0.0. Layer 0 is the case that
    // matters: nothing precedes it, so the stale gate structurally cannot reach it — a limit of the
    // method, not a layer it predicts badly, and a table that showed 0.0% there would say the
    // opposite. (It is also the gap trained per-layer predictors exist to close.)
    auto pct = [](const PredictorStats & p, char * buf, size_t n_buf) -> const char * {
        if (p.rows == 0) {
            std::snprintf(buf, n_buf, "%6s", "-");
            return buf;
        }
        std::snprintf(buf, n_buf, "%6.1f", 100.0 * p.hit_frac());
        return buf;
    };
    std::printf("  layer   stale    prev   ctrl   routings\n");
    for (size_t il = 0; il < n; ++il) {
        const PredictorStats & a = s.predict_stale_by_layer[il];
        const PredictorStats b = il < s.predict_prev_by_layer.size() ? s.predict_prev_by_layer[il] : PredictorStats{};
        const PredictorStats c = il < s.predict_self_by_layer.size() ? s.predict_self_by_layer[il] : PredictorStats{};
        if (a.rows == 0 && b.rows == 0 && c.rows == 0) continue; // a dense layer routes nothing
        char ba[16], bb[16], bc[16];
        std::printf("  %5d  %s  %s %s     %6lld\n", (int) il, pct(a, ba, sizeof ba), pct(b, bb, sizeof bb),
                    pct(c, bc, sizeof bc), a.rows);
    }
}

int main(int argc, char ** argv) {
    if (const auto rc = frontend::backend_probe_child(argc, argv, frontend::prepare_backend_modules)) return *rc;
    CliOptions o;
    if (const std::optional<int> rc = parse_args(argc, argv, o)) return *rc;
    RunConfig & cfg = o.cfg;

    if (o.describe_params) {
        std::printf("%s\n", params_json(RunConfig{}).c_str());
        return 0;
    }

    const EnvOverrides env = apply_env_overrides(o);
    const std::set<std::string> & seen = o.seen;

    // A default the CLI resolves rather than the library, so an embedder's explicit 0 keeps meaning
    // "no cache". With streaming on, a budget of 0 re-reads every routed expert from flash every
    // token, which is never what someone who just typed --moe-stream wanted (#186). An explicit
    // --cache-mb or BMOE_CACHE_MB still wins, including an explicit 0.
    // dt:cli.cache-auto
    if (cfg.moe.enabled && !cfg.moe.cache_auto && !seen.count("cache-mb") && !env.defined.count("cache-mb"))
        cfg.moe.cache_auto = true;

    // What the backends read from their environment, as every front-end sets it (frontend/backend_env.h),
    // then every backend beside the executable and in the packs the app installed, once, before anything
    // asks ggml about devices.
    frontend::BackendStart start;
    start.data_dir = frontend::default_data_dir();
    start.pack_dirs = frontend::packs_to_load(start.data_dir);
    start.prepare = frontend::prepare_backend_modules;
    start.device_child = !o.probe_device.empty();
    frontend::prepare_compute_backends(start.data_dir);
    frontend::start_backends(start);
    // The child of an isolated device probe: one device, its facts on one line, nothing else. If
    // the driver ends this process, or it never returns, that is the parent's answer about the device.
    if (!o.probe_device.empty()) {
        std::string line;
        if (!probe_device_child(cfg.model_path.c_str(), o.probe_device, line)) {
            std::fprintf(stderr, "bmoe: device not found or would not open: %s\n", o.probe_device.c_str());
            return 3;
        }
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
        return 0;
    }

    // Kept where every front-end keeps it unless --routing-dir names another folder ("" keeps nothing).
    RunRecords routing(o.routing_dir_set ? o.routing_dir : frontend::records_dir(frontend::default_data_dir()),
                       cfg.model_path);
    // --auto: resolve the streaming knobs from what the machine and the model report. It runs after
    // the flags, the env overrides and the CLI's own defaults, so that anything the caller expressed
    // either way is a pin the planner may not touch: an automatic choice that quietly overruled a
    // person would be worse than no automation at all. The pinned names are the parameter keys,
    // which is the name a Decision uses for its knob. See docs/hardware-planning.md.
    PlanPrediction predicted;
    // dt:cli.auto
    if (o.auto_plan && !cfg.model_path.empty()) {
        if (const std::optional<int> rc = run_auto_plan(o, env, routing, predicted)) return *rc;
    }

    // The configuration exactly as a run would get it, and whether validate() accepts it. A
    // front-end reads this to check a form against the real resolution rules, not a copy of them.
    if (o.show_config) {
        const ValidationResult v = validate(cfg);
        std::string args;
        for (const std::string & s : to_args(cfg))
            args += (args.empty() ? "\"" : ",\"") + json_escape(s) + "\"";
        std::printf("{\"config\":%s,\"args\":[%s],\"valid\":%s,\"error\":\"%s\"}\n", config_json(cfg).c_str(),
                    args.c_str(), v.ok ? "true" : "false", json_escape(flags_named(v.error)).c_str());
        return v.ok ? 0 : 1;
    }

    if (cfg.model_path.empty()) {
        print_usage(argv[0]);
        // Double-clicked: without this the window closes before the usage can be read, and the
        // program looks like it failed to start.
        if (console_is_ours_alone()) {
            std::fprintf(stderr, "\nbmoe-cli is a command-line program: run it from a terminal with -m <model.gguf>.\n"
                                 "Press Enter to close this window.\n");
            std::getchar();
        }
        return 1;
    }

    ValidationResult vr = validate(cfg);
    if (!vr) {
        std::fprintf(stderr, "config error: %s\n", flags_named(vr.error).c_str());
        return 1;
    }
    // Decide requests only travel through the session protocol; a one-shot run would ignore the flag.
    if (cfg.decide.enabled && !o.session_mode) {
        std::fprintf(stderr, "config error: --decide needs --session\n");
        return 1;
    }

    std::unique_ptr<IMetricsSink> sink;
    if (!o.csv_path.empty()) {
        sink = make_csv_metrics_sink(o.csv_path);
        if (!sink) std::fprintf(stderr, "warning: could not open csv %s\n", o.csv_path.c_str());
    }

    std::unique_ptr<IRouteTraceSink> route_trace;
    if (!o.route_trace_path.empty()) {
        if (!cfg.moe.enabled) {
            // Say so rather than writing an empty file: without streaming there is no routing to
            // observe, and a header-only trace looks like a model that routed nothing.
            std::fprintf(stderr, "warning: --route-trace needs --moe-stream; no trace will be written\n");
        } else {
            route_trace = make_csv_route_trace_sink(o.route_trace_path);
            if (!route_trace)
                std::fprintf(stderr, "warning: could not open route trace %s\n", o.route_trace_path.c_str());
        }
    }

    // The compute trace works without streaming — timing the graph is what a dense mmap baseline
    // needs too — so unlike the other two it carries no --moe-stream requirement.
    std::unique_ptr<IComputeTraceSink> compute_trace;
    if (!o.compute_trace_path.empty()) {
        compute_trace = make_csv_compute_trace_sink(o.compute_trace_path, o.compute_trace_layers);
        if (!compute_trace)
            std::fprintf(stderr, "warning: could not open compute trace %s\n", o.compute_trace_path.c_str());
    }

    std::unique_ptr<IIoTraceSink> io_trace;
    if (!o.io_trace_path.empty()) {
        if (!cfg.moe.enabled) {
            std::fprintf(stderr, "warning: --io-trace needs --moe-stream; no trace will be written\n");
        } else {
            io_trace = make_csv_io_trace_sink(o.io_trace_path);
            if (!io_trace) std::fprintf(stderr, "warning: could not open io trace %s\n", o.io_trace_path.c_str());
        }
    }

    const RunSinks sinks{sink.get(), route_trace.get(), compute_trace.get(), io_trace.get()};

    // Interactive session: one persistent process serves many prompts over stdin, keeping the
    // model loaded and the expert cache warm between them. Prompts arrive as JSON requests, not
    // via -p. This is a superset of --progress output (BMOE_* lines), so it never streams inline.
    // dt:cli.dispatch.session
    if (o.session_mode) return run_session_loop(cfg, sinks, routing);

    // Perplexity mode: score a fixed text instead of generating one (cli_ppl.cpp).
    // dt:cli.dispatch.ppl
    if (!o.ppl_path.empty() || !o.ppl_list.empty()) return run_ppl(o, sinks);

    if (!o.progress) {
        std::printf("%s", cfg.prompt.c_str());
        std::fflush(stdout);
    }

    ProgressDelta pd; // one generation per one-shot run
    RunOutputs outs;
    outs.on_token = [&](const TokenMetrics & m) {
        if (o.progress) {
            emit_progress_line(m, pd);
        } else {
            std::fwrite(m.piece.data(), 1, m.piece.size(), stdout);
            std::fflush(stdout);
        }
    };

    // Only the line protocol reads the per-token answer; the inline path writes `piece` as it goes.
    outs.render_text = o.progress;
    outs.sink = sink.get();
    outs.route_trace = route_trace.get();
    outs.compute_trace = compute_trace.get();
    outs.io_trace = io_trace.get();
    outs.on_open = [&](const MeasuredKnobs & mk) {
        if (mk.verdicts() > 0) routing.keep_knobs(mk);
    };
    RunResult r = run(cfg, outs);
    if (!r) {
        std::fprintf(stderr, "\nerror: %s\n", flags_named(r.error).c_str());
        return 1;
    }
    routing.keep(r.routing);
    routing.keep_knobs(r.knobs);

    const RunSummary & s = r.summary;
    if (o.progress) {
        std::printf("=== answer ===\n%s\n=== perf ===\n", r.generated_text.c_str());
    } else {
        std::printf("\n\n");
    }
    std::printf("generation: %d tokens, %.3f s/token (%.3f tok/s)\n", s.n_generated, s.s_per_token,
                s.tokens_per_second);

    // The loop that closes. A plan predicted this run before it started; here is what it got. A cost
    // model whose error is never printed cannot be corrected, and the term the error is almost always
    // in is the credited cache hit rate, which is why the two hit figures sit next to each other.
    if (predicted.s_per_token > 0.0 && s.s_per_token > 0.0) {
        const double err = 100.0 * (predicted.s_per_token / s.s_per_token - 1.0);
        std::printf("plan: predicted %.3f s/token, measured %.3f (%+.0f%%)", predicted.s_per_token, s.s_per_token, err);
        // Credited is a decode figure, so it is set against the decode's own; the cumulative one,
        // which also counts the prompt, follows in brackets.
        if (predicted.hit_pct >= 0.0 && s.cache_hit_decode_pct >= 0.0)
            std::printf("; cache hits credited %.0f%%%s, measured %.1f%% in decode (%.1f%% with the prompt)",
                        predicted.hit_pct, predicted.hit_measured ? " from this model's routing" : "",
                        s.cache_hit_decode_pct, s.cache_hit_pct);
        std::printf("\n");
    }
    // Compute decomposition (0 s/tok CPU means the platform couldn't measure it; a negative fault
    // count means the platform publishes none). occupancy = CPU-time ÷ (wall × threads): ~1 is
    // compute-bound, well under 1 is a throttled or preempted core; major faults/token > 0 means
    // dense weights re-faulted from flash inside decode.
    if (s.cpu_s_per_token > 0.0 || s.majflt_per_token > 0.0) {
        const double occ =
            s.s_per_token > 0 && cfg.n_threads > 0 ? s.cpu_s_per_token / (s.s_per_token * cfg.n_threads) : 0.0;
        char faults[64];
        if (s.majflt_per_token < 0.0)
            std::snprintf(faults, sizeof faults, "major faults not counted here");
        else
            std::snprintf(faults, sizeof faults, "%.2f major faults/token", s.majflt_per_token);
        std::printf("compute: %.1f%% CPU occupancy (%.4f cpu-s/token over %d threads), %s\n", occ * 100.0,
                    s.cpu_s_per_token, cfg.n_threads, faults);
    }
    // Acceptance is the number that decides whether speculation can pay at all; tokens-per-decode is
    // what it actually bought, and it is what tok/s above is a function of.
    if (s.mtp_decodes > 0 && cfg.spec.enabled()) {
        const char * src = cfg.spec.source_name();
        std::printf("%s: %lld/%lld drafts accepted (%.1f%%), %.2f tokens per verify decode "
                    "(%lld decodes for %d tokens)\n",
                    src, s.mtp_accepted, s.mtp_drafted,
                    s.mtp_drafted > 0 ? 100.0 * s.mtp_accepted / s.mtp_drafted : 0.0,
                    (double) s.n_generated / (double) s.mtp_decodes, s.mtp_decodes, s.n_generated);
        // tok/s above counts decode time only, so drafting is time the caller waits that the
        // headline rate does not show. Print what it actually costs, and the rate that includes it.
        std::printf("%s: drafting costs %.4f s/token on top of decode → %.2f tok/s effective "
                    "(vs %.2f reported)\n",
                    src, s.mtp_draft_s_per_token, s.served_tokens_per_second(), s.tokens_per_second);
        // How often the source had anything to say. For the n-gram lookup this is the whole shape of
        // the result: the steps that did not draft ran at exactly the unspeculated cost, so a small
        // delta over baseline means something quite different at 10% coverage than at 90%.
        if (cfg.spec.is_ngram()) {
            std::printf("ngram: drafted on %lld of %lld steps (%.1f%%); the rest decoded plainly\n", s.drafted_steps,
                        s.mtp_decodes, s.mtp_decodes > 0 ? 100.0 * (double) s.drafted_steps / s.mtp_decodes : 0.0);
        }
        // Splits the run's flash bytes into the head's own routing and everything else, which is
        // the widened verify union. The two are attacked in completely different ways, and the
        // route trace cannot tell them apart — it brackets the target decode only. Only the head has
        // a share: the n-gram source reads no weights at all, so its split is 0 by construction.
        if (cfg.spec.is_mtp() && s.moe_read_mib > 0) {
            std::printf("mtp: of %.1f MiB streamed, %.1f MiB (%.1f%%) was the head's own routing, "
                        "%.1f MiB the widened verify batch\n",
                        s.moe_read_mib, s.mtp_draft_read_mib, 100.0 * s.mtp_draft_read_mib / s.moe_read_mib,
                        s.moe_read_mib - s.mtp_draft_read_mib);
        }
    }
    if (s.n_prompt > 0) {
        double prefill_tps = s.prefill_seconds > 0 ? s.n_prompt / s.prefill_seconds : 0.0;
        std::printf("prefill: %d tokens, %.3f s (%.1f tok/s) | model load %.3f s | TTFT %.3f s\n", s.n_prompt,
                    s.prefill_seconds, prefill_tps, s.load_seconds, s.load_seconds + s.prefill_seconds);
    }
    // What this run actually was. Printed unconditionally, because its absence was the defect: with
    // streaming off the engine is plain llama.cpp on mmap, every line below is silent, and a report
    // that only ever describes streaming let a baseline run read as a measurement of this project
    // (#186). Naming the flag here is cheaper than a doc nobody reaches from a terminal.
    {
        // How the run held them, where it streamed: a refused pin leaves them copied.
        const std::string dense_name =
            s.dense_weights.empty() ? find_param("dense-weights")->get(cfg) : s.dense_weights;
        const char * dense = dense_name.c_str();
        if (cfg.moe.enabled) {
            char cache[64];
            if (cfg.moe.cache_auto)
                std::snprintf(cache, sizeof(cache), "cache auto");
            else if (cfg.moe.cache_mb > 0)
                // The budget the run ended with, which a cache fitted at open or braked is under the plan's.
                std::snprintf(cache, sizeof(cache), "cache %d MiB",
                              s.cache_budget_mib > 0 ? (int) s.cache_budget_mib : cfg.moe.cache_mb);
            else
                std::snprintf(cache, sizeof(cache), "cache off");
            std::printf("mode: expert streaming, %s, dense %s%s\n", cache, dense, cfg.moe.overlap ? ", overlap" : "");
        } else if (cfg.moe.device_cache_mb > 0 && s.n_expert > 1) {
            // The experts computed on a device from its cache, the misses read from the file into it or
            // uploaded: this engine's device tier, not a baseline. Where the device did not keep the model
            // the session served its fallback instead, which the log above says.
            std::printf("mode: experts on the device from a %d MiB cache%s%s, dense %s\n", cfg.moe.device_cache_mb,
                        cfg.moe.device_cache_fill_lanes > 0 ? ", filled from the file" : "",
                        cfg.moe.device_cache_read_ahead > 0 ? ", read ahead" : "", dense);
        } else if (s.n_expert > 1) {
            std::printf("mode: mmap. Expert streaming is OFF on a MoE model (%s, %d experts), so this run is a "
                        "baseline, not this engine: add --moe-stream --overlap to stream the routed "
                        "experts from flash.\n",
                        s.arch.c_str(), s.n_expert);
        } else {
            std::printf("mode: mmap (%s declares no routed experts: a dense model, run as plain llama.cpp)\n",
                        s.arch.empty() ? "the model" : s.arch.c_str());
        }
    }
    if (cfg.moe.enabled) {
        std::printf("moe-stream: read %.1f MiB (%.2f MiB/token), decode %.3f s/token "
                    "(compute %.3f + cache mgmt %.3f + flash I/O %.3f s/token, %.0f MiB/s)\n",
                    s.moe_read_mib, s.n_generated ? s.moe_read_mib / s.n_generated : 0.0, s.s_per_token,
                    s.moe_compute_s_per_token, s.moe_mgmt_s_per_token, s.moe_io_s_per_token,
                    s.moe_io_seconds > 0 ? s.moe_read_mib / s.moe_io_seconds : 0.0);
        if (s.cache_hit_pct >= 0.0) {
            // The budget is worth printing only when the engine chose it: with an explicit --cache-mb
            // the reader already knows the number they passed.
            if (cfg.moe.cache_auto)
                std::printf("moe-cache: %.1f%% hit, resident %.1f MiB, budget %.0f MiB (auto)\n", s.cache_hit_pct,
                            s.cache_resident_mib, s.cache_budget_mib);
            else
                std::printf("moe-cache: %.1f%% hit, resident %.1f MiB\n", s.cache_hit_pct, s.cache_resident_mib);
            // Churn: a read of an entry the cache already held once. The bytes a routing needs are
            // fixed, so this is where any surplus goes — and the number to compare across an A/B
            // whose byte count moved.
            if (s.cache_evictions > 0 || s.cache_rereads > 0)
                std::printf("moe-cache: %lld evictions, %lld re-reads (%.1f/token) — bytes the cache had "
                            "already paid for once\n",
                            s.cache_evictions, s.cache_rereads,
                            s.n_generated ? (double) s.cache_rereads / s.n_generated : 0.0);
            // Pressure answered by dropping cached experts rather than swapping anything.
            if (s.cache_discarded > 0)
                std::printf("moe-cache: %lld experts dropped by the system under memory pressure\n", s.cache_discarded);
        }
        // The row policy's own line: what it took out of RAM, what it holds instead, and what
        // that cost in reads. Printed only when a table qualified, so a run that discovered
        // none says nothing rather than printing a row of zeroes.
        if (s.row_table_mib > 0.0) {
            std::printf("moe-rows: %.0f MiB of row-gathered table(s) off the resident set, %.1f MiB resident, "
                        "%lld rows gathered, %lld reads (%.1f MiB)\n",
                        s.row_table_mib, s.row_resident_mib, s.row_rows, s.row_slab_reads, s.row_read_mib);
            if (s.row_io_errors > 0)
                std::printf("moe-rows: %lld FAILED reads — this run's output is not trustworthy\n", s.row_io_errors);
        }
        if (cfg.moe.overlap)
            std::printf("moe-overlap: stall %.3f s/token (flash reads overlapped with FFN compute)\n",
                        s.moe_stall_s_per_token);
        // The named eval-thread waits, printed only when they cost something: the previous-batch
        // drain lives inside the compute residual, the adoption wait inside mgmt. Either being
        // large is a finding, not a footnote — both were invisible before they had meters.
        if (s.moe_drain_s_per_token >= 0.0005 || s.moe_adopt_s_per_token >= 0.0005)
            std::printf("moe-waits: drain %.3f s/token (inside compute), adopt %.3f s/token (inside mgmt)\n",
                        s.moe_drain_s_per_token, s.moe_adopt_s_per_token);
        if (cfg.moe.prefetch_layers > 0 || cfg.moe.predict_prefetch || cfg.moe.route_ahead > 0)
            std::printf("moe-prefetch: %.1f MiB speculative, %lld/%lld experts useful (%.0f%%)%s\n",
                        s.moe_spec_read_mib, s.moe_spec_useful, s.moe_spec_experts,
                        s.moe_spec_experts > 0 ? 100.0 * s.moe_spec_useful / s.moe_spec_experts : 0.0,
                        cfg.moe.route_ahead > 0    ? " [route-ahead]"
                        : cfg.moe.predict_prefetch ? " [stale-gate]"
                                                   : "");
        // How hard the policy actually bit. The flag sets a threshold, not a drop rate: what gets
        // discarded depends on what the cache held, so this is the only honest report of the trade
        // a given run made.
        if (cfg.moe.drop_cold_frac > 0.0f)
            std::printf("moe-drop: %lld/%lld routed experts dropped (%.1f%%), threshold %.2f x uniform\n",
                        s.experts_dropped, s.experts_routed,
                        s.experts_routed > 0 ? 100.0 * s.experts_dropped / s.experts_routed : 0.0,
                        (double) cfg.moe.drop_cold_frac);
        if (cfg.moe.substitute_lambda > 0.0f)
            std::printf("moe-substitute: %lld/%lld reranked slots went to a resident expert (%.1f%%), margin %.2f x "
                        "score range\n",
                        s.experts_substituted, s.experts_reranked,
                        s.experts_reranked > 0 ? 100.0 * s.experts_substituted / s.experts_reranked : 0.0,
                        (double) cfg.moe.substitute_lambda);
        // The agreement is the honest label for what the run just generated under: 100% minus it
        // is the fraction of routed slots that went to an expert the router did not choose.
        if (cfg.moe.route_ahead > 0) {
            std::printf("moe-route-ahead: %d layers early — %lld routings committed, %lld passed through; "
                        "committed selection agreed with the router on %.1f%% of slots\n",
                        cfg.moe.route_ahead, s.route_ahead_overridden, s.route_ahead_passthrough,
                        s.route_ahead_slots > 0 ? 100.0 * s.route_ahead_hits / s.route_ahead_slots : 0.0);
            // The prediction's own CPU, per token. On a host with spare cores this hides from the
            // wall clock; on a phone it competes with the decode, so it is printed either way.
            if (s.route_ahead_gemv_jobs > 0)
                std::printf("moe-route-ahead: prediction %.1f ms/token of worker CPU (%lld GEMVs, %.3f ms each)"
                            " + %.1f ms/token issuing the reads + %.1f ms/token watchdog, both on the eval thread\n",
                            s.n_generated ? s.route_ahead_gemv_ns / 1e6 / s.n_generated : 0.0, s.route_ahead_gemv_jobs,
                            s.route_ahead_gemv_ns / 1e6 / s.route_ahead_gemv_jobs,
                            s.n_generated ? s.route_ahead_issue_ns / 1e6 / s.n_generated : 0.0,
                            s.n_generated ? s.route_ahead_wd_ns / 1e6 / s.n_generated : 0.0);
        }
        if (cfg.moe.predict_log) print_predict_report(s);
    }
    return 0;
}
