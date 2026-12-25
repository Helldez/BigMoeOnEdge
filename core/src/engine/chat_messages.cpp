#include "chat_messages.h"

namespace bmoe::detail {

std::vector<common_chat_msg>
to_common_messages(const std::vector<ChatMessage> & messages, size_t first_kept, std::vector<ChatImage> * images) {
    std::vector<common_chat_msg> out;
    if (images) images->clear();
    out.reserve(messages.size());
    for (size_t i = 0; i < messages.size(); ++i) {
        const ChatMessage & m = messages[i];
        if (i < first_kept && m.role != "system") continue;
        if (images) images->insert(images->end(), m.images.begin(), m.images.end());
        common_chat_msg c;
        c.role = m.role;
        c.content = m.content;
        c.reasoning_content = m.reasoning;
        c.tool_call_id = m.tool_call_id;
        c.tool_name = m.name;
        c.tool_calls.reserve(m.tool_calls.size());
        for (const ChatToolCall & t : m.tool_calls) {
            common_chat_tool_call call;
            call.id = t.id;
            call.name = t.name;
            call.arguments = t.arguments;
            c.tool_calls.push_back(std::move(call));
        }
        out.push_back(std::move(c));
    }
    return out;
}

bool template_parallel_tool_calls(const common_chat_templates * tmpls) {
    if (tmpls == nullptr) return false;
    return common_chat_templates_get_caps(tmpls).value("supports_parallel_tool_calls", false);
}

void add_tools(common_chat_templates_inputs & inputs,
               const std::vector<ChatTool> & tools,
               ToolChoice choice,
               std::optional<bool> parallel,
               bool template_parallel) {
    if (tools.empty()) return;
    // llama.cpp can tell the model about a turn's tool choice in a sentence appended to the last user
    // message. The turn is held to its choice without it (a required call by the grammar; under none the parser
    // reads whatever comes as text), and it is in no history the client sends back: the next request would differ from
    // the cached one at that message, and everything after it, a whole tool loop, would be prefilled again.
    inputs.prompt_hints = false;
    inputs.tools.reserve(tools.size());
    for (const ChatTool & t : tools)
        inputs.tools.push_back({t.name, t.description, t.parameters});
    switch (choice) {
    case ToolChoice::Auto:
        inputs.tool_choice = COMMON_CHAT_TOOL_CHOICE_AUTO;
        break;
    case ToolChoice::None:
        inputs.tool_choice = COMMON_CHAT_TOOL_CHOICE_NONE;
        break;
    case ToolChoice::Required:
        inputs.tool_choice = COMMON_CHAT_TOOL_CHOICE_REQUIRED;
        break;
    }
    // llama.cpp's own default, false, holds a parser such as Qwen3.5's to one call: its grammar refuses a
    // second, and the parser keeps the first. Unless the request says, the template's capability
    // decides, as in llama-server. Only the grammar and the parser read it, not the rendered prompt, so
    // the KV prefix holds either way.
    // dt:req.render.parallel
    inputs.parallel_tool_calls = parallel.value_or(template_parallel);
}

std::vector<ChatToolCall> from_common_tool_calls(const std::vector<common_chat_tool_call> & calls) {
    std::vector<ChatToolCall> out;
    out.reserve(calls.size());
    for (const common_chat_tool_call & c : calls)
        out.push_back({c.id, c.name, c.arguments});
    return out;
}

} // namespace bmoe::detail
