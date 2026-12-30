#include "openai_chat.h"
#include "param_keys.h"
#include "adapter_util.h"
#include "image_part.h"
#include "llama_compat.h"
#include "text_util.h"
#include "request_sampling.h"

#include <algorithm>

namespace bmoe::server {

namespace {

// A field that must be a string when present. Read through here, never with value(k, ""): that
// throws on a number or an object, and a client's wrong type is a 400, not a server fault.
bool string_field(const json & o, const char * k, const std::string & if_absent, std::string & out) {
    if (!o.contains(k) || o[k].is_null()) {
        out = if_absent;
        return true;
    }
    if (!o[k].is_string()) return false;
    out = o[k].get<std::string>();
    return true;
}

// A message's content: a string, an array of parts, or null (an assistant turn that only calls
// tools has no content). Text parts concatenate; an image_url part (a data URL) becomes one of the
// message's images, placed in the text by its marker. Anything else is refused, not dropped.
bool message_content(const json & content, ChatMessage & out, std::string & err) {
    out.content.clear();
    out.images.clear();
    if (content.is_null()) return true;
    if (content.is_string()) {
        out.content = content.get<std::string>();
        return true;
    }
    if (!content.is_array()) {
        err = "message content must be a string or an array of parts";
        return false;
    }
    for (const json & part : content) {
        std::string type;
        if (!part.is_object() || !string_field(part, "type", "", type)) {
            err = "every content part needs a type";
            return false;
        }
        if (type == "text" && part.contains("text") && part["text"].is_string()) {
            out.content += part["text"].get<std::string>();
        } else if (type == "image_url") {
            const json & iu = part.value("image_url", json());
            const std::string url = iu.is_string() ? iu.get<std::string>() : iu.is_object() ? iu.value("url", "") : "";
            ChatImage img;
            if (!image_from_data_url(url, img, err)) return false;
            place_images(out.content, 1);
            out.images.push_back(std::move(img));
        } else if (type == "input_audio" || type == "file") {
            err = "this server reads text and images: a " + type + " part cannot be answered";
            return false;
        } else {
            err = "unsupported content part type '" + type + "'";
            return false;
        }
    }
    return true;
}

// JSON a client may send either as an object or already serialized, as the text the engine carries.
std::string json_text(const json & v, const char * if_absent) {
    if (v.is_null()) return if_absent;
    if (v.is_string()) return v.get<std::string>();
    return v.dump();
}

bool parse_message(const json & m, ChatMessage & out, std::string & err) {
    if (!m.is_object()) {
        err = "every message must be an object";
        return false;
    }
    if (!string_field(m, "role", "", out.role)) {
        err = "a message role must be a string";
        return false;
    }
    if (out.role == "developer") out.role = "system"; // the newer OpenAI name for the same thing
    if (out.role != "system" && out.role != "user" && out.role != "assistant" && out.role != "tool") {
        err = "unsupported message role '" + out.role + "' (system, user, assistant and tool are)";
        return false;
    }
    if (!message_content(m.value("content", json()), out, err)) return false;
    if (!images_allowed(out, err)) return false;
    if (m.contains("reasoning_content") && m["reasoning_content"].is_string())
        out.reasoning = m["reasoning_content"].get<std::string>();
    if (out.role == "tool") {
        if (m.contains("tool_call_id") && m["tool_call_id"].is_string())
            out.tool_call_id = m["tool_call_id"].get<std::string>();
        if (m.contains("name") && m["name"].is_string()) out.name = m["name"].get<std::string>();
    }
    if (out.role == "assistant" && m.contains("tool_calls") && !m["tool_calls"].is_null()) {
        if (!m["tool_calls"].is_array()) {
            err = "tool_calls must be an array";
            return false;
        }
        for (const json & c : m["tool_calls"]) {
            const json fn = c.is_object() ? c.value("function", json()) : json();
            if (!fn.is_object() || !fn.contains("name") || !fn["name"].is_string()) {
                err = "every tool call needs a function with a name";
                return false;
            }
            ChatToolCall call;
            call.id = c.contains("id") && c["id"].is_string() ? c["id"].get<std::string>() : "";
            call.name = fn["name"].get<std::string>();
            call.arguments = json_text(fn.value("arguments", json()), "{}");
            out.tool_calls.push_back(std::move(call));
        }
    }
    return true;
}

bool parse_tools(const json & body, ChatRequest & turn, std::string & err) {
    if (!body.contains("tools") || body["tools"].is_null()) return true;
    if (!body["tools"].is_array()) {
        err = "tools must be an array";
        return false;
    }
    for (const json & t : body["tools"]) {
        const json fn = t.is_object() ? t.value("function", json()) : json();
        std::string type;
        if (!t.is_object() || !string_field(t, "type", "function", type) || type != "function" || !fn.is_object() ||
            !fn.contains("name") || !fn["name"].is_string()) {
            err = "every tool must be {type: \"function\", function: {name, ...}}";
            return false;
        }
        ChatTool tool;
        tool.name = fn["name"].get<std::string>();
        if (fn.contains("description") && fn["description"].is_string())
            tool.description = fn["description"].get<std::string>();
        tool.parameters = json_text(fn.value("parameters", json()), k_empty_tool_schema);
        turn.tools.push_back(std::move(tool));
    }
    return true;
}

bool parse_tool_choice(const json & body, ChatRequest & turn, std::string & err) {
    return read_openai_tool_choice(body, turn, /*any_object*/ true, err);
}

bool parse_response_format(const json & body, ChatRequest & turn, std::string & err) {
    turn.json_schema.clear();
    json schema;
    const auto read_schema = [&](const json & source, const char * key, const char * name, const json & fallback) {
        if (!source.contains(key) || source[key].is_null()) {
            schema = fallback;
            return true;
        }
        if (!source[key].is_object()) {
            err = std::string(name) + " must be a JSON schema object";
            return false;
        }
        schema = source[key];
        return true;
    };
    if (!read_schema(body, "json_schema", "json_schema", json())) return false;
    if (body.contains("response_format") && !body["response_format"].is_null()) {
        const json & format = body["response_format"];
        std::string type;
        if (!format.is_object() || !string_field(format, "type", "", type)) {
            err = "response_format must be an object with a string type";
            return false;
        }
        // Match llama.cpp's precedence: a schema on response_format wins, while json_object
        // without one keeps a top-level schema. An empty object requests arbitrary JSON objects.
        if (type == "json_object") {
            if ((format.contains("schema") || schema.empty()) &&
                !read_schema(format, "schema", "response_format.schema", json::object()))
                return false;
        } else if (type == "json_schema") {
            const json wrapper = format.value("json_schema", json::object());
            if (!wrapper.is_null() && !wrapper.is_object()) {
                err = "response_format.json_schema must be an object";
                return false;
            }
            for (const char * key : {"name", "description"}) {
                if (wrapper.contains(key) && !wrapper[key].is_null() && !wrapper[key].is_string()) {
                    err = std::string("response_format.json_schema.") + key + " must be a string";
                    return false;
                }
            }
            if (wrapper.contains("strict") && !wrapper["strict"].is_null() && !wrapper["strict"].is_boolean()) {
                err = "response_format.json_schema.strict must be a boolean";
                return false;
            }
            if (!read_schema(wrapper, "schema", "response_format.json_schema.schema", json::object())) return false;
        } else if (!type.empty() && type != "text") {
            err = "unsupported response_format type '" + type + "' (text, json_object and json_schema are supported)";
            return false;
        }
    }
    if (schema.is_object()) {
        if (schema.empty()) schema["type"] = "object";
        turn.json_schema = schema.dump();
    }
    return true;
}

} // namespace

bool read_token_budget(
    const json & body, const char * key, const RunConfig & cfg, bool & given, int & out, std::string & err) {
    // A request may ask for less than the configured budget or more, but never for more than the
    // parameter table lets a person set: the session adds this number to the prompt's length, and
    // a value read straight into an int could wrap there. Null and 0 mean "not given".
    given = false;
    if (!body.contains(key) || body[key].is_null()) return true;
    const json & v = body[key];
    if (!v.is_number_integer() || (!v.is_number_unsigned() && v.get<long long>() < 0)) {
        err = std::string(key) + " must be a non-negative integer";
        return false;
    }
    // Unsigned covers every value that got this far, including one past a signed 64-bit.
    const unsigned long long n = v.get<unsigned long long>();
    // dt:srv.request.budget
    if (n == 0) return true;
    const ParamDesc * budget = find_param(param_key::n_predict);
    const unsigned long long top = (unsigned long long) (budget && budget->bounded ? budget->max : cfg.n_predict);
    out = (int) std::min(n, top);
    given = true;
    return true;
}

bool read_reasoning_budget(const json & obj, const char * key, int & out, std::string & err) {
    if (!obj.is_object() || !obj.contains(key) || obj[key].is_null()) return true;
    const json & v = obj[key];
    if (!v.is_number_integer() ||
        (!v.is_number_unsigned() && v.get<long long>() < RunConfig::reasoning_budget_unlimited)) {
        err = std::string(key) + " must be an integer: -1 (no limit), 0 (no reasoning) or a number of tokens";
        return false;
    }
    // -1 is llama-server's "not given": the configured budget stands.
    if (!v.is_number_unsigned() && v.get<long long>() == RunConfig::reasoning_budget_unlimited) return true;
    const unsigned long long n = v.get<unsigned long long>();
    const ParamDesc * row = find_param(param_key::reasoning_budget);
    const unsigned long long top = (unsigned long long) (row && row->bounded ? row->max : RunConfig::tokens_max);
    out = (int) std::min(n, top);
    return true;
}

bool parse_chat_request(const json & body, const RunConfig & cfg, OpenAiChatRequest & out, std::string & err) {
    if (!body.is_object()) {
        err = "the request body must be a JSON object";
        return false;
    }
    const json msgs = body.value("messages", json());
    if (!msgs.is_array() || msgs.empty()) {
        err = "messages must be a non-empty array";
        return false;
    }
    ChatRequest & turn = out.turn;
    for (const json & m : msgs) {
        ChatMessage msg;
        if (!parse_message(m, msg, err)) return false;
        turn.messages.push_back(std::move(msg));
    }
    // The turn answers its last message. An assistant message there would be a continuation of a
    // half-written answer, which the engine does not do.
    const std::string & last = turn.messages.back().role;
    if (last != "user" && last != "tool") {
        err = "the last message must be from the user or a tool: there is nothing to answer otherwise";
        return false;
    }
    if (!parse_tools(body, turn, err) || !parse_tool_choice(body, turn, err) ||
        !parse_response_format(body, turn, err) || !parse_request_sampling(body, SamplingDialect::Chat, turn, err))
        return false;

    turn.n_predict = cfg.n_predict;
    bool given = false;
    for (const char * k : {"max_completion_tokens", "max_tokens"}) {
        if (!read_token_budget(body, k, cfg, given, turn.n_predict, err)) return false;
        if (given) break;
    }
    // The effort level goes to the chat template as given: the protocol's own field, or the template
    // argument llama.cpp clients send; absent, the configured one.
    const json kwargs = body.value("chat_template_kwargs", json());
    turn.reasoning_effort = cfg.reasoning_effort;
    if (body.contains("reasoning_effort") && body["reasoning_effort"].is_string())
        turn.reasoning_effort = body["reasoning_effort"].get<std::string>();
    else if (kwargs.is_object() && kwargs.contains("reasoning_effort") && kwargs["reasoning_effort"].is_string())
        turn.reasoning_effort = kwargs["reasoning_effort"].get<std::string>();
    else
        turn.effort_from_settings = true;
    // Thinking, most specific first: this server's own field, the template argument llama.cpp
    // clients send, then the effort level: "none" and "off" are off, any other level asks for
    // reasoning (think_with_effort), and no level keeps the configured switch.
    turn.think = think_with_effort(cfg.think, turn.reasoning_effort);
    // dt:srv.request.think
    if (body.contains("think") && body["think"].is_boolean()) {
        turn.think = body["think"].get<bool>();
    } else if (kwargs.is_object() && kwargs.contains("enable_thinking") && kwargs["enable_thinking"].is_boolean()) {
        turn.think = kwargs["enable_thinking"].get<bool>();
    }
    // llama-server's per-request reasoning budget, and its older name.
    turn.reasoning_budget = cfg.reasoning_budget;
    for (const char * k : {"reasoning_budget_tokens", "thinking_budget_tokens"})
        if (body.contains(k)) {
            if (!read_reasoning_budget(body, k, turn.reasoning_budget, err)) return false;
            break;
        }

    out.stream = body.contains("stream") && body["stream"].is_boolean() && body["stream"].get<bool>();
    out.include_usage = body.contains("stream_options") && body["stream_options"].is_object() &&
                        body["stream_options"].value("include_usage", json(false)) == json(true);
    out.return_progress = body.contains("return_progress") && body["return_progress"] == json(true);
    return true;
}

std::string tool_call_id(const std::string & response_id, size_t index) {
    return "call_" + response_id + "_" + std::to_string(index);
}

void ensure_tool_call_ids(std::vector<ChatToolCall> & calls, const std::string & response_id) {
    for (size_t i = 0; i < calls.size(); ++i)
        if (calls[i].id.empty()) calls[i].id = tool_call_id(response_id, i);
}

std::string finish_reason(const RunResult & r, int n_predict) {
    if (r.cancelled) return "cancelled";
    // The session may have cut the budget to the room the context had left; that is a length stop too.
    // Either side may be 0: a request with no ceiling, or a summary the session did not fill in.
    const int given = r.summary.n_predict;
    const int budget = n_predict > 0 && given > 0 ? std::min(n_predict, given) : std::max(n_predict, given);
    if (budget > 0 && r.summary.n_generated >= budget) return "length";
    return r.tool_calls.empty() ? "stop" : "tool_calls";
}

json usage_json(const RunSummary & s) {
    // n_past is the context after the turn and n_prompt what was prefilled for it, so the prompt
    // the answer saw is everything before the generated tokens, and the rest of it was reused.
    const int prompt = s.n_past - s.n_generated > s.n_prompt ? s.n_past - s.n_generated : s.n_prompt;
    return {{"prompt_tokens", prompt},
            {"completion_tokens", s.n_generated},
            {"total_tokens", prompt + s.n_generated},
            {"prompt_tokens_details", {{"cached_tokens", prompt - s.n_prompt}}}};
}

namespace {

json tool_calls_json(const std::vector<ChatToolCall> & calls, bool indexed) {
    json out = json::array();
    for (size_t i = 0; i < calls.size(); ++i) {
        json c = json::object();
        if (indexed) c["index"] = (int) i;
        c["id"] = calls[i].id;
        c["type"] = "function";
        c["function"] = {{"name", calls[i].name}, {"arguments", calls[i].arguments}};
        out.push_back(std::move(c));
    }
    return out;
}

} // namespace

json completion_json(const ChatResponseMeta & meta, const RunResult & r, const std::string & finish) {
    json msg = {{"role", "assistant"}};
    // A turn that only calls tools has no text, and the protocol says so with null, not "".
    msg["content"] = r.generated_text.empty() && !r.tool_calls.empty() ? json(nullptr) : json(r.generated_text);
    if (!r.reasoning_text.empty()) msg["reasoning_content"] = r.reasoning_text;
    if (!r.tool_calls.empty()) msg["tool_calls"] = tool_calls_json(r.tool_calls, /*indexed*/ false);
    return {{"id", meta.id},
            {"object", "chat.completion"},
            {"created", meta.created},
            {"model", meta.model},
            {"choices", json::array({{{"index", 0}, {"message", msg}, {"finish_reason", finish}}})},
            {"usage", usage_json(r.summary)},
            {"bmoe", {{"summary", summary_json(r.summary, r.cancelled)}}}};
}

json chunk_json(const ChatResponseMeta & meta, const json & delta, const json & finish) {
    return {{"id", meta.id},
            {"object", "chat.completion.chunk"},
            {"created", meta.created},
            {"model", meta.model},
            {"choices", json::array({{{"index", 0}, {"delta", delta}, {"finish_reason", finish}}})}};
}

json tool_calls_delta(const std::vector<ChatToolCall> & calls) {
    return {{"tool_calls", tool_calls_json(calls, /*indexed*/ true)}};
}

json tool_call_events_delta(const std::vector<ToolCallEvent> & events) {
    json calls = json::array();
    for (const ToolCallEvent & e : events) {
        // The protocol has no close: a call ends where the next one begins, or with the turn.
        if (e.type == ToolCallEvent::Type::Open)
            calls.push_back({{"index", (int) e.index},
                             {"id", e.id},
                             {"type", "function"},
                             {"function", {{"name", e.name}, {"arguments", ""}}}});
        else if (e.type == ToolCallEvent::Type::Delta)
            calls.push_back({{"index", (int) e.index}, {"function", {{"arguments", e.arguments}}}});
    }
    return calls.empty() ? json(nullptr) : json{{"tool_calls", calls}};
}

namespace {

json utf8_bytes(const std::string & s) {
    json b = json::array();
    for (unsigned char c : s)
        b.push_back((int) c);
    return b;
}

} // namespace

json logprob_entry(const TokenMetrics & m, int top) {
    json candidates = json::array();
    for (size_t i = 0; i < m.top_logprobs.size() && (int) i < top; ++i) {
        const TokenLogprob & c = m.top_logprobs[i];
        candidates.push_back(
            {{"id", c.id}, {"token", c.piece}, {"logprob", c.logprob}, {"bytes", utf8_bytes(c.piece)}});
    }
    return {{"token", m.piece}, {"logprob", m.logprob}, {"bytes", utf8_bytes(m.piece)}, {"top_logprobs", candidates}};
}

json usage_chunk_json(const ChatResponseMeta & meta, const RunSummary & s) {
    return {{"id", meta.id},       {"object", "chat.completion.chunk"}, {"created", meta.created},
            {"model", meta.model}, {"choices", json::array()},          {"usage", usage_json(s)}};
}

OpenAiChatStream::OpenAiChatStream(ChatResponseMeta meta, const OpenAiChatRequest & req)
    : meta_(std::move(meta)), hold_partial_utf8_(!req.turn.json_schema.empty()), top_logprobs_(req.turn.top_logprobs),
      include_usage_(req.include_usage), return_progress_(req.return_progress),
      calls_([id = meta_.id](size_t i) { return tool_call_id(id, i); }) {}

std::string OpenAiChatStream::chunk(const json & delta, const json & finish, const json & extra) const {
    json c = chunk_json(meta_, delta, finish);
    if (!extra.is_null()) c["bmoe"] = extra;
    return sse_data(c);
}

std::string OpenAiChatStream::streamed(const std::string & text) const {
    return hold_partial_utf8_ ? text.substr(0, complete_utf8_prefix_size(text)) : text;
}

bool OpenAiChatStream::delta_or_reset(const std::string & text,
                                      const std::string & reasoning,
                                      json & delta,
                                      json & extra) {
    bool moved = true;
    if (starts_with(text, sent_text_) && starts_with(reasoning, sent_reasoning_)) {
        const std::string dt = text.substr(sent_text_.size());
        const std::string dr = reasoning.substr(sent_reasoning_.size());
        moved = !dt.empty() || !dr.empty();
        if (!dt.empty()) delta["content"] = dt;
        if (!dr.empty()) delta["reasoning_content"] = dr;
    } else {
        delta["content"] = text;
        delta["reasoning_content"] = reasoning;
        extra = json{{"reset", true}};
    }
    sent_text_ = text;
    sent_reasoning_ = reasoning;
    return moved;
}

std::string OpenAiChatStream::on_token(const TokenMetrics & m) {
    std::string f;
    json delta = json::object();
    json extra = nullptr;
    if (first_) delta["role"] = "assistant";
    const bool moved = delta_or_reset(streamed(m.text), streamed(m.reasoning), delta, extra);
    if (m.has_logprobs) {
        // A token's logprobs ride on its own chunk, text or none (the parser may hold it).
        json c = chunk_json(meta_, delta, nullptr);
        if (!extra.is_null()) c["bmoe"] = extra;
        c["choices"][0]["logprobs"] = json{{"content", json::array({logprob_entry(m, top_logprobs_)})}};
        f += sse_data(c);
    } else if (moved || first_) {
        f += chunk(delta, nullptr, extra);
    }
    first_ = false;
    const json call_delta = tool_call_events_delta(calls_.update(m.tool_calls));
    if (!call_delta.is_null()) f += chunk(call_delta, nullptr, nullptr);
    return f;
}

std::string OpenAiChatStream::on_progress(const PrefillProgress & p) const {
    if (!return_progress_) return "";
    json c = chunk_json(meta_, json{{"role", "assistant"}, {"content", nullptr}}, nullptr);
    c["prompt_progress"] = prompt_progress_json(p);
    return sse_data(c);
}

std::string OpenAiChatStream::finish(RunResult & r, const std::string & finish) {
    // The per-token text can lag the final answer (the chat parser holds back what it cannot
    // classify yet), so close the gap before the last chunk: a client must end with exactly the
    // answer the turn produced.
    std::string f;
    json delta = json::object();
    json extra = nullptr;
    if (delta_or_reset(streamed(r.generated_text), streamed(r.reasoning_text), delta, extra))
        f += chunk(delta, nullptr, extra);
    // What the parsed calls add to the streamed ones, and any call no token showed, whole.
    if (calls_.opened() == 0) {
        if (!r.tool_calls.empty()) f += chunk(tool_calls_delta(r.tool_calls), nullptr, nullptr);
    } else {
        const json rest = tool_call_events_delta(calls_.finish(r.tool_calls));
        if (!rest.is_null()) f += chunk(rest, nullptr, nullptr);
    }
    json last = chunk_json(meta_, json::object(), finish);
    last["bmoe"] = json{{"summary", summary_json(r.summary, r.cancelled)}};
    last["timings"] = timings_json(r.summary);
    f += sse_data(last);
    if (include_usage_) f += sse_data(usage_chunk_json(meta_, r.summary));
    return f + sse_done();
}

std::string OpenAiChatStream::error(int, const std::string & message, const std::string & code) {
    return sse_data(json{{"error", {{"message", message}, {"code", code}}}}) + sse_done();
}

} // namespace bmoe::server
