// The Session facade: accessors, tokenization, chat rendering and cancel. Loading is in
// session_load / session_contexts / session_bind / session_device / session_open, evaluation in
// session_eval, a turn in session_turn and turn_*.
#include "session_impl.h"

namespace bmoe {

Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() = default;

double Session::load_seconds() const {
    return impl_->load_seconds;
}

const std::string & Session::arch() const {
    return impl_->arch;
}

int Session::n_ctx() const {
    return impl_->cfg.n_ctx;
}

int Session::n_expert_used() const {
    return impl_->n_expert_used;
}

RoutingTrace Session::routing_record() const {
    return impl_->hook ? impl_->hook->routing_record() : RoutingTrace{};
}

MeasuredKnobs Session::measured_knobs() const {
    return impl_->trials.result;
}

ThinkControl Session::think_control() const {
    return impl_->think_ctl;
}

bool Session::vision() const {
    return impl_->media && impl_->media->vision();
}

std::vector<int32_t> Session::tokenize(const std::string & text, bool add_special, bool parse_special) const {
    return common_tokenize(impl_->vocab, text, add_special, parse_special);
}

std::string Session::token_piece(int32_t token) const {
    if (token < 0 || token >= impl_->n_vocab) return "";
    return common_token_to_piece(impl_->vocab, token, /*special*/ true);
}

bool Session::detokenize(const std::vector<int32_t> & tokens, std::string & text) const {
    for (const int32_t t : tokens)
        if (t < 0 || t >= impl_->n_vocab) return false;
    std::string out(tokens.size() * 8 + 16, '\0');
    int n = llama_detokenize(impl_->vocab, tokens.data(), (int32_t) tokens.size(), out.data(), (int32_t) out.size(),
                             /*remove_special*/ false, /*unparse_special*/ true);
    if (n < 0) {
        out.resize((size_t) -n);
        n = llama_detokenize(impl_->vocab, tokens.data(), (int32_t) tokens.size(), out.data(), (int32_t) out.size(),
                             false, true);
    }
    out.resize((size_t) std::max(n, 0));
    text = std::move(out);
    return true;
}

bool Session::render_chat(const GenerateRequest & req, std::string & prompt, std::string & error) const {
    const auto & im = *impl_;
    if (!im.chat_on) {
        error = "this session was opened without chat turns: there is no template to render";
        return false;
    }
    const std::string asked_effort = req.effort_from_settings ? std::string() : req.reasoning_effort;
    try {
        // The same inputs a turn builds (Turn::render_prompt), from the request's messages alone.
        error = detail::effort_refusal(asked_effort, req.think, im.effort_levels);
        if (!error.empty()) return false;
        const auto render = [&](const std::string & effort) {
            common_chat_templates_inputs inputs;
            detail::build_turn_inputs(inputs, detail::to_common_messages(req.messages), req.think, im.think_ctl, effort,
                                      im.effort_levels);
            detail::add_tools(inputs, req.tools, req.tool_choice, req.parallel_tool_calls, im.parallel_tool_calls);
            inputs.json_schema = req.json_schema;
            return common_chat_templates_apply(im.chat_tmpls.get(), inputs);
        };
        prompt = detail::render_with_effort(req.reasoning_effort, req.effort_from_settings, req.think, im.effort_levels,
                                            render)
                     .prompt.str();
    } catch (const std::exception & e) {
        error = detail::effort_raised(asked_effort, req.think, im.effort_levels);
        if (error.empty()) error = std::string("the chat template rejected the conversation: ") + e.what();
        return false;
    }
    return true;
}

void Session::set_cache_budget_mb(int mib) {
    impl_->source.set_cache_budget((size_t) units::mib_to_bytes((uint64_t) std::max(0, mib)));
}

void Session::cancel() {
    impl_->cancel_requested.store(true, std::memory_order_relaxed);
}

} // namespace bmoe
