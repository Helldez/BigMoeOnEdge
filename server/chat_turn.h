// One chat turn as the engine host runs it: the conversation, the tools, and the per-request
// engine parameters. What a protocol endpoint parses into, and all the host needs to know of it.
#pragma once

#include "bmoe/chat.h"
#include "bmoe/session.h"

#include <functional>
#include <string>
#include <vector>

namespace bmoe::server {

struct ChatRequest {
    std::vector<ChatMessage> messages;
    std::vector<ChatTool> tools;
    ToolChoice tool_choice = ToolChoice::Auto;
    // More than one call in the turn (GenerateRequest::parallel_tool_calls); unset, the template's.
    std::optional<bool> parallel_tool_calls;
    int n_predict = 0;
    bool think = false; // RunConfig::think's default
    // Passed to the template as `reasoning_effort` (GenerateRequest::reasoning_effort); empty: nothing.
    std::string reasoning_effort;
    // The level is the configured one, not the request's (GenerateRequest::effort_from_settings).
    bool effort_from_settings = false;
    // Most tokens the reasoning span may take (GenerateRequest::reasoning_budget); -1: no limit.
    int reasoning_budget = RunConfig::reasoning_budget_unlimited;
    std::string json_schema; // serialized schema for this request; empty means unconstrained
    // The request's own sampling and output controls (request_sampling.h), handed to the engine as
    // GenerateRequest's fields of the same names. Unset: the session's settings.
    std::optional<RequestSampling> sampling;
    std::vector<std::string> stop_text;
    std::string grammar;
    int top_logprobs = 0;  // candidates per token reported beside its own logprob
    bool logprobs = false; // report each token's logprob
    // A plain text completion (/completion, /v1/completions): `prompt` is fed as written, with no
    // template and no messages, reusing what the context already holds (GenerateRequest::raw).
    bool raw = false;
    std::string prompt;
    // The built-in plain chat builds its message window from the serving session's context size,
    // once after admission. All other requests supply messages directly and never ask to trim.
    std::function<std::vector<ChatMessage>(int n_ctx)> local_history;
};

} // namespace bmoe::server
