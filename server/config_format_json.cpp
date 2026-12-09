#include "config_formats.h"

#include <cctype>
#include <memory>
#include <utility>

namespace bmoe::server::config_formats {

namespace {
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

} // namespace

bool json_literal(const std::string & text, json & out) {
    JsonReader r(text); // keeps a reference to `text`, which outlives it here
    JNode n;
    bool has = false;
    std::string err;
    if (!r.read(n, has, err) || !has) return false;
    out = std::move(n.value);
    return true;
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

} // namespace bmoe::server::config_formats
