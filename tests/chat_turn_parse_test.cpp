// A turn read back the way the session reads it, for every template family llama.cpp vendors with
// its vocabulary: the template rendered over the vocabulary (as a loaded model gives it), the
// model's output carried with the id of each token (`gen_in` in session_turn.h), the parse that splits
// reasoning from answer. A template's parser built over a vocabulary may match its markers by token
// id: v0.51.0 handed it text alone, and Gemma 4's turn header and empty reasoning span showed in
// every answer. Text-only checks (chat_messages_test) could not see it; this one runs on every
// submodule bump, since that is where the parser's rules change.
//
// Agnostic by construction: a fixture is a (template, vocabulary) pair and nothing else. What the
// model writes is the template's own rendering of the turn, so a new family is one row.
#include "bmoe/chat.h"
#include "chat_messages.h"
#include "chat_parse.h"
#include "common.h"
#include "llama.h"
#include "thinking_control.h"

#include <cstdio>
#include <algorithm>
#include <chrono>
#include <optional>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace bmoe;

namespace {

int failures = 0;

void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

std::string read_file(const std::string & path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct Fixture {
    std::string name;
    std::string tmpl;  // a template file, or empty for the one the vocabulary's file carries
    std::string vocab; // a vocab-only file, or any model file (only its vocabulary is read)
};

// What the model writes for `reply`, as the session holds it: the template's own rendering of the
// conversation with that assistant turn, past the prompt that asks for it, up to the first
// end-of-generation token (where the session stops reading), each piece with its token's id. No
// family's syntax is written here: answer, reasoning span and call are the template's.
struct Turn {
    common_chat_params cp; // the prompt the session would send
    std::string text;      // what the model writes
    common_chat_input out; // the same, with its token ids
};

Turn model_turn(const common_chat_templates * tmpls,
                const llama_vocab * vocab,
                const std::vector<ChatMessage> & ask,
                const std::vector<ChatTool> & tools,
                const ChatMessage & reply,
                bool think) {
    Turn t;
    common_chat_templates_inputs in_ask, in_done;
    std::vector<ChatMessage> done = ask;
    done.push_back(reply);
    detail::build_turn_inputs(in_ask, detail::to_common_messages(ask), think, ThinkControl::Template);
    detail::build_turn_inputs(in_done, detail::to_common_messages(done), think, ThinkControl::Template);
    detail::add_tools(in_ask, tools, ToolChoice::Auto, std::nullopt, true);
    detail::add_tools(in_done, tools, ToolChoice::Auto, std::nullopt, true);
    in_done.add_generation_prompt = false;
    t.cp = common_chat_templates_apply(tmpls, in_ask);
    const std::string before = t.cp.prompt.str();
    const std::string full = common_chat_templates_apply(tmpls, in_done).prompt.str();
    // The prompt ends with the generation prompt; the turn as history renders may repeat all of it
    // or only its head (a template that opens an empty reasoning span for the next answer does not
    // keep it in the history), and what it shares is the prompt's, not the model's.
    const std::string & gp = t.cp.generation_prompt;
    const std::string head = before.substr(0, before.size() - std::min(before.size(), gp.size()));
    if (full.compare(0, head.size(), head) != 0) return t;
    std::string turn = full.substr(head.size());
    size_t shared = 0;
    while (shared < turn.size() && shared < gp.size() && turn[shared] == gp[shared])
        ++shared;
    // Whole lines only: two markers may share their first characters (`<|`) and not be one.
    if (shared < gp.size()) {
        const size_t nl = turn.rfind('\n', shared == 0 ? 0 : shared - 1);
        shared = (nl == std::string::npos || nl >= shared) ? 0 : nl + 1;
    }
    for (llama_token tok : common_tokenize(vocab, turn.substr(shared), false, true)) {
        if (llama_vocab_is_eog(vocab, tok)) break;
        t.out.append(common_token_to_piece(vocab, tok, true), tok);
    }
    t.text = t.out.text;
    return t;
}

common_chat_msg parse(const Turn & t, const llama_vocab * vocab, const std::string & tag) {
    try {
        return common_chat_parse(t.out, /*is_partial*/ false, detail::build_parse_params(t.cp, vocab));
    } catch (const std::exception & e) {
        std::printf("  %s: %s\n", tag.c_str(), e.what());
        return {};
    }
}

bool blank(const std::string & s) {
    return s.find_first_not_of(" \n") == std::string::npos;
}

bool trimmed_eq(std::string a, const std::string & b) {
    while (!a.empty() && (a.back() == '\n' || a.back() == ' '))
        a.pop_back();
    size_t i = 0;
    while (i < a.size() && (a[i] == '\n' || a[i] == ' '))
        ++i;
    return a.substr(i) == b;
}

void run(const Fixture & fx) {
    llama_model_params mp = llama_model_default_params();
    mp.vocab_only = true;
    llama_model * model = llama_model_load_from_file(fx.vocab.c_str(), mp);
    const char * own = model ? llama_model_chat_template(model, nullptr) : nullptr;
    const std::string tmpl = fx.tmpl.empty() ? std::string(own ? own : "") : read_file(fx.tmpl);
    check(!tmpl.empty() && model != nullptr, fx.name + ": the template and vocabulary load");
    if (tmpl.empty() || !model) return;
    const llama_vocab * vocab = llama_model_get_vocab(model);
    auto tmpls = common_chat_templates_init(model, tmpl);

    const std::string answer = "The capital of Italy is Rome.";
    const std::string reasoning = "The user asks for a capital.";
    const std::vector<ChatMessage> ask = {{"user", "What is the capital of Italy?", "", {}, "", ""}};
    for (const bool think : {false, true}) {
        const std::string tag = fx.name + (think ? ", thinking" : ", no thinking");
        ChatMessage reply{"assistant", answer, think ? reasoning : "", {}, "", ""};
        const Turn t = model_turn(tmpls.get(), vocab, ask, {}, reply, think);
        check(!t.text.empty(), tag + ": the template renders the answer");
        const common_chat_msg msg = parse(t, vocab, tag);
        check(trimmed_eq(msg.content, answer),
              tag + ": the answer is the model's words alone (got \"" + msg.content.substr(0, 80) + "\")");
        // Reasoning is checked where the template writes it into the turn; some keep only the answer.
        if (think && t.text.find(reasoning) != std::string::npos)
            check(trimmed_eq(msg.reasoning_content, reasoning), tag + ": the reasoning is split off");
        else
            check(blank(msg.reasoning_content), tag + ": no reasoning is shown");
    }

    // A call to a tool, where the template writes calls at all.
    const std::vector<ChatTool> tools = {
        {"read_file", "Read a file",
         R"j({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})j"}};
    const std::vector<ChatMessage> ask_file = {{"user", "What is in calc.py?", "", {}, "", ""}};
    const ChatMessage call{"assistant", "", "", {{"call_1", "read_file", R"j({"path":"calc.py"})j"}}, "", ""};
    const Turn t = model_turn(tmpls.get(), vocab, ask_file, tools, call, false);
    if (t.text.find("calc.py") == std::string::npos) {
        std::printf("  %s: the template writes no tool call; not checked\n", fx.name.c_str());
    } else {
        const common_chat_msg msg = parse(t, vocab, fx.name);
        check(msg.tool_calls.size() == 1 && msg.tool_calls[0].name == "read_file" &&
                  msg.tool_calls[0].arguments.find("calc.py") != std::string::npos && blank(msg.content),
              fx.name + ": the call is read back as a call, with nothing left in the answer (got " +
                  std::to_string(msg.tool_calls.size()) + " call(s), answer \"" + msg.content.substr(0, 60) + "\")");
    }
    // The template's tool grammar over that same turn, as the session runs it: armed from the
    // generation prompt, every token of the call allowed and taken, still on at the end. Several
    // templates turned their grammar from lazy to on-from-the-first-token in v0.51.0; a walk that
    // refused the prompt or a token would switch it off for every tool turn, with a warning only.
    for (const bool think : {false, true}) {
        const std::string tag = fx.name + (think ? ", thinking" : ", no thinking");
        ChatMessage reply = call;
        if (think) reply.reasoning = "The user wants the file read.";
        const Turn tt = model_turn(tmpls.get(), vocab, ask_file, tools, reply, think);
        if (tt.text.find("calc.py") == std::string::npos || tt.cp.grammar.empty()) continue;
        detail::ToolGrammar g;
        std::string err;
        const bool armed = g.init(tt.cp, vocab, err);
        check(armed && g.active(), tag + ": the tool grammar arms" + (err.empty() ? "" : " (" + err + ")"));
        if (!armed || !g.active()) continue;
        size_t refused = std::string::npos, n = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (llama_token tok : tt.out.tokens) {
            if (tok == LLAMA_TOKEN_NULL) continue;
            if (refused == std::string::npos && !g.allows(tok)) refused = n;
            g.accept(tok);
            ++n;
        }
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        check(refused == std::string::npos && g.active(),
              tag + ": the grammar takes the template's own call, token by token" +
                  (refused == std::string::npos ? "" : " (refused token " + std::to_string(refused) + ")"));
        std::printf("  %s: %zu tokens through the grammar, %.0f us each%s\n", tag.c_str(), n, n ? us / n : 0.0,
                    tt.cp.grammar_lazy ? " (lazy)" : " (on from the first token)");
    }
    llama_model_free(model);
}

} // namespace

// With arguments, the families of those model files instead (their own template, their vocabulary
// only, so a large file reads in a moment): on a bump, run it over the models at hand as well.
int main(int argc, char ** argv) {
    llama_backend_init();
    std::vector<Fixture> fixtures;
    for (int i = 1; i < argc; ++i)
        fixtures.push_back({argv[i], "", argv[i]});
    if (fixtures.empty()) {
        const std::string t = BMOE_TEMPLATES_DIR, m = BMOE_MODELS_DIR;
        // A row per family llama.cpp vendors both files for. Paths, not rules: what is checked is the same.
        fixtures = {
            {"Gemma 4", t + "/google-gemma-4-31B-it.jinja", m + "/ggml-vocab-gemma-4.gguf"},
            {"Qwen 3.5", t + "/Qwen3.5-4B.jinja", m + "/ggml-vocab-qwen35.gguf"},
            {"Qwen 3", t + "/Qwen-Qwen3-0.6B.jinja", m + "/ggml-vocab-qwen2.gguf"},
        };
    }
    for (const Fixture & fx : fixtures)
        run(fx);
    llama_backend_free();
    std::printf(failures ? "%d chat turn check(s) failed\n" : "all chat turn checks passed\n", failures);
    return failures ? 1 : 0;
}
