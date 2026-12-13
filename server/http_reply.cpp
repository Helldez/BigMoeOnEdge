#include "http_reply.h"

#include "anthropic_messages.h"
#include "api_paths.h"
#include "openai_responses.h"

namespace bmoe::server {

void send_json(httplib::Response & res, const json & j, int status) {
    res.status = status;
    res.set_content(j.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
}

void send_error(httplib::Response & res, int status, const std::string & msg, const std::string & code) {
    json body{{"error", msg}};
    if (!code.empty()) body["code"] = code;
    send_json(res, body, status);
}

bool is_messages_path(const std::string & path) {
    return is_under(path, k_anthropic_messages_path);
}

bool is_responses_path(const std::string & path) {
    return is_under(path, std::string(k_openai_base_path) + k_responses_path) || is_under(path, k_responses_path);
}

void send_path_error(
    const std::string & path, httplib::Response & res, int status, const std::string & msg, const std::string & code) {
    if (is_messages_path(path)) return send_json(res, anthropic_error_json(status, msg, code), status);
    if (is_responses_path(path)) return send_json(res, responses_error_json(status, msg, code), status);
    send_error(res, status, msg, code);
}

bool parse_body(const httplib::Request & req, httplib::Response & res, json & out) {
    if (req.body.empty()) {
        out = json::object();
        return true;
    }
    try {
        out = json::parse(req.body);
    } catch (const std::exception & e) {
        send_path_error(req.path, res, 400, std::string("invalid JSON body: ") + e.what(), "invalid_request");
        return false;
    }
    if (!out.is_object()) {
        send_path_error(req.path, res, 400, "the request body must be a JSON object", "invalid_request");
        return false;
    }
    return true;
}

void begin_sse(httplib::Response & res) {
    res.set_header("Cache-Control", "no-cache");
    res.set_header("X-Accel-Buffering", "no");
}

StreamKeepalive make_keepalive(httplib::DataSink & sink, const std::string & keepalive) {
    return StreamKeepalive([&sink](const std::string & f) { return sink.write(f.data(), f.size()); }, keepalive,
                           k_event_ping_interval, [&sink] { return !sink.is_writable(); }, k_event_liveness_poll);
}

} // namespace bmoe::server
