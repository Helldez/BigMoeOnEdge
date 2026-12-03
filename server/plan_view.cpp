#include "plan_view.h"

#include "bmoe/allocate.h"
#include "bmoe/params.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace bmoe::server {
namespace {

std::string sentence_case(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char) (s[0] - 'a' + 'A');
    return s;
}

// What a plan says at a glance. Built from the regime and the allocation alone, so it reads the
// same on every machine.
std::string summary_sentence(const Plan & plan) {
    if (plan.streaming_declined)
        return plan.decline_reason.empty() ? "Streaming declined." : "Streaming declined: " + plan.decline_reason;
    switch (plan.regime) {
    case Regime::ExpertsStream:
        return plan.allocation.cache_bytes == 0
                   ? "Experts stream from flash, without a cache."
                   : "Experts stream from flash, with a " + size_brief(plan.allocation.cache_bytes) + " cache.";
    case Regime::Fits:
        return "The whole model fits in memory: nothing streams.";
    case Regime::DenseOversized:
        return "Not even the dense weights fit in memory.";
    case Regime::NotMoe:
        return "Not a mixture-of-experts model: there is nothing to stream.";
    case Regime::Unknown:
        break;
    }
    return "The model could not be read.";
}

// A device's memory is its own only when that was measured; an unknown is shared, as the planner
// reads it.
bool own_memory(const ComputeDevice & d) {
    return !d.is_cpu && d.shares_host_memory == Tri::No;
}

bool has_layers(const Plan & plan, const ComputeDevice & d) {
    const Placement & pl = plan.placement;
    if (!pl.fitted || pl.shared_memory_placement || pl.device_bytes == 0 || !own_memory(d)) return false;
    return std::find(pl.projected_devices.begin(), pl.projected_devices.end(), d.name) != pl.projected_devices.end();
}

// The device the whole model runs on where it reads this machine's own memory (the plan's
// shared-device decision): every layer on that one device, named alone in the split. It computes the
// prompt and the tokens both, and the host computes neither.
bool runs_model(const Plan & plan, const ComputeDevice & d) {
    const RunConfig & c = plan.config;
    return !d.is_cpu && !own_memory(d) && c.n_gpu_layers > 0 && c.device_split.size() == 1 &&
           c.device_split.front().first == d.name;
}

const ComputeDevice * model_device(const HardwareProfile & hw, const Plan & plan) {
    for (const ComputeDevice & d : hw.devices)
        if (runs_model(plan, d)) return &d;
    return nullptr;
}

std::string host_name(const HardwareProfile & hw) {
    for (const ComputeDevice & d : hw.devices)
        if (d.is_cpu) return d.name;
    return "the host";
}

// Where a prompt runs: the prefill device where one is armed; else, where the run lets the backends take
// a wide graph's matmuls (offloads_wide_matmuls), the devices that hold layers, which compute their own
// weights and the host's copied over for the pass; else the host. One answer for the lanes and the
// device badges.
std::vector<std::string> prompt_devices(const HardwareProfile & hw, const Plan & plan) {
    if (!plan.config.prefill.device.empty()) return {plan.config.prefill.device};
    if (const ComputeDevice * d = model_device(hw, plan)) return {d->name};
    std::vector<std::string> out;
    if (offloads_wide_matmuls(plan.config))
        for (const ComputeDevice & d : hw.devices)
            if (has_layers(plan, d)) out.push_back(d.name);
    if (out.empty()) out.push_back(host_name(hw));
    return out;
}

// The badge a device row carries: what it does, or why it does nothing.
std::string device_badge(const std::vector<std::string> & uses, const std::string & status) {
    if (status == "refused") return "Wrong results";
    if (status == "unusable") return "Unusable";
    if (uses.empty()) return "Not used";
    std::string s = uses[0];
    for (size_t i = 1; i < uses.size(); ++i)
        s += (i + 1 == uses.size() ? " and " : ", ") + uses[i];
    return sentence_case(s);
}

std::string rate_text(const ComputeDevice & d, double prompt_ratio) {
    if (d.is_cpu) return "The reference";
    if (!(prompt_ratio > 0)) return "Not measured on a prompt";
    char b[64];
    std::snprintf(b, sizeof b, prompt_ratio >= 10 ? "%.0fx the host on a prompt" : "%.1fx the host on a prompt",
                  prompt_ratio);
    return b;
}

// Every device the plan saw, with what it does in this run and why, from the facts the rules read.
json devices_json(const HardwareProfile & hw, const Plan & plan) {
    const std::string & armed = plan.config.prefill.device;
    const std::vector<std::string> prompt = prompt_devices(hw, plan);
    const auto runs_prompt = [&](const std::string & name) {
        return std::find(prompt.begin(), prompt.end(), name) != prompt.end();
    };
    json out = json::array();
    for (const ComputeDevice & d : hw.devices) {
        std::vector<std::string> uses;
        std::string status = "unused", why;
        const double prompt_ratio = d.is_cpu ? 1.0
                                    : (hw.host_wide_matmul_gibs > 0 && d.wide_matmul_gibs > 0)
                                        ? d.wide_matmul_gibs / hw.host_wide_matmul_gibs
                                        : 0.0;
        const double token_ratio = d.is_cpu ? 1.0
                                   : (hw.host_bandwidth_gibs > 0 && d.memory_bandwidth_gibs > 0)
                                       ? d.memory_bandwidth_gibs / hw.host_bandwidth_gibs
                                       : 0.0;
        if (d.is_cpu) {
            if (runs_prompt(d.name)) uses.push_back("prompt");
            if (!model_device(hw, plan)) uses.push_back("tokens");
            why = "The host: every rate is measured against it.";
        } else if (runs_model(plan, d)) {
            uses = {"layers", "prompt", "tokens"};
            why = "Runs the whole model: it reads this computer's own memory, and measured faster here.";
        } else if (d.usable == Tri::No) {
            status = "unusable";
            why = d.unusable_reason.empty() ? "Its probe did not come back, so nothing uses it." : d.unusable_reason;
        } else {
            if (has_layers(plan, d)) uses.push_back("layers");
            if (runs_prompt(d.name)) uses.push_back("prompt");
            if (!uses.empty()) {
                why = d.name == armed       ? "Faster than the host on a prompt, with the same results."
                      : runs_prompt(d.name) ? "Holds layers in memory of its own, and computes a prompt's wide "
                                              "matmuls, the host's weights copied over for the pass."
                                            : "Holds layers in memory of its own.";
            } else if (d.identity_ok == Tri::No || d.wide_identity_ok == Tri::No) {
                status = "refused";
                why = "Its results did not match the host's, so it is never used.";
            } else if (prompt_ratio == 0) {
                why = "Not measured at prompt width, so the plan does not arm it.";
            } else {
                why = armed.empty() ? "The prompt runs where the layers are: the prefill decision says why."
                                    : armed + " is the one the plan arms for the prompt.";
            }
        }
        if (!uses.empty()) status = "used";
        out.push_back({{"name", d.name},
                       {"description", d.description},
                       {"cpu", d.is_cpu},
                       {"own_memory", own_memory(d)},
                       {"memory_total", d.memory_total},
                       {"prompt_ratio", prompt_ratio},
                       {"token_ratio", token_ratio},
                       {"rate_text", rate_text(d, prompt_ratio)},
                       {"uses", uses},
                       {"status", status},
                       {"badge", device_badge(uses, status)},
                       {"why", why}});
    }
    return out;
}

// Why the list holds no device beyond the host, when it does not: three answers that must not read
// as one (HardwareProfile::backends_placeable).
std::string devices_none(const HardwareProfile & hw) {
    for (const ComputeDevice & d : hw.devices)
        if (!d.is_cpu) return "";
    if (!hw.backends_looked) return "not_probed";
    return hw.backends_placeable > 0 ? "machine" : "build";
}

std::string devices_none_text(const std::string & code) {
    if (code == "build") return "No other device: this build carries no backend for one.";
    if (code == "machine") return "No other device: the backends this build carries found none here.";
    if (code == "not_probed") return "No other device was looked for.";
    return "";
}

json row_json(const std::string & name, uint64_t bytes, bool locked, bool in_turn) {
    return {{"name", name}, {"label", sentence_case(name)}, {"bytes", bytes}, {"locked", locked}, {"in_turn", in_turn}};
}

// Where the run's memory goes: the ledger the planner charged, one pool per memory that is
// separate. The host's pool is the ledger; a device with memory of its own that holds layers is a
// second pool, from the placement.
json memory_json(const HardwareProfile & hw, const Plan & plan) {
    const Ledger & l = plan.allocation.ledger;
    json rows = json::array();
    for (const LedgerRow & r : l.rows)
        rows.push_back(row_json(r.name, r.bytes, r.locked, r.in_turn));
    json pools = json::array();
    pools.push_back({{"name", "host"},
                     {"label", "This process"},
                     {"cap_bytes", l.holdable_cap},
                     {"lockable_cap_bytes", l.lockable_cap},
                     {"lockable_cap_known", l.lockable_cap_known},
                     {"cache_lock_unverified", plan.allocation.cache_lock_unverified},
                     {"held_bytes", l.held},
                     {"locked_bytes", l.locked},
                     {"rows", rows}});
    const Placement & pl = plan.placement;
    std::vector<const ComputeDevice *> placed;
    for (const ComputeDevice & d : hw.devices)
        if (has_layers(plan, d)) placed.push_back(&d);
    for (const ComputeDevice * d : placed) {
        // The placement reports one device's compute buffers by name and its weights and context
        // only summed over the devices it placed on. With one device that sum is that device's;
        // with several it is shared out evenly, and the pool says so.
        const uint64_t n = placed.size();
        const uint64_t compute = pl.device_compute_of(d->name);
        const uint64_t fixed = pl.device_compute_bytes + pl.device_context_bytes;
        const uint64_t weights = (pl.device_bytes > fixed ? pl.device_bytes - fixed : 0) / n;
        const uint64_t context = pl.device_context_bytes / n;
        json drows = json::array();
        if (weights) drows.push_back(row_json("layers", weights, false, false));
        if (compute + context) drows.push_back(row_json("context and compute", compute + context, false, false));
        pools.push_back({{"name", d->name},
                         {"label", d->name},
                         {"cap_bytes", d->memory_total},
                         {"lockable_cap_bytes", 0},
                         {"held_bytes", weights + compute + context},
                         {"locked_bytes", 0},
                         {"estimated", n > 1},
                         {"rows", drows}});
    }
    return json{{"pools", pools}};
}

// Which phase runs where: the lanes a person asks about first.
json lanes_json(const HardwareProfile & hw, const Plan & plan) {
    const std::string host = host_name(hw);
    const ComputeDevice * whole = model_device(hw, plan);
    json tokens = json::array({whole ? whole->name : host});
    for (const ComputeDevice & d : hw.devices)
        if (has_layers(plan, d)) tokens.push_back(d.name);
    return json::array({json{{"phase", "prompt"}, {"label", "Prompt"}, {"on", prompt_devices(hw, plan)}},
                        json{{"phase", "tokens"}, {"label", "Tokens"}, {"on", tokens}}});
}

// The three groups a person reads a plan in, by who decided and what: a setting the plan decided
// from a fact (whether or not it differs from the value it had), a setting it left to the caller or
// could not measure, and the notes that are not settings at all (the regime, the ledger, each of the
// cost model's notes under its topic).
const char * decision_group(const Decision & d, bool is_param) {
    if (!is_param) return "notes";
    if (d.source == Source::Operator || d.source == Source::Unprobed) return "kept";
    return "set";
}

// The title a note is read under. A note is no parameter, so the settings table has no label for
// it; the names live here, once, so no UI keeps a table of its own. A topic this does not know is
// titled from its key, which keeps a new note readable before it is named.
std::string note_label(const std::string & knob) {
    static const struct {
        const char * knob;
        const char * label;
    } k_labels[] = {
        {"regime", "Streaming mode"},
        {"residency", "Residency"},
        {"placement", "Layer placement"},
        {"placement-cost", "Placement cost"},
        {"placement-declined", "Placement declined"},
        {"extra-offload", "Further offload"},
        {"experts", "Where experts live"},
        {"memory-ledger", "Memory use"},
        {"cache-floor", "Cache floor"},
        {"cache-off", "Cache off"},
        {"cache-lock", "Cache lock"},
        {"cache-unpriced", "Cache size"},
        {"kv-budget", "Context memory"},
        {"lossy", "Output quality"},
        {"shared-pool", "Shared memory pool"},
        {"shared-memory", "Shared memory"},
        {"storage-rate", "Storage speed"},
        {"storage-spread", "Storage consistency"},
        {"unmeasured-compute", "Compute speed"},
        {"unmeasured-refault", "Re-read cost"},
        {"unmeasured-storage", "Storage speed"},
        {"dense-pin", "Dense weights pinning"},
        {"device-crossing", "Device hop"},
        {"device-unapplied", "Device placement"},
        {"device-excluded", "Device excluded"},
        {"device-host-pointer", "Device memory access"},
    };
    for (const auto & l : k_labels)
        if (knob == l.knob) return l.label;
    std::string words = knob;
    std::replace(words.begin(), words.end(), '-', ' ');
    return sentence_case(words);
}

} // namespace

json plan_view(const HardwareProfile & hw, const Plan & plan) {
    // Decode as the plan priced it, the figures bmoe-cli --auto prints after a run, so a client can
    // set a load's measured figures beside them.
    json predicted = json::object();
    if (plan.allocation.seconds_per_token > 0) predicted["s_per_token"] = plan.allocation.seconds_per_token;
    // The worst case is the same token with nothing resident: a bound beside the prediction, never
    // divided into it (Allocation::seconds_worst_case).
    if (plan.allocation.seconds_worst_case > 0) predicted["s_per_token_worst"] = plan.allocation.seconds_worst_case;
    // The hit rate the cost model priced the token with, not a cache-to-experts ratio of our own.
    if (plan.allocation.cache_bytes > 0 && plan.allocation.cache_hit_credited > 0)
        predicted["cache_hit_pct"] = 100.0 * plan.allocation.cache_hit_credited;
    const std::string none = devices_none(hw);
    return json{{"summary", {{"sentence", summary_sentence(plan)}, {"lanes", lanes_json(hw, plan)}}},
                {"predicted", predicted},
                {"memory", memory_json(hw, plan)},
                {"devices", devices_json(hw, plan)},
                {"devices_none", none},
                {"devices_none_text", devices_none_text(none)}};
}

namespace {

// Two significant digits in plain notation: 0.0202 -> "0.020", 0.31 -> "0.31".
std::string two_significant(double v) {
    int decimals = 1 - (int) std::floor(std::log10(v));
    if (decimals < 0) decimals = 0;
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", decimals, v);
    return b;
}

// A factor between two rates: whole above 10, one decimal above 1, two significant digits below.
std::string factor_text(double f) {
    char b[48];
    if (f >= 10)
        std::snprintf(b, sizeof b, "%.0f", f);
    else if (f >= 1)
        std::snprintf(b, sizeof b, "%.1f", f);
    else
        return two_significant(f);
    return b;
}

} // namespace

std::string decode_rate_text(double tok_s) {
    if (!std::isfinite(tok_s) || tok_s <= 0) return "-";
    if (tok_s < 0.1) return two_significant(tok_s);
    char b[48];
    std::snprintf(b, sizeof b, "%.1f", tok_s);
    return b;
}

json speed_check(double predicted_s_per_token, double measured_s_per_token) {
    if (!(predicted_s_per_token > 0) || !(measured_s_per_token > 0)) return nullptr;
    const double factor = predicted_s_per_token / measured_s_per_token; // measured rate over predicted rate
    const std::string expected = decode_rate_text(1.0 / predicted_s_per_token);
    const char * tone = factor >= 1 ? "ok" : "warn";
    if (factor >= k_speed_ratio_from || factor <= 1 / k_speed_ratio_from)
        return json{{"badge", factor_text(factor) + "x"}, {"against", "the " + expected + " expected"}, {"tone", tone}};
    // As bmoe-cli prints it: positive when the run beat the plan.
    char b[48];
    std::snprintf(b, sizeof b, "%+.0f%%", 100 * (factor - 1));
    return json{{"badge", b}, {"against", "against the " + expected + " expected"}, {"tone", tone}};
}

std::string value_text(const Decision & d) {
    const std::string & v = d.value;
    if (v.empty() || v == "-") return "";
    char * end = nullptr;
    const double n = std::strtod(v.c_str(), &end);
    const bool numeric = end != v.c_str();
    const std::string rest = numeric ? std::string(end) : v;
    if (const ParamDesc * p = find_param(d.knob)) {
        for (const ParamChoice & c : p->choices)
            if (c.value == v) return c.label;
        // A value with a meaning of its own reads as that meaning: "as wide as the context", not "0 tokens".
        for (const ParamSpecial & sp : p->specials)
            if (sp.value == v) return sp.label;
        if (v == "true") return "on";
        if (v == "false") return "off";
        if (numeric && rest.empty() && p->unit == "MiB") return size_brief((uint64_t) (n * 1048576.0));
        if (numeric && rest.empty() && !p->unit.empty()) return v + " " + p->unit;
        return v;
    }
    if (numeric && rest == " MiB") return size_brief((uint64_t) (n * 1048576.0));
    // A note's value that is a word of the planner's ("experts-stream") reads as words.
    if (!numeric &&
        std::all_of(v.begin(), v.end(), [](char c) { return std::isalpha((unsigned char) c) || c == '-'; })) {
        std::string w = v;
        std::replace(w.begin(), w.end(), '-', ' ');
        return w;
    }
    return v;
}

json decision_json(const Decision & d) {
    const ParamDesc * p = find_param(d.knob);
    return {{"knob", d.knob},
            {"label", p ? p->label : note_label(d.knob)},
            {"group", decision_group(d, p != nullptr)},
            {"value", d.value},
            {"value_text", value_text(d)},
            {"source", source_name(d.source)},
            // A setting the planner's words name is the label a form shows.
            {"brief", name_params(d.brief.empty() ? d.reason : d.brief, ParamNames::Labels)},
            {"reason", name_params(d.reason, ParamNames::Labels)},
            {"compare", d.compare}};
}

namespace {

std::string rate_gibs(double gibs) {
    char b[48];
    std::snprintf(b, sizeof b, "%.1f GB/s", gibs * 1.073741824);
    return b;
}

std::string rate_mibs(double mibs) {
    char b[48];
    if (mibs >= 1024)
        std::snprintf(b, sizeof b, "%.2f GB/s", mibs * 1048576.0 / 1e9);
    else
        std::snprintf(b, sizeof b, "%.0f MB/s", mibs * 1048576.0 / 1e6);
    return b;
}

// A read's size: KiB under a MiB, where the expert slices of most models sit.
std::string request_text(uint64_t bytes) {
    char b[48];
    if (bytes < (1u << 20))
        std::snprintf(b, sizeof b, "%llu KiB", (unsigned long long) (bytes >> 10));
    else
        std::snprintf(b, sizeof b, "%.1f MiB", bytes / 1048576.0);
    return b;
}

const char * tri_text(Tri t) {
    return t == Tri::Yes ? "yes" : t == Tri::No ? "no" : "not measured";
}

std::string count_text(uint64_t n) {
    return std::to_string(n);
}

std::string device_title(const ComputeDevice & d) {
    return d.description.empty() || d.description == d.name ? d.name : d.description + " (" + d.name + ")";
}

// A stage's findings as rows of a label and a value; an unmeasured figure is left out rather than
// shown as zero, so a row is always something the stage found.
struct Found {
    json rows = json::array();
    void add(const std::string & label, const std::string & value) {
        if (!value.empty()) rows.push_back(json{{"label", label}, {"value", value}});
    }
    // A row of the decisions' path: the step it answers, or a detail a UI folds away.
    void step(const std::string & group, const std::string & label, const std::string & value, bool detail = false) {
        if (value.empty()) return;
        json r{{"label", label}, {"value", value}, {"group", group}};
        if (detail) r["detail"] = true;
        rows.push_back(std::move(r));
    }
    void bytes(const std::string & label, uint64_t b) {
        if (b > 0) add(label, size_brief(b));
    }
    void gibs(const std::string & label, double g) {
        if (g > 0) add(label, rate_gibs(g));
    }
};

} // namespace

json plan_stage_found(const std::string & step, const AutoPlan & f) {
    Found o;
    const HardwareProfile & hw = f.hw;
    const ModelProfile & m = f.model;
    if (step == "devices") {
        o.add("Machine", hw.label);
        o.bytes("Memory installed", hw.memory_installed ? hw.memory_installed : hw.memory_total);
        if (hw.n_cores) o.add("CPU cores", count_text(hw.n_cores));
        o.add("Backends", count_text(hw.backends_linked) + " built in, " + count_text(hw.backends_loaded) +
                              " loaded, " + count_text(hw.backends_placeable) + " can hold layers");
        for (const ComputeDevice & d : hw.devices) {
            std::string v = d.is_cpu ? "the processor" : "a compute device";
            if (d.usable == Tri::No) v += ", not usable" + (d.unusable_reason.empty() ? "" : ": " + d.unusable_reason);
            if (d.probed_out_of_process) v += ", asked in a process of its own";
            o.add(device_title(d), v);
        }
    } else if (step == "model") {
        if (!m.ok) {
            o.add("Could not be read", m.error.empty() ? "no reason given" : m.error);
            return o.rows;
        }
        o.add("Architecture", m.arch);
        o.bytes("File", m.file_bytes);
        o.add("Layers",
              count_text(m.n_layer) + (m.n_moe_layer ? ", " + count_text(m.n_moe_layer) + " with experts" : ""));
        if (m.is_moe)
            o.add("Experts", count_text(m.n_expert) + " per layer, " + count_text(m.n_expert_used) + " per token");
        else
            o.add("Experts", "none: not a mixture-of-experts model");
        o.bytes("Expert weights", m.expert_bytes);
        o.bytes("Everything else", m.dense_bytes);
        o.bytes("Read per token", m.token_cycle_bytes);
        if (m.projector_bytes) o.bytes("Image projector", m.projector_bytes);
        if (m.draft_file_bytes) o.bytes("Draft file", m.draft_file_bytes);
        if (!m.drafter.path.empty()) o.bytes("Draft model", m.drafter.bytes);
        o.add("Routing from an earlier run", m.hit_curve.measured ? "yes: the cache is priced on it" : "no");
        for (const ComputeDevice & d : hw.devices)
            if (!d.is_cpu && d.usable != Tri::No)
                o.add(device_title(d),
                      (d.memory_free ? size_brief(d.memory_free) + " free of " + size_brief(d.memory_total)
                                     : std::string("memory not reported")) +
                          (d.runs_expert_op == Tri::No ? ", cannot run the expert step" : ""));
    } else if (step == "compute") {
        o.gibs("Memory bandwidth", hw.host_bandwidth_gibs);
        o.gibs("Expert weights on the processor", hw.host_expert_gibs);
        o.gibs("Other weights on the processor", hw.host_dense_gibs);
        if (hw.best_threads) o.add("Best thread count", count_text(hw.best_threads));
        for (const auto & t : hw.thread_rates)
            if (t.gibs > 0) o.add(count_text(t.threads) + " threads", rate_gibs(t.gibs));
        for (const ComputeDevice & d : hw.devices) {
            if (d.is_cpu || d.usable == Tri::No) continue;
            std::string v;
            if (d.expert_gibs > 0) v = "experts " + rate_gibs(d.expert_gibs);
            if (d.dense_gibs > 0)
                v += (v.empty() ? "" : ", ") + std::string("other weights ") + rate_gibs(d.dense_gibs);
            if (d.upload_gibs > 0) v += (v.empty() ? "" : ", ") + std::string("upload ") + rate_gibs(d.upload_gibs);
            if (d.identity_ok != Tri::Unknown)
                v += (v.empty() ? "" : ", ") + std::string("same answer as the processor: ") + tri_text(d.identity_ok);
            o.add(device_title(d), v.empty() ? "not timed" : v);
        }
    } else if (step == "storage") {
        const StorageFacts & st = hw.storage;
        if (st.rate_curve.empty() && st.rate_unmapped_mibs <= 0) {
            o.add("Reads", "not measured");
            return o.rows;
        }
        o.add("Direct reads (no system cache)", tri_text(st.direct_ok));
        if (st.rate_unmapped_mibs > 0) o.add("Read rate", rate_mibs(st.rate_unmapped_mibs));
        if (st.rate_mapped_mibs > 0) o.add("Read rate, mapped file", rate_mibs(st.rate_mapped_mibs));
        if (m.expert_slice_bytes) {
            const uint32_t lanes = st.best_lanes((uint32_t) m.expert_slice_bytes);
            if (lanes) o.add("Best parallel reads", count_text(lanes));
        }
        for (const RateSample & r : st.rate_curve)
            if (r.mib_per_s > 0)
                o.add(request_text(r.request_bytes) + " reads, " + count_text(r.lanes) + " at once",
                      rate_mibs(r.mib_per_s));
        if (st.rate_spread > 0) {
            char b[48];
            // A ratio, fastest repeat over slowest: 1.00 is perfectly repeatable.
            std::snprintf(b, sizeof b, "fastest %.2fx the slowest", st.rate_spread);
            o.add("Spread between repeats", b);
        }
    } else if (step == "memory") {
        o.bytes("Memory total", hw.memory_total);
        o.bytes("Available to the run", hw.residency_budget);
        o.bytes("Can be held", hw.holdable_bytes);
        if (!hw.lockable_bytes_known)
            o.add("Can be locked", "not known");
        else
            o.bytes("Can be locked", hw.lockable_bytes);
        o.add("Under pressure, memory is", hw.anon_overflow == Overflow::Swap       ? "written to swap"
                                           : hw.anon_overflow == Overflow::Compress ? "compressed"
                                           : hw.anon_overflow == Overflow::None     ? "never taken back"
                                                                                    : "not measured");
    } else if (step == "placement") {
        const Placement & pl = f.placement;
        o.add(
            "Devices tried", f.backends.empty() ? "the processor only" : [&] {
                std::string s;
                for (const std::string & b : f.backends)
                    s += (s.empty() ? "" : ", ") + b;
                return s;
            }());
        o.add("Fitted", pl.fitted ? "yes" : "no");
        o.add("Fitter says", pl.outcome);
        if (pl.fitted) {
            o.add("Layers on devices", count_text((uint64_t) std::max(0, pl.n_gpu_layers)));
            o.bytes("Held on devices", pl.device_bytes);
            o.bytes("Held by the processor", pl.host_resident_bytes);
            if (pl.n_ctx) o.add("Context", count_text(pl.n_ctx) + " tokens");
        }
    } else if (step == "rules") {
        // The decisions as a path a person can follow: each in the step it answers, steps in the order
        // a reader asks them, decisions inside a step in the order the planner made them. Every row is
        // a decision the plan holds or a fact the probes measured; nothing here is estimated anew.
        const Plan & p = f.plan;
        o.step("Outcome", "Outcome", summary_sentence(p));
        struct Step {
            const char * title;
            std::vector<std::string> knobs;
        };
        const std::vector<Step> steps = {
            {"1. What the devices hold", {"placement", "placement-declined", "shared-pool", "device-split"}},
            {"2. The devices' memory", {"device-cache-mb", "held-whole", "shared-device", "expert-host-buffer"}},
            {"3. What the CPU holds", {"regime", "moe-stream", "cache-mb", "dense-weights"}},
            {"4. Prompts", {"prefill-device", "ubatch"}},
            {"5. Reads and compute", {"io-threads", "o-direct", "threads", "overlap"}},
        };
        // The fact the first step starts from: the model's size and the memory the devices that have
        // their own reported free.
        uint64_t free_own = 0;
        int n_own = 0;
        for (const ComputeDevice & d : hw.devices)
            if (!d.is_cpu && d.usable != Tri::No && d.shares_host_memory == Tri::No && d.memory_free) {
                free_own += d.memory_free;
                ++n_own;
            }
        const auto line = [](const Decision & d) {
            const json j = decision_json(d);
            std::string v = j["value_text"].get<std::string>();
            if (v.empty()) v = d.value;
            if (j["group"] == "kept") v = "kept " + v;
            const std::string why = !d.compare.empty() ? d.compare : j["brief"].get<std::string>();
            return std::make_pair(j["label"].get<std::string>(),
                                  v.empty() || j["group"] == "notes" ? why : v + " · " + why);
        };
        std::vector<bool> placed(p.decisions.size(), false);
        for (const Step & st : steps) {
            if (st.knobs.front() == "placement" && n_own > 0 && m.file_bytes)
                o.step(st.title, "Model, device memory free",
                       size_brief(m.file_bytes) + "; " + size_brief(free_own) + " on " + count_text(n_own) +
                           (n_own == 1 ? " device" : " devices"));
            for (size_t i = 0; i < p.decisions.size(); ++i)
                if (std::find(st.knobs.begin(), st.knobs.end(), p.decisions[i].knob) != st.knobs.end()) {
                    const auto [label, value] = line(p.decisions[i]);
                    o.step(st.title, label, value);
                    placed[i] = true;
                }
        }
        // Every other decision stays readable, folded under the details.
        for (size_t i = 0; i < p.decisions.size(); ++i)
            if (!placed[i]) {
                const auto [label, value] = line(p.decisions[i]);
                o.step("Details", label, value, true);
            }
    }
    return o.rows;
}

std::string plan_step_label(const std::string & step) {
    if (step == "devices") return "Compute devices";
    if (step == "model") return "The model";
    if (step == "compute") return "Compute rates";
    if (step == "storage") return "Storage";
    if (step == "memory") return "Memory";
    if (step == "placement") return "Placement";
    if (step == "rules") return "Decisions";
    return sentence_case(step);
}

HeldPlan held_plan(const PlanRead & r) {
    if (r.model.empty()) return HeldPlan::None;
    const bool runs = r.load_seq > 0 && r.load_model == r.model && (r.last_seq == 0 || r.last_seq == r.load_seq);
    if (runs) return HeldPlan::Runs;
    if (r.want_cached && r.last_seq > 0 && r.last_model == r.model) return HeldPlan::Last;
    return HeldPlan::None;
}

} // namespace bmoe::server
