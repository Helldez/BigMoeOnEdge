// JSON settings, with comments, trailing commas and JSON5's bare keys: one value of the braces syntax.
#include "config_format_flow.h"

namespace bmoe::server::config_formats {

namespace {

bool json_root(const std::string & text, FlowNode & root, bool & has, std::string & err) {
    if (!flow_read(text, FlowSyntax::Json, root, has, err)) return false;
    if (has && root.kind != 'o') {
        err = "the settings are not an object";
        return false;
    }
    return true;
}

} // namespace

bool json_get(const std::string & text, const ConfigPath & path, std::optional<json> & out, std::string & err) {
    out.reset();
    FlowNode root;
    bool has = false;
    if (!json_root(text, root, has, err)) return false;
    if (has) out = flow_value(root, path, 0);
    return true;
}

bool json_set(std::string & text, const ConfigPath & path, const std::optional<json> & value, std::string & err) {
    FlowNode root;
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
    return flow_set(text, root, path, 0, value, err);
}

} // namespace bmoe::server::config_formats
