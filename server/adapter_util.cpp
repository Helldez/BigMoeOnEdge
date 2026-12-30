#include "adapter_util.h"

namespace bmoe::server {

const std::string * string_at(const json & o, const char * k) {
    if (!o.is_object() || !o.contains(k) || !o[k].is_string()) return nullptr;
    return o[k].get_ptr<const std::string *>();
}

std::string type_of(const json & o) {
    const std::string * t = string_at(o, "type");
    return t ? *t : "";
}

std::string tool_name_for(const std::vector<ChatMessage> & messages, const std::string & id) {
    for (auto m = messages.rbegin(); m != messages.rend(); ++m)
        for (const ChatToolCall & c : m->tool_calls)
            if (c.id == id) return c.name;
    return "";
}

bool read_openai_tool_choice(const json & body, ChatRequest & turn, bool any_object, std::string & err) {
    if (body.contains("parallel_tool_calls") && body["parallel_tool_calls"].is_boolean())
        turn.parallel_tool_calls = body["parallel_tool_calls"].get<bool>();
    if (!body.contains("tool_choice") || body["tool_choice"].is_null()) return true;
    const json & c = body["tool_choice"];
    const std::string s = c.is_string() ? c.get<std::string>() : "";
    if (s == "auto")
        turn.tool_choice = ToolChoice::Auto;
    else if (s == "none")
        turn.tool_choice = ToolChoice::None;
    else if (s == "required" || (c.is_object() && (any_object || type_of(c) == "function")))
        turn.tool_choice = ToolChoice::Required;
    else {
        err = "tool_choice must be \"auto\", \"none\", \"required\" or a function";
        return false;
    }
    return true;
}

} // namespace bmoe::server
