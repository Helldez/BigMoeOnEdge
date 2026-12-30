// The syntax of braces, brackets and commas that JSON and YAML's flow style ({a: 1, b: [x, y]}) share: one
// reader that keeps where everything stands in the text, and one editor that changes a key in place.
// Internal to the formats of config_formats.h: JSON settings are one such value, a YAML file may hold them.
#pragma once

#include "config_formats.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bmoe::server::config_formats {

// The two differ in their comments and in what text without quotes may be.
enum class FlowSyntax { Json, Yaml };

struct FlowNode;

struct FlowMember {
    std::string key;
    size_t key_begin = 0;
    size_t value_begin = 0, value_end = 0;
    size_t comma = npos; // the comma after the value, npos when there is none
    std::unique_ptr<FlowNode> node;
};

struct FlowNode {
    char kind = 's'; // 'o' object, 'a' array, 's' scalar
    size_t begin = 0, end = 0;
    std::vector<FlowMember> members;
    json value;
};

// The one value `text` holds, or none (`has` false) for a text of only blanks and comments.
bool flow_read(const std::string & text, FlowSyntax syntax, FlowNode & root, bool & has, std::string & err);

// The one value that starts at `at`, with nothing but blanks and a comment after it on its last line.
bool flow_read_at(const std::string & text, FlowSyntax syntax, size_t at, FlowNode & node, std::string & err);

// `text` read as one value of that syntax; false when it is not one. TOML borrows JSON's for basic
// strings and arrays of scalars, whose syntax it is.
bool flow_literal(const std::string & text, FlowSyntax syntax, json & out);

// What `path[from..]` holds inside `n`, nothing where a key of it is missing.
std::optional<json> flow_value(const FlowNode & n, const ConfigPath & path, size_t from);

// `path[from..]` set, replaced or removed inside the object `root` of `text`. What is written is JSON,
// which YAML reads as it is.
bool flow_set(std::string & text,
              const FlowNode & root,
              const ConfigPath & path,
              size_t from,
              const std::optional<json> & value,
              std::string & err);

} // namespace bmoe::server::config_formats
