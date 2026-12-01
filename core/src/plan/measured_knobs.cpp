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

// The sides a record counts failed opens of, by the name the text format gives them.
struct UnviableSide {
    const char * name;
    int MeasuredKnobs::*count;
};
constexpr UnviableSide k_unviable_sides[] = {{"device_cache", &MeasuredKnobs::device_cache_unviable},
                                             {"no_device_cache", &MeasuredKnobs::no_device_cache_unviable},
                                             {"wide", &MeasuredKnobs::wide_unviable},
                                             {"narrow", &MeasuredKnobs::narrow_unviable},
                                             {"shared_device", &MeasuredKnobs::shared_device_unviable},
                                             {"no_shared_device", &MeasuredKnobs::no_shared_device_unviable},
                                             {"spec", &MeasuredKnobs::spec_unviable},
                                             {"no_spec", &MeasuredKnobs::no_spec_unviable},
                                             {"drafter", &MeasuredKnobs::drafter_unviable}};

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
        for (const UnviableSide & u : k_unviable_sides)
            if (name == u.name) r.*u.count = n;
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
        std::snprintf(num, sizeof(num), "%.3f", r.device_cache_tps);
        out += std::string(" device_cache_tps=") + num;
        std::snprintf(num, sizeof(num), "%.3f", r.no_device_cache_tps);
        out += std::string(" no_device_cache_tps=") + num;
        out += " width_narrow=" + std::to_string(r.width_narrow);
        const std::pair<const char *, double> rates[] = {
            {"wide_decode_tps", r.wide_decode_tps},   {"narrow_decode_tps", r.narrow_decode_tps},
            {"wide_prefill_tps", r.wide_prefill_tps}, {"narrow_prefill_tps", r.narrow_prefill_tps},
            {"usage_gen_tokens", r.usage_gen_tokens}, {"usage_long_prompt_tokens", r.usage_long_prompt_tokens}};
        for (const auto & kv : rates) {
            std::snprintf(num, sizeof(num), "%.3f", kv.second);
            out += std::string(" ") + kv.first + "=" + num;
        }
        out += " usage_requests=" + std::to_string(r.usage_requests);
        out += " width_held=" + std::to_string(r.width_held);
        // The shared-memory device: later keys, written only once a side is measured so a record
        // without them reads as it always did; an older engine reads past them.
        if (r.shared_device_tps > 0.0 || r.no_shared_device_tps > 0.0) {
            std::snprintf(num, sizeof(num), "%.3f", r.shared_device_tps);
            out += std::string(" shared_device_tps=") + num;
            std::snprintf(num, sizeof(num), "%.3f", r.no_shared_device_tps);
            out += std::string(" no_shared_device_tps=") + num;
        }
        // Their prompt rates: later keys still, written once a load timed one.
        if (r.shared_device_prompt_tps > 0.0 || r.no_shared_device_prompt_tps > 0.0) {
            std::snprintf(num, sizeof(num), "%.3f", r.shared_device_prompt_tps);
            out += std::string(" shared_device_prompt_tps=") + num;
            std::snprintf(num, sizeof(num), "%.3f", r.no_shared_device_prompt_tps);
            out += std::string(" no_shared_device_prompt_tps=") + num;
        }
        // The last warm of a device expert cache: later keys still, written once a load warmed one.
        if (r.warm_experts > 0) {
            out += " warm_experts=" + std::to_string(r.warm_experts);
            std::snprintf(num, sizeof(num), "%.3f", r.warm_s);
            out += std::string(" warm_s=") + num;
        }
        // The model's own draft head: later keys still, written once a side is measured.
        if (r.spec_tps > 0.0 || r.no_spec_tps > 0.0 || r.drafter_tps > 0.0) {
            std::snprintf(num, sizeof(num), "%.3f", r.spec_tps);
            out += std::string(" spec_tps=") + num;
            std::snprintf(num, sizeof(num), "%.3f", r.no_spec_tps);
            out += std::string(" no_spec_tps=") + num;
            std::snprintf(num, sizeof(num), "%.3f", r.drafter_tps);
            out += std::string(" drafter_tps=") + num;
            std::snprintf(num, sizeof(num), "%.4f", r.spec_accept);
            out += std::string(" spec_accept=") + num;
            out += " spec_draft=" + std::to_string(r.spec_draft);
            std::snprintf(num, sizeof(num), "%.4f", r.drafter_accept);
            out += std::string(" drafter_accept=") + num;
            out += " drafter_draft=" + std::to_string(r.drafter_draft);
        }
        // The device tier's prompt rates: later keys, written once a load served a prompt on a side.
        if (r.device_cache_prompt_tps > 0.0 || r.no_device_cache_prompt_tps > 0.0) {
            std::snprintf(num, sizeof(num), "%.3f", r.device_cache_prompt_tps);
            out += std::string(" device_cache_prompt_tps=") + num;
            std::snprintf(num, sizeof(num), "%.3f", r.no_device_cache_prompt_tps);
            out += std::string(" no_device_cache_prompt_tps=") + num;
        }
        // The experts' copy's two sides: later keys still, written once a load timed one.
        if (r.staging_tps > 0.0 || r.no_staging_tps > 0.0) {
            std::snprintf(num, sizeof(num), "%.3f", r.staging_tps);
            out += std::string(" staging_tps=") + num;
            std::snprintf(num, sizeof(num), "%.3f", r.no_staging_tps);
            out += std::string(" no_staging_tps=") + num;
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
        for (const UnviableSide & u : k_unviable_sides)
            if (r.*u.count > 0)
                unviable += (unviable.empty() ? "" : ",") + std::string(u.name) + ":" + std::to_string(r.*u.count);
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
            if (k == "hardware")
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
            else if (k == "device_cache_tps")
                ok = as_double(r.device_cache_tps);
            else if (k == "no_device_cache_tps")
                ok = as_double(r.no_device_cache_tps);
            else if (k == "shared_device_tps")
                ok = as_double(r.shared_device_tps);
            else if (k == "no_shared_device_tps")
                ok = as_double(r.no_shared_device_tps);
            else if (k == "warm_experts")
                ok = as_int(r.warm_experts);
            else if (k == "warm_s")
                ok = as_double(r.warm_s);
            else if (k == "spec_tps")
                ok = as_double(r.spec_tps);
            else if (k == "no_spec_tps")
                ok = as_double(r.no_spec_tps);
            else if (k == "drafter_tps")
                ok = as_double(r.drafter_tps);
            else if (k == "spec_accept")
                ok = as_double(r.spec_accept);
            else if (k == "drafter_accept")
                ok = as_double(r.drafter_accept);
            else if (k == "spec_draft")
                ok = as_int(r.spec_draft);
            else if (k == "drafter_draft")
                ok = as_int(r.drafter_draft);
            else if (k == "device_cache_prompt_tps")
                ok = as_double(r.device_cache_prompt_tps);
            else if (k == "no_device_cache_prompt_tps")
                ok = as_double(r.no_device_cache_prompt_tps);
            else if (k == "staging_tps")
                ok = as_double(r.staging_tps);
            else if (k == "no_staging_tps")
                ok = as_double(r.no_staging_tps);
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
            else if (k == "shared_device_prompt_tps")
                ok = as_double(r.shared_device_prompt_tps);
            else if (k == "no_shared_device_prompt_tps")
                ok = as_double(r.no_shared_device_prompt_tps);
            else if (k == "width_narrow")
                ok = as_int(r.width_narrow);
            else if (k == "wide_decode_tps")
                ok = as_double(r.wide_decode_tps);
            else if (k == "narrow_decode_tps")
                ok = as_double(r.narrow_decode_tps);
            else if (k == "wide_prefill_tps")
                ok = as_double(r.wide_prefill_tps);
            else if (k == "narrow_prefill_tps")
                ok = as_double(r.narrow_prefill_tps);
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
        if (r.overlap < -1 || r.overlap > 1 || r.overlap_incumbent < -1 || r.overlap_incumbent > 1 || r.threads < 0 ||
            !(r.device_cache_tps >= 0.0) || !(r.no_device_cache_tps >= 0.0) || r.width_narrow < 0 ||
            !(r.wide_decode_tps >= 0.0) || !(r.narrow_decode_tps >= 0.0) || !(r.wide_prefill_tps >= 0.0) ||
            !(r.narrow_prefill_tps >= 0.0) || !(r.usage_gen_tokens >= 0.0) || !(r.usage_long_prompt_tokens >= 0.0) ||
            r.usage_requests < 0 || r.width_held < -1 || r.width_held > 1 || !(r.decode_compute_s >= 0.0) ||
            r.decode_threads < 0 || !(r.decode_hit >= -1.0 && r.decode_hit <= 1.0) || !(r.decode_cache_mib >= 0.0) ||
            r.decode_gpu_layers < 0 || r.decode_device_cache_mb < 0 || r.mix_requests < 0 ||
            !(r.mix_gen_tokens >= 0.0) || !(r.mix_wide_prompt_tokens >= 0.0) || !(r.host_prefill_tps >= 0.0) ||
            !(r.shared_device_tps >= 0.0) || !(r.no_shared_device_tps >= 0.0) || !(r.shared_device_prompt_tps >= 0.0) ||
            !(r.no_shared_device_prompt_tps >= 0.0) || r.warm_experts < 0 || !(r.warm_s >= 0.0) ||
            !(r.spec_tps >= 0.0) || !(r.no_spec_tps >= 0.0) || !(r.drafter_tps >= 0.0) ||
            !(r.spec_accept >= 0.0 && r.spec_accept <= 1.0) || !(r.drafter_accept >= 0.0 && r.drafter_accept <= 1.0) ||
            r.spec_draft < 0 || r.spec_draft > SpecConfig::draft_max_limit || r.drafter_draft < 0 ||
            r.drafter_draft > SpecConfig::draft_max_limit || !(r.staging_tps >= 0.0) || !(r.no_staging_tps >= 0.0) ||
            !(r.device_cache_prompt_tps >= 0.0) || !(r.no_device_cache_prompt_tps >= 0.0) ||
            !(r.drafter_pass_device_s >= 0.0) || !(r.drafter_pass_host_s >= 0.0) || !(r.head_context_mb >= 0.0) ||
            !(r.drafter_context_mb >= 0.0) || !(r.device_pool_residue_mb >= -1.0) || r.device_failed_width < 0 ||
            r.drafter_pass_device_draft < 0 || r.drafter_pass_device_draft > SpecConfig::draft_max_limit ||
            r.drafter_pass_host_draft < 0 || r.drafter_pass_host_draft > SpecConfig::draft_max_limit) {
            error = "line " + std::to_string(n) + ": a value out of range";
            return false;
        }
        out.push_back(std::move(r));
    }
    return true;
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
            // A failed-open count only grows from what a load handed on (a failed open starts from the kept
            // count and adds its own), and is cleared only by a rate measured since: a record handed on
            // carries the side's earlier rate too, which says nothing about the failure after it.
            const auto merge_unviable = [](int & kept, int handed, double kept_rate, double handed_rate) {
                kept = handed_rate > 0.0 && handed_rate != kept_rate ? 0 : std::max(kept, handed);
            };
            merge_unviable(r.device_cache_unviable, rec.device_cache_unviable, r.device_cache_tps,
                           rec.device_cache_tps);
            merge_unviable(r.no_device_cache_unviable, rec.no_device_cache_unviable, r.no_device_cache_tps,
                           rec.no_device_cache_tps);
            if (rec.device_cache_tps > 0.0) r.device_cache_tps = rec.device_cache_tps;
            if (rec.no_device_cache_tps > 0.0) r.no_device_cache_tps = rec.no_device_cache_tps;
            if (rec.device_cache_prompt_tps > 0.0) r.device_cache_prompt_tps = rec.device_cache_prompt_tps;
            if (rec.no_device_cache_prompt_tps > 0.0) r.no_device_cache_prompt_tps = rec.no_device_cache_prompt_tps;
            merge_unviable(r.shared_device_unviable, rec.shared_device_unviable, r.shared_device_tps,
                           rec.shared_device_tps);
            // The room the device reported goes with the failure it was reported at: the latest one
            // handed on, and nothing once the failure is cleared.
            if (rec.shared_device_unviable > 0 && rec.shared_device_unviable_free_mib > 0)
                r.shared_device_unviable_free_mib = rec.shared_device_unviable_free_mib;
            if (r.shared_device_unviable == 0) r.shared_device_unviable_free_mib = 0;
            merge_unviable(r.no_shared_device_unviable, rec.no_shared_device_unviable, r.no_shared_device_tps,
                           rec.no_shared_device_tps);
            if (rec.shared_device_tps > 0.0) r.shared_device_tps = rec.shared_device_tps;
            if (rec.no_shared_device_tps > 0.0) r.no_shared_device_tps = rec.no_shared_device_tps;
            if (rec.shared_device_prompt_tps > 0.0) r.shared_device_prompt_tps = rec.shared_device_prompt_tps;
            if (rec.no_shared_device_prompt_tps > 0.0) r.no_shared_device_prompt_tps = rec.no_shared_device_prompt_tps;
            if (rec.warm_experts > 0) {
                r.warm_experts = rec.warm_experts;
                r.warm_s = rec.warm_s;
            }
            merge_unviable(r.spec_unviable, rec.spec_unviable, r.spec_tps, rec.spec_tps);
            merge_unviable(r.no_spec_unviable, rec.no_spec_unviable, r.no_spec_tps, rec.no_spec_tps);
            if (rec.spec_tps > 0.0) r.spec_tps = rec.spec_tps;
            if (rec.no_spec_tps > 0.0) r.no_spec_tps = rec.no_spec_tps;
            merge_unviable(r.drafter_unviable, rec.drafter_unviable, r.drafter_tps, rec.drafter_tps);
            if (rec.drafter_tps > 0.0) r.drafter_tps = rec.drafter_tps;
            if (rec.spec_draft > 0) {
                r.spec_accept = rec.spec_accept;
                r.spec_draft = rec.spec_draft;
            }
            if (rec.drafter_draft > 0) {
                r.drafter_accept = rec.drafter_accept;
                r.drafter_draft = rec.drafter_draft;
            }
            if (rec.staging_tps > 0.0) r.staging_tps = rec.staging_tps;
            if (rec.no_staging_tps > 0.0) r.no_staging_tps = rec.no_staging_tps;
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
            // A different narrow width is a different comparison: what was measured against the old
            // one no longer answers it.
            set_width_narrow(r, rec.width_narrow);
            merge_unviable(r.wide_unviable, rec.wide_unviable, r.wide_decode_tps, rec.wide_decode_tps);
            merge_unviable(r.narrow_unviable, rec.narrow_unviable, r.narrow_decode_tps, rec.narrow_decode_tps);
            if (rec.wide_decode_tps > 0.0) r.wide_decode_tps = rec.wide_decode_tps;
            if (rec.narrow_decode_tps > 0.0) r.narrow_decode_tps = rec.narrow_decode_tps;
            if (rec.wide_prefill_tps > 0.0) r.wide_prefill_tps = rec.wide_prefill_tps;
            if (rec.narrow_prefill_tps > 0.0) r.narrow_prefill_tps = rec.narrow_prefill_tps;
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

namespace {
// A draft side's rate and failure count (KnobTrialConfig::spec_side): the head's, the draft model's,
// or the decode's without a draft.
double * spec_rate(int side, MeasuredKnobs & rec) {
    if (side == KnobTrialConfig::spec_side_head) return &rec.spec_tps;
    if (side == KnobTrialConfig::spec_side_drafter) return &rec.drafter_tps;
    return &rec.no_spec_tps;
}
int * spec_unviable(int side, MeasuredKnobs & rec) {
    if (side == KnobTrialConfig::spec_side_head) return &rec.spec_unviable;
    if (side == KnobTrialConfig::spec_side_drafter) return &rec.drafter_unviable;
    return &rec.no_spec_unviable;
}
} // namespace

void record_side_rate(const KnobTrialConfig & trial, double tokens_per_second, MeasuredKnobs & rec, bool drafted) {
    if (!(tokens_per_second > 0.0)) return;
    if (drafted && trial.spec_side < 0) return;
    if (trial.device_tier >= 0) {
        (trial.device_tier == 1 ? rec.device_cache_tps : rec.no_device_cache_tps) = tokens_per_second;
        (trial.device_tier == 1 ? rec.device_cache_unviable : rec.no_device_cache_unviable) = 0;
    } else if (trial.width_side >= 0) {
        set_width_narrow(rec, trial.width_narrow);
        (trial.width_side == 1 ? rec.wide_decode_tps : rec.narrow_decode_tps) = tokens_per_second;
        (trial.width_side == 1 ? rec.wide_unviable : rec.narrow_unviable) = 0;
    } else if (trial.shared_device_side >= 0) {
        (trial.shared_device_side == 1 ? rec.shared_device_tps : rec.no_shared_device_tps) = tokens_per_second;
        (trial.shared_device_side == 1 ? rec.shared_device_unviable : rec.no_shared_device_unviable) = 0;
        if (trial.shared_device_side == 1) rec.shared_device_unviable_free_mib = 0;
    } else if (trial.staging_side >= 0) {
        (trial.staging_side == 1 ? rec.staging_tps : rec.no_staging_tps) = tokens_per_second;
    } else if (trial.spec_side >= 0) {
        *spec_rate(trial.spec_side, rec) = tokens_per_second;
        *spec_unviable(trial.spec_side, rec) = 0;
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
    if (trial.device_tier >= 0)
        return trial.device_tier == 1 ? &rec.device_cache_unviable : &rec.no_device_cache_unviable;
    if (trial.width_side >= 0) return trial.width_side == 1 ? &rec.wide_unviable : &rec.narrow_unviable;
    if (trial.shared_device_side >= 0)
        return trial.shared_device_side == 1 ? &rec.shared_device_unviable : &rec.no_shared_device_unviable;
    if (trial.spec_side >= 0) return spec_unviable(trial.spec_side, rec);
    return nullptr;
}

bool names_side(const KnobTrialConfig & trial) {
    return trial.device_tier >= 0 || trial.width_side >= 0 || trial.shared_device_side >= 0 || trial.spec_side >= 0 ||
           trial.staging_side >= 0;
}

void record_side_unviable(const KnobTrialConfig & trial, MeasuredKnobs & rec) {
    if (trial.device_tier < 0 && trial.width_side >= 0) set_width_narrow(rec, trial.width_narrow);
    if (int * n = unviable_count(trial, rec)) ++*n;
}

const MeasuredKnobs * find_measured_knobs(const std::vector<MeasuredKnobs> & records,
                                          const std::string & hardware,
                                          const std::string & engine) {
    for (const MeasuredKnobs & r : records)
        if (r.hardware == hardware && r.engine == engine) return &r;
    return nullptr;
}

} // namespace bmoe
