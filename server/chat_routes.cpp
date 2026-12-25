// The chat protocols this server speaks, over one engine turn each: OpenAI chat completions and
// text completions, the Anthropic Messages API (Claude Code) and the OpenAI Responses API (Codex
// CLI), the model list, and what a prompt costs in tokens. Each protocol's JSON is its adapter's
// (openai_chat.h, text_completion.h, anthropic_messages.h, openai_responses.h); here the request is
// read, the turn run and the answer sent, whole or streamed.
#include "routes.h"

#include "anthropic_messages.h"
#include "api_paths.h"
#include "client_watch.h"
#include "http_reply.h"
#include "llama_compat.h"
#include "openai_chat.h"
#include "openai_responses.h"
#include "text_completion.h"
#include "text_util.h"

#include <functional>

namespace bmoe::server {

namespace {

// A chat turn answered whole (no stream), watched for its client: one that leaves gives its turn up,
// while it waits and while its turn runs, the prefill included (client_watch.h). A turn the watch
// stopped is answered as one whose client left while it waited, 499 `client_gone`, not as an answer
// cut short.
ChatOutcome watched_chat(App & app,
                         const httplib::Request & req,
                         const ChatRequest & turn,
                         const std::function<bool(const TokenMetrics &)> & on_token) {
    ClientWatch watch([&req] { return req.is_connection_closed(); }, k_event_liveness_poll);
    ChatOutcome out = app.host.chat(turn, on_token, [&req] { return !req.is_connection_closed(); }, watch.stop_flag());
    if (watch.gone() && out.result.cancelled) {
        out.status = 499; // read only by a client that half-closed: one that left reads nothing
        out.code = error_code::client_gone;
        out.error = "the client left during its turn";
    }
    return out;
}

// The frames a stream writes for one token: the agent protocols read the parse (text, reasoning,
// calls), the chat endpoint the whole token, its logprobs included.
template <class Stream> std::string token_frames(Stream & s, const TokenMetrics & m) {
    return s.on_token(m.text, m.reasoning, m.tool_calls);
}
std::string token_frames(OpenAiChatStream & s, const TokenMetrics & m) {
    return s.on_token(m);
}

// Where the prompt is, for a stream that reports it: only the chat endpoint does (return_progress).
template <class Stream> std::function<void(const PrefillProgress &)> progress_sink(Stream &, StreamKeepalive &) {
    return nullptr;
}
std::function<void(const PrefillProgress &)> progress_sink(OpenAiChatStream & s, StreamKeepalive & out) {
    return [&s, &out](const PrefillProgress & p) { out.write(s.on_progress(p)); };
}

// One turn streamed through `Stream` (OpenAiChatStream, AnthropicStream, ResponsesStream), started
// from `proto`: the frames it makes for the start, each token, the end or a failure, written through
// one keep-alive writer (stream_keepalive.h). `keepalive` is what the protocol writes whenever the
// turn has been silent for a ping interval; `waiting` what it writes while the turn waits its place
// in line, whose failed write is how a client that left is seen.
template <class Stream>
void stream_turn(App & app,
                 httplib::Response & res,
                 const ChatRequest & turn,
                 const Stream & proto,
                 const ChatResponseMeta & meta,
                 const std::string & keepalive,
                 const std::string & waiting) {
    begin_sse(res);
    res.set_chunked_content_provider("text/event-stream", [&app, turn, proto, meta, keepalive,
                                                           waiting](size_t, httplib::DataSink & sink) {
        // A client that left stops this turn, its prefill included.
        StreamKeepalive out_stream = make_keepalive(sink, keepalive);
        Stream s = proto;
        out_stream.write(s.start());
        ChatOutcome out = app.host.chat(
            turn, [&](const TokenMetrics & m) { return out_stream.alive() && out_stream.write(token_frames(s, m)); },
            [&] { return out_stream.write(waiting); }, out_stream.stop_flag(), progress_sink(s, out_stream));
        if (out.status != 200) {
            out_stream.write(s.error(out.status, out.error, out.code));
        } else {
            ensure_tool_call_ids(out.result.tool_calls, meta.id);
            out_stream.write(s.finish(out.result, finish_reason(out.result, out.n_predict)));
        }
        out_stream.stop();
        sink.done();
        return true;
    });
}

// One turn of an agent protocol (Anthropic Messages, OpenAI Responses): the chat endpoint's turn,
// answered whole through `answer` or streamed through `Stream` (AnthropicStream, ResponsesStream),
// whose frames are append-only (agent_protocol.h). `keepalive` is what the protocol writes while
// the turn waits its place in line, and whenever the turn itself has been silent for a ping
// interval (stream_keepalive.h).
template <class Stream, class Answer>
void agent_turn(App & app,
                const httplib::Request & req,
                httplib::Response & res,
                const ChatRequest & turn,
                bool stream,
                const ChatResponseMeta & meta,
                Answer answer,
                const std::string & keepalive) {
    if (!stream) {
        ChatOutcome out = watched_chat(app, req, turn, nullptr);
        if (out.status != 200) return send_path_error(req.path, res, out.status, out.error, out.code);
        ensure_tool_call_ids(out.result.tool_calls, meta.id);
        return send_json(res, answer(meta, out.result, finish_reason(out.result, out.n_predict)));
    }
    stream_turn(app, res, turn, Stream(meta), meta, keepalive, keepalive);
}

// The prompt a chat request renders to, in tokens, by the loaded model's own template and
// tokenizer: the count a turn would decode from an empty context. Images are not counted by the
// text tokenizer (the projector sizes them), and with no model ready there is no tokenizer: both
// fall back to the estimate.
int count_prompt_tokens(App & app, const ChatRequest & turn) {
    for (const ChatMessage & m : turn.messages)
        if (!m.images.empty()) return estimate_prompt_tokens(turn);
    const GenerateRequest gr = render_request(turn);
    int n = -1;
    app.host.with_session([&](const HostedSession & s) {
        std::string prompt, err;
        if (s.render_chat(gr, prompt, err)) n = (int) s.tokenize(prompt, true, true).size();
    });
    return n >= 0 ? n : estimate_prompt_tokens(turn);
}

} // namespace

GenerateRequest render_request(const ChatRequest & turn) {
    GenerateRequest gr;
    gr.messages = turn.messages;
    gr.tools = turn.tools;
    gr.tool_choice = turn.tool_choice;
    gr.think = turn.think;
    gr.reasoning_effort = turn.reasoning_effort;
    gr.effort_from_settings = turn.effort_from_settings;
    gr.json_schema = turn.json_schema;
    return gr;
}

void register_chat_routes(httplib::Server & svr, App & app) {
    svr.Get(with_optional_v1(k_models_path), [&](const httplib::Request &, httplib::Response & res) {
        json data = json::array();
        const std::string name = app.host.model_name();
        // `modalities` is not OpenAI's field: a client that wants to know whether to send an image
        // reads it; one that does not never looks.
        if (!name.empty())
            data.push_back({{"id", name},
                            {"object", "model"},
                            {"owned_by", "local"},
                            {"modalities", app.host.vision() ? json{"text", "image"} : json{"text"}}});
        send_json(res, json{{"object", "list"}, {"data", data}});
    });

    svr.Post(with_optional_v1(k_chat_completions_path), [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        OpenAiChatRequest cr;
        std::string err;
        if (!parse_chat_request(body, app.store.api_config(), cr, err))
            return send_error(res, 400, err, "invalid_request");
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_error(res, 503, why, error_code::no_model);

        const ChatResponseMeta meta = app.new_meta("chatcmpl-");

        if (!cr.stream) {
            // The answer's logprobs come one token at a time, and only a token's own event carries them.
            json logprobs = json::array();
            const auto collect = [&](const TokenMetrics & m) {
                if (m.has_logprobs) logprobs.push_back(logprob_entry(m, cr.turn.top_logprobs));
                return true;
            };
            ChatOutcome out = watched_chat(
                app, req, cr.turn, cr.turn.logprobs ? std::function<bool(const TokenMetrics &)>(collect) : nullptr);
            if (out.status != 200) return send_error(res, out.status, out.error, out.code);
            ensure_tool_call_ids(out.result.tool_calls, meta.id);
            json body = completion_json(meta, out.result, finish_reason(out.result, out.n_predict));
            if (cr.turn.logprobs) body["choices"][0]["logprobs"] = json{{"content", logprobs}};
            body["timings"] = timings_json(out.result.summary);
            return send_json(res, body);
        }
        stream_turn(app, res, cr.turn, OpenAiChatStream(meta, cr), meta, k_sse_ping, OpenAiChatStream::waiting());
    });

    // A plain text completion, in llama-server's shape (/completion) and OpenAI's legacy one
    // (/v1/completions): the prompt continued as written, with no chat template (text_completion.h).
    const auto text_completion = [&](CompletionDialect dialect) {
        return [&app, dialect](const httplib::Request & req, httplib::Response & res) {
            json body;
            if (!parse_body(req, res, body)) return;
            TextCompletionRequest tr;
            std::string err;
            if (!parse_text_completion(body, dialect, app.store.api_config(), tr, err))
                return send_error(res, 400, err, "invalid_request");
            if (const std::string why = app.model_for_request(); !why.empty())
                return send_error(res, 503, why, error_code::no_model);
            const ChatResponseMeta meta = app.new_meta("cmpl-");

            if (!tr.stream) {
                ChatOutcome out = watched_chat(app, req, tr.turn, nullptr);
                if (out.status != 200) return send_error(res, out.status, out.error, out.code);
                return send_json(res, text_completion_json(dialect, meta, out.result,
                                                           finish_reason(out.result, out.n_predict), tr.turn.prompt));
            }
            begin_sse(res);
            res.set_chunked_content_provider(
                "text/event-stream", [&app, tr, meta, dialect](size_t, httplib::DataSink & sink) {
                    // A client that left stops this turn, its prefill included (stream_keepalive.h).
                    StreamKeepalive out_stream = make_keepalive(sink, k_sse_ping);
                    const auto write = [&](const json & j) { out_stream.write(sse_data(j)); };
                    // The text is the generation as written, so each token's text extends the last one's.
                    // A piece goes out once it is whole UTF-8; the answer's end sends whatever is left,
                    // whole or not, so a client always ends with every byte the model wrote.
                    std::string sent;
                    const auto send_up_to = [&](const std::string & text, bool last) {
                        const std::string upto = last ? text : text.substr(0, complete_utf8_prefix_size(text));
                        if (upto.size() > sent.size() && starts_with(upto, sent)) {
                            write(text_completion_chunk(dialect, meta, upto.substr(sent.size())));
                            sent = upto;
                        }
                    };
                    ChatOutcome out = app.host.chat(
                        tr.turn,
                        [&](const TokenMetrics & m) {
                            if (!out_stream.alive()) return false;
                            send_up_to(m.text, false);
                            return out_stream.alive();
                        },
                        [&] { return out_stream.write(k_sse_waiting); }, out_stream.stop_flag());
                    if (out.status != 200) {
                        write(json{{"error", {{"message", out.error}, {"code", out.code}}}});
                    } else {
                        send_up_to(out.result.generated_text, true);
                        write(text_completion_last_chunk(dialect, meta, out.result,
                                                         finish_reason(out.result, out.n_predict), tr.turn.prompt,
                                                         tr.include_usage));
                    }
                    // OpenAI's stream ends with [DONE]; llama-server's /completion ends at its stop:true object.
                    if (dialect == CompletionDialect::OpenAi) out_stream.write(sse_done());
                    out_stream.stop();
                    sink.done();
                    return true;
                });
        };
    };
    svr.Post(k_llama_completion_path, text_completion(CompletionDialect::Llama));
    svr.Post(k_completions_path, text_completion(CompletionDialect::Llama));
    svr.Post(k_openai_completions_path, text_completion(CompletionDialect::OpenAi));

    // The Anthropic Messages API, for Claude Code (anthropic_messages.h). The request names a model;
    // the loaded one answers, as on the chat endpoint.
    svr.Post(k_anthropic_messages_path, [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        AnthropicRequest ar;
        std::string err;
        if (!parse_messages_request(body, app.store.api_config(), ar, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_path_error(req.path, res, 503, why, error_code::no_model);
        const ChatResponseMeta meta = app.new_meta("msg_");
        agent_turn<AnthropicStream>(app, req, res, ar.turn, ar.stream, meta, message_json, AnthropicStream::ping());
    });

    // Counted by the loaded model's template and tokenizer; estimated with none ready (count_prompt_tokens).
    svr.Post(k_anthropic_count_tokens_path, [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        AnthropicRequest ar;
        std::string err;
        if (!parse_messages_request(body, app.store.api_config(), ar, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        send_json(res, json{{"input_tokens", count_prompt_tokens(app, ar.turn)}});
    });

    // The OpenAI Responses API, for Codex CLI (openai_responses.h). Stateless: the whole
    // conversation comes in every request.
    svr.Post(with_optional_v1(k_responses_path), [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        ResponsesRequest rr;
        std::string err;
        if (!parse_responses_request(body, app.store.api_config(), rr, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        if (const std::string why = app.model_for_request(); !why.empty())
            return send_path_error(req.path, res, 503, why, error_code::no_model);
        const ChatResponseMeta meta = app.new_meta("resp_");
        agent_turn<ResponsesStream>(app, req, res, rr.turn, rr.stream, meta, response_json, std::string(k_sse_ping));
    });

    // What a request's prompt costs in tokens, without running it.
    svr.Post(with_optional_v1(k_chat_completions_path) + "/input_tokens",
             [&](const httplib::Request & req, httplib::Response & res) {
                 json body;
                 if (!parse_body(req, res, body)) return;
                 OpenAiChatRequest cr;
                 std::string err;
                 if (!parse_chat_request(body, app.store.api_config(), cr, err))
                     return send_error(res, 400, err, "invalid_request");
                 send_json(res, json{{"input_tokens", count_prompt_tokens(app, cr.turn)}});
             });
    svr.Post(with_optional_v1(k_responses_path) + "/input_tokens", [&](const httplib::Request & req,
                                                                       httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        ResponsesRequest rr;
        std::string err;
        if (!parse_responses_request(body, app.store.api_config(), rr, err))
            return send_path_error(req.path, res, 400, err, "invalid_request");
        send_json(res, json{{"object", "response.input_tokens"}, {"input_tokens", count_prompt_tokens(app, rr.turn)}});
    });
}

} // namespace bmoe::server
