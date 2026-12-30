// Thinking-control tests (issue #82).
//
// The bug: turning Thinking off set enable_thinking=false and stopped there. That flag is handed
// to the model's jinja template, which is free to ignore it — LFM2.5's never reads it — so the
// prompt came out byte-identical either way and the model reasoned on, with nothing reporting that
// the setting had been dropped.
//
// Two things are asserted here, both against REAL templates from the vendored submodule (paths
// injected by CMake), with no model:
//
//   1. probe_think_control tells the regimes apart — a template that honours the flag; one that
//      ignores it but whose reasoning is structural, so the turn can start past it; and one whose
//      model owns its reasoning span and cannot be asked to skip it. Including the case that is
//      easy to get wrong: a model whose FAMILY declares reasoning tags but which never reasons
//      itself, and so must not be reported uncontrollable.
//   2. the prefill produces a prompt whose reasoning span is already CLOSED. This is the assertion
//      that matters: an opened-and-not-closed span is the opposite request, and it is exactly what
//      asking for an AUTO continuation would silently produce.
//
// This file does name `<think>`, in the LFM2.5 case only, because a test of a specific template is
// entitled to state what that template's span looks like. The ENGINE names no marker for any
// family: everything it emits comes from llama.cpp's handler for the loaded model, and every
// decision it makes reads model-supplied data (`thinking_start_tag`/`thinking_end_tag`). The
// gpt-oss expectations below take the harder route and are derived from that template's own
// thinking-on render, so a submodule bump that changes harmony's channel markers updates them with
// it instead of breaking the test.
//
// Assertions are explicit (not <cassert>) because the Release gates build with NDEBUG, which
// would compile assert() out.

#include "thinking_control.h"

#include "chat.h"
#include "common.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <fstream>
#include <sstream>
#include <string>

#if !defined(BMOE_TMPL_QWEN3) || !defined(BMOE_TMPL_LFM25) || !defined(BMOE_TMPL_GPTOSS) ||                            \
    !defined(BMOE_TMPL_LFM2) || !defined(BMOE_TMPL_LFM25_INSTRUCT) || !defined(BMOE_TMPL_GEMMA4)
#error "template paths must be defined by the build"
#endif

static int failures = 0;

static void expect(const char * name, bool ok, const std::string & detail = {}) {
    if (ok) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s%s%s\n", name, detail.empty() ? "" : "\n  ", detail.c_str());
        ++failures;
    }
}

static std::string read_file(const char * path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("[FAIL] cannot open template: %s\n", path);
        ++failures;
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static common_chat_templates_ptr load(const char * path) {
    return common_chat_templates_init(/*model*/ nullptr, read_file(path));
}

// Render one turn the way generate() does, optionally with the reasoning span closed up front.
static std::string render(const common_chat_templates * tmpls, bool think, bool prefill) {
    common_chat_msg user;
    user.role = "user";
    user.content = "hi";

    common_chat_templates_inputs inputs;
    inputs.messages = {user};
    inputs.add_generation_prompt = true;
    inputs.use_jinja = true;
    inputs.enable_thinking = think;
    inputs.reasoning_format = COMMON_REASONING_FORMAT_AUTO;
    if (prefill) bmoe::detail::add_no_think_prefill(inputs);

    return common_chat_templates_apply(const_cast<common_chat_templates *>(tmpls), inputs).prompt.str();
}

// A turn rendered as generate() renders it, with a reasoning effort.
static std::string render_effort(const common_chat_templates * tmpls,
                                 bool think,
                                 const std::string & effort,
                                 const bmoe::detail::EffortLevels & caps,
                                 common_chat_templates_inputs * out = nullptr,
                                 bool saved = false) {
    common_chat_msg user;
    user.role = "user";
    user.content = "hi";
    common_chat_templates_inputs inputs;
    bmoe::GenerateRequest req;
    req.think = think;
    req.reasoning_effort = effort;
    req.effort_from_settings = saved;
    const auto policy = bmoe::detail::resolve_thinking(req, bmoe::ThinkControl::Template, caps);
    bmoe::detail::build_turn_inputs(inputs, {user}, policy.think, bmoe::ThinkControl::Template, policy.effort);
    if (out) *out = inputs;
    return common_chat_templates_apply(const_cast<common_chat_templates *>(tmpls), inputs).prompt.str();
}

// Reasoning effort is the template's word: the engine forwards it as typed, keeps no list of levels
// and reads what it knows of a level from the template itself (llama.cpp's template caps).
static void effort_checks() {
    using bmoe::detail::EffortLevels;
    // A template that prints the level it is given, and raises on one of them: what a template that
    // reads reasoning_effort does, without naming any real model's levels.
    auto t = common_chat_templates_init(
        nullptr, "{%- for m in messages %}{{ m.role }}: {{ m.content }}\n{% endfor %}"
                 "{%- if reasoning_effort is defined %}"
                 "{%- if reasoning_effort == 'max' %}{{ raise_exception('no such effort') }}{% endif %}"
                 "effort={{ reasoning_effort }}\n{% endif %}assistant:");
    const EffortLevels caps = bmoe::detail::template_effort_levels(t.get());
    expect("effort: the template's levels are read from it", !caps.levels.empty());

    common_chat_templates_inputs in;
    const std::string xhigh = render_effort(t.get(), /*think*/ true, "xhigh", caps, &in);
    expect("effort: a level is forwarded verbatim to a turn that thinks",
           xhigh.find("effort=xhigh") != std::string::npos && in.chat_template_kwargs.count("reasoning_effort") == 1 &&
               in.chat_template_kwargs.at("reasoning_effort") == "\"xhigh\"",
           xhigh);
    const std::string unknown = render_effort(t.get(), /*think*/ true, "a-level-no-model-has", caps);
    expect("effort: a value the engine has never heard of is forwarded all the same",
           unknown.find("effort=a-level-no-model-has") != std::string::npos, unknown);
    const std::string none = render_effort(t.get(), /*think*/ true, "", caps, &in);
    expect("effort: empty passes nothing, so the template's default holds",
           none.find("effort=") == std::string::npos && in.chat_template_kwargs.count("reasoning_effort") == 0, none);
    render_effort(t.get(), /*think*/ false, "high", caps, &in);
    expect("effort: a level does not reach a turn that does not think",
           in.chat_template_kwargs.count("reasoning_effort") == 0);
    render_effort(t.get(), /*think*/ true, "off", caps, &in);
    expect("effort: an off value does not reach a turn that thinks",
           in.chat_template_kwargs.count("reasoning_effort") == 0);
    // An off value is passed only where the template lists it among its own levels (llama-server's rule).
    const bool none_listed = std::find(caps.levels.begin(), caps.levels.end(), "none") != caps.levels.end();
    render_effort(t.get(), /*think*/ false, "none", caps, &in);
    expect("effort: none reaches a turn without thinking where the template lists it",
           in.chat_template_kwargs.count("reasoning_effort") == (none_listed ? 1u : 0u));
    render_effort(t.get(), /*think*/ false, "none", EffortLevels{}, &in);
    expect("effort: none is dropped where the template does not list it",
           in.chat_template_kwargs.count("reasoning_effort") == 0);

    // A level the template raises on is refused before rendering, with the levels it takes.
    const bool max_rejected = std::find(caps.rejected.begin(), caps.rejected.end(), "max") != caps.rejected.end();
    expect("effort: a level the template raises on is read as rejected", max_rejected);
    const std::string refusal = bmoe::detail::effort_refusal("max", caps);
    expect("effort: a rejected level is refused, naming the levels taken",
           !refusal.empty() && refusal.find(caps.levels.front()) != std::string::npos, refusal);
    const auto settled = [&](const char * level, bool saved, bool think, bmoe::ThinkControl ctl) {
        bmoe::GenerateRequest req;
        req.think = think;
        req.reasoning_effort = level;
        req.effort_from_settings = saved;
        return bmoe::detail::resolve_thinking(req, ctl, caps).effort;
    };
    using bmoe::ThinkControl;
    expect("effort: a saved level the template raises on is left out, and the template's default holds",
           settled("max", /*saved*/ true, /*think*/ true, ThinkControl::Template).empty());
    expect("effort: a request's own level is never settled away, so it is refused",
           settled("max", /*saved*/ false, /*think*/ true, ThinkControl::Template) == "max");
    expect("effort: a saved level the template takes is passed",
           settled("xhigh", /*saved*/ true, /*think*/ true, ThinkControl::Template) == "xhigh");
    // Thinking off with no switch for it (ThinkControl::None): what stands in for a saved level the
    // template refuses is what that turn gets with no level at all, not the template's default.
    expect("effort: a saved level the template raises on does not undo thinking off",
           settled("max", /*saved*/ true, /*think*/ false, ThinkControl::None) ==
                   settled("", /*saved*/ false, /*think*/ false, ThinkControl::None) &&
               !settled("", /*saved*/ false, /*think*/ false, ThinkControl::None).empty());
    // A level llama.cpp does not try: the template is the first to say it takes no such thing.
    {
        const auto strict = common_chat_templates_init(
            nullptr,
            "{%- for m in messages %}{{ m.role }}:{{ m.content }}\n{% endfor %}"
            "{%- if reasoning_effort is defined %}"
            "{%- if reasoning_effort not in ['low', 'high'] %}{{ raise_exception('no such effort') }}{% endif %}"
            "effort={{ reasoning_effort }}\n{% endif %}assistant:");
        const EffortLevels known = bmoe::detail::template_effort_levels(strict.get());
        const auto turn = [&](const char * level, bool saved, bool fallback = false) {
            const auto render_at = [&](const std::string & effort) {
                common_chat_templates_inputs in;
                common_chat_msg user;
                user.role = "user";
                user.content = "hi";
                bmoe::detail::build_turn_inputs(in, {user}, true, bmoe::ThinkControl::Template, effort);
                return common_chat_templates_apply(strict.get(), in);
            };
            bmoe::detail::TurnThinking thinking{!fallback, level, fallback ? 0 : -1, fallback};
            const std::string out = bmoe::detail::render_with_effort(thinking, saved, known, render_at).prompt.str();
            expect("effort: the level reported is the one rendered",
                   thinking.effort.empty() ? out.find("effort=") == std::string::npos
                                           : out.find("effort=" + thinking.effort) != std::string::npos,
                   out);
            return out;
        };
        const std::string without = turn("ultra", /*saved*/ true);
        expect("effort: a saved level only the template refuses is left out of the turn",
               without.find("effort=") == std::string::npos && without.find("hi") != std::string::npos, without);
        expect("effort: a saved level the template takes stays",
               turn("high", /*saved*/ true).find("effort=high") != std::string::npos);
        expect("effort: where only the budget can stop reasoning, the least level stands in for it",
               turn("ultra", /*saved*/ true, /*fallback*/ true).find("effort=low") != std::string::npos);
        bool threw = false;
        try {
            turn("ultra", /*saved*/ false);
        } catch (const std::exception &) {
            threw = true;
        }
        expect("effort: the request's own level is refused, not left out", threw);
    }
    expect("effort: a level the template takes is not refused",
           bmoe::detail::effort_refusal("xhigh", caps).empty() && bmoe::detail::effort_refusal("", caps).empty());
    // A name the analyzer never tried is passed; once the template raises on it, the same refusal.
    const std::string raised = bmoe::detail::effort_raised("bogus-level", caps);
    expect("effort: an untried level the template raised on is refused, naming the levels taken",
           !raised.empty() && raised.find(caps.levels.front()) != std::string::npos, raised);
    expect("effort: a raise is not blamed on a level the template renders, an off value or no level",
           bmoe::detail::effort_raised(caps.levels.front(), caps).empty() &&
               bmoe::detail::effort_raised("none", caps).empty() && bmoe::detail::effort_raised("", caps).empty() &&
               bmoe::detail::effort_raised("bogus-level", EffortLevels{}).empty());

    // A template with no effort of its own: nothing read, and a level changes nothing it renders.
    auto plain = common_chat_templates_init(
        nullptr, "{% for m in messages %}{{ m.role }}: {{ m.content }}\n{% endfor %}assistant:");
    const EffortLevels none_caps = bmoe::detail::template_effort_levels(plain.get());
    expect("effort: a template that reads no effort lists no levels",
           none_caps.levels.empty() && none_caps.rejected.empty());
    expect("effort: and renders the same at any level",
           render_effort(plain.get(), true, "high", none_caps) == render_effort(plain.get(), true, "", none_caps));
    expect("effort: null templates read as no levels", bmoe::detail::template_effort_levels(nullptr).levels.empty());

    // A real template that reads it: gpt-oss prints its level into the system turn.
    auto oss = load(BMOE_TMPL_GPTOSS);
    const EffortLevels oss_caps = bmoe::detail::template_effort_levels(oss.get());
    // A setting saved for another model, at a level gpt-oss does not have, costs a turn nothing.
    expect("gpt-oss: a saved level it does not take leaves its own default",
           render_effort(oss.get(), true, "max", oss_caps, nullptr, /*saved*/ true) ==
               render_effort(oss.get(), true, "", oss_caps));
    const std::string oss_default = render_effort(oss.get(), true, "", oss_caps);
    const std::string oss_low = render_effort(oss.get(), true, "low", oss_caps);
    expect("gpt-oss: reads reasoning_effort", !oss_caps.levels.empty());
    expect("gpt-oss: the level given replaces the template's default",
           oss_low != oss_default && oss_low.find("Reasoning: low") != std::string::npos);
}

// The check that the rejected logit-level attempt could not make: is the reasoning span CLOSED?
//
// The closing marker is not named here — it is taken from the same template's thinking-on render,
// which is where the model is left mid-reasoning. A prefilled prompt must contain that marker (the
// span was closed) and must end at or after it (nothing reopens afterwards).
static void expect_span_closed(const char * name, const common_chat_templates * tmpls, const char * close_marker) {
    const std::string prefilled = render(tmpls, /*think*/ false, /*prefill*/ true);
    const size_t at = prefilled.rfind(close_marker);
    if (at == std::string::npos) {
        expect(name, false, "prefilled prompt never closes the reasoning span:\n  " + prefilled);
        return;
    }
    // Only whitespace and the answer-channel header may follow: what must NOT follow is a fresh
    // opening of the span, which would leave the model reasoning again.
    const std::string tail = prefilled.substr(at + std::char_traits<char>::length(close_marker));
    expect(name, tail.find("<think>") == std::string::npos, "span reopens after closing:\n  " + prefilled);
}

static void fallback_checks() {
    using namespace bmoe;
    using detail::resolve_thinking;
    const detail::EffortLevels levels{{"low", "high", "max"}, {"none", "minimal"}};
    GenerateRequest req;
    req.think = false;
    for (const auto & effort : {"", "none", "off"}) {
        req.reasoning_effort = effort;
        const auto fallback = resolve_thinking(req, ThinkControl::None, levels);
        expect("off without a supported off level uses zero and the lowest level",
               fallback.fallback && !fallback.think && fallback.effort == "low" && fallback.budget == 0);
    }
    expect("off uses an advertised off level",
           resolve_thinking(req, ThinkControl::None, {{"none", "low"}, {}}).effort == "none");
    expect("no levels means no invented keyword", resolve_thinking(req, ThinkControl::None, {}).effort.empty());
    req.reasoning_effort = "high";
    for (int budget : {0, 128}) {
        req.reasoning_budget = budget;
        const auto out = resolve_thinking(req, ThinkControl::None, levels);
        expect("explicit effort and budget survive the fallback",
               !out.think && out.budget == budget && out.effort == "high");
    }
    req.reasoning_effort = "minimal";
    expect("a native switch still drops an irrelevant rejected level",
           resolve_thinking(req, ThinkControl::Template, levels).effort.empty());
    const auto bad = resolve_thinking(req, ThinkControl::None, levels);
    expect("a rejected explicit level is still refused", !detail::effort_refusal(bad.effort, levels).empty());
    req = GenerateRequest{};
    req.think = true;
    const auto on = resolve_thinking(req, ThinkControl::None, levels);
    expect("thinking on keeps the template default", on.think && !on.fallback && on.budget == -1 && on.effort.empty());
    req.grammar = "root ::= \"x\"";
    const auto grammar = resolve_thinking(req, ThinkControl::None, levels);
    expect("grammar alone does not request a fallback", !grammar.think && !grammar.fallback && grammar.budget == -1);

    for (const char * path : {BMOE_TMPL_QWEN3, BMOE_TMPL_GPTOSS}) {
        auto t = load(path);
        const auto ctl = detail::probe_think_control(t.get());
        req = GenerateRequest{};
        req.think = false;
        const auto out = resolve_thinking(req, ctl, detail::template_effort_levels(t.get()));
        common_chat_msg user;
        user.role = "user";
        user.content = "hi";
        common_chat_templates_inputs inputs;
        detail::build_turn_inputs(inputs, {user}, out.think, ctl, out.effort);
        expect("template and prefill prompts stay byte-identical",
               !out.fallback && out.budget == -1 &&
                   common_chat_templates_apply(t.get(), inputs).prompt.str() ==
                       render(t.get(), false, ctl == ThinkControl::Prefill));
    }
}

int main() {
    try {
        // Qwen3 reads enable_thinking (it renders its own closed <think></think> when false), so the
        // flag alone is the whole mechanism and the engine must add nothing.
        {
            auto t = load(BMOE_TMPL_QWEN3);
            expect("qwen3: template honours enable_thinking",
                   bmoe::detail::probe_think_control(t.get()) == bmoe::ThinkControl::Template);
        }

        // LFM2.5 — the model from issue #82. Its template never mentions enable_thinking, so both
        // renders are identical. The continuation hook does land (the span below really is closed),
        // but LFM2.5 declares <think>/</think>, so the closed span is only a suggestion to a model
        // that owns its own reasoning tags — and measured on-device it reasons straight past it,
        // untagged, into the answer. Reported as uncontrollable rather than made worse.
        {
            auto t = load(BMOE_TMPL_LFM25);
            expect("lfm2.5: flag is inert in the template", render(t.get(), /*think*/ true, /*prefill*/ false) ==
                                                                render(t.get(), /*think*/ false, /*prefill*/ false));
            expect("lfm2.5: probed as none (declares its own reasoning tags)",
                   bmoe::detail::probe_think_control(t.get()) == bmoe::ThinkControl::None);
            // The prefill itself is well-formed — this is why "none" is a statement about the
            // MODEL, not about a mechanism that failed to render.
            expect_span_closed("lfm2.5: the prefill would close the span correctly", t.get(), "</think>");
        }

        // gpt-oss / harmony. Its template ignores the flag too, and it declares thinking tags —
        // but reasoning is a channel the format separates structurally: the prefilled render closes
        // the analysis channel and opens the final one, so priming past it is not something the
        // model can decline. This is the case the engine used to carry as two hardcoded harmony
        // marker strings in the decode path.
        {
            auto t = load(BMOE_TMPL_GPTOSS);
            expect("gpt-oss: probed as prefill",
                   bmoe::detail::probe_think_control(t.get()) == bmoe::ThinkControl::Prefill);

            const std::string prefilled = render(t.get(), /*think*/ false, /*prefill*/ true);
            const std::string thinking = render(t.get(), /*think*/ true, /*prefill*/ false);
            // Derived, not asserted as a constant: whatever channel the plain render leaves the
            // model in, the prefilled one must have moved past it to a different, later one.
            expect("gpt-oss: prefill moves past the reasoning channel",
                   prefilled != thinking && prefilled.size() > thinking.size());
        }

        // The non-reasoning members of the same family. Their handler publishes <think>/</think> for
        // the family as a whole, but these templates never emit it, so the models never reason.
        // Reporting them uncontrollable would tell the user "this model always reasons" about a model
        // that never does — and disable a control that was simply moot. They must come out as
        // Template: the flag is passed, and there is nothing to suppress.
        for (const char * p : {BMOE_TMPL_LFM2, BMOE_TMPL_LFM25_INSTRUCT}) {
            auto t = load(p);
            const std::string name = std::string("non-reasoning lfm variant is not reported uncontrollable: ") + p;
            expect(name.c_str(), bmoe::detail::probe_think_control(t.get()) == bmoe::ThinkControl::Template);
        }

        // Gemma 4 reads enable_thinking, so it never reaches the tag test at all — pinned because it
        // ships in the app catalog and declares a thinking tag of its own.
        {
            auto t = load(BMOE_TMPL_GEMMA4);
            expect("gemma4: template honours enable_thinking",
                   bmoe::detail::probe_think_control(t.get()) == bmoe::ThinkControl::Template);
        }

        // A template with no reasoning of any kind. Nothing to suppress, so nothing to report: None
        // is reserved for models that demonstrably DO reason and cannot be stopped.
        {
            auto t = common_chat_templates_init(
                nullptr, "{% for m in messages %}{{ m.role }}: {{ m.content }}\n{% endfor %}assistant:");
            expect("plain template: nothing to suppress, so not reported uncontrollable",
                   bmoe::detail::probe_think_control(t.get()) == bmoe::ThinkControl::Template);
        }

        // A probe that could not run is no evidence the flag is inert: fail open to the
        // pre-existing behaviour rather than declaring the model uncontrollable.
        expect("null templates: fails open to template",
               bmoe::detail::probe_think_control(nullptr) == bmoe::ThinkControl::Template);

        expect("names are stable",
               std::string(bmoe::think_control_name(bmoe::ThinkControl::Prefill)) == "prefill" &&
                   std::string(bmoe::think_control_name(bmoe::ThinkControl::None)) == "none" &&
                   std::string(bmoe::think_control_name(bmoe::ThinkControl::Template)) == "template");

        effort_checks();
        fallback_checks();
    } catch (const std::exception & e) {
        std::printf("[FAIL] unexpected exception: %s\n", e.what());
        ++failures;
    }

    std::printf(failures == 0 ? "\nthink control: all checks passed\n" : "\nthink control: %d check(s) failed\n",
                failures);
    return failures == 0 ? 0 : 1;
}
