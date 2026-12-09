#include "connect_command.h"

#include "access.h"
#include "json_util.h"

#include <cpp-httplib/httplib.h>

#include <cstdio>
#include <string>

namespace bmoe::server {

namespace {

// Where the server listens when started without --port, which is where this looks unless told.
constexpr const char * kDefaultServer = "http://127.0.0.1:8765";

void usage() {
    std::printf("usage: bmoe-server connect [<agent> [--off]] [--server URL] [--api-key-file FILE]\n"
                "  (no agent)   list the coding agents and whether each is connected\n"
                "  <agent>      write its settings so it uses this server's model\n"
                "  <agent> --off  give its settings back as they were\n"
                "  --server     the running server on this computer (default %s)\n"
                "  --api-key-file  the server's key, when it was started with one\n",
                kDefaultServer);
}

std::string state_text(const json & c) {
    if (c.value("kind", "") != "agent") return "set up by hand";
    if (c.value("installed", json()) == false) return "not installed";
    const std::string s = c.value("state", "off");
    if (s == "connected") return c.value("outdated", false) ? "connected (out of date)" : "connected";
    if (s == "changed") return "connected, changed by hand since";
    return "not connected";
}

} // namespace

int run_connect_command(int argc, char ** argv) {
    std::string agent, server = kDefaultServer, key_file;
    bool off = false;
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (a == "--off") {
            off = true;
        } else if ((a == "--server" || a == "--api-key-file") && i + 1 < argc) {
            (a == "--server" ? server : key_file) = argv[++i];
        } else if (!a.empty() && a[0] != '-' && agent.empty()) {
            agent = a;
        } else {
            usage();
            return 2;
        }
    }
    std::string key, err;
    if (!key_file.empty() && !read_api_key_file(key_file, key, err)) {
        std::fprintf(stderr, "bmoe-server connect: %s\n", err.c_str());
        return 2;
    }
    httplib::Client cli(server);
    cli.set_connection_timeout(5);
    cli.set_read_timeout(30);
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
