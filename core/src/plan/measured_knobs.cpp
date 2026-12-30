#include "bmoe/measured_knobs.h"
#include "bmoe/planner.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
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
using Pred = bool (*)(const MK &);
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
    double MK::*drafting = nullptr; // the decode of a load that drafted on this side, where the decision keeps one
    const char * drafting_key = nullptr;
};
constexpr LoadSide k_load_sides[] = {
    {&KnobTrialConfig::device_tier, 1, &MK::device_cache_tps, "device_cache_tps", &MK::device_cache_prompt_tps,
     "device_cache_prompt_tps", &MK::device_cache_prompt_at, "device_cache_prompt_at", &MK::device_cache_unviable,
     "device_cache", &MK::device_cache_draft_tps, "device_cache_draft_tps"},
    {&KnobTrialConfig::device_tier, 0, &MK::no_device_cache_tps, "no_device_cache_tps", &MK::no_device_cache_prompt_tps,
     "no_device_cache_prompt_tps", &MK::no_device_cache_prompt_at, "no_device_cache_prompt_at",
     &MK::no_device_cache_unviable, "no_device_cache", &MK::no_device_cache_draft_tps, "no_device_cache_draft_tps"},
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

// A rate measured against another narrow width answers another comparison: a new narrow width
// starts the width's record afresh.
void set_width_narrow(MeasuredKnobs & r, int narrow) {
    if (narrow <= 0 || narrow == r.width_narrow) return;
    r.width_narrow = narrow;
    r.wide_decode_tps = r.narrow_decode_tps = r.wide_prefill_tps = r.narrow_prefill_tps = 0.0;
    r.wide_unviable = r.narrow_unviable = 0;
    r.width_held = -1;
}

// When a field is written, or taken from the record a load hands on: one test over a record each, the
// same for every field of a group that is written or kept together.
bool threads_measured(const MK & r) {
    return r.threads > 0;
}
bool overlap_measured(const MK & r) {
    return r.overlap >= 0;
}
bool rounds_measured(const MK & r) {
    return r.threads > 0 || r.overlap >= 0;
}
bool usage_seen(const MK & r) {
    return r.usage_requests > 0;
}
bool width_held_set(const MK & r) {
    return r.width_held >= 0;
}
bool warmed(const MK & r) {
    return r.warm_experts > 0;
}
bool draft_side_measured(const MK & r) {
    return r.spec_tps > 0.0 || r.no_spec_tps > 0.0 || r.drafter_tps > 0.0;
}
bool head_accept_measured(const MK & r) {
    return r.spec_draft > 0;
}
bool drafter_accept_measured(const MK & r) {
    return r.drafter_draft > 0;
}
bool contexts_measured(const MK & r) {
    return r.head_context_mb > 0.0 || r.drafter_context_mb > 0.0;
}
bool head_context_measured(const MK & r) {
    return r.head_context_mb > 0.0;
}
bool drafter_context_measured(const MK & r) {
    return r.drafter_context_mb > 0.0;
}
bool head_round_measured(const MK & r) {
    return r.head_graph_s > 0.0 && r.head_round_s > 0.0;
}
bool residue_measured(const MK & r) {
    return r.device_pool_residue_mb >= 0.0;
}
bool width_failed(const MK & r) {
    return r.device_failed_width > 0;
}
bool drafter_pass_measured(const MK & r) {
    return r.drafter_pass_device_s > 0.0 || r.drafter_pass_host_s > 0.0;
}
bool device_pass_measured(const MK & r) {
    return r.drafter_pass_device_s > 0.0;
}
bool host_pass_measured(const MK & r) {
    return r.drafter_pass_host_s > 0.0;
}
bool decode_measured(const MK & r) {
    return r.decode_compute_s > 0.0 || r.decode_hit >= 0.0;
}
bool decode_read_measured(const MK & r) {
    return r.decode_read_mibs > 0.0;
}
bool decode_fault_measured(const MK & r) {
    return r.decode_fault_s > 0.0;
}
bool mix_seen(const MK & r) {
    return r.mix_requests > 0;
}
bool host_prefill_measured(const MK & r) {
    return r.host_prefill_tps > 0.0;
}
bool free_mib_known(const MK & r) {
    return r.shared_device_unviable_free_mib > 0;
}

// What a field holds, and so how it is written and read. The last four are parts of a record with a
// format of their own (the load sides, the failed opens, the prefill and answer words), placed in the
// table where the line carries them.
enum class Kind { Text, Int, Real, U64, Ints, Sides, Unviable, Prefill, Answers };
// How keep_measured_knobs merges a field: `ByHand` is left to its own code (or never merged), the
// others apply when the handed-on record passes the field's `taken` test.
enum class Merge { ByHand, Take, Max, MinPositive };
// What a field adds to MeasuredKnobs::verdicts(): nothing, one where it is above 0 or at least 0, or
// its own value (a count of requests).
enum class Verdict { None, Positive, NonNegative, Value };

constexpr double k_unbounded = std::numeric_limits<double>::infinity();

// One key of a record's line, as everything that handles it needs it: its name and member, the
// precision it is written at, when it is written (null: always; a list or part: when not empty), the
// range a read accepts (none where `ranged` is false), how a merge takes it and what it counts.
// Every place that writes, reads, merges, checks or counts a record walks this table in its order,
// which is the order of the line: a new figure is one row here and its field in MeasuredKnobs.
struct FieldSpec {
    const char * key = "";
    Kind kind = Kind::Int;
    std::string MK::*text = nullptr;
    int MK::*whole = nullptr;
    double MK::*real = nullptr;
    uint64_t MK::*u64 = nullptr;
    std::vector<int> MK::*list = nullptr;
    int precision = 0;
    Pred written = nullptr;
    bool ranged = false;
    double lo = 0.0, hi = 0.0;
    Merge merge = Merge::ByHand;
    Pred taken = nullptr;
    Verdict verdict = Verdict::None;

    constexpr FieldSpec range(double l, double h) const {
        FieldSpec f = *this;
        f.ranged = true;
        f.lo = l;
        f.hi = h;
        return f;
    }
    constexpr FieldSpec written_if(Pred p) const {
        FieldSpec f = *this;
        f.written = p;
        return f;
    }
    constexpr FieldSpec taken_if(Pred p, Merge m = Merge::Take) const {
        FieldSpec f = *this;
        f.taken = p;
        f.merge = m;
        return f;
    }
    constexpr FieldSpec counts(Verdict v) const {
        FieldSpec f = *this;
        f.verdict = v;
        return f;
    }
};

constexpr FieldSpec text_field(const char * key, std::string MK::*m) {
    FieldSpec f;
    f.key = key;
    f.kind = Kind::Text;
    f.text = m;
    return f;
}
constexpr FieldSpec int_field(const char * key, int MK::*m) {
    FieldSpec f;
    f.key = key;
    f.kind = Kind::Int;
    f.whole = m;
    return f;
}
constexpr FieldSpec real_field(const char * key, double MK::*m, int precision) {
    FieldSpec f;
    f.key = key;
    f.kind = Kind::Real;
    f.real = m;
    f.precision = precision;
    return f;
}
constexpr FieldSpec u64_field(const char * key, uint64_t MK::*m) {
    FieldSpec f;
    f.key = key;
    f.kind = Kind::U64;
    f.u64 = m;
    return f;
}
constexpr FieldSpec list_field(const char * key, std::vector<int> MK::*m) {
    FieldSpec f;
    f.key = key;
    f.kind = Kind::Ints;
    f.list = m;
    return f;
}
constexpr FieldSpec part(const char * key, Kind kind) {
    FieldSpec f;
    f.key = key;
    f.kind = kind;
    return f;
}

constexpr double k_draft_limit = SpecConfig::draft_max_limit;

constexpr FieldSpec k_fields[] = {
    text_field("hardware", &MK::hardware),
    text_field("engine", &MK::engine),
    int_field("threads", &MK::threads).range(0, k_unbounded).taken_if(threads_measured).counts(Verdict::Positive),
    list_field("threads_tried", &MK::threads_tried).taken_if(threads_measured),
    real_field("threads_gain", &MK::threads_gain, 4).taken_if(threads_measured),
    int_field("overlap", &MK::overlap).range(-1, 1).taken_if(overlap_measured).counts(Verdict::NonNegative),
    int_field("overlap_incumbent", &MK::overlap_incumbent).range(-1, 1).taken_if(overlap_measured),
    real_field("overlap_gain", &MK::overlap_gain, 4).taken_if(overlap_measured),
    int_field("rounds", &MK::rounds).taken_if(rounds_measured),
    // Each side of a decision fixed at load, its decode and prompt rates, written only once measured:
    // a key that is missing reads as not measured, and an older engine reads past one it does not know.
    part("", Kind::Sides),
    // A new narrow width clears the width's sides (set_width_narrow), so it is merged by hand.
    int_field("width_narrow", &MK::width_narrow).range(0, k_unbounded),
    real_field("usage_gen_tokens", &MK::usage_gen_tokens, 3).range(0, k_unbounded).taken_if(usage_seen),
    real_field("usage_long_prompt_tokens", &MK::usage_long_prompt_tokens, 3).range(0, k_unbounded).taken_if(usage_seen),
    int_field("usage_requests", &MK::usage_requests).range(0, k_unbounded).taken_if(usage_seen).counts(Verdict::Value),
    int_field("width_held", &MK::width_held).range(-1, 1).taken_if(width_held_set).counts(Verdict::NonNegative),
    // The last warm of a device expert cache: later keys still, written once a load warmed one.
    int_field("warm_experts", &MK::warm_experts)
        .written_if(warmed)
        .range(0, k_unbounded)
        .taken_if(warmed)
        .counts(Verdict::Positive),
    real_field("warm_s", &MK::warm_s, 3).written_if(warmed).range(0, k_unbounded).taken_if(warmed),
    // What each draft accepted, beside the draft sides' rates: written once a side is measured.
    real_field("spec_accept", &MK::spec_accept, 4)
        .written_if(draft_side_measured)
        .range(0, 1)
        .taken_if(head_accept_measured),
    int_field("spec_draft", &MK::spec_draft)
        .written_if(draft_side_measured)
        .range(0, k_draft_limit)
        .taken_if(head_accept_measured),
    real_field("drafter_accept", &MK::drafter_accept, 4)
        .written_if(draft_side_measured)
        .range(0, 1)
        .taken_if(drafter_accept_measured),
    int_field("drafter_draft", &MK::drafter_draft)
        .written_if(draft_side_measured)
        .range(0, k_draft_limit)
        .taken_if(drafter_accept_measured),
    // What a draft's context and the pool took on the device: later keys, written once measured.
    real_field("head_context_mb", &MK::head_context_mb, 2)
        .written_if(contexts_measured)
        .range(0, k_unbounded)
        .taken_if(head_context_measured)
        .counts(Verdict::Positive),
    real_field("drafter_context_mb", &MK::drafter_context_mb, 2)
        .written_if(contexts_measured)
        .range(0, k_unbounded)
        .taken_if(drafter_context_measured)
        .counts(Verdict::Positive),
    // The most a load found kept: a load whose first context ran fewer decodes grows the pool less,
    // and the margin is for the run that grows it most.
    real_field("device_pool_residue_mb", &MK::device_pool_residue_mb, 2)
        .written_if(residue_measured)
        .range(-1, k_unbounded)
        .taken_if(residue_measured, Merge::Max)
        .counts(Verdict::NonNegative),
    // The narrowest width a backend failed at: a failure is never forgotten by a load that did not
    // fail, which ran narrower because of it.
    int_field("device_failed_width", &MK::device_failed_width)
        .written_if(width_failed)
        .range(0, k_unbounded)
        .taken_if(width_failed, Merge::MinPositive)
        .counts(Verdict::Positive),
    // The draft model's pass by its home: later keys, written once one is measured.
    real_field("drafter_pass_device_s", &MK::drafter_pass_device_s, 6)
        .written_if(drafter_pass_measured)
        .range(0, k_unbounded)
        .taken_if(device_pass_measured)
        .counts(Verdict::Positive),
    int_field("drafter_pass_device_draft", &MK::drafter_pass_device_draft)
        .written_if(drafter_pass_measured)
        .range(0, k_draft_limit)
        .taken_if(device_pass_measured),
    real_field("drafter_pass_host_s", &MK::drafter_pass_host_s, 6)
        .written_if(drafter_pass_measured)
        .range(0, k_unbounded)
        .taken_if(host_pass_measured)
        .counts(Verdict::Positive),
    int_field("drafter_pass_host_draft", &MK::drafter_pass_host_draft)
        .written_if(drafter_pass_measured)
        .range(0, k_draft_limit)
        .taken_if(host_pass_measured),
    // The head's round and the graph rebuilt in it: later keys, written once measured.
    real_field("head_graph_s", &MK::head_graph_s, 6)
        .written_if(head_round_measured)
        .range(0, k_unbounded)
        .taken_if(head_round_measured)
        .counts(Verdict::Positive),
    real_field("head_round_s", &MK::head_round_s, 6)
        .written_if(head_round_measured)
        .range(0, k_unbounded)
        .taken_if(head_round_measured),
    // The decode's own cost: later keys of the same format, which an older engine reads past. It is
    // one measurement of one configuration: the latest replaces it whole, so a figure is never paired
    // with the thread count or the cache of another load.
    real_field("decode_compute_s", &MK::decode_compute_s, 6)
        .range(0, k_unbounded)
        .taken_if(decode_measured)
        .counts(Verdict::Positive),
    int_field("decode_threads", &MK::decode_threads).range(0, k_unbounded).taken_if(decode_measured),
    real_field("decode_hit", &MK::decode_hit, 4).range(-1, 1).taken_if(decode_measured).counts(Verdict::NonNegative),
    real_field("decode_cache_mib", &MK::decode_cache_mib, 1).range(0, k_unbounded).taken_if(decode_measured),
    int_field("decode_gpu_layers", &MK::decode_gpu_layers).range(-1, k_unbounded).taken_if(decode_measured),
    int_field("decode_device_cache_mb", &MK::decode_device_cache_mb).range(0, k_unbounded).taken_if(decode_measured),
    // The decode's flash reads and faults: later keys, written once measured, replaced with the rest.
    real_field("decode_read_mibs", &MK::decode_read_mibs, 1)
        .written_if(decode_read_measured)
        .range(0, k_unbounded)
        .taken_if(decode_measured),
    int_field("decode_io_lanes", &MK::decode_io_lanes)
        .written_if(decode_read_measured)
        .range(0, k_unbounded)
        .taken_if(decode_measured),
    real_field("decode_fault_s", &MK::decode_fault_s, 9)
        .written_if(decode_fault_measured)
        .range(0, k_unbounded)
        .taken_if(decode_measured),
    // The request mix: later keys again, read past by an older engine and missing as not recorded. It
    // is the latest load's that served a request, whole: a front-end hands on a load's record each time
    // it grows, so the figures are already that load's running means, and adding them to the stored
    // ones would count the same requests again. The host's prefill rate is kept from an earlier load
    // where this one ran every long prompt on a device.
    int_field("mix_requests", &MK::mix_requests).range(0, k_unbounded).taken_if(mix_seen).counts(Verdict::Value),
    real_field("mix_gen_tokens", &MK::mix_gen_tokens, 3).range(0, k_unbounded).taken_if(mix_seen),
    real_field("mix_wide_prompt_tokens", &MK::mix_wide_prompt_tokens, 3).range(0, k_unbounded).taken_if(mix_seen),
    real_field("host_prefill_tps", &MK::host_prefill_tps, 3)
        .range(0, k_unbounded)
        .taken_if(host_prefill_measured)
        .counts(Verdict::Positive),
    // Failed opens: written only when there is one, so a record without any reads as it always did;
    // an older engine reads past the key.
    part("unviable", Kind::Unviable),
    // What the shared device reported free when it failed: beside its count, once there is one. It goes
    // with the failure it was reported at, so it is merged by hand beside the sides.
    u64_field("shared_device_unviable_free_mib", &MK::shared_device_unviable_free_mib).written_if(free_mib_known),
    // Each prefill device's word, and each device's answer word, likewise only when there is one.
    part("prefill", Kind::Prefill),
    part("device_answer", Kind::Answers),
};

// A numeric field's value, for the tests a merge, a range and a count apply.
double number(const FieldSpec & f, const MK & r) {
    switch (f.kind) {
    case Kind::Int:
        return r.*f.whole;
    case Kind::Real:
        return r.*f.real;
    case Kind::U64:
        return (double) (r.*f.u64);
    default:
        return 0.0;
    }
}

// The key's value as the line writes it, empty for a list or part with nothing to write.
std::string written_value(const FieldSpec & f, const MK & r) {
    char num[32];
    switch (f.kind) {
    case Kind::Text:
        return r.*f.text;
    case Kind::Int:
        return std::to_string(r.*f.whole);
    case Kind::Real:
        std::snprintf(num, sizeof(num), "%.*f", f.precision, r.*f.real);
        return num;
    case Kind::U64:
        return std::to_string((unsigned long long) (r.*f.u64));
    case Kind::Ints:
        return ints(r.*f.list);
    case Kind::Unviable: {
        std::string unviable;
        for (const LoadSide & u : k_load_sides)
            if (u.unviable && r.*u.unviable > 0)
                unviable +=
                    (unviable.empty() ? "" : ",") + std::string(u.unviable_name) + ":" + std::to_string(r.*u.unviable);
        return unviable;
    }
    case Kind::Prefill: {
        std::string words;
        for (const MeasuredKnobs::PrefillWord & w : r.prefill) {
            const std::string word = w.verdict > 0       ? "kept"
                                     : w.verdict < 0     ? "refused"
                                     : w.unconfirmed > 1 ? "unconfirmed-" + std::to_string(w.unconfirmed)
                                                         : "unconfirmed";
            words += (words.empty() ? "" : ",") + w.device + ":" + word;
        }
        return words;
    }
    case Kind::Answers: {
        std::string answers;
        for (const MeasuredKnobs::AnswerWord & w : r.device_answers)
            answers += (answers.empty() ? "" : ",") + w.device + ":" + (w.verdict > 0 ? "confirmed" : "differs");
        return answers;
    }
    case Kind::Sides:
        break;
    }
    return "";
}

// The load sides' keys, each written once its rate is measured.
void write_sides(const MK & r, std::string & line) {
    char num[32];
    for (const LoadSide & d : k_load_sides) {
        const std::pair<const char *, double> rates[] = {
            {d.decode_key, r.*d.decode},
            {d.drafting_key, d.drafting ? r.*d.drafting : 0.0},
            {d.prompt_key, d.prompt ? r.*d.prompt : 0.0},
            {d.prompt_at_key, d.prompt_at && d.prompt && r.*d.prompt > 0.0 ? r.*d.prompt_at : 0.0}};
        for (const auto & kv : rates)
            if (kv.second > 0.0) {
                std::snprintf(num, sizeof(num), "%.3f", kv.second);
                line += std::string(" ") + kv.first + "=" + num;
            }
    }
}

// Reads `v` into the field `f` names. False where the value is not one this field holds.
bool read_value(const FieldSpec & f, const std::string & v, MK & r) {
    char * end = nullptr;
    switch (f.kind) {
    case Kind::Text:
        r.*f.text = v;
        return true;
    case Kind::Int:
        r.*f.whole = (int) std::strtol(v.c_str(), &end, 10);
        return !v.empty() && !*end;
    case Kind::Real:
        r.*f.real = std::strtod(v.c_str(), &end);
        return !v.empty() && !*end;
    case Kind::U64:
        r.*f.u64 = (uint64_t) std::strtoull(v.c_str(), &end, 10);
        return !v.empty() && v[0] != '-' && !*end;
    case Kind::Ints:
        return parse_ints(v, r.*f.list);
    case Kind::Unviable:
        return parse_unviable(v, r);
    case Kind::Prefill:
        return parse_prefill(v, r);
    case Kind::Answers:
        return parse_device_answers(v, r);
    case Kind::Sides:
        break;
    }
    return true;
}

// A side's rate, read into its field. False where `k` names no side's rate.
bool read_side(const std::string & k, const std::string & v, MK & r, bool & ok) {
    for (const LoadSide & d : k_load_sides)
        if (k == d.decode_key || (d.drafting && k == d.drafting_key) || (d.prompt && k == d.prompt_key) ||
            (d.prompt_at && k == d.prompt_at_key)) {
            double & dst = k == d.decode_key                   ? r.*d.decode
                           : d.drafting && k == d.drafting_key ? r.*d.drafting
                           : d.prompt && k == d.prompt_key     ? r.*d.prompt
                                                               : r.*d.prompt_at;
            char * end = nullptr;
            dst = std::strtod(v.c_str(), &end);
            ok = !v.empty() && !*end;
            return true;
        }
    return false;
}

const FieldSpec * field_named(const std::string & k) {
    for (const FieldSpec & f : k_fields)
        if (f.kind != Kind::Sides && k == f.key) return &f;
    return nullptr;
}

bool in_range(const MK & r) {
    for (const LoadSide & d : k_load_sides)
        if (!(r.*d.decode >= 0.0 && (!d.drafting || r.*d.drafting >= 0.0) && (!d.prompt || r.*d.prompt >= 0.0) &&
              (!d.prompt_at || r.*d.prompt_at >= 0.0)))
            return false;
    for (const FieldSpec & f : k_fields)
        if (f.ranged) {
            const double v = number(f, r);
            if (!(v >= f.lo && v <= f.hi)) return false;
        }
    return true;
}

// `rec`'s figure of the field `f` into `r`, by the field's merge.
void merge_field(const FieldSpec & f, MK & r, const MK & rec) {
    if (f.merge == Merge::ByHand || !f.taken(rec)) return;
    switch (f.kind) {
    case Kind::Int:
        if (f.merge == Merge::MinPositive)
            r.*f.whole = r.*f.whole > 0 ? std::min(r.*f.whole, rec.*f.whole) : rec.*f.whole;
        else if (f.merge == Merge::Max)
            r.*f.whole = std::max(r.*f.whole, rec.*f.whole);
        else
            r.*f.whole = rec.*f.whole;
        break;
    case Kind::Real:
        if (f.merge == Merge::MinPositive)
            r.*f.real = r.*f.real > 0.0 ? std::min(r.*f.real, rec.*f.real) : rec.*f.real;
        else if (f.merge == Merge::Max)
            r.*f.real = std::max(r.*f.real, rec.*f.real);
        else
            r.*f.real = rec.*f.real;
        break;
    case Kind::Ints:
        r.*f.list = rec.*f.list;
        break;
    default:
        break;
    }
}

} // namespace

std::string format_measured_knobs(const std::vector<MeasuredKnobs> & records) {
    std::string out = std::string(k_header) + "\n";
    for (const MeasuredKnobs & r : records) {
        std::string line;
        for (const FieldSpec & f : k_fields) {
            if (f.kind == Kind::Sides) {
                write_sides(r, line);
                continue;
            }
            if (f.written && !f.written(r)) continue;
            const std::string v = written_value(f, r);
            // A list or a part with nothing in it is not written, so a record without any reads as it
            // always did.
            if (v.empty() && f.kind != Kind::Text) continue;
            line += std::string(" ") + f.key + "=" + v;
        }
        out += line.substr(1) + "\n";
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
            bool ok = true;
            if (!read_side(k, v, r, ok)) {
                // An unknown key is a later engine's addition: read past it, the record still holds.
                const FieldSpec * f = field_named(k);
                if (f) ok = read_value(*f, v, r);
            }
            if (!ok) {
                error = "line " + std::to_string(n) + ": bad value for " + k;
                return false;
            }
        }
        if (r.hardware.empty() || r.engine.empty()) {
            error = "line " + std::to_string(n) + ": a record names its machine and engine";
            return false;
        }
        if (!in_range(r)) {
            error = "line " + std::to_string(n) + ": a value out of range";
            return false;
        }
        out.push_back(std::move(r));
    }
    return true;
}

bool MeasuredKnobs::keep_failed_width(int pass, int graph_width) {
    if (pass <= 1 || pass < std::min(graph_width, (int) PlannerPolicy::ubatch_min_default)) return false;
    device_failed_width = device_failed_width > 0 ? std::min(device_failed_width, pass) : pass;
    return true;
}

int MeasuredKnobs::verdicts() const {
    int n = 0;
    for (const FieldSpec & f : k_fields) {
        if (f.kind == Kind::Prefill) n += (int) prefill.size();
        if (f.kind == Kind::Answers) n += (int) device_answers.size();
        if (f.verdict == Verdict::None) continue;
        const double v = number(f, *this);
        n += f.verdict == Verdict::Value ? (int) v : f.verdict == Verdict::Positive ? v > 0.0 : v >= 0.0;
    }
    for (const LoadSide & d : k_load_sides)
        n += (this->*d.decode > 0.0) + (d.drafting && this->*d.drafting > 0.0) + (d.prompt && this->*d.prompt > 0.0) +
             (d.unviable && this->*d.unviable > 0);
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
            // A different narrow width is a different comparison: what was measured against the old
            // one no longer answers it. Before the fields below, which may set the width's own.
            set_width_narrow(r, rec.width_narrow);
            // Each side's figures, each replaced by the one a load handed on. A failed-open count only
            // grows from what a load handed on (a failed open starts from the kept count and adds its
            // own), and is cleared only by a rate measured since: a record handed on carries the side's
            // earlier rate too, which says nothing about the failure after it.
            for (const LoadSide & d : k_load_sides) {
                const bool timed_since = (rec.*d.decode > 0.0 && rec.*d.decode != r.*d.decode) ||
                                         (d.drafting && rec.*d.drafting > 0.0 && rec.*d.drafting != r.*d.drafting);
                if (d.unviable) r.*d.unviable = timed_since ? 0 : std::max(r.*d.unviable, rec.*d.unviable);
                if (rec.*d.decode > 0.0) r.*d.decode = rec.*d.decode;
                if (d.drafting && rec.*d.drafting > 0.0) r.*d.drafting = rec.*d.drafting;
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
            // Every other figure the load handed on, each group replaced whole by the table's rule.
            for (const FieldSpec & f : k_fields)
                merge_field(f, r, rec);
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
    const LoadSide * side = named_side(trial);
    if (!side) return;
    // A drafting load's rate is the draft's own side's, or the side's rate for loads that draft.
    const bool in_drafting = drafted && trial.spec_side < 0;
    if (in_drafting && !side->drafting) return;
    // A rate measured against another narrow width starts the width's record afresh.
    if (side->decision == &KnobTrialConfig::width_side) set_width_narrow(rec, trial.width_narrow);
    rec.*(in_drafting ? side->drafting : side->decode) = tokens_per_second;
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

void record_head_round(double graph_s, double round_s, MeasuredKnobs & rec) {
    if (!(graph_s > 0.0) || !(round_s >= graph_s)) return;
    rec.head_graph_s = graph_s;
    rec.head_round_s = round_s;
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
