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

// `text` read as one JSON value (the lenient reader json_get uses); false when it is not one. TOML
// borrows it for basic strings and arrays of scalars, whose syntax is JSON's.
bool json_literal(const std::string & text, json & out);

bool json_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err);
bool json_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err);
bool toml_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err);
bool toml_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err);
bool yaml_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err);
bool yaml_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err);

} // namespace bmoe::server::config_formats
