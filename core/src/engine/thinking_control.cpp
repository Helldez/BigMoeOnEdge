#include "thinking_control.h"
#include "bmoe/log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace bmoe {

const char * think_control_name(ThinkControl c) {
    switch (c) {
    case ThinkControl::Template:
        return "template";
    case ThinkControl::Prefill:
        return "prefill";
    case ThinkControl::None:
        return "none";
    }
    return "template";
}

} // namespace bmoe

namespace bmoe::detail {

namespace {

// What a natively-supporting template puts inside the closed span. See add_no_think_prefill:
// whitespace, so the engine contributes no words to the model's own reasoning.
const char * const kEmptyReasoning = "\n\n";

// Render a one-turn conversation the way generate() renders a real one — same jinja path, same
// reasoning format — so what the probe observes is what generation will produce. The message text
// is irrelevant: templates branch on the flag, never on the words.
common_chat_params apply_probe(const common_chat_templates * tmpls, bool enable_thinking, bool prefill) {
    common_chat_msg user;
    user.role = "user";
    user.content = "hi";

    common_chat_templates_inputs inputs;
    inputs.messages = {user};
    inputs.add_generation_prompt = true;
    inputs.use_jinja = true;
    inputs.enable_thinking = enable_thinking;
    inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
    if (prefill) add_no_think_prefill(inputs);

    return common_chat_templates_apply(const_cast<common_chat_templates *>(tmpls), inputs);
}

} // namespace

void add_no_think_prefill(common_chat_templates_inputs & inputs) {
    common_chat_msg prefill;
    prefill.role = "assistant";
    prefill.reasoning_content = kEmptyReasoning;
    // content stays empty: the handler renders the closing tag and then nothing, leaving the model
    // at the first token of its answer. Nothing is appended that would have to be stripped back off.
    inputs.messages.push_back(prefill);
    inputs.continue_final_message = COMMON_CHAT_CONTINUATION_CONTENT;
}

ThinkControl probe_think_control(const common_chat_templates * tmpls) {
    if (tmpls == nullptr) return ThinkControl::Template;
    try {
        const common_chat_params off_p = apply_probe(tmpls, /*enable_thinking=*/false, /*prefill=*/false);
        const std::string off = off_p.prompt.str();
        const std::string on = apply_probe(tmpls, /*enable_thinking=*/true, /*prefill=*/false).prompt.str();
        if (on != off) return ThinkControl::Template;

        // Does the model own a reasoning span — a `<think>`-style pair it opens and closes itself?
        //
        // Both halves are needed. A declared tag alone proves nothing, because handlers publish the
        // pair for a whole family: the non-reasoning members (LFM2-8B-A1B, LFM2.5-Instruct) advertise
        // `<think>` they never emit. Requiring the template to actually USE it is the same test
        // llama.cpp applies before wiring up reasoning extraction for that family.
        const std::string src = common_chat_templates_source(tmpls);
        const bool owns_span =
            !off_p.thinking_start_tag.empty() && src.find(off_p.thinking_start_tag) != std::string::npos;

        const std::string prefilled = apply_probe(tmpls, /*enable_thinking=*/false, /*prefill=*/true).prompt.str();

        // It does, and the flag is inert. Whether the request can still be honoured depends on WHO
        // closes the span. If the prefilled render moves past the closed span into further structure
        // of the format itself — harmony ends the analysis channel and then opens the final one —
        // the model is placed in its answer section and cannot decline. If the render just ends at
        // the closing tag, closing it was only a suggestion to a model that opens its own — LFM2.5
        // reasons straight past a pre-closed empty span and emits the reasoning untagged into the
        // answer (issue #82), worse than leaving it alone. Say so instead of making it worse.
        if (owns_span) {
            if (prefilled != off) {
                size_t close_end = std::string::npos;
                for (const std::string & tag : off_p.thinking_end_tags) {
                    const size_t at = tag.empty() ? std::string::npos : prefilled.rfind(tag);
                    if (at != std::string::npos && (close_end == std::string::npos || at + tag.size() > close_end)) {
                        close_end = at + tag.size();
                    }
                }
                if (close_end != std::string::npos &&
                    prefilled.find_first_not_of(" \t\r\n", close_end) != std::string::npos) {
                    return ThinkControl::Prefill;
                }
            }
            return ThinkControl::None;
        }

        // No span of its own, and the prefill lands: reasoning is structural — a channel the format
        // itself separates — so starting the turn past that section is not something the model can
        // decline (harmony/gpt-oss).
        if (prefilled != off && off_p.thinking_start_tag.empty()) return ThinkControl::Prefill;

        // Nothing indicates this model reasons at all: no span it uses, no reasoning section to start
        // past. There is nothing to suppress, so pass the flag and add nothing — claiming it "always
        // reasons" would be a louder lie than the silence this probe exists to end.
        return ThinkControl::Template;
    } catch (const std::exception & e) {
        log_printf(LogLevel::Warn, "thinking-control probe failed (%s); assuming the template honours it", e.what());
        return ThinkControl::Template;
    }
}

EffortLevels template_effort_levels(const common_chat_templates * tmpls) {
    EffortLevels out;
    if (!tmpls) return out;
    try {
        const auto caps = common_chat_templates_get_caps(tmpls);
        if (caps.contains("reasoning_effort_levels"))
            out.levels = caps.at("reasoning_effort_levels").get<std::vector<std::string>>();
        if (caps.contains("reasoning_effort_rejected"))
            out.rejected = caps.at("reasoning_effort_rejected").get<std::vector<std::string>>();
    } catch (const std::exception & e) {
        // Nothing known of the levels: every value is passed and the template has the last word.
        log_printf(LogLevel::Warn, "reasoning-effort levels unreadable (%s); passing any level as given", e.what());
        out = {};
    }
    return out;
}

namespace {

bool listed(const std::vector<std::string> & list, const std::string & v) {
    return std::find(list.begin(), list.end(), v) != list.end();
}

} // namespace

namespace {

std::string effort_message(const std::string & effort, const EffortLevels & caps) {
    std::string all;
    for (const std::string & l : caps.levels)
        all += (all.empty() ? "" : ", ") + l;
    return "reasoning effort \"" + effort + "\" is not one this model's chat template takes" +
           (all.empty() ? std::string() : " (it takes " + all + ")");
}

} // namespace

std::string effort_refusal(const std::string & effort, const EffortLevels & caps) {
    // Only a level that would be passed can be refused: an off value is dropped where it is not listed.
    // dt:req.render.effort-refusal
    if (effort.empty() || reasoning_effort_off(effort) || !listed(caps.rejected, effort)) return {};
    return effort_message(effort, caps);
}

namespace {

// The level of a turn nobody gave one: the template's own default, or, for a turn that must stop a model
// from reasoning with no switch to do it, the level that asks for the least.
std::string unasked_effort(bool fallback, const EffortLevels & caps) {
    if (!fallback || caps.levels.empty()) return {};
    const auto it = std::find_if(caps.levels.begin(), caps.levels.end(), reasoning_effort_off);
    return it == caps.levels.end() ? caps.levels.front() : *it;
}

} // namespace

common_chat_params render_with_effort(TurnThinking & thinking,
                                      bool from_settings,
                                      const EffortLevels & caps,
                                      const std::function<common_chat_params(const std::string & effort)> & render) {
    try {
        return render(thinking.effort);
    } catch (const std::exception &) {
        const std::string raised = from_settings ? effort_raised(thinking.effort, caps) : std::string();
        // dt:req.render.effort.saved
        if (raised.empty()) throw;
        log_printf(LogLevel::Warn, "%s; it is a setting, so it is left out", raised.c_str());
    }
    thinking.effort = unasked_effort(thinking.fallback, caps);
    return render(thinking.effort);
}

std::string effort_raised(const std::string & effort, const EffortLevels & caps) {
    // The analyzer tries a fixed set of levels, so a name outside it is passed untried; when the
    // template then raises and the level is not one it renders, the level is what it refused.
    // dt:req.render.effort-raised
    if (effort.empty() || reasoning_effort_off(effort) || caps.levels.empty() || listed(caps.levels, effort)) return {};
    return effort_message(effort, caps);
}

TurnThinking resolve_thinking(const GenerateRequest & req, ThinkControl ctl, const EffortLevels & caps) {
    const auto & effort = req.reasoning_effort;
    const bool off = reasoning_effort_off(effort);
    TurnThinking out{req.think && req.grammar.empty(), {}, req.reasoning_budget, false};
    // dt:req.render.fallback
    if (!req.think && ctl == ThinkControl::None) {
        out.fallback = true;
        if (out.budget == RunConfig::reasoning_budget_unlimited) out.budget = 0;
        // A caller can ask for a particular level even when the switch is off. An unsupported
        // off word, though, is intent, not a value to send to a template that may reject it.
        if (!effort.empty() && (!off || listed(caps.levels, effort))) {
            out.effort = effort;
        } else {
            out.effort = unasked_effort(out.fallback, caps);
        }
    } else if (off ? (!out.think && listed(caps.levels, effort)) : out.think) {
        out.effort = effort;
    }
    // dt:req.render.effort.setting
    if (req.effort_from_settings) {
        const std::string refused = effort_refusal(out.effort, caps);
        if (!refused.empty()) {
            log_printf(LogLevel::Warn, "%s; it is a setting, so it is left out", refused.c_str());
            out.effort = unasked_effort(out.fallback, caps);
        }
    }
    return out;
}

bool build_turn_inputs(common_chat_templates_inputs & inputs,
                       std::vector<common_chat_msg> messages,
                       bool think,
                       ThinkControl ctl,
                       const std::string & effort) {
    inputs.messages = std::move(messages);
    inputs.add_generation_prompt = true;
    inputs.use_jinja = true;
    inputs.enable_thinking = think;
    // dt:req.render.effort
    if (!effort.empty()) inputs.chat_template_kwargs["reasoning_effort"] = nlohmann::ordered_json(effort).dump();
    // AUTO is what bakes reasoning-stripping into the generated parser grammar. It is set here,
    // before apply — the field defaults to NONE, which produces a content-only grammar that leaves
    // <think> markers in the answer no matter how the parse is wired.
    inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;

    // Many templates never read enable_thinking (LFM2.5 among them): the flag reaches the jinja
    // context, is discarded, and the model reasons anyway — the setting silently does nothing. For
    // those, close the reasoning span in the prompt instead, so the model resumes at the first token
    // of its answer with the reasoning already behind it. Which models need this was measured at
    // open() (probe_think_control), not assumed.
    // dt:req.render.no-think
    if (!think && ctl == ThinkControl::Prefill) {
        add_no_think_prefill(inputs);
        return true;
    }
    return false;
}

} // namespace bmoe::detail
