// The OpenAI chat-completions protocol at the server's edge: a request body into one engine turn,
// and a finished turn into the response objects. JSON in, JSON out, nothing else - no session, no
// HTTP - so every rule here (which roles and fields are read, what a tool call looks like on the
// wire, how tokens are counted) is tested without a model.
//
// What the protocol MEANS for a model - how its template writes a tool, how a call is read back out
// of the text - is not here either: that is llama.cpp's chat layer, reached through the session.
#pragma once

#include "agent_protocol.h"
#include "bmoe/config.h"
#include "bmoe/runtime.h"
#include "chat_turn.h"
#include "json_util.h"

#include <string>

namespace bmoe::server {

struct OpenAiChatRequest {
    ChatRequest turn;
    bool stream = false;
    bool include_usage = false;   // stream_options.include_usage: a last chunk carrying the token counts
    bool return_progress = false; // llama-server's field: prompt_progress chunks while the prompt goes in
};

// Parse a /v1/chat/completions body. `cfg` supplies the defaults a request may leave out
// (n-predict, think). Output constraints belong only to this request. False with `err` set for a
// body the engine cannot answer; the session validates model/configuration compatibility.
bool parse_chat_request(const json & body, const RunConfig & cfg, OpenAiChatRequest & out, std::string & err);

// The answer budget a request names in `key` (max_tokens and its kin, in every protocol): a
// non-negative integer, clamped to the bound the parameter table sets; null and 0 leave `out` alone
// with `given` false. False with `err` set for any other value.
bool read_token_budget(
    const json & body, const char * key, const RunConfig & cfg, bool & given, int & out, std::string & err);

// The reasoning budget an object names in `key` (llama-server's reasoning_budget_tokens, Anthropic's
// thinking.budget_tokens): an integer from -1, clamped to the bound the parameter table sets. -1,
// null or absent leave `out` (the configured budget) alone. False with `err` set for any other value.
bool read_reasoning_budget(const json & obj, const char * key, int & out, std::string & err);

// What stays the same across every object of one response.
struct ChatResponseMeta {
    std::string id;
    long long created = 0;
    std::string model;
};

// The model writes a call's name and arguments; the protocol also wants an id the client can answer
// to. Calls that came back without one get an id derived from the response's own, by their place in
// the answer: the same id whether the call was streamed while written or sent once parsed.
std::string tool_call_id(const std::string & response_id, size_t index);
void ensure_tool_call_ids(std::vector<ChatToolCall> & calls, const std::string & response_id);

// stop | length | tool_calls | cancelled.
std::string finish_reason(const RunResult & r, int n_predict);

// prompt_tokens is the whole prompt the answer was conditioned on; the part the KV already held is
// reported as cached, the way the protocol reports a prompt cache.
json usage_json(const RunSummary & s);

// The non-streaming `chat.completion` object.
json completion_json(const ChatResponseMeta & meta, const RunResult & r, const std::string & finish);

// One streaming `chat.completion.chunk`. `finish` is null until the last choice chunk.
json chunk_json(const ChatResponseMeta & meta, const json & delta, const json & finish);

// The delta that delivers a turn's tool calls, each whole in one piece.
json tool_calls_delta(const std::vector<ChatToolCall> & calls);

// The delta that carries calls while they are written (ToolCallStream): an opening call with its
// index, id and name, then pieces of its arguments by index, as the protocol streams them. null when
// the events add nothing a client reads.
json tool_call_events_delta(const std::vector<ToolCallEvent> & events);

// One token of an answer's `logprobs.content`, as OpenAI and llama-server write it: the token's
// text, its logprob, its bytes, and up to `top` of the candidates at its position.
json logprob_entry(const TokenMetrics & m, int top);

// The chunk stream_options.include_usage asks for: no choices, only the counts.
json usage_chunk_json(const ChatResponseMeta & meta, const RunSummary & s);

} // namespace bmoe::server
