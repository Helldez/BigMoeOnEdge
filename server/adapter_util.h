// What the protocol adapters (openai_chat, openai_responses, anthropic_messages) read the same way:
// a typed field, a block's type, the call a tool result answers, a tool with no parameters, and the
// OpenAI tool choice. JSON in, the engine's ChatRequest out; no HTTP.
#pragma once

#include "chat_turn.h"
#include "json_util.h"

#include <string>
#include <vector>

namespace bmoe::server {

// The parameters of a tool that declares none: an object with no properties, as every template
// expects a tool's schema to be.
inline constexpr const char * k_empty_tool_schema = "{\"type\":\"object\",\"properties\":{}}";

// `o[k]` when `o` is an object and that field a string, else null.
const std::string * string_at(const json & o, const char * k);

// An item's or block's `type`, "" when it has none.
std::string type_of(const json & o);

// The name of the call `id` answers, the latest one in `messages` that carries that id; "" if none.
std::string tool_name_for(const std::vector<ChatMessage> & messages, const std::string & id);

// OpenAI's parallel_tool_calls and tool_choice (chat completions and Responses alike): "auto",
// "none", "required", or a named function, which the engine honours as "must call" since it can
// require a call but not which one (exact when one tool is offered, which is how clients use it).
// Left out, the engine takes what the template supports. `any_object` takes every object as a named
// function; otherwise only one whose type is "function" is. False with `err` for anything else.
bool read_openai_tool_choice(const json & body, ChatRequest & turn, bool any_object, std::string & err);

} // namespace bmoe::server
