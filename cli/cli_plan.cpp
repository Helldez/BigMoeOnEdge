// --auto: resolve the streaming knobs from what the machine and the model report, then, with
// --plan-explain, print the plan, the fact behind each choice and the flags that reproduce it. See
// docs/hardware-planning.md.
#include "cli.h"

#include "bmoe/auto_plan.h"
#include "bmoe/probe.h"

#include <cstdio>
#include <string>
#include <vector>

namespace bmoe::cli {

std::optional<int>
run_auto_plan(CliOptions & o, const EnvOverrides & env, RunRecords & routing, PlanPrediction & predicted) {
    RunConfig & cfg = o.cfg;
    PlanRequest req;
    req.pinned.assign(o.seen.begin(), o.seen.end());
    // An env override is the caller speaking too, so it pins the same way a flag does.
    req.pinned.insert(req.pinned.end(), env.pinned.begin(), env.pinned.end());

    // The probe order is core's (probe_and_plan); what this front-end decides is how intrusive
    // the probes may be and how it is started again to probe a device in a process of its own.
    AutoPlanOptions opt;
    opt.probe_io = o.probe_io;
    opt.probe_mem = o.probe_mem;
    // dt:cli.auto.isolated
    if (o.isolated_probes) {
        const std::string model = cfg.model_path;
        opt.isolated_probe_args = [model](const std::string & dev) {
            return std::vector<std::string>{"-m", model, "--probe-device", dev};
        };
    }
    // The routing this model recorded on an earlier run, when one was kept: the cache is then
    // priced on its hit curve rather than the linear credit.
    RoutingTrace kept;
    // dt:cli.auto.records
    if (routing.load(kept)) opt.routing = &kept;
    // And what an earlier load measured about the lossless knobs; with a place to keep the
    // verdict, the first answer measures what is not measured yet (docs/measured-planning.md).
    std::vector<MeasuredKnobs> knobs_kept;
    if (routing.load_knobs(knobs_kept)) opt.knobs = &knobs_kept;
    req.measure_knobs = routing.kept();
    const AutoPlan planned = probe_and_plan(cfg, req, opt);
    const HardwareProfile & hw = planned.hw;
    const ModelProfile & mp = planned.model;
    const Plan & plan = planned.plan;
    cfg = plan.config;
    routing.hardware = hardware_fingerprint(hw);
    // A prefill device this run arms is marked unconfirmed for this model before the session opens;
    // what the session makes of it replaces the word (MeasuredKnobs::prefill_verdict), and a run
    // that never gets that far leaves it, so the next plan does not arm the device again.
    // dt:cli.auto.prefill-unconfirmed
    if (!o.plan_only && !cfg.prefill.device.empty()) {
        MeasuredKnobs here;
        if (const MeasuredKnobs * k = find_measured_knobs(knobs_kept, routing.hardware, version())) here = *k;
        routing.keep_knobs(here.armed_unconfirmed(cfg.prefill.device));
    }
    predicted.s_per_token = plan.allocation.seconds_per_token;
    // What the plan credited, from the curve when there was one: the figure its prediction stands on.
    if (plan.allocation.cache_bytes > 0 && plan.allocation.cache_hit_credited > 0)
        predicted.hit_pct = 100.0 * plan.allocation.cache_hit_credited;
    predicted.hit_measured = mp.hit_curve.measured;
    if (o.plan_explain && opt.routing)
        std::fprintf(stderr, "plan: this model's routing read from %s\n",
                     routing.store.path_for(routing.model).c_str());

    if (o.plan_explain) {
        std::fprintf(stderr, "plan: machine %s\n", hw.label.c_str());
        // The storage curve the plan priced streaming on: the rate at every request size and lane
        // count it measured. A benchmark row carries this figure, the one the plan stood on, rather
        // than a shell probe's: on macOS a shell cannot bypass the page cache, the engine can.
        {
            const StorageFacts & st = hw.storage;
            const char * direct = st.direct_ok == Tri::Yes  ? "uncached reads in effect"
                                  : st.direct_ok == Tri::No ? "uncached reads NOT in effect"
                                                            : "uncached reads unverified";
            std::string line = std::string("plan: storage: ") + direct + ";";
            if (st.rate_curve.empty()) {
                line += " read rate not probed";
            } else {
                uint32_t last_size = 0;
                for (const RateSample & r : st.rate_curve) {
                    char buf[64];
                    if (r.request_bytes != last_size) {
                        std::snprintf(buf, sizeof(buf), "%s %u KiB:", last_size ? ";" : "", r.request_bytes >> 10);
                        line += buf;
                        last_size = r.request_bytes;
                    }
                    std::snprintf(buf, sizeof(buf), " %u lane%s %.0f MiB/s", r.lanes, r.lanes == 1 ? "" : "s",
                                  r.mib_per_s);
                    line += buf;
                }
                if (st.refault_mibs > 0.0) {
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "; refault %.0f MiB/s", st.refault_mibs);
                    line += buf;
                }
                if (st.mapped_copy_mibs > 0.0) {
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "; mapped copy %.0f MiB/s", st.mapped_copy_mibs);
                    line += buf;
                }
            }
            std::fprintf(stderr, "%s\n", line.c_str());
        }
        // Every device with what it measured, so a decision about one can be checked against
        // the figures it was made from. 0 is "not measured", never "slow".
        for (const ComputeDevice & d : hw.devices) {
            const auto verdict = [](Tri t) {
                return t == Tri::Yes ? "same result" : t == Tri::No ? "different result" : "unverified";
            };
            if (d.usable == Tri::No) {
                std::fprintf(stderr, "plan: device %s: UNUSABLE - %s\n", d.name.c_str(), d.unusable_reason.c_str());
                continue;
            }
            // The real layer's halves and the crossing: the facts the device rules price with.
            char layer[160] = "";
            if (d.expert_gibs > 0.0 || d.dense_gibs > 0.0 || d.split_seconds > 0.0)
                std::snprintf(layer, sizeof(layer),
                              "; this model's layer: experts %.1f, dense %.1f GiB/s; crossing %.0f us", d.expert_gibs,
                              d.dense_gibs, 1e6 * d.split_seconds);
            // Memory of its own besides the host's, which the host's figures above leave out.
            char own[96] = "";
            if (d.private_memory_total > 0)
                std::snprintf(own, sizeof(own),
                              "; %llu MiB of its own the host does not count (%llu usable in whole buffers)",
                              (unsigned long long) (d.private_memory_total >> 20),
                              (unsigned long long) (d.private_memory_free >> 20));
            std::fprintf(stderr, "plan: device %s%s: one token %.0f GiB/s (%s), %u tokens wide %.0f GiB/s (%s)%s%s%s\n",
                         d.name.c_str(), d.is_cpu ? " (host)" : "", d.memory_bandwidth_gibs, verdict(d.identity_ok),
                         hw.wide_batch, d.wide_matmul_gibs, verdict(d.wide_identity_ok), layer, own,
                         d.probed_out_of_process ? ", probed in a process of its own" : "");
        }
        if (mp.ok) {
            // A model whose graph runs some blocks more than once has more layers than blocks,
            // and the per-token column below is counted over the layers.
            char runs[64] = "";
            if (mp.n_layer != mp.n_block) std::snprintf(runs, sizeof(runs), ", run as %u layers per token", mp.n_layer);
            std::fprintf(stderr, "plan: model %s, %u experts top-%u over %u of %u blocks%s\n", mp.arch.c_str(),
                         mp.n_expert, mp.n_expert_used, mp.n_moe_layer, mp.n_block, runs);
            for (int gi = 0; gi < (int) WeightGroup::count; ++gi) {
                const GroupDemand & d = mp.groups[gi];
                if (d.bytes == 0) continue;
                std::fprintf(stderr, "plan:   %-10s %7llu MiB, %7llu MiB/token%s\n", group_name((WeightGroup) gi),
                             (unsigned long long) (d.bytes >> 20), (unsigned long long) (d.bytes_per_token >> 20),
                             d.row_gatherable ? "  (row-gathered)"
                             : d.streamable   ? "  (streamable)"
                                              : "");
            }
        }
        std::fputs(plan.explain().c_str(), stderr);
        // The line that reproduces this plan by hand, printed last so it is what stays on screen.
        std::fprintf(stderr, "plan: reproduce with\n  bmoe-cli -m %s %s\n", cfg.model_path.c_str(),
                     plan.to_flags().c_str());
    }
    // dt:cli.auto.plan-only
    if (o.plan_only) return 0;
    return std::nullopt;
}

} // namespace bmoe::cli
