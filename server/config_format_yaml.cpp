#include "config_formats.h"

#include <cctype>
#include <memory>
#include <utility>

namespace bmoe::server::config_formats {

namespace {
// ─────────────────────────────────────────── YAML ───────────────────────────────────────────

struct YLine {
    size_t begin = 0, end = 0;
    int indent = 0;
    bool content = false; // not blank, not a comment, not a document marker
    std::string body;     // the line after its indent
};

bool yaml_lines(const std::string & s, std::vector<YLine> & out, std::string & err) {
    size_t b = 0;
    while (b < s.size()) {
        size_t e = s.find('\n', b);
        if (e == npos) e = s.size();
        YLine l;
        l.begin = b;
        l.end = e;
        size_t i = b;
        while (i < e && s[i] == ' ')
            ++i;
        if (i < e && s[i] == '\t') {
            err = "the settings are indented with tabs, which YAML does not allow";
            return false;
        }
        l.indent = (int) (i - b);
        l.body = s.substr(i, e - i);
        if (!l.body.empty() && l.body.back() == '\r') l.body.pop_back();
        l.content = !l.body.empty() && l.body[0] != '#' && l.body != "---" && l.body != "...";
        out.push_back(l);
        b = e + 1;
    }
    return true;
}

// A value's text without a trailing comment.
std::string yaml_strip_comment(const std::string & v) {
    char q = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        if (q) {
            if (v[i] == '\\' && q == '"')
                ++i;
            else if (v[i] == q)
                q = 0;
        } else if (v[i] == '"' || v[i] == '\'') {
            q = v[i];
        } else if (v[i] == '#' && (i == 0 || v[i - 1] == ' ')) {
            return trim(v.substr(0, i));
        }
    }
    return trim(v);
}

// `key: rest` → key, rest. False for a line that is not a mapping entry.
bool yaml_entry(const std::string & body, std::string & key, std::string & rest) {
    if (body.empty() || body[0] == '-' || body[0] == '#') {
        if (!(body.size() > 1 && body[0] == '-' && body[1] != ' ')) return false;
    }
    size_t i = 0;
    if (body[0] == '"' || body[0] == '\'') {
        const char q = body[0];
        std::string k;
        for (i = 1; i < body.size(); ++i) {
            if (q == '"' && body[i] == '\\' && i + 1 < body.size()) {
                k += body[++i];
            } else if (q == '\'' && body[i] == '\'' && i + 1 < body.size() && body[i + 1] == '\'') {
                k += '\'';
                ++i;
            } else if (body[i] == q) {
                break;
            } else {
                k += body[i];
            }
        }
        if (i >= body.size() || i + 1 >= body.size() || body[i + 1] != ':') return false;
        key = k;
        i += 2;
    } else {
        size_t c = npos;
        for (size_t j = 0; j < body.size(); ++j)
            if (body[j] == ':' && (j + 1 == body.size() || body[j + 1] == ' ')) {
                c = j;
                break;
            }
        if (c == npos) return false;
        key = trim(body.substr(0, c));
        i = c + 1;
    }
    rest = yaml_strip_comment(body.substr(i));
    return true;
}

int yaml_block_end(const std::vector<YLine> & L, int idx, int stop) {
    const int ind = L[idx].indent;
    int k = idx + 1;
    for (; k < stop; ++k) {
        if (!L[k].content) continue;
        // A sequence may sit at its key's own indent.
        if (L[k].indent > ind || (L[k].indent == ind && L[k].body[0] == '-' && L[idx].body[0] != '-')) continue;
        break;
    }
    return k;
}

// The last content line of [from, to), or from - 1 when there is none.
int yaml_last_content(const std::vector<YLine> & L, int from, int to) {
    int last = from - 1;
    for (int k = from; k < to; ++k)
        if (L[k].content) last = k;
    return last;
}

json yaml_scalar(const std::string & raw) {
    const std::string t = yaml_strip_comment(raw);
    if (t.empty() || t == "~" || t == "null") return nullptr;
    if (t[0] == '"' || t[0] == '{' || t[0] == '[') {
        // Double-quoted scalars and flow collections read as the JSON they almost always are.
        json v;
        return json_literal(t, v) ? v : json(t);
    }
    if (t[0] == '\'') {
        std::string out;
        for (size_t i = 1; i < t.size(); ++i) {
            if (t[i] == '\'' && i + 1 < t.size() && t[i + 1] == '\'') {
                out += '\'';
                ++i;
            } else if (t[i] == '\'') {
                break;
            } else {
                out += t[i];
            }
        }
        return json(out);
    }
    if (t == "true" || t == "True" || t == "TRUE") return true;
    if (t == "false" || t == "False" || t == "FALSE") return false;
    json num = json::parse(t, nullptr, false);
    if (!num.is_discarded() && num.is_number()) return num;
    return json(t);
}

json yaml_block(const std::vector<YLine> & L, int from, int to);

// The value of entry line `idx` (its inline text, or the block below it).
json yaml_entry_value(const std::vector<YLine> & L, int idx, const std::string & rest, int stop) {
    if (!rest.empty() && rest[0] != '|' && rest[0] != '>' && rest[0] != '&' && rest[0] != '!') return yaml_scalar(rest);
    const int end = yaml_block_end(L, idx, stop);
    return yaml_block(L, idx + 1, end);
}

json yaml_block(const std::vector<YLine> & L, int from, int to) {
    int first = from;
    while (first < to && !L[first].content)
        ++first;
    if (first >= to) return nullptr;
    const int ind = L[first].indent;
    if (L[first].body[0] == '-' && (L[first].body.size() == 1 || L[first].body[1] == ' ')) {
        json arr = json::array();
        for (int k = first; k < to; ++k) {
            if (!L[k].content || L[k].indent != ind || L[k].body[0] != '-') continue;
            int end = k + 1;
            while (end < to && (!L[end].content || L[end].indent > ind))
                ++end;
            const std::string item = trim(L[k].body.substr(1));
            std::string key, rest;
            if (item.empty()) {
                arr.push_back(yaml_block(L, k + 1, end));
            } else if (yaml_entry(item, key, rest)) {
                // `- key: v` and the keys below it, which line up with `key`.
                json obj = json::object();
                obj[key] = rest.empty() ? yaml_block(L, k + 1, end) : yaml_scalar(rest);
                if (!rest.empty()) {
                    json more = yaml_block(L, k + 1, end);
                    if (more.is_object())
                        for (auto it = more.begin(); it != more.end(); ++it)
                            obj[it.key()] = it.value();
                }
                arr.push_back(obj);
            } else {
                arr.push_back(yaml_scalar(item));
            }
        }
        return arr;
    }
    json obj = json::object();
    for (int k = first; k < to; ++k) {
        if (!L[k].content || L[k].indent != ind) continue;
        std::string key, rest;
        if (!yaml_entry(L[k].body, key, rest)) continue;
        obj[key] = yaml_entry_value(L, k, rest, to);
    }
    return obj;
}

// Entry `key` among the entries of [from, to) at their common indent, or -1.
int yaml_find(const std::vector<YLine> & L, int from, int to, const std::string & key) {
    int ind = -1;
    for (int k = from; k < to; ++k) {
        if (!L[k].content) continue;
        if (ind < 0) ind = L[k].indent;
        if (L[k].indent != ind) continue;
        std::string kk, rest;
        if (yaml_entry(L[k].body, kk, rest) && kk == key) return k;
    }
    return -1;
}

std::string yaml_key_text(const std::string & k) {
    bool plain = !k.empty() && (std::isalpha((unsigned char) k[0]) || k[0] == '_');
    for (char c : k)
        plain = plain && (std::isalnum((unsigned char) c) || c == '_' || c == '-' || c == '.' || c == '/');
    return plain ? k : json(k).dump();
}

// A string is written plain where YAML reads it back as the same string (most names, model ids
// and addresses), quoted otherwise; a restored value then reads as the person wrote it.
std::string yaml_scalar_text(const json & v) {
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        bool plain = !s.empty() && (std::isalnum((unsigned char) s[0]) || s[0] == '_' || s[0] == '/' || s[0] == '.');
        for (char c : s)
            plain = plain && (std::isalnum((unsigned char) c) || std::string("_./:-+@=").find(c) != std::string::npos);
        plain = plain && s.back() != ':' && s.find(": ") == std::string::npos;
        // Not a word YAML reads as something else, nor a number.
        static const char * words[] = {"true", "false", "null", "yes", "no", "on", "off", "y", "n", "~"};
        std::string lower;
        for (char c : s)
            lower += (char) std::tolower((unsigned char) c);
        for (const char * w : words)
            plain = plain && lower != w;
        const json num = json::parse(s, nullptr, false);
        plain = plain && (num.is_discarded() || !num.is_number());
        if (plain) return s;
    }
    return v.dump(-1, ' ', false, json::error_handler_t::replace);
}

// `key: value` at `ind`, a nested value written as a block below it.
std::string yaml_emit(const std::string & key, const json & v, const std::string & ind) {
    const std::string head = ind + yaml_key_text(key) + ":";
    if (v.is_object()) {
        if (v.empty()) return head + " {}\n";
        std::string out = head + "\n";
        for (auto it = v.begin(); it != v.end(); ++it)
            out += yaml_emit(it.key(), it.value(), ind + k_unit);
        return out;
    }
    if (v.is_array()) {
        if (v.empty()) return head + " []\n";
        std::string out = head + "\n";
        for (const json & item : v) {
            if (item.is_object() && !item.empty()) {
                bool lead = true;
                for (auto it = item.begin(); it != item.end(); ++it) {
                    std::string e = yaml_emit(it.key(), it.value(), ind + k_unit + k_unit);
                    if (lead) e.replace(0, ind.size() + 2 * k_unit.size(), ind + k_unit + "- ");
                    out += e;
                    lead = false;
                }
            } else {
                out += ind + k_unit + "- " + yaml_scalar_text(item) + "\n";
            }
        }
        return out;
    }
    return head + " " + yaml_scalar_text(v) + "\n";
}

bool yaml_doc(const std::string & text, std::vector<YLine> & L, std::string & err) {
    if (!yaml_lines(text, L, err)) return false;
    int first = -1;
    for (int k = 0; k < (int) L.size(); ++k)
        if (L[k].content) {
            first = k;
            break;
        }
    if (first >= 0) {
        const std::string b = yaml_strip_comment(L[first].body);
        std::string key, rest;
        if (b == "{}") {
            // An empty flow mapping is an empty file, as agents write a fresh one.
            L[first].content = false;
        } else if (!yaml_entry(L[first].body, key, rest)) {
            err = "the settings are not a YAML mapping";
            return false;
        }
    }
    return true;
}

} // namespace

bool yaml_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err) {
    out.reset();
    std::vector<YLine> L;
    if (!yaml_doc(text, L, err)) return false;
    int from = 0, to = (int) L.size();
    for (size_t d = 0; d < path.size(); ++d) {
        const int k = yaml_find(L, from, to, path[d]);
        if (k < 0) return true;
        std::string key, rest;
        yaml_entry(L[k].body, key, rest);
        if (d + 1 == path.size()) {
            out = yaml_entry_value(L, k, rest, to);
            return true;
        }
        if (!rest.empty()) {
            json v = yaml_scalar(rest);
            for (size_t e = d + 1; e < path.size(); ++e) {
                if (!v.is_object() || !v.contains(path[e])) return true;
                v = v[path[e]];
            }
            out = v;
            return true;
        }
        from = k + 1;
        to = yaml_block_end(L, k, to);
    }
    return true;
}

bool yaml_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err) {
    std::vector<YLine> L;
    if (!yaml_doc(text, L, err)) return false;
    // An empty-flow-mapping file starts over as an empty one.
    for (const YLine & l : L)
        if (!l.content && yaml_strip_comment(l.body) == "{}" && l.indent == 0) {
            if (!value) return true;
            text.replace(l.begin, l.end - l.begin, "");
            if (text.find_first_not_of(" \r\n") == npos) text.clear();
            L.clear();
            if (!yaml_lines(text, L, err)) return false;
            break;
        }
    int from = 0, to = (int) L.size(), parent = -1;
    for (size_t d = 0; d < path.size(); ++d) {
        const int k = yaml_find(L, from, to, path[d]);
        if (k >= 0) {
            std::string key, rest;
            yaml_entry(L[k].body, key, rest);
            const int end = yaml_block_end(L, k, to);
            if (d + 1 == path.size()) {
                const size_t b = L[k].begin;
                const int last = yaml_last_content(L, k, end);
                const size_t e = last + 1 < (int) L.size() ? L[last + 1].begin : text.size();
                const std::string ind(L[k].indent, ' ');
                std::string repl = value ? yaml_emit(path[d], *value, ind) : "";
                text.replace(b, e - b, repl);
                return true;
            }
            if (!rest.empty()) {
                err = "\"" + path[d] + "\" in the settings is written inline (" + rest +
                      "): change it by hand, or write it as a block";
                return false;
            }
            parent = k;
            from = k + 1;
            to = end;
            continue;
        }
        if (!value) return true;
        // Below the parent's last entry, at its entries' indent (or one level in, for none yet).
        int ind = parent < 0 ? 0 : L[parent].indent + (int) k_unit.size();
        for (int j = from; j < to; ++j)
            if (L[j].content) {
                ind = L[j].indent;
                break;
            }
        const json v = nest(path, d, *value);
        const std::string add = yaml_emit(path[d], v, std::string(ind, ' '));
        const int last = yaml_last_content(L, parent < 0 ? 0 : parent, to);
        size_t at;
        if (last < 0)
            at = 0;
        else
            at = last + 1 < (int) L.size() ? L[last + 1].begin : text.size();
        if (at == text.size() && !text.empty() && text.back() != '\n') {
            text += "\n";
            at = text.size();
        }
        text.insert(at, add);
        return true;
    }
    return true;
}

} // namespace bmoe::server::config_formats
