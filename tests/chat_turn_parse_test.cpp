// A turn read back the way the session reads it, for every template family llama.cpp vendors with
// its vocabulary: the template rendered over the vocabulary (as a loaded model gives it), the
// model's output carried with the id of each token (`gen_in` in session.cpp), the parse that splits
// reasoning from answer. A template's parser built over a vocabulary may match its markers by token
// id: v0.51.0 handed it text alone, and Gemma 4's turn header and empty reasoning span showed in
// every answer. Text-only checks (chat_messages_test) could not see it; this one runs on every
// submodule bump, since that is where the parser's rules change.
//
// Agnostic by construction: a fixture is a (template, vocabulary) pair and nothing else. The output
// is built from the reasoning tags the applied template itself declares, so a new family is one row.
#include "bmoe/chat.h"
#include "chat_messages.h"
#include "chat_parse.h"
#include "common.h"
#include "llama.h"
#include "thinking_control.h"

#include <cstdio>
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
    const char * name;
    const char * tmpl;
    const char * vocab;
};

// What a model writes, as the session holds it: each token's piece with its id.
common_chat_input as_generated(const llama_vocab * vocab, const std::string & text) {
    common_chat_input in;
    for (llama_token t : common_tokenize(vocab, text, /*add_special*/ false, /*parse_special*/ true))
        in.append(common_token_to_piece(vocab, t, /*special*/ true), t);
    return in;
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
    const std::string tmpl = read_file(fx.tmpl);
    llama_model_params mp = llama_model_default_params();
    mp.vocab_only = true;
    llama_model * model = llama_model_load_from_file(fx.vocab, mp);
    check(!tmpl.empty() && model != nullptr, std::string(fx.name) + ": the vendored template and vocabulary load");
    if (tmpl.empty() || !model) return;
    const llama_vocab * vocab = llama_model_get_vocab(model);
    auto tmpls = common_chat_templates_init(model, tmpl);

    const std::string answer = "The capital of Italy is Rome.";
    const std::string reasoning = "The user asks for a capital.";
    for (const bool think : {false, true}) {
        const std::string tag = std::string(fx.name) + (think ? ", thinking" : ", no thinking");
        common_chat_templates_inputs inputs;
        std::vector<ChatMessage> convo = {{"user", "What is the capital of Italy?", "", {}, "", ""}};
        detail::build_turn_inputs(inputs, detail::to_common_messages(convo), think, ThinkControl::Template);
        const common_chat_params cp = common_chat_templates_apply(tmpls.get(), inputs);
        const common_chat_parser_params pp = detail::build_parse_params(cp, vocab);

        // The model's turn in the template's own reasoning syntax: the span opened here unless the
        // generation prompt already opened it.
        std::string out = answer;
        const bool spans = think && !cp.thinking_start_tag.empty() && !cp.thinking_end_tags.empty();
        if (spans) {
            std::string gp = cp.generation_prompt;
            while (!gp.empty() && (gp.back() == '\n' || gp.back() == ' '))
                gp.pop_back();
            std::string start = cp.thinking_start_tag;
            while (!start.empty() && (start.back() == '\n' || start.back() == ' '))
                start.pop_back();
            const bool opened =
                gp.size() >= start.size() && gp.compare(gp.size() - start.size(), start.size(), start) == 0;
            out = (opened ? "" : cp.thinking_start_tag) + reasoning + cp.thinking_end_tags.front() + answer;
        }
        common_chat_msg msg;
        bool parsed = true;
        try {
            msg = common_chat_parse(as_generated(vocab, out), /*is_partial*/ false, pp);
        } catch (const std::exception & e) {
            parsed = false;
            std::printf("  %s: %s\n", tag.c_str(), e.what());
        }
        check(parsed && trimmed_eq(msg.content, answer),
              tag + ": the answer is the model's words alone (got \"" + msg.content.substr(0, 80) + "\")");
        if (spans)
            check(trimmed_eq(msg.reasoning_content, reasoning), tag + ": the reasoning is split off");
        else
            check(msg.reasoning_content.find_first_not_of(" \n") == std::string::npos, tag + ": no reasoning is shown");
    }
    llama_model_free(model);
}

} // namespace

int main() {
    llama_backend_init();
    const std::string t = BMOE_TEMPLATES_DIR, m = BMOE_MODELS_DIR;
    // A row per family llama.cpp vendors both files for. Paths, not rules: what is checked is the same.
    const std::string gemma4_t = t + "/google-gemma-4-31B-it.jinja", gemma4_v = m + "/ggml-vocab-gemma-4.gguf";
    const std::string qwen35_t = t + "/Qwen3.5-4B.jinja", qwen35_v = m + "/ggml-vocab-qwen35.gguf";
    const std::string qwen3_t = t + "/Qwen-Qwen3-0.6B.jinja", qwen2_v = m + "/ggml-vocab-qwen2.gguf";
    const Fixture fixtures[] = {
        {"Gemma 4", gemma4_t.c_str(), gemma4_v.c_str()},
        {"Qwen 3.5", qwen35_t.c_str(), qwen35_v.c_str()},
        {"Qwen 3", qwen3_t.c_str(), qwen2_v.c_str()},
    };
    for (const Fixture & fx : fixtures)
        run(fx);
    llama_backend_free();
    std::printf(failures ? "%d chat turn check(s) failed\n" : "all chat turn checks passed\n", failures);
    return failures ? 1 : 0;
}
