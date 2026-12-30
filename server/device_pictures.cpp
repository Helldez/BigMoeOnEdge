#include "device_pictures.h"

namespace bmoe::server {
namespace {

// A path under the UI's folder: relative, forward slashes, no step up, no scheme or drive.
bool safe_src(const std::string & s) {
    if (s.empty() || s[0] == '/' || s.find('\\') != std::string::npos || s.find(':') != std::string::npos) return false;
    size_t start = 0;
    while (start <= s.size()) {
        const size_t end = s.find('/', start);
        const std::string part = s.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

std::string str(const json & o, const char * k) {
    const auto it = o.find(k);
    return it != o.end() && it->is_string() ? it->get<std::string>() : "";
}

} // namespace

std::vector<std::string> DevicePictures::load(const json & catalog) {
    std::vector<std::string> warnings;
    rules_.clear();
    const auto rows = catalog.find("pictures");
    if (rows == catalog.end() || !rows->is_array()) {
        warnings.push_back("the device pictures catalog has no `pictures` list");
        return warnings;
    }
    for (const json & r : *rows) {
        if (!r.is_object()) continue;
        Rule rule;
        rule.id = str(r, "id");
        rule.src = str(r, "src");
        const std::string name = rule.id.empty() ? rule.src : rule.id;
        if (!safe_src(rule.src)) {
            warnings.push_back("device picture " + name + ": `src` must be a path inside the UI's folder");
            continue;
        }
        rule.alt = str(r, "alt");
        rule.credit = str(r, "credit");
        rule.source = str(r, "source");
        rule.license = str(r, "license");
        const json match = r.value("match", json::object());
        rule.kind = str(match, "kind");
        try {
            const std::string d = str(match, "description"), b = str(match, "backend");
            if (!d.empty()) {
                rule.description = std::regex(d, std::regex::ECMAScript | std::regex::icase);
                rule.has_description = true;
            }
            if (!b.empty()) {
                rule.backend = std::regex(b, std::regex::ECMAScript | std::regex::icase);
                rule.has_backend = true;
            }
        } catch (const std::regex_error & e) {
            warnings.push_back("device picture " + name + ": a pattern does not compile (" + e.what() + ")");
            continue;
        }
        if (rule.kind.empty() && !rule.has_description && !rule.has_backend) {
            warnings.push_back("device picture " + name + ": a rule must match something");
            continue;
        }
        rules_.push_back(std::move(rule));
    }
    return warnings;
}

json DevicePictures::find(const std::string & kind,
                          const std::string & description,
                          const std::string & name,
                          const std::string & backend) const {
    for (const Rule & r : rules_) {
        if (!r.kind.empty() && r.kind != kind) continue;
        if (r.has_description && !std::regex_search(description, r.description) &&
            !(!name.empty() && std::regex_search(name, r.description)))
            continue;
        if (r.has_backend && !std::regex_search(backend, r.backend)) continue;
        json o = {{"src", r.src}, {"alt", r.alt.empty() ? description : r.alt}};
        if (!r.credit.empty()) o["credit"] = r.credit;
        if (!r.source.empty()) o["source"] = r.source;
        if (!r.license.empty()) o["license"] = r.license;
        return o;
    }
    return nullptr;
}

void DevicePictures::decorate(json & body) const {
    if (body.contains("devices") && body["devices"].is_array())
        for (json & d : body["devices"]) {
            if (!d.is_object()) continue;
            const json p =
                find(d.value("kind", ""), d.value("description", ""), d.value("name", ""), d.value("backend", ""));
            if (!p.is_null()) d["picture"] = p;
        }
    if (body.contains("host") && body["host"].is_object()) {
        json & h = body["host"];
        const json m = find("memory", ""), s = find("storage", "");
        if (!m.is_null()) h["memory_picture"] = m;
        if (!s.is_null()) h["storage_picture"] = s;
    }
}

} // namespace bmoe::server
