#include "serve.h"

#include "bmoe/planner.h"
#include "bmoe/version.h"

#include <string>

namespace bmoe {

namespace {

void add(std::vector<std::string> & v, const std::string & s) {
    for (const std::string & have : v)
        if (have == s) return;
    v.push_back(s);
}

// What a plan arms its load to measure, in words; empty where it arms nothing.
std::string timed_by(const RunConfig & c) {
    const KnobTrialConfig & t = c.trial;
    std::string out;
    const auto say = [&out](const std::string & s) { out += (out.empty() ? "" : ", ") + s; };
    if (!t.threads.empty()) say("decode threads");
    if (t.overlap) say("overlap");
    if (t.device_tier >= 0) say(t.device_tier ? "the device expert cache" : "no device expert cache");
    if (t.width_side >= 0) say(t.width_side ? "the full graph width" : "the narrow graph width");
    if (t.shared_device_side >= 0) say(t.shared_device_side ? "the shared-memory device" : "the cores");
    if (t.spec_side == KnobTrialConfig::spec_side_head) say("the MTP head drafting");
    if (t.spec_side == KnobTrialConfig::spec_side_drafter) say("the draft model drafting");
    if (t.spec_side == 0) say("no draft");
    if (t.staging_side >= 0) say(t.staging_side ? "the experts' host copy" : "no experts' host copy");
    if (!t.answer_device.empty()) say("the answer check on " + t.answer_device);
    return out;
}

} // namespace

Served serve_like_server(const PlanRecord & rec, const RunConfig & cfg_in, PlanRequest req, int max_loads) {
    Served out;
    req.measure_knobs = true;
    // A record carries no path; a plan that arms a draft is validated, and validation asks for a model.
    RunConfig cfg = cfg_in;
    if (cfg.model_path.empty())
        cfg.model_path = rec.env.count("model_file") ? rec.env.at("model_file") : std::string("model.gguf");
    MeasuredKnobs k = rec.model.knobs;
    k.hardware = hardware_fingerprint(rec.hw);
    k.engine = version();
    for (int load = 0; load <= max_loads; ++load) {
        const Replay r = replay_plan(rec, cfg, req, &k);
        for (const std::string & c : r.caveats)
            add(out.caveats, c);
        ModelProfile m = rec.model;
        m.knobs = k;
        const DecodeEstimate est = estimate_decode(r.plan, rec.hw, m, Placement{});
        out.plan = r.plan;
        out.decode = est;
        out.knobs = k;
        const RunConfig & c = r.plan.config;
        const KnobTrialConfig & t = c.trial;
        const std::string timed = timed_by(c);
        if (timed.empty()) {
            out.settled = true;
            break;
        }
        if (load == max_loads) break;
        out.loads.push_back({timed, r.plan, est});

        // The load, as the session records it (session.cpp: the knob trial's verdict, the side it served).
        const std::string before = format_measured_knobs({k});
        if (!t.threads.empty()) {
            k.threads = c.n_threads > 0 ? c.n_threads : t.threads.front();
            k.threads_tried = {k.threads};
            for (int n : t.threads)
                if (n != k.threads) k.threads_tried.push_back(n);
            k.threads_gain = 1.0;
            k.rounds = 3;
            add(out.assumed, "a thread-count trial holds its incumbent: the estimate does not tell counts apart");
        }
        if (t.overlap) {
            k.overlap = k.overlap_incumbent = c.moe.overlap ? 1 : 0;
            k.overlap_gain = 1.0;
            add(out.assumed, "an overlap trial holds its incumbent: the estimate prices no overlap");
        }
        if (est.seconds > 0.0) record_side_rate(t, 1.0 / est.seconds, k, c.spec.enabled());
        if (c.spec.uses_driver() && t.spec_side > 0) {
            const PlannerPolicy pol;
            record_side_accept(t, (double) pol.draft_accept_prior, c.spec.draft_max, k);
            add(out.assumed, "a draft is accepted at the planner's prior share; a load measures its own");
        }
        if (!t.answer_device.empty() && t.shared_device_side == 1 && est.seconds > 0.0) {
            // The answer check decodes the model on the device and on the cores in one load and keeps both
            // rates (session.cpp, keep_answer_rates): the cores' side is the same plan with no layer on a
            // device.
            Plan cores = r.plan;
            cores.config.n_gpu_layers = 0;
            cores.config.device_split.clear();
            const DecodeEstimate off = estimate_decode(cores, rec.hw, m, Placement{});
            k.shared_device_tps = 1.0 / est.seconds;
            if (off.seconds > 0.0) k.no_shared_device_tps = 1.0 / off.seconds;
            add(out.assumed, "a shared-memory device's answer check times the cores as this estimate prices them, and "
                             "no prompt rate on either side");
        }
        if (!t.answer_device.empty()) {
            k.set_device_answer(t.answer_device, 1);
            add(out.assumed, "a device's answer check passes");
        }
        if (!c.prefill.device.empty()) {
            const MeasuredKnobs::PrefillWord * w = k.prefill_word(c.prefill.device);
            if (!w || w->verdict == 0) k.set_prefill_word({c.prefill.device, 1, 0});
        }
        // A load that recorded nothing new would plan the same load again.
        if (format_measured_knobs({k}) == before) {
            add(out.caveats, "a load armed " + timed + " and the estimate had nothing to record for it");
            break;
        }
    }
    return out;
}

} // namespace bmoe
