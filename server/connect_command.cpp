#include "connect_command.h"

#include "access.h"
#include "connect.h"
#include "json_util.h"
#include "listen_port.h"
#include "server.h"

#include <cpp-httplib/httplib.h>

#include <cstdio>
#include <string>

namespace bmoe::server {

namespace {

// How long a running server has to take the connection, and then to answer: it answers Connect at
// once, so a server slower than this is one that is not there.
constexpr time_t k_connect_timeout_s = 5;
constexpr time_t k_read_timeout_s = 30;

// Where the server listens when started without --host and --port (server.h), which is where this
// looks unless told: by --server, or by the port file the launcher had the server write.
std::string default_server(int port) {
    return "http://" + std::string(k_default_host) + ":" + std::to_string(port);
}

void usage() {
    std::printf("usage: bmoe-server connect [<agent> [--off]] [--server URL | --port-file FILE] [--api-key-file FILE]\n"
                "  (no agent)   list the coding agents and whether each is connected\n"
                "  <agent>      write its settings so it uses this server's model\n"
                "  <agent> --off  give its settings back as they were\n"
                "  --server     the running server on this computer (default %s)\n"
                "  --port-file  the port file the server wrote (--port-file), for a server on another port\n"
                "  --api-key-file  the server's key, when it was started with one\n",
                default_server(k_default_port).c_str());
}

std::string state_text(const json & c) {
    if (c.value("kind", "") != "agent") return "set up by hand";
    if (c.value("installed", json()) == false) return "not installed";
    const std::string s = c.value("state", k_state_off);
    if (s == k_state_connected) return c.value("outdated", false) ? "connected (out of date)" : "connected";
    if (s == k_state_changed) return "connected, changed by hand since";
    return "not connected";
}

} // namespace

int run_connect_command(int argc, char ** argv) {
    std::string agent, server, port_file, key_file;
    bool off = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (a == "--off") {
            off = true;
        } else if ((a == "--server" || a == "--api-key-file" || a == "--port-file") && i + 1 < argc) {
            (a == "--server" ? server : a == "--port-file" ? port_file : key_file) = argv[++i];
        } else if (!a.empty() && a[0] != '-' && agent.empty()) {
            agent = a;
        } else {
            usage();
            return 2;
        }
    }
    if (server.empty() && !port_file.empty()) {
        const int port = read_port_file(port_file);
        if (port == 0) {
            std::fprintf(stderr, "bmoe-server connect: no port in %s: is the server running?\n", port_file.c_str());
            return 1;
        }
        server = default_server(port);
    }
    if (server.empty()) server = default_server(k_default_port);
    std::string key, err;
    if (!key_file.empty() && !read_api_key_file(key_file, key, err)) {
        std::fprintf(stderr, "bmoe-server connect: %s\n", err.c_str());
        return 2;
    }
    httplib::Client cli(server);
    cli.set_connection_timeout(k_connect_timeout_s);
    cli.set_read_timeout(k_read_timeout_s);
    httplib::Headers headers;
    if (!key.empty()) headers.emplace("Authorization", "Bearer " + key);
    httplib::Result r = agent.empty() ? cli.Get("/api/connect", headers)
                        : off         ? cli.Delete("/api/connect/" + agent, headers, "", "application/json")
                                      : cli.Post("/api/connect/" + agent, headers, "{}", "application/json");
    if (!r) {
        std::fprintf(stderr,
                     "bmoe-server connect: no server answers at %s: start it first (or name it with --server)\n",
                     server.c_str());
        return 1;
    }
    const json body = json::parse(r->body, nullptr, false);
    if (r->status != 200 || body.is_discarded()) {
        const std::string why = body.is_object() ? body.value("error", r->body) : r->body;
        std::fprintf(stderr, "bmoe-server connect: %s\n", why.c_str());
        return 1;
    }
    if (agent.empty()) {
        for (const json & c : body.value("clients", json::array()))
            std::printf("  %-12s %-16s %s\n", c.value("id", "").c_str(), c.value("name", "").c_str(),
                        state_text(c).c_str());
        if (!body.value("model", json()).is_string())
            std::printf("No model is loaded: agents are set up for the one you load next.\n");
        return 0;
    }
    if (off) {
        std::printf("%s is disconnected: its settings are as they were before.\n", agent.c_str());
        for (const json & k : body.value("kept", json::array()))
            std::printf("  kept %s in %s: you changed it since\n", k.value("key", "").c_str(),
                        k.value("file", "").c_str());
        return 0;
    }
    std::printf("%s now uses this server.\n", agent.c_str());
    for (const json & f : body.value("files", json::array()))
        if (f.value("changed", false))
            std::printf("  changed %s%s\n", f.value("path", "").c_str(),
                        f.value("backup", json()).is_string()
                            ? (" (backup: " + f["backup"].get<std::string>() + ")").c_str()
                            : "");
    for (const json & s : body.value("skipped", json::array()))
        if (s.value("why", "") == "key")
            std::printf("  this server needs its API key: set it in %s yourself\n", agent.c_str());
    return 0;
}

} // namespace bmoe::server
