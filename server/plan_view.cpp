#include "plan_view.h"

#include "bmoe/allocate.h"
#include "bmoe/params.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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
    // A plan that declines streaming says what the run is, in the regime's words: the decline's reason is
    // the planner's, kept in decline_reason and the decisions for whoever asks how it was worked out.
    if (plan.streaming_declined && plan.regime != Regime::Fits && plan.regime != Regime::NotMoe)
        return plan.decline_reason.empty() ? "Nothing streams from flash."
                                           : "Nothing streams from flash: " + plan.decline_reason + ".";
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

// What a device is to a person, as a code a UI picks a picture and a colour by: the processor, a
// device with memory of its own (a graphics card), or one that computes in the host's memory (an
// integrated GPU, an NPU). Read from the facts the probes measured, never from a name.
const char * device_kind(const ComputeDevice & d) {
    if (d.is_cpu) return "cpu";
    return own_memory(d) ? "card" : "shared";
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
            // A card's layers are computed where they are held, on every token as on a prompt: the
            // token lane names it (lanes_json), and so does its badge.
            const bool layers = has_layers(plan, d);
            if (layers) uses.push_back("layers");
            if (runs_prompt(d.name)) uses.push_back("prompt");
            if (layers) uses.push_back("tokens");
            if (!uses.empty()) {
                why = d.name == armed && !layers ? "Faster than the host on a prompt, with the same results."
                      : runs_prompt(d.name)      ? "Holds layers in memory of its own and computes them for every "
                                                   "token, and computes a prompt's wide matmuls, the host's weights "
                                                   "copied over for the pass."
                                            : "Holds layers in memory of its own and computes them for every token.";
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
                       {"backend", d.backend},
                       {"kind", device_kind(d)},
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

// `weights`: the row holds the model's own weights (the dense set, the expert cache, a device's
// layers), which a UI sets against the model's file; the rest is what running it takes.
json row_json(const std::string & name, uint64_t bytes, bool locked, bool in_turn, bool weights = false) {
    return {{"name", name},     {"label", sentence_case(name)}, {"bytes", bytes},
            {"locked", locked}, {"in_turn", in_turn},           {"weights", weights}};
}

// Where the run's memory goes: the ledger the planner charged, one pool per memory that is
// separate. The host's pool is the ledger; a device with memory of its own that holds layers is a
// second pool, from the placement.
json memory_json(const HardwareProfile & hw, const Plan & plan) {
    const Ledger & l = plan.allocation.ledger;
    json rows = json::array();
    for (const LedgerRow & r : l.rows)
        rows.push_back(row_json(r.name, r.bytes, r.locked, r.in_turn,
                                r.kind == LedgerKind::Dense || r.kind == LedgerKind::ExpertCache));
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
        if (weights) drows.push_back(row_json("layers", weights, false, false, true));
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

// The machine as a person reads it before any decision: its memory, what of it a model may hold
// now, its cores and its storage's read rate. The sentence is the first line of a plan's account,
// the fact every later decision starts from.
json host_json(const HardwareProfile & hw) {
    const double storage = std::max(hw.storage.rate_unmapped_mibs, hw.storage.rate_mapped_mibs);
    std::string text;
    if (hw.memory_total > 0) {
        text = "This computer has " + size_brief(hw.memory_total) + " of memory";
        text += hw.residency_budget > 0 ? "; " + size_brief(hw.residency_budget) + " of it is free for a model now."
                                        : "; what is free now could not be read.";
    }
    return json{{"memory_total", hw.memory_total}, {"memory_installed", hw.memory_installed},
                {"holdable", hw.residency_budget}, {"cores", hw.n_cores},
                {"storage_mibs", storage},         {"text", text}};
}

} // namespace

uint64_t resident_bytes(const ModelProfile & m) {
    const GroupDemand & emb = m.group(WeightGroup::Embedding);
    return m.dense_bytes - std::min(emb.row_gatherable ? emb.bytes : 0, m.dense_bytes);
}

json model_view(const ModelProfile & m) {
    json o = {{"file_bytes", m.file_bytes},
              {"arch", m.arch},
              {"n_layer", m.n_layer},
              {"n_moe_layer", m.n_moe_layer},
              {"dense_bytes", m.dense_bytes},
              {"resident_bytes", resident_bytes(m)},
              {"expert_bytes", m.expert_bytes},
              {"token_cycle_bytes", m.token_cycle_bytes},
              {"is_moe", m.is_moe},
              {"n_expert", m.n_expert},
              {"n_expert_used", m.n_expert_used},
              {"n_params", m.n_params},
              {"n_params_active", m.n_params_active}};
    o["size_text"] = params_text(m.n_params, m.n_params_active, m.file_bytes);
    return o;
}

std::string params_count_text(uint64_t n) {
    if (n == 0) return "";
    char b[32];
    const double g = (double) n / 1e9;
    if (g >= 10)
        std::snprintf(b, sizeof b, "%.0fB", g);
    else if (g >= 1)
        std::snprintf(b, sizeof b, "%.1fB", g);
    else
        std::snprintf(b, sizeof b, "%.0fM", (double) n / 1e6);
    return b;
}

double bits_per_weight(uint64_t n_params, uint64_t file_bytes) {
    return n_params > 0 ? 8.0 * (double) file_bytes / (double) n_params : 0.0;
}

std::string params_text(uint64_t n_params, uint64_t n_active, uint64_t file_bytes) {
    if (n_params == 0) return "";
    std::string s = params_count_text(n_params) + " parameters";
    if (n_active > 0 && n_active < n_params) s += ", " + params_count_text(n_active) + " of them used for each token";
    const double bpw = bits_per_weight(n_params, file_bytes);
    if (bpw > 0) {
        char b[48];
        std::snprintf(b, sizeof b, ", %.1f bits each", bpw);
        s += b;
    }
    return s;
}

namespace {

// The ledger's host pool from a plan body, or null.
const json * host_pool(const json & body) {
    const auto m = body.find("memory");
    if (m == body.end() || !m->is_object() || !m->contains("pools")) return nullptr;
    for (const json & p : (*m)["pools"])
        if (p.value("name", "") == "host") return &p;
    return nullptr;
}

double s_per_token(const json & body) {
    const auto p = body.find("predicted");
    return p != body.end() && p->is_object() ? p->value("s_per_token", 0.0) : 0.0;
}

} // namespace

json plan_effects(const json & base, const json & tried, const std::vector<std::string> & changed_keys) {
    json out = json::array();
    // Speed: the cost model's own figure for each plan, never a figure of this file's.
    const double a = s_per_token(base), b = s_per_token(tried);
    if (a > 0 && b > 0 && std::fabs(a - b) <= k_same_price * a) {
        // Not "the same speed": the price did not move because nothing in it reads the change (a thread
        // count, the context), or because it is a rate an earlier load measured with the old value.
        out.push_back({{"code", "speed"},
                       {"tone", ""},
                       {"before", 1.0 / a},
                       {"text", "The plan has no estimate of what this does to the speed."}});
    } else if (a > 0 && b > 0) {
        const double gain = a / b - 1.0; // the tried plan's rate over the base's, less one
        json e = {{"code", "speed"}, {"before", 1.0 / a}, {"after", 1.0 / b}};
        char pct[32];
        std::snprintf(pct, sizeof pct, "%.0f%%", 100.0 * std::fabs(gain));
        if (std::fabs(gain) < k_same_speed) {
            e["tone"] = "ok";
            e["text"] = "About the same speed as the automatic plan.";
        } else if (gain > 0) {
            e["tone"] = "ok";
            e["text"] = std::string("Answers about ") + pct + " faster than the automatic plan (" +
                        decode_rate_text(1.0 / b) + " against " + decode_rate_text(1.0 / a) + " tokens a second).";
        } else {
            e["tone"] = "warn";
            e["text"] = std::string("Answers about ") + pct + " slower than the automatic plan (" +
                        decode_rate_text(1.0 / b) + " against " + decode_rate_text(1.0 / a) + " tokens a second).";
        }
        out.push_back(e);
    } else if (a > 0) {
        out.push_back({{"code", "speed"}, {"tone", "warn"}, {"text", "The plan can no longer price the speed."}});
    }
    // Memory: what the tried plan holds against what this process may hold, and every device pool.
    if (const json * hp = host_pool(tried)) {
        const uint64_t held = hp->value("held_bytes", (uint64_t) 0), cap = hp->value("cap_bytes", (uint64_t) 0);
        if (cap > 0 && held > cap)
            out.push_back({{"code", "memory"},
                           {"tone", "err"},
                           {"text", "Needs " + size_brief(held) + ", more than the " + size_brief(cap) +
                                        " free for it: the system may slow everything down, or close the model."}});
        else if (cap > 0 && (double) held > k_memory_tight * (double) cap)
            out.push_back({{"code", "memory"},
                           {"tone", "warn"},
                           {"text", "Holds " + size_brief(held) + " of the " + size_brief(cap) +
                                        " free: little is left for other apps."}});
        else if (cap > 0)
            out.push_back({{"code", "memory"},
                           {"tone", "ok"},
                           {"text", "Holds " + size_brief(held) + " of the " + size_brief(cap) + " free."}});
    }
    if (tried.contains("memory"))
        for (const json & p : tried["memory"].value("pools", json::array())) {
            if (p.value("name", "") == "host") continue;
            const uint64_t held = p.value("held_bytes", (uint64_t) 0), cap = p.value("cap_bytes", (uint64_t) 0);
            if (cap > 0 && held > cap)
                out.push_back({{"code", "memory"},
                               {"tone", "err"},
                               {"text", p.value("label", std::string("A device")) + " needs " + size_brief(held) +
                                            " of its " + size_brief(cap) + ": the load may fail."}});
        }
    // Quality: a setting that changes the answers is a trade, said so whatever it does to the speed.
    for (const std::string & k : changed_keys)
        if (const ParamDesc * p = find_param(k))
            if (p->lossy)
                out.push_back(
                    {{"code", "quality"},
                     {"tone", "warn"},
                     {"text", p->label + " changes the answers themselves: faster, but not the same model."}});
    // What else moved: the decisions the rules took again around the change.
    json moved = json::array();
    const json bd = base.value("decisions", json::array()), td = tried.value("decisions", json::array());
    for (const json & t : td) {
        if (t.value("group", "") != "set") continue;
        const std::string knob = t.value("knob", "");
        if (std::find(changed_keys.begin(), changed_keys.end(), knob) != changed_keys.end()) continue;
        for (const json & d : bd)
            if (d.value("knob", "") == knob && d.value("value", "") != t.value("value", "")) {
                moved.push_back({{"knob", knob},
                                 {"label", t.value("label", knob)},
                                 {"before", d.value("value_text", d.value("value", ""))},
                                 {"after", t.value("value_text", t.value("value", ""))}});
                break;
            }
    }
    if (!moved.empty())
        out.push_back(
            {{"code", "moved"}, {"tone", ""}, {"text", "The plan moves other settings to fit it."}, {"moved", moved}});
    return out;
}

std::vector<ParamDevice> param_devices(const HardwareProfile & hw) {
    std::vector<ParamDevice> out;
    for (const ComputeDevice & d : hw.devices)
        if (d.usable != Tri::No) out.push_back({d.name, d.description, d.is_cpu, d.physical_id, d.backend, false});
    return out;
}

void name_lanes(json & decisions, const HardwareProfile & hw, const Plan & plan) {
    const std::vector<ParamChoice> labels = device_labels(param_devices(hw));
    const auto words = [&](const std::vector<std::string> & names) {
        std::string s;
        for (const std::string & n : names) {
            std::string w = n;
            for (const ParamChoice & l : labels)
                if (l.value == n) w = l.label;
            if (s.find(w) == std::string::npos) s += (s.empty() ? "" : ", ") + w;
        }
        return s;
    };
    const json lanes = lanes_json(hw, plan);
    for (json & d : decisions) {
        const std::string knob = d.value("knob", "");
        const char * phase = knob == "prefill-device" ? "prompt" : knob == "devices" ? "tokens" : nullptr;
        if (!phase) continue;
        for (const json & l : lanes)
            if (l.value("phase", "") == phase) d["now_text"] = words(l["on"].get<std::vector<std::string>>());
    }
}

void name_cache_cards(json & decisions, const HardwareProfile & hw, const Plan & plan) {
    const uint64_t cache = (uint64_t) std::max(0, plan.config.moe.device_cache_mb) << 20;
    uint64_t layers = 0;
    size_t cards = 0;
    for (const auto & e : plan.config.device_split) {
        layers += (uint64_t) std::max(0, e.second);
        cards += e.second > 0;
    }
    if (cache == 0 || cards < 2) return;
    const std::vector<ParamChoice> labels = device_labels(param_devices(hw));
    std::string shares;
    for (const auto & e : plan.config.device_split) {
        if (e.second <= 0) continue;
        std::string name = e.first;
        for (const ParamChoice & l : labels)
            if (l.value == e.first) name = l.label;
        shares += (shares.empty() ? "" : ", ") + name + " " +
                  size_brief((uint64_t) ((double) cache * (double) e.second / (double) layers));
    }
    for (json & d : decisions) {
        if (d.value("knob", "") != "device-cache-mb") continue;
        d["now_text"] = size_brief(cache) + " over " + std::to_string(cards) + " devices";
        d["brief"] = d.value("brief", "") + " Shared by the layers each holds, about: " + shares + ".";
    }
}

json settled_keys(const json & values, const json & decisions, const std::vector<std::string> & pinned) {
    const auto decided = [&](const std::string & key) {
        return std::any_of(decisions.begin(), decisions.end(), [&](const json & d) {
            const std::string group = d.value("group", "");
            return d.value("knob", "") == key && (group == "set" || group == "kept");
        });
    };
    json out = json::array();
    for (const ParamDesc & d : params()) {
        if (d.level == ParamLevel::Debug) continue;
        if (values.contains(d.key) || decided(d.key) || std::find(pinned.begin(), pinned.end(), d.key) != pinned.end())
            out.push_back(d.key);
    }
    return out;
}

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
                {"host", host_json(hw)},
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
        // Expose only basenames for paths and companion files so local directories never leak into API views.
        if (p->type == ParamType::Path || p->companion != CompanionKind::None)
            return std::filesystem::u8path(v).filename().u8string();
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
            {"unmet", d.unmet},
            {"source", source_name(d.source)},
            // A setting the planner's words name is the label a form shows.
            {"brief", name_params(d.brief.empty() ? d.reason : d.brief, ParamNames::Labels)},
            {"reason", name_params(d.reason, ParamNames::Labels)}};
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
