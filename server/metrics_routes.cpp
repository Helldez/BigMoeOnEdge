// What the server keeps of its runs for a person to read: the per-token metrics records
// (metrics_records.h) and the engine's last log lines (log_ring.h). Every UI shows the same.
#include "routes.h"

#include "http_reply.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace bmoe::server {

namespace {

// How many log lines a request gets unless it asks: a screenful and the load before it.
constexpr size_t k_log_lines_default = 400;

std::string joined(const std::vector<std::string> & lines) {
    std::string out;
    for (const std::string & l : lines)
        out.append(l).push_back('\n');
    return out;
}

} // namespace

void register_metrics_routes(httplib::Server & svr, App & app) {
    svr.Get("/api/metrics/records",
            [&](const httplib::Request &, httplib::Response & res) { send_json(res, app.records->list()); });

    svr.Post("/api/metrics/recording", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("on") || !body["on"].is_boolean()) return send_error(res, 400, "on must be a boolean");
        std::string err;
        if (!app.records->set_recording(body["on"].get<bool>(), err)) return send_error(res, 500, err);
        send_json(res, json{{"recording", app.records->recording()}});
    });

    svr.Get(R"(/api/metrics/records/([^/]+))", [&](const httplib::Request & req, httplib::Response & res) {
        const std::string name = req.matches[1];
        const std::string path = app.records->path_of(name);
        if (path.empty()) return send_error(res, 404, "no record by that name");
        std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        res.set_header("Content-Disposition", "attachment; filename=\"" + name + "\"");
        res.set_content(text.str(), "text/csv; charset=utf-8");
    });

    svr.Delete(R"(/api/metrics/records/([^/]+))", [&](const httplib::Request & req, httplib::Response & res) {
        if (!app.records->remove(req.matches[1])) return send_error(res, 404, "no record by that name");
        send_json(res, json{{"ok", true}});
    });

    svr.Get("/api/log", [&](const httplib::Request & req, httplib::Response & res) {
        size_t n = k_log_lines_default;
        if (req.has_param("lines")) {
            try {
                n = (size_t) std::clamp(std::stol(req.get_param_value("lines")), 1L, (long) k_log_ring_lines);
            } catch (...) {
                return send_error(res, 400, "lines must be a number");
            }
        }
        send_json(res, json{{"lines", app.host.recent_log(n)}});
    });

    svr.Get("/api/log/text", [&](const httplib::Request &, httplib::Response & res) {
        res.set_header("Content-Disposition", "attachment; filename=\"bmoe-engine.log\"");
        res.set_content(joined(app.host.recent_log(k_log_ring_lines)), "text/plain; charset=utf-8");
    });
}

} // namespace bmoe::server
