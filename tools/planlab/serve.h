// A machine planned as bmoe-server plans it, to the plan it settles on.
//
// The server plans every load with `measure_knobs` (server/http_server.cpp): the plan arms what is not
// measured yet - the decode thread count, overlap, and one decision fixed at load (the device tier,
// the graph width, the shared-memory device, the experts' copy, the draft) - and the load times it as
// it serves and keeps the verdict beside the model. The next load is planned on that, so what a person
// using the app gets is not the first plan but the one the loads settle on. bmoe-cli --auto plans once,
// without the trials, and that is what every record of a bench holds.
//
// So this runs the loads: plan, "time" the side the plan arms with the decode estimate (sim_speed.h),
// record it with the engine's own writers (record_side_rate and the rest, bmoe/measured_knobs.h) as the
// session does after a load, and plan again, until no trial is left. A trial the estimate cannot tell
// apart (the thread count, overlap) holds its incumbent, as a real trial inside the margin does; a draft
// is credited the planner's own prior acceptance; a device's answer check passes. Each of those is
// what a real load measures instead, and the result says so.
#pragma once

#include "plan_record.h"
#include "sim_speed.h"

#include "bmoe/measured_knobs.h"

#include <string>
#include <vector>

namespace bmoe {

struct ServedLoad {
    std::string timed;     // what the plan armed this load to measure, in words
    Plan plan;             // the plan the load ran
    DecodeEstimate decode; // its decode, as the estimate prices it
};

struct Served {
    std::vector<ServedLoad> loads; // the loads before the plan settled, in order
    Plan plan;                     // the plan the loads settled on (the last one where they did not)
    DecodeEstimate decode;         // its decode, as the estimate prices it
    MeasuredKnobs knobs;           // what the loads recorded
    bool settled = false;          // no trial left within `max_loads`
    std::vector<std::string> caveats;
    std::vector<std::string> assumed; // what a real load would have measured and this took as given
};

Served serve_like_server(const PlanRecord & rec, const RunConfig & cfg, PlanRequest req, int max_loads = 8);

} // namespace bmoe
