// The server's own HTTP API, one group of routes per file, each over the one App (app.h). The
// agent's routes are registered beside them from agent_routes.h.
#pragma once

#include "app.h"

#include <cpp-httplib/httplib.h>

namespace bmoe::server {

// The engine and its settings: /api/info, params, config, session load and unload, cancel, decide,
// the event stream, backend packs and updates (system_routes.cpp).
void register_system_routes(httplib::Server & svr, App & app);
// The chat protocols: OpenAI chat completions and text completions, Anthropic Messages, OpenAI
// Responses, the model list and the prompt counts (chat_routes.cpp).
void register_chat_routes(httplib::Server & svr, App & app);
// llama-server's own endpoints beside the protocols (llama_routes.cpp).
void register_llama_routes(httplib::Server & svr, App & app);
// The models: the library, downloads, discovery and Hugging Face repositories (model_routes.cpp).
void register_model_routes(httplib::Server & svr, App & app);
// The plan: measured, tried, applied, and the runs set beside it (plan_routes.cpp).
void register_plan_routes(httplib::Server & svr, App & app);
// What the server keeps for a person to read: the metrics records and the engine log
// (metrics_routes.cpp).
void register_metrics_routes(httplib::Server & svr, App & app);

// The request a chat turn's prompt is rendered from by the loaded model's template.
GenerateRequest render_request(const ChatRequest & turn);

} // namespace bmoe::server
