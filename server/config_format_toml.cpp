#include "config_format_flow.h"

#include <cctype>
#include <memory>
#include <utility>

namespace bmoe::server::config_formats {

namespace {
// ─────────────────────────────────────────── TOML ───────────────────────────────────────────

struct TLine {
    size_t begin = 0, end = 0; // end excludes the newline
    bool header = false;       // a [table] or [[array]] line outside a multi-line string
    ConfigPath name;           // the header's dotted name
};

// A dotted key (`a."b.c".d`) as its parts, quotes removed.
ConfigPath toml_dotted(const std::string & s) {
    ConfigPath out;
    std::string cur;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            const size_t e = s.find(c, i + 1);
            if (e == npos) return {};
            cur += s.substr(i + 1, e - i - 1);
            i = e;
        } else if (c == '.') {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(trim(cur));
    return out;
}

std::vector<TLine> toml_lines(const std::string & s) {
    std::vector<TLine> out;
    bool in_multi = false;
    std::string delim;
    size_t b = 0;
    while (b <= s.size()) {
        size_t e = s.find('\n', b);
        if (e == npos) e = s.size();
        if (b == s.size() && b == e) break;
        TLine l;
        l.begin = b;
        l.end = e;
        const std::string t = trim(s.substr(b, e - b));
        if (!in_multi && !t.empty() && t[0] == '[') {
            const bool arr = t.size() > 1 && t[1] == '[';
            const size_t close = t.find(arr ? "]]" : "]");
            if (close != npos) {
                l.header = true;
                l.name = toml_dotted(t.substr(arr ? 2 : 1, close - (arr ? 2 : 1)));
            }
        }
        // Multi-line strings: a header-looking line inside one is text, not a table.
        for (size_t i = 0; i + 3 <= t.size(); ++i) {
            const std::string tri = t.substr(i, 3);
            if (!in_multi && (tri == "\"\"\"" || tri == "'''")) {
                in_multi = true;
                delim = tri;
                i += 2;
            } else if (in_multi && tri == delim) {
                in_multi = false;
                i += 2;
            }
        }
        out.push_back(l);
        if (e == s.size()) break;
        b = e + 1;
    }
    return out;
}

// The key of a `key = value` line and where its value starts; false for any other line.
bool toml_key_line(const std::string & line, ConfigPath & key, std::string & value_text) {
    const std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == '[') return false;
    size_t eq = npos;
    char q = 0;
    for (size_t i = 0; i < t.size(); ++i) {
        if (q) {
            if (t[i] == q) q = 0;
        } else if (t[i] == '"' || t[i] == '\'') {
            q = t[i];
        } else if (t[i] == '=') {
            eq = i;
            break;
        }
    }
    if (eq == npos) return false;
    key = toml_dotted(t.substr(0, eq));
    value_text = trim(t.substr(eq + 1));
    return true;
}

json toml_scalar(const std::string & raw) {
    std::string t = raw;
    if (!t.empty() && t[0] == '"') {
        // A basic string's escapes are JSON's; what follows it (a comment) is cut first.
        const size_t close = [&] {
            for (size_t i = 1; i < t.size(); ++i) {
                if (t[i] == '\\')
                    ++i;
                else if (t[i] == '"')
                    return i;
            }
            return npos;
        }();
        if (close != npos) {
            json v;
            if (flow_literal(t.substr(0, close + 1), FlowSyntax::Json, v)) return v;
        }
        return json(t);
    }
    if (!t.empty() && t[0] == '\'') {
        const size_t close = t.find('\'', 1);
        return json(close == npos ? t : t.substr(1, close - 1));
    }
    const size_t hash = t.find('#');
    if (hash != npos) t = trim(t.substr(0, hash));
    if (t == "true") return true;
    if (t == "false") return false;
    std::string digits;
    for (char c : t)
        if (c != '_') digits += c;
    json num = json::parse(digits, nullptr, false);
    if (!num.is_discarded() && num.is_number()) return num;
    return json(t);
}

std::string toml_value_text(const json & v, std::string & err) {
    if (v.is_string()) return v.dump(-1, ' ', false, json::error_handler_t::replace);
    if (v.is_boolean() || v.is_number()) return v.dump();
    if (v.is_array()) {
        std::string out = "[";
        for (size_t i = 0; i < v.size(); ++i) {
            if (v[i].is_object() || v[i].is_array()) {
                err = "a nested array or table is not written into TOML";
                return "";
            }
            out += (i ? ", " : "") + toml_value_text(v[i], err);
        }
        return out + "]";
    }
    err = "a TOML key holds a string, a number, a boolean or an array";
    return "";
}

std::string toml_key_text(const std::string & k) {
    bool bare = !k.empty();
    for (char c : k)
        bare = bare && (std::isalnum((unsigned char) c) || c == '_' || c == '-');
    return bare ? k : json(k).dump();
}

} // namespace

bool toml_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err) {
    (void) err;
    out.reset();
    const std::vector<TLine> lines = toml_lines(text);
    if (path.size() == 1) {
        for (const TLine & l : lines) {
            if (l.header) break;
            ConfigPath k;
            std::string v;
            if (toml_key_line(text.substr(l.begin, l.end - l.begin), k, v) && k == path) {
                out = toml_scalar(v);
                return true;
            }
        }
        return true;
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].header || lines[i].name != path) continue;
        json obj = json::object();
        for (size_t j = i + 1; j < lines.size() && !lines[j].header; ++j) {
            ConfigPath k;
            std::string v;
            if (!toml_key_line(text.substr(lines[j].begin, lines[j].end - lines[j].begin), k, v)) continue;
            std::string name;
            for (size_t p = 0; p < k.size(); ++p)
                name += (p ? "." : "") + k[p];
            if (!v.empty() && v[0] == '[') {
                // An array of scalars, read as the JSON it nearly is.
                json a;
                obj[name] = flow_literal(v, FlowSyntax::Json, a) ? a : json(v);
            } else {
                obj[name] = toml_scalar(v);
            }
        }
        out = obj;
        return true;
    }
    return true;
}

size_t line_start_after(const std::string & text, const TLine & l) {
    return l.end < text.size() ? l.end + 1 : l.end;
}

bool toml_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err) {
    const std::vector<TLine> lines = toml_lines(text);
    if (path.size() == 1) {
        std::string line;
        if (value) {
            std::string e;
            const std::string v = toml_value_text(*value, e);
            if (!e.empty()) {
                err = e;
                return false;
            }
            line = toml_key_text(path[0]) + " = " + v;
        }
        size_t last_top = npos; // the last non-blank line before the first table
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].header) break;
            const std::string raw = text.substr(lines[i].begin, lines[i].end - lines[i].begin);
            ConfigPath k;
            std::string v;
            if (toml_key_line(raw, k, v) && k == path) {
                if (value)
                    text.replace(lines[i].begin, lines[i].end - lines[i].begin, line);
                else
                    text.erase(lines[i].begin, line_start_after(text, lines[i]) - lines[i].begin);
                return true;
            }
            if (!trim(raw).empty()) last_top = i;
        }
        if (!value) return true;
        // A top-level key must come before every table.
        if (last_top != npos) {
            const size_t at = line_start_after(text, lines[last_top]);
            if (at == text.size() && (text.empty() || text.back() != '\n')) text += "\n";
            text.insert(at == text.size() ? text.size() : at, line + "\n");
        } else {
            text.insert(0, line + "\n" + (text.empty() ? "" : "\n"));
        }
        return true;
    }
    std::string block;
    if (value) {
        if (!value->is_object()) {
            err = "a TOML table is written from an object";
            return false;
        }
        std::string head;
        for (size_t p = 0; p < path.size(); ++p)
            head += (p ? "." : "") + toml_key_text(path[p]);
        block = "[" + head + "]\n";
        for (auto it = value->begin(); it != value->end(); ++it) {
            std::string e;
            const std::string v = toml_value_text(it.value(), e);
            if (!e.empty()) {
                err = e;
                return false;
            }
            block += toml_key_text(it.key()) + " = " + v + "\n";
        }
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].header || lines[i].name != path) continue;
        size_t j = i + 1;
        while (j < lines.size() && !lines[j].header)
            ++j;
        // The table's own lines, without the blank lines and comments in front of the next table.
        size_t last = i;
        for (size_t k = i + 1; k < j; ++k) {
            const std::string t = trim(text.substr(lines[k].begin, lines[k].end - lines[k].begin));
            if (!t.empty() && t[0] != '#') last = k;
        }
        const size_t b = lines[i].begin;
        const size_t e = line_start_after(text, lines[last]);
        if (value) {
            text.replace(b, e - b, block);
        } else {
            size_t bb = b;
            // And the blank line that set it apart.
            if (i > 0 && trim(text.substr(lines[i - 1].begin, lines[i - 1].end - lines[i - 1].begin)).empty())
                bb = lines[i - 1].begin;
            text.erase(bb, e - bb);
        }
        return true;
    }
    if (!value) return true;
    if (!text.empty() && text.back() != '\n') text += "\n";
    if (!text.empty()) text += "\n";
    text += block;
    return true;
}

} // namespace bmoe::server::config_formats
