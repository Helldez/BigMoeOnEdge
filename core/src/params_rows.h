// The parameter table's building blocks, shared by the files that write its rows (params_rows_*.cpp)
// and defined in params.cpp. Internal to bmoe_core: a front-end reads the table through bmoe/params.h.
#pragma once

#include "bmoe/params.h"

#include <string>
#include <utility>
#include <vector>

namespace bmoe::param_rows {

// ── value codecs ────────────────────────────────────────────────────────────────────
// Strict on purpose: the whole string must be the number (params.cpp).
bool parse_int(const std::string & s, long long lo, long long hi, long long & out, std::string & err);
bool parse_float(const std::string & s, float & out, std::string & err);
bool parse_bool(const std::string & s, bool & out, std::string & err);
std::string format_float(float v);

// Accessors: one lambda naming the field, from which both directions are built.
template <typename T> using Field = T & (*) (RunConfig &);

template <typename T> T & at(Field<T> f, const RunConfig & c) {
    return f(const_cast<RunConfig &>(c)); // read-only use: get() never writes through it
}

void bind_int(ParamDesc & d, Field<int> f);
void bind_float(ParamDesc & d, Field<float> f);
void bind_bool(ParamDesc & d, Field<bool> f);
void bind_string(ParamDesc & d, Field<std::string> f);

// An enum field shown as its choices' values. `values` is in the enum's declaration order. `aliases`
// are former spellings: still parsed, so a saved setting or a script keeps working, but never listed
// or written back.
template <typename E>
void bind_choice(ParamDesc & d,
                 Field<E> f,
                 std::vector<std::pair<E, ParamChoice>> values,
                 std::vector<std::pair<std::string, E>> aliases = {}) {
    for (const auto & v : values)
        d.choices.push_back(v.second);
    d.get = [f, values](const RunConfig & c) {
        for (const auto & v : values)
            if (v.first == at(f, c)) return v.second.value;
        return std::string();
    };
    d.set = [f, values, aliases](RunConfig & c, const std::string & s, std::string & err) {
        for (const auto & v : values)
            if (v.second.value == s) {
                f(c) = v.first;
                return true;
            }
        for (const auto & a : aliases)
            if (a.first == s) {
                f(c) = a.second;
                return true;
            }
        std::string all;
        for (const auto & v : values)
            all += (all.empty() ? "" : "|") + v.second.value;
        err = "expects " + all + ", got '" + s + "'";
        return false;
    };
}

// ── a row and its ranges ────────────────────────────────────────────────────────────
ParamDesc row(const char * key, const char * label, ParamGroup group, ParamLevel level, std::string help);
// The trial rows time a choice for the plan, which arms them: said once, not on every row.
std::string trial_help(const std::string & what);
// What more and less of it do (on and off, for a switch), and the values a form's menu lists.
void guide(ParamDesc & d, const char * more, const char * less, std::vector<std::string> picks = {});
ParamDesc & bounds(ParamDesc & d, double lo, double hi, const char * unit = "");
// A lower limit only: the upper one is the type's, which a form must not present as a range.
ParamDesc & at_least(ParamDesc & d, double lo, const char * unit = "");
ParamDesc & typical(ParamDesc & d, double lo, double hi);
ParamDesc & special(ParamDesc & d, std::string value, std::string label);

// What a form shows as the usual range of a row. Guidance, not limits: every default sits inside
// (or is one of the row's special values, which the tests check), and where a value was measured
// the range brackets it - read lanes (2 saturate a phone's flash, 4 a PC's), the batch width (512
// to 2048, what the planner picks), route-ahead (2 layers, all speculated experts useful). Rows
// whose right value depends on the model or the machine (the top of the cache ceiling, layers on
// a device, active experts) have none: the plan is their guide.
namespace usual {
constexpr int n_predict_lo = 128, n_predict_hi = 2048;
constexpr int ctx_lo = 2048, ctx_hi = 32768;
constexpr int threads_lo = 4, threads_hi = 8;
constexpr int threads_batch_lo = 4, threads_batch_hi = 16;
constexpr double temp_lo = 0.6, temp_hi = 1.0;
constexpr int top_k_lo = 20, top_k_hi = 100;
constexpr double lora_scale_lo = 0.5, lora_scale_hi = 1.0;
constexpr double top_p_lo = 0.8, top_p_hi = 0.95;
constexpr int io_threads_lo = 2, io_threads_hi = 8;
constexpr int cache_hi_mb = 8192;
constexpr int cache_floor_lo_mb = 1024, cache_floor_hi_mb = 3072;
constexpr int ubatch_lo = 512, ubatch_hi = 2048;
constexpr int ctx_checkpoints_lo = 4, ctx_checkpoints_hi = 32;
constexpr int checkpoint_step_lo = 2048, checkpoint_step_hi = 8192;
constexpr int row_stream_lo_mb = 32, row_stream_hi_mb = 256;
constexpr int prefill_min_tokens_hi = 128;
constexpr int prefill_loaders_lo = 4, prefill_loaders_hi = 8;
constexpr double routed_full_lo = 0.7, routed_full_hi = 0.9;
constexpr int prefetch_lo = 1, prefetch_hi = 2;
constexpr int predict_spec_lo = 1, predict_spec_hi = 4;
constexpr int draft_lo = 2, draft_hi = 4;
constexpr int ngram_min_lo = 2, ngram_min_hi = 4;
constexpr int ngram_max_lo = 8, ngram_max_hi = 16;
constexpr int route_ahead_lo = 1, route_ahead_hi = 2;
} // namespace usual

// ── the rows, one function per section of the table ─────────────────────────────────
// params.cpp appends them in this order, which is the order every form and --describe-params shows.
void model_rows(std::vector<ParamDesc> & t);          // params_rows_model.cpp
void generation_rows(std::vector<ParamDesc> & t);     // params_rows_model.cpp
void sampling_rows(std::vector<ParamDesc> & t);       // params_rows_model.cpp
void streaming_rows(std::vector<ParamDesc> & t);      // params_rows_streaming.cpp
void cache_rows(std::vector<ParamDesc> & t);          // params_rows_streaming.cpp
void memory_rows(std::vector<ParamDesc> & t);         // params_rows_streaming.cpp
void prefill_device_rows(std::vector<ParamDesc> & t); // params_rows_prefill.cpp
void decide_rows(std::vector<ParamDesc> & t);         // params_rows_prefill.cpp
void prefetch_rows(std::vector<ParamDesc> & t);       // params_rows_prefill.cpp
void speculation_rows(std::vector<ParamDesc> & t);    // params_rows_prefill.cpp
void lossy_rows(std::vector<ParamDesc> & t);          // params_rows_lossy.cpp
void diagnostics_rows(std::vector<ParamDesc> & t);    // params_rows_lossy.cpp

} // namespace bmoe::param_rows
