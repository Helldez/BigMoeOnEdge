// Connecting other apps to this server (docs/agent.md, "Connecting other apps"): the coding agents
// and apps the catalog lists (catalog/clients.json, data, not code), and for an agent whose settings
// live in files on this computer, one Connect that writes them and one Disconnect that gives them
// back as they were. JSON and files, no HTTP; the home folder and the program lookup are passed in,
// so a test works in a folder of its own.
//
// What Connect owns is a list of keys per file (the catalog's `set`), never a whole file: each key
// is written in place (config_edit.h), what it held before is kept in this server's own record
// (`<data>/connections.json`), and Disconnect puts that back only where the key still holds what
// Connect wrote. A key the person changed since is theirs, and is left as it is.
#pragma once

#include "json_util.h"

#include <functional>
#include <mutex>
#include <string>

namespace bmoe::server {

struct ConnectFacts {
    std::string origin; // http://127.0.0.1:8765: the address the client reaches this server at
    bool has_key = false;
    std::string model; // the loaded model's id, "" when none
    int context = 0;   // the context the model is served at, or would be; 0 when not known
    bool vision = false;
    bool reasoning = false;
    std::string home;     // the user's home folder, "" when there is none (a phone app)
    bool windows = false; // a catalog file's `path_windows` is the one used here
    // When this agent was first connected (ISO 8601, UTC), for settings that date an entry; set by
    // Connections itself, so a refresh writes the same date and does not count as a change.
    std::string connected_at;
    // Whether a program is on PATH (platform::find_program); a test passes its own.
    std::function<bool(const std::string &)> has_program;
};

// An agent's Connect state in GET /api/connect and the connect/disconnect answers (docs/agent.md):
// every key Connect wrote still holds it, some key was changed since, or not connected.
inline constexpr const char * k_state_connected = "connected";
inline constexpr const char * k_state_changed = "changed";
inline constexpr const char * k_state_off = "off";

// The most an agent is told to ask for in one answer: a long answer within the context, short of
// the whole of it, which would leave no room for the conversation itself.
inline constexpr int k_connect_max_output = 32768;

// `text` with the catalog's {{placeholders}} replaced (origin, base_url, model, api_key, context).
// `quoted`: each value is escaped for a double-quoted string (TOML and JSON read `\"` alike).
std::string fill_template(const std::string & text, const ConnectFacts & facts, bool quoted);

// What this server serves to other apps, for a screen that says so (GET /api/serving): where it
// answers (`base_url`, the OpenAI-style `/v1` under the origin), whether a key is asked, the model a
// request gets, and each protocol it speaks as {id, label, path}. The protocols are this server's
// own routes, said here once beside the clients that use them.
json serving_facts(const ConnectFacts & facts);

// The catalog's coding agents a conversation may use over the Agent Client Protocol: the entries
// with an `acp` whose command is a non-empty list of strings, as {id, name, acp: {command, needs}}
// (`needs` defaults to the command's program).
json acp_agents(const json & catalog);

class Connections {
public:
    // `catalog` is the parsed clients.json; `record_file` where what Connect wrote is kept
    // ("" keeps it in memory only, as a test may).
    Connections(json catalog, std::string record_file);

    // GET /api/connect: {local, home, key, model, clients: [...]} (docs/agent.md). `local`: the
    // client asking is on this computer; to one on the network the list is the settings to type on
    // its own computer, with no file of this one named and nothing to switch.
    json list(const ConnectFacts & facts, bool local) const;

    // POST /api/connect/<id>: write the agent's keys. `result` {state, files: [{path, backup}],
    // skipped: [{key, why}]}. False with an HTTP status and the reason; then no file was changed.
    bool connect(const std::string & id, const ConnectFacts & facts, json & result, int & status, std::string & err);

    // DELETE /api/connect/<id>: give back what each key held before Connect, where it still holds
    // what Connect wrote. `result` {files: [path], kept: [{file, key}]}: `kept`, the keys the person
    // changed since, left as they are.
    bool disconnect(const std::string & id, const ConnectFacts & facts, json & result, int & status, std::string & err);

    // After a model is loaded: every connected agent whose keys still hold what Connect wrote, and
    // whose settings say another model or context, is written again, so an agent asks for what the
    // server serves now. Agents the person changed by hand are left alone. Returns the ids written.
    std::vector<std::string> refresh(const ConnectFacts & facts);

    const json & catalog() const { return catalog_; }

private:
    json load_record() const;
    bool save_record(const json & record, std::string & err) const;

    json catalog_;
    std::string record_file_;
    mutable std::mutex m_; // one change at a time: each reads a file and writes it back
};

} // namespace bmoe::server
