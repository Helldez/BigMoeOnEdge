#include "bmoe/measured_knobs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <utility>
#include <vector>

namespace bmoe {

std::string hardware_fingerprint(const HardwareProfile & hw) {
    // The facts as one canonical string, then hashed: a reader of a stored record has no use for
    // the facts themselves, only for whether they are this machine's.
    std::string facts = "cores=" + std::to_string(hw.n_cores) + ";classes=";
    for (uint32_t c : hw.core_classes)
        facts += std::to_string(c) + ",";
    facts += ";memory=" + std::to_string((unsigned long long) hw.memory_total);
    for (const ComputeDevice & d : hw.devices)
        facts +=
            ";device=" + d.name + "/" + std::to_string((unsigned long long) d.memory_total) + (d.is_cpu ? "/cpu" : "");
    uint64_t h = 1469598103934665603ull; // FNV-1a, 64-bit
    for (unsigned char ch : facts) {
        h ^= ch;
        h *= 1099511628211ull;
    }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long) h);
    return hex;
}

namespace {

constexpr const char * k_header = "bmoe-measured-knobs 1";

std::string ints(const std::vector<int> & v) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i)
        s += (i ? "," : "") + std::to_string(v[i]);
    return s;
}

bool parse_ints(const std::string & s, std::vector<int> & out) {
    out.clear();
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, ',')) {
        char * end = nullptr;
        const long v = std::strtol(part.c_str(), &end, 10);
        if (part.empty() || *end) return false;
        out.push_back((int) v);
    }
    return true;
}

// One side of a decision fixed at load, which a load measures by serving it: the trial field that
// names the decision and the value that names this side, and where the record keeps that side's
// decode rate, its prompt rate and its failed opens, with the names the text format gives them. A
// null member is a figure the decision does not keep: only the sides a prompt is weighed on keep a
// prompt rate, and the experts' copy keeps no failed opens, since a copy that cannot be made leaves
// the load on the file's mapping rather than failing it.
//
// Every place that reads, writes, merges, counts or checks a side's figures walks this table, so a
// new decision is one more group of rows here and its fields in MeasuredKnobs, never a new branch in
// each of them. The groups are in the order a load names its one decision (record_side_rate).
using MK = MeasuredKnobs;
struct LoadSide {
    int KnobTrialConfig::*decision;
    int value;
    double MK::*decode;
    const char * decode_key;
    double MK::*prompt;
    const char * prompt_key;
    double MK::*prompt_at; // the prompt length the prompt rate was measured at, where the side keeps one
    const char * prompt_at_key;
    int MK::*unviable;
    const char * unviable_name;
};
constexpr LoadSide k_load_sides[] = {
    {&KnobTrialConfig::device_tier, 1, &MK::device_cache_tps, "device_cache_tps", &MK::device_cache_prompt_tps,
     "device_cache_prompt_tps", &MK::device_cache_prompt_at, "device_cache_prompt_at", &MK::device_cache_unviable,
     "device_cache"},
    {&KnobTrialConfig::device_tier, 0, &MK::no_device_cache_tps, "no_device_cache_tps", &MK::no_device_cache_prompt_tps,
     "no_device_cache_prompt_tps", &MK::no_device_cache_prompt_at, "no_device_cache_prompt_at",
     &MK::no_device_cache_unviable, "no_device_cache"},
    {&KnobTrialConfig::width_side, 1, &MK::wide_decode_tps, "wide_decode_tps", &MK::wide_prefill_tps,
     "wide_prefill_tps", nullptr, nullptr, &MK::wide_unviable, "wide"},
    {&KnobTrialConfig::width_side, 0, &MK::narrow_decode_tps, "narrow_decode_tps", &MK::narrow_prefill_tps,
     "narrow_prefill_tps", nullptr, nullptr, &MK::narrow_unviable, "narrow"},
    {&KnobTrialConfig::shared_device_side, 1, &MK::shared_device_tps, "shared_device_tps",
     &MK::shared_device_prompt_tps, "shared_device_prompt_tps", nullptr, nullptr, &MK::shared_device_unviable,
     "shared_device"},
    {&KnobTrialConfig::shared_device_side, 0, &MK::no_shared_device_tps, "no_shared_device_tps",
     &MK::no_shared_device_prompt_tps, "no_shared_device_prompt_tps", nullptr, nullptr, &MK::no_shared_device_unviable,
     "no_shared_device"},
    {&KnobTrialConfig::staging_side, 1, &MK::staging_tps, "staging_tps", nullptr, nullptr, nullptr, nullptr, nullptr,
     nullptr},
    {&KnobTrialConfig::staging_side, 0, &MK::no_staging_tps, "no_staging_tps", nullptr, nullptr, nullptr, nullptr,
     nullptr, nullptr},
    {&KnobTrialConfig::spec_side, KnobTrialConfig::spec_side_head, &MK::spec_tps, "spec_tps", &MK::spec_prompt_tps,
     "spec_prompt_tps", &MK::spec_prompt_at, "spec_prompt_at", &MK::spec_unviable, "spec"},
    {&KnobTrialConfig::spec_side, 0, &MK::no_spec_tps, "no_spec_tps", &MK::no_spec_prompt_tps, "no_spec_prompt_tps",
     &MK::no_spec_prompt_at, "no_spec_prompt_at", &MK::no_spec_unviable, "no_spec"},
    {&KnobTrialConfig::spec_side, KnobTrialConfig::spec_side_drafter, &MK::drafter_tps, "drafter_tps",
     &MK::drafter_prompt_tps, "drafter_prompt_tps", &MK::drafter_prompt_at, "drafter_prompt_at", &MK::drafter_unviable,
     "drafter"},
};

// The side `trial` names: the first decision in the table's order that the trial names, and of its
// sides the one with the trial's value, else its side 0 (the decision's "without"). With
// `keeps_unviable`, only decisions that keep failed opens are considered, as a failed open is
// counted against the first of those the trial names. Null when it names none.
const LoadSide * named_side(const KnobTrialConfig & trial, bool keeps_unviable = false) {
    for (const LoadSide & d : k_load_sides) {
        if (trial.*d.decision < 0 || (keeps_unviable && !d.unviable)) continue;
        const LoadSide * fallback = nullptr;
        for (const LoadSide & s : k_load_sides)
            if (s.decision == d.decision) {
                if (s.value == trial.*d.decision) return &s;
                if (s.value == 0) fallback = &s;
            }
        return fallback;
    }
    return nullptr;
}

// `name:count` (or `name`, one) per side, comma-separated. A name this engine does not know is a
// later engine's side: read past, as an unknown key is.
bool parse_unviable(const std::string & s, MeasuredKnobs & r) {
    // A part this engine cannot read (an empty one, a count that is not one) is read past, as an
    // unknown key is: a later engine may write what this one does not know, and the record holds.
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, ',')) {
        const size_t colon = part.find(':');
        const std::string name = part.substr(0, colon);
        int n = 1;
        if (colon != std::string::npos) {
            char * end = nullptr;
            const std::string v = part.substr(colon + 1);
            n = (int) std::strtol(v.c_str(), &end, 10);
            if (v.empty() || *end || n < 1) continue;
        }
        for (const LoadSide & u : k_load_sides)
            if (u.unviable && name == u.unviable_name) r.*u.unviable = n;
    }
    return true;
}

// A rate measured against another narrow width answers another comparison: a new narrow width
// starts the width's record afresh.
// `prefill=<device>:<word>[,<device>:<word>...]`, a word being kept, refused, unconfirmed or
// unconfirmed-<n> (n loads in a row), the device the part before the last colon. A word it cannot read
// (a later engine's) is read past, as an unknown key is, and the record still holds.
bool parse_prefill(const std::string & s, MeasuredKnobs & r) {
    size_t at = 0;
    while (at <= s.size()) {
        size_t end = s.find(',', at);
        if (end == std::string::npos) end = s.size();
        const std::string item = s.substr(at, end - at);
        at = end + 1;
        const size_t c = item.rfind(':');
        if (c == std::string::npos || c == 0) continue;
        const std::string word = item.substr(c + 1);
        MeasuredKnobs::PrefillWord w;
        w.device = item.substr(0, c);
        if (word == "kept") {
            w.verdict = 1;
        } else if (word == "refused") {
            w.verdict = -1;
        } else if (word == "unconfirmed") {
            w.unconfirmed = 1;
        } else if (word.rfind("unconfirmed-", 0) == 0) {
            const std::string n = word.substr(12);
            if (n.empty() || n.size() > 6 || n.find_first_not_of("0123456789") != std::string::npos) continue;
            w.unconfirmed = std::stoi(n);
        } else {
            continue;
        }
        r.set_prefill_word(w);
    }
    return true;
}

// `device_answer=<device>:<word>[,<device>:<word>...]`, a word being confirmed or differs, the device
// the part before the last colon. A word it cannot read is read past, as above.
bool parse_device_answers(const std::string & s, MeasuredKnobs & r) {
    size_t at = 0;
    while (at <= s.size()) {
        size_t end = s.find(',', at);
        if (end == std::string::npos) end = s.size();
        const std::string item = s.substr(at, end - at);
        at = end + 1;
        const size_t c = item.rfind(':');
        if (c == std::string::npos || c == 0) continue;
        const std::string word = item.substr(c + 1);
        r.set_device_answer(item.substr(0, c), word == "confirmed" ? 1 : word == "differs" ? -1 : 0);
    }
    return true;
}

void set_width_narrow(MeasuredKnobs & r, int narrow) {
    if (narrow <= 0 || narrow == r.width_narrow) return;
    r.width_narrow = narrow;
    r.wide_decode_tps = r.narrow_decode_tps = r.wide_prefill_tps = r.narrow_prefill_tps = 0.0;
    r.wide_unviable = r.narrow_unviable = 0;
    r.width_held = -1;
}

} // namespace

std::string format_measured_knobs(const std::vector<MeasuredKnobs> & records) {
    std::string out = std::string(k_header) + "\n";
    char num[32];
    for (const MeasuredKnobs & r : records) {
        out += "hardware=" + r.hardware + " engine=" + r.engine;
        out += " threads=" + std::to_string(r.threads);
        if (!r.threads_tried.empty()) out += " threads_tried=" + ints(r.threads_tried);
        std::snprintf(num, sizeof(num), "%.4f", r.threads_gain);
        out += std::string(" threads_gain=") + num;
        out += " overlap=" + std::to_string(r.overlap);
        out += " overlap_incumbent=" + std::to_string(r.overlap_incumbent);
        std::snprintf(num, sizeof(num), "%.4f", r.overlap_gain);
        out += std::string(" overlap_gain=") + num;
        out += " rounds=" + std::to_string(r.rounds);
        // Each side of a decision fixed at load, its decode and prompt rates, written only once
        // measured: a key that is missing reads as not measured, and an older engine reads past one it
        // does not know.
        for (const LoadSide & d : k_load_sides) {
            const std::pair<const char *, double> rates[] = {
                {d.decode_key, r.*d.decode},
                {d.prompt_key, d.prompt ? r.*d.prompt : 0.0},
                {d.prompt_at_key, d.prompt_at && d.prompt && r.*d.prompt > 0.0 ? r.*d.prompt_at : 0.0}};
            for (const auto & kv : rates)
                if (kv.second > 0.0) {
                    std::snprintf(num, sizeof(num), "%.3f", kv.second);
                    out += std::string(" ") + kv.first + "=" + num;
                }
        }
        out += " width_narrow=" + std::to_string(r.width_narrow);
        const std::pair<const char *, double> usage[] = {{"usage_gen_tokens", r.usage_gen_tokens},
                                                         {"usage_long_prompt_tokens", r.usage_long_prompt_tokens}};
        for (const auto & kv : usage) {
            std::snprintf(num, sizeof(num), "%.3f", kv.second);
            out += std::string(" ") + kv.first + "=" + num;
        }
        out += " usage_requests=" + std::to_string(r.usage_requests);
        out += " width_held=" + std::to_string(r.width_held);
        // The last warm of a device expert cache: later keys still, written once a load warmed one.
        if (r.warm_experts > 0) {
            out += " warm_experts=" + std::to_string(r.warm_experts);
            std::snprintf(num, sizeof(num), "%.3f", r.warm_s);
            out += std::string(" warm_s=") + num;
        }
        // What each draft accepted, beside the draft sides' rates: written once a side is measured.
        if (r.spec_tps > 0.0 || r.no_spec_tps > 0.0 || r.drafter_tps > 0.0) {
            std::snprintf(num, sizeof(num), "%.4f", r.spec_accept);
            out += std::string(" spec_accept=") + num;
            out += " spec_draft=" + std::to_string(r.spec_draft);
            std::snprintf(num, sizeof(num), "%.4f", r.drafter_accept);
            out += std::string(" drafter_accept=") + num;
            out += " drafter_draft=" + std::to_string(r.drafter_draft);
        }
        // What a draft's context and the pool took on the device: later keys, written once measured.
        if (r.head_context_mb > 0.0 || r.drafter_context_mb > 0.0) {
            std::snprintf(num, sizeof(num), "%.2f", r.head_context_mb);
            out += std::string(" head_context_mb=") + num;
            std::snprintf(num, sizeof(num), "%.2f", r.drafter_context_mb);
            out += std::string(" drafter_context_mb=") + num;
        }
        if (r.device_pool_residue_mb >= 0.0) {
            std::snprintf(num, sizeof(num), "%.2f", r.device_pool_residue_mb);
            out += std::string(" device_pool_residue_mb=") + num;
        }
        if (r.device_failed_width > 0) out += " device_failed_width=" + std::to_string(r.device_failed_width);
        // The draft model's pass by its home: later keys, written once one is measured.
        if (r.drafter_pass_device_s > 0.0 || r.drafter_pass_host_s > 0.0) {
            std::snprintf(num, sizeof(num), "%.6f", r.drafter_pass_device_s);
            out += std::string(" drafter_pass_device_s=") + num;
            out += " drafter_pass_device_draft=" + std::to_string(r.drafter_pass_device_draft);
            std::snprintf(num, sizeof(num), "%.6f", r.drafter_pass_host_s);
            out += std::string(" drafter_pass_host_s=") + num;
            out += " drafter_pass_host_draft=" + std::to_string(r.drafter_pass_host_draft);
        }
        // The decode's own cost: later keys of the same format, which an older engine reads past.
        std::snprintf(num, sizeof(num), "%.6f", r.decode_compute_s);
        out += std::string(" decode_compute_s=") + num;
        out += " decode_threads=" + std::to_string(r.decode_threads);
        std::snprintf(num, sizeof(num), "%.4f", r.decode_hit);
        out += std::string(" decode_hit=") + num;
        std::snprintf(num, sizeof(num), "%.1f", r.decode_cache_mib);
        out += std::string(" decode_cache_mib=") + num;
        out += " decode_gpu_layers=" + std::to_string(r.decode_gpu_layers);
        out += " decode_device_cache_mb=" + std::to_string(r.decode_device_cache_mb);
        // The request mix: later keys again, read past by an older engine and missing as not recorded.
        out += " mix_requests=" + std::to_string(r.mix_requests);
        const std::pair<const char *, double> mix[] = {{"mix_gen_tokens", r.mix_gen_tokens},
                                                       {"mix_wide_prompt_tokens", r.mix_wide_prompt_tokens},
                                                       {"host_prefill_tps", r.host_prefill_tps}};
        for (const auto & kv : mix) {
            std::snprintf(num, sizeof(num), "%.3f", kv.second);
            out += std::string(" ") + kv.first + "=" + num;
        }
        // Failed opens: written only when there is one, so a record without any reads as it always
        // did; an older engine reads past the key.
        std::string unviable;
        for (const LoadSide & u : k_load_sides)
            if (u.unviable && r.*u.unviable > 0)
                unviable +=
                    (unviable.empty() ? "" : ",") + std::string(u.unviable_name) + ":" + std::to_string(r.*u.unviable);
        if (!unviable.empty()) out += " unviable=" + unviable;
        // What the shared device reported free when it failed: beside its count, once there is one.
        if (r.shared_device_unviable_free_mib > 0)
            out += " shared_device_unviable_free_mib=" + std::to_string(r.shared_device_unviable_free_mib);
        // Each prefill device's word, likewise only when there is one.
        std::string words;
        for (const MeasuredKnobs::PrefillWord & w : r.prefill) {
            const std::string word = w.verdict > 0       ? "kept"
                                     : w.verdict < 0     ? "refused"
                                     : w.unconfirmed > 1 ? "unconfirmed-" + std::to_string(w.unconfirmed)
                                                         : "unconfirmed";
            words += (words.empty() ? "" : ",") + w.device + ":" + word;
        }
        if (!words.empty()) out += " prefill=" + words;
        // Each device's answer word, likewise.
        std::string answers;
        for (const MeasuredKnobs::AnswerWord & w : r.device_answers)
            answers += (answers.empty() ? "" : ",") + w.device + ":" + (w.verdict > 0 ? "confirmed" : "differs");
        if (!answers.empty()) out += " device_answer=" + answers;
        out += "\n";
    }
    return out;
}

bool parse_measured_knobs(const std::string & text, std::vector<MeasuredKnobs> & out, std::string & error) {
    out.clear();
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != k_header) {
        error = "not a measured-knobs record (no '" + std::string(k_header) + "' header)";
        return false;
    }
    int n = 1;
    while (std::getline(in, line)) {
        ++n;
        if (line.empty()) continue;
        MeasuredKnobs r;
        std::istringstream fields(line);
        std::string kv;
        while (fields >> kv) {
            const size_t eq = kv.find('=');
            if (eq == std::string::npos) {
                error = "line " + std::to_string(n) + ": '" + kv + "' is not key=value";
                return false;
            }
            const std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
            auto as_int = [&v](int & dst) {
                char * end = nullptr;
                dst = (int) std::strtol(v.c_str(), &end, 10);
                return !v.empty() && !*end;
            };
            auto as_double = [&v](double & dst) {
                char * end = nullptr;
                dst = std::strtod(v.c_str(), &end);
                return !v.empty() && !*end;
            };
            auto as_u64 = [&v](uint64_t & dst) {
                char * end = nullptr;
                dst = (uint64_t) std::strtoull(v.c_str(), &end, 10);
                return !v.empty() && v[0] != '-' && !*end;
            };
            bool ok = true;
            bool side_key = false;
            for (const LoadSide & d : k_load_sides)
                if (k == d.decode_key || (d.prompt && k == d.prompt_key) || (d.prompt_at && k == d.prompt_at_key)) {
                    ok = as_double(k == d.decode_key ? r.*d.decode : k == d.prompt_key ? r.*d.prompt : r.*d.prompt_at);
                    side_key = true;
                }
            if (side_key)
                ; // a side's rate, read above
            else if (k == "hardware")
                r.hardware = v;
            else if (k == "engine")
                r.engine = v;
            else if (k == "threads")
                ok = as_int(r.threads);
            else if (k == "threads_tried")
                ok = parse_ints(v, r.threads_tried);
            else if (k == "threads_gain")
                ok = as_double(r.threads_gain);
            else if (k == "overlap")
                ok = as_int(r.overlap);
            else if (k == "overlap_incumbent")
                ok = as_int(r.overlap_incumbent);
            else if (k == "overlap_gain")
                ok = as_double(r.overlap_gain);
            else if (k == "rounds")
                ok = as_int(r.rounds);
            else if (k == "warm_experts")
                ok = as_int(r.warm_experts);
            else if (k == "warm_s")
                ok = as_double(r.warm_s);
            else if (k == "spec_accept")
                ok = as_double(r.spec_accept);
            else if (k == "drafter_accept")
                ok = as_double(r.drafter_accept);
            else if (k == "spec_draft")
                ok = as_int(r.spec_draft);
            else if (k == "drafter_draft")
                ok = as_int(r.drafter_draft);
            else if (k == "head_context_mb")
                ok = as_double(r.head_context_mb);
            else if (k == "drafter_context_mb")
                ok = as_double(r.drafter_context_mb);
            else if (k == "device_pool_residue_mb")
                ok = as_double(r.device_pool_residue_mb);
            else if (k == "device_failed_width")
                ok = as_int(r.device_failed_width);
            else if (k == "drafter_pass_device_s")
                ok = as_double(r.drafter_pass_device_s);
            else if (k == "drafter_pass_device_draft")
                ok = as_int(r.drafter_pass_device_draft);
            else if (k == "drafter_pass_host_s")
                ok = as_double(r.drafter_pass_host_s);
            else if (k == "drafter_pass_host_draft")
                ok = as_int(r.drafter_pass_host_draft);
            else if (k == "width_narrow")
                ok = as_int(r.width_narrow);
            else if (k == "usage_gen_tokens")
                ok = as_double(r.usage_gen_tokens);
            else if (k == "usage_long_prompt_tokens")
                ok = as_double(r.usage_long_prompt_tokens);
            else if (k == "usage_requests")
                ok = as_int(r.usage_requests);
            else if (k == "width_held")
                ok = as_int(r.width_held);
            else if (k == "decode_compute_s")
                ok = as_double(r.decode_compute_s);
            else if (k == "decode_threads")
                ok = as_int(r.decode_threads);
            else if (k == "decode_hit")
                ok = as_double(r.decode_hit);
            else if (k == "decode_cache_mib")
                ok = as_double(r.decode_cache_mib);
            else if (k == "decode_gpu_layers")
                ok = as_int(r.decode_gpu_layers);
            else if (k == "decode_device_cache_mb")
                ok = as_int(r.decode_device_cache_mb);
            else if (k == "mix_requests")
                ok = as_int(r.mix_requests);
            else if (k == "mix_gen_tokens")
                ok = as_double(r.mix_gen_tokens);
            else if (k == "mix_wide_prompt_tokens")
                ok = as_double(r.mix_wide_prompt_tokens);
            else if (k == "host_prefill_tps")
                ok = as_double(r.host_prefill_tps);
            else if (k == "unviable")
                ok = parse_unviable(v, r);
            else if (k == "shared_device_unviable_free_mib")
                ok = as_u64(r.shared_device_unviable_free_mib);
            else if (k == "prefill")
                ok = parse_prefill(v, r);
            else if (k == "device_answer")
                ok = parse_device_answers(v, r);
            // An unknown key is a later engine's addition: read past it, the record still holds.
            if (!ok) {
                error = "line " + std::to_string(n) + ": bad value for " + k;
                return false;
            }
        }
        if (r.hardware.empty() || r.engine.empty()) {
            error = "line " + std::to_string(n) + ": a record names its machine and engine";
            return false;
        }
        bool sides_in_range = true;
        for (const LoadSide & d : k_load_sides)
            sides_in_range = sides_in_range && r.*d.decode >= 0.0 && (!d.prompt || r.*d.prompt >= 0.0) &&
                             (!d.prompt_at || r.*d.prompt_at >= 0.0);
        if (!sides_in_range || r.overlap < -1 || r.overlap > 1 || r.overlap_incumbent < -1 || r.overlap_incumbent > 1 ||
            r.threads < 0 || r.width_narrow < 0 || !(r.usage_gen_tokens >= 0.0) ||
            !(r.usage_long_prompt_tokens >= 0.0) || r.usage_requests < 0 || r.width_held < -1 || r.width_held > 1 ||
            !(r.decode_compute_s >= 0.0) || r.decode_threads < 0 || !(r.decode_hit >= -1.0 && r.decode_hit <= 1.0) ||
            !(r.decode_cache_mib >= 0.0) || r.decode_gpu_layers < -1 || r.decode_device_cache_mb < 0 ||
            r.mix_requests < 0 || !(r.mix_gen_tokens >= 0.0) || !(r.mix_wide_prompt_tokens >= 0.0) ||
            !(r.host_prefill_tps >= 0.0) || r.warm_experts < 0 || !(r.warm_s >= 0.0) ||
            !(r.spec_accept >= 0.0 && r.spec_accept <= 1.0) || !(r.drafter_accept >= 0.0 && r.drafter_accept <= 1.0) ||
            r.spec_draft < 0 || r.spec_draft > SpecConfig::draft_max_limit || r.drafter_draft < 0 ||
            r.drafter_draft > SpecConfig::draft_max_limit || !(r.drafter_pass_device_s >= 0.0) ||
            !(r.drafter_pass_host_s >= 0.0) || !(r.head_context_mb >= 0.0) || !(r.drafter_context_mb >= 0.0) ||
            !(r.device_pool_residue_mb >= -1.0) || r.device_failed_width < 0 || r.drafter_pass_device_draft < 0 ||
            r.drafter_pass_device_draft > SpecConfig::draft_max_limit || r.drafter_pass_host_draft < 0 ||
            r.drafter_pass_host_draft > SpecConfig::draft_max_limit) {
            error = "line " + std::to_string(n) + ": a value out of range";
            return false;
        }
        out.push_back(std::move(r));
    }
    return true;
}

int MeasuredKnobs::verdicts() const {
    int n = (threads > 0) + (overlap >= 0) + usage_requests + (width_held >= 0) + (decode_compute_s > 0.0) +
            (decode_hit >= 0.0) + mix_requests + (host_prefill_tps > 0.0) + (warm_experts > 0) +
            (drafter_pass_device_s > 0.0) + (drafter_pass_host_s > 0.0) + (head_context_mb > 0.0) +
            (drafter_context_mb > 0.0) + (device_pool_residue_mb >= 0.0) + (device_failed_width > 0) +
            (int) prefill.size() + (int) device_answers.size();
    for (const LoadSide & d : k_load_sides)
        n += (this->*d.decode > 0.0) + (d.prompt && this->*d.prompt > 0.0) + (d.unviable && this->*d.unviable > 0);
    return n;
}

void keep_measured_knobs(std::vector<MeasuredKnobs> & records, const MeasuredKnobs & rec) {
    // A plan reads only the record of its own engine, so the same machine's records from another engine
    // are never read again: they go, or every upgrade leaves one more line behind (#759).
    records.erase(
        std::remove_if(records.begin(), records.end(),
                       [&](const MeasuredKnobs & r) { return r.hardware == rec.hardware && r.engine != rec.engine; }),
        records.end());
    for (MeasuredKnobs & r : records)
        if (r.hardware == rec.hardware && r.engine == rec.engine) {
            if (rec.threads > 0) {
                r.threads = rec.threads;
                r.threads_tried = rec.threads_tried;
                r.threads_gain = rec.threads_gain;
            }
            if (rec.overlap >= 0) {
                r.overlap = rec.overlap;
                r.overlap_incumbent = rec.overlap_incumbent;
                r.overlap_gain = rec.overlap_gain;
            }
            if (rec.threads > 0 || rec.overlap >= 0) r.rounds = rec.rounds;
            // A different narrow width is a different comparison: what was measured against the old
            // one no longer answers it.
            set_width_narrow(r, rec.width_narrow);
            // Each side's figures, each replaced by the one a load handed on. A failed-open count only
            // grows from what a load handed on (a failed open starts from the kept count and adds its
            // own), and is cleared only by a rate measured since: a record handed on carries the side's
            // earlier rate too, which says nothing about the failure after it.
            for (const LoadSide & d : k_load_sides) {
                if (d.unviable)
                    r.*d.unviable = rec.*d.decode > 0.0 && rec.*d.decode != r.*d.decode
                                        ? 0
                                        : std::max(r.*d.unviable, rec.*d.unviable);
                if (rec.*d.decode > 0.0) r.*d.decode = rec.*d.decode;
                // A prompt rate goes with the length it was measured at: both handed on together, so a
                // rate kept from an earlier load never reads as measured at a later one's length.
                if (d.prompt && rec.*d.prompt > 0.0) {
                    r.*d.prompt = rec.*d.prompt;
                    if (d.prompt_at) r.*d.prompt_at = rec.*d.prompt_at;
                }
            }
            // The room the device reported goes with the failure it was reported at: the latest one
            // handed on, and nothing once the failure is cleared.
            if (rec.shared_device_unviable > 0 && rec.shared_device_unviable_free_mib > 0)
                r.shared_device_unviable_free_mib = rec.shared_device_unviable_free_mib;
            if (r.shared_device_unviable == 0) r.shared_device_unviable_free_mib = 0;
            if (rec.warm_experts > 0) {
                r.warm_experts = rec.warm_experts;
                r.warm_s = rec.warm_s;
            }
            if (rec.spec_draft > 0) {
                r.spec_accept = rec.spec_accept;
                r.spec_draft = rec.spec_draft;
            }
            if (rec.drafter_draft > 0) {
                r.drafter_accept = rec.drafter_accept;
                r.drafter_draft = rec.drafter_draft;
            }
            if (rec.head_context_mb > 0.0) r.head_context_mb = rec.head_context_mb;
            if (rec.drafter_context_mb > 0.0) r.drafter_context_mb = rec.drafter_context_mb;
            // The most a load found kept: a load whose first context ran fewer decodes grows the pool less,
            // and the margin is for the run that grows it most.
            if (rec.device_pool_residue_mb >= 0.0)
                r.device_pool_residue_mb = std::max(r.device_pool_residue_mb, rec.device_pool_residue_mb);
            // The narrowest width a backend failed at: a failure is never forgotten by a load that did not
            // fail, which ran narrower because of it.
            if (rec.device_failed_width > 0)
                r.device_failed_width = r.device_failed_width > 0
                                            ? std::min(r.device_failed_width, rec.device_failed_width)
                                            : rec.device_failed_width;
            if (rec.drafter_pass_device_s > 0.0) {
                r.drafter_pass_device_s = rec.drafter_pass_device_s;
                r.drafter_pass_device_draft = rec.drafter_pass_device_draft;
            }
            if (rec.drafter_pass_host_s > 0.0) {
                r.drafter_pass_host_s = rec.drafter_pass_host_s;
                r.drafter_pass_host_draft = rec.drafter_pass_host_draft;
            }
            if (rec.width_held >= 0) r.width_held = rec.width_held;
            if (rec.usage_requests > 0) {
                r.usage_requests = rec.usage_requests;
                r.usage_gen_tokens = rec.usage_gen_tokens;
                r.usage_long_prompt_tokens = rec.usage_long_prompt_tokens;
            }
            // The decode's cost is one measurement of one configuration: the latest replaces it whole,
            // so a figure is never paired with the thread count or the cache of another load.
            if (rec.decode_compute_s > 0.0 || rec.decode_hit >= 0.0) {
                r.decode_compute_s = rec.decode_compute_s;
                r.decode_threads = rec.decode_threads;
                r.decode_hit = rec.decode_hit;
                r.decode_cache_mib = rec.decode_cache_mib;
                r.decode_gpu_layers = rec.decode_gpu_layers;
                r.decode_device_cache_mb = rec.decode_device_cache_mb;
            }
            // The mix is the latest load's that served a request, whole: a front-end hands on a load's
            // record each time it grows, so the figures are already that load's running means, and
            // adding them to the stored ones would count the same requests again. The host's prefill
            // rate is kept from an earlier load where this one ran every long prompt on a device.
            if (rec.mix_requests > 0) {
                r.mix_requests = rec.mix_requests;
                r.mix_gen_tokens = rec.mix_gen_tokens;
                r.mix_wide_prompt_tokens = rec.mix_wide_prompt_tokens;
            }
            if (rec.host_prefill_tps > 0.0) r.host_prefill_tps = rec.host_prefill_tps;
            // Each device's word is the latest load's: an armed load says unconfirmed, and the session
            // that opened says what came of it. A session that could not open the device (verdict 0, no
            // count) is one more load that did not keep it: the count the front-end wrote stands, or
            // starts at one where none did.
            for (const MeasuredKnobs::PrefillWord & w : rec.prefill) {
                MeasuredKnobs::PrefillWord merged = w;
                if (w.verdict == 0 && w.unconfirmed == 0) {
                    const MeasuredKnobs::PrefillWord * had = r.prefill_word(w.device);
                    merged.unconfirmed = had && had->verdict == 0 ? std::max(had->unconfirmed, 1) : 1;
                }
                if (merged.verdict != 0) merged.unconfirmed = 0;
                r.set_prefill_word(merged);
            }
            // A device's answer word is the latest comparison's; a load that compared nothing carries
            // none and leaves what was kept.
            for (const MeasuredKnobs::AnswerWord & w : rec.device_answers)
                r.set_device_answer(w.device, w.verdict);
            return;
        }
    records.push_back(rec);
}

void record_side_rate(const KnobTrialConfig & trial, double tokens_per_second, MeasuredKnobs & rec, bool drafted) {
    if (!(tokens_per_second > 0.0)) return;
    if (drafted && trial.spec_side < 0) return;
    const LoadSide * side = named_side(trial);
    if (!side) return;
    // A rate measured against another narrow width starts the width's record afresh.
    if (side->decision == &KnobTrialConfig::width_side) set_width_narrow(rec, trial.width_narrow);
    rec.*side->decode = tokens_per_second;
    // A rate measured clears the side's failed opens, and the room a failed device reported with them.
    if (side->unviable) rec.*side->unviable = 0;
    if (side->unviable == &MK::shared_device_unviable) rec.shared_device_unviable_free_mib = 0;
}

void record_prompt_rate(const KnobTrialConfig & served, double prompt_tps, double prompt_at, MeasuredKnobs & rec) {
    if (!(prompt_tps > 0.0)) return;
    for (const LoadSide & s : k_load_sides)
        if (s.prompt && served.*s.decision >= 0 && served.*s.decision == s.value) {
            rec.*s.prompt = prompt_tps;
            if (s.prompt_at) rec.*s.prompt_at = prompt_at > 0.0 ? prompt_at : 0.0;
        }
}

void record_side_accept(const KnobTrialConfig & trial, double accepted_share, int draft, MeasuredKnobs & rec) {
    if (draft <= 0 || !(accepted_share >= 0.0 && accepted_share <= 1.0)) return;
    if (trial.spec_side == KnobTrialConfig::spec_side_head) {
        rec.spec_accept = accepted_share;
        rec.spec_draft = draft;
    } else if (trial.spec_side == KnobTrialConfig::spec_side_drafter) {
        rec.drafter_accept = accepted_share;
        rec.drafter_draft = draft;
    }
}

void record_drafter_pass(bool on_devices, int draft, double seconds, MeasuredKnobs & rec) {
    if (draft <= 0 || !(seconds > 0.0)) return;
    (on_devices ? rec.drafter_pass_device_s : rec.drafter_pass_host_s) = seconds;
    (on_devices ? rec.drafter_pass_device_draft : rec.drafter_pass_host_draft) = draft;
}

double drafter_pass(const MeasuredKnobs & rec, bool on_devices, int draft) {
    const double s = on_devices ? rec.drafter_pass_device_s : rec.drafter_pass_host_s;
    const int at = on_devices ? rec.drafter_pass_device_draft : rec.drafter_pass_host_draft;
    return s > 0.0 && at == draft ? s : 0.0;
}

int * unviable_count(const KnobTrialConfig & trial, MeasuredKnobs & rec) {
    const LoadSide * side = named_side(trial, true);
    return side ? &(rec.*side->unviable) : nullptr;
}

bool names_side(const KnobTrialConfig & trial) {
    return named_side(trial) != nullptr;
}

void record_side_unviable(const KnobTrialConfig & trial, MeasuredKnobs & rec) {
    const LoadSide * side = named_side(trial, true);
    if (!side) return;
    if (side->decision == &KnobTrialConfig::width_side) set_width_narrow(rec, trial.width_narrow);
    ++(rec.*side->unviable);
}

const MeasuredKnobs * find_measured_knobs(const std::vector<MeasuredKnobs> & records,
                                          const std::string & hardware,
                                          const std::string & engine) {
    for (const MeasuredKnobs & r : records)
        if (r.hardware == hardware && r.engine == engine) return &r;
    return nullptr;
}

} // namespace bmoe
