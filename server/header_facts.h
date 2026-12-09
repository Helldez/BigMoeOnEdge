#pragma once

// What the planner's probes read from a model's header, kept as JSON: the facts a model check is made
// from, so a check asked again needs neither the network nor the header's bytes (model_inspect.h).

#include "json_util.h"

#include "bmoe/model_profile.h"
#include "bmoe/probe.h"

namespace bmoe::server {

// What a model's header says, read once: whether it parsed, its facts, and the planner's profile of it.
struct RemoteHeader {
    bool ok = false;
    GgufHeaderFacts header;
    ModelProfile model;
};

// A header's facts as kept, and back: what the probes read from a header, with nothing they fill later
// from this machine's records (the hit curve, the measured knobs). False when `j` is not one.
json header_facts_json(const RemoteHeader & h);
bool header_facts_from(const json & j, RemoteHeader & out);

} // namespace bmoe::server
