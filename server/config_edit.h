// Reading and changing one key of another program's settings file, leaving the rest of the text as
// the person wrote it: comments, order, spacing, keys this server does not own (docs/agent.md,
// "Connecting other apps"). Connect owns a handful of keys in each coding agent's settings and
// nothing else, so it edits text in place instead of parsing a file and writing a new one.
//
// What each format reads is what agents' settings files hold, not the whole language:
//  - json: JSON with comments, trailing commas, single-quoted strings and bare keys (JSONC and the
//    JSON5 that agents write). Any key path.
//  - toml: top-level keys (a path of one key) and whole tables (a longer path: `[a.b]`) whose
//    members are scalars or arrays of scalars. A key inside a table the server does not own is not
//    reached.
//  - yaml: block mappings and sequences, any key path. A flow collection (`{...}`, `[...]`) on the
//    way to a key is refused, not rewritten.
// A file these cannot read is refused with the reason, and nothing is written over it.
#pragma once

#include "json_util.h"

#include <optional>
#include <string>
#include <vector>

namespace bmoe::server {

enum class ConfigFormat { Json, Toml, Yaml };

// The format named in the catalog ("json", "toml", "yaml"); false for any other name.
bool config_format_from_name(const std::string & name, ConfigFormat & out);

using ConfigPath = std::vector<std::string>;

// The value at `path` in `text`, or nullopt when the file has no such key. An empty text reads as
// an empty file. False with the reason when the text cannot be read.
bool config_get(ConfigFormat format,
                const std::string & text,
                const ConfigPath & path,
                std::optional<json> & out,
                std::string & err);

// `text` with the key at `path` set to `value`, or removed when `value` is nullopt (a key that is not
// there is not an error). Missing parents are made. False with the reason, `text` unchanged, when
// the text cannot be read or a parent on the path is not a mapping.
bool config_set(ConfigFormat format,
                std::string & text,
                const ConfigPath & path,
                const std::optional<json> & value,
                std::string & err);

} // namespace bmoe::server
