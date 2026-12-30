#pragma once

// How a "thinking off" request is actually honoured, decided from the model rather than from a
// table of model names. Kept separate from session.cpp so the decision is unit-testable against
// llama.cpp's bundled templates, with no model and no live session.
//
// Internal header: includes llama.cpp's `common` (not the stable public API), so it must not be
// pulled into core/include/bmoe/. See docs/seam.md.

#include "bmoe/session.h"

#include "chat.h"

#include <functional>
#include <string>
#include <vector>

namespace bmoe::detail {

// Turn a rendered turn into one that starts with the model's reasoning span already closed.
//
// This sets no markers of its own. It appends a synthetic assistant message and asks for a
// CONTENT continuation, which makes llama.cpp's own per-template handler emit whatever "reasoning
// is over, answer now" looks like for that family — `<think></think>` for the LFM2 and Qwen
// handlers, a primed `<|channel|>final<|message|>` for harmony, and so on. The engine never spells
// any of them out.
//
// The reasoning span carries whitespace, not words: a continuation is only rendered when the
// message is non-empty (`has_continuation()`), and whitespace is exactly what a template that
// implements this natively puts there (Qwen3 renders `<think>\n\n</think>` for enable_thinking
// false). Anything language-bearing would be the engine inventing content for the model.
//
// CONTENT is passed explicitly rather than AUTO: AUTO resolves a reasoning-only message to a
// REASONING continuation, which *opens* the span instead of closing it — the opposite request.
void add_no_think_prefill(common_chat_templates_inputs & inputs);

// Decide which mechanism this model's template supports, by rendering it and looking.
//
// Three renders, once per session:
//   1. enable_thinking true vs false — if the prompt changes, the template reads the flag and
//      nothing further is needed. This is the same render-and-diff llama.cpp's own template
//      analyzer performs; `common_chat_params::supports_thinking` cannot answer the question,
//      because per handler it is a hardcoded literal reporting "this model can reason", not
//      "this template reads the variable".
//   2. with the prefill applied — if that leaves the prompt untouched, nothing reaches this model
//      and the request cannot be honoured.
//   3. otherwise the prefill lands, and whether the model must OBEY it is read off the reasoning
//      tags it declares: a declared span is the model's own to open and close, so a pre-closed
//      empty one is only a suggestion (LFM2.5 ignores it — see probe_think_control); no declared
//      span means the format separates reasoning structurally and the prefill places the model
//      past it, which it cannot ignore.
//
// None means the template cannot enforce the switch. The decode budget can still close
// a reasoning span as soon as the model opens it.
//
// Fails open to Template (the pre-existing behaviour: pass the flag and let the template decide),
// because a probe that itself failed is no evidence that the flag is inert.
ThinkControl probe_think_control(const common_chat_templates * tmpls);

// The reasoning-effort levels this template renders distinctly, and the ones it raises on, as
// llama.cpp's template analyzer finds them (common_chat_templates_get_caps). Both empty for a
// template that reads no effort. Read once at open(), like the think control: the engine holds no
// list of levels of its own, so whatever it knows of a level it reads here, from the template.
struct EffortLevels {
    std::vector<std::string> levels;   // lowest to highest
    std::vector<std::string> rejected; // the template raises on these
};
EffortLevels template_effort_levels(const common_chat_templates * tmpls);

// Why `effort` cannot be passed to this template, or empty when it can: a level the template is
// known to raise on, refused with the levels it takes, as llama-server refuses it. Asked before
// rendering, so the caller answers a bad request instead of the template throwing mid-render.
std::string effort_refusal(const std::string & effort, const EffortLevels & caps);

// The level a turn goes on with: `effort`, or nothing where it is the person's setting
// (GenerateRequest::effort_from_settings) and effort_refusal would refuse it. A setting is one for every
// model, and a template that does not take it must not fail each turn; its own default holds instead.
std::string settled_effort(const std::string & effort, bool from_settings, bool think, const EffortLevels & caps);

// `render` with the level the turn goes on with (settled_effort). llama.cpp tries a template only on the levels
// it knows, and a setting is free text: where the template raises on a saved level outside those tries, the turn is
// rendered again without it. Any other throw is the caller's.
common_chat_params render_with_effort(const std::string & effort,
                                      bool from_settings,
                                      bool think,
                                      const EffortLevels & caps,
                                      const std::function<common_chat_params(const std::string & effort)> & render);

// The same answer after the template raised on a turn that passed `effort`: a level outside the
// analyzer's tries and outside the levels the template renders is what it refused, said as the
// refusal above instead of the template engine's trace. Empty when the level is not to blame.
std::string effort_raised(const std::string & effort, const EffortLevels & caps);

// The template inputs for the assistant turn that follows `messages`, with a think=false request
// honoured the way this model supports it (`ctl`, from probe_think_control). One definition for
// every caller that renders a turn, so a decision and a generation over the same conversation see
// the same prompt. Returns true when the reasoning span was closed in the prompt, i.e. the output
// starts mid-answer and there is no reasoning to parse out of it.
//
// Pass only the effort selected by resolve_thinking. An empty value leaves the template default.
bool build_turn_inputs(common_chat_templates_inputs & inputs,
                       std::vector<common_chat_msg> messages,
                       bool think,
                       ThinkControl ctl,
                       const std::string & effort = {});

struct TurnThinking {
    bool think;
    std::string effort;
    int budget;
    bool fallback;
};

// Shared by generation and prompt preview. A grammar suppressing reasoning for a turn that
// requested it is not a request for the budget fallback.
TurnThinking resolve_thinking(const GenerateRequest & req, ThinkControl ctl, const EffortLevels & caps);

} // namespace bmoe::detail
