// What the three formats of config_edit.h share inside the server: the text helpers each editor
// uses, and each format's get and set, which config_edit.cpp dispatches to. Not for other callers:
// config_edit.h is the interface.
#pragma once

#include "config_edit.h"

#include <optional>
#include <string>

namespace bmoe::server::config_formats {

inline constexpr size_t npos = std::string::npos;
// The indent a new level gets where the file has none to copy.
inline const std::string k_unit = "  ";

inline std::string line_indent_at(const std::string & s, size_t pos) {
    size_t b = pos;
    while (b > 0 && s[b - 1] != '\n')
        --b;
    size_t e = b;
    while (e < s.size() && (s[e] == ' ' || s[e] == '\t'))
        ++e;
    return s.substr(b, e - b);
}

// Every line after the first gets `indent` in front: a value written below a key it is indented with.
inline std::string reindent(const std::string & block, const std::string & indent) {
    std::string out;
    for (size_t i = 0; i < block.size(); ++i) {
        out += block[i];
        if (block[i] == '\n' && i + 1 < block.size()) out += indent;
    }
    return out;
}

inline std::string trim(const std::string & s) {
    const size_t b = s.find_first_not_of(" \t\r");
    if (b == npos) return "";
    const size_t e = s.find_last_not_of(" \t\r");
    return s.substr(b, e + 1 - b);
}

// The nested object `path[from..]` -> value, for a parent that has none of it yet.
inline json nest(const ConfigPath & path, size_t from, const json & value) {
    json v = value;
    for (size_t k = path.size(); k-- > from + 1;)
        v = json{{path[k], v}};
    return v;
}

// JSON and YAML's flow style ({a: 1, b: [x, y]}) are one syntax of braces and commas, read by one reader
// (config_format_json.cpp). They differ in their comments and in what text without quotes may be.
enum class FlowSyntax { Json, Yaml };

// `text` read as one value of that syntax; false when it is not one. TOML borrows JSON's for basic
// strings and arrays of scalars, whose syntax it is.
bool flow_literal(const std::string & text, FlowSyntax syntax, json & out);

// A value in braces or brackets that starts at `at` inside a YAML text, where it ends, and `path[from..]`
// read and written inside it. What is written there is JSON, which YAML reads as it is. What the reader
// does not know (an anchor, a tag, a string over several lines) is refused, and nothing is changed.
bool yaml_flow_end(const std::string & text, size_t at, size_t & end, std::string & err);
bool yaml_flow_get(const std::string & text,
                   size_t at,
                   const ConfigPath & path,
                   size_t from,
                   std::optional<json> & out,
                   std::string & err);
bool yaml_flow_set(std::string & text,
                   size_t at,
                   const ConfigPath & path,
                   size_t from,
                   const std::optional<json> & value,
                   std::string & err);

// The value YAML gives a scalar's text: a number, a boolean, null, or the string itself.
json yaml_scalar(const std::string & raw);

bool json_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err);
bool json_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err);
bool toml_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err);
bool toml_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err);
bool yaml_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err);
bool yaml_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err);

} // namespace bmoe::server::config_formats
