#include "connect.h"

#include "fs_util.h"
#include "api_paths.h"
#include "atomic_file.h"

#include "config_edit.h"
#include "platform.h"

#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

// The lines that framed what an earlier version of this server wrote into a TOML file, as one block.
// Connect now owns keys, not a block: a block found is taken out, being this server's own.
constexpr const char * k_legacy_block_begin = "# >>> bmoe-server";
constexpr const char * k_legacy_block_end = "# <<< bmoe-server";

// The model an agent is told to ask for while none is loaded: the server answers every request
// with the model it has, whatever the request names, and Connect writes the real name again when a
// model is loaded (Connections::refresh).
constexpr const char * k_no_model = "bmoe";
// What a client sends as its key where the server asks for none: any value is accepted, and some
// clients refuse an empty one.
constexpr const char * k_no_key = "local";

std::string escape(const std::string & v) {
    std::string out;
    for (char c : v) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

void replace_all(std::string & s, const std::string & from, const std::string & to) {
    size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        s.replace(at, from.size(), to);
        at += to.size();
    }
}

std::string expand_home(const std::string & file, const std::string & home) {
    if (file.compare(0, 2, "~/") != 0) return file;
    if (home.empty()) return "";
    // The catalog spells paths with '/'; shown and opened in the platform's own separator.
    return (fs::u8path(home) / fs::u8path(file.substr(2))).make_preferred().u8string();
}

const json * find_entry(const json & catalog, const std::string & id) {
    if (!catalog.is_object() || !catalog.contains("clients") || !catalog["clients"].is_array()) return nullptr;
    for (const json & c : catalog["clients"])
        if (c.is_object() && c.value("id", "") == id) return &c;
    return nullptr;
}

bool read_file(const std::string & path, std::string & out, bool & exists) {
    std::error_code ec;
    exists = fs::exists(fs::u8path(path), ec);
    out.clear();
    if (!exists) return true;
    return read_file_bytes(fs::u8path(path), out);
}

void strip_legacy_block(std::string & text) {
    const size_t b = text.find(k_legacy_block_begin);
    if (b == std::string::npos) return;
    const size_t e = text.find(k_legacy_block_end, b);
    if (e == std::string::npos) return;
    size_t after = text.find('\n', e);
    after = after == std::string::npos ? text.size() : after + 1;
    size_t from = b;
    // And the blank line the block was set apart with.
    if (from >= 2 && text[from - 1] == '\n' && text[from - 2] == '\n') --from;
    text.erase(from, after - from);
}

bool key_path(const json & k, ConfigPath & out) {
    out.clear();
    if (!k.is_array() || k.empty()) return false;
    for (const json & p : k) {
        if (!p.is_string() || p.get<std::string>().empty()) return false;
        out.push_back(p.get<std::string>());
    }
    return true;
}

std::string key_text(const ConfigPath & k) {
    std::string out;
    for (size_t i = 0; i < k.size(); ++i)
        out += (i ? "." : "") + k[i];
    return out;
}

int max_output(const ConnectFacts & f) {
    return f.context > 0 && f.context < k_connect_max_output ? f.context : k_connect_max_output;
}

// A catalog value with this server's facts in it. A string that is exactly one numeric or list
// placeholder becomes that number or list; any other string has its placeholders filled as text.
// `key_ref` is how the agent reads the server's key itself (the client's `key_ref`, an environment
// variable in the agent's own syntax): with a key, {{api_key}} is that reference, since the key is
// never written into another program's files, and {{api_key_ref}} is it too; without one,
// {{api_key}} is "local" and a member whose value is {{api_key_ref}} is left out.
json render(const json & v, const ConnectFacts & f, const std::string & key_ref) {
    if (v.is_object()) {
        json out = json::object();
        for (auto it = v.begin(); it != v.end(); ++it) {
            json x = render(it.value(), f, key_ref);
            if (!x.is_null() || it.value().is_null()) out[fill_template(it.key(), f, false)] = std::move(x);
        }
        return out;
    }
    if (v.is_array()) {
        json out = json::array();
        for (const json & x : v)
            out.push_back(render(x, f, key_ref));
        return out;
    }
    if (!v.is_string()) return v;
    std::string s = v.get<std::string>();
    if (s == "{{context}}") return f.context;
    if (s == "{{max_output}}") return max_output(f);
    if (s == "{{vision}}") return f.vision;
    if (s == "{{reasoning}}") return f.reasoning;
    if (s == "{{input}}") return f.vision ? json::array({"text", "image"}) : json::array({"text"});
    if (s == "{{api_key_ref}}") return f.has_key ? json(key_ref) : json(nullptr);
    if (s == "{{auth_none}}") return f.has_key ? json(nullptr) : json("none");
    if (s == "{{connected_at}}") return f.connected_at;
    replace_all(s, "{{api_key}}", f.has_key ? key_ref : k_no_key);
    return fill_template(s, f, false);
}

bool mentions_key(const json & v) {
    if (v.is_string()) return v.get<std::string>().find("{{api_key}}") != std::string::npos;
    if (v.is_object() || v.is_array())
        for (const json & x : v)
            if (mentions_key(x)) return true;
    return false;
}

// Whether the agent holds a login of its own (the catalog's `login`: a key in one of its files).
// Only whether a value is there is read, never what it is.
bool has_login(const json & c, const std::string & home) {
    if (!c.value("login", json()).is_array()) return false;
    for (const json & l : c["login"]) {
        if (!l.is_object()) continue;
        const std::string path = expand_home(l.value("file", ""), home);
        ConfigPath k;
        ConfigFormat fmt = ConfigFormat::Json; // a login file's `format`, as a settings file's; json by default
        if (path.empty() || !key_path(l.value("key", json()), k) ||
            !config_format_from_name(l.value("format", "json"), fmt))
            continue;
        std::string text;
        bool exists = false;
        if (!read_file(path, text, exists) || !exists) continue;
        std::optional<json> v;
        std::string err;
        if (config_get(fmt, text, k, v, err) && v && !v->is_null() && !(v->is_string() && v->empty()) &&
            !(v->is_object() && v->empty()))
            return true;
    }
    return false;
}

// What Connect would write for one key now, or why it would not (`why` non-empty).
struct Wanted {
    ConfigPath key;
    json value;
    std::string why;
};

struct WantedFile {
    std::string path;
    std::string format_name;
    ConfigFormat format = ConfigFormat::Json;
    std::vector<Wanted> keys;
};

std::string iso_time(long long t) {
    char buf[32];
    const std::tm tm = platform::utc_time((std::time_t) t);
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S.000Z", &tm);
    return buf;
}

// `f` with the date this agent was first connected.
ConnectFacts dated_at(const ConnectFacts & f, long long at) {
    ConnectFacts out = f;
    out.connected_at = iso_time(at);
    return out;
}

// The date this agent was first connected: the record's, or now for a first Connect.
ConnectFacts dated(const ConnectFacts & f, const json & rec) {
    return dated_at(f, rec.is_object() ? rec.value("connected", (long long) std::time(nullptr))
                                       : (long long) std::time(nullptr));
}

// A catalog file's path on this computer, unexpanded: its `path_windows` where one is given and the
// paths here are Windows', else its `path`.
std::string catalog_path(const json & file, const ConnectFacts & f) {
    const std::string windows = file.value("path_windows", "");
    return f.windows && !windows.empty() ? windows : file.value("path", "");
}

bool plan_client(const json & c, const ConnectFacts & f, std::vector<WantedFile> & out, std::string & err) {
    out.clear();
    const bool login = has_login(c, f.home);
    const std::string key_ref = c.value("key_ref", "");
    for (const json & file : c.value("files", json::array())) {
        WantedFile w;
        // With no home here (a client on another device) the path stays the catalog's: shown, never written.
        const std::string raw = catalog_path(file, f);
        w.path = f.home.empty() ? raw : expand_home(raw, f.home);
        w.format_name = file.value("format", "");
        if (w.path.empty() || !config_format_from_name(w.format_name, w.format)) {
            err = "the catalog's entry names a file or format the server does not write";
            return false;
        }
        for (const json & e : file.value("set", json::array())) {
            Wanted k;
            if (!e.is_object() || !key_path(e.value("key", json()), k.key) || !e.contains("value")) {
                err = "the catalog's entry has a key without a path or a value";
                return false;
            }
            const std::string when = e.value("when", "");
            if (when == "no_login" && login)
                k.why = "login";
            else if (when == "key" && !f.has_key)
                k.why = "no_key";
            else if (!when.empty() && when != "no_login" && when != "key")
                k.why = "condition";
            // The key itself is never written into another program's files: an agent that cannot
            // read it from its environment (no `key_ref`) is told to set it, and this key is left out.
            if (k.why.empty() && f.has_key && key_ref.empty() && mentions_key(e["value"])) k.why = "key";
            if (k.why.empty()) {
                k.value = render(e["value"], f, key_ref);
                if (e.value("as", "") == "string" && !k.value.is_string()) k.value = k.value.dump();
            }
            w.keys.push_back(std::move(k));
        }
        out.push_back(std::move(w));
    }
    if (out.empty()) err = "this app's settings are not a file the server writes: copy them by hand";
    return !out.empty();
}

const json * record_key(const json & rec, const std::string & path, const ConfigPath & key) {
    // References into `rec` itself: what is returned must outlive this call.
    if (!rec.is_object() || !rec.contains("files") || !rec["files"].is_array()) return nullptr;
    for (const json & f : rec["files"]) {
        if (!f.is_object() || f.value("path", "") != path || !f.contains("keys") || !f["keys"].is_array()) continue;
        for (const json & k : f["keys"]) {
            ConfigPath kp;
            if (k.is_object() && key_path(k.value("key", json()), kp) && kp == key) return &k;
        }
    }
    return nullptr;
}

// How many of the levels above `key` the file already has: what Connect makes beyond them is its
// own, and Disconnect takes it away again once empty.
size_t existing_parents(ConfigFormat fmt, const std::string & text, const ConfigPath & key) {
    for (size_t d = 1; d < key.size(); ++d) {
        std::optional<json> v;
        std::string err;
        if (!config_get(fmt, text, ConfigPath(key.begin(), key.begin() + d), v, err) || !v) return d - 1;
    }
    return key.size() - 1;
}

// Give `key` back what it held: its old value, or nothing, and then the levels above it that
// Connect made, where they are empty now.
bool give_back(ConfigFormat fmt, std::string & text, const ConfigPath & key, const json & rk, std::string & err) {
    if (rk.value("had", false)) return config_set(fmt, text, key, rk.value("was", json()), err);
    if (!config_set(fmt, text, key, std::nullopt, err)) return false;
    const size_t keep = rk.value("parents", key.size() - 1);
    for (size_t d = key.size() - 1; d > keep; --d) {
        const ConfigPath parent(key.begin(), key.begin() + d);
        std::optional<json> v;
        if (!config_get(fmt, text, parent, v, err) || !v) continue;
        if (!(v->is_null() || ((v->is_object() || v->is_array()) && v->empty()))) break;
        if (!config_set(fmt, text, parent, std::nullopt, err)) return false;
    }
    return true;
}

struct FileState {
    std::string path;
    ConfigFormat format = ConfigFormat::Json;
    std::string before, text;
    bool existed = false;
    bool readable = true;
};

// The agent's state from its record and its files now (k_state_*).
std::string record_state(const json & rec) {
    if (!rec.is_object()) return k_state_off;
    for (const json & f : rec.value("files", json::array())) {
        ConfigFormat fmt;
        if (!config_format_from_name(f.value("format", ""), fmt)) return k_state_changed;
        std::string text;
        bool exists = false;
        if (!read_file(f.value("path", ""), text, exists)) return k_state_changed;
        for (const json & k : f.value("keys", json::array())) {
            ConfigPath kp;
            std::optional<json> cur;
            std::string err;
            if (!key_path(k.value("key", json()), kp) || !config_get(fmt, text, kp, cur, err) || !cur ||
                *cur != k.value("wrote", json()))
                return k_state_changed;
        }
    }
    return k_state_connected;
}

// Whether what Connect would write now differs from what it wrote (another model, context, login).
bool record_outdated(const json & rec, const std::vector<WantedFile> & plan) {
    size_t wanted = 0, held = 0;
    for (const WantedFile & w : plan)
        for (const Wanted & k : w.keys) {
            const json * r = record_key(rec, w.path, k.key);
            if (!k.why.empty()) {
                if (r) return true;
                continue;
            }
            ++wanted;
            if (!r || r->value("wrote", json()) != k.value) return true;
        }
    for (const json & f : rec.value("files", json::array()))
        held += f.value("keys", json::array()).size();
    return held != wanted;
}

} // namespace

json acp_agents(const json & catalog) {
    json out = json::array();
    if (!catalog.is_object() || !catalog.value("clients", json()).is_array()) return out;
    for (const json & c : catalog["clients"]) {
        if (!c.is_object() || !c.value("acp", json()).is_object()) continue;
        const std::string id = c.value("id", ""), name = c.value("name", "");
        const json command = c["acp"].value("command", json());
        if (id.empty() || name.empty() || id == "builtin" || !command.is_array() || command.empty()) continue;
        bool strings = true;
        for (const json & a : command)
            strings = strings && a.is_string() && !a.get<std::string>().empty();
        if (!strings) continue;
        json needs = c["acp"].value("needs", json::array({command[0]}));
        if (!needs.is_array()) needs = json::array({command[0]});
        out.push_back({{"id", id}, {"name", name}, {"acp", {{"command", command}, {"needs", needs}}}});
    }
    return out;
}

std::string fill_template(const std::string & text, const ConnectFacts & f, bool quoted) {
    const auto v = [&](const std::string & s) { return quoted ? escape(s) : s; };
    std::string s = text;
    replace_all(s, "{{origin}}", v(f.origin));
    replace_all(s, "{{base_url}}", v(f.origin + k_openai_base_path));
    replace_all(s, "{{model}}", v(f.model.empty() ? k_no_model : f.model));
    replace_all(s, "{{context}}", std::to_string(f.context));
    replace_all(s, "{{max_output}}", std::to_string(max_output(f)));
    // The key itself is never written into a snippet or a file: a client is told where it is.
    replace_all(s, "{{api_key}}", v(f.has_key ? "<this server's API key>" : k_no_key));
    return s;
}

json serving_facts(const ConnectFacts & facts) {
    // The protocols the routes of chat_routes.cpp and llama_routes.cpp answer (docs/server-api.md): OpenAI's chat and
    // responses, Anthropic's messages, and llama-server's own endpoints, each at its path.
    struct Served {
        const char *id, *label, *path;
    };
    static constexpr Served k_served[] = {
        {"openai", "OpenAI-compatible", k_openai_base_path},
        {"anthropic", "Anthropic Messages", k_anthropic_messages_path},
        {"llama-server", "llama-server", k_llama_completion_path},
    };
    json apis = json::array();
    for (const Served & s : k_served)
        apis.push_back({{"id", s.id}, {"label", s.label}, {"path", s.path}});
    return json{{"origin", facts.origin},
                {"base_url", facts.origin + k_openai_base_path},
                {"key_required", facts.has_key},
                {"model", facts.model},
                {"apis", apis}};
}

// A snippet with its key lines settled: a line holding {{api_key_ref}} is there only when the server
// has a key (and then names where the agent reads it), one holding {{auth_none}} only when it has none.
std::string snippet_text(const json & c, const ConnectFacts & f) {
    const std::string text = c.value("snippet", ""), ref = c.value("key_ref", "");
    std::string out;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        const size_t end = nl == std::string::npos ? text.size() : nl + 1;
        std::string line = text.substr(at, end - at);
        at = end;
        const bool ref_line = line.find("{{api_key_ref}}") != std::string::npos;
        const bool none_line = line.find("{{auth_none}}") != std::string::npos;
        if ((ref_line && (!f.has_key || ref.empty())) || (none_line && f.has_key)) continue;
        replace_all(line, "{{api_key_ref}}", ref);
        replace_all(line, "{{auth_none}}", "none");
        out += line;
    }
    return fill_template(out, f, false);
}

// The first file Connect writes for an agent, as a path on this computer: an agent that reads a
// settings file of its own is started with it, and the person's own settings stay its default. From
// another device there is no home here to expand, and the path reads as the catalog's.
std::string first_file_path(const json & c, const ConnectFacts & f) {
    const json files = c.value("files", json::array());
    if (files.empty() || !files[0].is_object()) return "";
    const std::string raw = catalog_path(files[0], f);
    return f.home.empty() ? raw : expand_home(raw, f.home);
}

// A catalog text filled in, {{file}} included (quoted where the path has a space, for a command).
std::string with_file(const std::string & text, const json & c, const ConnectFacts & f, bool command) {
    std::string out = fill_template(text, f, false);
    if (out.find("{{file}}") != std::string::npos) {
        std::string path = first_file_path(c, f);
        if (command && path.find(' ') != std::string::npos) path = '"' + path + '"';
        replace_all(out, "{{file}}", path);
    }
    return out;
}

// What to copy to set an agent up by hand: each file Connect would write, as the keys it would set
// make it from nothing, under a comment naming where it goes, then the command that starts the agent
// on it. Built from the catalog's `set`, the one description of what an agent needs, so what Connect
// writes and what a person copies cannot drift apart. A key the agent cannot read from its
// environment is shown with a stand-in for the server's key, which is never written anywhere.
std::string by_hand_text(const json & c, const ConnectFacts & f) {
    std::vector<WantedFile> files;
    std::string err;
    if (!plan_client(c, f, files, err)) return "";
    std::string out;
    for (const WantedFile & w : files) {
        std::string text;
        for (const Wanted & k : w.keys) {
            json v = k.value;
            if (k.why == "key")
                v = fill_template("{{api_key}}", f, false);
            else if (!k.why.empty())
                continue;
            if (!config_set(w.format, text, k.key, v, err)) return "";
        }
        const char * comment = w.format == ConfigFormat::Json ? "// " : "# ";
        out += comment + w.path + "\n" + text;
        if (!text.empty() && text.back() != '\n') out += '\n';
        out += '\n';
    }
    const std::string start = with_file(c.value("start", ""), c, f, true);
    if (!start.empty()) out += "Then start it with: " + start + "\n";
    return out;
}

Connections::Connections(json catalog, std::string record_file)
    : catalog_(std::move(catalog)), record_file_(std::move(record_file)) {
    // An entry's `key_ref` names the catalog's one `key_env` as {{key_env}}: settled here, once, so
    // the variable's name is written in one place.
    if (!catalog_.is_object() || !catalog_.value("clients", json()).is_array()) return;
    const std::string env = catalog_.value("key_env", "");
    for (json & c : catalog_["clients"])
        if (c.is_object() && c.value("key_ref", json()).is_string()) {
            std::string ref = c["key_ref"].get<std::string>();
            replace_all(ref, "{{key_env}}", env);
            c["key_ref"] = ref;
        }
}

json Connections::load_record() const {
    json r;
    std::string text;
    bool exists = false;
    if (!record_file_.empty() && read_file(record_file_, text, exists) && exists) {
        r = json::parse(text, nullptr, false);
        if (r.is_discarded()) r = json();
    }
    if (!r.is_object()) r = json::object();
    if (!r.value("clients", json()).is_object()) r["clients"] = json::object();
    return r;
}

bool Connections::save_record(const json & record, std::string & err) const {
    if (record_file_.empty()) return true;
    return write_file_atomic(record_file_, record.dump(2) + "\n", false, err);
}

json Connections::list(const ConnectFacts & facts, bool local) const {
    std::lock_guard<std::mutex> lk(m_);
    const bool here = local && !facts.home.empty();
    json out = {{"local", local},
                {"home", !facts.home.empty()},
                {"key", facts.has_key},
                {"model", facts.model.empty() ? json(nullptr) : json(facts.model)},
                {"clients", json::array()}};
    if (!catalog_.is_object() || !catalog_.value("clients", json()).is_array()) return out;
    const json record = here ? load_record() : json::object();
    for (const json & c : catalog_["clients"]) {
        if (!c.is_object() || c.value("id", "").empty() || c.value("name", "").empty()) continue;
        const bool agent = c.value("files", json()).is_array() && !c["files"].empty();
        if (!agent && c.value("snippet", "").empty()) continue;
        const std::string id = c.value("id", "");
        json item = {{"id", id},
                     {"name", c.value("name", "")},
                     {"kind", agent ? "agent" : "app"},
                     {"about", c.value("about", "")},
                     {"how", with_file(c.value("how", ""), c, facts, false)},
                     {"snippet", agent ? by_hand_text(c, facts) : snippet_text(c, facts)},
                     {"start", with_file(c.value("start", ""), c, facts, true)},
                     {"install", c.value("install", "")},
                     {"writable", false},
                     {"installed", nullptr},
                     {"state", k_state_off},
                     {"outdated", false},
                     {"needs_key", false},
                     {"key_env", nullptr},
                     {"files", json::array()}};
        // With a key, an agent that reads it from its environment needs it set there, wherever it runs.
        if (agent && facts.has_key && !c.value("key_ref", "").empty()) item["key_env"] = catalog_.value("key_env", "");
        if (agent && here) {
            std::vector<WantedFile> plan;
            std::string err;
            const json & rec = record["clients"].value(id, json());
            if (plan_client(c, dated(facts, rec), plan, err)) {
                item["writable"] = true;
                bool found = false;
                for (const json & p : c.value("find", json::array()))
                    if (p.is_string()) {
                        std::error_code ec;
                        const std::string path = expand_home(p.get<std::string>(), facts.home);
                        found = found || (!path.empty() && fs::exists(fs::u8path(path), ec));
                    }
                for (const json & p : c.value("programs", json::array()))
                    if (p.is_string() && facts.has_program) found = found || facts.has_program(p.get<std::string>());
                item["installed"] = found;
                for (const WantedFile & w : plan) {
                    item["files"].push_back(w.path);
                    for (const Wanted & k : w.keys)
                        if (k.why == "key") item["needs_key"] = true;
                }
                item["state"] = record_state(rec);
                item["outdated"] = rec.is_object() && record_outdated(rec, plan);
            }
        }
        out["clients"].push_back(item);
    }
    return out;
}

namespace {

// Write every file, or none: a file that fails puts back the ones written before it.
bool commit(std::vector<FileState> & files, bool backup, json & written, std::string & err) {
    written = json::array();
    std::vector<size_t> done;
    for (size_t i = 0; i < files.size(); ++i) {
        FileState & f = files[i];
        if (f.text == f.before) {
            written.push_back({{"path", f.path}, {"backup", nullptr}, {"changed", false}});
            continue;
        }
        std::string saved, e;
        if (backup && f.existed) {
            char stamp[32];
            const std::time_t t = std::time(nullptr);
            const std::tm tm = platform::utc_time(t);
            std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
            saved = f.path + ".bmoe-backup-" + stamp;
            std::error_code ec;
            fs::copy_file(fs::u8path(f.path), fs::u8path(saved), fs::copy_options::overwrite_existing, ec);
            if (ec) e = "could not back up " + f.path + ": " + ec.message();
        }
        if (e.empty()) write_file_atomic(f.path, f.text, false, e);
        if (!e.empty()) {
            // Put back the files written before this one: all of the change, or none of it.
            for (size_t j : done) {
                std::string ignored;
                if (files[j].existed) {
                    write_file_atomic(files[j].path, files[j].before, false, ignored);
                } else {
                    std::error_code ec;
                    fs::remove(fs::u8path(files[j].path), ec);
                }
            }
            err = e;
            return false;
        }
        done.push_back(i);
        written.push_back(
            {{"path", f.path}, {"backup", saved.empty() ? json(nullptr) : json(saved)}, {"changed", true}});
    }
    return true;
}

bool open_file(const std::string & path, ConfigFormat format, FileState & f, std::string & err) {
    f.path = path;
    f.format = format;
    if (!read_file(path, f.before, f.existed)) {
        err = "could not read " + path;
        return false;
    }
    f.text = f.before;
    if (format == ConfigFormat::Toml) strip_legacy_block(f.text);
    return true;
}

// Connect, with m_ held. `by_person`: a Connect someone asked for, which also takes back the keys
// they changed; a refresh does not get here for an agent with such keys.
bool connect_locked(const json & catalog,
                    json & record,
                    const std::string & id,
                    const ConnectFacts & facts,
                    json & result,
                    int & status,
                    std::string & err) {
    const json * c = find_entry(catalog, id);
    if (!c) {
        status = 404;
        err = "no such app";
        return false;
    }
    if (facts.home.empty()) {
        status = 400;
        err = "this computer has no home folder for an agent's settings: set it up by hand";
        return false;
    }
    const json prev = record["clients"].value(id, json());
    // One timestamp for both the {{connected_at}} written and what the record keeps: two calls could
    // straddle a second and leave a fresh Connect looking out of date to refresh().
    const long long connected =
        prev.is_object() ? prev.value("connected", (long long) std::time(nullptr)) : (long long) std::time(nullptr);
    std::vector<WantedFile> plan;
    if (!plan_client(*c, dated_at(facts, connected), plan, err)) {
        status = 400;
        return false;
    }
    const bool first = !prev.is_object();
    std::vector<FileState> files;
    json rec_files = json::array();
    json skipped = json::array();
    for (const WantedFile & w : plan) {
        FileState f;
        if (!open_file(w.path, w.format, f, err)) {
            status = 500;
            return false;
        }
        json keys = json::array();
        const std::string original = f.text; // levels made by this Connect are counted against it
        for (const Wanted & k : w.keys) {
            std::optional<json> cur;
            std::string e;
            if (!config_get(w.format, f.text, k.key, cur, e)) {
                status = 409;
                err = w.path + ": " + e + ". It was not changed; set it up by hand.";
                return false;
            }
            const json * r = record_key(prev, w.path, k.key);
            if (!k.why.empty()) {
                // A key Connect wrote before and would not write now goes back to what it was.
                if (r && cur && *cur == r->value("wrote", json())) {
                    if (!give_back(w.format, f.text, k.key, *r, e)) {
                        status = 409;
                        err = w.path + ": " + e;
                        return false;
                    }
                }
                skipped.push_back({{"file", w.path}, {"key", key_text(k.key)}, {"why", k.why}});
                continue;
            }
            const bool had = r ? r->value("had", false) : cur.has_value();
            const json was = r ? r->value("was", json()) : (cur ? *cur : json());
            const size_t parents =
                r ? r->value("parents", k.key.size() - 1) : existing_parents(w.format, original, k.key);
            if (!config_set(w.format, f.text, k.key, k.value, e)) {
                status = 409;
                err = w.path + ": " + e + ". It was not changed; set it up by hand.";
                return false;
            }
            json rk = {{"key", k.key}, {"wrote", k.value}, {"had", had}};
            if (had)
                rk["was"] = was;
            else
                rk["parents"] = parents;
            keys.push_back(rk);
        }
        // A file this agent did not have is Connect's: Disconnect removes it again once empty.
        const bool created = prev.is_object() ? [&] {
            for (const json & pf : prev.value("files", json::array()))
                if (pf.value("path", "") == w.path) return pf.value("created", false);
            return !f.existed;
        }()
                                              : !f.existed;
        rec_files.push_back({{"path", w.path}, {"format", w.format_name}, {"created", created}, {"keys", keys}});
        files.push_back(std::move(f));
    }
    // A key of an earlier Connect in a file the catalog no longer names stays as it is: nothing
    // here knows how to read that file any more.
    json written;
    if (!commit(files, first, written, err)) {
        status = 500;
        return false;
    }
    record["clients"][id] = {{"connected", connected}, {"files", rec_files}};
    result = {{"state", k_state_connected}, {"files", written}, {"skipped", skipped}};
    return true;
}

} // namespace

bool Connections::connect(
    const std::string & id, const ConnectFacts & facts, json & result, int & status, std::string & err) {
    std::lock_guard<std::mutex> lk(m_);
    err.clear();
    json record = load_record();
    if (!connect_locked(catalog_, record, id, facts, result, status, err)) return false;
    if (!save_record(record, err)) {
        status = 500;
        err = "the settings were written, but what was there before could not be kept (" + err +
              "): Disconnect will not be able to put it back";
        return false;
    }
    return true;
}

bool Connections::disconnect(
    const std::string & id, const ConnectFacts & facts, json & result, int & status, std::string & err) {
    (void) facts;
    std::lock_guard<std::mutex> lk(m_);
    err.clear();
    json record = load_record();
    const json rec = record["clients"].value(id, json());
    result = {{"state", k_state_off}, {"files", json::array()}, {"kept", json::array()}};
    if (!rec.is_object()) {
        if (!find_entry(catalog_, id)) {
            status = 404;
            err = "no such app";
            return false;
        }
        return true; // not connected: nothing to give back
    }
    std::vector<FileState> files;
    for (const json & rf : rec.value("files", json::array())) {
        ConfigFormat fmt;
        if (!config_format_from_name(rf.value("format", ""), fmt)) continue;
        FileState f;
        if (!open_file(rf.value("path", ""), fmt, f, err)) {
            status = 500;
            return false;
        }
        for (const json & k : rf.value("keys", json::array())) {
            ConfigPath kp;
            if (!key_path(k.value("key", json()), kp)) continue;
            std::optional<json> cur;
            std::string e;
            if (!config_get(fmt, f.text, kp, cur, e)) {
                // A file that no longer reads: its keys are the person's now.
                result["kept"].push_back({{"file", f.path}, {"key", key_text(kp)}});
                continue;
            }
            if (!cur || *cur != k.value("wrote", json())) {
                if (cur) result["kept"].push_back({{"file", f.path}, {"key", key_text(kp)}});
                continue;
            }
            if (!give_back(fmt, f.text, kp, k, e)) {
                result["kept"].push_back({{"file", f.path}, {"key", key_text(kp)}});
                continue;
            }
        }
        files.push_back(std::move(f));
    }
    json written;
    if (!commit(files, false, written, err)) {
        status = 500;
        return false;
    }
    for (const json & w : written)
        if (w.value("changed", false)) result["files"].push_back(w["path"]);
    for (const json & rf : rec.value("files", json::array())) {
        if (!rf.value("created", false)) continue;
        std::string text;
        bool exists = false;
        const std::string path = rf.value("path", "");
        if (!read_file(path, text, exists) || !exists) continue;
        std::string bare;
        for (char c : text)
            if (!std::isspace((unsigned char) c)) bare += c;
        std::error_code ec;
        if (bare.empty() || bare == "{}") fs::remove(fs::u8path(path), ec);
    }
    record["clients"].erase(id);
    if (!save_record(record, err)) {
        status = 500;
        return false;
    }
    return true;
}

std::vector<std::string> Connections::refresh(const ConnectFacts & facts) {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<std::string> out;
    if (facts.home.empty()) return out;
    json record = load_record();
    bool any = false;
    std::vector<std::string> ids;
    for (auto it = record["clients"].begin(); it != record["clients"].end(); ++it)
        ids.push_back(it.key());
    for (const std::string & id : ids) {
        const json rec = record["clients"][id];
        const json * c = find_entry(catalog_, id);
        if (!c || record_state(rec) != k_state_connected) continue;
        std::vector<WantedFile> plan;
        std::string err;
        if (!plan_client(*c, dated(facts, rec), plan, err) || !record_outdated(rec, plan)) continue;
        json result;
        int status = 0;
        if (connect_locked(catalog_, record, id, facts, result, status, err)) {
            out.push_back(id);
            any = true;
        }
    }
    std::string err;
    if (any) save_record(record, err);
    return out;
}

} // namespace bmoe::server
