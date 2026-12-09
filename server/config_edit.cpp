#include "config_edit.h"

#include <cctype>
#include <memory>
#include <utility>

namespace bmoe::server {

namespace {

constexpr size_t npos = std::string::npos;
// The indent a new level gets where the file has none to copy.
const std::string k_unit = "  ";

std::string line_indent_at(const std::string & s, size_t pos) {
    size_t b = pos;
    while (b > 0 && s[b - 1] != '\n')
        --b;
    size_t e = b;
    while (e < s.size() && (s[e] == ' ' || s[e] == '\t'))
        ++e;
    return s.substr(b, e - b);
}

// Every line after the first gets `indent` in front: a value written below a key it is indented with.
std::string reindent(const std::string & block, const std::string & indent) {
    std::string out;
    for (size_t i = 0; i < block.size(); ++i) {
        out += block[i];
        if (block[i] == '\n' && i + 1 < block.size()) out += indent;
    }
    return out;
}

// ─────────────────────────────── JSON (with comments, JSON5 keys) ───────────────────────────────

struct JNode;

struct JMember {
    std::string key;
    size_t key_begin = 0;
    size_t value_begin = 0, value_end = 0;
    size_t comma = npos; // the comma after the value, npos when there is none
    std::unique_ptr<JNode> node;
};

struct JNode {
    char kind = 's'; // 'o' object, 'a' array, 's' scalar
    size_t begin = 0, end = 0;
    std::vector<JMember> members;
    json value;
};

class JsonReader {
public:
    explicit JsonReader(const std::string & s) : s_(s) {}

    // The document's one value, or none (`has` false) for a text of only blanks and comments.
    bool read(JNode & root, bool & has, std::string & err) {
        if (!skip()) return fail(err);
        has = i_ < s_.size();
        if (!has) return true;
        if (!value(root)) return fail(err);
        if (!skip()) return fail(err);
        if (i_ != s_.size()) {
            err_ = "unexpected text after the end of the settings";
            return fail(err);
        }
        return true;
    }

private:
    bool fail(std::string & err) {
        if (err_.empty()) err_ = "the settings could not be read";
        err = err_ + " (at byte " + std::to_string(i_) + ")";
        return false;
    }

    bool skip() {
        while (i_ < s_.size()) {
            const char c = s_[i_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++i_;
            } else if (c == '/' && i_ + 1 < s_.size() && s_[i_ + 1] == '/') {
                while (i_ < s_.size() && s_[i_] != '\n')
                    ++i_;
            } else if (c == '/' && i_ + 1 < s_.size() && s_[i_ + 1] == '*') {
                const size_t e = s_.find("*/", i_ + 2);
                if (e == npos) {
                    err_ = "a comment is not closed";
                    return false;
                }
                i_ = e + 2;
            } else {
                break;
            }
        }
        return true;
    }

    static void put_utf8(std::string & out, unsigned cp) {
        if (cp < 0x80) {
            out += (char) cp;
        } else if (cp < 0x800) {
            out += (char) (0xC0 | (cp >> 6));
            out += (char) (0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char) (0xE0 | (cp >> 12));
            out += (char) (0x80 | ((cp >> 6) & 0x3F));
            out += (char) (0x80 | (cp & 0x3F));
        } else {
            out += (char) (0xF0 | (cp >> 18));
            out += (char) (0x80 | ((cp >> 12) & 0x3F));
            out += (char) (0x80 | ((cp >> 6) & 0x3F));
            out += (char) (0x80 | (cp & 0x3F));
        }
    }

    bool hex4(unsigned & v) {
        if (i_ + 4 > s_.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s_[i_++];
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= (unsigned) (c - '0');
            else if (c >= 'a' && c <= 'f')
                v |= (unsigned) (c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                v |= (unsigned) (c - 'A' + 10);
            else
                return false;
        }
        return true;
    }

    bool string(std::string & out) {
        const char q = s_[i_++];
        while (i_ < s_.size()) {
            const char c = s_[i_++];
            if (c == q) return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i_ >= s_.size()) break;
            const char e = s_[i_++];
            switch (e) {
            case 'n':
                out += '\n';
                break;
            case 't':
                out += '\t';
                break;
            case 'r':
                out += '\r';
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case '\n':
                break; // a JSON5 line continuation
            case 'u': {
                unsigned cp = 0;
                if (!hex4(cp)) {
                    err_ = "a \\u escape is not four hex digits";
                    return false;
                }
                if (cp >= 0xD800 && cp < 0xDC00 && i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
                    i_ += 2;
                    unsigned lo = 0;
                    if (!hex4(lo)) {
                        err_ = "a \\u escape is not four hex digits";
                        return false;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                put_utf8(out, cp);
                break;
            }
            default:
                out += e;
                break; // \" \\ \/ \' and JSON5's identity escapes
            }
        }
        err_ = "a string is not closed";
        return false;
    }

    static bool ident_char(char c) { return std::isalnum((unsigned char) c) || c == '_' || c == '$'; }

    bool key(std::string & out) {
        if (i_ < s_.size() && (s_[i_] == '"' || s_[i_] == '\'')) return string(out);
        const size_t b = i_;
        while (i_ < s_.size() && ident_char(s_[i_]))
            ++i_;
        if (i_ == b) {
            err_ = "a key was expected";
            return false;
        }
        out = s_.substr(b, i_ - b);
        return true;
    }

    bool value(JNode & n) {
        n.begin = i_;
        if (i_ >= s_.size()) {
            err_ = "a value was expected";
            return false;
        }
        const char c = s_[i_];
        if (c == '{') {
            n.kind = 'o';
            n.value = json::object();
            ++i_;
            for (;;) {
                if (!skip()) return false;
                if (i_ < s_.size() && s_[i_] == '}') break;
                JMember m;
                m.key_begin = i_;
                if (!key(m.key)) return false;
                if (!skip()) return false;
                if (i_ >= s_.size() || s_[i_] != ':') {
                    err_ = "a ':' was expected after a key";
                    return false;
                }
                ++i_;
                if (!skip()) return false;
                m.node = std::make_unique<JNode>();
                m.value_begin = i_;
                if (!value(*m.node)) return false;
                m.value_end = i_;
                n.value[m.key] = m.node->value;
                if (!skip()) return false;
                if (i_ < s_.size() && s_[i_] == ',') {
                    m.comma = i_++;
                    n.members.push_back(std::move(m));
                    continue;
                }
                n.members.push_back(std::move(m));
                if (!skip()) return false;
                if (i_ >= s_.size() || s_[i_] != '}') {
                    err_ = "a ',' or '}' was expected";
                    return false;
                }
                break;
            }
            ++i_;
        } else if (c == '[') {
            n.kind = 'a';
            n.value = json::array();
            ++i_;
            for (;;) {
                if (!skip()) return false;
                if (i_ < s_.size() && s_[i_] == ']') break;
                JNode item;
                if (!value(item)) return false;
                n.value.push_back(item.value);
                if (!skip()) return false;
                if (i_ < s_.size() && s_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (!skip()) return false;
                if (i_ >= s_.size() || s_[i_] != ']') {
                    err_ = "a ',' or ']' was expected";
                    return false;
                }
                break;
            }
            ++i_;
        } else if (c == '"' || c == '\'') {
            std::string str;
            if (!string(str)) return false;
            n.value = str;
        } else {
            const size_t b = i_;
            while (i_ < s_.size() && (std::isalnum((unsigned char) s_[i_]) || s_[i_] == '.' || s_[i_] == '+' ||
                                      s_[i_] == '-' || s_[i_] == '_'))
                ++i_;
            if (i_ == b) {
                err_ = "a value was expected";
                return false;
            }
            const std::string word = s_.substr(b, i_ - b);
            if (word == "true")
                n.value = true;
            else if (word == "false")
                n.value = false;
            else if (word == "null")
                n.value = nullptr;
            else {
                // A JSON number reads as one; JSON5's others (hex, Infinity) are kept as their text,
                // which is only ever compared, never written back.
                json num = json::parse(word, nullptr, false);
                n.value = num.is_discarded() || !num.is_number() ? json(word) : num;
            }
        }
        n.end = i_;
        return true;
    }

    const std::string & s_;
    size_t i_ = 0;
    std::string err_;
};

bool json_root(const std::string & text, JNode & root, bool & has, std::string & err) {
    JsonReader r(text);
    if (!r.read(root, has, err)) return false;
    if (has && root.kind != 'o') {
        err = "the settings are not an object";
        return false;
    }
    return true;
}

std::string json_key(const std::string & k) {
    return json(k).dump();
}

std::string json_value_text(const json & v, const std::string & indent) {
    return reindent(v.dump(2, ' ', false, json::error_handler_t::replace), indent);
}

// The nested object `path[from..]` -> value, for a parent that has none of it yet.
json nest(const ConfigPath & path, size_t from, const json & value) {
    json v = value;
    for (size_t k = path.size(); k-- > from + 1;)
        v = json{{path[k], v}};
    return v;
}

const JMember * find_member(const JNode & n, const std::string & key) {
    const JMember * found = nullptr;
    for (const JMember & m : n.members)
        if (m.key == key) found = &m; // the last one wins, as in the JSON readers agents use
    return found;
}

std::string member_indent(const std::string & text, const JNode & obj) {
    if (!obj.members.empty()) {
        const std::string ind = line_indent_at(text, obj.members.front().key_begin);
        // Only when the key starts its line; a one-line object gets the next level of its own line.
        size_t b = obj.members.front().key_begin;
        while (b > 0 && (text[b - 1] == ' ' || text[b - 1] == '\t'))
            --b;
        if (b == 0 || text[b - 1] == '\n') return ind;
    }
    return line_indent_at(text, obj.begin) + k_unit;
}

void json_insert(std::string & text, const JNode & obj, const std::string & key, const json & value) {
    // An object written on one line gets the member on that line too.
    if (text.find('\n', obj.begin) > obj.end - 1) {
        const std::string mem = json_key(key) + ": " + value.dump(-1, ' ', false, json::error_handler_t::replace);
        if (obj.members.empty())
            text.insert(obj.begin + 1, mem);
        else if (obj.members.back().comma != npos)
            text.insert(obj.members.back().comma + 1, " " + mem + ",");
        else
            text.insert(obj.members.back().value_end, ", " + mem);
        return;
    }
    const std::string ind = member_indent(text, obj);
    const std::string mem = json_key(key) + ": " + json_value_text(value, ind);
    if (obj.members.empty()) {
        const std::string close = line_indent_at(text, obj.begin);
        text.replace(obj.begin + 1, obj.end - 1 - (obj.begin + 1), "\n" + ind + mem + "\n" + close);
        return;
    }
    const JMember & last = obj.members.back();
    if (last.comma != npos)
        text.insert(last.comma + 1, "\n" + ind + mem + ",");
    else
        text.insert(last.value_end, ",\n" + ind + mem);
}

void json_remove(std::string & text, const JNode & obj, size_t k) {
    const JMember & m = obj.members[k];
    if (m.comma == npos && k > 0 && obj.members[k - 1].comma != npos) {
        // The last member: its separator is the comma before it.
        text.erase(obj.members[k - 1].comma, m.value_end - obj.members[k - 1].comma);
        return;
    }
    size_t b = m.key_begin;
    while (b > 0 && (text[b - 1] == ' ' || text[b - 1] == '\t'))
        --b;
    const bool line_start = b == 0 || text[b - 1] == '\n';
    if (!line_start) b = m.key_begin;
    size_t e = m.comma != npos ? m.comma + 1 : m.value_end;
    if (line_start) {
        size_t f = e;
        while (f < text.size() && (text[f] == ' ' || text[f] == '\t' || text[f] == '\r'))
            ++f;
        if (f < text.size() && text[f] == '\n') e = f + 1;
    }
    text.erase(b, e - b);
    if (obj.members.size() == 1) {
        // The object is empty now: `{}` rather than the blank lines it held.
        const size_t open = obj.begin;
        const size_t close = text.find('}', open);
        if (close != npos) {
            bool blank = true;
            for (size_t i = open + 1; i < close; ++i)
                blank = blank && std::isspace((unsigned char) text[i]);
            if (blank) text.replace(open, close + 1 - open, "{}");
        }
    }
}

bool json_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err) {
    out.reset();
    JNode root;
    bool has = false;
    if (!json_root(text, root, has, err)) return false;
    if (!has) return true;
    const json * v = &root.value;
    for (const std::string & k : path) {
        if (!v->is_object() || !v->contains(k)) return true;
        v = &(*v)[k];
    }
    out = *v;
    return true;
}

bool json_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err) {
    JNode root;
    bool has = false;
    if (!json_root(text, root, has, err)) return false;
    if (!has) {
        if (!value) return true;
        json doc = nest(path, 0, *value);
        // nest() wraps from path[1]; the first key is the document's own member.
        doc = json{{path[0], doc}};
        text = (text.find_first_not_of(" \t\r\n") == npos ? std::string() : text + "\n") + doc.dump(2) + "\n";
        return true;
    }
    const JNode * obj = &root;
    for (size_t d = 0; d < path.size(); ++d) {
        const JMember * m = find_member(*obj, path[d]);
        const bool last = d + 1 == path.size();
        if (m) {
            if (last) {
                if (value) {
                    const std::string ind = line_indent_at(text, m->key_begin);
                    text.replace(m->value_begin, m->value_end - m->value_begin, json_value_text(*value, ind));
                } else {
                    size_t k = 0;
                    while (&obj->members[k] != m)
                        ++k;
                    json_remove(text, *obj, k);
                }
                return true;
            }
            if (m->node->kind != 'o') {
                err = "\"" + path[d] + "\" in the settings is not an object";
                return false;
            }
            obj = m->node.get();
            continue;
        }
        if (!value) return true;
        json_insert(text, *obj, path[d], nest(path, d, *value));
        return true;
    }
    return true;
}

// ─────────────────────────────────────────── TOML ───────────────────────────────────────────

struct TLine {
    size_t begin = 0, end = 0; // end excludes the newline
    bool header = false;       // a [table] or [[array]] line outside a multi-line string
    ConfigPath name;           // the header's dotted name
};

std::string trim(const std::string & s) {
    const size_t b = s.find_first_not_of(" \t\r");
    if (b == npos) return "";
    const size_t e = s.find_last_not_of(" \t\r");
    return s.substr(b, e + 1 - b);
}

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
        JNode n;
        bool has = false;
        std::string err;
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
            const std::string quoted = t.substr(0, close + 1); // the reader keeps a reference
            JsonReader rr(quoted);
            if (rr.read(n, has, err) && has) return n.value;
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
                JsonReader r(v);
                JNode n;
                bool has = false;
                std::string e;
                obj[name] = r.read(n, has, e) && has ? n.value : json(v);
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
        JsonReader r(t);
        JNode n;
        bool has = false;
        std::string err;
        if (r.read(n, has, err) && has) return n.value;
        return json(t);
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

} // namespace

bool config_format_from_name(const std::string & name, ConfigFormat & out) {
    if (name == "json")
        out = ConfigFormat::Json;
    else if (name == "toml")
        out = ConfigFormat::Toml;
    else if (name == "yaml")
        out = ConfigFormat::Yaml;
    else
        return false;
    return true;
}

bool config_get(ConfigFormat format,
                const std::string & text,
                const ConfigPath & path,
                std::optional<json> & out,
                std::string & err) {
    if (path.empty()) {
        err = "an empty key path";
        return false;
    }
    switch (format) {
    case ConfigFormat::Json:
        return json_get(text, path, out, err);
    case ConfigFormat::Toml:
        return toml_get(text, path, out, err);
    case ConfigFormat::Yaml:
        return yaml_get(text, path, out, err);
    }
    return false;
}

bool config_set(ConfigFormat format,
                std::string & text,
                const ConfigPath & path,
                const std::optional<json> & value,
                std::string & err) {
    if (path.empty()) {
        err = "an empty key path";
        return false;
    }
    std::string t = text;
    bool ok = false;
    switch (format) {
    case ConfigFormat::Json:
        ok = json_set(t, path, value, err);
        break;
    case ConfigFormat::Toml:
        ok = toml_set(t, path, value, err);
        break;
    case ConfigFormat::Yaml:
        ok = yaml_set(t, path, value, err);
        break;
    }
    if (ok) text = std::move(t);
    return ok;
}

} // namespace bmoe::server
