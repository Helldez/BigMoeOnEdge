// Which picture shows a device: a table of rules read from catalog/devices.json (data, not code), so
// a picture for a new card is a row and a file, never a branch. The server matches; every UI shows
// the answer as it is.
//
// A rule names what it matches - a device `kind` (plan_view's code: cpu, card, shared, and memory and
// storage for the machine's own parts), a pattern on the device's description or name, a pattern on
// the backend that drives it - and the picture: `src`, a path under the web UI's folder, with its
// credit, source and licence. Every field a rule names must match; the first rule that matches wins,
// so the specific rows come first and a row with a kind alone is the fallback for that kind.
#pragma once

#include "json_util.h"

#include <regex>
#include <string>
#include <vector>

namespace bmoe::server {

class DevicePictures {
public:
    // Replaces the table with the `pictures` of `catalog`; a row with no `src`, a `src` that leaves
    // the UI's folder or a pattern that does not compile is left out, and said in the warnings.
    std::vector<std::string> load(const json & catalog);

    // The picture for a device, as `{"src", "alt", "credit", "source", "license"}`, or null when no
    // rule matches. Patterns are matched case-insensitively against `description` and then `name`.
    json find(const std::string & kind,
              const std::string & description,
              const std::string & name = "",
              const std::string & backend = "") const;

    // Gives every device of a /api/plan body its `picture`, and the body's `host` the pictures of the
    // machine's memory and storage (`memory_picture`, `storage_picture`).
    void decorate(json & plan_body) const;

    size_t size() const { return rules_.size(); }

private:
    struct Rule {
        std::string id, kind, src, alt, credit, source, license;
        bool has_description = false, has_backend = false;
        std::regex description, backend;
    };
    std::vector<Rule> rules_;
};

} // namespace bmoe::server
