#include "config_edit.h"

#include "config_formats.h"

#include <utility>

namespace bmoe::server {

using namespace config_formats;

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
