#include "routes.h"

#include "api_paths.h"
#include "http_reply.h"
#include "llama_compat.h"
#include "openai_chat.h"

#include "bmoe/version.h"

namespace bmoe::server {

// llama-server's own endpoints beside the protocols (llama_compat.h), for the clients written for
// it: health, properties, metrics, the slot, the tokenizer and the template. Read-only: none of
// them runs a turn, so none waits in the line.
void register_llama_routes(httplib::Server & svr, App & app) {
    svr.Get(with_optional_v1(k_health_path), [&](const httplib::Request &, httplib::Response & res) {
        if (app.host.ready()) return send_json(res, json{{"status", "ok"}});
        if (app.host.model_coming()) return send_error(res, 503, "Loading model", "loading");
        const std::string why = app.host.load_error();
        send_error(res, 503, why.empty() ? std::string("no model is loaded") : "no model is loaded: " + why,
                   error_code::no_model);
    });

    svr.Get(k_props_path, [&](const httplib::Request &, httplib::Response & res) {
        const RunConfig cfg = app.store.api_config();
        PropsFacts f;
        f.n_ctx = cfg.n_ctx;
        app.host.with_session([&](const HostedSession & s) { f.n_ctx = s.n_ctx(); });
        f.n_predict = cfg.n_predict;
        f.temperature = cfg.sampling.temp;
        f.top_k = cfg.sampling.top_k;
        f.top_p = cfg.sampling.top_p;
        f.seed = cfg.sampling.seed;
        f.presence_penalty = cfg.sampling.presence_penalty;
        f.frequency_penalty = cfg.sampling.frequency_penalty;
        f.repeat_penalty = cfg.sampling.repeat_penalty;
        f.repeat_last_n = cfg.sampling.penalty_last_n;
        f.model_name = app.host.model_name();
        f.model_path = app.host.model_path();
        f.vision = app.host.vision();
        f.build = std::string("bmoe ") + version();
        send_json(res, props_json(f));
    });

    svr.Get(k_metrics_path, [&](const httplib::Request &, httplib::Response & res) {
        res.set_content(app.host.scrape_metrics(), "text/plain; version=0.0.4");
    });

    svr.Get(k_slots_path, [&](const httplib::Request &, httplib::Response & res) {
        int n_ctx = 0;
        if (!app.host.with_session([&](const HostedSession & s) { n_ctx = s.n_ctx(); }))
            return send_error(res, 503, "no model is loaded", error_code::no_model);
        send_json(res, slots_json(n_ctx, app.host.generating(), app.host.slot_progress()));
    });

    svr.Post(k_tokenize_path, [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        TokenizeRequest tr;
        std::string err;
        if (!parse_tokenize_request(body, tr, err)) return send_error(res, 400, err, "invalid_request");
        json tokens = json::array();
        const bool ok = app.host.with_session([&](const HostedSession & s) {
            for (const int32_t t : s.tokenize(tr.content, tr.add_special, tr.parse_special)) {
                if (tr.with_pieces)
                    tokens.push_back({{"id", t}, {"piece", token_piece_json(s.token_piece(t))}});
                else
                    tokens.push_back(t);
            }
        });
        if (!ok) return send_error(res, 503, "no model is loaded", error_code::no_model);
        send_json(res, json{{"tokens", tokens}});
    });

    svr.Post(k_detokenize_path, [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        std::vector<int32_t> tokens;
        std::string err;
        if (!parse_detokenize_request(body, tokens, err)) return send_error(res, 400, err, "invalid_request");
        std::string text;
        bool valid = false;
        if (!app.host.with_session([&](const HostedSession & s) { valid = s.detokenize(tokens, text); }))
            return send_error(res, 503, "no model is loaded", error_code::no_model);
        if (!valid) return send_error(res, 400, "a token id is outside the model's vocabulary", "invalid_request");
        send_json(res, json{{"content", text}});
    });

    // The prompt a chat request renders to, as the model's template writes it.
    svr.Post(k_apply_template_path, [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        OpenAiChatRequest cr;
        std::string err;
        if (!parse_chat_request(body, app.store.api_config(), cr, err))
            return send_error(res, 400, err, "invalid_request");
        const GenerateRequest gr = render_request(cr.turn);
        std::string prompt;
        bool rendered = false;
        if (!app.host.with_session([&](const HostedSession & s) { rendered = s.render_chat(gr, prompt, err); }))
            return send_error(res, 503, "no model is loaded", error_code::no_model);
        if (!rendered) return send_error(res, 400, engine_message(err), "template_rejected");
        send_json(res, json{{"prompt", prompt}});
    });
}

} // namespace bmoe::server
