// The engine's environment overrides: the only place in the project an engine setting is read from
// the environment (AGENTS.md, hard rule 3), so the engine stays env-free. The flag always wins.
#include "cli.h"

#include "bmoe/params.h"

#include <cstdio>
#include <cstdlib>

namespace bmoe::cli {

namespace {

// A front-end switch (`front_end`) is not a parameter and is set here directly; it is keyed in
// `seen` like one, so its flag wins the same way.
struct EnvOverride {
    const char * var;
    const char * key;
    bool CliOptions::*front_end = nullptr;
};
const EnvOverride k_env_overrides[] = {
    {"BMOE_CACHE_MB", "cache-mb"},
    {"BMOE_IO_THREADS", "io-threads"},
    {"BMOE_OVERLAP", "overlap"},
    {"BMOE_PREFETCH", "prefetch"},
    {"BMOE_N_EXPERT_USED", "n-expert-used"},
    {"BMOE_PREDICT_LOG", "predict-log"},
    {"BMOE_PREDICT_PREFETCH", "predict-prefetch"},
    {"BMOE_PROGRESS", "progress", &CliOptions::progress},
};

} // namespace

// Flag wins: an override applies only when the parameter was not typed. Asking whether it was
// typed, not whether its value still equals the default, is what makes an explicit --cache-mb 0
// (cache off) or --io-threads 4 stick. An unset or empty variable leaves the field alone.
EnvOverrides apply_env_overrides(CliOptions & o) {
    EnvOverrides env;
    for (const EnvOverride & e : k_env_overrides) {
        const char * v = std::getenv(e.var);
        if (v) env.defined.insert(e.key);
        if (v && *v) env.pinned.push_back(e.key);
        // dt:cli.env
        if (o.seen.count(e.key) || !v || !*v) continue;
        if (e.front_end) {
            o.*e.front_end = std::atoi(v) != 0; // the reading these switches always had: non-zero is on
            continue;
        }
        const ParamDesc * d = find_param(e.key);
        // Booleans keep the reading these variables always had: any non-zero integer is on.
        const std::string val = d->type == ParamType::Bool ? (std::atoi(v) != 0 ? "true" : "false") : v;
        std::string err;
        if (!d->set(o.cfg, val, err)) std::fprintf(stderr, "warning: ignoring %s: %s\n", e.var, err.c_str());
    }
    return env;
}

} // namespace bmoe::cli
