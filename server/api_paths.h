// The paths of the protocols this server speaks, named once. The routes register these
// (chat_routes.cpp, llama_routes.cpp), the access rules read them (access.cpp: what is the API) and
// the serving facts announce them (connect.cpp): one place, so what a client is told, what answers
// and what the key guards cannot drift apart.
#pragma once

#include <string>

namespace bmoe::server {

// OpenAI's base URL suffix: chat completions, responses, completions and models live under it.
inline constexpr const char * k_openai_base_path = "/v1";
// Anthropic's Messages API, and its token count beneath it.
inline constexpr const char * k_anthropic_messages_path = "/v1/messages";
inline constexpr const char * k_anthropic_count_tokens_path = "/v1/messages/count_tokens";
// OpenAI's legacy text completion.
inline constexpr const char * k_openai_completions_path = "/v1/completions";

// llama-server's paths, which its clients also reach without the /v1 prefix (llama_compat.h). Those
// that OpenAI defines too are registered with and without it (with_optional_v1).
inline constexpr const char * k_health_path = "/health";
inline constexpr const char * k_props_path = "/props";
inline constexpr const char * k_metrics_path = "/metrics";
inline constexpr const char * k_slots_path = "/slots";
inline constexpr const char * k_tokenize_path = "/tokenize";
inline constexpr const char * k_detokenize_path = "/detokenize";
inline constexpr const char * k_apply_template_path = "/apply-template";
inline constexpr const char * k_models_path = "/models";
inline constexpr const char * k_chat_completions_path = "/chat/completions";
inline constexpr const char * k_responses_path = "/responses";
// llama-server's own text completion, and the plural it also answers to.
inline constexpr const char * k_llama_completion_path = "/completion";
inline constexpr const char * k_completions_path = "/completions";

// Every root above that is the API without the /v1 prefix: a request under one is the engine's, and
// answers to the same key as /v1/ and /api/ (access.h, is_api_path).
inline constexpr const char * k_unprefixed_api_roots[] = {
    k_health_path,           k_props_path,      k_metrics_path,          k_slots_path,
    k_tokenize_path,         k_detokenize_path, k_apply_template_path,   k_models_path,
    k_chat_completions_path, k_responses_path,  k_llama_completion_path, k_completions_path};

// The route pattern for a root that answers both bare and under /v1 ("/(?:v1/)?health").
inline std::string with_optional_v1(const char * root) {
    return std::string("/(?:v1/)?") + (root + 1);
}

// `root` itself or a path beneath it.
inline bool is_under(const std::string & path, const std::string & root) {
    return path == root || path.compare(0, root.size() + 1, root + "/") == 0;
}

} // namespace bmoe::server
