// bmoe-cli's command line: the front-end's own flags, then every engine parameter through the
// parameter table (bmoe/params.h), and the usage text generated from that table.
#include "cli.h"

#include "bmoe/params.h"

#include <cstdio>
#include <map>
#include <string>

namespace bmoe::cli {

namespace {

// Print `text` word-wrapped to `width` columns, every line starting at column `indent`. The first
// line continues whatever the caller already printed on it, which is `first_col` columns wide.
void print_wrapped(const std::string & text, size_t first_col, size_t indent, size_t width) {
    size_t col = first_col;
    if (col < indent) {
        std::printf("%*s", (int) (indent - col), "");
        col = indent;
    }
    bool line_empty = true;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && text[i] == ' ')
            ++i;
        size_t j = text.find(' ', i);
        if (j == std::string::npos) j = text.size();
        if (j == i) break;
        const size_t len = j - i;
        if (!line_empty && col + 1 + len > width) {
            std::printf("\n%*s", (int) indent, "");
            col = indent;
            line_empty = true;
        }
        if (!line_empty) {
            std::printf(" ");
            ++col;
        }
        std::printf("%.*s", (int) len, text.c_str() + i);
        col += len;
        line_empty = false;
        i = j;
    }
    std::printf("\n");
}

// The engine parameters' part of the usage text, generated from the parameter table so a knob added
// there is documented here without anyone remembering to.
void print_param_usage() {
    const RunConfig defaults;
    const size_t indent = 26, width = 100;
    for (int g = 0; g <= (int) ParamGroup::Diagnostics; ++g) {
        bool header = false;
        for (const ParamDesc & d : params()) {
            if ((int) d.group != g) continue;
            if (!header) {
                std::printf("\n  %s: %s\n", param_group_label((ParamGroup) g), param_group_help((ParamGroup) g));
                header = true;
            }
            std::string spell;
            if (!d.flag.empty()) {
                spell = d.short_flag.empty() ? "    " : d.short_flag + ", ";
                spell += d.flag + (d.value_hint.empty() ? "" : " " + d.value_hint);
            }
            for (const ParamSwitch & s : d.switches) {
                if (s.deprecated) continue;
                spell += (spell.empty() ? "    " : " | ") + s.flag;
            }
            std::string help = d.help;
            // The help describes the parameter, which for --no-odirect is the thing the flag turns
            // off; say so rather than print "Bypass the page cache" next to the flag that stops it.
            if (d.flag.empty() && d.type == ParamType::Bool && !d.switches.empty() && d.switches[0].value == "false")
                help = "Turns off (on by default): " + help;
            if (d.lossy) help = "LOSSY: " + help;
            if (d.level == ParamLevel::Experimental) help = "EXPERIMENTAL: " + help;
            if (d.level == ParamLevel::Debug) help = "debug: " + help;
            if (!d.flag.empty() && d.type != ParamType::Path && d.companion == CompanionKind::None)
                help += " (default " + d.get(defaults) + ")";
            for (const ParamSwitch & s : d.switches)
                if (s.deprecated) help += " Deprecated alias: " + s.flag + " = " + s.value + ".";

            std::printf("  %s", spell.c_str());
            const size_t col = 2 + spell.size();
            if (col + 2 > indent) {
                std::printf("\n");
                print_wrapped(help, 0, indent, width);
            } else {
                print_wrapped(help, col, indent, width);
            }
        }
    }
}

} // namespace

void print_usage(const char * argv0) {
    std::printf("usage: %s -m <model.gguf> [options]\n"
                "\n"
                "  -p, --prompt STR        prompt text\n"
                "      --image PATH        an image the prompt places with the marker <__media__> (repeatable, in\n"
                "                          order); needs --mmproj, the model's projector file\n"
                "      --progress          emit machine telemetry (one JSON line per token)\n"
                "      --describe-params   print every engine parameter (key, type, bounds, default, help) as\n"
                "                          JSON and exit: the schema a front-end renders its settings from\n"
                "      --show-config       print the resolved configuration (flags, env overrides and CLI\n"
                "                          defaults applied) as JSON with its validation result, and exit\n"
                "      --auto              resolve the streaming knobs from what this machine and this model\n"
                "                          report (the hardware planner). A knob you also pass by hand is left\n"
                "                          exactly as you set it, and nothing lossy is ever armed\n"
                "      --plan              print the plan, the fact behind each choice and the flags that\n"
                "                          reproduce it, then exit without loading the model (= --plan-only)\n"
                "      --plan-explain      with --auto: print the plan, then run it\n"
                "      --probe             --plan, plus the memory probe below\n"
                "      --no-probe-io       plan without the storage read probe (touches no drive)\n"
                "      --no-isolated-probes  probe compute devices in this process instead of a child each.\n"
                "                          The child exists so a driver that crashes or hangs costs the\n"
                "                          device, not the run\n"
                "      --probe-device D    internal: probe device D, print its facts, exit (the child above)\n"
                "      --probe-mem         measure how much memory this machine will let us KEEP, by holding\n"
                "                          it until the kernel takes some back. The one probe that puts a live\n"
                "                          machine under real pressure, so it is off unless asked\n"
                "      --session           keep the model loaded and serve JSON prompt requests from stdin\n"
                "      --csv PATH          also write per-token metrics as CSV\n"
                "      --routing-dir DIR   where this model's measurements are kept between runs (its routing,\n"
                "                          and what --auto timed on this machine): by default the per-user data\n"
                "                          folder bmoe-server and the app use too, so what one of them\n"
                "                          measured is the others'. \"\" keeps nothing: --auto then plans from\n"
                "                          the probes alone every run\n"
                "      --route-trace PATH  diagnostics: write the per-step per-layer MoE routing trace\n"
                "                          (which experts each layer routed, their weight, cache state).\n"
                "                          Needs --moe-stream; costs speed — not for benchmark runs\n"
                "      --compute-trace PATH\n"
                "                          diagnostics: isolate and time EVERY graph node (per-op detail,\n"
                "                          major faults per node). Serializes the graph — proportions only\n"
                "      --compute-trace-layers PATH\n"
                "                          same trace at layer granularity: one barrier per layer, so\n"
                "                          coalescing and the expert prefetch survive and the numbers stay\n"
                "                          close to an untraced run. Rows aggregate per layer (op LAYER)\n"
                "      --io-trace PATH     diagnostics: one row per expert read — its (layer, expert,\n"
                "                          projection), size and latency. Needs --moe-stream; this is how a\n"
                "                          flash-bandwidth claim is checked against the reads that made it\n"
                "  -h, --help              show this text and exit\n"
                "      --version           print the engine version and exit\n"
                "\n"
                "  Perplexity (score a fixed text instead of generating):\n"
                "      --ppl FILE          measure teacher-forced perplexity of FILE instead of generating.\n"
                "                          Every cell scores the SAME fixed token sequence, so the number is\n"
                "                          a scale: comparing GENERATED text cannot price a lossy setting,\n"
                "                          because greedy output only moves when a perturbation happens to\n"
                "                          cross an argmax boundary, whatever its size\n"
                "      --ppl-skip N        leading tokens evaluated but not scored (default 8)\n"
                "      --ppl-step          score one token per decode, so a cache-dependent policy (dropping,\n"
                "                          substitution) is priced in the regime where it acts. A wide batch\n"
                "                          routes a layer before reading any of it, and finds almost nothing\n"
                "                          resident. Slower: one decode per token\n"
                "      --ppl-list FILE     score every text named in FILE (one path per line) in one session,\n"
                "                          so a benchmark of many short texts loads the model once\n"
                "      --ppl-choices A,B   after the text, report the log-probability of each choice's first\n"
                "                          token: the multiple-choice comparison, one pass per question\n",
                argv0);
    print_param_usage();
    std::printf("\n  With --moe-stream and no --cache-mb, the cache is sized automatically (--cache-mb auto).\n"
                "  Env overrides (flag wins): BMOE_CACHE_MB, BMOE_IO_THREADS, BMOE_PROGRESS, BMOE_OVERLAP, "
                "BMOE_PREFETCH,\n  BMOE_N_EXPERT_USED, BMOE_PREDICT_LOG, BMOE_PREDICT_PREFETCH\n");
}

std::optional<int> parse_args(int argc, char ** argv, CliOptions & o) {
    RunConfig & cfg = o.cfg;
    std::set<std::string> & seen = o.seen;
    // Parameters whose switches are alternatives (--mtp / --ngram): the switch that set each one.
    std::map<std::string, std::string> switch_used;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        // A flag's value, or null when the command line ends first (said, and the run ends with 1).
        auto next = [&](const char * what) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", what);
                return nullptr;
            }
            return argv[++i];
        };
        // Front-end flags first: outputs, modes and sinks, none of which is part of a run's
        // configuration. Everything else is an engine parameter and goes through the table.
        if (a == "-p" || a == "--prompt") {
            const char * v = next("-p");
            if (!v) return 1;
            cfg.prompt = v;
        } else if (a == "--image") {
            const char * v = next("--image");
            if (!v) return 1;
            cfg.images.push_back(v);
        } else if (a == "--progress") {
            o.progress = true;
            seen.insert("progress");
        } else if (a == "--describe-params")
            o.describe_params = true;
        else if (a == "--show-config")
            o.show_config = true;
        // Three commands over one machinery, because they answer three different questions: look at
        // the machine, say what you would do, do it. `--plan` prints the plan and the exact command
        // line that reproduces it, then exits - which is what makes a plan a VALUE that can be
        // pasted, diffed against a hand-tuned run and dropped into a bench cell.
        else if (a == "--auto" || a == "--plan-run")
            o.auto_plan = true;
        else if (a == "--plan" || a == "--plan-only") {
            o.auto_plan = o.plan_explain = o.plan_only = true;
        } else if (a == "--probe") {
            o.auto_plan = o.plan_explain = o.plan_only = true;
            o.probe_io = o.probe_mem = true;
        } else if (a == "--plan-explain")
            o.plan_explain = true;
        else if (a == "--probe-io") {
            o.auto_plan = true;
            o.probe_io = true;
        } else if (a == "--no-probe-io")
            o.probe_io = false;
        else if (a == "--probe-device") {
            const char * v = next("--probe-device");
            if (!v) return 1;
            o.probe_device = v;
        } else if (a == "--no-isolated-probes")
            o.isolated_probes = false;
        else if (a == "--probe-mem") {
            o.auto_plan = true;
            o.probe_mem = true;
        } else if (a == "--session")
            o.session_mode = true;
        else if (a == "--csv") {
            const char * v = next("--csv");
            if (!v) return 1;
            o.csv_path = v;
        } else if (a == "--routing-dir") {
            const char * v = next("--routing-dir");
            if (!v) return 1;
            o.routing_dir = v;
            o.routing_dir_set = true;
        } else if (a == "--route-trace") {
            const char * v = next("--route-trace");
            if (!v) return 1;
            o.route_trace_path = v;
        } else if (a == "--compute-trace") {
            const char * v = next("--compute-trace");
            if (!v) return 1;
            o.compute_trace_path = v;
        } else if (a == "--compute-trace-layers") {
            const char * v = next("--compute-trace-layers");
            if (!v) return 1;
            o.compute_trace_path = v;
            o.compute_trace_layers = true;
        } else if (a == "--io-trace") {
            const char * v = next("--io-trace");
            if (!v) return 1;
            o.io_trace_path = v;
        } else if (a == "--ppl") {
            const char * v = next("--ppl");
            if (!v) return 1;
            o.ppl_path = v;
        } else if (a == "--ppl-skip") {
            const char * v = next("--ppl-skip");
            if (!v) return 1;
            long long n = 0;
            std::string err;
            if (!parse_int_strict(v, 0, RunConfig::tokens_max, n, err)) {
                std::fprintf(stderr, "bmoe: --ppl-skip %s\n", err.c_str());
                return 2;
            }
            o.ppl_skip = (int) n;
        } else if (a == "--ppl-step")
            o.ppl_step = true;
        else if (a == "--ppl-list") {
            const char * v = next("--ppl-list");
            if (!v) return 1;
            o.ppl_list = v;
        } else if (a == "--ppl-choices") {
            const char * v = next("--ppl-choices");
            if (!v) return 1;
            std::string cs = v;
            size_t start = 0;
            while (start <= cs.size()) {
                const size_t comma = cs.find(',', start);
                o.ppl_choices.push_back(
                    cs.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        } else if (a == "-h" || a == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (a == "--version") {
            std::printf("%s\n", bmoe::version());
            return 0;
        } else {
            const char * value = i + 1 < argc ? argv[i + 1] : nullptr;
            const FlagResult r = apply_flag(cfg, a.c_str(), value);
            if (!r.matched) {
                std::fprintf(stderr, "unknown arg: %s\n", a.c_str());
                print_usage(argv[0]);
                return 1;
            }
            if (!r.error.empty()) {
                std::fprintf(stderr, "bmoe: %s\n", r.error.c_str());
                return value || r.via_switch ? 2 : 1;
            }
            if (r.consumed_value) ++i;
            seen.insert(r.param->key);
            // Two switches that are alternatives for one parameter are a contradiction rather than a
            // precedence question — say so instead of silently honouring the last one.
            // dt:cli.switch-exclusive
            if (r.via_switch && r.param->exclusive_switches) {
                auto it = switch_used.find(r.param->key);
                if (it != switch_used.end() && it->second != r.via_switch->flag) {
                    std::fprintf(stderr, "bmoe: %s and %s are alternatives (%s); choose one.\n", it->second.c_str(),
                                 r.via_switch->flag.c_str(), r.param->label.c_str());
                    return 2;
                }
                switch_used[r.param->key] = r.via_switch->flag;
            }
        }
    }
    return std::nullopt;
}

} // namespace bmoe::cli
