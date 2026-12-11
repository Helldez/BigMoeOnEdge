// The paths of the protocols this server speaks, named once. The routes register these
// (chat_routes.cpp, llama_routes.cpp), the access rules read them (access.cpp: what is the API) and
// the serving facts announce them (connect.cpp): one place, so what a client is told, what answers
// and what the key guards cannot drift apart.
#pragma once

#include <string>

namespace bmoe::server {

// OpenAI's base URL suffix: chat completions, responses, completions and models live under it.
inline constexpr const char * kOpenAiBasePath = "/v1";
// Anthropic's Messages API, and its token count beneath it.
inline constexpr const char * kAnthropicMessagesPath = "/v1/messages";
inline constexpr const char * kAnthropicCountTokensPath = "/v1/messages/count_tokens";
// OpenAI's legacy text completion.
inline constexpr const char * kOpenAiCompletionsPath = "/v1/completions";

// llama-server's paths, which its clients also reach without the /v1 prefix (llama_compat.h). Those
// that OpenAI defines too are registered with and without it (with_optional_v1).
inline constexpr const char * kHealthPath = "/health";
inline constexpr const char * kPropsPath = "/props";
inline constexpr const char * kMetricsPath = "/metrics";
inline constexpr const char * kSlotsPath = "/slots";
inline constexpr const char * kTokenizePath = "/tokenize";
inline constexpr const char * kDetokenizePath = "/detokenize";
inline constexpr const char * kApplyTemplatePath = "/apply-template";
inline constexpr const char * kModelsPath = "/models";
inline constexpr const char * kChatCompletionsPath = "/chat/completions";
inline constexpr const char * kResponsesPath = "/responses";
// llama-server's own text completion, and the plural it also answers to.
inline constexpr const char * kLlamaCompletionPath = "/completion";
inline constexpr const char * kCompletionsPath = "/completions";

// Every root above that is the API without the /v1 prefix: a request under one is the engine's, and
// answers to the same key as /v1/ and /api/ (access.h, is_api_path).
inline constexpr const char * kUnprefixedApiRoots[] = {
    kHealthPath,        kPropsPath,  kMetricsPath,         kSlotsPath,     kTokenizePath,        kDetokenizePath,
    kApplyTemplatePath, kModelsPath, kChatCompletionsPath, kResponsesPath, kLlamaCompletionPath, kCompletionsPath};

// The route pattern for a root that answers both bare and under /v1 ("/(?:v1/)?health").
inline std::string with_optional_v1(const char * root) {
    return std::string("/(?:v1/)?") + (root + 1);
}

// `root` itself or a path beneath it.
inline bool is_under(const std::string & path, const std::string & root) {
    return path == root || path.compare(0, root.size() + 1, root + "/") == 0;
}

} // namespace bmoe::server
