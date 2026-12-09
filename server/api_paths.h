// The paths a client is told to use for each protocol this server speaks. The routes register these
// (http_server.cpp) and the serving facts announce them (connect.cpp): one place, so what a client is
// told and what answers cannot drift apart.
#pragma once

namespace bmoe::server {

// OpenAI's base URL suffix: chat completions, responses, completions and models live under it.
inline constexpr const char * kOpenAiBasePath = "/v1";
// Anthropic's Messages API.
inline constexpr const char * kAnthropicMessagesPath = "/v1/messages";
// llama-server's own text completion.
inline constexpr const char * kLlamaCompletionPath = "/completion";

} // namespace bmoe::server
