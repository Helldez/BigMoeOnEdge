// The parameter table: built from its rows (params_rows_*.cpp), then searched, parsed into a
// RunConfig and spelled back as flags. Its JSON forms are params_json.cpp's.

#include "bmoe/params.h"

#include "params_rows.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

namespace bmoe {

namespace param_rows {

// ── value codecs ────────────────────────────────────────────────────────────────────
// Strict on purpose: the whole string must be the number. A form that sends "4x" must get an error
// back, not a silently truncated 4 — or, worse, the 0 that atoi() makes of "abc".

bool parse_int(const std::string & s, long long lo, long long hi, long long & out, std::string & err) {
    if (s.empty()) {
        err = "expects an integer, got an empty value";
        return false;
    }
    errno = 0;
    char * end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno != 0 || end == s.c_str() || *end != '\0') {
        err = "expects an integer, got '" + s + "'";
        return false;
    }
    if (v < lo || v > hi) {
        err = "value " + s + " does not fit the field";
        return false;
    }
    out = v;
    return true;
}

bool parse_float(const std::string & s, float & out, std::string & err) {
    if (s.empty()) {
        err = "expects a number, got an empty value";
        return false;
    }
    errno = 0;
    char * end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (errno != 0 || end == s.c_str() || *end != '\0' || std::isnan(v)) {
        err = "expects a number, got '" + s + "'";
        return false;
    }
    out = (float) v;
    return true;
}

bool parse_bool(const std::string & s, bool & out, std::string & err) {
    if (s == "true" || s == "1" || s == "on") {
        out = true;
        return true;
    }
    if (s == "false" || s == "0" || s == "off") {
        out = false;
        return true;
    }
    err = "expects true|false, got '" + s + "'";
    return false;
}

// Shortest decimal that reads back as the same float, so get() -> set() is exact and a default of
// 0.95 renders as "0.95", not "0.949999988".
std::string format_float(float v) {
    char buf[32];
    for (int prec = 1; prec <= 9; ++prec) {
        std::snprintf(buf, sizeof(buf), "%.*g", prec, (double) v);
        if (std::strtof(buf, nullptr) == v) break;
    }
    return buf;
}

void bind_int(ParamDesc & d, Field<int> f) {
    d.get = [f](const RunConfig & c) { return std::to_string(at(f, c)); };
    d.set = [f](RunConfig & c, const std::string & s, std::string & err) {
        long long v = 0;
        if (!parse_int(s, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), v, err)) return false;
        f(c) = (int) v;
        return true;
    };
}

void bind_float(ParamDesc & d, Field<float> f) {
    d.get = [f](const RunConfig & c) { return format_float(at(f, c)); };
    d.set = [f](RunConfig & c, const std::string & s, std::string & err) {
        float v = 0.0f;
        if (!parse_float(s, v, err)) return false;
        f(c) = v;
        return true;
    };
}

void bind_bool(ParamDesc & d, Field<bool> f) {
    d.get = [f](const RunConfig & c) { return std::string(at(f, c) ? "true" : "false"); };
    d.set = [f](RunConfig & c, const std::string & s, std::string & err) {
        bool v = false;
        if (!parse_bool(s, v, err)) return false;
        f(c) = v;
        return true;
    };
}

void bind_string(ParamDesc & d, Field<std::string> f) {
    d.get = [f](const RunConfig & c) { return at(f, c); };
    d.set = [f](RunConfig & c, const std::string & s, std::string &) {
        f(c) = s;
        return true;
    };
}

ParamDesc row(const char * key, const char * label, ParamGroup group, ParamLevel level, std::string help) {
    ParamDesc d;
    d.key = key;
    d.label = label;
    d.group = group;
    d.level = level;
    d.form = level == ParamLevel::Basic || (level == ParamLevel::Advanced && param_group_shapes_answer(group));
    d.help = std::move(help);
    d.flag = std::string("--") + key;
    return d;
}

std::string trial_help(const std::string & what) {
    return what + " Set by the plan. Output unchanged.";
}

ParamDesc & bounds(ParamDesc & d, double lo, double hi, const char * unit) {
    d.bounded = true;
    d.min = lo;
    d.max = hi;
    d.unit = unit;
    return d;
}

void guide(ParamDesc & d, const char * more, const char * less, std::vector<std::string> picks) {
    d.more = more;
    d.less = less;
    d.picks = std::move(picks);
}

ParamDesc & at_least(ParamDesc & d, double lo, const char * unit) {
    d.bounded_below = true;
    d.min = lo;
    d.unit = unit;
    return d;
}

ParamDesc & typical(ParamDesc & d, double lo, double hi) {
    d.has_typical = true;
    d.typical_min = lo;
    d.typical_max = hi;
    return d;
}

ParamDesc & special(ParamDesc & d, std::string value, std::string label) {
    d.specials.push_back({std::move(value), std::move(label)});
    return d;
}

} // namespace param_rows

namespace {

// The table in form order: each group of rows is built where it is written (params_rows_*.cpp), and
// the order they are appended in here is the order every front-end shows them in.
std::vector<ParamDesc> build() {
    std::vector<ParamDesc> t;
    param_rows::model_rows(t);
    param_rows::generation_rows(t);
    param_rows::sampling_rows(t);
    param_rows::streaming_rows(t);
    param_rows::cache_rows(t);
    param_rows::memory_rows(t);
    param_rows::prefill_device_rows(t);
    param_rows::decide_rows(t);
    param_rows::prefetch_rows(t);
    param_rows::speculation_rows(t);
    param_rows::lossy_rows(t);
    param_rows::diagnostics_rows(t);
    return t;
}

} // namespace

bool parse_int_strict(const std::string & s, long long lo, long long hi, long long & out, std::string & err) {
    long long v = 0;
    if (!param_rows::parse_int(s, std::numeric_limits<long long>::min(), std::numeric_limits<long long>::max(), v, err))
        return false;
    if (v < lo || v > hi) {
        err = "expects an integer in [" + std::to_string(lo) + ", " + std::to_string(hi) + "], got " + s;
        return false;
    }
    out = v;
    return true;
}

const std::vector<ParamDesc> & params() {
    static const std::vector<ParamDesc> table = build();
    return table;
}

const ParamDesc * find_param(const std::string & key) {
    for (const ParamDesc & d : params())
        if (d.key == key) return &d;
    return nullptr;
}

const char * param_type_name(ParamType t) {
    switch (t) {
    case ParamType::Bool:
        return "bool";
    case ParamType::Int:
        return "int";
    case ParamType::Float:
        return "float";
    case ParamType::Choice:
        return "choice";
    case ParamType::Path:
        return "path";
    case ParamType::Text:
        return "text";
    }
    return "?";
}

const char * param_group_name(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
        return "model";
    case ParamGroup::Companions:
        return "companions";
    case ParamGroup::Generation:
        return "generation";
    case ParamGroup::Devices:
        return "devices";
    case ParamGroup::Sampling:
        return "sampling";
    case ParamGroup::Streaming:
        return "streaming";
    case ParamGroup::Prefill:
        return "prefill";
    case ParamGroup::Cache:
        return "cache";
    case ParamGroup::Memory:
        return "memory";
    case ParamGroup::Prefetch:
        return "prefetch";
    case ParamGroup::Speculation:
        return "speculation";
    case ParamGroup::Lossy:
        return "lossy";
    case ParamGroup::Diagnostics:
        return "diagnostics";
    }
    return "?";
}

const char * param_group_label(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
        return "Model";
    case ParamGroup::Companions:
        return "Images and adapters";
    case ParamGroup::Generation:
        return "Generation";
    case ParamGroup::Devices:
        return "Where it runs";
    case ParamGroup::Sampling:
        return "Sampling";
    case ParamGroup::Streaming:
        return "Expert streaming";
    case ParamGroup::Prefill:
        return "Prefill";
    case ParamGroup::Cache:
        return "Expert cache";
    case ParamGroup::Memory:
        return "Memory and residency";
    case ParamGroup::Prefetch:
        return "Prefetch";
    case ParamGroup::Speculation:
        return "Speculative decoding";
    case ParamGroup::Lossy:
        return "Quality trades";
    case ParamGroup::Diagnostics:
        return "Diagnostics";
    }
    return "?";
}

const char * param_group_help(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
        return "The model file to run. Apps with a model list choose it there.";
    case ParamGroup::Companions:
        return "Files used beside the model: one lets it read images, one changes how it answers.";
    case ParamGroup::Generation:
        return "The answer's length, thinking and the context it reads.";
    case ParamGroup::Devices:
        return "Which parts of this machine read your message and write the answer, and with how many threads.";
    case ParamGroup::Sampling:
        return "Deterministic by default. A temperature above zero turns sampling on.";
    case ParamGroup::Streaming:
        return "How experts are read from storage while the answer is written.";
    case ParamGroup::Prefill:
        return "How a prompt is read: on which device, and how its experts are loaded.";
    case ParamGroup::Cache:
        return "RAM that keeps experts once read, so the next token need not read them again.";
    case ParamGroup::Memory:
        return "Where the non-expert weights live, and which devices hold layers.";
    case ParamGroup::Prefetch:
        return "Reading experts before a token asks for them.";
    case ParamGroup::Speculation:
        return "Guess tokens ahead and check them in one pass. The answer stays the same.";
    case ParamGroup::Lossy:
        return "Faster, but each of these changes the answers.";
    case ParamGroup::Diagnostics:
        return "Tests, probes and baselines. None of them makes it faster.";
    }
    return "";
}

bool param_group_shapes_answer(ParamGroup g) {
    return g == ParamGroup::Companions || g == ParamGroup::Sampling || g == ParamGroup::Lossy;
}

bool param_group_read_only(ParamGroup g) {
    return g == ParamGroup::Model;
}

const char * param_group_part(ParamGroup g) {
    switch (g) {
    case ParamGroup::Devices:
    case ParamGroup::Prefill:
    case ParamGroup::Speculation:
        return "compute";
    case ParamGroup::Cache:
    case ParamGroup::Memory:
        return "memory";
    case ParamGroup::Streaming:
    case ParamGroup::Prefetch:
        return "storage";
    case ParamGroup::Model:
    case ParamGroup::Companions:
    case ParamGroup::Generation:
    case ParamGroup::Sampling:
    case ParamGroup::Lossy:
    case ParamGroup::Diagnostics:
        return "";
    }
    return "";
}

const char * param_group_place(ParamGroup g) {
    switch (g) {
    case ParamGroup::Model:
    case ParamGroup::Companions:
    case ParamGroup::Generation:
    case ParamGroup::Sampling:
    case ParamGroup::Lossy:
        return "answer";
    case ParamGroup::Devices:
    case ParamGroup::Streaming:
    case ParamGroup::Prefill:
    case ParamGroup::Cache:
    case ParamGroup::Memory:
    case ParamGroup::Prefetch:
    case ParamGroup::Speculation:
    case ParamGroup::Diagnostics:
        return "machine";
    }
    return "answer";
}

const char * param_level_name(ParamLevel l) {
    switch (l) {
    case ParamLevel::Basic:
        return "basic";
    case ParamLevel::Advanced:
        return "advanced";
    case ParamLevel::Experimental:
        return "experimental";
    case ParamLevel::Debug:
        return "debug";
    }
    return "?";
}

const char * param_scope_name(ParamScope s) {
    return s == ParamScope::Request ? "request" : "session";
}

FlagResult apply_flag(RunConfig & cfg, const char * arg, const char * value) {
    FlagResult r;
    const std::string a = arg ? arg : "";
    for (const ParamDesc & d : params()) {
        if (!d.flag.empty() && (a == d.flag || (!d.short_flag.empty() && a == d.short_flag))) {
            r.matched = true;
            r.param = &d;
            if (!value) {
                r.error = "missing value for " + a;
                return r;
            }
            r.consumed_value = true;
            std::string err;
            if (!d.set(cfg, value, err)) r.error = a + " " + err;
            return r;
        }
        for (const ParamSwitch & s : d.switches) {
            if (a != s.flag) continue;
            r.matched = true;
            r.param = &d;
            r.via_switch = &s;
            std::string err;
            if (!d.set(cfg, s.value, err)) r.error = a + " " + err; // a table bug, caught by the tests
            return r;
        }
    }
    return r;
}

namespace {

// `d` at value `v` as command-line arguments, appended to `out`. A switch that says exactly this
// value is the shortest spelling, and for a switch-only parameter the only one. Appends nothing for
// a value no flag can express (spec=none after --mtp).
void spell(const ParamDesc & d, const std::string & v, std::vector<std::string> & out) {
    const ParamSwitch * sw = nullptr;
    for (const ParamSwitch & s : d.switches)
        if (!s.deprecated && s.value == v) sw = &s;
    if (sw) {
        out.push_back(sw->flag);
    } else if (!d.flag.empty()) {
        out.push_back(d.flag);
        out.push_back(v);
    }
}

} // namespace

std::vector<std::string> to_args(const RunConfig & cfg) {
    const RunConfig base;
    std::vector<std::string> out;
    for (const ParamDesc & d : params()) {
        const std::string v = d.get(cfg);
        if (v == d.get(base)) continue;
        // A value no flag can express is the default, so it cannot differ from base; the case is
        // unreachable and the tests would catch a new one.
        spell(d, v, out);
    }
    return out;
}

std::string flag_spelling(const std::string & key, const std::string & value) {
    const ParamDesc * d = find_param(key);
    if (!d) return "";
    if (value.empty()) return d->flag;
    std::vector<std::string> args;
    spell(*d, value, args);
    std::string out;
    for (const std::string & a : args)
        out += (out.empty() ? "" : " ") + a;
    return out;
}

namespace {

// One placeholder's text, or empty when `key` is not a parameter (the caller keeps the braces).
std::string name_param(const std::string & key, const std::string & value, bool has_value, ParamNames how) {
    const ParamDesc * d = find_param(key);
    if (!d) return "";
    if (how == ParamNames::Flags) {
        if (has_value) return flag_spelling(key, value);
        if (!d->flag.empty()) return d->flag;
        // A switch-only row (--overlap, --mtp): its first switch is how it is turned on.
        for (const ParamSwitch & s : d->switches)
            if (!s.deprecated) return s.flag;
        return "";
    }
    std::string out = "\"" + d->label + "\"";
    if (!has_value) return out;
    // The value as the form shows it: a choice's label, a special value's meaning, on/off.
    std::string shown = value;
    for (const ParamChoice & c : d->choices)
        if (c.value == value) shown = c.label;
    for (const ParamSpecial & sp : d->specials)
        if (sp.value == value) shown = sp.label;
    if (d->type == ParamType::Bool) shown = value == "true" ? "on" : "off";
    return out + " set to " + shown;
}

} // namespace

std::string name_params(const std::string & message, ParamNames how) {
    std::string out;
    out.reserve(message.size());
    size_t i = 0;
    while (i < message.size()) {
        const size_t open = message.find('{', i);
        if (open == std::string::npos) break;
        const size_t close = message.find('}', open + 1);
        if (close == std::string::npos) break;
        out.append(message, i, open - i);
        const std::string inner = message.substr(open + 1, close - open - 1);
        const size_t eq = inner.find('=');
        const std::string key = inner.substr(0, eq);
        const std::string value = eq == std::string::npos ? "" : inner.substr(eq + 1);
        const std::string named = name_param(key, value, eq != std::string::npos, how);
        if (named.empty()) {
            // Not a placeholder: keep the brace and look again from the next character, so text such
            // as "{{ctx-size}}" or a quoted object still finds a real placeholder inside it.
            out += '{';
            i = open + 1;
            continue;
        }
        out += named;
        i = close + 1;
    }
    out.append(message, i, std::string::npos);
    return out;
}

} // namespace bmoe
