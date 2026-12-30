// Unit tests for the hardware planner (core/src/plan/planner.cpp).
//
// The planner is a pure function, and this is the whole reason it is one: every machine below is a
// struct, so rules meant to hold on hardware nobody here owns can still be checked. No model, no
// llama.cpp, no device — it runs unconditionally in ctest.
//
// The machines are FIXTURES shaped after our measured verdicts (a desktop whose mapping serialises
// uncached reads; a phone that compresses reclaimed memory and offers a reclaim-exempt allocation;
// a platform that kills a process for holding too much and does not count mapped file pages). They
// are not measurements and nothing here should be quoted as one — what is being tested is that the
// rules read the facts, not that the facts are these.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG.

#include "bmoe/config.h"
#include "bmoe/allocate.h"
#include "bmoe/auto_plan.h"
#include "bmoe/backend_choice.h"
#include "bmoe/measured_knobs.h"
#include "bmoe/params.h"
#include "bmoe/planner.h"
#include "bmoe/params.h"
#include "bmoe/probe.h"
#include "bmoe/routing.h"
#include "bmoe/serving_side.h"
#include "draft_driver.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <tuple>

using namespace bmoe;

static int failures = 0;

// Every knob key the rules ask the request about (pinned, is_pinned, any_pinned, first_pinned), read off their
// sources as the string literals inside those calls, with the draft file's placement knobs
// (draft_file_knob). A key the table does not have is a pin no caller can ever set: the rule it
// guards would silently ignore the flag the person typed.
static std::vector<std::string> pinned_keys_in_sources() {
    std::vector<std::string> keys;
    namespace fs = std::filesystem;
    const std::regex call(R"(\b(is_|any_|first_)?pinned\()");
    const std::regex literal(R"re("([^"\\]*)")re");
    const std::regex draft_knob(R"re(\{&spec\.\w+, "([^"]+)")re");
    for (const fs::directory_entry & e : fs::directory_iterator(BMOE_PLAN_SOURCE_DIR)) {
        if (e.path().extension() != ".cpp") continue;
        std::ifstream f(e.path());
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        for (auto it = std::sregex_iterator(text.begin(), text.end(), call); it != std::sregex_iterator(); ++it) {
            // The call's own arguments: up to the parenthesis that closes it.
            size_t i = (size_t) (it->position() + it->length()), depth = 1, end = i;
            for (; end < text.size() && depth > 0; ++end)
                depth += text[end] == '(' ? 1 : text[end] == ')' ? -1 : 0;
            const std::string args = text.substr(i, end - i);
            // A declaration or definition names a parameter, not a key.
            if (args.find('"') == std::string::npos) continue;
            // Planning::pinned(knob, value) names its key first and the value it reports after it.
            const bool first_only = !(*it)[1].matched;
            for (auto l = std::sregex_iterator(args.begin(), args.end(), literal); l != std::sregex_iterator(); ++l) {
                keys.push_back((*l)[1]);
                if (first_only) break;
            }
        }
        for (auto it = std::sregex_iterator(text.begin(), text.end(), draft_knob); it != std::sregex_iterator(); ++it)
            keys.push_back((*it)[1]);
    }
    return keys;
}

static void check(bool cond, const std::string & name, const std::string & detail = "") {
    if (cond) {
        std::printf("[PASS] %s\n", name.c_str());
    } else {
        std::printf("[FAIL] %s%s%s\n", name.c_str(), detail.empty() ? "" : " - ", detail.c_str());
        ++failures;
    }
}

static const uint64_t KiB = 1024ull;
static const uint64_t MiB = 1024ull * 1024ull;
static const uint64_t GiB = 1024ull * 1024ull * 1024ull;

// ── the model ───────────────────────────────────────────────────────────────────────
// Shaped after a 35B-A3B Q4_K_M: 48 layers, 256 experts, top-8, split gate/up/down. The slice size
// is chosen so the derived token cycle lands where we measured one (about 582 MiB), which is what
// makes the floor assertions below meaningful rather than arbitrary.
static ModelProfile moe_model() {
    ModelProfile m;
    m.arch = "qwen3moe";
    m.is_moe = true;
    m.n_layer = 48;
    m.n_moe_layer = 48; // no leading dense blocks in this family: every block carries experts
    m.n_expert = 256;
    m.n_expert_used = 8;
    m.n_expert_projections = 3;
    m.expert_slice_bytes = 530432; // 518 KiB, the read the streamer issues
    // What the probe would sum over the file's own tensors: 48 layers x top-8 x 3 projections.
    m.token_cycle_bytes = (uint64_t) 48 * 8 * 3 * 530432;
    m.file_bytes = 21 * GiB;
    m.expert_bytes = 18 * GiB;
    m.dense_bytes = 3 * GiB;
    m.largest_dense_tensor = 243 * MiB;

    // The decomposition the cost model prices. Shaped so the totals agree with the file: the dense
    // groups are read whole every token, the embedding is gathered by row (so its per-token demand
    // is a few KiB however large the table is), and the experts demand exactly one token cycle.
    m.group(WeightGroup::Attention) = {1400 * MiB, 1400 * MiB, false, false};
    m.group(WeightGroup::DenseFfn) = {400 * MiB, 400 * MiB, false, false};
    m.group(WeightGroup::Output) = {700 * MiB, 700 * MiB, false, false};
    m.group(WeightGroup::Other) = {228 * MiB, 228 * MiB, false, false};
    m.group(WeightGroup::Embedding) = {344 * MiB, 8 * KiB, true, true};
    m.group(WeightGroup::Experts) = {18 * GiB, m.token_cycle_bytes, false, true};
    m.ok = true;
    return m;
}

// ── the machines ────────────────────────────────────────────────────────────────────
static StorageFacts desktop_storage() {
    StorageFacts s;
    s.align = 4096;
    s.direct_ok = Tri::Yes;
    s.mapping_serialises_reads = Tri::Yes;
    s.rate_curve = {
        {4 * (uint32_t) KiB, 1, 32.8},     {64 * (uint32_t) KiB, 1, 341.1},   {256 * (uint32_t) KiB, 1, 784.6},
        {576 * (uint32_t) KiB, 2, 1600.0}, {576 * (uint32_t) KiB, 4, 2400.0},
    };
    return s;
}

static HardwareProfile desktop() {
    HardwareProfile h;
    h.label = "desktop, swap-backed";
    h.residency_budget = 12 * GiB;
    h.memory_total = 16 * GiB;
    h.anon_overflow = Overflow::Swap;
    h.reclaim_exempt_max = 0;
    h.n_cores = 16;
    h.storage = desktop_storage();
    ComputeDevice gpu;
    gpu.name = "discrete";
    gpu.memory_total = 8 * GiB;
    gpu.memory_free = 7 * GiB;
    gpu.shares_host_memory = Tri::No;
    gpu.rebindable = false;
    h.devices.push_back(gpu);
    return h;
}

static HardwareProfile phone() {
    HardwareProfile h;
    h.label = "phone, compressed reclaim";
    h.residency_budget = 6 * GiB;
    h.memory_total = 12 * GiB;
    h.anon_overflow = Overflow::Compress;
    h.reclaim_exempt_max = 2047 * MiB;
    // What this class of machine answers: a store that publishes no total, and a lock-in-place
    // limit of a few pages. The dense set can be protected and the cache cannot.
    h.lockable_bytes = ~0ull;
    h.lock_in_place_bytes = 64 * KiB;
    h.n_cores = 8;
    h.storage.align = 4096;
    h.storage.direct_ok = Tri::Yes;
    h.storage.mapping_serialises_reads = Tri::No;
    h.storage.rate_curve = {
        {4 * (uint32_t) KiB, 1, 31.3},     {4 * (uint32_t) KiB, 4, 156.6},    {256 * (uint32_t) KiB, 1, 901.0},
        {256 * (uint32_t) KiB, 2, 1600.0}, {256 * (uint32_t) KiB, 4, 2201.5},
    };
    ComputeDevice igpu;
    igpu.name = "integrated";
    igpu.memory_total = 6 * GiB;
    igpu.shares_host_memory = Tri::Yes; // moving a tensor off it frees nothing
    h.devices.push_back(igpu);
    return h;
}

// A platform that answers memory pressure by killing the process.
static HardwareProfile hard_capped() {
    HardwareProfile h;
    h.label = "hard per-process cap";
    h.residency_budget = 5 * GiB;
    h.memory_total = 8 * GiB;
    h.anon_overflow = Overflow::Kill;
    h.reclaim_exempt_max = 0;
    h.n_cores = 6;
    h.storage.align = 0;
    h.storage.direct_ok = Tri::Yes;
    h.storage.mapping_serialises_reads = Tri::Unknown;
    return h;
}

// One pool of memory for the cores and the accelerator, a compressing reclaim, and a lock the
// kernel grants to any process up to a system-wide total - the same store whether the memory is
// locked as it is allocated or where it already sits.
static HardwareProfile unified() {
    HardwareProfile h = phone();
    h.label = "unified memory, a system-wide lock total";
    h.residency_budget = 13 * GiB;
    h.memory_total = 16 * GiB;
    h.reclaim_exempt_max = 12 * GiB;
    h.lockable_bytes = 10 * GiB;
    h.lock_in_place_bytes = 10 * GiB;
    h.devices.clear();
    ComputeDevice cpu;
    cpu.name = "CPU";
    cpu.is_cpu = true;
    cpu.shares_host_memory = Tri::Yes;
    cpu.buffers_locked = Tri::No;
    h.devices.push_back(cpu);
    ComputeDevice accel;
    accel.name = "accel";
    accel.shares_host_memory = Tri::Yes;
    accel.buffers_locked = Tri::Yes;
    h.devices.push_back(accel);
    return h;
}

static const LedgerRow * ledger_row(const Plan & p, LedgerKind kind) {
    for (const LedgerRow & r : p.allocation.ledger.rows)
        if (r.kind == kind) return &r;
    return nullptr;
}

static RunConfig base_cfg() {
    RunConfig c;
    c.model_path = "model.gguf";
    return c;
}

static const Decision * find(const Plan & p, const char * knob) {
    for (const Decision & d : p.decisions)
        if (d.knob == knob) return &d;
    return nullptr;
}

int main() {
    // Stop before the first stage, either before entry or in its announcement. The callback runs
    // before any backend/probe, so neither case needs a model or asks this test runner's hardware.
    for (bool before_entry : {true, false}) {
        RunConfig cfg = base_cfg();
        cfg.n_threads = 3;
        std::atomic<bool> stop{before_entry};
        AutoPlanOptions opt;
        opt.stop = &stop;
        int stages = 0;
        opt.on_step = [&](const char * step, int index, int) {
            ++stages;
            check(index == 0 && std::string(step) == "devices", "a stopped plan announces no later stage");
            stop = true;
        };
        const AutoPlan stopped = probe_and_plan(cfg, PlanRequest{}, opt);
        check(stages == 1 && stopped.hw.devices.empty() && stopped.plan.streaming_declined &&
                  stopped.plan.decline_reason == "the measurement was stopped",
              before_entry ? "a pre-stopped measurement declines before probing"
                           : "a stage announcement can stop probing");
        check(to_args(stopped.plan.config) == to_args(cfg) && stopped.plan.decisions.empty(),
              "a stopped measurement keeps the request and no partial decisions");
    }
    const ModelProfile model = moe_model();

    // One trial a load: the experts' copy armed by one plan and the width's restored from another (the
    // narrowed re-plan in probe_and_plan) failed every load after the first at validate(). Sides are
    // kept in validate()'s order, and a lone side stays.
    {
        RunConfig c;
        c.model_path = "model.gguf";
        c.moe.enabled = true;
        c.moe.device_cache_mb = 3307;
        c.trial.staging_side = 0;
        check(validate(c).ok, "one trial: a lone copy trial is valid", validate(c).error);
        one_trial_a_load(c.trial);
        check(c.trial.staging_side == 0, "one trial: a lone copy trial stays");
        c.trial.width_side = 1;
        c.trial.width_narrow = 512;
        check(!validate(c).ok, "one trial: the copy's and the width's together are refused");
        one_trial_a_load(c.trial);
        check(c.trial.staging_side == -1 && c.trial.width_side == 1, "one trial: the copy yields to the width's");
        check(validate(c).ok, "one trial: what is left opens", validate(c).error);
        for (int which = 0; which < 3; ++which) {
            KnobTrialConfig t;
            t.staging_side = 1;
            if (which == 0) t.device_tier = 1;
            if (which == 1) t.shared_device_side = 1;
            if (which == 2) t.spec_side = 0;
            one_trial_a_load(t);
            check(t.staging_side == -1, "one trial: the copy yields to the device tier's, the shared device's and "
                                        "the draft's");
        }
    }

    // The one rule every decision fixed at load settles by: the side in force holds inside the margin,
    // a failed side never takes over, a failed side in force gives way, and where both failed the side
    // in force stands.
    {
        const double m = 0.10;
        check(!challenger_wins({1.0, false}, {0.95, false}, m), "side: a challenger inside the margin does not win");
        check(challenger_wins({1.0, false}, {0.8, false}, m), "side: a challenger past the margin wins");
        check(!challenger_wins({1.0, false}, {0.5, true}, m), "side: a failed challenger never wins");
        check(challenger_wins({0.5, true}, {1.0, false}, m), "side: a failed side in force gives way");
        check(!challenger_wins({1.0, true}, {0.5, true}, m), "side: both failed, the side in force stands");
        check(!challenger_wins({0.0, false}, {0.5, false}, m) && !challenger_wins({1.0, false}, {0.0, false}, m),
              "side: a side with no cost decides nothing");
        check(challenger_wins({1.0, false}, {0.99, false}, 0.0), "side: with no margin the cheaper side wins");
        check(challenger_wins({1.0, false}, {0.95, false}, -1.0), "side: a negative margin is none");
    }

    // The flash rate a decode here read at (MeasuredKnobs::decode_read_mibs): every flash price reads it
    // where it is slower than the probe's at the same lanes; never where it is faster (the file cache
    // served it), nor where it was read on another lane count.
    {
        StorageFacts st = desktop_storage();
        st.rate_scale = 0.5;
        check(std::fabs(st.rate_at(576 * (uint32_t) KiB, 4) - 1200.0) < 1e-9 &&
                  st.best_lanes(576 * (uint32_t) KiB) == desktop_storage().best_lanes(576 * (uint32_t) KiB),
              "read rate: the scale moves every rate and no lane choice");
        const auto plan_read = [&](double mibs, int lanes) {
            ModelProfile m = model;
            m.knobs.decode_read_mibs = mibs;
            m.knobs.decode_io_lanes = lanes;
            return plan_run(base_cfg(), desktop(), m, PlanRequest{});
        };
        const Plan slower = plan_read(1200.0, 4), faster = plan_read(3000.0, 4), other = plan_read(1200.0, 2);
        const Decision * ds = find(slower, "read-rate");
        check(ds && ds->value == "x0.50" && ds->source == Source::Measured, "read rate: a slower decode prices flash",
              ds ? ds->value + ": " + ds->reason : "none");
        const Decision * df = find(faster, "read-rate");
        check(df && df->value == "probed" && df->source == Source::Derived,
              "read rate: a decode faster than the probe leaves the probe's rate");
        const Decision * dl = find(other, "read-rate");
        check(dl && dl->value == "probed", "read rate: a decode on another lane count leaves the probe's rate");
        check(!find(plan_run(base_cfg(), desktop(), model, PlanRequest{}), "read-rate"),
              "read rate: nothing measured, nothing said");
        int n = 0;
        for (const Decision & d : slower.decisions)
            n += d.knob == "read-rate";
        check(n == 1, "read rate: said once");
        const Plan probed = plan_run(base_cfg(), desktop(), model, PlanRequest{});
        check(slower.allocation.seconds_per_token > probed.allocation.seconds_per_token &&
                  std::fabs(faster.allocation.seconds_per_token - probed.allocation.seconds_per_token) < 1e-12,
              "read rate: a slower decode's reads cost the token more, a faster one's nothing",
              std::to_string(probed.allocation.seconds_per_token) + " -> " +
                  std::to_string(slower.allocation.seconds_per_token));
    }

    // The derived floor is the model's own arithmetic, not a constant carried from one device.
    check(model.token_cycle_bytes / MiB == 582, "token cycle derives from shapes",
          std::to_string((unsigned long long) (model.token_cycle_bytes / MiB)) + " MiB");

    // ── two sides weighed on a request (bmoe/serving_side.h) ───────────────────────────
    // What every decision that weighs prompts reads: the decode alone where a prompt rate is missing or
    // the two were measured on prompts of unlike length, the whole request where both are known at a
    // length alike. Rates are the ones a rented pair of 16 GB cards measured with a model held whole, with
    // its draft head and without, on the same 4612-token prompt.
    {
        const SideRates none{83.0, 3208.0, 4612.0}, head{107.0, 1390.0, 4612.0};
        const double agent = 4096.0 / 300.0; // a request with a few pages of context and a short answer
        const auto moves = [](const RequestCosts & c) {
            return challenger_wins({c.in_force_s, false}, {c.challenger_s, false}, 0.10);
        };
        const RequestCosts decode_only = request_costs({83.0, 0.0}, {107.0, 0.0}, agent);
        check(!decode_only.prompts && moves(decode_only), "request: no prompt rate, the decode decides");
        const RequestCosts long_prompts = request_costs(none, head, agent);
        check(long_prompts.prompts && !moves(long_prompts),
              "request: long prompts, the faster decode with the slower prompt loses");
        const RequestCosts chat = request_costs(none, head, 40.0 / 400.0);
        check(chat.prompts && moves(chat), "request: short prompts and long answers, the faster decode wins");
        const RequestCosts no_prompt = request_costs(none, head, 0.0);
        check(!no_prompt.prompts && moves(no_prompt), "request: a request without a prompt is its decode");
        const RequestCosts one_known = request_costs({107.0, 3208.0, 4612.0}, {83.0, 0.0}, agent);
        check(!one_known.prompts && !moves(one_known), "request: one prompt rate known, the decode decides");
        // A rented 16 GB card: the device cache's prompt was timed only on a 40-token prompt (63.5 tok/s,
        // the pass's fixed cost), the fitter's on 4612 tokens (571). Not comparable: the decode decides,
        // and the cache (65 against 49.5) stands, where weighing the two rates sent the model to the
        // fitter's placement, slower on both (49.5 tok/s, and 571 against the cache's 1890 on 4612).
        const SideRates cache_short{65.0, 63.5, 40.0}, fitter_long{49.5, 571.0, 4612.0};
        const RequestCosts unlike = request_costs(cache_short, fitter_long, 3857.0 / 297.0);
        check(!unlike.prompts && !moves(unlike), "request: prompts timed at unlike lengths are not weighed");
        check(prompt_lengths_alike({1, 1, 4000.0}, {1, 1, 4200.0}) &&
                  prompt_lengths_alike({1, 1, 2048.0}, {1, 1, 4096.0}) &&
                  !prompt_lengths_alike({1, 1, 2000.0}, {1, 1, 4100.0}) &&
                  !prompt_lengths_alike({1, 1, 0.0}, {1, 1, 4096.0}) && prompt_lengths_alike({1, 1, 0.0}, {1, 1, 0.0}),
              "request: lengths alike within a doubling, either way, with no edge between ranges");
        // A rented 32 GB card holding a 35B model whole (#887): both sides' prompts timed on its first answers'
        // 44-token prompts, the head 384.9 tok/s against 427.1 without, and a request priced at the default
        // mix's 2857 prompt tokens per 409 decoded. A 44-token rate does not answer for a 2857-token prompt:
        // the decode decides, and the head (306 against 168) stands.
        const SideRates head_short{306.36, 384.9, 43.75}, none_short{168.44, 427.1, 43.75};
        const RequestCosts far = request_costs(none_short, head_short, 2857.0 / 409.0, 2857.0);
        check(!far.prompts && far.challenger_s < far.in_force_s,
              "request: prompts timed far from a request's length are not weighed");
        const RequestCosts near = request_costs(none_short, head_short, 25.0 / 659.0, 25.0);
        check(near.prompts, "request: prompts timed near a request's length are weighed");
        check(prompt_rate_answers({1, 1, 44.0}, 80.0) && !prompt_rate_answers({1, 1, 44.0}, 2857.0) &&
                  prompt_rate_answers({1, 1, 0.0}, 2857.0) && prompt_rate_answers({1, 1, 44.0}, 0.0),
              "request: a prompt rate answers within a doubling of the request's length, or where either is unknown");
        // The challenger's prompt, priced from what the probe measured, where no two timed prompts are weighed.
        const auto near_to = [](double a, double b) { return std::fabs(a - b) < 1e-9; };
        check(near_to(prompt_lag_seconds(2.0, 40.0, 2.0), 0.95) && prompt_lag_seconds(2.0, 40.0, 80.0) == 0.0 &&
                  prompt_lag_seconds(2.0, 0.0, 2.0) == 0.0 && prompt_lag_seconds(2.0, 40.0, 0.0) == 0.0,
              "prompt lag: the difference where the challenger is slower, nothing where it is not or is unmeasured");
        const RequestCosts lagged = add_prompt_lag(request_costs({10.0, 0.0}, {20.0, 0.0}, 10.0), 0.5, 10.0);
        check(near_to(lagged.in_force_s, 0.1) && near_to(lagged.challenger_s, 5.05) &&
                  near_to(lagged.prompt_lag_s, 5.0),
              "prompt lag: it is the challenger's alone, for the prompt tokens a decoded token brings");
        const RequestCosts both_timed = request_costs({10.0, 100.0}, {20.0, 100.0}, 10.0);
        check(both_timed.prompts && add_prompt_lag(both_timed, 0.5, 10.0).challenger_s == both_timed.challenger_s,
              "prompt lag: two timed prompts are weighed as timed");
        check(request_costs({0.0, 3208.0, 4612.0}, head, agent).in_force_s == 0.0,
              "request: a side without a decode rate costs nothing to weigh");
        const SideWeighing legacy = weigh_sides({83.0, 3208.0}, {107.0, 1390.0}, agent, 0.10);
        check(legacy.weighed && legacy.cores_sooner == moves(long_prompts) &&
                  legacy.device_s == request_costs({83.0, 3208.0}, {107.0, 1390.0}, agent).in_force_s,
              "request: the device-and-cores form is the same rule, its two sides timed on one prompt");
    }

    // ── desktop ─────────────────────────────────────────────────────────────────────
    {
        const Plan p = plan_run(base_cfg(), desktop(), model, PlanRequest{});
        check(p.regime == Regime::ExpertsStream, "desktop: experts stream, dense fits");
        check(p.config.moe.enabled, "desktop: streaming on");
        check(p.config.moe.dense_weights == DenseWeightsMode::Anonymous,
              "desktop: dense anon (no reclaim-exempt store here)");
        check(p.config.moe.release_mmap, "desktop: release-mmap on (the mapping serialises reads)");
        check(p.config.moe.io_threads == 4, "desktop: lanes from the rate curve",
              std::to_string(p.config.moe.io_threads));
        check(p.config.moe.cache_mb > 0 && (uint64_t) p.config.moe.cache_mb * MiB >= model.token_cycle_bytes,
              "desktop: cache clears the token cycle", std::to_string(p.config.moe.cache_mb) + " MiB");
        check(validate(p.config).ok, "desktop: the plan is a valid config", validate(p.config).error);

        // A projector on a host-only plan is a row of the host's ledger, and the cache is smaller by
        // it: dense weights the run holds whole, never streamed.
        {
            ModelProfile seeing = model;
            seeing.projector_bytes = 600 * MiB;
            const Plan v = plan_run(base_cfg(), desktop(), seeing, PlanRequest{});
            const LedgerRow * pr = ledger_row(v, LedgerKind::Projector);
            check(pr && pr->bytes == 600 * MiB && !pr->locked, "desktop, projector: a ledger row of its size");
            check(v.config.moe.cache_mb == p.config.moe.cache_mb - 600,
                  "desktop, projector: the cache gives up exactly the projector's bytes",
                  std::to_string(v.config.moe.cache_mb) + " vs " + std::to_string(p.config.moe.cache_mb));
            check(!ledger_row(p, LedgerKind::Projector), "desktop, no projector: no row");
            // A LoRA adapter is priced the same way, on its own row.
            ModelProfile tuned = seeing;
            tuned.adapter_bytes = 200 * MiB;
            const Plan both = plan_run(base_cfg(), desktop(), tuned, PlanRequest{});
            const LedgerRow * ar = ledger_row(both, LedgerKind::Adapter);
            check(ar && ar->bytes == 200 * MiB && ledger_row(both, LedgerKind::Projector) &&
                      both.config.moe.cache_mb == v.config.moe.cache_mb - 200,
                  "desktop, LoRA adapter: a ledger row of its size, and the cache gives up its bytes",
                  std::to_string(both.config.moe.cache_mb));
        }

        // #697: the person's cache ceiling bounds the cache the plan sizes, which the runtime's own
        // ceiling never sees once the plan has made it a fixed size. Above the plan's cache it
        // changes nothing; under one token's worth it leaves the cache off, as the floor does.
        {
            const auto with_ceiling = [&](int mb) {
                RunConfig c = base_cfg();
                c.moe.cache_ceil_mb = mb;
                return plan_run(c, desktop(), model, PlanRequest{});
            };
            check(p.config.moe.cache_mb > 2048, "desktop: room for a ceiling under the plan's cache",
                  std::to_string(p.config.moe.cache_mb) + " MiB");
            const Plan held = with_ceiling(1024);
            const LedgerRow * row = ledger_row(held, LedgerKind::ExpertCache);
            check(held.config.moe.cache_mb == 1024 && !held.config.moe.cache_auto,
                  "desktop, ceiling: the plan's cache stops at the ceiling", std::to_string(held.config.moe.cache_mb));
            check(row && row->bytes == 1024 * MiB, "desktop, ceiling: the ledger charges the cache as held");
            check(find(held, "cache-ceil-mb") != nullptr, "desktop, ceiling: the plan says the ceiling held it");
            check(validate(held.config).ok, "desktop, ceiling: the plan is a valid config",
                  validate(held.config).error);

            const Plan loose = with_ceiling(p.config.moe.cache_mb + 1024);
            check(loose.config.moe.cache_mb == p.config.moe.cache_mb && !find(loose, "cache-ceil-mb"),
                  "desktop, ceiling above the cache: the plan is unchanged", std::to_string(loose.config.moe.cache_mb));

            const Plan under = with_ceiling(512);
            check(under.config.moe.enabled && under.config.moe.cache_mb == 0 && !under.config.moe.cache_auto,
                  "desktop, ceiling under the token cycle: the experts stream with the cache off",
                  std::to_string(under.config.moe.cache_mb));
            const Decision * off = find(under, "cache-off");
            check(off && off->brief.find("ceiling") != std::string::npos,
                  "desktop, ceiling under the token cycle: the reason names the ceiling",
                  off ? off->brief : "no cache-off decision");
            const Decision * cm = find(under, "cache-mb");
            check(cm && cm->brief.find("ceiling") != std::string::npos &&
                      cm->reason.find("ctx-size") == std::string::npos,
                  "desktop, ceiling under the token cycle: no shorter context is offered for a bound the person set",
                  cm ? cm->brief + " / " + cm->reason : "no cache-mb decision");

            // A cache-mb the caller pinned is not one the plan sizes, so the ceiling has nothing to
            // bound: the pinned size is kept whole and the plan claims no ceiling held it.
            RunConfig own = base_cfg();
            own.moe.cache_mb = 2048;
            own.moe.cache_ceil_mb = 1024;
            PlanRequest prq;
            prq.pinned = {"cache-mb"};
            const Plan pinned = plan_run(own, desktop(), model, prq);
            const LedgerRow * prow = ledger_row(pinned, LedgerKind::ExpertCache);
            check(pinned.config.moe.cache_mb == 2048 && prow && prow->bytes == 2048 * MiB,
                  "desktop, pinned cache + ceiling: the pinned size is kept and charged",
                  std::to_string(pinned.config.moe.cache_mb));
            check(!find(pinned, "cache-ceil-mb") && !find(pinned, "cache-off"),
                  "desktop, pinned cache + ceiling: no bound is reported for a cache the plan did not size");
        }

        const Decision * d = find(p, "release-mmap");
        check(d && d->source == Source::Measured, "desktop: release-mmap is a measured decision");

        // The same machine with layers on its card: a device computes, so the mapping stays, whatever
        // the storage measured (a field report crashed in the driver with it released).
        Placement pl;
        pl.fitted = true;
        pl.outcome = "synthetic";
        pl.n_gpu_layers = 4;
        pl.n_ctx = 4096;
        for (uint32_t il = 0; il + 4 < model.n_layer; ++il)
            pl.host_expert_layers.push_back(il);
        pl.device_bytes = 2 * GiB;
        const Plan on_card = plan_run(base_cfg(), desktop(), model, pl, PlanRequest{});
        const Decision * kept = find(on_card, "release-mmap");
        check(!on_card.config.moe.release_mmap && kept && kept->value == "off" && kept->source == Source::Derived,
              "desktop, layers on the card: release-mmap stays off, a derived decision");
        RunConfig asked = base_cfg();
        asked.moe.release_mmap = true;
        PlanRequest pinned;
        pinned.pinned = {"release-mmap"};
        check(plan_run(asked, desktop(), model, pl, pinned).config.moe.release_mmap,
              "desktop, layers on the card: a release-mmap set by hand stands");
    }

    // ── the embedding tables the allocation prices as left mapped reach the run ─────
    // A per-layer table of tens of GB is gathered by row, so the plan leaves it mapped; the run's
    // Anonymous policy would copy it whole and the control group would end the run (#424). The names
    // come from the file's grouping, and the run is handed exactly those.
    {
        ModelProfile tabled = model;
        tabled.embedding_tensors = {"token_embd.weight", "per_layer_token_embd.weight"};
        tabled.group(WeightGroup::Embedding).bytes = 28 * GiB;
        tabled.dense_bytes += 28 * GiB - 344 * MiB;
        tabled.file_bytes += 28 * GiB - 344 * MiB;
        tabled.largest_dense_tensor = 28 * GiB;
        const Plan p = plan_run(base_cfg(), desktop(), tabled, PlanRequest{});
        const Lane lane = p.allocation.at(WeightGroup::Embedding).lane;
        check(lane != Lane::Resident && lane != Lane::Pinned, "tables: the plan does not make a 28 GB table resident",
              lane_name(lane));
        check(p.config.moe.dense_weights == DenseWeightsMode::Anonymous, "tables: the dense policy still copies");
        check(p.config.moe.dense_mapped == tabled.embedding_tensors,
              "tables: the run is handed the embedding tables the plan priced as mapped");
        check(find(p, "dense-mapped") != nullptr, "tables: the decision is recorded");
        check(validate(p.config).ok, "tables: the plan is a valid config", validate(p.config).error);

        // A caller who pinned the list keeps it, whatever the allocation says.
        PlanRequest pinned;
        pinned.pinned.push_back("dense-mapped");
        RunConfig keep = base_cfg();
        keep.moe.dense_mapped = {"token_embd.weight"};
        const Plan q = plan_run(keep, desktop(), tabled, pinned);
        check(q.config.moe.dense_mapped == std::vector<std::string>{"token_embd.weight"},
              "tables: a pinned list is the caller's");
    }

    // ── a table left mapped is not charged as dense ─────────────────────────────────
    // Shaped after a 96 GB host with no device of its own and a 75 GB file: 46 GB of experts, a
    // 27 GB per-layer table the graph gathers rows from, under 3 GB of dense weights read whole.
    // The reservation once carried the table the run leaves mapped, so the ledger charged 30 GB of
    // dense and the cache stopped at 92% of an expert set that fits whole beside what is held.
    {
        ModelProfile tabled = model;
        tabled.embedding_tensors = {"token_embd.weight", "per_layer_token_embd.weight"};
        tabled.group(WeightGroup::Embedding) = {27 * GiB, 30 * KiB, true, true};
        tabled.expert_bytes = 46 * GiB;
        tabled.group(WeightGroup::Experts) = {46 * GiB, tabled.token_cycle_bytes, false, true};
        tabled.dense_bytes = 27 * GiB + 2728 * MiB;
        tabled.file_bytes = tabled.expert_bytes + tabled.dense_bytes;
        tabled.largest_dense_tensor = 27 * GiB - 512 * MiB;
        HardwareProfile h = desktop();
        h.residency_budget = 74 * GiB; // what the issue's host offered after its margin
        h.memory_total = 96 * GiB;
        h.devices.clear();
        // Held whole beside the table it leaves mapped, the model fits that host: nothing streams.
        check(plan_run(base_cfg(), h, tabled, PlanRequest{}).regime == Regime::Fits,
              "mapped table: the model held beside its table fits");
        // On a host that cannot hold the expert set, the experts stream and the cache gets what the
        // table would have taken: charged, it would leave the cache under 10 GB of a 40 GB budget.
        h.residency_budget = 40 * GiB;
        const Plan p = plan_run(base_cfg(), h, tabled, PlanRequest{});
        check(p.regime == Regime::ExpertsStream, "mapped table: experts stream", regime_name(p.regime));
        check(p.config.moe.dense_mapped == tabled.embedding_tensors, "mapped table: the run leaves the tables mapped");
        const LedgerRow * dense = ledger_row(p, LedgerKind::Dense);
        check(dense && dense->bytes < tabled.group(WeightGroup::Embedding).bytes,
              "mapped table: the ledger's dense row does not carry the table",
              dense ? std::to_string(dense->bytes >> 20) + " MiB" : "no row");
        check((uint64_t) p.config.moe.cache_mb * MiB >= 20 * GiB, "mapped table: the cache is not short by the table",
              std::to_string(p.config.moe.cache_mb) + " MiB");
        check(p.allocation.ledger.held <= p.allocation.ledger.holdable_cap, "mapped table: what is held fits",
              std::to_string(p.allocation.ledger.held >> 20) + " MiB");
        check(validate(p.config).ok, "mapped table: the plan is a valid config", validate(p.config).error);
    }

    // ── phone ───────────────────────────────────────────────────────────────────────
    {
        const Plan p = plan_run(base_cfg(), phone(), model, PlanRequest{});
        check(p.regime == Regime::ExpertsStream, "phone: experts stream");
        // The flow DERIVES the pinned dense policy from the mechanism: anonymous memory here is
        // compressed away, and a reclaim-exempt store exists. It is not copied from what we ship.
        check(p.config.moe.dense_weights == DenseWeightsMode::Pinned,
              "phone: dense pinned, derived from compressed reclaim + a reclaim-exempt store");
        check(!p.config.moe.release_mmap, "phone: release-mmap off (no serialisation measured here)");
        check(p.config.moe.io_threads == 4, "phone: lanes from the rate curve",
              std::to_string(p.config.moe.io_threads));
        check(validate(p.config).ok, "phone: the plan is a valid config", validate(p.config).error);

        const Decision * d = find(p, "dense-weights");
        check(d && d->source == Source::Derived, "phone: dense policy is derived, not defaulted");
    }

    // ── a table larger than the machine is not a dense set it must hold ─────────────
    // Shaped after #664: a per-layer table several times the memory this process may hold, beside a
    // dense set read whole that fits in a fraction of it. The graph gathers the table by row and the
    // run leaves it mapped, so the experts stream; weighing the regime with the table in it told the
    // user that not even the dense weights fit.
    {
        ModelProfile tabled = model;
        tabled.embedding_tensors = {"token_embd.weight", "per_layer_token_embd.weight"};
        tabled.group(WeightGroup::Embedding) = {28 * GiB, 30 * KiB, true, true};
        tabled.dense_bytes += 28 * GiB - 344 * MiB;
        tabled.file_bytes += 28 * GiB - 344 * MiB;
        tabled.largest_dense_tensor = 27 * GiB;
        const Plan p = plan_run(base_cfg(), phone(), tabled, PlanRequest{});
        check(p.regime == Regime::ExpertsStream, "table past the machine: experts stream", regime_name(p.regime));
        check(p.config.moe.dense_mapped == tabled.embedding_tensors,
              "table past the machine: the run leaves the tables mapped");
        const Decision * r = find(p, "regime");
        check(r && r->reason.find("embedding tables the run may leave mapped") != std::string::npos,
              "table past the machine: the regime says what it left out", r ? r->reason : "no decision");

        // A caller who pinned a list without the tables holds them: the regime weighs them.
        PlanRequest pinned;
        pinned.pinned.push_back("dense-mapped");
        RunConfig held = base_cfg();
        held.moe.dense_mapped = {"token_embd.weight"};
        const Plan q = plan_run(held, phone(), tabled, pinned);
        check(q.regime == Regime::DenseOversized, "table past the machine: a pinned list that holds it is weighed",
              regime_name(q.regime));
        // One that names every table leaves them mapped as the plan would.
        held.moe.dense_mapped = tabled.embedding_tensors;
        check(plan_run(held, phone(), tabled, pinned).regime == Regime::ExpertsStream,
              "table past the machine: a pinned list that names every table leaves them out");

        // A dense set past the machine with no table in it is still what the regime says it is.
        ModelProfile heavy = model;
        heavy.group(WeightGroup::Attention).bytes += 8 * GiB;
        heavy.dense_bytes += 8 * GiB;
        heavy.file_bytes += 8 * GiB;
        check(plan_run(base_cfg(), phone(), heavy, PlanRequest{}).regime == Regime::DenseOversized,
              "dense past the machine: still oversized");

        // Over a fitted placement, the tables are taken out as the placement's figure counted them.
        Placement pl;
        pl.fitted = true;
        pl.outcome = "synthetic";
        pl.n_gpu_layers = 24;
        pl.n_ctx = 4096;
        for (uint32_t il = 0; il < 24; ++il)
            pl.host_expert_layers.push_back(il);
        pl.host_table_bytes = 14 * GiB;
        pl.host_resident_bytes = pl.host_table_bytes + 2 * GiB;
        pl.device_bytes = 8 * GiB;
        HardwareProfile h = desktop();
        h.residency_budget = 8 * GiB;
        check(plan_run(base_cfg(), h, tabled, pl, PlanRequest{}).regime == Regime::ExpertsStream,
              "table past the machine, placed: experts stream");
        pl.host_table_bytes = 0; // a fitter's figure with no table in it: all of it is held
        check(plan_run(base_cfg(), h, tabled, pl, PlanRequest{}).regime == Regime::DenseOversized,
              "placed, no table counted: the whole figure is weighed");
    }

    // ── a placement's host figure is where llama.cpp puts each part ─────────────────
    // n_gpu_layers counts slots from the top, the output first; the input layer (the embedding
    // tables) never leaves the host. Four blocks of 10/20/30/40, tables 100, head 50, a final norm 5.
    {
        ModelProfile m;
        m.n_layer = 4;
        m.layer_dense_bytes = {10, 20, 30, 40};
        m.group(WeightGroup::Embedding).bytes = 100;
        m.group(WeightGroup::Output).bytes = 50;
        m.dense_bytes = 100 + 50 + 100 + 5;
        const auto host = [&](int32_t ngl) { return host_dense_of(m, layer_slots(ngl, m)); };
        check(host(-1).bytes == 105 && host(-1).tables == 100, "slots: every slot leaves the tables and the norm",
              std::to_string(host(-1).bytes));
        check(host(5).bytes == 105, "slots: n_layer + 1 is every slot");
        check(host(4).bytes == 115, "slots: n_layer moves the output and all but the lowest block",
              std::to_string(host(4).bytes));
        check(host(2).bytes == 165, "slots: two slots are the output and the top block", std::to_string(host(2).bytes));
        check(host(0).bytes == m.dense_bytes, "slots: none is the whole dense set");
        check(layer_slots(4, m).host_blocks() == 1 && layer_slots(-1, m).host_blocks() == 0 &&
                  layer_slots(0, m).host_blocks() == 4 && !layer_slots(0, m).output_on_device(),
              "slots: the blocks the host keeps");
        // A multi-token-prediction head's block is a slot of its own between the blocks and the
        // output, counted by llama.cpp whether it loads the head or not: every block is on the
        // devices only once the head's slot is counted too.
        ModelProfile headed = m;
        headed.n_mtp_layer = 1;
        check(layer_slots(-1, headed).count() == 6 && layer_slots(5, headed).host_blocks() == 1 &&
                  layer_slots(6, headed).every_block_on_device() && !layer_slots(5, headed).every_block_on_device(),
              "slots: a head's block is a slot between the blocks and the output");

        // Without each block's bytes the blocks are what the tables and the head leave, by count.
        ModelProfile coarse = m;
        coarse.layer_dense_bytes.clear();
        check(host_dense_of(coarse, layer_slots(3, coarse)).bytes == 100 + 105 / 2,
              "slots: a share of the blocks where their bytes are unknown",
              std::to_string(host_dense_of(coarse, layer_slots(3, coarse)).bytes));
    }

    // ── a placement's tables left mapped are not charged as dense ───────────────────
    // The model above with a card: every slot on it, the experts on the host, so the host figure
    // carries the 27 GB per-layer table whole, as llama.cpp keeps it. The run leaves the table mapped;
    // charged all the same, it would hold the cache short by the table.
    {
        ModelProfile tabled = model;
        tabled.embedding_tensors = {"token_embd.weight", "per_layer_token_embd.weight"};
        tabled.group(WeightGroup::Embedding) = {27 * GiB, 30 * KiB, true, true};
        tabled.expert_bytes = 46 * GiB;
        tabled.group(WeightGroup::Experts) = {46 * GiB, tabled.token_cycle_bytes, false, true};
        tabled.dense_bytes = 27 * GiB + 2728 * MiB;
        tabled.file_bytes = tabled.expert_bytes + tabled.dense_bytes;
        tabled.largest_dense_tensor = 27 * GiB - 512 * MiB;
        Placement pl;
        pl.fitted = true;
        pl.outcome = "synthetic";
        pl.n_gpu_layers = (int32_t) tabled.n_layer + 1;
        pl.n_ctx = 4096;
        for (uint32_t il = 0; il < tabled.n_layer; ++il)
            pl.host_expert_layers.push_back(il);
        const HostDense dense = host_dense_of(tabled, layer_slots(pl.n_gpu_layers, tabled));
        pl.host_resident_bytes = dense.bytes + 256 * MiB;
        pl.raw_host_compute_bytes = 256 * MiB;
        pl.host_table_bytes = dense.tables;
        pl.device_bytes = 4 * GiB;
        HardwareProfile h = desktop();
        h.residency_budget = 74 * GiB;
        h.memory_total = 96 * GiB;
        check(plan_run(base_cfg(), h, tabled, pl, PlanRequest{}).regime == Regime::Fits,
              "placed table: the model held beside its table fits");
        h.residency_budget = 40 * GiB;
        const Plan p = plan_run(base_cfg(), h, tabled, pl, PlanRequest{});
        check(p.regime == Regime::ExpertsStream, "placed table: experts stream", regime_name(p.regime));
        check(p.config.moe.dense_mapped == tabled.embedding_tensors, "placed table: the run leaves the tables mapped");
        const LedgerRow * row = ledger_row(p, LedgerKind::Dense);
        check(!row || row->bytes < tabled.group(WeightGroup::Embedding).bytes,
              "placed table: the ledger's dense row does not carry the table",
              row ? std::to_string(row->bytes >> 20) + " MiB" : "no row");
        check((uint64_t) p.config.moe.cache_mb * MiB >= 20 * GiB, "placed table: the cache is not short by the table",
              std::to_string(p.config.moe.cache_mb) + " MiB");
        check(p.allocation.ledger.held <= p.allocation.ledger.holdable_cap, "placed table: what is held fits",
              std::to_string(p.allocation.ledger.held >> 20) + " MiB");
    }

    // ── a platform that kills instead of reclaiming ─────────────────────────────────
    {
        const Plan p = plan_run(base_cfg(), hard_capped(), model, PlanRequest{});
        // A fatal limit is a reason for a wider margin, not for leaving the dense set where the kernel
        // may drop it: every token reads all of it, and a dropped page is read back from flash inside
        // the decode. Held, it is charged to the ledger like anywhere else, and the ledger closes.
        check(p.config.moe.dense_weights == DenseWeightsMode::Anonymous,
              "hard cap: dense held in memory, not left mapped");
        check(p.dense_pending_bytes > 0, "hard cap: the held dense set is charged to the ledger");
        check(p.allocation.ledger.held <= p.allocation.ledger.holdable_cap, "hard cap: the ledger closes",
              std::to_string(p.allocation.ledger.held >> 20) + " of " +
                  std::to_string(p.allocation.ledger.holdable_cap >> 20) + " MiB");
        check(validate(p.config).ok, "hard cap: the plan is a valid config", validate(p.config).error);
    }

    // ── a machine the model fits on: streaming is not a win, it is a cost ───────────
    {
        HardwareProfile big = desktop();
        big.residency_budget = 64 * GiB;
        big.memory_total = 64 * GiB;
        const Plan p = plan_run(base_cfg(), big, model, PlanRequest{});
        check(p.regime == Regime::Fits, "roomy machine: regime is fits");
        check(!p.config.moe.enabled, "roomy machine: streaming off");
        check(p.streaming_declined && !p.decline_reason.empty(), "roomy machine: the refusal is explained");

        // Knobs that act only on the streamer's reads, set by the caller, are turned off with a note
        // where nothing is streamed: before, `--auto --overlap` on a model that fits refused to start
        // (`moe.overlap requires moe.enabled`), measured on a 16 GB card with 30 GiB of RAM.
        RunConfig asked = base_cfg();
        asked.moe.overlap = true;
        asked.moe.row_stream = true;
        PlanRequest pin;
        pin.pinned = {"overlap", "row-stream"};
        const Plan q = plan_run(asked, big, model, pin);
        const Decision * o = find(q, "overlap");
        check(q.regime == Regime::Fits && !q.config.moe.overlap && !q.config.moe.row_stream && o && o->value == "off",
              "roomy machine, overlap asked: off with a note, not a refusal", o ? o->reason : "no decision");
        check(validate(q.config).ok, "roomy machine, overlap asked: a valid config", validate(q.config).error);
    }

    // ── the model's own draft head, decided across loads where the model is held whole ──────────
    {
        HardwareProfile big = desktop();
        big.residency_budget = 64 * GiB;
        big.memory_total = 64 * GiB;
        ModelProfile headed = model;
        headed.has_mtp = true;
        PlanRequest keep;
        keep.measure_knobs = true;
        const auto spec_of = [](const Plan & p) { return find(p, "spec"); };

        // No record kept, no head, or a streamed model: nothing is armed and nothing is said.
        {
            const Plan a = plan_run(base_cfg(), big, headed, PlanRequest{});
            const Plan b = plan_run(base_cfg(), big, model, keep);
            HardwareProfile small = desktop();
            const Plan c = plan_run(base_cfg(), small, headed, keep);
            check(!a.config.spec.enabled() && !spec_of(a), "draft head: a front-end that keeps no record arms none");
            check(!b.config.spec.enabled() && !spec_of(b), "draft head: a model without one arms none");
            check(c.config.moe.enabled && !c.config.spec.enabled() && !spec_of(c),
                  "draft head: a streamed model arms none (a verify widens its reads)");
        }
        // Nothing timed: this load drafts and times it.
        {
            const Plan p = plan_run(base_cfg(), big, headed, keep);
            const Decision * d = spec_of(p);
            check(p.config.spec.is_mtp() && p.config.trial.spec_side == 1 && d && d->value == "mtp" &&
                      d->source == Source::Derived,
                  "draft head, unmeasured: the load drafts and times it", d ? d->reason : "no decision");
            check(validate(p.config).ok, "draft head, unmeasured: a valid config", validate(p.config).error);
        }
        // The head timed and the decode without it not (#887): no load of its own without the head; the head
        // is served and timed again, and its load times the decode without it in windows that skip it.
        {
            ModelProfile m = headed;
            m.knobs.spec_tps = 30.0;
            const Plan p = plan_run(base_cfg(), big, m, keep);
            const Decision * d = spec_of(p);
            check(p.config.spec.is_mtp() && p.config.trial.spec_side == KnobTrialConfig::spec_side_head && d &&
                      d->reason.find("windows") != std::string::npos && validate(p.config).ok,
                  "draft head, one side timed: no load without it, the head's load times none in windows",
                  d ? d->reason : "no decision");
        }
        // Both timed on short prompts, the default mix's long ones not (#887): the head that decoded 306 tok/s
        // against 168 is kept, where weighing its 44-token prompt rates at 2857 tokens turned it off.
        {
            ModelProfile m = headed;
            m.knobs.spec_tps = 306.36;
            m.knobs.no_spec_tps = 168.44;
            m.knobs.spec_prompt_tps = 384.9;
            m.knobs.no_spec_prompt_tps = 427.1;
            m.knobs.spec_prompt_at = m.knobs.no_spec_prompt_at = 43.75;
            m.knobs.mix_requests = 7;
            m.knobs.mix_gen_tokens = 658.6;
            m.knobs.mix_wide_prompt_tokens = 25.0;
            const Plan p = plan_run(base_cfg(), big, m, keep);
            const Decision * d = spec_of(p);
            check(p.config.spec.is_mtp() && p.config.trial.spec_side < 0 && d && d->source == Source::Measured,
                  "draft head, short prompts timed: the decode decides, the head is kept",
                  d ? d->reason : "no decision");
        }
        // Both timed: kept only past the margin.
        for (const auto & c : {std::make_tuple(36.0, 30.0, true), std::make_tuple(32.0, 30.0, false),
                               std::make_tuple(25.0, 30.0, false)}) {
            ModelProfile m = headed;
            m.knobs.spec_tps = std::get<0>(c);
            m.knobs.no_spec_tps = std::get<1>(c);
            const Plan p = plan_run(base_cfg(), big, m, keep);
            const Decision * d = spec_of(p);
            const bool kept = std::get<2>(c);
            check(p.config.spec.is_mtp() == kept && p.config.trial.spec_side < 0 && d &&
                      d->source == Source::Measured && validate(p.config).ok,
                  "draft head, " + std::to_string((int) std::get<0>(c)) + " against " +
                      std::to_string((int) std::get<1>(c)) + ": " + (kept ? "kept" : "off"),
                  d ? d->reason : "no decision");
        }
        // A side that failed to open as often as a plan allows loses.
        {
            ModelProfile m = headed;
            m.knobs.spec_unviable = MeasuredKnobs::unviable_max;
            const Plan p = plan_run(base_cfg(), big, m, keep);
            check(!p.config.spec.enabled() && p.config.trial.spec_side < 0,
                  "draft head, failed to open: no draft, and nothing timed");
        }
        // A pinned draft, or a session that samples, is the person's: the rule does not arm one.
        {
            RunConfig hot = base_cfg();
            hot.sampling.temp = 0.7f;
            PlanRequest pinned = keep;
            pinned.pinned = {"temp"};
            const Plan p = plan_run(hot, big, headed, pinned);
            const Decision * d = spec_of(p);
            check(!p.config.spec.enabled() && validate(p.config).ok && d && d->value == "off",
                  "draft head, a sampling session: no draft, and the plan says why", d ? d->reason : "no decision");
            PlanRequest off = keep;
            off.pinned = {"spec"};
            const Plan q = plan_run(base_cfg(), big, headed, off);
            check(!q.config.spec.enabled() && q.config.trial.spec_side < 0, "draft head, spec pinned off: left off");
        }
    }

    // ── the budget is what we can KEEP, not what is reported available ──────────────
    // On a machine whose reclaim compresses, the reported figure is a floor: the kernel will
    // compress other processes' idle pages to make room. Sizing from it leaves memory unused, and
    // the whole point of measuring is that the plan then spends what is really there.
    {
        const Plan reported = plan_run(base_cfg(), phone(), model, PlanRequest{});
        HardwareProfile measured = phone();
        measured.holdable_bytes = 8 * GiB; // more than the 6 GiB it reports available
        measured.holdable_from = Headroom::Measured;
        const Plan p = plan_run(base_cfg(), measured, model, PlanRequest{});
        check(p.config.moe.cache_mb > reported.config.moe.cache_mb,
              "measured headroom: the cache grows with what the machine will actually let us keep",
              std::to_string(reported.config.moe.cache_mb) + " -> " + std::to_string(p.config.moe.cache_mb));
        const Decision * d = find(p, "regime");
        check(d && d->reason.find("measured by holding memory") != std::string::npos,
              "measured headroom: the rationale says the budget was measured", d ? d->reason : "no decision");
    }

    // An estimate is still better than the reported floor, and is labelled as an estimate so a
    // reader can weigh it: the two are not the same claim.
    {
        HardwareProfile est = phone();
        est.holdable_bytes = 7 * GiB;
        est.holdable_from = Headroom::Compressible;
        const Plan p = plan_run(base_cfg(), est, model, PlanRequest{});
        const Decision * d = find(p, "regime");
        check(d && d->reason.find("estimated from") != std::string::npos,
              "estimated headroom: the rationale says the budget was estimated", d ? d->reason : "no decision");
    }

    // An unmeasured machine falls back to the reported figure and says which one it used, rather
    // than pretending the question was answered.
    {
        const Plan p = plan_run(base_cfg(), phone(), model, PlanRequest{});
        const Decision * d = find(p, "regime");
        check(d && d->reason.find("unmeasured") != std::string::npos,
              "unmeasured headroom: the rationale admits the budget is the reported one",
              d ? d->reason : "no decision");
    }

    // ── fitting is not being left alone: the same model, two machines that both "fit" ──
    // A phone whose reclaim compresses, holding a model that fits with little beyond itself. It is
    // the common case, not the exotic one, and residency there is reclaimed from underneath.
    {
        HardwareProfile barely = phone();
        barely.residency_budget = 25 * GiB; // the 21 GiB model fits, with about 2 GiB beyond it
        const Plan p = plan_run(base_cfg(), barely, model, PlanRequest{});
        check(p.regime == Regime::ExpertsStream, "fits barely: streams instead of trusting residency");
        check(p.config.moe.enabled, "fits barely: streaming on");
        const Decision * d = find(p, "residency");
        check(d && d->source == Source::Derived, "fits barely: the demotion is a derived decision");
        check(d && d->reason.find("reclaim is cheap") != std::string::npos,
              "fits barely: the reason names the machine's reclaim", d ? d->reason : "no decision");
    }

    // The bar is a fifth of the model, not the model again: the same reclaim with well over a fifth
    // to spare, but less than the model's own size, holds it resident. At "leave as much as you take"
    // this streamed every model holding more than half of what the process may hold.
    {
        HardwareProfile roomy = phone();
        roomy.residency_budget = 40 * GiB; // the 21 GiB model fits, with about 14 GiB beyond it
        roomy.memory_total = 48 * GiB;
        const Plan p = plan_run(base_cfg(), roomy, model, PlanRequest{});
        check(p.regime == Regime::Fits, "fits with room under the model's size: resident");
        check(!p.config.moe.enabled, "fits with room under the model's size: streaming off");
        check(!find(p, "residency"), "fits with room under the model's size: no demotion");
    }

    // The same shape on a machine where nothing is taken from us is left alone: a hard per-process
    // cap is explicit, and the margin for it is already the largest of the three. (27 GiB, because
    // that margin is 20%: the model has to clear the bar before the air rule is even reached.)
    {
        HardwareProfile barely = hard_capped();
        barely.residency_budget = 27 * GiB;
        barely.memory_total = 32 * GiB;
        const Plan p = plan_run(base_cfg(), barely, model, PlanRequest{});
        check(p.regime == Regime::Fits, "fits barely under a hard cap: still resident, nothing reclaims us");
        check(!p.config.moe.enabled, "fits barely under a hard cap: streaming stays off");
    }

    // And where a reclaim has to write to a disk the kernel is reluctant enough that the classic
    // host offload stands: this is the desktop shape, and it is checked in the placement case below.
    // A reclaim-exempt machine likewise: what cannot be taken back does not have to be defended.
    {
        HardwareProfile barely = phone();
        barely.residency_budget = 25 * GiB;
        barely.anon_overflow = Overflow::None;
        const Plan p = plan_run(base_cfg(), barely, model, PlanRequest{});
        check(p.regime == Regime::Fits, "fits barely with nothing to reclaim it: resident");
    }

    // ── too little room for one token's worth of experts ───────────────────────────
    // The floor turns the CACHE off. The stream stays, because the memory a cache lacks is the
    // memory the page cache lacks too: the mapped file is at its worst exactly here.
    {
        HardwareProfile tight = phone();
        tight.residency_budget = 3 * GiB + 400 * MiB; // dense fits, what is left is under the cycle
        tight.storage.refault_mibs = 24.0;            // measured, so the mapping has a cost to beat
        const Plan p = plan_run(base_cfg(), tight, model, PlanRequest{});
        check(p.config.moe.enabled && !p.streaming_declined,
              "tight machine: the experts stream with no cache rather than being left to refault", p.decline_reason);
        check(p.config.moe.cache_mb == 0 && !p.config.moe.cache_auto && !p.config.moe.force_cache,
              "tight machine: the cache is off outright, not left to size itself under the floor",
              std::to_string(p.config.moe.cache_mb) + " MiB");
        const Decision * c = find(p, "cache-mb");
        check(c && c->reason.find("token cycle") != std::string::npos,
              "tight machine: the reason names the derived floor", c ? c->reason : "no cache-mb decision");
        check(validate(p.config).ok, "tight machine: the plan is a valid config", validate(p.config).error);

        // The reason may name a shorter context that would bring the cache back. Whatever it names
        // has to do that by the figures of the same sentence: the suggestion is rounded down to a
        // power of two, and at the smallest one it offers the rounding once went UP past what was
        // asked, naming a context that frees less than the cache is short of.
        int suggested = 0, unsuggested = 0;
        for (uint64_t budget = 3 * GiB + 800 * MiB; budget <= 4 * GiB + 800 * MiB; budget += 16 * MiB) {
            HardwareProfile sweep = tight;
            sweep.residency_budget = budget;
            Placement pl;
            pl.n_ctx = 4096;
            pl.raw_host_context_bytes = 440 * MiB;
            const Plan q = plan_run(base_cfg(), sweep, model, pl, PlanRequest{});
            const Decision * d = find(q, "cache-mb");
            if (!d) continue;
            unsigned long long left = 0, cycle = 0, kv = 0, shortfall = 0, ctx = 0;
            const size_t at_left = d->reason.find("the "), at_cycle = d->reason.find("token cycle of ");
            const size_t at_kv = d->reason.find("The context reserves "), at_ctx = d->reason.find("ctx-size ");
            if (at_kv == std::string::npos || at_ctx == std::string::npos) {
                unsuggested += q.config.moe.cache_mb == 0;
                continue;
            }
            if (std::sscanf(d->reason.c_str() + at_left, "the %llu MiB left", &left) != 1 ||
                std::sscanf(d->reason.c_str() + at_cycle, "token cycle of %llu MiB", &cycle) != 1 ||
                std::sscanf(d->reason.c_str() + at_kv, "The context reserves %llu MiB here and the cache is %llu MiB",
                            &kv, &shortfall) != 2 ||
                std::sscanf(d->reason.c_str() + at_ctx, "ctx-size %llu", &ctx) != 1) {
                check(false, "tight machine, context suggestion: the reason reads as figures", d->reason);
                continue;
            }
            ++suggested;
            // What the named context frees, against what the cache lacks, a MiB of rounding allowed.
            const double freed = (double) kv * (1.0 - (double) ctx / 4096.0);
            check(ctx < 4096 && freed + 1.0 >= (double) shortfall,
                  "tight machine, context suggestion: the context it names frees what the cache is short of",
                  d->reason);
        }
        check(suggested > 0 && unsuggested > 0,
              "tight machine, context suggestion: the sweep crosses both a named context and none worth naming",
              std::to_string(suggested) + " named, " + std::to_string(unsuggested) + " not");

        const Allocation & a = p.allocation;
        const GroupPlacement & e = a.at(WeightGroup::Experts);
        check(e.lane == Lane::ExpertStream && e.resident_bytes == 0 && a.cache_bytes == 0,
              "tight machine: the expert lane is the stream, holding nothing");
        check(e.seconds_per_token > 0.0 && e.seconds_per_token < e.seconds_worst_case,
              "tight machine: the stream is chosen on its price against the mapping",
              std::to_string(e.seconds_per_token) + " vs " + std::to_string(e.seconds_worst_case));
        check(ledger_row(p, LedgerKind::Dense) && !ledger_row(p, LedgerKind::ExpertCache),
              "tight machine: the ledger keeps the dense set and carries no cache");
        check(p.to_flags().find("--cache-mb 0") != std::string::npos,
              "tight machine: the reproduce line states the cache is off, which a front-end would otherwise size",
              p.to_flags());

        // The same machine with a drive nobody measured. There is no price for the stream, so it is
        // not chosen on faith: the plan declines, and is priced as the mapping it leaves.
        HardwareProfile blind = tight;
        blind.storage.rate_curve.clear();
        const Plan q = plan_run(base_cfg(), blind, model, PlanRequest{});
        check(!q.config.moe.enabled && q.streaming_declined,
              "tight machine, unmeasured drive: streaming declined rather than guessed");
        check(q.decline_reason.find("token cycle") != std::string::npos,
              "tight machine, unmeasured drive: the reason names the derived floor", q.decline_reason);

        // A declined run streams nothing and holds nothing: the file stays mapped, so the plan is
        // priced as that rather than as the allocation it has just refused.
        const Allocation & d = q.allocation;
        check(d.seconds_worst_case > 0.0 && d.seconds_per_token == d.seconds_worst_case,
              "tight machine, unmeasured drive: a declined plan predicts the cost of the mapping it leaves",
              std::to_string(d.seconds_per_token) + " vs " + std::to_string(d.seconds_worst_case));
        bool any_held = d.resident_bytes != 0 || d.cache_bytes != 0;
        bool all_mapped = true;
        for (const GroupPlacement & g : d.groups) {
            any_held = any_held || g.resident_bytes != 0;
            all_mapped = all_mapped && g.lane == Lane::Mmap;
        }
        check(!any_held && all_mapped,
              "tight machine, unmeasured drive: a declined plan holds no weights and streams none");
        check(!ledger_row(q, LedgerKind::Dense) && !ledger_row(q, LedgerKind::ExpertCache),
              "tight machine, unmeasured drive: the ledger of a declined plan carries no weights");
    }

    // ── threads: the classes decide, not the count ─────────────────────────────────
    {
        HardwareProfile het = desktop();
        het.n_cores = 20;
        het.core_classes = {10, 10}; // ten fast, ten slow: a barrier waits for the slow ones
        const Plan p = plan_run(base_cfg(), het, model, PlanRequest{});
        check(p.config.n_threads == base_cfg().n_threads,
              "heterogeneous cores alone: the count is NOT derived - that rule was refuted on a real phone",
              std::to_string(p.config.n_threads));
        check(p.config.n_threads_batch == 0, "heterogeneous cores: prefill keeps the default too");
        check(validate(p.config).ok, "heterogeneous cores: the plan is a valid config", validate(p.config).error);
        const Decision * d = find(p, "threads");
        check(d && d->source == Source::Unprobed && d->reason.find("refuted") != std::string::npos,
              "heterogeneous cores: the classes are reported, the rule is not applied",
              d ? d->reason.substr(0, 60) : "none");
    }
    {
        HardwareProfile uniform = desktop();
        uniform.core_classes = {8};
        const Plan p = plan_run(base_cfg(), uniform, model, PlanRequest{});
        check(p.config.n_threads_batch == 0, "uniform cores: prefill keeps the same count as decode");
        const Decision * d = find(p, "threads");
        check(d && d->source == Source::Derived && d->reason.find("alike") != std::string::npos,
              "uniform cores: nothing to improve, and the plan says why");
    }
    {
        const Plan p = plan_run(base_cfg(), desktop(), model, PlanRequest{}); // no classes reported
        const Decision * d = find(p, "threads");
        check(d && d->source == Source::Unprobed, "unreported core classes: the default stands, unprobed");
    }

    // ── on shared memory, what the fitter placed is charged to the same pool ───────
    // The fitter's capacity arithmetic treats device memory as separate. On a machine where it is
    // the host's own, inheriting that gives a budget for memory already spoken for - which is how a
    // phone was told an integrated accelerator had 15 GB free on an 11 GB device.
    {
        HardwareProfile uma = phone();
        uma.devices.clear();
        ComputeDevice cpu;
        cpu.name = "CPU";
        cpu.is_cpu = true;
        cpu.shares_host_memory = Tri::Yes;
        uma.devices.push_back(cpu);
        ComputeDevice ig;
        ig.name = "integrated";
        ig.shares_host_memory = Tri::Yes;
        uma.devices.push_back(ig);
        uma.residency_budget = 8 * GiB;

        Placement pl;
        pl.fitted = true;
        pl.n_gpu_layers = 0;
        pl.n_ctx = 2048;
        for (uint32_t il = 0; il < 48; ++il)
            pl.host_expert_layers.push_back(il);
        pl.host_resident_bytes = 1 * GiB;
        pl.device_bytes = 4 * GiB; // the same memory, which the fitter counted twice

        const Plan p = plan_run(base_cfg(), uma, model, pl, PlanRequest{});
        const Decision * d = find(p, "shared-pool");
        check(d && d->source == Source::Derived, "shared memory: the device bytes are charged and said");
        const Decision * c = find(p, "cache-mb");
        // Charged: 1 + 4 GiB is held before anything is sized, so the cache cannot be sized as if
        // only 1 GiB were. Without the charge it would have been GiBs larger.
        check(!c || (uint64_t) c->value.size() > 0, "shared memory: a cache decision was still reached");
        check(p.cache_budget_bytes < 3 * GiB, "shared memory: the cache is sized against the real pool",
              std::to_string((unsigned long long) (p.cache_budget_bytes >> 20)) + " MiB");
    }

    // A hybrid model: 52 blocks, 23 with experts. The fitter's host list speaks in blocks, and a
    // count of 52 "MoE layers" out of 23 would prorate the expert set past itself.
    {
        ModelProfile hybrid = model;
        hybrid.arch = "nemotron_h_moe";
        hybrid.n_layer = 52;
        hybrid.n_moe_layer = 23;
        hybrid.moe_layers.clear();
        for (uint32_t il = 3; il < 52; il += 2)
            if (hybrid.moe_layers.size() < 23) hybrid.moe_layers.push_back(il);
        Placement pl;
        pl.fitted = true;
        pl.n_ctx = 2048;
        for (uint32_t il = 0; il < 52; ++il)
            pl.host_expert_layers.push_back(il);
        pl.host_resident_bytes = 1 * GiB;
        const Plan p = plan_run(base_cfg(), desktop(), hybrid, pl, PlanRequest{});
        const Decision * d = find(p, "placement");
        check(d && d->reason.find("23 of 23 MoE layers") != std::string::npos,
              "hybrid: the host's share counts the blocks that carry experts",
              d ? d->reason.substr(0, 120) : "no line");
    }

    // A device with memory of its own is not charged: the two pools really are separate.
    {
        HardwareProfile disc = desktop();
        Placement pl;
        pl.fitted = true;
        pl.n_ctx = 2048;
        for (uint32_t il = 0; il < 48; ++il)
            pl.host_expert_layers.push_back(il);
        pl.host_resident_bytes = 1 * GiB;
        pl.device_bytes = 4 * GiB;
        const Plan p = plan_run(base_cfg(), disc, model, pl, PlanRequest{});
        check(find(p, "shared-pool") == nullptr, "discrete memory: nothing is charged twice");
    }

    // ── an integrated accelerator is not the CPU ───────────────────────────────────
    // Its memory IS the host's, so the capacity tier is inert - that much is arithmetic. Whether it
    // reaches more of the same bus than the cores do is a measurement, and treating "shared memory"
    // as "nothing to win" is the assumption this checks against.
    {
        HardwareProfile igpu = desktop();
        igpu.devices.clear();
        ComputeDevice cpu;
        cpu.name = "CPU";
        cpu.is_cpu = true;
        cpu.shares_host_memory = Tri::Yes;
        igpu.devices.push_back(cpu);
        ComputeDevice ig;
        ig.name = "integrated";
        ig.is_cpu = false;
        ig.shares_host_memory = Tri::Yes; // no memory of its own
        ig.host_buffer = Tri::Yes;
        ig.runs_expert_op = Tri::Yes;
        ig.needs_repack = Tri::No;
        igpu.devices.push_back(ig);

        // Unmeasured: the capacity claim is made, the bandwidth claim is not.
        const Plan un = plan_run(base_cfg(), igpu, model, PlanRequest{});
        const Decision * d = find(un, "extra-offload");
        check(d && d->source == Source::Unprobed && d->reason.find("capacity tier is inert") != std::string::npos,
              "integrated, unmeasured: capacity stated, bandwidth admitted unknown",
              d ? d->reason.substr(0, 70) : "none");

        // Faster than the host on the same memory: that is a real finding, not a contradiction.
        igpu.host_bandwidth_gibs = 30.0;
        igpu.devices.back().memory_bandwidth_gibs = 60.0;
        const Plan fast = plan_run(base_cfg(), igpu, model, PlanRequest{});
        d = find(fast, "extra-offload");
        check(d && d->source == Source::Measured && d->reason.find("has more of it") != std::string::npos,
              "integrated, faster than the host: the plan says so", d ? d->reason.substr(0, 70) : "none");

        // Slower, which is the ordinary desktop APU case: nothing to win, and it is measured.
        igpu.devices.back().memory_bandwidth_gibs = 22.0;
        const Plan slow = plan_run(base_cfg(), igpu, model, PlanRequest{});
        d = find(slow, "extra-offload");
        check(d && d->source == Source::Measured && d->reason.find("no more of it") != std::string::npos,
              "integrated, no faster: measured, not assumed", d ? d->reason.substr(0, 70) : "none");

        // And it is a candidate for the experts rule at all, which a shared-memory test excluded.
        d = find(fast, "experts");
        check(d && d->reason.find("could compute them on paper") != std::string::npos,
              "an integrated device is considered for the streamed experts, not skipped as if it were the CPU",
              d ? d->reason.substr(0, 70) : "none");
    }

    // ── the thread count is measured, not reasoned about ───────────────────────────
    // What replaced the refuted rule: a sweep on the machine's own matmul. Where it has an answer it
    // wins, including over the core classes, which stay a fact and stop being an argument.
    {
        HardwareProfile swept = desktop();
        swept.n_cores = 20;
        swept.core_classes = {2, 18}; // the shape that broke the old rule: it would have said 2
        swept.best_threads = 8;
        const Plan p = plan_run(base_cfg(), swept, model, PlanRequest{});
        check(p.config.n_threads == 8, "swept threads: the measurement decides", std::to_string(p.config.n_threads));
        const Decision * d = find(p, "threads");
        check(d && d->source == Source::Measured, "swept threads: recorded as measured");
        check(d && d->reason.find("quantized format") != std::string::npos,
              "swept threads: the plan says what the instrument was made of");
    }

    // ── streamed experts may be COMPUTED on a device that reads host memory ─────────
    // The property is one device's answer, not a class of hardware: a host buffer it executes over
    // means the bytes we read from flash are readable by it without a copy and without a repack.
    {
        HardwareProfile acc = desktop();
        acc.host_bandwidth_gibs = 50.0;
        ComputeDevice gpu;
        gpu.name = "accelerator";
        gpu.memory_total = 16 * GiB;
        gpu.shares_host_memory = Tri::No;
        gpu.host_buffer = Tri::Yes;
        gpu.rebindable = true;
        gpu.runs_expert_op = Tri::Yes;
        gpu.needs_repack = Tri::No;
        acc.devices.push_back(gpu);

        // The engine's own precondition comes first: the streamer rebinds every expert onto memory
        // it reserved itself, so until those reservations come from a device allocator, no device
        // may be named however capable or fast it is. This is the shipping default.
        {
            const Plan p = plan_run(base_cfg(), acc, model, PlanRequest{});
            const Decision * d = find(p, "experts");
            check(d && d->value == "host" && d->reason.find("would not survive the load") != std::string::npos,
                  "streamer cannot serve device memory: no device is named, and the plan says why",
                  d ? d->reason.substr(0, 60) : "none");
        }

        // ...and what that same note says about the one remaining opening must not overstate it.
        // The capability a device advertises for wrapping memory the caller owns is a blanket
        // promise, and a backend whose support is conditional per device and per call declines to
        // make one while implementing the call anyway - so an absent yes is Unknown, not No. This
        // fixture leaves the field at its default, which is that case. Reading a false there as a
        // closed door is what once made this plan wrong about the backends that run on phones.
        {
            const Plan p = plan_run(base_cfg(), acc, model, PlanRequest{});
            const Decision * d = find(p, "experts");
            check(d && d->reason.find("is unprobed") != std::string::npos &&
                      d->reason.find("no opening here at all") == std::string::npos,
                  "unknown host-ptr capability: reported unprobed, never as a closed door",
                  d ? d->reason : "no decision");
        }

        // A device that does advertise it gets the opening named, which is the other half of the
        // same asymmetry: a yes here IS a fact.
        {
            HardwareProfile wraps = acc;
            wraps.devices.back().host_ptr_buffers = Tri::Yes;
            const Plan p = plan_run(base_cfg(), wraps, model, PlanRequest{});
            const Decision * d = find(p, "experts");
            check(d && d->reason.find("which is the one opening") != std::string::npos,
                  "advertised host-ptr capability: the plan names the opening", d ? d->reason : "no decision");
        }

        // Everything below exercises the rule as it will behave once that precondition holds.
        PlannerPolicy able = PlannerPolicy::defaults();
        able.streamer_serves_device_memory = true;

        // Unmeasured bandwidth: the mechanism is stated, the decision is not taken.
        const Plan unmeasured = plan_run(base_cfg(), acc, model, Placement{}, PlanRequest{}, able);
        const Decision * d = find(unmeasured, "experts");
        check(d && d->source == Source::Unprobed, "host-buffer device, no bandwidth: stated, not decided");

        // Measured and faster than the host: the experts stay rebindable and go there. (back(), not
        // [0]: this fixture already carries a plain discrete device, and the one under test is ours.)
        acc.devices.back().memory_bandwidth_gibs = 200.0;
        const Plan p = plan_run(base_cfg(), acc, model, Placement{}, PlanRequest{}, able);
        d = find(p, "experts");
        check(d && d->value == "device" && d->source == Source::Measured,
              "host-buffer device, faster than the host: experts computed there", d ? d->value : "none");

        // A device that needs a repack is excluded by that property alone, however fast it is.
        acc.devices.back().needs_repack = Tri::Yes;
        const Plan r = plan_run(base_cfg(), acc, model, Placement{}, PlanRequest{}, able);
        d = find(r, "experts");
        check(d && d->value == "host", "repacking device: excluded whatever its bandwidth");
    }

    // ── a dense model has nothing to stream ────────────────────────────────────────
    {
        ModelProfile dense = model;
        dense.is_moe = false;
        const Plan p = plan_run(base_cfg(), desktop(), dense, PlanRequest{});
        check(p.regime == Regime::NotMoe && !p.config.moe.enabled, "dense model: declined");
        check(p.config.n_gpu_layers == 0 && p.config.device_split.empty(),
              "dense model, nothing placed: every layer stays on the CPU");

        // Nothing streams, but what the fitter placed on a card stays there: dropping it left a model
        // that fit the card opening on the CPU alone.
        Placement placed;
        placed.fitted = true;
        placed.n_gpu_layers = (int32_t) dense.n_layer + 1;
        placed.device_split = {{"discrete", dense.n_layer + 1}};
        placed.n_ctx = 8192;
        placed.outcome = "the capacity fitter placed every layer";
        const Plan on_card = plan_run(base_cfg(), desktop(), dense, placed, PlanRequest{}, PlannerPolicy::defaults());
        check(on_card.regime == Regime::NotMoe && !on_card.config.moe.enabled &&
                  on_card.config.n_gpu_layers == placed.n_gpu_layers && on_card.config.device_split.size() == 1 &&
                  on_card.config.device_split[0].first == "discrete" && on_card.config.n_ctx == 8192,
              "dense model, placed by the fitter: the placement is applied, streaming stays off");
        // Split between a card and the host, the width is the one a request takes least time on: room for
        // more blocks against one more copy of the rest for every pass (#981).
        {
            HardwareProfile card = desktop();
            ComputeDevice d;
            d.name = "discrete";
            d.usable = Tri::Yes;
            d.shares_host_memory = Tri::No;
            d.memory_total = d.memory_free = 8 * GiB;
            d.memory_bandwidth_gibs = 300.0;
            d.upload_gibs = 3.0;
            card.devices = {d};
            card.host_bandwidth_gibs = 38.0;
            RunConfig cfg = base_cfg();
            cfg.n_ctx = 131072;
            // `dense_gib` of blocks, all alike, and the layers the fitter places at each width.
            const auto planned = [&](uint32_t n_layer, uint64_t dense_gib,
                                     const std::vector<std::pair<uint32_t, int>> & layers_at, const PlanRequest & req,
                                     const HardwareProfile & hw) {
                AutoPlan facts;
                facts.hw = hw;
                facts.model = dense;
                facts.model.n_layer = n_layer;
                facts.model.dense_bytes = facts.model.file_bytes = dense_gib * GiB;
                facts.model.layer_dense_bytes.assign(n_layer, dense_gib * GiB / n_layer);
                for (GroupDemand & g : facts.model.groups)
                    g = {};
                for (const auto & at : layers_at) {
                    Placement q = placed;
                    q.n_ctx = 131072;
                    q.compute_width = at.first;
                    q.n_gpu_layers = at.second;
                    q.device_split.clear();
                    if (at.second > 0) q.device_split = {{"discrete", (uint32_t) at.second}};
                    AutoPlan::FitKey key;
                    key.width = at.first;
                    key.n_ctx = (uint32_t) cfg.n_ctx;
                    key.type_k = cfg.cache_type_k;
                    key.type_v = cfg.cache_type_v;
                    facts.placement_at_width[key] = q;
                    if (at.first == 8192) facts.placement = q;
                }
                return replan(facts, cfg, req, facts.model.knobs);
            };
            const std::vector<std::pair<uint32_t, int>> near_fit = {
                {8192, 10}, {4096, 22}, {2048, 29}, {1024, 32}, {512, 34}};
            const std::vector<std::pair<uint32_t, int>> far = {{8192, 2}, {4096, 4}, {2048, 6}, {1024, 7}, {512, 8}};
            const Plan near_plan = planned(48, 7, near_fit, PlanRequest{}, card);
            const Decision * w = find(near_plan, "ubatch");
            check(near_plan.config.n_ubatch > 0 && near_plan.config.n_ubatch < 8192 &&
                      near_plan.config.n_gpu_layers >= 29 && w && validate(near_plan.config).ok,
                  "dense split, nearly fits: narrower, with the layers placed at that width",
                  std::to_string(near_plan.config.n_ubatch) + ", " + std::to_string(near_plan.config.n_gpu_layers) +
                      (w ? ": " + w->reason : ", no decision"));
            // One more layer at each halving below 2048 is within the margin: the widest of those is taken.
            const Plan level =
                planned(48, 7, {{8192, 10}, {4096, 22}, {2048, 40}, {1024, 41}, {512, 42}}, PlanRequest{}, card);
            check(level.config.n_ubatch == 2048, "dense split, widths about as fast: the widest of them",
                  std::to_string(level.config.n_ubatch));
            const Plan far_plan = planned(80, 40, far, PlanRequest{}, card);
            check(far_plan.config.n_gpu_layers == 2 && !find(far_plan, "ubatch"),
                  "dense split, far larger than the card: the wide graph stands",
                  std::to_string(far_plan.config.n_ubatch) + ", " + std::to_string(far_plan.config.n_gpu_layers));
            PlanRequest typed;
            typed.pinned = {"ubatch"};
            check(planned(48, 7, near_fit, typed, card).config.n_gpu_layers == 10,
                  "dense split: a width typed by hand stands");
            check(planned(48, 7, {{8192, -1}, {4096, -1}}, PlanRequest{}, card).config.n_ubatch == cfg.n_ubatch,
                  "dense, whole on the card: the width stands");
            HardwareProfile unmeasured = card;
            unmeasured.devices[0].upload_gibs = 0.0;
            check(planned(48, 7, near_fit, PlanRequest{}, unmeasured).config.n_gpu_layers == 10,
                  "dense split, the copy to the card not measured: the width stands");
        }
        PlanRequest ctx_pinned;
        ctx_pinned.pinned = {"ctx-size"};
        RunConfig ctx_cfg = base_cfg();
        ctx_cfg.n_ctx = 4096;
        check(plan_run(ctx_cfg, desktop(), dense, placed, ctx_pinned, PlannerPolicy::defaults()).config.n_ctx == 4096,
              "dense model, placed: a context set by the caller is the caller's");
        Placement declined = placed;
        declined.fitted = false;
        declined.shared_memory_placement = true;
        check(plan_run(base_cfg(), desktop(), dense, declined, PlanRequest{}, PlannerPolicy::defaults())
                      .config.n_gpu_layers == 0,
              "dense model, placement set aside: every layer stays on the CPU");
    }

    // ── an unprofiled machine declines instead of inventing numbers ────────────────
    {
        const Plan p = plan_run(base_cfg(), HardwareProfile{}, model, PlanRequest{});
        check(!p.config.moe.enabled && p.streaming_declined, "blank machine: declined");
        check(validate(p.config).ok, "blank machine: still a valid config");
    }

    // ── invariant: nothing lossy arms itself, at any quality budget ────────────────
    {
        PlanRequest req;
        req.quality_budget = 0.05f; // the caller would accept 5% — the planner still may not guess
        const Plan p = plan_run(base_cfg(), phone(), model, req);
        check(p.config.moe.drop_cold_frac == 0.0f && p.config.moe.substitute_lambda == 0.0f &&
                  p.config.moe.route_ahead == 0,
              "lossy levers stay off even with a quality budget");
        const Decision * d = find(p, "lossy");
        check(d && d->source == Source::Unprobed, "the unspent quality budget is recorded as unprobed");
    }

    // A caller that armed a lossy lever keeps it: the planner records it and does not touch it.
    {
        RunConfig c = base_cfg();
        c.moe.drop_cold_frac = 0.75f;
        PlanRequest req;
        req.pinned.push_back("drop-cold-experts");
        const Plan p = plan_run(c, phone(), model, req);
        check(p.config.moe.drop_cold_frac == 0.75f, "an armed lossy lever survives the planner");
        const Decision * d = find(p, "lossy");
        check(d && d->source == Source::Operator, "an armed lossy lever is attributed to the operator");
    }

    // ── route-ahead's gate format: the timing decides, never the machine's kind ──────
    // The int8 mirror trades bytes for arithmetic, and the two machines it was measured on answered
    // in opposite directions. So the SAME machine fixture is handed both answers below and must
    // follow each: a rule that read the platform could get at most one of them right.
    {
        RunConfig c = base_cfg();
        c.moe.route_ahead = 1;
        PlanRequest req;
        req.pinned.push_back("route-ahead");

        HardwareProfile bytes_scarce = phone();
        bytes_scarce.gate_gemv_f32_us = 475.0;
        bytes_scarce.gate_gemv_int8_us = 150.0;
        Plan p = plan_run(c, bytes_scarce, model, req);
        const Decision * d = find(p, "gate-mirror");
        check(p.config.moe.gate_mirror == GateMirror::On && d && d->source == Source::Measured,
              "gate mirror: int8 faster -> on, measured");
        check(d && d->reason.find("150 us int8 against 475 us float") != std::string::npos,
              "gate mirror: the plan quotes both timings", d ? d->reason : "none");

        HardwareProfile bytes_cheap = phone();
        bytes_cheap.gate_gemv_f32_us = 260.0;
        bytes_cheap.gate_gemv_int8_us = 380.0;
        p = plan_run(c, bytes_cheap, model, req);
        d = find(p, "gate-mirror");
        check(p.config.moe.gate_mirror == GateMirror::Off && d && d->source == Source::Measured,
              "gate mirror: float faster -> off on the same machine fixture");

        // A tie goes to the mirror: the probe ran alone, and a decode beside it only makes bytes dearer.
        HardwareProfile tie = phone();
        tie.gate_gemv_f32_us = tie.gate_gemv_int8_us = 200.0;
        p = plan_run(c, tie, model, req);
        check(p.config.moe.gate_mirror == GateMirror::On, "gate mirror: a tie goes to the mirror");

        // Unmeasured, the knob stays auto and the session times it at load; the plan says so.
        p = plan_run(c, phone(), model, req);
        d = find(p, "gate-mirror");
        check(p.config.moe.gate_mirror == GateMirror::Auto && d && d->source == Source::Unprobed,
              "gate mirror: unmeasured -> left auto, recorded as unprobed");

        // Pinned, it is the caller's even against the timing.
        RunConfig pinned = c;
        pinned.moe.gate_mirror = GateMirror::Off;
        PlanRequest preq = req;
        preq.pinned.push_back("gate-mirror");
        p = plan_run(pinned, bytes_scarce, model, preq);
        d = find(p, "gate-mirror");
        check(p.config.moe.gate_mirror == GateMirror::Off && d && d->source == Source::Operator,
              "gate mirror: a pinned value survives a timing that disagrees");

        // Without route-ahead nothing reads it: no decision, and the knob is untouched.
        p = plan_run(base_cfg(), bytes_scarce, model, PlanRequest{});
        check(p.config.moe.gate_mirror == GateMirror::Auto && !find(p, "gate-mirror"),
              "gate mirror: without route-ahead the plan neither decides nor explains it");
    }

    // ── invariant: a pinned knob is never overwritten ──────────────────────────────
    {
        RunConfig c = base_cfg();
        c.moe.dense_weights = DenseWeightsMode::Mmap;
        c.moe.cache_mb = 1700;
        c.moe.io_threads = 2;
        PlanRequest req;
        req.pinned = {"dense-weights", "cache-mb", "io-threads"};
        const Plan p = plan_run(c, phone(), model, req);
        check(p.config.moe.dense_weights == DenseWeightsMode::Mmap, "pinned dense policy survives");
        check(p.config.moe.cache_mb == 1700, "pinned cache budget survives");
        check(p.config.moe.io_threads == 2, "pinned lane count survives");
        for (const char * k : {"dense-weights", "cache-mb", "io-threads"}) {
            const Decision * d = find(p, k);
            check(d && d->source == Source::Operator, std::string("pinned knob attributed to the operator: ") + k);
        }
    }

    // ── the widest graph: its compute buffers are a row, and the width is chosen against it ──
    {
        // An unfitted placement, as on a machine with no device: the context and compute buffers
        // the first stage projected for a graph as wide as the context, and what a token of width
        // costs. Nothing here names a machine; the rule reads the buffers and the holdable figure.
        auto wide = [&](uint32_t ctx, uint64_t per_token) {
            Placement pl;
            pl.n_ctx = ctx;
            pl.raw_host_context_bytes = 256 * MiB;
            pl.raw_host_compute_bytes = (uint64_t) ctx * per_token;
            pl.compute_width = ctx;
            pl.host_compute_per_token = per_token;
            return pl;
        };
        const uint64_t per_token = 256 * KiB; // 16384 tokens wide is 4 GiB of buffers
        const HardwareProfile hw = desktop();
        const PlannerPolicy pol = PlannerPolicy::defaults();
        // The rules below weigh a device's width by its memory and by measurement; the evidence bound on
        // a device's pass (ubatch_max_device, #533) is checked on its own at the end, so it is off here.
        PlannerPolicy unbounded = pol;
        unbounded.ubatch_max_device = 0;
        const uint64_t cap =
            (uint64_t) ((double) (hw.holdable_bytes ? hw.holdable_bytes : hw.residency_budget) * pol.compute_share_max);

        // A small context fits its share whole: nothing changes and the knob keeps its default.
        const uint32_t narrow_ctx = 1024;
        const Plan fits = plan_run(base_cfg(), hw, model, wide(narrow_ctx, per_token), PlanRequest{});
        const Decision * df = find(fits, "ubatch");
        check((uint64_t) narrow_ctx * per_token <= cap, "width: the small context of this test is inside the share");
        check(fits.config.n_ubatch == 0 && df && df->source == Source::Derived,
              "width: buffers inside their share leave the graph as wide as the context");

        // A large one does not: the width is halved until its buffers fit, and no further.
        RunConfig big_ctx = base_cfg();
        big_ctx.n_ctx = 16384;
        const Plan cut = plan_run(big_ctx, hw, model, wide(16384, per_token), PlanRequest{});
        const Decision * dc = find(cut, "ubatch");
        const uint64_t w = (uint64_t) cut.config.n_ubatch;
        check(w > 0 && w < 16384 && dc && dc->source == Source::Policy, "width: a large context is computed in pieces",
              std::to_string(w));
        check(w * per_token <= cap && (w * 2 * per_token > cap || w * 2 > 16384),
              "width: the widest whose buffers fit, not a narrower one", std::to_string(w));
        check(cut.placement.raw_host_compute_bytes == w * per_token && cut.placement.compute_width == w,
              "width: the ledger is charged the buffers of the width chosen",
              std::to_string(cut.placement.raw_host_compute_bytes / MiB));
        // The same run with the graph held at full width by the caller: the buffers are charged in
        // full, and the cache is what pays for them.
        PlanRequest full_pin;
        full_pin.pinned = {"ubatch"};
        const Plan uncut = plan_run(big_ctx, hw, model, wide(16384, per_token), full_pin);
        check(cut.cache_budget_bytes > uncut.cache_budget_bytes || !uncut.config.moe.enabled,
              "width: what the buffers give back goes to the cache",
              std::to_string(cut.cache_budget_bytes / MiB) + " vs " + std::to_string(uncut.cache_budget_bytes / MiB));
        check(validate(cut.config).ok, "width: the plan is a valid config", validate(cut.config).error);

        // The floor holds even when the buffers still do not fit there.
        const Plan floor = plan_run(big_ctx, hw, model, wide(16384, 64 * MiB), PlanRequest{});
        check((uint32_t) floor.config.n_ubatch == pol.ubatch_min, "width: never narrower than the floor",
              std::to_string(floor.config.n_ubatch));

        // The floor is reached from a context that is not a power of two times it: halving 4092 stops at
        // 1023, whose half is under the floor, and the width used to stay there with its buffers past
        // their share.
        RunConfig odd_ctx = base_cfg();
        odd_ctx.n_ctx = 4092;
        const Plan odd = plan_run(odd_ctx, hw, model, wide(4092, 64 * MiB), PlanRequest{});
        check((uint32_t) odd.config.n_ubatch == pol.ubatch_min,
              "width: a context that is not a power of two times the floor still narrows to the floor",
              std::to_string(odd.config.n_ubatch));
        // And a width whose buffers fit above the floor is not taken lower than it has to be.
        const Plan odd_fit = plan_run(odd_ctx, hw, model, wide(4092, per_token), PlanRequest{});
        const uint64_t wo = odd_fit.config.n_ubatch ? (uint64_t) odd_fit.config.n_ubatch : 4092;
        check(wo * per_token <= cap && (wo == 4092 || wo * 2 * per_token > cap || wo == pol.ubatch_min),
              "width: from an odd context, the widest whose buffers fit", std::to_string(wo));

        // A slope nobody measured decides nothing.
        const Plan blind = plan_run(big_ctx, hw, model, wide(16384, 0), PlanRequest{});
        const Decision * du = find(blind, "ubatch");
        check(blind.config.n_ubatch == 0 && du && du->source == Source::Unprobed,
              "width: an unmeasured slope leaves the knob at its default and says so");

        // A width the caller set is the caller's, whatever it costs.
        RunConfig by_hand = big_ctx;
        by_hand.n_ubatch = 8192;
        PlanRequest pr;
        pr.pinned = {"ubatch"};
        Placement at_hand = wide(16384, per_token).at_width(8192);
        const Plan kept = plan_run(by_hand, hw, model, at_hand, pr);
        const Decision * dk = find(kept, "ubatch");
        check(kept.config.n_ubatch == 8192 && dk && dk->source == Source::Operator, "width: a pinned width is kept");

        // A device's buffers count where they come out of this pool, and not where it has its own.
        Placement with_dev = wide(4096, per_token / 2);
        with_dev.device_compute_bytes = 4096ull * per_token;
        with_dev.device_compute_per_token = per_token;
        const Plan shared = plan_run(base_cfg(), unified(), model, with_dev, PlanRequest{});
        HardwareProfile own = unified();
        for (ComputeDevice & d : own.devices) {
            d.memory_total = 24 * GiB;
            d.memory_free = 24 * GiB;
            d.shares_host_memory = Tri::No;
        }
        const Plan apart = plan_run(base_cfg(), own, model, with_dev, PlanRequest{});
        const uint32_t ws = shared.config.n_ubatch ? (uint32_t) shared.config.n_ubatch : 4096;
        const uint32_t wa = apart.config.n_ubatch ? (uint32_t) apart.config.n_ubatch : 4096;
        check(ws <= wa, "width: a device that shares this pool narrows the graph at least as much as one that does not",
              std::to_string(ws) + " vs " + std::to_string(wa));

        // A device with memory of its own, short of room (the fitter left layers on the host): its
        // buffers are held to their share of its memory, as the host's are of the host's. The same
        // buffers on a device the whole model fits take nothing there, and the graph stays wide.
        {
            HardwareProfile card = desktop();
            ComputeDevice & gpu = card.devices[0];
            gpu.memory_total = 12 * GiB;
            gpu.memory_free = 12 * GiB;
            gpu.shares_host_memory = Tri::No;
            const uint64_t dev_per_token = 400 * KiB; // 16384 wide: 6.25 GiB of the card, as measured on one
            Placement short_card = wide(16384, 4 * KiB);
            short_card.fitted = true;
            short_card.n_gpu_layers = (int32_t) model.n_layer - 1; // two of n_layer + 1 left on the host
            short_card.device_compute_bytes = 16384ull * dev_per_token;
            short_card.device_compute_per_token = dev_per_token;
            short_card.device_bytes = 11 * GiB;
            const Plan narrowed = plan_run(big_ctx, card, model, short_card, PlanRequest{});
            const Decision * dn = find(narrowed, "ubatch");
            const uint64_t wn = (uint64_t) narrowed.config.n_ubatch;
            const uint64_t dcap = (uint64_t) ((double) (12 * GiB) * pol.compute_share_max);
            check(wn > 0 && wn < 16384 && wn * dev_per_token <= dcap && dn && dn->source == Source::Policy &&
                      dn->reason.find("of device memory") != std::string::npos,
                  "width: a device short of room holds its buffers to their share of its memory",
                  dn ? std::to_string(wn) + ": " + dn->reason : "no decision");
            check(wn * 2 * dev_per_token > dcap || wn == pol.ubatch_min,
                  "width: the widest whose device buffers fit, not a narrower one", std::to_string(wn));

            // No layer on the card at all: the wide graph's buffers took the room of the first one. That is
            // the shortest of all, and the graph narrows the same way.
            Placement no_layers = short_card;
            no_layers.n_gpu_layers = 0;
            no_layers.device_bytes = 0;
            const Plan from_none = plan_run(big_ctx, card, model, no_layers, PlanRequest{});
            const Decision * d0 = find(from_none, "ubatch");
            const uint64_t w0 = (uint64_t) from_none.config.n_ubatch;
            check(w0 > 0 && w0 < 16384 && w0 * dev_per_token <= dcap && d0 && d0->source == Source::Policy,
                  "width: a device the wide graph left with no layer narrows it too",
                  d0 ? std::to_string(w0) + ": " + d0->reason : "no decision");

            // Every layer on the card, the experts on the host (a cache's job): the wide graph costs
            // cache, not a dense part, and that trade is not this rule's. The graph stays wide.
            Placement all_layers = short_card;
            all_layers.n_gpu_layers = (int32_t) model.n_layer + 1;
            const Plan layers_kept = plan_run(big_ctx, card, model, all_layers, PlanRequest{}, unbounded);
            check(layers_kept.config.graph_width() == 16384,
                  "width: every layer on the card keeps the widest graph, experts on the host or not",
                  std::to_string(layers_kept.config.graph_width()));

            // The whole model on the card: every layer placed, no experts left on the host.
            Placement whole = short_card;
            whole.n_gpu_layers = (int32_t) model.n_layer + 1;
            whole.host_expert_layers.clear();
            const Plan wide_kept = plan_run(big_ctx, card, model, whole, PlanRequest{}, unbounded);
            check(wide_kept.config.graph_width() == 16384,
                  "width: a device the model fits whole keeps the widest graph, and the session opens that wide",
                  std::to_string(wide_kept.config.graph_width()));
            // The same card under the default policy: the memory would take the wide graph, but a device
            // computes it, and its expert matmul is not known to run a pass past ubatch_max_device (#533).
            const Plan bounded = plan_run(big_ctx, card, model, whole, PlanRequest{});
            const Decision * db = find(bounded, "ubatch");
            check((uint32_t) bounded.config.graph_width() == pol.ubatch_max_device && db &&
                      db->source == Source::Policy && db->reason.find("#533") != std::string::npos &&
                      validate(bounded.config).ok,
                  "width: a device's graph is bounded by the widest pass its expert matmul is known to run",
                  db ? std::to_string(bounded.config.graph_width()) + ": " + db->reason : "no decision");
            check(bounded.placement.compute_width == pol.ubatch_max_device,
                  "width: the bounded width's buffers are the ones charged",
                  std::to_string(bounded.placement.compute_width));
            // Where the whole model fits, the fitter leaves llama.cpp's own "every layer", -1. It is the same
            // placement: a device computes the graph, and the bound holds. Read as "no layer", the graph
            // went as wide as the context on a card the model filled, and the context could not be made.
            Placement whole_all = whole;
            whole_all.n_gpu_layers = -1;
            const Plan bounded_all = plan_run(big_ctx, card, model, whole_all, PlanRequest{});
            check((uint32_t) bounded_all.config.graph_width() == pol.ubatch_max_device &&
                      validate(bounded_all.config).ok,
                  "width: every layer as llama.cpp's -1 is a device computing the graph, bounded the same",
                  std::to_string(bounded_all.config.graph_width()));

            // Every layer on the card and one layer's experts behind the cache at the probed width: the
            // fitter is asked at halves of it, widest first, and the first width that places the whole
            // model is taken, whatever the device's share of its memory says. Fits read from the facts,
            // as a re-fit is (AutoPlan::placement_at_width), so no fitter runs here.
            {
                RunConfig ctx16 = big_ctx;
                const uint32_t probed = pol.ubatch_max_device;
                Placement behind = whole.at_width(probed);
                behind.device_compute_per_token = 1 * KiB; // its share is the probed width itself
                behind.device_compute_bytes = (uint64_t) probed * behind.device_compute_per_token;
                behind.host_expert_layers = {model.n_layer - 1};
                AutoPlan facts;
                facts.hw = card;
                facts.model = model;
                facts.placement = behind;
                auto key_at = [&](uint32_t w) {
                    AutoPlan::FitKey k;
                    k.width = w;
                    k.n_ctx = (uint32_t) ctx16.n_ctx;
                    k.type_k = ctx16.cache_type_k;
                    k.type_v = ctx16.cache_type_v;
                    return k;
                };
                Placement fits_whole = behind.at_width(probed / 2);
                fits_whole.host_expert_layers.clear();
                facts.placement_at_width[key_at(probed / 2)] = fits_whole;
                const Plan found = replan(facts, ctx16, PlanRequest{}, model.knobs);
                const Decision * dw = find(found, "ubatch");
                check(found.config.n_ubatch == (int) (probed / 2) && dw &&
                          dw->brief.find("whole model fits") != std::string::npos,
                      "width: a fit one halving under the probed width is found, past the device's share",
                      dw ? std::to_string(found.config.n_ubatch) + ": " + dw->brief : "no decision");
                // A halving that brings no layer's experts onto the device ends the search: the wide
                // graph stands, and no narrower width is asked of the fitter.
                AutoPlan stuck = facts;
                stuck.placement_at_width.clear();
                stuck.placement_at_width[key_at(probed / 2)] = behind.at_width(probed / 2);
                const Plan kept_wide = replan(stuck, ctx16, PlanRequest{}, model.knobs);
                check(kept_wide.config.graph_width() == (int) probed && stuck.placement_at_width.size() == 1,
                      "width: a halving no closer to fitting ends the search at one fit",
                      std::to_string(kept_wide.config.graph_width()) + ", " +
                          std::to_string(stuck.placement_at_width.size()) + " fits");
            }
            // A graph already inside the bound is left as wide as the context.
            RunConfig small_ctx = big_ctx;
            small_ctx.n_ctx = 4096;
            Placement whole_small = whole.at_width(4096);
            const Plan inside = plan_run(small_ctx, card, model, whole_small, PlanRequest{});
            check(inside.config.n_ubatch == 0, "width: a graph inside the device bound stays as wide as the context",
                  std::to_string(inside.config.n_ubatch));

            // Two cards of different sizes: inside the share of both together, past it on the smaller
            // one, which reserves its own half of the buffers. Each card is held to its own memory.
            HardwareProfile two = card;
            two.devices[0].name = "big";
            two.devices[0].memory_total = 24 * GiB;
            ComputeDevice small = two.devices[0];
            small.name = "small";
            small.memory_total = 8 * GiB;
            small.memory_free = 8 * GiB;
            two.devices.push_back(small);
            Placement split = short_card;
            const uint64_t per_card = (uint64_t) (1.5 * (double) GiB); // 3 GiB together, 32 GiB of cards
            split.device_compute_bytes = 2 * per_card;
            split.device_compute_per_token = split.device_compute_bytes / 16384;
            split.projected_devices = {"big", "small"};
            split.projected_compute_bytes = {per_card, per_card};
            check((double) split.device_compute_bytes <= (double) (32 * GiB) * pol.compute_share_max,
                  "width, two cards: the fixture is inside the share of both cards together");
            const Plan by_card = plan_run(big_ctx, two, model, split, PlanRequest{});
            const uint64_t wc = (uint64_t) by_card.config.graph_width();
            check(wc > 0 && wc < 16384 &&
                      (double) by_card.placement.device_compute_of("small") <=
                          (double) (8 * GiB) * pol.compute_share_max,
                  "width, two cards: the smaller card's buffers are held to its own share",
                  std::to_string(wc) + ", small card " +
                      std::to_string(by_card.placement.device_compute_of("small") / MiB) + " MiB");

            // The width probe_and_plan asks the fitter about: each card held to its share, the
            // projected width where it already is, 0 where nothing was measured.
            const uint32_t share_w = device_share_width(short_card, card, pol);
            check(share_w > 0 && share_w < 16384 &&
                      (double) short_card.at_width(share_w).device_compute_bytes <=
                          (double) (12 * GiB) * pol.compute_share_max,
                  "device share width: the widest whose buffers fit the card's share", std::to_string(share_w));
            const uint32_t share_img = device_share_width(short_card, card, pol, 6000);
            check(share_img >= 6000 && share_img >= share_w,
                  "device share width: never narrower than the most tokens one image takes", std::to_string(share_img));
            Placement roomy = short_card;
            roomy.device_compute_per_token = 1 * KiB;
            roomy.device_compute_bytes = 16384ull * KiB;
            check(device_share_width(roomy, card, pol) == 16384,
                  "device share width: buffers already inside the share keep the projected width");
            Placement no_slope = short_card;
            no_slope.device_compute_per_token = 0;
            check(device_share_width(no_slope, card, pol) == 0, "device share width: an unmeasured slope says nothing");
            check(device_share_width(split, two, pol) == (uint32_t) by_card.config.graph_width(),
                  "device share width: the same per-card answer the width rule acts on");

            // The fitter leaves its count at "every layer" where the model fits the devices whole, and
            // the plan says so rather than "0 layers".
            Placement every = whole;
            every.n_gpu_layers = -1;
            const Plan all_on = plan_run(base_cfg(), card, model, every, PlanRequest{});
            const Decision * pd = find(all_on, "placement");
            check(pd && pd->value == "every layer on devices", "placement: the fitter's default reads as every layer",
                  pd ? pd->value : "none");

            // Every layer on the card, experts on the host, buffers past the card's share: the width is
            // decided across loads (MeasuredKnobs::width_narrow), by the requests this machine serves.
            {
                HardwareProfile no_tier = card;
                no_tier.devices[0].identity_ok = Tri::No;     // no device cache: the width alone is weighed
                no_tier.devices[0].upload_gibs = 24.0;        // what a prompt's pass gathers at
                no_tier.devices[0].wide_matmul_gibs = 1500.0; // a prompt-wide layer on the card
                no_tier.host_expert_gibs = 20.0;              // the host and the card on this model's own layer
                no_tier.host_dense_gibs = 30.0;
                no_tier.devices[0].expert_gibs = 400.0;
                no_tier.devices[0].dense_gibs = 400.0;
                Placement roomy_layers = all_layers;
                for (uint32_t il = 0; il < 8; ++il)
                    roomy_layers.host_expert_layers.push_back(il);
                const uint32_t narrow = device_share_width(roomy_layers, no_tier, pol);
                const auto plan_with = [&](const MeasuredKnobs & k) {
                    ModelProfile mm = model;
                    mm.knobs = k;
                    return plan_run(big_ctx, no_tier, mm, roomy_layers, PlanRequest{}, unbounded);
                };
                // Nothing measured, no request served: both widths are priced from the probed rates
                // over the default mix, the load serves the one priced faster and times it as it serves.
                const Plan first = plan_with(MeasuredKnobs{});
                const Decision * dw = find(first, "ubatch");
                const bool first_narrow = first.config.n_ubatch == (int) narrow;
                check(narrow > 0 && narrow < 16384 && first.config.trial.width_narrow == (int) narrow &&
                          first.config.trial.width_side == (first_narrow ? 0 : 1) && dw &&
                          dw->source == Source::Derived && dw->reason.find("the default mix") != std::string::npos &&
                          dw->reason.find("priced from the probed rates") != std::string::npos,
                      "width, nothing measured: priced on the default mix, the side served is the side timed",
                      dw ? dw->reason : "none");
                check(validate(first.config).ok, "width: a valid config", validate(first.config).error);
                // The mix decides between the same prices: a machine that only decodes takes the narrow
                // graph (more of the experts on the card, nothing to gather twice), and one whose prompts
                // are long and answers short takes whichever its passes cost less on.
                MeasuredKnobs chat_mix;
                chat_mix.mix_requests = 4000; // enough of one kind to be this machine's mix
                chat_mix.mix_gen_tokens = 500;
                const Plan chat_priced = plan_with(chat_mix);
                dw = find(chat_priced, "ubatch");
                check(chat_priced.config.n_ubatch == (int) narrow && chat_priced.config.trial.width_side == 0 && dw &&
                          dw->reason.find("requests served here") != std::string::npos,
                      "width, a machine that only decodes: the narrow graph, priced", dw ? dw->reason : "none");
                // Both decodes measured on served loads, no long prompt: the measurements decide, and the
                // load times nothing more (it still records its requests against the narrow width).
                MeasuredKnobs k = chat_mix;
                k.width_narrow = (int) narrow;
                k.wide_decode_tps = 14.2;
                k.narrow_decode_tps = 19.4;
                const Plan chat = plan_with(k);
                dw = find(chat, "ubatch");
                check(chat.config.n_ubatch == (int) narrow && chat.config.trial.width_side == -1 &&
                          chat.config.trial.width_narrow == (int) narrow && dw && dw->source == Source::Measured,
                      "width, both decodes measured, short prompts only: the narrow graph", dw ? dw->reason : "none");
                // The same decodes on a machine that prefills 9500 tokens a request, both prefills
                // measured: 500 tokens decoded and 9500 prefilled weigh for the wide graph.
                k.mix_wide_prompt_tokens = 9500;
                k.wide_prefill_tps = 610;
                k.narrow_prefill_tps = 104;
                const Plan agent = plan_with(k);
                dw = find(agent, "ubatch");
                check(agent.config.graph_width() == 16384 && agent.config.trial.width_side == -1 && dw &&
                          dw->source == Source::Measured,
                      "width, long prompts measured slower on the narrow graph: the full width wins",
                      dw ? dw->reason : "none");
                // One side measured: both prices are scaled by how far that side's ran from it, so the
                // ratio between the widths stays the price's and no load is opened to time the other.
                MeasuredKnobs one = chat_mix;
                one.width_narrow = (int) narrow;
                one.narrow_decode_tps = 19.4;
                const Plan scaled = plan_with(one);
                dw = find(scaled, "ubatch");
                check(scaled.config.n_ubatch == chat_priced.config.n_ubatch && scaled.config.trial.width_side == -1 &&
                          dw && dw->reason.find("corrected by the width measured") != std::string::npos,
                      "width, one side measured: the price corrected, the same side served, nothing timed again",
                      dw ? dw->reason : "none");
                // A handful of requests does not swing the width: they are weighed with the default mix,
                // so the plan stays where it was with nothing served. Measured on two 16 GB cards: four
                // requests read alone as 1181 prompt tokens, the next load's three short ones as 34, and
                // the graph went narrow and lost 41% of a 4.6k-token prompt's prefill.
                MeasuredKnobs few;
                few.mix_requests = 3;
                few.mix_gen_tokens = 171;
                few.mix_wide_prompt_tokens = 34;
                const Plan few_plan = plan_with(few);
                dw = find(few_plan, "ubatch");
                check(few_plan.config.n_ubatch == first.config.n_ubatch && dw &&
                          dw->reason.find("3 requests served here, weighed with the default mix") != std::string::npos,
                      "width, three short requests recorded: weighed with the default mix, the width holds",
                      dw ? dw->reason : "none");
                // One long prompt among short ones is passes at the narrow width, which their mean hides:
                // 1181 tokens a request fit one pass, a 4.6k-token prompt every fourth request does not.
                // With experts left off the card at both widths, the same mean prompt is priced a pass's
                // gather dearer at the narrow width where a quarter of the prompts are long, and the same
                // at the full width, which they fit.
                HardwareProfile slow_gather = no_tier;
                slow_gather.devices[0].upload_gibs = 0.5;
                Placement most_off = roomy_layers; // more experts off the card than the narrow graph frees
                for (uint32_t il = 8; il < 32; ++il)
                    most_off.host_expert_layers.push_back(il);
                // The seconds the plan's line gives each width's prefill: "... prefills that prompt in W s,
                // at N tokens at R tok/s and X s (...".
                const auto prefill_priced = [&](double long_tokens, double & wide_s, double & narrow_s) {
                    ModelProfile mm = model;
                    mm.knobs.mix_requests = 4000;
                    mm.knobs.mix_gen_tokens = 190;
                    mm.knobs.mix_wide_prompt_tokens = 1181;
                    mm.knobs.width_narrow = (int) narrow;
                    mm.knobs.usage_requests = 4000;
                    mm.knobs.usage_gen_tokens = 190;
                    mm.knobs.usage_long_prompt_tokens = long_tokens;
                    const Plan wp = plan_run(big_ctx, slow_gather, mm, most_off, PlanRequest{}, unbounded);
                    const Decision * x = find(wp, "ubatch");
                    wide_s = narrow_s = 0.0;
                    if (!x) return;
                    const size_t w = x->reason.find("prefills that prompt in "), n = x->reason.find(" tok/s and ", w);
                    if (w == std::string::npos || n == std::string::npos) return;
                    wide_s = std::atof(x->reason.c_str() + w + 24);
                    narrow_s = std::atof(x->reason.c_str() + n + 11);
                };
                double wide_none = 0, narrow_none = 0, wide_long = 0, narrow_long = 0;
                prefill_priced(0.0, wide_none, narrow_none);
                prefill_priced(1155.0, wide_long, narrow_long);
                check(narrow_none > 0.0 && narrow_long > narrow_none * 1.1 && wide_long == wide_none,
                      "width, the same mean prompt: long prompts are more passes at the narrow width only",
                      std::to_string(narrow_none) + " " + std::to_string(narrow_long) + " " +
                          std::to_string(wide_long));
                // A narrow width other than the one measured: the measurements do not answer it.
                MeasuredKnobs stale = k;
                stale.width_narrow = (int) narrow * 2;
                const Plan stale_plan = plan_with(stale);
                dw = find(stale_plan, "ubatch");
                check(dw && dw->source == Source::Derived, "width, another narrow width: priced afresh");
                // A pinned width is the caller's.
                PlanRequest pin_ub;
                pin_ub.pinned.push_back("ubatch");
                ModelProfile mm = model;
                const Plan pinned_ub = plan_run(big_ctx, no_tier, mm, roomy_layers, pin_ub, unbounded);
                check(pinned_ub.config.trial.width_side == -1 && pinned_ub.config.trial.width_narrow == 0,
                      "width, pinned: nothing weighed, nothing timed");

                // The margin guards the width in force: the full width until a load ran the narrow one
                // as decided, then that one. The same rates, weighed again, do not swing it.
                MeasuredKnobs cal = chat_mix;
                cal.width_narrow = (int) narrow;
                cal.wide_decode_tps = 14.2;
                cal.narrow_decode_tps = 14.5; // inside the margin
                check(plan_with(cal).config.graph_width() == 16384 && plan_with(cal).config.trial.width_side == -1,
                      "width, the narrow graph inside the margin: the full width holds");
                MeasuredKnobs held = cal;
                held.width_held = 0;
                held.narrow_decode_tps = 14.2;
                held.wide_decode_tps = 15.0; // the full width 6% ahead
                const Plan held_plan = plan_with(held);
                dw = find(held_plan, "ubatch");
                check(held_plan.config.n_ubatch == (int) narrow && dw &&
                          dw->reason.find("in force") != std::string::npos,
                      "width, the narrow graph in force, the full width inside the margin: it holds",
                      dw ? dw->reason : "none");
                held.wide_decode_tps = 16.0; // 13% ahead
                check(plan_with(held).config.graph_width() == 16384,
                      "width, the narrow graph in force, the full width past the margin: it takes over");
                // A width that failed to open here as often as a plan lets it loses; once is the
                // machine's moment, and the price still decides.
                MeasuredKnobs fails_narrow = chat_mix;
                fails_narrow.width_narrow = (int) narrow;
                fails_narrow.narrow_unviable = 1;
                check(plan_with(fails_narrow).config.n_ubatch == (int) narrow,
                      "width, the narrow graph failed to open once: still the plan's, on its price");
                fails_narrow.narrow_unviable = MeasuredKnobs::unviable_max;
                const Plan wide_kept = plan_with(fails_narrow);
                dw = find(wide_kept, "ubatch");
                check(wide_kept.config.graph_width() == 16384 && wide_kept.config.trial.width_side == -1 && dw &&
                          dw->source == Source::Measured && dw->reason.find("failed") != std::string::npos,
                      "width, the narrow graph could not be opened: the full width stands", dw ? dw->reason : "none");
                MeasuredKnobs fails_wide = fails_narrow;
                fails_wide.narrow_unviable = 0;
                fails_wide.wide_unviable = MeasuredKnobs::unviable_max;
                const Plan narrow_kept = plan_with(fails_wide);
                check(narrow_kept.config.n_ubatch == (int) narrow && narrow_kept.config.trial.width_side == -1,
                      "width, the full width could not be opened: the narrow graph stands");
                // Another narrow width: what failed against the old one answers nothing.
                fails_narrow.width_narrow = (int) narrow * 2;
                check(plan_with(fails_narrow).config.n_ubatch == (int) narrow,
                      "width, a failure at another narrow width: priced afresh");
            }

            // A slope the device side did not measure decides nothing there.
            Placement blind_dev = short_card;
            blind_dev.device_compute_per_token = 0;
            const Plan unmeasured = plan_run(big_ctx, card, model, blind_dev, PlanRequest{}, unbounded);
            check(unmeasured.config.graph_width() == 16384,
                  "width: an unmeasured device slope leaves the graph at the probed width",
                  std::to_string(unmeasured.config.graph_width()));
        }

        // at_width is a line through the projected point, clamped at zero.
        const Placement base_pl = wide(4096, per_token);
        check(base_pl.at_width(2048).raw_host_compute_bytes == 2048ull * per_token &&
                  base_pl.at_width(8192).raw_host_compute_bytes == 8192ull * per_token &&
                  base_pl.at_width(4096).raw_host_compute_bytes == base_pl.raw_host_compute_bytes,
              "width: buffers move along the measured slope, both ways");

        // A long context the probe measured at the default width (RunConfig::graph_width, capped at
        // ubatch_auto_max), at that context: the plan starts from the whole context, priced by extending
        // the probe's slope, and narrows from there.
        {
            RunConfig long_ctx = base_cfg();
            long_ctx.n_ctx = 32768;
            const uint32_t probe_w = (uint32_t) long_ctx.graph_width();
            check(probe_w == (uint32_t) RunConfig::ubatch_auto_max && probe_w < 32768,
                  "width, long context: the probe measures at the default width, under the context");
            auto probed_at_default = [&](uint64_t pt) {
                Placement pl = wide(probe_w, pt);
                pl.n_ctx = 32768;
                return pl;
            };
            // Roomy: the whole context's buffers are half the share. One pass, wider than the probe.
            const uint64_t roomy_pt = cap / 32768 / 2;
            const Plan roomy = plan_run(long_ctx, hw, model, probed_at_default(roomy_pt), PlanRequest{});
            const Decision * dr = find(roomy, "ubatch");
            check(roomy.config.graph_width() == 32768 && roomy.config.n_ubatch == 32768 && dr &&
                      dr->source == Source::Derived && dr->reason.find("priced by extending") != std::string::npos &&
                      validate(roomy.config).ok,
                  "width, long context: a roomy host gets a graph as wide as the context, wider than the probe",
                  dr ? std::to_string(roomy.config.n_ubatch) + ": " + dr->reason : "no decision");
            check(roomy.placement.compute_width == 32768 && roomy.placement.raw_host_compute_bytes == 32768 * roomy_pt,
                  "width, long context: the wider graph's extended buffers are the ones charged",
                  std::to_string(roomy.placement.raw_host_compute_bytes / MiB));
            // As on the host of #566: the whole context's buffers are past the share, the probe's width is
            // inside it. The plan narrows to the widest that fits, which is the default width here.
            const uint64_t tight_pt = cap * 3 / 4 / probe_w;
            const Plan tight = plan_run(long_ctx, hw, model, probed_at_default(tight_pt), PlanRequest{});
            const Decision * dt = find(tight, "ubatch");
            check(tight.config.graph_width() == (int) probe_w && dt && dt->source == Source::Policy &&
                      dt->reason.find("priced by extending") != std::string::npos,
                  "width, long context: whole-context buffers past the share narrow the graph",
                  dt ? std::to_string(tight.config.graph_width()) + ": " + dt->reason : "no decision");
            // Tighter still: narrower than the probe, set explicitly.
            const uint64_t tighter_pt = cap * 3 / 4 / (probe_w / 2);
            const Plan tighter = plan_run(long_ctx, hw, model, probed_at_default(tighter_pt), PlanRequest{});
            check(tighter.config.n_ubatch == (int) probe_w / 2,
                  "width, long context: buffers past the share at the probe's width narrow below it",
                  std::to_string(tighter.config.n_ubatch));
            // A device part of the buffers whose slope was not measured: a wider graph is not priced, and
            // the plan stays at the probe's width even where the host's part would take the whole context.
            Placement half_blind = probed_at_default(roomy_pt);
            half_blind.device_compute_bytes = 64 * MiB;
            half_blind.device_compute_per_token = 0;
            const Plan stays = plan_run(long_ctx, hw, model, half_blind, PlanRequest{});
            const Decision * dh = find(stays, "ubatch");
            check(stays.config.graph_width() == (int) probe_w && dh &&
                      dh->reason.find("not priced") != std::string::npos,
                  "width, long context: an unmeasured slope stays at the probe's width",
                  dh ? std::to_string(stays.config.graph_width()) + ": " + dh->reason : "no decision");
            // A width the config set but did not pin is the starting width, not the context.
            RunConfig set_w = long_ctx;
            set_w.n_ubatch = 4096;
            const Plan from_set = plan_run(set_w, hw, model, wide(4096, roomy_pt), PlanRequest{});
            check(from_set.config.graph_width() == 4096, "width, long context: a set width is not widened",
                  std::to_string(from_set.config.graph_width()));

            // A device that computes the graph: the whole context is the candidate, and the evidence
            // bound (#533) is what stops it, at no more than the width the probe placed the layers at.
            check(pol.ubatch_max_device <= (uint32_t) RunConfig::ubatch_auto_max,
                  "width: the device bound is no wider than the default width the probe measures at");
            HardwareProfile big_card = desktop();
            big_card.devices[0].memory_total = 32 * GiB;
            big_card.devices[0].memory_free = 32 * GiB;
            Placement on_card = probed_at_default(4 * KiB);
            on_card.fitted = true;
            on_card.n_gpu_layers = (int32_t) model.n_layer + 1;
            on_card.device_compute_per_token = 4 * KiB;
            on_card.device_compute_bytes = (uint64_t) probe_w * 4 * KiB;
            on_card.device_bytes = 20 * GiB;
            const Plan card_plan = plan_run(long_ctx, big_card, model, on_card, PlanRequest{});
            const Decision * dd = find(card_plan, "ubatch");
            check((uint32_t) card_plan.config.graph_width() == pol.ubatch_max_device && dd &&
                      dd->reason.find("#533") != std::string::npos && dd->reason.find("32768") != std::string::npos,
                  "width, long context: a device's graph is bounded at ubatch_max_device, not at the context",
                  dd ? std::to_string(card_plan.config.graph_width()) + ": " + dd->reason : "no decision");
            // An image cap past the device's bound does not lift it: every prompt would pass wider on the
            // device. The bound wins, and the plan says such an image is refused.
            {
                RunConfig big_images = long_ctx;
                big_images.mmproj = "projector.gguf";
                big_images.image_max_tokens = 12000;
                check(big_images.graph_width() == 12000, "width, image past the bound: the default follows the cap");
                Placement img_card = on_card;
                img_card.compute_width = 12000;
                img_card.raw_host_compute_bytes = 12000ull * 4 * KiB;
                img_card.device_compute_bytes = 12000ull * 4 * KiB;
                const Plan held = plan_run(big_images, big_card, model, img_card, PlanRequest{});
                const Decision * dh2 = find(held, "ubatch");
                check((uint32_t) held.config.graph_width() == pol.ubatch_max_device && dh2 &&
                          dh2->reason.find("#533") != std::string::npos &&
                          dh2->reason.find("image-max-tokens") != std::string::npos && validate(held.config).ok,
                      "width, image past the bound: a device's bound wins, and the plan says images past it are "
                      "refused",
                      dh2 ? std::to_string(held.config.graph_width()) + ": " + dh2->reason : "no decision");
            }

            // An image whose tokens go in one pass: the narrowing stops at the most one image takes.
            RunConfig with_images = long_ctx;
            with_images.mmproj = "projector.gguf";
            with_images.image_max_tokens = 1000;
            const Plan img_floor = plan_run(with_images, hw, model, probed_at_default(64 * MiB), PlanRequest{});
            const Decision * di = find(img_floor, "ubatch");
            check(img_floor.config.graph_width() >= 1000 && img_floor.config.graph_width() < 2000 && di &&
                      di->reason.find("an image takes") != std::string::npos,
                  "width: never narrower than the most tokens one image takes, and says why",
                  di ? std::to_string(img_floor.config.graph_width()) + ": " + di->reason : "no decision");
            const Plan no_img = plan_run(long_ctx, hw, model, probed_at_default(64 * MiB), PlanRequest{});
            check((uint32_t) no_img.config.graph_width() == pol.ubatch_min,
                  "width: without a projector the floor is ubatch_min", std::to_string(no_img.config.graph_width()));
        }
    }

    // ── composed over a first stage: the fitter placed half the layers' experts on a device ─
    {
        Placement pl;
        pl.fitted = true;
        pl.outcome = "synthetic";
        pl.n_gpu_layers = 24;
        pl.n_ctx = 4096;
        for (uint32_t il = 0; il < 24; ++il)
            pl.host_expert_layers.push_back(il);
        pl.host_resident_bytes = 4 * GiB; // the dense set the fitter left here, plus host KV/compute
        pl.device_bytes = 8 * GiB;
        const Plan p = plan_run(base_cfg(), desktop(), model, pl, PlanRequest{});
        // 4 GiB dense + 9 GiB of host-side experts does not fit the desktop's budget, the dense part
        // alone does: the host half streams.
        check(p.config.moe.enabled, "placed: streaming still on for the host half");
        check(p.config.n_gpu_layers == 24, "placed: n_gpu_layers carried into the config");
        check(p.config.n_ctx == 4096, "placed: the fitter's context is honoured");
        // The cache is capped at the HOST share of the experts, not the whole set.
        check((uint64_t) p.config.moe.cache_mb * MiB <= model.expert_bytes / 2 + MiB,
              "placed: cache capped at the host share of the experts", std::to_string(p.config.moe.cache_mb));
        const Decision * d = find(p, "placement");
        check(d && d->source == Source::Measured, "placed: the placement is recorded as measured");
        check(validate(p.config).ok, "placed: the plan is a valid config", validate(p.config).error);

        // What the fitter wrote is part of the plan, so it is part of the line that reproduces it.
        // The patterns are regexes joined by ';': quoted, or a shell would end the command there.
        Placement pinned_pl = pl;
        pinned_pl.override_patterns = {"blk\\.(0|1)\\.ffn_.*_exps", "blk\\.2\\..*"};
        const std::string placed_flags = plan_run(base_cfg(), desktop(), model, pinned_pl, PlanRequest{}).to_flags();
        check(placed_flags.find("--gpu-layers 24") != std::string::npos &&
                  placed_flags.find("--tensor-overrides 'blk\\.(0|1)\\.ffn_.*_exps;blk\\.2\\..*'") != std::string::npos,
              "placed: the reproduce line carries the fitter's tensor overrides, quoted", placed_flags);
        check(placed_flags.find("model.gguf") == std::string::npos,
              "placed: the reproduce line leaves the model to the caller", placed_flags);

        // The fitter's per-device split is part of the placement: carried as it was projected, and
        // in the line that reproduces it. Without it llama.cpp divides by free memory (#321).
        Placement split_pl = pl;
        split_pl.device_split = {{"discrete", 24}};
        const Plan sp = plan_run(base_cfg(), desktop(), model, split_pl, PlanRequest{});
        check(sp.config.device_split.size() == 1 && sp.config.device_split[0].first == "discrete" &&
                  sp.config.device_split[0].second == 24,
              "placed: the fitter's per-device split is carried into the config");
        check(sp.to_flags().find("--device-split discrete:24") != std::string::npos,
              "placed: the reproduce line carries the per-device split", sp.to_flags());
        check(validate(sp.config).ok, "placed: a split that sums to n_gpu_layers is a valid config",
              validate(sp.config).error);

        // A device that would win the prefill is not armed over placed layers: the prefill device
        // loads as the model's only device, and every placed layer would land on it (#321).
        HardwareProfile fast = desktop();
        fast.host_wide_matmul_gibs = 200.0;
        fast.wide_batch = 128;
        fast.devices[0].wide_matmul_gibs = 1500.0;
        fast.devices[0].wide_identity_ok = Tri::Yes;
        const Plan pp = plan_run(base_cfg(), fast, model, split_pl, PlanRequest{});
        const Decision * pd = find(pp, "prefill-device");
        check(!pp.config.prefill.enabled() && pd && pd->reason.find("already placed layers") != std::string::npos,
              "placed: no prefill device over layers the fitter placed", pd ? pd->reason : "no decision");
        check(validate(pp.config).ok, "placed: and the plan stays a valid config", validate(pp.config).error);

        // When the fitter's host residual FITS in RAM, the right answer is the classic offload -
        // experts resident on the host, no streaming - and the plan must say so rather than stream.
        Placement small = pl;
        small.host_resident_bytes = 1 * GiB;
        const Plan r = plan_run(base_cfg(), desktop(), model, small, PlanRequest{});
        check(r.regime == Regime::Fits && !r.config.moe.enabled,
              "placed, residual fits: experts stay resident, streaming declined (the -ot exps=CPU case)");

        Placement all_dev = pl;
        all_dev.host_expert_layers.clear();
        all_dev.n_gpu_layers = 48;
        const Plan q = plan_run(base_cfg(), desktop(), model, all_dev, PlanRequest{});
        check(!q.config.moe.enabled && q.streaming_declined, "all on devices: nothing left to stream, declined");
    }

    // ── the rationale exists and names its confidence ──────────────────────────────
    {
        const Plan p = plan_run(base_cfg(), phone(), model, PlanRequest{});
        const std::string text = p.explain();
        check(text.find("experts-stream") != std::string::npos, "explain() names the regime");
        check(text.find("[derived]") != std::string::npos, "explain() names each decision's source");
        check(find(p, "threads") && find(p, "threads")->source == Source::Unprobed,
              "a knob with no rule is recorded as unprobed rather than silently defaulted");
    }

    // ── the cost model: every verdict it encodes, as a case rather than as a comment ──
    //
    // These drive `allocate()` directly. It is a pure function over two structs, so a machine with
    // a fast accelerator and a machine that lies about one are both a fixture, and the refutations
    // this engine paid for stay checked instead of staying in a paragraph nobody runs.
    {
        // A machine with everything measured: rates for compute, refault and the expert lane.
        auto measured_machine = [&]() {
            HardwareProfile h = desktop();
            h.host_bandwidth_gibs = 100.0;
            h.storage.refault_mibs = 24.0; // the price of a page fault, two orders below sequential
            h.devices.clear();
            return h;
        };
        auto inputs = [&](uint64_t budget) {
            AllocationInputs in;
            in.budget_bytes = budget;
            in.engine_cache_min = 0;
            in.cacheable_bytes = model.expert_bytes;
            return in;
        };
        auto fast_device = [](const char * name, double gibs) {
            ComputeDevice d;
            d.name = name;
            d.memory_bandwidth_gibs = gibs;
            d.memory_total = 16 * GiB;
            d.memory_free = 15 * GiB;
            d.identity_ok = Tri::Yes;
            d.needs_repack = Tri::No;
            return d;
        };
        const PlannerPolicy pol = PlannerPolicy::defaults();

        // The read-whole groups outrank the cache: they are re-read every token while the cache
        // serves one token cycle, so seconds saved per byte of RAM is orders apart. This is the
        // measured behaviour ("pin the dense set, then give the cache the rest") arrived at by
        // arithmetic rather than written down as an order.
        {
            const Allocation a = allocate(measured_machine(), model, inputs(6 * GiB), pol);
            check(a.at(WeightGroup::Attention).lane == Lane::Resident, "read-whole groups win residency first");
            check(a.cache_bytes > 0, "the cache still gets what remains after them");
            check(a.at(WeightGroup::Embedding).resident_bytes == 0,
                  "a row-gathered table buys no residency, however large it is",
                  "it holds " + std::to_string(a.at(WeightGroup::Embedding).resident_bytes >> 20) + " MiB");
        }

        // Under the model's own token cycle a cache evicts what the same token still needs. The
        // floor is the model's arithmetic, and a budget below it buys nothing at all.
        {
            AllocationInputs in = inputs(3 * GiB);
            in.reserved_bytes = 3 * GiB - (100 * MiB); // leaves less than one token cycle
            const Allocation a = allocate(measured_machine(), model, in, pol);
            check(a.cache_bytes == 0, "a residual under the token cycle leaves the cache off",
                  std::to_string(a.cache_bytes >> 20) + " MiB");
        }

        // The dense policy copies every dense tensor, so a group read whole every token that the
        // budget had no room for is held by the run all the same, and priced as held. Priced as
        // mapped, at its refault, it made a phone's plan predict 10-44 s a token for a model that
        // decoded at 0.5 (Gemma 4 26B-A4B, its 16384 context taking the budget).
        {
            AllocationInputs in = inputs(3 * GiB);
            in.fixed_bytes = 3 * GiB - 64 * MiB; // the context leaves no room for any dense group
            uint64_t read_whole = 0;
            for (WeightGroup g : {WeightGroup::Attention, WeightGroup::DenseFfn, WeightGroup::Other})
                read_whole += model.group(g).bytes;
            in.reserved_bytes = read_whole;
            const Allocation a = allocate(measured_machine(), model, in, pol);
            const GroupPlacement & att = a.at(WeightGroup::Attention);
            check(att.lane == Lane::Resident && att.resident_bytes == model.group(WeightGroup::Attention).bytes,
                  "a read-whole group the dense policy holds is held in the plan too");
            check(att.seconds_per_token > 0.0 && att.seconds_per_token < att.seconds_worst_case,
                  "and priced at its compute, not at its refault");
            check(a.at(WeightGroup::Embedding).resident_bytes == 0,
                  "a row-gathered table stays where the ranking put it: the run leaves it mapped too");
            AllocationInputs none = in;
            none.reserved_bytes = 0;
            const Allocation mapped = allocate(measured_machine(), model, none, pol);
            check(mapped.at(WeightGroup::Attention).lane == Lane::Mmap,
                  "with nothing copied, a group with no room is still priced as mapped");
        }

        // THE refutation. A device three times the host's bandwidth is still not used while the
        // price of a graph crossing is unmeasured: dense and expert halves alternate per layer, and
        // a bandwidth ratio cannot see that cost. Measured 20 against 12 GiB/s on a phone that then
        // ran the move at 0.53x.
        {
            HardwareProfile h = measured_machine();
            h.devices.push_back(fast_device("fast", 300.0));
            const Allocation a = allocate(h, model, inputs(6 * GiB), pol);
            check(a.at(WeightGroup::Attention).device < 0, "an unpriced graph crossing forbids a device placement");
            check(a.device_applicable, "and the plan does not claim a placement it did not make");
        }

        // Priced, and worth it: the same device wins once a crossing has a number small enough.
        {
            HardwareProfile h = measured_machine();
            h.devices.push_back(fast_device("fast", 300.0));
            h.devices.back().split_seconds = 1e-7; // 96 crossings cost ~10 us against ~9 ms saved
            const PlannerPolicy & priced = pol;
            const Allocation a = allocate(h, model, inputs(6 * GiB), priced);
            check(a.at(WeightGroup::Attention).device >= 0, "a priced crossing lets a real win through");
            check(!a.device_applicable, "and it is reported as not applicable by this build");
        }

        // Correctness gates speed, and it is a fact rather than a promise: a device that does not
        // reproduce the CPU's answer is excluded before its rate is looked at.
        {
            HardwareProfile h = measured_machine();
            ComputeDevice d = fast_device("wrong", 300.0);
            d.identity_ok = Tri::No;
            h.devices.push_back(d);
            h.devices.back().split_seconds = 1e-9;
            const PlannerPolicy & priced = pol;
            const Allocation a = allocate(h, model, inputs(6 * GiB), priced);
            check(a.at(WeightGroup::Attention).device < 0, "a device that computes something else is excluded");
        }

        // A repacked layout replaces the very thing a rebind depends on, so such a device is out on
        // a property rather than on a name.
        {
            HardwareProfile h = measured_machine();
            ComputeDevice d = fast_device("repacker", 300.0);
            d.needs_repack = Tri::Yes;
            h.devices.push_back(d);
            h.devices.back().split_seconds = 1e-9;
            const PlannerPolicy & priced = pol;
            const Allocation a = allocate(h, model, inputs(6 * GiB), priced);
            check(a.at(WeightGroup::Attention).device < 0, "a device that only runs a repacked layout is excluded");
        }

        // Unified memory at equal bandwidth: nothing to win, and the plan says so instead of moving
        // work for its own sake. Measured 19 against 19 on a phone, which is not a finding.
        {
            HardwareProfile h = measured_machine();
            ComputeDevice d = fast_device("integrated", 100.0);
            d.shares_host_memory = Tri::Yes;
            h.devices.push_back(d);
            h.devices.back().split_seconds = 1e-9;
            const PlannerPolicy & priced = pol;
            const Allocation a = allocate(h, model, inputs(6 * GiB), priced);
            check(a.at(WeightGroup::Attention).device < 0, "an equal-bandwidth device wins nothing and is not used");
        }

        // A device whose memory topology was never settled must not be credited with memory of its
        // own. The error is asymmetric and the safe direction is the one taken: counting a shared
        // pool as extra capacity overcommits a machine - the accounting that took a phone down -
        // while counting separate memory as shared merely leaves it unused. This is also the case a
        // device TYPE gets wrong, since Metal reports GPU on unified-memory hardware.
        {
            HardwareProfile h = measured_machine();
            ComputeDevice d = fast_device("unsettled", 300.0);
            d.shares_host_memory = Tri::Unknown; // the probe could not run
            d.memory_total = 16 * GiB;
            h.devices.push_back(d);
            check(h.device_local_memory() == 0, "an unsettled device is not counted as capacity of its own",
                  std::to_string(h.device_local_memory() >> 20) + " MiB");
            check(!h.devices.back().has_own_memory() && h.devices.back().reads_host_memory(),
                  "and it reads as sharing the host's memory until measured");
        }

        // The crossing price is a per-device MEASUREMENT, not a policy constant: two devices on one
        // machine can differ, and a device nobody measured declines on its own rather than
        // inheriting a number from its neighbour.
        {
            HardwareProfile h = measured_machine();
            ComputeDevice slow_link = fast_device("far", 300.0);
            slow_link.split_seconds = 1e-3; // 96 crossings cost ~96 ms against ~9 ms saved
            h.devices.push_back(slow_link);
            const Allocation a = allocate(h, model, inputs(6 * GiB), pol);
            check(a.at(WeightGroup::Attention).device < 0,
                  "a measured crossing price can refuse a device that wins on bandwidth");
        }

        // An unmeasured rate makes a candidate ineligible, never cheap.
        {
            HardwareProfile h = measured_machine();
            h.storage.refault_mibs = 0.0;
            const Allocation a = allocate(h, model, inputs(6 * GiB), pol);
            check(a.at(WeightGroup::Attention).lane == Lane::Mmap,
                  "with the refault price unmeasured, residency is not bought");
        }
    }

    // ── the memory ledger: one account, two ceilings ───────────────────────────────
    // What is held and what is held reclaim-exempt are different totals, and the second is the
    // smaller wherever it exists. Sized against the first alone, a plan asks for locks the machine
    // stops granting part way - measured at a tenth of the throughput of the plan that closes.
    {
        const auto mibs_of = [](uint64_t b) { return std::to_string((unsigned long long) (b >> 20)) + " MiB"; };

        // Room for both: the dense set is pinned whole, and the cache is what can be locked after
        // it - less than what could merely be held.
        const Plan p = plan_run(base_cfg(), unified(), model, PlanRequest{});
        const Ledger & l = p.allocation.ledger;
        check(p.config.moe.dense_weights == DenseWeightsMode::Pinned,
              "ledger: the dense set fits the lock and is pinned");
        check(l.lockable_cap > 0 && l.locked <= l.lockable_cap,
              "ledger: what is locked stays under the lockable ceiling",
              mibs_of(l.locked) + " of " + mibs_of(l.lockable_cap));
        check(l.held <= l.holdable_cap, "ledger: what is held stays under the holdable ceiling",
              mibs_of(l.held) + " of " + mibs_of(l.holdable_cap));
        check(p.allocation.cache_locked_bytes == p.cache_budget_bytes && p.cache_budget_bytes > 0,
              "ledger: the whole cache is the part that can be locked");
        uint64_t rows = 0;
        for (const LedgerRow & r : l.rows)
            rows += r.bytes;
        check(rows == l.held, "ledger: the rows add up to what is held");
        check(find(p, "memory-ledger") != nullptr, "ledger: the plan states it");
        check(validate(p.config).ok, "ledger: the plan is a valid config", validate(p.config).error);

        // The same machine with nothing bounding the lock but what can be held: the cache is larger.
        // It is the lockable total, and nothing else, that made the difference above.
        HardwareProfile roomy = unified();
        roomy.lockable_bytes = ~0ull;
        roomy.lock_in_place_bytes = ~0ull;
        const Plan q = plan_run(base_cfg(), roomy, model, PlanRequest{});
        check(q.cache_budget_bytes > p.cache_budget_bytes, "ledger: the lockable total is what bounded the cache",
              mibs_of(p.cache_budget_bytes) + " against " + mibs_of(q.cache_budget_bytes));

        // A lock too small for the dense set. It is not pinned part way: it is held whole as
        // ordinary memory, the plan says by how much it missed, and the lock goes to the cache.
        HardwareProfile tight = unified();
        tight.lockable_bytes = 3 * GiB; // the dense set is 3 GiB, and the margin comes off this
        tight.lock_in_place_bytes = 3 * GiB;
        const Plan t = plan_run(base_cfg(), tight, model, PlanRequest{});
        check(t.config.moe.dense_weights == DenseWeightsMode::Anonymous,
              "ledger: a dense set that does not fit the lock whole is not pinned at all");
        check(t.allocation.pinned_shortfall_bytes > 0, "ledger: the shortfall is recorded");
        const Decision * dw = find(t, "dense-weights");
        check(dw && dw->value == "anon" && dw->reason.find("more than can still be held") != std::string::npos,
              "ledger: the dense decision says why it was not pinned");
        check(t.allocation.ledger.locked <= t.allocation.ledger.lockable_cap,
              "ledger: the cache alone stays under the lockable ceiling");
        check(t.cache_budget_bytes >= model.token_cycle_bytes, "ledger: the cache still clears the token cycle");

        // The caller's pin is the caller's authority, including over a ledger that does not close:
        // it is charged as asked, and the cache - which no longer has a cycle's worth of lock - is
        // ordinary memory bounded by what can be held.
        RunConfig forced = base_cfg();
        forced.moe.dense_weights = DenseWeightsMode::Pinned;
        PlanRequest fr;
        fr.pinned = {"dense-weights"};
        const Plan f = plan_run(forced, tight, model, fr);
        check(f.config.moe.dense_weights == DenseWeightsMode::Pinned,
              "ledger: a caller's pinned dense store is not overruled");
        check(f.allocation.cache_locked_bytes == 0 && f.cache_budget_bytes >= model.token_cycle_bytes,
              "ledger: with the lock spent, the cache is ordinary memory");

        // The plan and the run agree about the cache's lock: sized to it, the run is told to keep
        // it there; a caller's own budget is never one the run may shrink.
        check(p.config.moe.cache_pin && p.config.moe.cache_pin_fit,
              "ledger: a cache sized to the lock is fitted to it");
        check(!f.config.moe.cache_pin && !f.config.moe.cache_pin_fit,
              "ledger: a cache that cannot be locked asks for no lock");
        RunConfig own = base_cfg();
        own.moe.cache_mb = 12000;
        PlanRequest orq;
        orq.pinned = {"cache-mb"};
        const Plan o = plan_run(own, unified(), model, orq);
        const LedgerRow * oc = ledger_row(o, LedgerKind::ExpertCache);
        check(!o.config.moe.cache_pin_fit && o.config.moe.cache_mb == 12000,
              "ledger: a caller's cache budget is not fitted");
        check(oc && oc->bytes == 12000 * MiB && o.allocation.ledger.held > o.allocation.ledger.holdable_cap,
              "ledger: a caller's cache is the row, even over the ceiling");
        int n_cache_rows = 0;
        for (const LedgerRow & r : o.allocation.ledger.rows)
            if (r.kind == LedgerKind::ExpertCache) ++n_cache_rows;
        check(n_cache_rows == 1 && oc->name == "expert cache",
              "ledger: a caller's cache replaces the planned row, matched by kind, under its display name");

        // Two stores that are not one pool: no reclaim-exempt allocation, a generous lock in place.
        // The ceiling reported is the one the locked rows were charged to.
        HardwareProfile inplace = unified();
        inplace.reclaim_exempt_max = 0;
        inplace.lockable_bytes = 0;
        inplace.lock_in_place_bytes = 8 * GiB;
        const Plan ip = plan_run(base_cfg(), inplace, model, PlanRequest{});
        check(ip.allocation.ledger.locked > 0 && ip.allocation.ledger.locked <= ip.allocation.ledger.lockable_cap,
              "ledger: a lock-in-place store is the ceiling its rows are checked against",
              mibs_of(ip.allocation.ledger.locked) + " of " + mibs_of(ip.allocation.ledger.lockable_cap));

        // A machine that offers a reclaim-exempt allocation and no lock in place: the dense set is
        // pinned and the cache is bounded only by what can be held, as it always was there.
        const Plan ph = plan_run(base_cfg(), phone(), model, PlanRequest{});
        const LedgerRow * pc = ledger_row(ph, LedgerKind::ExpertCache);
        const LedgerRow * pd = ledger_row(ph, LedgerKind::Dense);
        check(pd && pd->locked && pc && !pc->locked, "ledger: two stores, and only the dense set is in the locked one");
        bool named = !ph.allocation.ledger.rows.empty();
        for (const LedgerRow & r : ph.allocation.ledger.rows)
            named = named && r.name == ledger_kind_name(r.kind);
        check(named, "ledger: every row's display name is its kind's one spelling");
        check(!ph.config.moe.cache_pin, "ledger: and no lock is asked for the cache there");
        check(ph.cache_budget_bytes > 1 * GiB, "ledger: a cache that cannot be locked is not sized to the lock",
              mibs_of(ph.cache_budget_bytes));

        // No lock at all: nothing is charged to a ceiling that does not exist.
        const Plan dk = plan_run(base_cfg(), desktop(), model, PlanRequest{});
        check(dk.allocation.ledger.locked == 0 && dk.allocation.ledger.lockable_cap == 0,
              "ledger: a machine with no lock locks nothing");

        // A denied query is not a zero grant. Try within the same process budget, while keeping
        // the full margin and leaving the requested lock out of the ledger's predicted grant.
        HardwareProfile unknown = hard_capped();
        unknown.lockable_bytes = ~0ull;
        unknown.lock_in_place_bytes = ~0ull;
        unknown.lockable_bytes_known = false;
        unknown.lock_in_place_bytes_known = false;
        unknown.reclaim_exempt_max = 8 * GiB;
        const Plan unknown_plan = plan_run(base_cfg(), unknown, model, PlanRequest{});
        const Plan zero_plan = plan_run(base_cfg(), hard_capped(), model, PlanRequest{});
        check(unknown_plan.config.moe.cache_pin && unknown_plan.config.moe.cache_pin_fit &&
                  unknown_plan.allocation.cache_lock_unverified,
              "ledger: an unknown ceiling arms a bounded runtime pin and fit attempt");
        check(unknown_plan.to_flags().find("--cache-pin-fit") != std::string::npos,
              "ledger: the unknown-ceiling reproduce line carries its runtime fitting policy");
        check(unknown_plan.cache_budget_bytes == zero_plan.cache_budget_bytes &&
                  unknown_plan.allocation.ledger.holdable_cap == zero_plan.allocation.ledger.holdable_cap,
              "ledger: an unknown lock grants no process capacity and removes no margin");
        const LedgerRow * unknown_cache = ledger_row(unknown_plan, LedgerKind::ExpertCache);
        check(unknown_cache && !unknown_cache->locked && unknown_plan.allocation.cache_locked_bytes == 0 &&
                  !unknown_plan.allocation.ledger.lockable_cap_known,
              "ledger: the unknown runtime grant is not reported as a locked cache");
        check(unknown_plan.config.moe.dense_weights == DenseWeightsMode::Anonymous,
              "ledger: an unknown total never establishes an automatic pinned dense store");
        AllocationInputs unknown_dense;
        unknown_dense.can_pin = true;
        unknown_dense.budget_bytes = 4 * GiB;
        unknown_dense.reserved_bytes = 3 * GiB;
        unknown_dense.lockable_bytes = ~0ull;
        unknown_dense.lockable_bytes_known = false;
        check(!allocate(unknown, model, unknown_dense, PlannerPolicy{}).dense_pinned,
              "ledger: the allocator itself cannot infer a dense grant from an unknown total");
        check(unknown_plan.explain().find("lockable ceiling unmeasured") != std::string::npos &&
                  unknown_plan.explain().find("runtime grant unverified") != std::string::npos,
              "ledger: text distinguishes an unmeasured ceiling from zero");
        check(!zero_plan.config.moe.cache_pin && !zero_plan.config.moe.cache_pin_fit &&
                  !zero_plan.allocation.cache_lock_unverified && zero_plan.allocation.ledger.lockable_cap_known,
              "ledger: a measured zero remains an authoritative refusal");
        HardwareProfile zero_bound = unknown;
        zero_bound.lock_in_place_bytes = 0;
        check(!plan_run(base_cfg(), zero_bound, model, PlanRequest{}).config.moe.cache_pin,
              "ledger: an independent zero bound remains authoritative even if another query was denied");

        RunConfig no_pin = base_cfg();
        no_pin.moe.cache_pin = false;
        PlanRequest no_pin_request;
        no_pin_request.pinned = {"cache-pin"};
        const Plan no_pin_plan = plan_run(no_pin, unknown, model, no_pin_request);
        check(!no_pin_plan.config.moe.cache_pin && !no_pin_plan.config.moe.cache_pin_fit &&
                  !no_pin_plan.allocation.cache_lock_unverified,
              "ledger: an explicit no-pin remains authoritative under an unknown ceiling");
        RunConfig no_fit = base_cfg();
        no_fit.moe.cache_pin_fit = false;
        PlanRequest no_fit_request;
        no_fit_request.pinned = {"cache-pin-fit"};
        check(!plan_run(no_fit, unknown, model, no_fit_request).config.moe.cache_pin_fit,
              "ledger: an explicit no-fit is not replaced by the unknown-ceiling policy");
        // A machine that can take memory back by dropping it gets an offered cache, never a locked one:
        // nothing is charged to the lock, and a zero lock does not shape the cache. The kernel takes
        // an offered page back by dropping it, a reclaim that writes nothing, so the margin - room
        // for a reclaim that does write - is not taken out of it: the cache is larger than the same
        // cache as ordinary memory, by the margin on what it no longer counts, and what the run
        // holds still closes under the ceiling.
        HardwareProfile offers = zero_bound;
        offers.discardable_memory = true;
        const Plan offered_plan = plan_run(base_cfg(), offers, model, PlanRequest{});
        const Plan no_pin_known = plan_run(no_pin, zero_bound, model, no_pin_request);
        check(offered_plan.allocation.cache_locked_bytes == 0 && !offered_plan.allocation.cache_lock_unverified &&
                  !offered_plan.config.moe.cache_pin_fit,
              "ledger: a discardable cache is never locked");
        check(offered_plan.config.moe.cache_mb > no_pin_known.config.moe.cache_mb,
              "ledger: an offered cache is outside the margin an ordinary one pays",
              std::to_string(offered_plan.config.moe.cache_mb) + " MiB offered against " +
                  std::to_string(no_pin_known.config.moe.cache_mb) + " MiB ordinary");
        check(offered_plan.allocation.ledger.held <= offered_plan.allocation.ledger.holdable_cap,
              "ledger: an offered cache still closes under what can be held",
              mibs_of(offered_plan.allocation.ledger.held) + " of " +
                  mibs_of(offered_plan.allocation.ledger.holdable_cap));
        RunConfig own_unknown = base_cfg();
        own_unknown.moe.cache_mb = 1500;
        const Plan caller_unknown = plan_run(own_unknown, unknown, model, orq);
        check(caller_unknown.config.moe.cache_mb == 1500 && !caller_unknown.config.moe.cache_pin_fit,
              "ledger: a caller's cache budget is not automatically fitted under an unknown ceiling");

        // An unread part of the ceiling cannot erase a finite bound obtained independently.
        HardwareProfile partial = unknown;
        partial.residency_budget = 8 * GiB;
        partial.lockable_bytes = 1 * GiB;
        partial.lock_in_place_bytes = 1 * GiB;
        const Plan partial_plan = plan_run(base_cfg(), partial, model, PlanRequest{});
        check(partial_plan.cache_budget_bytes >= model.token_cycle_bytes &&
                  partial_plan.cache_budget_bytes < partial.lock_in_place_bytes &&
                  partial_plan.config.moe.cache_pin_fit && partial_plan.allocation.cache_lock_unverified,
              "ledger: a partial finite ceiling still bounds an unverified runtime grant");
        partial.lockable_bytes_known = true;
        partial.lock_in_place_bytes_known = true;
        const Plan finite_plan = plan_run(base_cfg(), partial, model, PlanRequest{});
        check(finite_plan.config.moe.cache_pin_fit && !finite_plan.allocation.cache_lock_unverified &&
                  finite_plan.allocation.cache_locked_bytes == finite_plan.cache_budget_bytes &&
                  finite_plan.allocation.ledger.locked <= finite_plan.allocation.ledger.lockable_cap,
              "ledger: a measured finite ceiling retains its existing bounded-lock policy");

        // A device armed for prefill is a line, charged to both ceilings where its buffers are
        // locked: two of the model's largest expert layer, and the cache gives up exactly that.
        ModelProfile mm = model;
        mm.largest_expert_layer_bytes = 384 * MiB;
        RunConfig armed = base_cfg();
        armed.prefill.device = "accel";
        PlanRequest ar;
        ar.pinned = {"prefill-device"};
        const Plan off = plan_run(base_cfg(), unified(), mm, PlanRequest{});
        const Plan on = plan_run(armed, unified(), mm, ar);
        const LedgerRow * dev = ledger_row(on, LedgerKind::Device);
        check(dev && dev->locked && dev->bytes == 768 * MiB,
              "ledger: an armed device is charged two expert layers, locked", dev ? mibs_of(dev->bytes) : "no row");
        check(ledger_row(off, LedgerKind::Device) == nullptr, "ledger: a device nobody armed is not a line");
        check(off.cache_budget_bytes - on.cache_budget_bytes == 768 * MiB,
              "ledger: the cache gives up what the device takes",
              mibs_of(off.cache_budget_bytes) + " against " + mibs_of(on.cache_budget_bytes));

        // The context and the compute buffers are a line even when the capacity fitter's answer
        // was set aside - which on shared memory is always, and where they used to be charged nowhere.
        Placement pl;
        pl.shared_memory_placement = true;
        pl.raw_host_context_bytes = 500 * MiB;
        pl.raw_host_compute_bytes = 100 * MiB;
        const Plan fx = plan_run(base_cfg(), phone(), model, pl, PlanRequest{});
        const LedgerRow * fr_row = ledger_row(fx, LedgerKind::ContextCompute);
        check(fr_row && fr_row->bytes == 600 * MiB,
              "ledger: context and compute are charged without a fitted placement");
        check(ph.cache_budget_bytes - fx.cache_budget_bytes == 600 * MiB, "ledger: and the cache is sized after them",
              mibs_of(ph.cache_budget_bytes) + " against " + mibs_of(fx.cache_budget_bytes));

        // A chat run keeps context checkpoints, each a copy of the context's fixed part: a line of
        // their own at the count kept, the cache sized after it, and nothing on a run that is not a chat.
        Placement ck = pl;
        ck.context_fixed_bytes = 50 * MiB;
        RunConfig chat = base_cfg();
        chat.chatml = true;
        chat.ctx_checkpoints = 4;
        const Plan cx = plan_run(chat, phone(), model, ck, PlanRequest{});
        const LedgerRow * ck_row = ledger_row(cx, LedgerKind::Checkpoints);
        check(ck_row && ck_row->bytes == 200 * MiB, "ledger: a chat run charges its checkpoints",
              ck_row ? mibs_of(ck_row->bytes) : "no row");
        check(fx.cache_budget_bytes - cx.cache_budget_bytes == 200 * MiB, "ledger: and the cache gives them up",
              mibs_of(fx.cache_budget_bytes) + " against " + mibs_of(cx.cache_budget_bytes));
        check(ledger_row(plan_run(base_cfg(), phone(), model, ck, PlanRequest{}), LedgerKind::Checkpoints) == nullptr,
              "ledger: a run that is not a chat keeps no checkpoints");
    }

    // ── the prefill plan: a second placement, decided at prefill width ─────────────
    // A device that loses the one-token graph can win a wide one several times over, so the
    // prefill is decided from the wide measurement and from nothing else - and armed only when
    // the device also gave the host's answer and its memory still leaves the ledger closed.
    {
        ModelProfile mm = model;
        mm.largest_expert_layer_bytes = 384 * MiB;
        mm.largest_layer_dense_bytes = 64 * MiB;
        const uint64_t two_layers = 2 * (384 + 64) * MiB;

        // The accelerator of `unified()`, slower than the cores on one token and faster on many.
        const auto machine = [](double wide, Tri same) {
            HardwareProfile h = unified();
            h.host_bandwidth_gibs = 100.0;
            h.host_wide_matmul_gibs = 200.0;
            h.wide_batch = 128;
            h.devices[1].memory_bandwidth_gibs = 60.0; // loses the decode's graph
            h.devices[1].wide_matmul_gibs = wide;
            h.devices[1].wide_identity_ok = same;
            return h;
        };
        const auto reason = [](const Plan & p) {
            const Decision * d = find(p, "prefill-device");
            return d ? d->reason : std::string();
        };

        const Plan off = plan_run(base_cfg(), unified(), mm, PlanRequest{});
        check(!off.config.prefill.enabled() && find(off, "prefill-device") &&
                  find(off, "prefill-device")->source == Source::Unprobed,
              "prefill: a device nobody measured at prefill width is not armed, and the plan says unprobed");

        const Plan on = plan_run(base_cfg(), machine(1500.0, Tri::Yes), mm, PlanRequest{});
        const LedgerRow * row = ledger_row(on, LedgerKind::Device);
        const LedgerRow * turn = ledger_row(on, LedgerKind::DeviceSlots);
        const uint64_t stays = 2 * 64 * MiB;    // the layer's other weights, held for the session
        const uint64_t in_turn = 2 * 384 * MiB; // the expert slots, held only during a prefill
        check(on.config.prefill.device == "accel",
              "prefill: a device that wins wide and agrees is armed by its own name");
        // A device whose buffer layout cannot hold one streamed expert at a time is refused at
        // plan time instead of being armed and dropped at load (#936, #972).
        {
            HardwareProfile padded = machine(1500.0, Tri::Yes);
            padded.devices[1].addresses_one_expert = Tri::No;
            const Plan rp = plan_run(base_cfg(), padded, mm, PlanRequest{});
            const Decision * d = find(rp, "prefill-device");
            check(!rp.config.prefill.enabled() && d && d->source == Source::Measured &&
                      d->brief.find("one streamed expert") != std::string::npos &&
                      d->reason.find("one expert at a time") != std::string::npos &&
                      !ledger_row(rp, LedgerKind::Device) && !ledger_row(rp, LedgerKind::DeviceSlots),
                  "prefill: a device that cannot address one expert is refused at plan time",
                  d ? d->brief + " | " + d->reason : "no decision");
        }
        // Beside a device that did not survive its probe, the reason speaks for the one whose layout was
        // read and says of the other only that it was not measured (the report of #972).
        {
            HardwareProfile mixed = machine(1500.0, Tri::Yes);
            mixed.devices[1].addresses_one_expert = Tri::No;
            ComputeDevice broken = mixed.devices[1];
            broken.name = "accel2";
            broken.usable = Tri::No;
            broken.addresses_one_expert = Tri::Unknown;
            mixed.devices.push_back(broken);
            const Plan rp = plan_run(base_cfg(), mixed, mm, PlanRequest{});
            const Decision * d = find(rp, "prefill-device");
            check(!rp.config.prefill.enabled() && d && d->reason.find("accel's layout") != std::string::npos &&
                      d->reason.find("no other device here was measured") != std::string::npos,
                  "prefill: a layout refusal does not speak for a device that failed its probe",
                  d ? d->reason : "no decision");
        }
        // When the faster device cannot address one expert, a slower device that can is still armed.
        {
            HardwareProfile two = machine(1500.0, Tri::Yes);
            two.devices[1].addresses_one_expert = Tri::No;
            ComputeDevice second = two.devices[1];
            second.name = "accel2";
            second.wide_matmul_gibs = 800.0;
            second.addresses_one_expert = Tri::Yes;
            two.devices.push_back(second);
            const Plan rp = plan_run(base_cfg(), two, mm, PlanRequest{});
            const Decision * d = find(rp, "prefill-device");
            check(rp.config.prefill.device == "accel2" && d &&
                      d->reason.find("accel was not weighed") != std::string::npos &&
                      d->reason.find("one expert at a time") != std::string::npos,
                  "prefill: a second addressable device is armed when the faster one cannot address one expert",
                  d ? d->reason : "no decision");
        }
        // A device that only computes the prompt holds none of the model between turns: on storage
        // a live mapping slows, the release stays armed, since the cores decode (the field report's
        // crash had layers on a card of its own).
        {
            HardwareProfile slow_map = machine(1500.0, Tri::Yes);
            slow_map.storage = desktop_storage();
            const Plan pre = plan_run(base_cfg(), slow_map, mm, PlanRequest{});
            const Decision * rm = find(pre, "release-mmap");
            check(pre.config.prefill.enabled() && pre.config.moe.release_mmap && rm && rm->source == Source::Measured,
                  "prefill: a device that only computes the prompt leaves release-mmap to the storage probe");
        }
        // The prefill device computes every pass as wide as the graph: a long context that the memory
        // takes whole is held to the device's bound (#533) once the device is armed, and not otherwise.
        {
            RunConfig long_cfg = base_cfg();
            long_cfg.n_ctx = 32768;
            Placement probed;
            probed.n_ctx = 32768;
            probed.compute_width = 8192;
            probed.host_compute_per_token = 1 * KiB;
            probed.raw_host_compute_bytes = 8192ull * KiB;
            const uint32_t dev_bound = PlannerPolicy::defaults().ubatch_max_device;
            const Plan pre =
                plan_run(long_cfg, machine(1500.0, Tri::Yes), mm, probed, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dp = find(pre, "ubatch");
            check(pre.config.prefill.device == "accel" && (uint32_t) pre.config.graph_width() == dev_bound && dp &&
                      dp->reason.find("#533") != std::string::npos && validate(pre.config).ok,
                  "width, prefill device armed by the plan: the graph is held to the device's bound",
                  std::to_string(pre.config.graph_width()) + (dp ? ": " + dp->reason : std::string()));
            check(pre.placement.compute_width == dev_bound,
                  "width, prefill device armed by the plan: the bounded width's buffers are the ones charged",
                  std::to_string(pre.placement.compute_width));
            const Plan host_only =
                plan_run(long_cfg, machine(150.0, Tri::Yes), mm, probed, PlanRequest{}, PlannerPolicy::defaults());
            check(!host_only.config.prefill.enabled() && host_only.config.graph_width() == 32768,
                  "width, no prefill device: the same graph stays as wide as the context",
                  std::to_string(host_only.config.graph_width()));
            // Named by the caller: bounded from the start.
            RunConfig named_dev = long_cfg;
            named_dev.prefill.device = "accel";
            PlanRequest pin_dev;
            pin_dev.pinned.push_back("prefill-device");
            const Plan by_caller =
                plan_run(named_dev, machine(1500.0, Tri::Yes), mm, probed, pin_dev, PlannerPolicy::defaults());
            check((uint32_t) by_caller.config.graph_width() == dev_bound,
                  "width, prefill device named by the caller: the graph is held to the device's bound",
                  std::to_string(by_caller.config.graph_width()));
            // And the ledger is the bounded graph's. The plan arms the device after the ledger is
            // sized, and the bound narrows the graph then: the buffers the wide graph would have
            // taken were still charged, on the host and again as the device's own, and the cache was
            // sized under them. A device the plan arms and the same device named by the caller run
            // the same graph, so they hold the same and leave the cache the same.
            for (const uint64_t per_token : {1 * KiB, 16 * KiB, 48 * KiB}) {
                Placement steep = probed;
                steep.host_compute_per_token = per_token;
                steep.raw_host_compute_bytes = 8192ull * per_token;
                const Plan armed =
                    plan_run(long_cfg, machine(1500.0, Tri::Yes), mm, steep, PlanRequest{}, PlannerPolicy::defaults());
                if (armed.config.prefill.device != "accel" || (uint32_t) armed.config.graph_width() != dev_bound)
                    continue; // at this slope the memory already held the graph narrower: nothing to compare
                // The caller's device with the scheme the plan armed: as many slots, in turn with the cache.
                RunConfig same_scheme = named_dev;
                same_scheme.prefill.slots = armed.config.prefill.slots;
                same_scheme.prefill.slots_on_demand = armed.config.prefill.slots_on_demand;
                PlanRequest pin_scheme = pin_dev;
                pin_scheme.pinned.push_back("prefill-slots");
                pin_scheme.pinned.push_back("prefill-slots-on-demand");
                const Plan named =
                    plan_run(same_scheme, machine(1500.0, Tri::Yes), mm, steep, pin_scheme, PlannerPolicy::defaults());
                const LedgerRow * fa = ledger_row(armed, LedgerKind::ContextCompute);
                const LedgerRow * fn = ledger_row(named, LedgerKind::ContextCompute);
                const LedgerRow * da = ledger_row(armed, LedgerKind::Device);
                const LedgerRow * dn2 = ledger_row(named, LedgerKind::Device);
                const uint64_t at_bound =
                    armed.placement.raw_host_context_bytes + armed.placement.raw_host_compute_bytes;
                const std::string at = " at " + std::to_string(per_token >> 10) + " KiB a token";
                check(fa && fa->bytes == at_bound,
                      "width, prefill device armed by the plan: the ledger charges the bounded graph's buffers" + at,
                      (fa ? std::to_string(fa->bytes >> 20) : std::string("no row")) + " MiB charged, " +
                          std::to_string(at_bound >> 20) + " at the bound");
                check(fa && fn && da && dn2 && fa->bytes == fn->bytes && da->bytes == dn2->bytes &&
                          armed.cache_budget_bytes == named.cache_budget_bytes,
                      "width, prefill device armed by the plan: the same ledger as the device named by the caller" + at,
                      std::to_string(armed.cache_budget_bytes >> 20) + " MiB of cache against " +
                          std::to_string(named.cache_budget_bytes >> 20));
            }
        }
        check(on.config.prefill.best_effort, "prefill: a device the plan armed is never a condition for the load");
        // The expert slots take turns with the cache: it is idle exactly when they are busy, so
        // they are not charged to decode. What the cache gives up is only what stays.
        check(on.config.prefill.slots_on_demand, "prefill: a plan arms slots that take turns with the cache");
        check(row && row->locked && row->bytes == stays && !row->in_turn,
              "prefill: what stays for the session is a row",
              row ? std::to_string((unsigned long long) (row->bytes >> 20)) + " MiB" : "no row");
        check(turn && turn->in_turn && turn->bytes == in_turn,
              "prefill: the expert slots are a row in turn with the cache",
              turn ? std::to_string((unsigned long long) (turn->bytes >> 20)) + " MiB" : "no row");
        check(off.cache_budget_bytes - on.cache_budget_bytes == stays,
              "prefill: and the cache gives up only what stays");
        uint64_t counted = 0;
        for (const LedgerRow & r : on.allocation.ledger.rows)
            if (!r.in_turn) counted += r.bytes;
        check(counted == on.allocation.ledger.held, "prefill: a row in turn is not in what is held while decoding");
        // A caller who wants them held for the session gets the old account: the cache makes room for all of it.
        PlanRequest held_req;
        held_req.pinned = {"prefill-slots-on-demand"};
        const Plan held = plan_run(base_cfg(), machine(1500.0, Tri::Yes), mm, held_req);
        check(!held.config.prefill.slots_on_demand && ledger_row(held, LedgerKind::DeviceSlots) == nullptr &&
                  off.cache_budget_bytes - held.cache_budget_bytes == two_layers,
              "prefill: slots held for the session are charged whole, beside the cache");
        check(on.allocation.ledger.locked <= on.allocation.ledger.lockable_cap, "prefill: the ledger still closes");
        check(on.config.device_use != DeviceUse::CpuOnly, "prefill: an armed device is not taken out of the run");
        check(validate(on.config).ok, "prefill: the armed plan is a valid config", validate(on.config).error);
        check(on.to_flags().find("--prefill-device accel") != std::string::npos &&
                  on.to_flags().find("--prefill-best-effort") != std::string::npos &&
                  on.to_flags().find("--prefill-slots-on-demand") != std::string::npos,
              "prefill: the reproduce line carries it");

        // A device an earlier load of this model here did not keep - its check on the model refused it,
        // or the load never said - is not armed again; one it kept is.
        for (const int verdict : {-1, 0, 1}) {
            ModelProfile seen = mm;
            seen.knobs.set_prefill_word({"accel", verdict, verdict == 0 ? MeasuredKnobs::prefill_unconfirmed_max : 0});
            const Plan q = plan_run(base_cfg(), machine(1500.0, Tri::Yes), seen, PlanRequest{});
            const std::string why = reason(q);
            if (verdict > 0)
                check(q.config.prefill.device == "accel", "prefill: a device an earlier load kept is armed again");
            else
                check(!q.config.prefill.enabled() && why.find("not kept by an earlier load") != std::string::npos,
                      verdict < 0 ? "prefill: a device an earlier load handed back is not armed again"
                                  : "prefill: a device a load armed and never finished opening is not armed again",
                      why);
        }
        ModelProfile elsewhere = mm;
        elsewhere.knobs.set_prefill_word({"another", -1, 0});
        check(plan_run(base_cfg(), machine(1500.0, Tri::Yes), elsewhere, PlanRequest{}).config.prefill.device ==
                  "accel",
              "prefill: a verdict about another device leaves this one alone");

        const Plan wrong = plan_run(base_cfg(), machine(1500.0, Tri::No), mm, PlanRequest{});
        check(!wrong.config.prefill.enabled() && reason(wrong).find("did not reproduce") != std::string::npos,
              "prefill: a faster device with a different answer is refused on correctness");

        const Plan slow = plan_run(base_cfg(), machine(205.0, Tri::Yes), mm, PlanRequest{});
        check(!slow.config.prefill.enabled() && reason(slow).find("not a win") != std::string::npos,
              "prefill: a device inside the margin is not a second placement");

        // A device that could not be measured at that width is named with the reason, not dropped:
        // the plan reads the same whether the second device is absent or cannot run this model.
        HardwareProfile pair = machine(205.0, Tri::Yes);
        ComputeDevice other = pair.devices[1];
        other.name = "other";
        other.wide_matmul_gibs = 0.0;
        other.runs_expert_op = Tri::No;
        pair.devices.push_back(other);
        const Plan named = plan_run(base_cfg(), pair, mm, PlanRequest{});
        check(!named.config.prefill.enabled() && reason(named).find("not a win") != std::string::npos &&
                  reason(named).find("other was not weighed") != std::string::npos &&
                  reason(named).find("expert matmul") != std::string::npos,
              "prefill: a device that cannot run the model's matmul is named with the reason", reason(named));
        pair.devices.back().runs_expert_op = Tri::Unknown;
        const Plan unmeasured = plan_run(base_cfg(), pair, mm, PlanRequest{});
        check(reason(unmeasured).find("other was not weighed: it gave no measurement") != std::string::npos,
              "prefill: and one that gave no figure says so", reason(unmeasured));

        // Two slots do not fit and one does: the device is armed with one, and the plan says so.
        // The layer is sized so that the difference between the two is exactly what decides it.
        ModelProfile mid = mm;
        mid.largest_expert_layer_bytes = 4 * GiB; // the cache can yield one of these and not two
        const Plan one = plan_run(base_cfg(), machine(1500.0, Tri::Yes), mid, PlanRequest{});
        const LedgerRow * one_row = ledger_row(one, LedgerKind::DeviceSlots);
        check(one.config.prefill.device == "accel" && one.config.prefill.slots == 1,
              "prefill: where two expert slots do not fit and one does, one is used",
              std::to_string(one.config.prefill.slots) + " slot(s)");
        check(one_row && one_row->bytes == 4 * GiB, "prefill: and one layer of experts is what takes its turn");
        check(reason(one).find("one expert slot") != std::string::npos,
              "prefill: the plan says it chose the narrower scheme");
        check(one.to_flags().find("--prefill-slots 1") != std::string::npos,
              "prefill: the reproduce line carries the slot count");
        check(on.config.prefill.slots == 2 && on.to_flags().find("--prefill-slots 1") == std::string::npos,
              "prefill: two slots stay the default where they fit");
        check(validate(one.config).ok, "prefill: the one-slot plan is a valid config", validate(one.config).error);

        // A caller who fixed the count is not given the other one.
        RunConfig two = base_cfg();
        two.prefill.slots = 2;
        PlanRequest tr;
        tr.pinned = {"prefill-slots"};
        check(!plan_run(two, machine(1500.0, Tri::Yes), mid, tr).config.prefill.enabled(),
              "prefill: a caller's slot count is not traded down");

        // Too large for what is left: refused, with the figures, and the plan is the one without it.
        ModelProfile big = mm;
        big.largest_expert_layer_bytes = 7 * GiB;
        const Plan nofit = plan_run(base_cfg(), machine(1500.0, Tri::Yes), big, PlanRequest{});
        const Plan nodev = plan_run(base_cfg(), unified(), big, PlanRequest{});
        check(!nofit.config.prefill.enabled() && reason(nofit).find("refused on memory") != std::string::npos,
              "prefill: a device that does not fit is refused with the reason");
        check(nofit.cache_budget_bytes == nodev.cache_budget_bytes && ledger_row(nofit, LedgerKind::Device) == nullptr,
              "prefill: and a refusal leaves the ledger as it was");

        // A cache that is off without the device - under one token cycle, so it would return no hits -
        // is not something the device takes away. Refusing the device for it costs the prompt its
        // faster prefill and saves decode nothing: measured against the run without the device, not
        // against a cache the run never had.
        ModelProfile wide = mm;
        wide.token_cycle_bytes = 64 * GiB; // more than any cache here: the run streams uncached
        wide.group(WeightGroup::Experts).bytes_per_token = wide.token_cycle_bytes;
        const Plan uncached = plan_run(base_cfg(), unified(), wide, PlanRequest{});
        const Plan uncached_on = plan_run(base_cfg(), machine(1500.0, Tri::Yes), wide, PlanRequest{});
        check(uncached.cache_budget_bytes == 0, "prefill: (a run whose cache is off without any device)",
              std::to_string((unsigned long long) (uncached.cache_budget_bytes >> 20)) + " MiB");
        check(uncached_on.config.prefill.device == "accel",
              "prefill: a cache already off is not a reason to refuse the device", reason(uncached_on));
        check(uncached_on.allocation.ledger.held <= uncached_on.allocation.ledger.holdable_cap,
              "prefill: and the ledger still closes with it");

        // A cache that streams without the device and falls under one token cycle with it: a trade
        // between every long prompt and every decoded token, priced on this machine's own requests.
        // The token cycle is set just under the cache the run has without the device, so the device's
        // row is what takes it under.
        {
            // A platform with no lock store, as on the phone this was measured on: the cache is then
            // the only thing the device's row takes.
            const auto unlocked_hw = [](HardwareProfile h) {
                h.lockable_bytes = 0;
                h.lock_in_place_bytes = 0;
                h.anon_overflow = Overflow::Kill;
                return h;
            };
            const HardwareProfile bare = unlocked_hw(unified()), with_dev = unlocked_hw(machine(1500.0, Tri::Yes));
            ModelProfile edge = mm;
            const auto with_cycle = [&](uint64_t cycle) {
                edge.token_cycle_bytes = cycle;
                edge.group(WeightGroup::Experts).bytes_per_token = cycle;
            };
            with_cycle(plan_run(base_cfg(), bare, mm, PlanRequest{}).cache_budget_bytes - 32 * MiB);
            with_cycle(plan_run(base_cfg(), bare, edge, PlanRequest{}).cache_budget_bytes - 32 * MiB);
            const Plan cached = plan_run(base_cfg(), bare, edge, PlanRequest{});
            const auto plan_mix = [&](const MeasuredKnobs & k) {
                ModelProfile e = edge;
                e.knobs = k;
                return plan_run(base_cfg(), with_dev, e, PlanRequest{});
            };
            check(cached.cache_budget_bytes >= edge.token_cycle_bytes,
                  "prefill trade: (the cache streams without the device)",
                  std::to_string((unsigned long long) (cached.cache_budget_bytes >> 20)));

            // (c) Nothing recorded of the requests: today's decision, the cache kept, and the plan says
            // the trade is unpriced and what would price it.
            const Plan unpriced = plan_mix(MeasuredKnobs{});
            const Decision * ud = find(unpriced, "prefill-device");
            check(!unpriced.config.prefill.enabled() && unpriced.cache_budget_bytes == cached.cache_budget_bytes &&
                      ud && ud->source == Source::Derived &&
                      ud->reason.find("refused on memory") != std::string::npos &&
                      ud->reason.find("unpriced: no request of this machine is recorded") != std::string::npos,
                  "prefill trade: with no request recorded the cache is kept, and the trade is said unpriced",
                  ud ? ud->reason : "no decision");
            MeasuredKnobs no_rate;
            no_rate.mix_requests = 3;
            no_rate.mix_wide_prompt_tokens = 1054;
            no_rate.mix_gen_tokens = 40;
            const Plan no_rate_p = plan_mix(no_rate);
            check(!no_rate_p.config.prefill.enabled() && no_rate_p.to_flags() == unpriced.to_flags() &&
                      reason(no_rate_p).find("host's prefill of a long prompt is not measured") != std::string::npos,
                  "prefill trade: requests without the host's prefill rate are no price either", reason(no_rate_p));

            // (a) Long prompts, short answers: the device is armed though the cache falls under its floor,
            // and the decision gives both costs.
            MeasuredKnobs chat;
            chat.mix_requests = 3;
            chat.mix_wide_prompt_tokens = 1054;
            chat.mix_gen_tokens = 40;
            chat.host_prefill_tps = 8.6;
            const Plan traded = plan_mix(chat);
            const Decision * td = find(traded, "prefill-device");
            check(traded.config.prefill.device == "accel" && td && td->source == Source::Measured &&
                      td->reason.find("with the device") != std::string::npos &&
                      td->reason.find("without it") != std::string::npos &&
                      td->reason.find("1054 prompt tokens and 40 decoded") != std::string::npos,
                  "prefill trade: long prompts and short answers arm the device, with both costs",
                  td ? td->reason : "no decision");
            check(traded.cache_budget_bytes == 0 && traded.config.moe.enabled && traded.config.moe.cache_mb == 0,
                  "prefill trade: the cache it falls under the floor of is off, and the experts still stream",
                  std::to_string((unsigned long long) (traded.cache_budget_bytes >> 20)));
            check(validate(traded.config).ok, "prefill trade: the armed plan is a valid config",
                  validate(traded.config).error);

            // (b) Long answers from short prompts: the cache wins, priced and said so; the flags are the
            // unpriced plan's.
            MeasuredKnobs gen = chat;
            gen.mix_wide_prompt_tokens = 0;
            gen.mix_gen_tokens = 2000;
            const Plan kept = plan_mix(gen);
            const Decision * kd = find(kept, "prefill-device");
            check(!kept.config.prefill.enabled() && kd && kd->source == Source::Measured &&
                      kd->reason.find("the cache is kept") != std::string::npos &&
                      kd->reason.find("without it") != std::string::npos,
                  "prefill trade: long answers from short prompts keep the cache, priced", kd ? kd->reason : "none");
            check(kept.to_flags() == unpriced.to_flags(), "prefill trade: a kept cache and an unpriced trade are the "
                                                          "same flags");
        }

        // The same run where not even the dense set fits what may be held: the device's row would be
        // new memory on a full pool, so it is refused - and the plan says that, not that a cache
        // which was never there needs the room.
        HardwareProfile tight = machine(1500.0, Tri::Yes);
        tight.residency_budget = 2 * GiB; // under the 3 GiB dense set
        const Plan full = plan_run(base_cfg(), tight, wide, PlanRequest{});
        const Decision * full_d = find(full, "prefill-device");
        check(!full.config.prefill.enabled() && full_d && full_d->brief.find("the cache needs") == std::string::npos &&
                  full_d->brief.find("may hold") != std::string::npos,
              "prefill: on a full pool the device is refused for the memory, not for a cache",
              full_d ? full_d->brief : "no decision");

        // A machine where nothing can be locked: a phone whose platform publishes no wire limit. The
        // device is still a row of what is held, and it is not refused for a lock store the run
        // could never use.
        HardwareProfile nolock = machine(1500.0, Tri::Yes);
        nolock.lockable_bytes = 0;
        nolock.lock_in_place_bytes = 0;
        nolock.anon_overflow = Overflow::Kill;
        const Plan unlocked = plan_run(base_cfg(), nolock, mm, PlanRequest{});
        const LedgerRow * ul_row = ledger_row(unlocked, LedgerKind::Device);
        check(unlocked.config.prefill.device == "accel",
              "prefill: where nothing can be locked, the device is not refused for the lock store", reason(unlocked));
        check(ul_row && !ul_row->locked && unlocked.allocation.ledger.locked == 0,
              "prefill: and it is charged to what is held, not to a store of 0");
        check(unlocked.allocation.ledger.held <= unlocked.allocation.ledger.holdable_cap,
              "prefill: the ledger still closes on what the process may hold");

        // Something else in the run that cannot share a session with it.
        RunConfig rows = base_cfg();
        rows.moe.row_stream = true;
        const Plan conflict = plan_run(rows, machine(1500.0, Tri::Yes), mm, PlanRequest{});
        check(!conflict.config.prefill.enabled() && reason(conflict).find("not armed, because") != std::string::npos,
              "prefill: a setting it cannot coexist with declines it instead of producing an invalid config");

        // The caller's word, either way.
        PlanRequest none;
        none.pinned = {"prefill-device"};
        const Plan pinned_off = plan_run(base_cfg(), machine(1500.0, Tri::Yes), mm, none);
        check(!pinned_off.config.prefill.enabled() && find(pinned_off, "prefill-device")->source == Source::Operator,
              "prefill: a caller who set it empty is not overruled");

        // A device with memory of its own costs this pool nothing, and is refused only by its own.
        HardwareProfile disc = machine(1500.0, Tri::Yes);
        disc.devices[1].shares_host_memory = Tri::No;
        disc.devices[1].memory_total = 8 * GiB;
        disc.devices[1].memory_free = 8 * GiB;
        const Plan own = plan_run(base_cfg(), disc, mm, PlanRequest{});
        check(own.config.prefill.device == "accel" && ledger_row(own, LedgerKind::Device) == nullptr &&
                  own.cache_budget_bytes == off.cache_budget_bytes,
              "prefill: a device with its own memory is armed and charged nothing here");
        // "Its own memory" with no size is not a pool to budget against: charged to this one.
        HardwareProfile sizeless = machine(1500.0, Tri::Yes);
        sizeless.devices[1].shares_host_memory = Tri::No;
        const Plan sz = plan_run(base_cfg(), sizeless, mm, PlanRequest{});
        const LedgerRow * szr = ledger_row(sz, LedgerKind::Device);
        check(sz.config.prefill.device == "accel" && szr && szr->bytes == stays &&
                  ledger_row(sz, LedgerKind::DeviceSlots),
              "prefill: a device that claims its own memory and states no size is charged to the host");

        // The fitter's compute buffers are per device: the prefill device pays its own part, and
        // none of one projected for a device beside it (a GPU's charged to an NPU, on a phone).
        Placement projected;
        projected.device_compute_bytes = 256 * MiB;
        projected.projected_devices = {"gpu"};
        projected.projected_compute_bytes = {256 * MiB};
        const Plan beside = plan_run(base_cfg(), machine(1500.0, Tri::Yes), mm, projected, PlanRequest{});
        const LedgerRow * orow = ledger_row(beside, LedgerKind::Device);
        check(beside.config.prefill.device == "accel" && orow && orow->bytes == stays,
              "prefill: a compute buffer projected for another device is not charged to this one",
              orow ? std::to_string((unsigned long long) (orow->bytes >> 20)) + " MiB" : "no row");
        projected.projected_devices = {"accel"};
        const Plan mine = plan_run(base_cfg(), machine(1500.0, Tri::Yes), mm, projected, PlanRequest{});
        const LedgerRow * mrow = ledger_row(mine, LedgerKind::Device);
        check(mrow && mrow->bytes == stays + 256 * MiB, "prefill: and the one projected for it is",
              mrow ? std::to_string((unsigned long long) (mrow->bytes >> 20)) + " MiB" : "no row");

        disc.devices[1].memory_free = 256 * MiB;
        check(!plan_run(base_cfg(), disc, mm, PlanRequest{}).config.prefill.enabled(),
              "prefill: and refused when its own memory cannot take even one layer");
    }

    // ── a device probed where it cannot take the plan with it ──────────────────────
    // A device is a claim by a driver, and a driver can end the process that uses it. So a device
    // is asked in another process, and what comes back is its facts or the reason it has none.
    {
        // The facts survive the trip, whole.
        ComputeDevice src;
        src.name = "accel";
        src.shares_host_memory = Tri::Yes;
        src.host_buffer = Tri::Yes;
        src.host_ptr_buffers = Tri::Unknown;
        src.async_copies = Tri::No;
        src.rebindable = true;
        src.runs_expert_op = Tri::Yes;
        src.runs_expert_view = Tri::No;
        src.needs_repack = Tri::No;
        src.memory_bandwidth_gibs = 63.5;
        src.identity_ok = Tri::Yes;
        src.host_ptr_verified = Tri::No;
        src.split_seconds = 0.000125;
        src.graph_splits = 96;
        src.wide_matmul_gibs = 1502.25;
        src.wide_identity_ok = Tri::Yes;
        src.buffers_locked = Tri::Yes;
        src.upload_gibs = 24.25;
        src.upload_host_buffer_gibs = 25.5;
        src.expert_gibs = 12.5;
        src.dense_gibs = 33.25;
        src.private_memory_total = 1ull << 30;
        src.private_memory_free = 768ull << 20;
        src.buffer_max_bytes = 512ull << 20;
        src.pass_work_bytes = 300ull << 20;
        src.pass_work_half_bytes = 100ull << 20;
        src.pass_work_width = 8192;
        src.addresses_one_expert = Tri::No;
        ComputeDevice dst;
        dst.name = "accel";
        const std::string line = device_facts_to_text(src);
        check(device_facts_from_text(line, dst), "isolated: a device's facts parse back", line);
        check(dst.shares_host_memory == Tri::Yes && dst.host_ptr_buffers == Tri::Unknown &&
                  dst.async_copies == Tri::No && dst.rebindable && dst.runs_expert_op == Tri::Yes &&
                  dst.runs_expert_view == Tri::No && dst.addresses_one_expert == Tri::No &&
                  dst.needs_repack == Tri::No && dst.memory_bandwidth_gibs == 63.5 && dst.identity_ok == Tri::Yes &&
                  dst.host_ptr_verified == Tri::No && dst.split_seconds == 0.000125 && dst.graph_splits == 96 &&
                  dst.wide_matmul_gibs == 1502.25 && dst.wide_identity_ok == Tri::Yes &&
                  dst.buffers_locked == Tri::Yes && dst.upload_gibs == 24.25 && dst.upload_host_buffer_gibs == 25.5 &&
                  dst.expert_gibs == 12.5 && dst.dense_gibs == 33.25 && dst.private_memory_total == (1ull << 30) &&
                  dst.private_memory_free == (768ull << 20) && dst.buffer_max_bytes == (512ull << 20) &&
                  dst.pass_work_bytes == (300ull << 20) && dst.pass_work_half_bytes == (100ull << 20) &&
                  dst.pass_work_width == 8192,
              "isolated: and every one of them is what was sent");
        // A line cut short - a child that died while printing - is applied not at all.
        ComputeDevice untouched;
        untouched.memory_bandwidth_gibs = 7.0;
        check(!device_facts_from_text(line.substr(0, line.size() / 2), untouched) &&
                  untouched.memory_bandwidth_gibs == 7.0,
              "isolated: half a line changes nothing");
        std::string old_line = line;
        old_line.replace(old_line.find("v=8"), 3, "v=7");
        check(!device_facts_from_text(old_line, untouched), "isolated: a line of another version is not applied");
        check(!device_facts_from_text("", untouched) && !device_facts_from_text("garbage in the stream", untouched),
              "isolated: nor does noise");

        // The parent's side: one device answers, one ends its probe, the host is never asked.
        HardwareProfile h = unified();
        ComputeDevice bad;
        bad.name = "broken";
        bad.shares_host_memory = Tri::Yes;
        h.devices.push_back(bad);
        std::vector<std::string> asked;
        probe_devices_isolated(h, [&](const std::string & dev, std::string & facts, std::string & why) {
            asked.push_back(dev);
            if (dev == "broken") {
                why = "its probe ended the process that ran it (signal 11)";
                return false;
            }
            ComputeDevice m = src;
            m.addresses_one_expert = Tri::Yes;
            facts = device_facts_to_text(m);
            return true;
        });
        check(asked.size() == 2 && asked[0] == "accel" && asked[1] == "broken",
              "isolated: every device but the host is asked");
        check(h.devices[1].usable == Tri::Yes && h.devices[1].wide_matmul_gibs == 1502.25 && !h.devices[1].probe_here(),
              "isolated: a device that answered carries its facts and is left alone by the probes here");
        check(h.devices[2].usable == Tri::No && !h.devices[2].probe_here() &&
                  h.devices[2].unusable_reason.find("signal 11") != std::string::npos,
              "isolated: a device that ended its probe is marked unusable, with the reason");

        // And the plan: the broken device is kept out of the run, and the good one is still weighed.
        h.host_wide_matmul_gibs = 200.0;
        h.host_bandwidth_gibs = 100.0;
        h.wide_batch = 128;
        ModelProfile mm = model;
        mm.largest_expert_layer_bytes = 384 * MiB;
        const Plan with_good = plan_run(base_cfg(), h, mm, PlanRequest{});
        check(with_good.config.prefill.device == "accel",
              "isolated: the device that works is still armed for the prefill");
        const Decision * dv = find(with_good, "devices");
        check(dv && dv->source == Source::Measured && dv->reason.find("broken") != std::string::npos,
              "isolated: and the plan names the one that is kept out");
        HardwareProfile only_bad = unified();
        only_bad.devices[1].usable = Tri::No;
        only_bad.devices[1].unusable_reason = "its probe did not finish in 120 s and was stopped";
        only_bad.devices[1].probed_out_of_process = true;
        const Plan cpu_only = plan_run(base_cfg(), only_bad, mm, PlanRequest{});
        check(cpu_only.config.device_use == DeviceUse::CpuOnly && !cpu_only.config.prefill.enabled() &&
                  cpu_only.config.moe.enabled,
              "isolated: with nothing else to use the run is the host's, and it still streams");
        check(validate(cpu_only.config).ok, "isolated: and that plan is a valid config",
              validate(cpu_only.config).error);
        check(cpu_only.to_flags().find("--devices cpu") != std::string::npos,
              "isolated: the reproduce line carries the device choice", cpu_only.to_flags());
        // A card that works beside one that failed its probe keeps what the fitter placed on it, and
        // the run names it, so the failed one is not handed back by llama.cpp's default list (#606).
        HardwareProfile mixed = desktop();
        ComputeDevice dead;
        dead.name = "dead";
        dead.memory_total = 11 * GiB;
        dead.memory_free = 11 * GiB;
        dead.shares_host_memory = Tri::No;
        dead.usable = Tri::No;
        dead.unusable_reason = "its probe ended the process that ran it (signal 6)";
        dead.probed_out_of_process = true;
        mixed.devices.push_back(dead);
        bool dropped = false;
        check(surviving_devices(mixed, {}, &dropped) == std::vector<std::string>{"discrete"} && dropped,
              "survivors: an empty list names the devices that survived");
        check(surviving_devices(mixed, {"discrete"}, &dropped) == std::vector<std::string>{"discrete"} && !dropped,
              "survivors: a list without the failed device is left as it is");
        check(surviving_devices(desktop(), {}, &dropped).empty() && !dropped,
              "survivors: with every device alive, an empty list stays llama.cpp's default");
        HardwareProfile all_dead = mixed;
        all_dead.devices.erase(all_dead.devices.begin());
        check(surviving_devices(all_dead, {}, &dropped).empty() && dropped,
              "survivors: with none alive, nothing is named and the drop is reported");
        Placement on_good;
        on_good.fitted = true;
        on_good.n_gpu_layers = (int32_t) mm.n_layer + 1;
        on_good.device_split = {{"discrete", mm.n_layer + 1}};
        on_good.outcome = "the capacity fitter found a placement that is projected to fit";
        const Plan beside_dead = plan_run(base_cfg(), mixed, mm, on_good, PlanRequest{}, PlannerPolicy::defaults());
        const Decision * kept = find(beside_dead, "devices");
        check(beside_dead.config.n_gpu_layers == on_good.n_gpu_layers &&
                  beside_dead.config.device_use != DeviceUse::CpuOnly &&
                  beside_dead.config.device_list == std::vector<std::string>{"discrete"},
              "isolated: the card that works keeps its layers and is the run's only device");
        check(kept && kept->value == "discrete" && kept->reason.find("signal 6") != std::string::npos,
              "isolated: and the plan says which device was left out and why",
              kept ? kept->value + ": " + kept->reason : "no decision");
        check(validate(beside_dead.config).ok, "isolated: that plan is a valid config",
              validate(beside_dead.config).error);
        check(beside_dead.to_flags().find("dead") == std::string::npos,
              "isolated: the reproduce line does not name the failed device", beside_dead.to_flags());
        // The same when the host half streams: the rule is asked on that path as well.
        Placement half;
        half.fitted = true;
        half.outcome = "synthetic";
        half.n_gpu_layers = 24;
        half.n_ctx = 4096;
        for (uint32_t il = 0; il < 24; ++il)
            half.host_expert_layers.push_back(il);
        half.host_resident_bytes = 4 * GiB;
        half.device_bytes = 8 * GiB;
        half.device_split = {{"discrete", 24}};
        const Plan streamed = plan_run(base_cfg(), mixed, model, half, PlanRequest{}, PlannerPolicy::defaults());
        check(streamed.config.moe.enabled && streamed.config.n_gpu_layers == 24 &&
                  streamed.config.device_list == std::vector<std::string>{"discrete"},
              "isolated, streamed: the card that works keeps its layers and is the only device listed",
              streamed.to_flags());

        // No runner: nothing is marked, and the probes here do the asking as they always did.
        HardwareProfile plain = unified();
        probe_devices_isolated(plain, nullptr);
        check(plain.devices[1].usable == Tri::Unknown && plain.devices[1].probe_here(),
              "isolated: without a runner nothing changes");

        // Probed in this process and found unusable there (it did not open): no later probe here
        // asks it anything either, the same as a device the child found unusable.
        HardwareProfile closed = unified();
        closed.devices[1].usable = Tri::No;
        check(!closed.devices[1].probed_out_of_process && !closed.devices[1].probe_here(),
              "in process: a device that did not open is asked nothing by the probes after it");
    }

    // ── every decision says itself in one line, on every machine ───────────────────────
    // A screen leads with the brief, so a rule that adds a decision without one, or with a paragraph,
    // is a screen nobody can read. And no line, brief or reason, may cite one machine's story on every
    // other: what is true of the machine being planned is what its profile says.
    {
        HardwareProfile tight = phone();
        tight.residency_budget = 3 * GiB;
        tight.storage.refault_mibs = 24.0;
        HardwareProfile shared = unified();
        shared.host_bandwidth_gibs = 60.0;
        shared.storage.refault_mibs = 40.0;
        shared.storage.rate_spread = 2.0;
        PlanRequest pinned_cache;
        pinned_cache.pinned = {"cache-mb", "ubatch"};
        const std::pair<const char *, Plan> plans[] = {
            {"desktop", plan_run(base_cfg(), desktop(), model, PlanRequest{})},
            {"phone", plan_run(base_cfg(), phone(), model, PlanRequest{})},
            {"hard-capped", plan_run(base_cfg(), hard_capped(), model, PlanRequest{})},
            {"unified", plan_run(base_cfg(), shared, model, PlanRequest{})},
            {"tight", plan_run(base_cfg(), tight, model, PlanRequest{})},
            {"pinned", plan_run(base_cfg(), desktop(), model, pinned_cache)},
        };
        const char * anecdotes[] = {"phone", "Mac", "Windows", "Android", "11 GB machine"};
        const char * jargon[] = {"token cycle", "ledger", "capacity tier", "fitter", "holdable"};
        for (const auto & pl : plans) {
            std::string bad;
            for (const Decision & d : pl.second.decisions) {
                if (d.brief.empty() || d.brief.size() > 120) bad += " [" + d.knob + ": length]";
                for (const char * w : anecdotes)
                    if (d.brief.find(w) != std::string::npos || d.reason.find(w) != std::string::npos)
                        bad += " [" + d.knob + ": " + w + "]";
                for (const char * w : jargon)
                    if (d.brief.find(w) != std::string::npos) bad += " [" + d.knob + " brief: " + w + "]";
                if (d.knob == "cost") bad += " [an unnamed cost note]";
            }
            check(!pl.second.decisions.empty() && bad.empty(),
                  std::string(pl.first) + ": every decision has a plain one-line brief", bad);
        }
    }

    // ── the cache priced on the model's own hit curve (docs/measured-planning.md, Step 1) ──────
    {
        auto measured_machine = [&]() {
            HardwareProfile h = desktop();
            h.host_bandwidth_gibs = 100.0;
            h.storage.refault_mibs = 24.0;
            h.devices.clear();
            return h;
        };
        // A curve shaped like the archived phone traces: little under one token cycle, most of the
        // reads served by a small share of the set, the rest bought slowly.
        auto curve_model = [&](std::vector<std::pair<double, double>> shape) {
            ModelProfile m = model;
            m.hit_curve.measured = true;
            m.hit_curve.decode_tokens = 256;
            m.hit_curve.prefill_tokens = 28;
            m.hit_curve.points.push_back({0, 0.0});
            for (const auto & sh : shape)
                m.hit_curve.points.push_back({(uint64_t) ((double) m.expert_bytes * sh.first), sh.second});
            return m;
        };
        const ModelProfile steep = curve_model({{0.02, 0.0}, {0.05, 0.40}, {0.13, 0.75}, {0.25, 0.85}, {1.0, 1.0}});

        // No trace: the cache is credited the prior in token cycles (prior_hit_curve), ranked and priced
        // by the same path as a record's curve, and the plan says the figure is a prior.
        {
            const Plan p = plan_run(base_cfg(), measured_machine(), model, PlanRequest{});
            const GroupPlacement & e = p.allocation.at(WeightGroup::Experts);
            const HitCurve prior = prior_hit_curve(model.expert_bytes, model.token_cycle_bytes);
            check(p.allocation.cache_bytes == 9147777024ull,
                  "no trace: every byte the ranking leaves goes to the cache, as before the prior",
                  std::to_string(p.allocation.cache_bytes));
            const double expect = prior.hit_share(p.allocation.cache_bytes);
            check(expect > 0.473307 && std::fabs(p.allocation.cache_hit_credited - expect) < 1e-12,
                  "no trace: credited the prior at the cache's size, above the share of the set it holds",
                  std::to_string(p.allocation.cache_hit_credited) + " vs " + std::to_string(expect));
            check(p.allocation.seconds_per_token < 0.160544713,
                  "no trace: more hits credited, a cheaper token than the linear credit priced",
                  std::to_string(p.allocation.seconds_per_token));
            check(e.reason.find("[prior]") != std::string::npos && e.reason.find("token cycles") != std::string::npos,
                  "no trace: the experts' rationale says the hit rate is the prior", e.reason);
            const Decision * ch = find(p, "cache-hits");
            check(ch && ch->source == Source::Policy && ch->reason.find("no routing record") != std::string::npos,
                  "no trace: the plan says its hits are a prior until a record exists", ch ? ch->reason : "none");
            check(!model.hit_curve.credited(), "no trace: the prior is the plan's, never written into the model");

            // A trace that is not this model's is the same plan, plus the one line saying why.
            ModelProfile rejected = model;
            rejected.hit_curve.rejected = "the trace was recorded at top-6 and this run routes top-8";
            const Plan r = plan_run(base_cfg(), measured_machine(), rejected, PlanRequest{});
            std::string without;
            std::string reasons;
            for (const Decision & d : r.decisions)
                if (d.knob != "cache-hits") without += d.knob + "=" + d.value + ":" + d.reason + "|" + d.brief + "\n";
            for (const Decision & d : p.decisions)
                if (d.knob != "cache-hits") reasons += d.knob + "=" + d.value + ":" + d.reason + "|" + d.brief + "\n";
            check(without == reasons && r.allocation.cache_bytes == p.allocation.cache_bytes &&
                      r.allocation.seconds_per_token == p.allocation.seconds_per_token,
                  "a rejected trace leaves the plan as it is without one");
            const Decision * why = find(r, "cache-hits");
            check(why && why->source == Source::Policy && why->reason.find("top-6") != std::string::npos,
                  "a rejected trace says why it was not used");
        }

        // With the curve: the credit is the curve at the size chosen, and the plan says so.
        {
            const Plan p = plan_run(base_cfg(), measured_machine(), steep, PlanRequest{});
            const GroupPlacement & e = p.allocation.at(WeightGroup::Experts);
            const double expect = steep.hit_curve.hit_share(p.allocation.cache_bytes);
            check(p.allocation.cache_bytes > 0 && std::fabs(p.allocation.cache_hit_credited - expect) < 1e-12,
                  "with a curve: the credited hit rate is the curve at the cache's size",
                  std::to_string(p.allocation.cache_hit_credited) + " vs " + std::to_string(expect));
            check(e.reason.find("[measured on this model]") != std::string::npos,
                  "with a curve: the experts' rationale names its source", e.reason);
            const Decision * d = find(p, "cache-hits");
            check(d && d->source == Source::Measured && d->reason.find("256 decoded") != std::string::npos,
                  "with a curve: a measured decision states the hit rate and what it was replayed from");
            const Plan pri = plan_run(base_cfg(), measured_machine(), model, PlanRequest{});
            check(pri.allocation.cache_hit_credited != p.allocation.cache_hit_credited,
                  "with a curve: the model's own record replaces the prior");
        }

        // ── the decode's own cost, measured on an earlier load (MeasuredKnobs::decode_*) ──────────
        {
            const HardwareProfile hw = measured_machine();
            const Plan base = plan_run(base_cfg(), hw, model, PlanRequest{});
            const double compute = host_compute_seconds(hw, model);
            auto account = [](const Plan & p) {
                std::string out = p.to_flags() + "\n";
                for (const Decision & d : p.decisions)
                    out += d.knob + "=" + d.value + ":" + d.reason + "|" + d.brief + "\n";
                char nums[96];
                std::snprintf(nums, sizeof(nums), "%.17g %.17g %llu", p.allocation.seconds_per_token,
                              p.allocation.cache_hit_credited, (unsigned long long) p.allocation.cache_bytes);
                return out + nums;
            };
            ModelProfile rec = model;
            rec.knobs.hardware = "0123456789abcdef";
            rec.knobs.engine = "test";
            check(compute > 0.0 && base.config.moe.enabled && !find(base, "decode-cost"),
                  "decode cost: the fixture streams and prices its compute, and says nothing of a measurement");
            check(account(plan_run(base_cfg(), hw, rec, PlanRequest{})) == account(base),
                  "decode cost: a record that measured no decode leaves the plan byte for byte as it is");

            // A decode that computed three times what the matmul rates price: every group's compute
            // moves together, so the token's compute part triples and nothing the ranking weighs moves.
            ModelProfile slow = rec;
            slow.knobs.decode_compute_s = 3.0 * compute;
            slow.knobs.decode_threads = base.config.n_threads;
            const Plan q = plan_run(base_cfg(), hw, slow, PlanRequest{});
            const Decision * d = find(q, "decode-cost");
            check(d && d->source == Source::Measured && d->value == "compute x3.00" &&
                      d->brief.rfind("Decode priced from a load here: compute", 0) == 0 && d->brief.size() <= 120,
                  "decode cost: the measured compute is the plan's, and it says so",
                  d ? d->value + " / " + d->brief : "");
            const double grew = q.allocation.seconds_per_token - base.allocation.seconds_per_token;
            check(std::fabs(grew - 2.0 * compute) < 1e-9 * q.allocation.seconds_per_token,
                  "decode cost: the predicted token's compute part is the measured one, three times the model's",
                  std::to_string(grew) + " added against " + std::to_string(2.0 * compute));
            check(q.allocation.cache_bytes == base.allocation.cache_bytes && q.to_flags() == base.to_flags(),
                  "decode cost: a compute that scales every group alike changes no knob", q.to_flags());

            // Measured at another thread count, or under another placement: not this plan's figure.
            ModelProfile other = slow;
            other.knobs.decode_threads = base.config.n_threads + 1;
            const Plan o = plan_run(base_cfg(), hw, other, PlanRequest{});
            const Decision * od = find(o, "decode-cost");
            check(o.allocation.seconds_per_token == base.allocation.seconds_per_token && od &&
                      od->source == Source::Derived && od->value == "probed",
                  "decode cost: a figure measured at another thread count is not used, and the plan says why");
            ModelProfile placed = slow;
            placed.knobs.decode_gpu_layers = 12;
            const Plan pl = plan_run(base_cfg(), hw, placed, PlanRequest{});
            check(pl.allocation.seconds_per_token == base.allocation.seconds_per_token && find(pl, "decode-cost") &&
                      find(pl, "decode-cost")->source == Source::Derived,
                  "decode cost: a figure measured with layers on a device does not answer for a host plan");

            // Hits: the prior is scaled to what was measured at the load's budget, both ways.
            ModelProfile hits = rec;
            hits.knobs.decode_hit = 0.5 * base.allocation.cache_hit_credited;
            hits.knobs.decode_cache_mib = (double) base.allocation.cache_bytes / (double) MiB;
            const Plan h = plan_run(base_cfg(), hw, hits, PlanRequest{});
            const double expect_h =
                0.5 * prior_hit_curve(model.expert_bytes, model.token_cycle_bytes).hit_share(h.allocation.cache_bytes);
            check(h.allocation.cache_bytes > 0 && std::fabs(h.allocation.cache_hit_credited - expect_h) < 1e-9 &&
                      h.allocation.seconds_per_token > base.allocation.seconds_per_token && find(h, "decode-cost") &&
                      find(h, "decode-cost")->source == Source::Measured,
                  "decode cost: the prior moves to the hits measured at that budget",
                  std::to_string(h.allocation.cache_hit_credited) + " vs " + std::to_string(expect_h));

            // With the model's own curve: lowered toward the measurement, never raised past the replay.
            ModelProfile curved = steep;
            curved.knobs = rec.knobs;
            const Plan c0 = plan_run(base_cfg(), hw, curved, PlanRequest{});
            const double replay = steep.hit_curve.hit_share(c0.allocation.cache_bytes);
            curved.knobs.decode_cache_mib = (double) c0.allocation.cache_bytes / (double) MiB;
            curved.knobs.decode_hit = 0.8 * replay;
            const Plan c1 = plan_run(base_cfg(), hw, curved, PlanRequest{});
            check(c1.allocation.cache_bytes > 0 &&
                      std::fabs(c1.allocation.cache_hit_credited -
                                0.8 * steep.hit_curve.hit_share(c1.allocation.cache_bytes)) < 1e-9 &&
                      c1.allocation.seconds_per_token > c0.allocation.seconds_per_token,
                  "decode cost: the curve is credited at the ratio measured at the load's budget, at every size");
            curved.knobs.decode_hit = std::min(1.0, replay + 0.1);
            const Plan c2 = plan_run(base_cfg(), hw, curved, PlanRequest{});
            check(c2.allocation.cache_hit_credited == c0.allocation.cache_hit_credited &&
                      c2.allocation.seconds_per_token == c0.allocation.seconds_per_token,
                  "decode cost: hits above the replay credit nothing past it");
        }

        // The ranking walks the curve: where the cache competes with a read-whole group for the same
        // bytes, a curve that serves most reads from a small cache keeps the cache at its knee and
        // gives the rest to the group, and one that rises late takes more for the cache.
        {
            const HardwareProfile h = measured_machine();
            const PlannerPolicy pol = PlannerPolicy::defaults();
            AllocationInputs in;
            in.budget_bytes = 6 * GiB;
            in.cacheable_bytes = model.expert_bytes;
            const Allocation lin = allocate(h, model, in, pol);
            const Allocation cur = allocate(h, steep, in, pol);
            check(cur.cache_bytes >= model.token_cycle_bytes && cur.cache_bytes <= in.budget_bytes,
                  "with a curve: the cache is sized above its floor, inside the budget",
                  std::to_string(cur.cache_bytes >> 20) + " MiB");
            check(std::fabs(cur.cache_hit_credited - steep.hit_curve.hit_share(cur.cache_bytes)) < 1e-12,
                  "allocate credits the curve at the size it chose");
            check(cur.seconds_per_token <= lin.seconds_per_token + 1e-12,
                  "a curve above the linear credit never prices the token higher");

            // A curve flat above its knee: past 5% of the set the record shows nothing more served, so
            // the ranking prices the cache there; the RAM nothing else wanted is the cache's all the
            // same, since a record is a few hundred tokens and a longer answer routes past what it saw.
            // Measured: 15.7 GB at the curve's knee held 83% over 1024 tokens, 22 GB held 96%.
            const ModelProfile knee = curve_model({{0.05, 0.6}, {1.0, 0.6}});
            in.budget_bytes = 12 * GiB;
            const Allocation k = allocate(h, knee, in, pol);
            const uint64_t at_knee = (uint64_t) ((double) model.expert_bytes * 0.05);
            bool remainder = false;
            for (const AllocationNote & n : k.notes)
                remainder = remainder || n.topic == "cache-remainder";
            check(k.cache_bytes > at_knee + GiB && k.cache_bytes <= in.budget_bytes && remainder,
                  "a curve that stops rising prices the cache at its knee, and the idle rest is the cache's too",
                  std::to_string(k.cache_bytes >> 20) + " MiB against a knee at " + std::to_string(at_knee >> 20));

            // The floor still holds: a budget under one token cycle is no cache, curve or not.
            AllocationInputs tight = in;
            tight.budget_bytes = 3 * GiB;
            tight.reserved_bytes = 3 * GiB - (100 * MiB);
            check(allocate(h, steep, tight, pol).cache_bytes == 0, "with a curve: under the floor there is no cache");

            // Whatever the ranking gave the read-whole groups, the cache has only what is left: at
            // no budget do the two together hold more than the budget. Where the run's dense mode
            // reserves nothing ahead of the ranking (a mapped dense set), a ranking that had found
            // less than one token cycle left turned the cache off, and the bound then sized it from
            // the whole budget as if the lane had never been priced.
            for (const ModelProfile * mp : {&model, &steep, &knee}) {
                uint64_t worst_over = 0, worst_budget = 0, with_cache = 0, without = 0;
                for (uint64_t budget = GiB; budget <= 12 * GiB; budget += 64 * MiB) {
                    AllocationInputs mapped;
                    mapped.budget_bytes = budget;
                    mapped.cacheable_bytes = model.expert_bytes;
                    const Allocation a = allocate(h, *mp, mapped, pol);
                    uint64_t held = a.cache_bytes;
                    for (const GroupPlacement & g : a.groups)
                        if (g.group != WeightGroup::Experts && (g.lane == Lane::Resident || g.lane == Lane::Pinned))
                            held += g.resident_bytes;
                    ++(a.cache_bytes ? with_cache : without);
                    if (held > budget && held - budget > worst_over) {
                        worst_over = held - budget;
                        worst_budget = budget;
                    }
                }
                check(worst_over == 0 && with_cache > 0 && without > 0,
                      "the cache and the groups held whole never take more than the budget between them",
                      std::to_string(worst_over >> 20) + " MiB over at a budget of " +
                          std::to_string(worst_budget >> 20) + " MiB; " + std::to_string(with_cache) +
                          " budgets with a cache, " + std::to_string(without) + " without");
            }

            // A locked or offered cache raises the holdable ceiling past the budget, and that raise is
            // the cache's: where the ranking had turned the cache off, the raise can still lift it
            // past one token cycle. The plan then holds a cache and must not also say it is off; it
            // says what the cache is instead.
            for (const bool locked : {true, false}) {
                int lifted = 0, contradictions = 0;
                for (uint64_t budget = GiB; budget <= 12 * GiB; budget += 64 * MiB) {
                    AllocationInputs raise;
                    raise.budget_bytes = budget;
                    raise.cacheable_bytes = model.expert_bytes;
                    raise.holdable_bytes = budget + 2 * model.token_cycle_bytes;
                    raise.cache_lock = locked;
                    raise.lock_in_place_bytes = locked ? raise.holdable_bytes : 0;
                    raise.cache_offered = !locked;
                    const Allocation a = allocate(h, steep, raise, pol);
                    bool off = false, raised = false;
                    for (const AllocationNote & n : a.notes) {
                        off = off || n.topic == "cache-off";
                        raised = raised || n.topic == "cache-raised";
                    }
                    if (a.cache_bytes > 0 && off) ++contradictions;
                    if (a.cache_bytes > 0 && raised) ++lifted;
                    if (raised && a.cache_bytes == 0) ++contradictions;
                }
                check(contradictions == 0 && lifted > 0,
                      std::string(locked ? "a locked" : "an offered") +
                          " cache: a plan that holds a cache never says it is off, and says what the raise gave it",
                      std::to_string(contradictions) + " contradictions, " + std::to_string(lifted) +
                          " budgets where the raise lifted a cache the ranking had turned off");
            }

            // The host's share: where the first stage placed half the layers' experts on a device, a
            // host cache of C is read as a whole-set cache of 2C.
            AllocationInputs half = in;
            half.budget_bytes = 6 * GiB;
            half.cacheable_bytes = model.expert_bytes / 2;
            const Allocation hh = allocate(h, steep, half, pol);
            check(hh.cache_bytes > 0 &&
                      std::fabs(hh.cache_hit_credited - steep.hit_curve.hit_share(2 * hh.cache_bytes)) < 1e-6,
                  "a cache for the host's half is credited at the whole-set size it stands for");
        }
    }

    // ── lossless knobs measured on the first answer (docs/measured-planning.md, Step 2) ──────────
    {
        // Ten cores in two classes, a sweep that picked 8, nothing placed on a device.
        HardwareProfile het = desktop();
        het.devices.clear();
        het.n_cores = 10;
        het.core_classes = {4, 6};
        het.best_threads = 8;
        PlanRequest on;
        on.measure_knobs = true;

        // Off, nothing stored: the plan arms no measurement and says what it always said.
        {
            const Plan p = plan_run(base_cfg(), het, model, PlanRequest{});
            check(!p.config.trial.enabled(), "knobs off: no trial is armed");
            check(!find(p, "trial-threads"), "knobs off: no trial decision");
            check(p.to_flags().find("trial") == std::string::npos, "knobs off: the command line names no trial",
                  p.to_flags());
            const Decision * ov = find(p, "overlap");
            check(ov && ov->source == Source::Unprobed && ov->value == "off" &&
                      ov->brief == "Off: it changes no output, but its gain here is unmeasured." &&
                      ov->reason.find("pass --overlap") != std::string::npos,
                  "knobs off: overlap is named and not armed, word for word as before", ov ? ov->reason : "none");
            const Decision * th = find(p, "threads");
            check(p.config.n_threads == 8 && p.config.n_threads_batch == 0 && th && th->source == Source::Measured &&
                      th->reason.find("swept over") != std::string::npos,
                  "knobs off: the sweep's count, as before");
        }

        // On, nothing stored: the first answer measures the counts nearest the incumbent and overlap.
        const Plan armed = plan_run(base_cfg(), het, model, on);
        {
            check(armed.config.trial.threads == std::vector<int>({10, 4}),
                  "knobs on: the class boundaries nearest the incumbent are tried, nearest first",
                  armed.config.trial.threads.size() == 2 ? std::to_string(armed.config.trial.threads[0]) + "," +
                                                               std::to_string(armed.config.trial.threads[1])
                                                         : "size " + std::to_string(armed.config.trial.threads.size()));
            check(armed.config.n_threads == 8 && !armed.config.moe.overlap, "knobs on: the incumbents are unchanged");
            check(armed.config.trial.overlap, "knobs on: overlap is measured too");
            check(validate(armed.config).ok, "knobs on: the armed plan is a valid config",
                  validate(armed.config).error);
            const Decision * t = find(armed, "trial-threads");
            check(t && t->value == "10,4" && t->source == Source::Policy,
                  "knobs on: the trial is a decision of its own");
            const Decision * ov = find(armed, "overlap");
            check(ov && ov->source == Source::Unprobed && ov->brief.find("until the first answer") != std::string::npos,
                  "knobs on: overlap waits for the first answer");
            check(armed.to_flags().find("--trial-threads 10,4") != std::string::npos &&
                      armed.to_flags().find("--trial-overlap") != std::string::npos,
                  "knobs on: the trial is part of the command line that reproduces the plan", armed.to_flags());
        }

        // Cores that are alike: one thread per physical core is a count worth timing, from the topology
        // the probe read (threads_per_core); unread, half the CPUs is the guess, as before.
        {
            HardwareProfile even = het;
            even.n_cores = 32;
            even.core_classes = {32};
            even.best_threads = 24;
            const auto tried = [&](uint32_t per_core) {
                HardwareProfile h = even;
                h.threads_per_core = per_core;
                return plan_run(base_cfg(), h, model, on).config.trial.threads;
            };
            const auto has = [](const std::vector<int> & v, int n) {
                return std::find(v.begin(), v.end(), n) != v.end();
            };
            const std::vector<int> unread = tried(0), smt4 = tried(4), none = tried(1);
            check(has(unread, 16) && has(smt4, 8) && !has(smt4, 16) && !has(none, 16) && !has(none, 8),
                  "threads per core: a thread per physical core is tried, from the topology where it was read");
        }

        // The sweep's own rungs: a count above the incumbent that it measured short of the margin is
        // answered and not tried again under a decode; a count below it is still tried, and a count
        // the sweep never asked is tried as before.
        {
            HardwareProfile swept = het;
            swept.thread_rates = {{1, 20.0}, {2, 38.0}, {4, 70.0}, {8, 100.0}, {10, 104.0}};
            const Plan p = plan_run(base_cfg(), swept, model, on);
            check(p.config.trial.threads == std::vector<int>({4}),
                  "sweep answered: 10 (4% over 8, alone) is not tried; 4, below the incumbent, is",
                  std::to_string(p.config.trial.threads.size()));
            const Decision * t = find(p, "trial-threads");
            check(t && t->value == "4" && t->reason.find("10 is not tried") != std::string::npos,
                  "sweep answered: the trial's note says which count it skips and why", t ? t->reason : "none");

            // Past the margin alone, the sweep did not answer it: a decode decides.
            swept.thread_rates.back().gibs = 115.0;
            const Plan q = plan_run(base_cfg(), swept, model, on);
            check(q.config.trial.threads == std::vector<int>({10, 4}),
                  "sweep answered: a count the sweep measured past the margin is still tried");

            // Nothing left to try: the plan says the sweep answered, and arms no thread trial.
            HardwareProfile alike = desktop();
            alike.devices.clear();
            alike.n_cores = 8;
            alike.core_classes = {8};
            alike.best_threads = 4;
            alike.thread_rates = {{1, 20.0}, {2, 38.0}, {4, 70.0}, {8, 60.0}};
            const Plan r = plan_run(base_cfg(), alike, model, on);
            const Decision * n = find(r, "trial-threads");
            check(r.config.trial.threads.empty() && n && n->value == "none" && n->source == Source::Measured,
                  "sweep answered: with every candidate answered no thread trial is armed, and the plan says so",
                  n ? n->value : "none");
        }

        // A stored verdict: applied, stated as measured on this model, and nothing is measured again.
        ModelProfile measured = model;
        measured.knobs.hardware = "0123456789abcdef";
        measured.knobs.engine = "test";
        measured.knobs.threads = 4;
        measured.knobs.threads_tried = {8, 10, 4};
        measured.knobs.threads_gain = 1.15;
        measured.knobs.overlap = 1;
        measured.knobs.overlap_incumbent = 0;
        measured.knobs.overlap_gain = 1.12;
        measured.knobs.rounds = 3;
        {
            const Plan p = plan_run(base_cfg(), het, measured, on);
            check(p.config.n_threads == 4, "stored: the measured count is the plan's");
            check(p.config.n_threads_batch == 8, "stored: prefill keeps the count it would have had",
                  std::to_string(p.config.n_threads_batch));
            check(p.config.moe.overlap, "stored: overlap as measured");
            check(!p.config.trial.enabled(), "stored: nothing is measured again");
            const Decision * th = find(p, "threads");
            check(th && th->source == Source::Measured && th->reason.rfind("measured on this model", 0) == 0 &&
                      th->reason.find("+15%") != std::string::npos &&
                      th->reason.find("prefill keeps 8") != std::string::npos,
                  "stored: the count says it was measured on this model, and by how much", th ? th->reason : "none");
            const Decision * ov = find(p, "overlap");
            check(ov && ov->source == Source::Measured && ov->value == "on" &&
                      ov->reason.rfind("measured on this model", 0) == 0 &&
                      ov->reason.find("+12%") != std::string::npos,
                  "stored: overlap says it was measured on this model", ov ? ov->reason : "none");
            check(validate(p.config).ok, "stored: a valid config", validate(p.config).error);
            // The same verdict with the feature off is applied all the same: it is a fact, not a trial.
            const Plan q = plan_run(base_cfg(), het, measured, PlanRequest{});
            check(q.config.n_threads == 4 && q.config.moe.overlap && !q.config.trial.enabled(),
                  "stored, knobs off: the verdict still applies");
        }
        {
            // A verdict that held: the incumbent stays, and the plan says the other was inside the margin.
            ModelProfile held = measured;
            held.knobs.threads = 8;
            held.knobs.threads_gain = 1.04;
            held.knobs.overlap = 0;
            held.knobs.overlap_gain = 0.97;
            const Plan p = plan_run(base_cfg(), het, held, on);
            const Decision * th = find(p, "threads");
            const Decision * ov = find(p, "overlap");
            check(p.config.n_threads == 8 && p.config.n_threads_batch == 0 && !p.config.moe.overlap && th &&
                      th->reason.find("inside the 10% margin, so 8 held") != std::string::npos && ov &&
                      ov->source == Source::Measured && ov->reason.find("so off held") != std::string::npos,
                  "stored, held: the incumbents stay, measured",
                  (th ? th->reason : "") + " / " + (ov ? ov->reason : ""));
        }
        {
            // Only the count was measured (overlap could not be switched then): the trial measures overlap alone.
            ModelProfile half = measured;
            half.knobs.overlap = -1;
            half.knobs.overlap_incumbent = -1;
            const Plan p = plan_run(base_cfg(), het, half, on);
            check(p.config.n_threads == 4 && p.config.trial.threads.empty() && p.config.trial.overlap,
                  "stored count only: overlap alone is measured");
        }
        {
            // Pinned knobs are the caller's: neither a verdict nor a trial touches them.
            RunConfig b = base_cfg();
            b.n_threads = 6;
            b.moe.enabled = true;
            PlanRequest pinned = on;
            pinned.pinned = {"threads", "overlap"};
            const Plan p = plan_run(b, het, measured, pinned);
            check(p.config.n_threads == 6 && !p.config.moe.overlap && !p.config.trial.enabled(),
                  "pinned: the caller's count and overlap stand, nothing measured");
        }
        {
            // With layers on a device overlap changes how the context offloads, fixed at creation: the trial
            // cannot switch it, so it is neither measured nor taken from a verdict measured without them.
            Placement pl;
            pl.fitted = true;
            pl.outcome = "synthetic";
            pl.n_gpu_layers = 24;
            pl.n_ctx = 4096;
            for (uint32_t il = 0; il < 24; ++il)
                pl.host_expert_layers.push_back(il);
            pl.host_resident_bytes = 4 * GiB;
            pl.device_bytes = 8 * GiB;
            HardwareProfile dev = het;
            dev.devices = desktop().devices;
            const Plan p = plan_run(base_cfg(), dev, measured, pl, on);
            check(p.config.n_gpu_layers == 24 && !p.config.moe.overlap && !p.config.trial.overlap,
                  "layers on a device: overlap is not armed from a verdict nor measured");
            check(validate(p.config).ok, "layers on a device: a valid config", validate(p.config).error);

            // A front-end's default overlap with layers on a device and no cache there: it would take the
            // offload of the host's weights in a prompt's wide matmuls away (offloads_wide_matmuls), so the
            // plan turns it off and says why. Measured 2.1x to 4.5x of the prefill on a discrete GPU (#645).
            pl.device_split = {{"discrete", 24}};
            RunConfig srv = base_cfg();
            srv.moe.overlap = true;
            const Plan d = plan_run(srv, dev, model, pl, PlanRequest{});
            const Decision * od = find(d, "overlap");
            check(d.config.n_gpu_layers == 24 && d.config.moe.device_cache_mb == 0 && !d.config.moe.overlap &&
                      offloads_wide_matmuls(d.config),
                  "layers on a device, a front-end's default overlap: off, and the prompts' wide matmuls offload");
            check(od && od->value == "off" && od->source == Source::Derived &&
                      od->brief == "Off: with layers on discrete, overlap keeps prompts on the host." &&
                      od->reason.find("pass --overlap") == std::string::npos &&
                      od->reason.find("Pass --overlap to keep it") != std::string::npos,
                  "layers on a device, a front-end's default overlap: the plan says why", od ? od->reason : "none");
            check(validate(d.config).ok, "layers on a device, default overlap off: a valid config",
                  validate(d.config).error);

            // The caller who pinned it keeps it, and the plan line says what it costs them.
            PlanRequest pin;
            pin.pinned = {"overlap"};
            HardwareProfile wide = dev;
            wide.host_wide_matmul_gibs = 20.0;
            wide.devices[0].wide_matmul_gibs = 64.0;
            const Plan k = plan_run(srv, wide, model, pl, pin);
            const Decision * kd = find(k, "overlap");
            check(k.config.n_gpu_layers == 24 && k.config.moe.overlap && !offloads_wide_matmuls(k.config),
                  "layers on a device, overlap pinned: kept, and the prompts stay on the cores");
            check(kd && kd->value == "on" && kd->source == Source::Operator &&
                      kd->brief == "On, as you set it: prompts run on the host's cores, not on discrete." &&
                      kd->reason.find("measured 3.2x the host's") != std::string::npos &&
                      kd->reason.find("pass --no-overlap") != std::string::npos,
                  "layers on a device, overlap pinned: the plan says what it costs", kd ? kd->reason : "none");
            check(validate(k.config).ok, "layers on a device, overlap pinned: a valid config",
                  validate(k.config).error);

            // Nothing placed: the default is not this rule's to touch.
            const Plan h = plan_run(srv, het, model, PlanRequest{});
            check(h.config.n_gpu_layers == 0 && h.config.moe.overlap,
                  "every layer on the host: a front-end's default overlap stands");
        }
        {
            // Every core alike: the whole count and half of it are the candidates.
            HardwareProfile uni = het;
            uni.n_cores = 16;
            uni.core_classes = {16};
            uni.best_threads = 0;
            const Plan p = plan_run(base_cfg(), uni, model, on);
            check(p.config.trial.threads == std::vector<int>({8, 16}),
                  "alike cores: half and all of them are tried against the default");
            // Nothing known about the cores: nothing to try.
            HardwareProfile blind = het;
            blind.n_cores = 0;
            blind.core_classes.clear();
            blind.best_threads = 0;
            check(plan_run(base_cfg(), blind, model, on).config.trial.threads.empty(),
                  "unknown cores: no thread trial");
        }
    }

    // ── a model held in memory, on a device that reads that same memory: decided by the first load ─
    // The fitter's placement on such a device is set aside (one pool, counted twice), so what is left
    // is which engine serves this machine's requests faster. No probe of a part of a model says that,
    // so until a load has timed both sides the plan opens the device and asks the load to time the
    // model on it and on the cores, as it compares their answers, and to keep the faster on a request
    // (device_answer_test has the load's rule). Once both rates are measured the plan reads them.
    {
        HardwareProfile roomy = unified();
        roomy.residency_budget = 64 * GiB;
        roomy.memory_total = 64 * GiB;
        roomy.host_wide_matmul_gibs = 1000.0;
        roomy.host_expert_gibs = roomy.host_dense_gibs = 100.0; // level with the device one token wide
        for (ComputeDevice & d : roomy.devices) {
            if (d.is_cpu) continue;
            d.usable = Tri::Yes;
            d.identity_ok = Tri::Yes;
            d.runs_expert_op = Tri::Yes;
            d.needs_repack = Tri::No;
            d.wide_identity_ok = Tri::Yes;
            d.wide_matmul_gibs = 900.0; // no faster on a prompt than the host
            d.expert_gibs = d.dense_gibs = 100.0;
        }
        Placement shared;
        shared.shared_memory_placement = true;
        shared.device_bytes = 20 * GiB;
        shared.device_compute_bytes = 400 * MiB;
        shared.projected_devices = {"accel"};
        shared.projected_compute_bytes = {400 * MiB};
        const auto plan_with = [&](double on, double off, const HardwareProfile & h = HardwareProfile{},
                                   const PlanRequest & r = PlanRequest{}) {
            ModelProfile m = model;
            m.knobs.shared_device_tps = on;
            m.knobs.no_shared_device_tps = off;
            return plan_run(base_cfg(), h.devices.empty() ? roomy : h, m, shared, r, PlannerPolicy::defaults());
        };
        const auto on_device = [&](const Plan & p) {
            return p.config.n_gpu_layers == (int) model.n_layer + 1 && p.config.device_split.size() == 1 &&
                   p.config.device_split[0].first == "accel" &&
                   p.config.device_split[0].second == p.config.n_gpu_layers;
        };
        const auto on_cores = [](const Plan & p) {
            return p.config.n_gpu_layers == 0 && p.config.device_split.empty();
        };

        // The same on a machine whose requests are answers with no long prompt (what its loads recorded).
        const auto plan_chat = [&](double on, double off, const HardwareProfile & h) {
            ModelProfile m = model;
            m.knobs.shared_device_tps = on;
            m.knobs.no_shared_device_tps = off;
            m.knobs.mix_requests = 4000;
            m.knobs.mix_gen_tokens = 400;
            return plan_run(base_cfg(), h, m, shared, PlanRequest{}, PlannerPolicy::defaults());
        };

        // Nothing measured, and probes that read the two sides level: the load decides, on the model.
        const PlannerPolicy defaults = PlannerPolicy::defaults();
        const float default_mix = defaults.mix_prompt_tokens_default / defaults.mix_gen_tokens_default;
        const auto asks_the_load = [&](const Plan & p) {
            return on_device(p) && p.config.trial.answer_device == "accel" &&
                   p.config.trial.answer_prompt_per_token >= 0.0f && p.config.trial.shared_device_side == 1;
        };
        const Plan first = plan_with(0.0, 0.0);
        check(first.regime == Regime::Fits, "shared device: the model is held in memory");
        check(asks_the_load(first),
              "shared device, no side timed: the device is opened and the load times both sides and keeps one");
        check(std::fabs(first.config.trial.answer_prompt_per_token - default_mix) < 1e-3f,
              "shared device, no side timed: the load weighs a prompt as the default request does",
              std::to_string(first.config.trial.answer_prompt_per_token));
        const Decision * d0 = find(first, "shared-device");
        check(d0 && d0->value == "accel" && d0->source == Source::Derived &&
                  d0->reason.find("the default mix") != std::string::npos &&
                  d0->reason.find("no probe of a part of a model") != std::string::npos,
              "shared device: the line says the load decides, and on which request", d0 ? d0->reason : "no line");
        check(validate(first.config).ok, "shared device, the load decides: a valid config",
              validate(first.config).error);
        // Named by hand, in memory: it takes every layer; where it cannot, the setting names the true cause, not
        // another setting of the caller's that had no part in it (a cache size, on a model that does not stream).
        {
            RunConfig typed = base_cfg();
            std::string err;
            check(find_param("devices")->set(typed, "accel", err), "named device, in memory: devices take its name",
                  err);
            PlanRequest named;
            named.pinned = {"devices", "cache-mb"};
            const auto plan_named = [&](const HardwareProfile & h) {
                return plan_run(typed, h, model, shared, named, PlannerPolicy::defaults());
            };
            const Plan given = plan_named(roomy);
            check(on_device(given) && !find(given, "devices"), "named device, in memory: it takes every layer");
            HardwareProfile repacks = roomy;
            for (ComputeDevice & d : repacks.devices)
                if (!d.is_cpu) d.needs_repack = Tri::Yes;
            const Plan refused = plan_named(repacks);
            const Decision * why = find(refused, "devices");
            check(on_cores(refused) && why && why->unmet &&
                      why->brief.find("a layout of its own") != std::string::npos &&
                      why->brief.find("{cache-mb}") == std::string::npos,
                  "named device, in memory: refused for its layout, the setting says that and nothing else",
                  why ? why->brief : "no decision");
        }
        // One side measured is still no comparison: the load that follows times both.
        check(asks_the_load(plan_with(0.0, 40.0)) && asks_the_load(plan_with(40.0, 0.0)),
              "shared device, one side timed: the load is still asked for both");
        // Probes that read the cores far ahead decide nothing either: they are a part of a model's rate.
        {
            HardwareProfile cores_ahead = roomy;
            cores_ahead.host_expert_gibs = cores_ahead.host_dense_gibs = 143.0;
            for (ComputeDevice & d : cores_ahead.devices)
                if (!d.is_cpu) d.expert_gibs = d.dense_gibs = 82.0;
            check(asks_the_load(plan_with(0.0, 0.0, cores_ahead)),
                  "shared device, probes read the cores 74% ahead: the model's own timing still decides");
        }

        // A device that computes a prompt 2.5x faster, for the plans made once both sides are measured.
        HardwareProfile prompts = roomy;
        for (ComputeDevice & d : prompts.devices)
            if (!d.is_cpu) d.wide_matmul_gibs = 2500.0;
        const Plan moved = plan_with(0.0, 0.0, prompts);
        const Decision * df = find(moved, "shared-device");
        check(asks_the_load(moved) && df && df->value == "accel" &&
                  df->reason.find("copied into the device's own buffers") != std::string::npos,
              "shared device: a line naming the device and how its weights are held", df ? df->reason : "");
        check(validate(moved.config).ok, "shared device, moved: a valid config", validate(moved.config).error);
        // A machine that only decodes asks the load to weigh the decode alone.
        {
            const Plan chat = plan_chat(0.0, 0.0, prompts);
            check(asks_the_load(chat) && chat.config.trial.answer_prompt_per_token < default_mix / 4.0f,
                  "shared device, a machine that sends no long prompt: the load weighs little but the decode",
                  std::to_string(chat.config.trial.answer_prompt_per_token));
        }

        // Both decodes measured: their ratio is the decode's, whatever the probe read.
        const Plan faster = plan_chat(54.0, 40.0, roomy);
        df = find(faster, "shared-device");
        check(on_device(faster) && faster.config.trial.shared_device_side == -1 && df && df->source == Source::Measured,
              "shared device, measured faster on the decode this machine serves: every layer moves");
        // The rule is the load's: the device keeps the model unless the cores are faster by the margin,
        // so a plan made on the load's measurements does not undo what the load decided.
        check(on_device(plan_chat(41.0, 40.0, roomy)) && on_device(plan_chat(38.0, 40.0, roomy)),
              "shared device, level on the decode: the device keeps it, as the load that timed them did");
        check(on_cores(plan_chat(30.0, 40.0, roomy)), "shared device, slower: the cores keep it");
        check(on_device(plan_with(41.0, 40.0, prompts)),
              "shared device, level on the decode and faster on a prompt: the device takes it");
        check(on_cores(plan_chat(30.0, 40.0, prompts)),
              "shared device, slower on the decode of a machine that only decodes: a faster prompt buys nothing");
        // A decode 35% faster against a prompt 10% slower, on the default request: the cores are not
        // faster by the margin, so the device keeps it.
        check(on_device(plan_with(54.0, 40.0)),
              "shared device, the cores not ahead by the margin on the whole request: the device keeps it");

        // Every move of the whole model onto the device carries the cores behind it (back_with_cores),
        // asked to compare answers or not: a device can refuse the allocation all the same, and the load
        // then serves from the cores instead of failing. A model left on the cores carries nothing.
        {
            const auto cores_behind = [&](const Plan & p) {
                const RunConfig * f = p.config.fallback.get();
                return f && f->n_gpu_layers == 0 && f->device_split.empty() && f->device_list.empty() &&
                       f->device_use == DeviceUse::CpuOnly && f->trial.answer_device.empty() && !f->fallback &&
                       f->model_path == p.config.model_path;
            };
            check(cores_behind(first) && first.config.fallback->trial.shared_device_side == 0,
                  "shared device, the load decides: the cores behind the device, timed as the cores' side");
            check(cores_behind(faster) && faster.config.fallback->trial.shared_device_side == -1,
                  "shared device, measured faster: the cores behind the device all the same");
            check(validate(faster.config).ok, "shared device, the cores behind it: a valid config",
                  validate(faster.config).error);
            check(!plan_chat(30.0, 40.0, roomy).config.fallback, "shared device, on the cores: nothing behind them");
        }

        // Both prompts timed too, by the load that compared the answers, as wide as a prompt runs: the
        // whole request is weighed on those, by the load's own rule, and the probes' matmul at a width
        // of its own no longer decides. An integrated GPU and its cores on one MoE model: 29.5 and 33.3
        // tok/s decoded, 146 and 103 prompt tok/s timed 512 wide, 50 and 89 timed 64 wide.
        {
            const auto plan_timed = [&](double on_prompt, double off_prompt, const HardwareProfile & h) {
                ModelProfile m = model;
                m.knobs.shared_device_tps = 29.5;
                m.knobs.no_shared_device_tps = 33.3;
                m.knobs.shared_device_prompt_tps = on_prompt;
                m.knobs.no_shared_device_prompt_tps = off_prompt;
                return plan_run(base_cfg(), h, m, shared, PlanRequest{}, PlannerPolicy::defaults());
            };
            // The probes read the device no faster on a prompt, and on them alone the cores keep it.
            check(on_cores(plan_with(29.5, 33.3)), "shared device, prompts not timed: the probes rank the prompt");
            const Plan timed = plan_timed(146.0, 103.0, roomy);
            const Decision * dt = find(timed, "shared-device");
            check(on_device(timed) && dt && dt->source == Source::Measured &&
                      dt->reason.find("timed as wide as a prompt runs") != std::string::npos,
                  "shared device, both prompts timed: the request is weighed on them, whatever the probes read",
                  dt ? dt->reason : "no line");
            check(on_cores(plan_timed(50.0, 89.0, prompts)),
                  "shared device, both prompts timed and the cores' faster: the cores, against probes that favour "
                  "the device");
            check(on_device(plan_timed(0.0, 89.0, prompts)) && on_cores(plan_timed(146.0, 0.0, roomy)),
                  "shared device, one side's prompt timed: no comparison, and the probes decide as before");
        }

        // The probes let the device through; what this model answers there is compared by the load that
        // moves it, once, and the record's word then decides.
        check(moved.config.trial.answer_device == "accel" && df &&
                  df->reason.find("compares its answers") != std::string::npos,
              "shared device, moved with no word on its answers: the load is asked to compare them",
              df ? df->reason : "");
        {
            const Plan cores = plan_chat(30.0, 40.0, roomy);
            check(on_cores(cores) && cores.config.trial.answer_device.empty() &&
                      cores.config.trial.answer_prompt_per_token < 0.0f,
                  "shared device, measured on the cores: nothing to compare, nothing to weigh");
        }
        {
            ModelProfile said = model;
            said.knobs.shared_device_tps = 41.0; // both sides timed, by the load that confirmed the answers
            said.knobs.no_shared_device_tps = 40.0;
            said.knobs.set_device_answer("accel", 1);
            const Plan ok = plan_run(base_cfg(), prompts, said, shared, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dk = find(ok, "shared-device");
            check(on_device(ok) && ok.config.trial.answer_device.empty() && dk &&
                      dk->reason.find("matched the cores'") != std::string::npos,
                  "shared device, answers confirmed here: the device, and nothing compared again",
                  dk ? dk->reason : "");
            check(validate(ok.config).ok, "shared device, confirmed: a valid config", validate(ok.config).error);

            said.knobs.set_device_answer("accel", -1);
            const Plan no = plan_run(base_cfg(), prompts, said, shared, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dn = find(no, "shared-device");
            check(on_cores(no) && no.config.trial.answer_device.empty() && no.config.trial.shared_device_side == -1,
                  "shared device, answers differed here: the cores, nothing compared, no side timed");
            check(dn && dn->value == "cpu" && dn->source == Source::Measured &&
                      dn->reason.find("differed from the cores' on this machine") != std::string::npos,
                  "shared device, answers differed: a measured line that says so", dn ? dn->reason : "no line");
            // Another device's word is not this one's.
            said.knobs.device_answers.clear();
            said.knobs.set_device_answer("other", -1);
            const Plan el = plan_run(base_cfg(), prompts, said, shared, PlanRequest{}, PlannerPolicy::defaults());
            check(on_device(el) && el.config.trial.answer_device == "accel",
                  "shared device, another device's answers differed: this one moves, and is compared");

            PlanRequest held;
            held.pinned = {"gpu-layers"};
            const Plan pin = plan_run(base_cfg(), prompts, model, shared, held, PlannerPolicy::defaults());
            check(pin.config.trial.answer_device.empty() && !find(pin, "shared-device"),
                  "shared device, the placement pinned by a person: nothing moved, nothing compared");
        }

        ModelProfile failed = model;
        failed.knobs.shared_device_unviable = MeasuredKnobs::unviable_max;
        const Plan f = plan_run(base_cfg(), prompts, failed, shared, PlanRequest{}, PlannerPolicy::defaults());
        check(on_cores(f) && f.config.trial.shared_device_side == -1,
              "shared device that failed to load the model: the cores, whatever its price");

        // The failure keeps what the device reported free then. It is named again only once it reports
        // more than that by the margin, with the cores behind it; the same room, or a little more, and
        // the cores keep the model with no load paying for a second failure. The rooms are past what the
        // model whole takes there, so the record is what holds it back, not the device's own bound.
        {
            ModelProfile at = failed;
            at.knobs.shared_device_unviable_free_mib = 24000;
            const auto with_free = [&](uint64_t free, PlannerPolicy pol = PlannerPolicy::defaults()) {
                HardwareProfile h = prompts;
                for (ComputeDevice & d : h.devices)
                    if (!d.is_cpu) d.memory_free = free;
                return plan_run(base_cfg(), h, at, shared, PlanRequest{}, pol);
            };
            const Plan same = with_free(24000 * MiB);
            const Decision * ds = find(same, "shared-device");
            check(on_cores(same) && ds &&
                      ds->reason.find("24000 MiB free on it then and 24000 MiB now") != std::string::npos,
                  "shared device failed at this room, the same room now: the cores, and the line says both",
                  ds ? ds->reason : "no line");
            check(on_cores(with_free(25000 * MiB)),
                  "shared device failed, a little more room now (inside the margin): the cores");
            const Plan grown = with_free(32 * GiB);
            check(on_device(grown) && grown.config.fallback && grown.config.fallback->n_gpu_layers == 0,
                  "shared device failed, more room now past the margin: named again, the cores behind it");
            check(on_cores(with_free(0)), "shared device failed, no room reported now: the cores");
            // The regrowth threshold is its own policy field, not the speed margin: moving one leaves
            // the other's answer alone.
            PlannerPolicy tight = PlannerPolicy::defaults();
            tight.shared_device_regrowth = 0.01f;
            check(on_device(with_free(25000 * MiB, tight)),
                  "shared device failed, a little more room now past a smaller regrowth: named again");
            PlannerPolicy wide_win = PlannerPolicy::defaults();
            wide_win.min_backend_win = 1.0f;
            check(on_device(with_free(32 * GiB, wide_win)),
                  "shared device failed, more room now: a wider speed margin does not hold it back");
        }

        // A device that reads this memory has a bound of its own below the host's, its backend's figure
        // (#860: a working set the driver keeps). The model whole, its context and compute buffer past it,
        // and no load is asked to find out; a device whose backend states nothing is held to the host's
        // figures alone.
        {
            const auto with_free = [&](uint64_t free) {
                HardwareProfile h = prompts;
                for (ComputeDevice & d : h.devices)
                    if (!d.is_cpu) d.memory_free = free;
                return plan_run(base_cfg(), h, model, shared, PlanRequest{}, PlannerPolicy::defaults());
            };
            const Plan short_of = with_free(16 * GiB);
            const Decision * dsh = find(short_of, "shared-device");
            check(on_cores(short_of) && short_of.config.trial.shared_device_side == -1 && dsh &&
                      dsh->reason.find("its backend says it can take") != std::string::npos,
                  "shared device whose backend says the model does not fit: the cores, and the line says why",
                  dsh ? dsh->reason : "no line");
            check(on_device(with_free(32 * GiB)), "shared device whose backend says the model fits: named");
            check(on_device(with_free(0)), "shared device whose backend states no room: the host's figures decide");
        }

        HardwareProfile wraps = roomy;
        for (ComputeDevice & d : wraps.devices)
            if (!d.is_cpu) d.host_ptr_buffers = d.host_ptr_verified = Tri::Yes;
        const Plan in_place = plan_chat(54.0, 40.0, wraps);
        const Decision * dw = find(in_place, "shared-device");
        check(dw && dw->reason.find("stay the file's mapping") != std::string::npos,
              "shared device that reads our memory in place: the line says the weights stay mapped",
              dw ? dw->reason : "no line");

        HardwareProfile wrong = roomy;
        for (ComputeDevice & d : wrong.devices)
            if (!d.is_cpu) d.identity_ok = Tri::No;
        const Plan w = plan_with(54.0, 40.0, wrong);
        const Decision * dr = find(w, "shared-device");
        check(on_cores(w) && w.config.trial.shared_device_side == -1 && dr && dr->source == Source::Derived,
              "shared device that has not computed the host's results: never timed, never moved");

        HardwareProfile wide_wrong = roomy;
        for (ComputeDevice & d : wide_wrong.devices)
            if (!d.is_cpu) d.wide_identity_ok = Tri::No;
        const Plan ww = plan_with(54.0, 40.0, wide_wrong);
        check(on_cores(ww) && ww.config.trial.shared_device_side == -1,
              "shared device right one token wide and wrong on a prompt: never timed, never moved (the prompt "
              "would run there too)");

        Placement unpriced = shared;
        unpriced.projected_devices.clear();
        unpriced.projected_compute_bytes.clear();
        const Plan up = plan_run(base_cfg(), roomy, model, unpriced, PlanRequest{}, PlannerPolicy::defaults());
        check(on_cores(up) && up.config.trial.shared_device_side == -1,
              "shared device with no projected compute buffer: not timed, not moved");

        // The model fits and the room this machine asks beside it does not: the plan streams it, and
        // the device, which holds it whole inside what that plan may hold, is offered it with the
        // stream behind (the block below has the rest of that rule).
        HardwareProfile tight = roomy;
        tight.residency_budget = 25 * GiB;
        {
            const Plan measured = plan_with(54.0, 40.0, tight), unmeasured = plan_with(0.0, 0.0, tight);
            check(on_device(measured) && measured.config.fallback && measured.config.fallback->moe.enabled &&
                      on_device(unmeasured) && unmeasured.config.fallback &&
                      unmeasured.config.trial.answer_device == "accel",
                  "shared device without the room residency asks: offered the model, the stream behind it");
        }

        PlanRequest pinned;
        pinned.pinned = {"devices"};
        const Plan pd = plan_with(54.0, 40.0, roomy, pinned);
        check(on_cores(pd) && !find(pd, "shared-device"), "shared device, devices pinned: left alone");

        // ── a model the plan streams, where the device could hold it whole ──────────────────────
        // The shape of a laptop with integrated graphics: the model does not fit beside the room this
        // machine asks for, so the plan streams it with a cache nearly as large as its experts. Held
        // whole on the device it takes no more of the pool than that plan holds, so the first load is
        // asked, and the streaming plan is what the session reopens with where the device does not
        // keep the model.
        {
            const auto streams = [&](const Plan & p) {
                return p.config.moe.enabled && p.config.n_gpu_layers == 0 && !p.config.fallback;
            };
            HardwareProfile laptop = roomy;
            laptop.memory_total = 31 * GiB;
            // No lock ceiling short of the memory itself: the cache is bounded by what may be held.
            laptop.lockable_bytes = laptop.lock_in_place_bytes = laptop.reclaim_exempt_max = 31 * GiB;
            laptop.host_expert_gibs = laptop.host_dense_gibs = 143.0; // the probes read the cores far ahead
            for (ComputeDevice & d : laptop.devices)
                if (!d.is_cpu) d.expert_gibs = d.dense_gibs = 82.0;
            uint64_t budget = 0; // the least this process may hold at which the plan asks the load
            for (uint64_t b = 12 * GiB; b <= 40 * GiB && budget == 0; b += 256 * MiB) {
                laptop.residency_budget = b;
                const Plan q = plan_run(base_cfg(), laptop, model, shared, PlanRequest{}, defaults);
                if (q.config.fallback) budget = b;
            }
            laptop.residency_budget = budget;
            const Plan held = plan_run(base_cfg(), laptop, model, shared, PlanRequest{}, defaults);
            const Decision * dh = find(held, "held-whole");
            check(budget > 0 && on_device(held) && !held.config.moe.enabled && held.config.fallback &&
                      held.config.trial.answer_device == "accel" && held.config.trial.answer_prompt_per_token >= 0.0f,
                  "streamed, could be held whole on the device: the device is opened and the load decides",
                  std::to_string(budget >> 20) + " MiB");
            check(held.config.fallback && held.config.fallback->moe.enabled &&
                      held.config.fallback->n_gpu_layers == 0 && held.config.fallback->moe.cache_mb > 0 &&
                      !held.config.fallback->fallback && held.config.fallback->trial.answer_device.empty(),
                  "streamed, could be held whole: the fallback is the streaming plan, whole and by itself");
            check(validate(held.config).ok, "streamed, could be held whole: a valid config, fallback included",
                  validate(held.config).error);
            check(dh && dh->value == "accel" && dh->reason.find("reopens as the streaming plan") != std::string::npos,
                  "streamed, could be held whole: the plan says both parts", dh ? dh->reason : "no line");
            // The room is the streaming plan's own: what it holds of this memory, and no more.
            {
                HardwareProfile alone = laptop;
                alone.devices.resize(1); // no device: the same machine plans the stream
                const Plan stream = plan_run(base_cfg(), alone, model, Placement{}, PlanRequest{}, defaults);
                check(streams(stream) && stream.regime == Regime::ExpertsStream,
                      "streamed, could be held whole: without the device this machine streams the model");
                const uint64_t whole = model.file_bytes + shared.device_compute_bytes;
                check(stream.allocation.ledger.holdable_cap > 0 && whole <= stream.allocation.ledger.holdable_cap,
                      "streamed, could be held whole: whole on the device stays inside what the stream may hold",
                      std::to_string(whole >> 20) + " MiB against " +
                          std::to_string(stream.allocation.ledger.holdable_cap >> 20));
            }
            // Less memory than that: the stream, as before, with nothing asked of the load.
            HardwareProfile small = laptop;
            small.residency_budget = budget - 4 * GiB;
            check(streams(plan_run(base_cfg(), small, model, shared, PlanRequest{}, defaults)),
                  "streamed, the whole model past what the stream holds: streamed, and nothing else");
            // ...and it says so: a load that streams where others held the model whole names the memory
            // it read and what earlier loads here measured, so the input that moved can be told.
            {
                ModelProfile timed_small = model;
                timed_small.knobs.set_device_answer("accel", 1);
                timed_small.knobs.shared_device_tps = 40.0;
                timed_small.knobs.no_shared_device_tps = 18.0;
                const Plan sp = plan_run(base_cfg(), small, timed_small, shared, PlanRequest{}, defaults);
                const Decision * off = find(sp, "held-whole");
                check(streams(sp) && off && off->value == "off" &&
                          off->reason.find(std::to_string(small.residency_budget >> 20) + " MiB available") !=
                              std::string::npos &&
                          off->reason.find("may hold") != std::string::npos &&
                          off->reason.find("40.00 tok/s on the device against 18.00") != std::string::npos,
                      "streamed, the whole model past what the stream holds: the plan says why, with the memory "
                      "it read and the rates measured here",
                      off ? off->reason : "no line");
            }
            // The same machine with memory set aside for the device that the host never counted (a frame
            // buffer the firmware reserved): what the device keeps in its own buffers there is not taken
            // from the host's pool, so a model past what the stream holds can be held whole after all.
            {
                const auto with_private = [&](uint64_t bytes, bool in_place) {
                    HardwareProfile h = small;
                    for (ComputeDevice & d : h.devices) {
                        if (d.is_cpu) continue;
                        d.private_memory_total = d.private_memory_free = bytes;
                        if (in_place) d.host_ptr_buffers = d.host_ptr_verified = Tri::Yes;
                    }
                    return plan_run(base_cfg(), h, model, shared, PlanRequest{}, defaults);
                };
                const Plan own = with_private(6 * GiB, false);
                const Decision * dw = find(own, "held-whole");
                const Decision * ds = find(own, "shared-device");
                check(on_device(own) && !own.config.moe.enabled && own.config.fallback &&
                          own.config.fallback->moe.enabled && dw && dw->value == "accel",
                      "private memory: the model past what the stream holds is held whole on the device, the stream "
                      "behind it");
                check(ds && ds->reason.find("own memory, which the host does not count") != std::string::npos,
                      "private memory: the plan says how much of the model lands in the device's own memory",
                      ds ? ds->reason : "no line");
                check(streams(with_private(1 * GiB, false)),
                      "private memory too small for the shortfall: streamed, as without it");
                check(streams(with_private(6 * GiB, true)),
                      "private memory, weights read in place: only the compute buffer lands there, streamed");
                HardwareProfile none = small;
                for (ComputeDevice & d : none.devices)
                    if (!d.is_cpu) d.private_memory_total = 6 * GiB; // none of it free
                check(streams(plan_run(base_cfg(), none, model, shared, PlanRequest{}, defaults)),
                      "private memory with nothing free: credited nothing, streamed");
            }
            // What the first load measured then decides, by the load's own rule.
            ModelProfile timed = model;
            timed.knobs.set_device_answer("accel", 1);
            timed.knobs.shared_device_tps = 40.0;
            timed.knobs.no_shared_device_tps = 18.0;
            const Plan kept = plan_run(base_cfg(), laptop, timed, shared, PlanRequest{}, defaults);
            check(on_device(kept) && kept.config.trial.answer_device.empty() && kept.config.fallback,
                  "streamed, the device measured faster: held whole on it at once, the stream still behind it");
            timed.knobs.shared_device_tps = 12.0;
            timed.knobs.no_shared_device_tps = 18.0;
            check(streams(plan_run(base_cfg(), laptop, timed, shared, PlanRequest{}, defaults)),
                  "streamed, the cores measured faster than the device: the stream, not the model whole on the cores");
            // A device that lost this model here, by its answers or by failing to open, is not asked.
            ModelProfile refused = model;
            refused.knobs.set_device_answer("accel", -1);
            check(streams(plan_run(base_cfg(), laptop, refused, shared, PlanRequest{}, defaults)),
                  "streamed, the device's answers differed here: the stream");
            ModelProfile failed = model;
            failed.knobs.shared_device_unviable = MeasuredKnobs::unviable_max;
            check(streams(plan_run(base_cfg(), laptop, failed, shared, PlanRequest{}, defaults)),
                  "streamed, the device could not open the model here: the stream");
            // A caller who asked for the stream, or a device that has not shown the cores' results, keeps it.
            PlanRequest asked;
            asked.pinned = {"moe-stream"};
            RunConfig streamed_cfg = base_cfg();
            streamed_cfg.moe.enabled = true;
            check(streams(plan_run(streamed_cfg, laptop, model, shared, asked, defaults)),
                  "streamed by the caller: left alone");
            HardwareProfile unshown = laptop;
            for (ComputeDevice & d : unshown.devices)
                if (!d.is_cpu) d.wide_identity_ok = Tri::Unknown;
            check(streams(plan_run(base_cfg(), unshown, model, shared, PlanRequest{}, defaults)),
                  "streamed, a device not shown to compute a prompt as the cores do: the stream");
        }

        // A model with no experts is asked the same question.
        ModelProfile dense;
        dense.arch = "llama";
        dense.ok = true;
        dense.is_moe = false;
        dense.n_layer = 32;
        dense.file_bytes = dense.dense_bytes = 5 * GiB;
        const Plan dp = plan_run(base_cfg(), roomy, dense, shared, PlanRequest{}, PlannerPolicy::defaults());
        check(dp.regime == Regime::NotMoe && dp.config.trial.answer_device == "accel" &&
                  dp.config.trial.answer_prompt_per_token >= 0.0f && dp.config.n_gpu_layers == 33,
              "shared device, a dense model held in memory: asked the same way, the load times both sides");
        dense.knobs.shared_device_tps = 27.0;
        dense.knobs.no_shared_device_tps = 21.0;
        dense.knobs.mix_requests = 4000;
        dense.knobs.mix_gen_tokens = 400;
        const Plan dm = plan_run(base_cfg(), roomy, dense, shared, PlanRequest{}, PlannerPolicy::defaults());
        check(dm.config.n_gpu_layers == 33 && dm.config.device_split.size() == 1,
              "shared device, a dense model measured faster on the device: every layer moves");

        // A dense model the cores hold without the room residency asks beside it: the cores hold it
        // all the same, so the question is still asked, against what the move adds to this pool.
        {
            ModelProfile snug_model = dense;
            snug_model.knobs = MeasuredKnobs{};
            HardwareProfile snug = roomy;
            snug.residency_budget = 6 * GiB + 256 * MiB; // fits, under a fifth of a copy beside it
            HardwareProfile snug_in_place = snug;
            for (ComputeDevice & d : snug_in_place.devices)
                if (!d.is_cpu) d.host_ptr_buffers = d.host_ptr_verified = Tri::Yes;
            const Plan asked =
                plan_run(base_cfg(), snug_in_place, snug_model, shared, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * da = find(asked, "shared-device");
            check(asked.regime == Regime::NotMoe && asked.config.trial.answer_device == "accel" && da &&
                      da->value == "accel",
                  "shared device, a dense model short of residency's room, weights read in place: still asked, "
                  "and the load decides",
                  da ? da->reason : "no line");
            // Copied, the weights become this process's memory: the move adds them, and the bar is on that.
            const Plan copied =
                plan_run(base_cfg(), snug, snug_model, shared, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dc = find(copied, "shared-device");
            check(on_cores(copied) && copied.config.trial.shared_device_side == -1 && dc && dc->value == "cpu" &&
                      dc->reason.find("what the move adds") != std::string::npos,
                  "shared device, a dense model short of room for a copy of its weights: refused, and said",
                  dc ? dc->reason : "no line");
            // Past what this process may hold at all: refused, and said, never silent.
            HardwareProfile small = snug_in_place;
            small.residency_budget = 4 * GiB;
            const Plan over = plan_run(base_cfg(), small, snug_model, shared, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dov = find(over, "shared-device");
            check(on_cores(over) && dov && dov->value == "cpu" && dov->reason.find("past the") != std::string::npos,
                  "shared device, a dense model past what may be held: refused, and said",
                  dov ? dov->reason : "no line");
        }

        // Elsewhere nothing changes: a device with memory of its own goes through the fitter, and a
        // model that streams has no whole model to move.
        HardwareProfile big = desktop();
        big.residency_budget = 64 * GiB;
        big.memory_total = 64 * GiB;
        const Plan disc = plan_run(base_cfg(), big, model, PlanRequest{});
        check(!find(disc, "shared-device") && disc.config.trial.shared_device_side == -1,
              "a device with memory of its own: not this question");
        const Plan streams = plan_run(base_cfg(), unified(), model, shared, PlanRequest{}, PlannerPolicy::defaults());
        check(streams.regime != Regime::Fits && !find(streams, "shared-device"),
              "shared device, the model streams: not this question");
    }

    // Informational: the rationale as a user would read it. Printed rather than asserted, because
    // its wording is meant to change as the rules learn; what is asserted is that it exists, names
    // the regime, and tags every decision with where its authority came from.
    for (const auto & m : {std::make_pair("desktop", desktop()), std::make_pair("phone", phone()),
                           std::make_pair("hard-capped", hard_capped())}) {
        std::printf("\n--- rationale on %s ---\n%s", m.first,
                    plan_run(base_cfg(), m.second, model, PlanRequest{}).explain().c_str());
    }

    std::printf(failures ? "\n%d check(s) failed\n" : "\nall checks passed\n", failures);
    // ── device memory as a tier of the expert cache ──────────────────────────────────
    // A card with memory of its own, every layer's dense part on it, and the fitter's leftover
    // device memory given to whole layers' experts: half the layers here. The plan prices the same
    // bytes as a cache of the most used experts, and chooses on the measured facts alone.
    {
        HardwareProfile card = desktop();
        card.residency_budget = 80 * GiB;
        card.memory_total = 125 * GiB;
        card.host_bandwidth_gibs = 66.0;
        ComputeDevice & gpu = card.devices[0];
        gpu.memory_total = 24 * GiB;
        gpu.memory_free = 23 * GiB;
        gpu.usable = Tri::Yes;
        gpu.runs_expert_op = Tri::Yes;
        gpu.identity_ok = Tri::Yes;
        gpu.memory_bandwidth_gibs = 881.0;
        gpu.upload_gibs = 24.0;
        gpu.split_seconds = 20e-6;
        Placement half;
        half.fitted = true;
        half.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < 24; ++il)
            half.host_expert_layers.push_back(il);
        for (uint32_t il = 0; il < model.n_layer; ++il)
            half.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        half.override_patterns.assign(half.all_expert_patterns.begin(), half.all_expert_patterns.begin() + 24);
        half.device_bytes = 9 * GiB + 3 * GiB;
        const auto plan_on = [&](const HardwareProfile & h, const Placement & pl, const PlanRequest & r) {
            return plan_run(base_cfg(), h, model, pl, r, PlannerPolicy::defaults());
        };

        // A device expert cache computes the experts on the device: a long context's graph is held to
        // the device's bound (#533) even where the host's memory would take it whole.
        {
            RunConfig long_cfg = base_cfg();
            long_cfg.n_ctx = 32768;
            Placement half_long = half;
            half_long.n_ctx = 32768;
            half_long.compute_width = 8192;
            half_long.host_compute_per_token = 1 * KiB;
            half_long.raw_host_compute_bytes = 8192ull * KiB;
            const Plan cached = plan_run(long_cfg, card, model, half_long, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dw = find(cached, "ubatch");
            check(cached.config.moe.device_cache_mb > 0 &&
                      (uint32_t) cached.config.graph_width() == PlannerPolicy::defaults().ubatch_max_device && dw &&
                      dw->reason.find("#533") != std::string::npos,
                  "width, device expert cache: the graph is held to the device's bound",
                  std::to_string(cached.config.moe.device_cache_mb) + " MiB cache, " +
                      std::to_string(cached.config.graph_width()) + (dw ? ": " + dw->reason : std::string()));
        }

        // No record of the routing yet: the cache still goes on the faster processor, and fills from use
        // as the RAM cache does. A record is what says how much of a token it serves, not whether.
        const Plan linear = plan_on(card, half, PlanRequest{});
        const Decision * d = find(linear, "device-cache-mb");
        check(d && d->source == Source::Measured && linear.config.moe.device_cache_mb == (int) (9 * 1024) &&
                  d->reason.find("the prior in token cycles") != std::string::npos,
              "device tier, no record: the cache is on the faster processor all the same", d ? d->reason : "none");
        check(linear.config.buft_overrides.size() == model.n_layer && !linear.config.moe.record_unstreamed,
              "device tier, no record: every layer's experts on the host, nothing recorded for a price");

        // A card that refuses the matmul over a view cannot compute from the cache: the fitter's layers stay.
        {
            HardwareProfile no_view = card;
            no_view.devices[0].runs_expert_view = Tri::No;
            const Plan p = plan_on(no_view, half, PlanRequest{});
            check(p.config.moe.device_cache_mb == 0 && p.config.buft_overrides.size() == half.override_patterns.size(),
                  "device tier, a card that refuses a view: no cache, the fitter's placement stands",
                  std::to_string(p.config.moe.device_cache_mb) + " MiB, " +
                      std::to_string(p.config.buft_overrides.size()) + " overrides");
        }

        // The MTP head of a file of its own follows the experts to the device, out of the cache's
        // bytes and never the fitter's layers; a head that does not fit drafts on the host.
        {
            ModelProfile headed = model;
            headed.draft_file_bytes = 2 * GiB;
            RunConfig cfg = base_cfg();
            cfg.spec.source = DraftSource::mtp;
            cfg.spec.mtp_head = "head.gguf";
            const Plan h = plan_run(cfg, card, headed, half, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * hd = find(h, "mtp-head-on-devices");
            check(hd && hd->value == "true" && hd->source == Source::Measured && h.config.spec.mtp_head_on_devices &&
                      h.config.moe.device_cache_mb == (int) (7 * 1024),
                  "device tier, head file: the head goes on the device and the cache shrinks by its size",
                  std::to_string(h.config.moe.device_cache_mb) + " MiB");
            headed.draft_file_bytes = 10 * GiB;
            const Plan hh = plan_run(cfg, card, headed, half, PlanRequest{}, PlannerPolicy::defaults());
            hd = find(hh, "mtp-head-on-devices");
            check(hd && hd->value == "false" && !hh.config.spec.mtp_head_on_devices &&
                      hh.config.moe.device_cache_mb == (int) (9 * 1024),
                  "device tier, head too big for the cache: it drafts on the host and the cache is whole");
            PlanRequest pinned;
            pinned.pinned.push_back("mtp-head-on-devices");
            const Plan hp = plan_run(cfg, card, headed, half, pinned, PlannerPolicy::defaults());
            check(!find(hp, "mtp-head-on-devices") && hp.config.moe.device_cache_mb == (int) (9 * 1024),
                  "device tier, head placement pinned: the caller's, and the cache is whole");
        }
        // A drafter's file is placed by the same rule, under its own parameter: what the file holds
        // is not the plan's to know, only its size and where the experts are computed.
        {
            ModelProfile drafted = model;
            drafted.draft_file_bytes = 2 * GiB;
            RunConfig cfg = base_cfg();
            cfg.spec.source = DraftSource::drafter;
            cfg.spec.drafter_file = "drafter.gguf";
            const Plan h = plan_run(cfg, card, drafted, half, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * hd = find(h, "drafter-on-devices");
            check(hd && hd->value == "true" && h.config.spec.drafter_on_devices && !h.config.spec.mtp_head_on_devices &&
                      !find(h, "mtp-head-on-devices") && h.config.moe.device_cache_mb == (int) (7 * 1024),
                  "device tier, drafter file: it goes on the device and the cache shrinks by its size",
                  std::to_string(h.config.moe.device_cache_mb) + " MiB");
            drafted.draft_file_bytes = 10 * GiB;
            const Plan hh = plan_run(cfg, card, drafted, half, PlanRequest{}, PlannerPolicy::defaults());
            hd = find(hh, "drafter-on-devices");
            check(hd && hd->value == "false" && !hh.config.spec.drafter_on_devices &&
                      hh.config.moe.device_cache_mb == (int) (9 * 1024),
                  "device tier, drafter too big for the cache: it drafts on the host and the cache is whole");
            // A DFlash drafter beside the cache, the fitter unable to measure it (a rented 16 GB card): the card
            // holds the draft context's compute and the target's layer input whatever its home, and its weights
            // and KV only where it is computed there. On that card the plan priced the host, charged the cache
            // for the draft's KV and weights' context anyway, and the drafter ran on the CPU beside a smaller
            // cache. The home the plan gives is the one the draft model loads with (draft_file_model_params).
            {
                ModelProfile fn = model;
                fn.draft_file_bytes = 345 * MiB;
                fn.drafter.n_block = 5;
                fn.drafter.target_layers = 5;
                fn.n_embd = 2560;
                RunConfig cfg = base_cfg();
                cfg.n_ctx = 16384;
                cfg.spec.source = DraftSource::drafter;
                cfg.spec.drafter_file = "drafter.gguf";
                cfg.spec.draft_max = 5;
                Placement unseen = half;
                unseen.fitted_with_draft = false;
                unseen.device_context_bytes = 48 * 51 * MiB;
                unseen.device_compute_bytes = 3035 * MiB;
                unseen.compute_width = 8192;
                unseen.device_compute_per_token = 300 * KiB;
                const uint32_t dw = (uint32_t) std::max(1 + cfg.spec.draft_max, SpecConfig::draft_context_ubatch);
                const uint64_t card_holds = 300 * KiB * dw + 4ull * 5 * 2560 * 16384; // compute + layer input
                const uint64_t kv = 51 * MiB * 5;
                const int whole = 9 * 1024;
                const auto loads_on = [](const RunConfig & c) {
                    std::vector<ggml_backend_dev_t> one;
                    ggml_backend_dev_t none[1] = {nullptr};
                    const llama_model_params p =
                        bmoe::detail::draft_file_model_params(bmoe::detail::draft_kind(c.spec), c.spec, none, one);
                    return p.n_gpu_layers;
                };

                const Plan on = plan_run(cfg, card, fn, unseen, PlanRequest{}, PlannerPolicy::defaults());
                const Decision * hd = find(on, "drafter-on-devices");
                check(hd && hd->value == "true" && on.config.spec.drafter_on_devices &&
                          std::abs(on.config.moe.device_cache_mb -
                                   (whole - (int) ((card_holds + kv + fn.draft_file_bytes) >> 20))) <= 1 &&
                          loads_on(on.config) != 0,
                      "draft home, a drafter on the card beside the cache: the cache gives its weights and KV too, and "
                      "the draft model loads with its layers on the devices",
                      std::to_string(on.config.moe.device_cache_mb) + " MiB, " + (hd ? hd->reason : "no decision"));

                HardwareProfile even = card;
                even.host_dense_gibs = 850.0;
                even.devices[0].dense_gibs = 800.0; // no faster than the host: the host computes it
                const Plan off = plan_run(cfg, even, fn, unseen, PlanRequest{}, PlannerPolicy::defaults());
                hd = find(off, "drafter-on-devices");
                check(hd && hd->value == "false" && !off.config.spec.drafter_on_devices &&
                          std::abs(off.config.moe.device_cache_mb - (whole - (int) (card_holds >> 20))) <= 1 &&
                          loads_on(off.config) == 0,
                      "draft home, a drafter on the host beside the cache: only the compute and the layer input the "
                      "card holds anyway come out of the cache, and the draft model loads on the host",
                      std::to_string(off.config.moe.device_cache_mb) + " MiB, " + (hd ? hd->reason : "no decision"));

                // The rented 16 GB card's case: with this model's routing record a verify costs a few ms more at
                // the cache that is left, and the plan priced the drafter's host pass by its weights alone,
                // 1.47 ms above the device's; it took 16-24 ms a token on the CPU. Priced by computing the
                // block at the host's wide rate, the pass on the host is what it costs, and the card wins.
                ModelProfile rec = fn;
                rec.hit_curve.measured = true;
                rec.hit_curve.decode_tokens = 256;
                rec.hit_curve.points = {{0, 0.0}, {1 * MiB, 0.9}, {model.expert_bytes, 0.95}};
                VerifyCurve v;
                v.width = (uint32_t) (1 + cfg.spec.draft_max);
                v.bytes_per_step = model.token_cycle_bytes * 5 / 2;
                v.curve.measured = true;
                v.curve.points = {{0, 0.0}, {7 * GiB, 0.5}, {9 * GiB, 0.99}};
                rec.verify_curves = {v};
                HardwareProfile r16 = card;
                r16.host_dense_gibs = 230.0;
                r16.devices[0].dense_gibs = 881.0;
                const Plan by_weights = plan_run(cfg, r16, rec, unseen, PlanRequest{}, PlannerPolicy::defaults());
                hd = find(by_weights, "drafter-on-devices");
                check(hd && hd->value == "true" && by_weights.config.spec.drafter_on_devices &&
                          loads_on(by_weights.config) != 0 && hd->reason.find("not measured") != std::string::npos,
                      "draft home, the 16 GB card's case with no host wide rate and no measurement: on the card "
                      "(the host is a measured choice only)",
                      hd ? hd->reason : "no decision");
                r16.host_wide_matmul_gibs = 100.0; // 345 MiB over 6 positions: ~20 ms on the host
                r16.devices[0].wide_matmul_gibs = 2000.0;
                const Plan by_compute = plan_run(cfg, r16, rec, unseen, PlanRequest{}, PlannerPolicy::defaults());
                hd = find(by_compute, "drafter-on-devices");
                check(hd && hd->value == "true" && by_compute.config.spec.drafter_on_devices &&
                          loads_on(by_compute.config) != 0,
                      "draft home, the 16 GB card's case priced by the block it computes: on the card",
                      hd ? hd->reason : "no decision");
                // What a load measured on each home replaces the price: a host pass measured cheap keeps the
                // cache whole, one measured as the CPU ran it puts the drafter on the card.
                ModelProfile cheap = rec;
                record_drafter_pass(false, cfg.spec.draft_max, 0.0005, cheap.knobs);
                const Plan cheap_host = plan_run(cfg, r16, cheap, unseen, PlanRequest{}, PlannerPolicy::defaults());
                hd = find(cheap_host, "drafter-on-devices");
                check(hd && hd->value == "false" && !cheap_host.config.spec.drafter_on_devices,
                      "draft home, a host pass measured below what the cache it takes serves: the host",
                      hd ? hd->reason : "no decision");
                ModelProfile slow = rec;
                record_drafter_pass(false, cfg.spec.draft_max, 0.020, slow.knobs);
                r16.host_wide_matmul_gibs = 0.0; // the price alone would say the host
                const Plan slow_host = plan_run(cfg, r16, slow, unseen, PlanRequest{}, PlannerPolicy::defaults());
                hd = find(slow_host, "drafter-on-devices");
                check(hd && hd->value == "true" && slow_host.config.spec.drafter_on_devices,
                      "draft home, a host pass measured at 20 ms: on the card, whatever the price said",
                      hd ? hd->reason : "no decision");

                // A rented 8 GB card (Flash-Next, a 345 MiB DFlash drafter typed): the fitter gives the card no
                // layer's experts, and the cache is the 2 GiB it leaves free. The draft's old charge (its whole
                // context and its weights) left the tier nothing, and the plan fell to the fitter's placement with
                // the experts read from the mapping, at half the decode without the drafter. What the card holds
                // for the draft whatever its home comes out of the cache, and the cache stays.
                {
                    HardwareProfile r8 = card;
                    r8.devices[0].memory_total = 8 * GiB;
                    r8.devices[0].memory_free = 7 * GiB;
                    Placement eight = unseen;
                    eight.host_expert_layers.clear();
                    for (uint32_t il = 0; il < model.n_layer; ++il)
                        eight.host_expert_layers.push_back(il);
                    eight.override_patterns = eight.all_expert_patterns;
                    eight.device_bytes = 3 * GiB + 300 * MiB;
                    eight.device_spare = {{gpu.name, 2 * GiB}};
                    RunConfig plain = cfg;
                    plain.spec = SpecConfig{};
                    const Plan none = plan_run(plain, r8, fn, eight, PlanRequest{}, PlannerPolicy::defaults());
                    const Plan typed = plan_run(cfg, r8, fn, eight, PlanRequest{}, PlannerPolicy::defaults());
                    hd = find(typed, "drafter-on-devices");
                    check(
                        none.config.moe.device_cache_mb > 0 && typed.config.moe.device_cache_mb > 0 &&
                            typed.config.moe.device_cache_mb < none.config.moe.device_cache_mb && hd,
                        "draft home, an 8 GB card with a drafter typed: the device cache stays, the drafter seated or "
                        "declined beside it",
                        std::to_string(none.config.moe.device_cache_mb) + " -> " +
                            std::to_string(typed.config.moe.device_cache_mb) + " MiB, " +
                            (hd ? hd->reason : "no decision"));
                }
            }
        }

        // A draft file goes on the device that computes it fastest whatever side serves (place_draft_file).
        // Beside the cache with a routing record, the cache's bytes are weighed against the faster pass:
        // where a verify would miss most of what it reads at the cache that is left, the draft drafts on
        // the host; where the curve is flat there, the cache gives them.
        {
            ModelProfile drafted = model;
            drafted.draft_file_bytes = 2 * GiB;
            drafted.hit_curve.measured = true;
            drafted.hit_curve.decode_tokens = 256;
            drafted.hit_curve.points = {{0, 0.0}, {1 * MiB, 0.9}, {model.expert_bytes, 0.95}};
            RunConfig cfg = base_cfg();
            cfg.spec.source = DraftSource::drafter;
            cfg.spec.drafter_file = "drafter.gguf";
            const uint32_t w = (uint32_t) (1 + cfg.spec.draft_max);
            VerifyCurve steep;
            steep.width = w;
            steep.bytes_per_step = 4 * model.token_cycle_bytes;
            steep.curve.measured = true;
            steep.curve.points = {{0, 0.0}, {8 * GiB, 0.0}, {9 * GiB, 0.99}};
            drafted.verify_curves = {steep};
            ModelProfile timed_host = drafted; // the host's pass measured: the host is a choice it can make
            record_drafter_pass(false, cfg.spec.draft_max, 0.030, timed_host.knobs);
            const Plan lose = plan_run(cfg, card, timed_host, half, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * hd = find(lose, "drafter-on-devices");
            check(hd && hd->value == "false" && !lose.config.spec.drafter_on_devices &&
                      lose.config.moe.device_cache_mb == (int) (9 * 1024),
                  "draft home, the cache's bytes serve more than the faster pass saves: the host, the cache whole",
                  hd ? hd->reason : "no decision");
            VerifyCurve flat = steep;
            flat.curve.points = {{0, 0.0}, {1 * MiB, 0.99}};
            drafted.verify_curves = {flat};
            const Plan win = plan_run(cfg, card, drafted, half, PlanRequest{}, PlannerPolicy::defaults());
            hd = find(win, "drafter-on-devices");
            check(hd && hd->value == "true" && win.config.spec.drafter_on_devices &&
                      win.config.moe.device_cache_mb == (int) (7 * 1024),
                  "draft home, the faster pass worth more than the bytes: on the card, out of the cache",
                  hd ? hd->reason : "no decision");
        }

        // Beside the fitter's layers (the side measured faster here): on the card in the room the plan
        // leaves free, or, short of it, in room whole layers' experts give by moving to the host, where the
        // faster pass is worth more than what a verify then reads on the host. Measured on a rented 32 GB
        // card: a draft model the plan left on the host there cost 10-15 ms of a 5.9 ms step.
        {
            ModelProfile drafted = model;
            drafted.draft_file_bytes = 1 * GiB;
            drafted.drafter.n_block = 1;
            drafted.knobs.device_cache_tps = 1.6;
            drafted.knobs.no_device_cache_tps = 30.0;
            RunConfig cfg = base_cfg();
            cfg.spec.source = DraftSource::drafter;
            cfg.spec.drafter_file = "drafter.gguf";
            Placement roomy = half;
            roomy.fitted_with_draft = true;
            roomy.device_spare = {{gpu.name, 4 * GiB}};
            const Plan fits = plan_run(cfg, card, drafted, roomy, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * hd = find(fits, "drafter-on-devices");
            check(fits.config.moe.device_cache_mb == 0 && hd && hd->value == "true" &&
                      fits.config.spec.drafter_on_devices && fits.config.buft_overrides.size() == 24 &&
                      fits.config.spec.draft_device.empty() && validate(fits.config).ok,
                  "draft home, the fitter's side with room on the card: on the card, no layer moved",
                  hd ? hd->reason : "no decision");

            Placement full = roomy;
            full.device_spare.clear();
            const Plan moved = plan_run(cfg, card, drafted, full, PlanRequest{}, PlannerPolicy::defaults());
            hd = find(moved, "drafter-on-devices");
            check(moved.config.moe.device_cache_mb == 0 && hd && hd->value == "true" &&
                      moved.config.spec.drafter_on_devices && moved.config.buft_overrides.size() > 24 &&
                      moved.placement.host_expert_layers.size() == moved.config.buft_overrides.size() &&
                      validate(moved.config).ok,
                  "draft home, the fitter's side with no room: layers' experts move to the host to make it",
                  hd ? hd->reason : "no decision");

            // A draft the fitter could not measure: nothing of it is in the placement, so the plan charges it
            // whole from its file and header, its compute too, which the placement of a measured one holds. The rows of
            // its layers' input the target keeps for it are allocated after both contexts, so no measurement holds them
            // and both are charged them.
            {
                ModelProfile read = drafted;
                read.drafter.target_layers = 5;
                read.n_embd = 2048;
                Placement unseen = full;
                unseen.fitted_with_draft = false;
                unseen.device_context_bytes = 4 * GiB;
                unseen.device_compute_bytes = 2 * GiB;
                unseen.compute_width = 512;
                unseen.device_compute_per_token = 2 * MiB;
                Placement seen = unseen;
                seen.fitted_with_draft = true;
                const Plan whole = plan_run(cfg, card, read, unseen, PlanRequest{}, PlannerPolicy::defaults());
                const Plan part = plan_run(cfg, card, read, seen, PlanRequest{}, PlannerPolicy::defaults());
                const uint32_t dw_width = (uint32_t) std::max(1 + cfg.spec.draft_max, SpecConfig::draft_context_ubatch);
                const uint64_t want = read.draft_file_bytes + unseen.device_context_bytes / model.n_layer +
                                      unseen.device_compute_per_token * dw_width +
                                      4ull * 5 * 2048 * (uint64_t) cfg.n_ctx;
                const Decision * dw = find(whole, "drafter-on-devices");
                check(whole.config.spec.drafter_on_devices && part.config.spec.drafter_on_devices &&
                          whole.config.buft_overrides.size() >= part.config.buft_overrides.size() && dw &&
                          dw->reason.find(std::to_string(want >> 20) + " MiB of room") != std::string::npos,
                      "draft home, a draft the fitter could not measure: charged whole from its file",
                      dw ? dw->reason : "no decision");
                const uint64_t want_part = read.draft_file_bytes + seen.device_context_bytes / model.n_layer +
                                           4ull * 5 * 2048 * (uint64_t) cfg.n_ctx;
                dw = find(part, "drafter-on-devices");
                check(dw && dw->reason.find(std::to_string(want_part >> 20) + " MiB of room") != std::string::npos,
                      "draft home, a measured draft: charged the target's rows it reads beside its weights and KV",
                      dw ? dw->reason : "no decision");
            }

            // A host nearly as fast on dense weights and slow on experts: the pass saves less than what a
            // verify would read on the host, so the draft stays there and the layers where they are.
            HardwareProfile even = card;
            even.host_dense_gibs = 850.0;
            even.host_expert_gibs = 20.0;
            even.devices[0].dense_gibs = 881.0;
            even.devices[0].expert_gibs = 881.0;
            ModelProfile host_timed = drafted; // measured on the host at what its weights price it at
            record_drafter_pass(false, cfg.spec.draft_max, 0.00118, host_timed.knobs);
            const Plan kept = plan_run(cfg, even, host_timed, full, PlanRequest{}, PlannerPolicy::defaults());
            hd = find(kept, "drafter-on-devices");
            check(kept.config.moe.device_cache_mb == 0 && hd && hd->value == "false" &&
                      !kept.config.spec.drafter_on_devices && kept.config.buft_overrides.size() == 24,
                  "draft home, the fitter's side, the move costs more than the pass saves: the host",
                  hd ? hd->reason : "no decision");

            // The caller's placement stands, either way.
            PlanRequest pinned;
            pinned.pinned.push_back("drafter-on-devices");
            const Plan mine = plan_run(cfg, card, drafted, full, pinned, PlannerPolicy::defaults());
            check(!find(mine, "drafter-on-devices") && !mine.config.spec.drafter_on_devices &&
                      mine.config.buft_overrides.size() == 24,
                  "draft home, pinned off: the host, nothing moved");

            // Two cards: the one that computes dense weights faster is named, and only it.
            HardwareProfile two = card;
            ComputeDevice slow = two.devices[0];
            slow.name = "slow0";
            slow.memory_bandwidth_gibs = 300.0;
            two.devices.push_back(slow);
            Placement both = roomy;
            both.device_split = {{"slow0", 10}, {gpu.name, (uint32_t) model.n_layer + 1 - 10}};
            both.device_spare = {{"slow0", 4 * GiB}, {gpu.name, 4 * GiB}};
            const Plan named = plan_run(cfg, two, drafted, both, PlanRequest{}, PlannerPolicy::defaults());
            check(named.config.spec.drafter_on_devices && named.config.spec.draft_device == gpu.name &&
                      validate(named.config).ok,
                  "draft home, two cards: the faster one is named", named.config.spec.draft_device);

            // A draft model paired with the model, armed by the draft decision: the same home.
            ModelProfile paired = drafted;
            paired.draft_file_bytes = 0;
            paired.drafter.path = "/m/drafter.gguf";
            paired.drafter.bytes = 1 * GiB;
            paired.drafter.target_layers = 5;
            paired.n_embd = 2048;
            paired.hit_curve.measured = true;
            paired.hit_curve.decode_tokens = 256;
            paired.hit_curve.points = {{0, 0.0}, {1 * MiB, 0.9}, {model.expert_bytes, 0.95}};
            PlanRequest keep;
            keep.measure_knobs = true;
            Placement big_spare = half;
            big_spare.device_spare = {{gpu.name, 8 * GiB}};
            const Plan armed = plan_run(base_cfg(), card, paired, big_spare, keep, PlannerPolicy::defaults());
            check(armed.config.spec.is_drafter() && armed.config.spec.drafter_on_devices &&
                      armed.config.trial.spec_side == KnobTrialConfig::spec_side_drafter &&
                      find(armed, "drafter-on-devices") && validate(armed.config).ok,
                  "draft home, a paired draft model on the fitter's side: armed on the card",
                  find(armed, "spec") ? find(armed, "spec")->reason : std::string("no spec decision"));
            // No room beside the plan: the plan made again with it armed moves layers' experts for it, and
            // that plan is the one that serves.
            const Plan made = plan_run(base_cfg(), card, paired, half, keep, PlannerPolicy::defaults());
            check(made.config.spec.is_drafter() && made.config.spec.drafter_on_devices &&
                      made.config.trial.spec_side == KnobTrialConfig::spec_side_drafter &&
                      made.config.buft_overrides.size() > 24 && find(made, "spec") && validate(made.config).ok,
                  "draft home, a paired draft model with no room: armed on the card, layers' experts moved",
                  std::to_string(made.config.buft_overrides.size()) + " overrides");
        }

        // A device expert cache warmed at load from the model's routing record, where its cold misses are
        // first touches and the fill costs no more than they would; the load that times the cache side is
        // warm too, so the side is timed as it serves.
        {
            const auto with_record = [&](double hit, uint64_t set) {
                ModelProfile w = model;
                w.hit_curve.measured = true;
                w.hit_curve.decode_tokens = 256;
                w.hit_curve.points = {{0, 0.0}, {1 * MiB, hit}};
                auto keys = std::make_shared<std::vector<uint32_t>>();
                const uint64_t each = 4 * MiB;
                for (uint64_t b = each, i = 0; b <= set; b += each, ++i) {
                    keys->push_back((uint32_t) ((i % model.n_layer) << 16 | (i / model.n_layer)));
                    w.hottest.cum_bytes.push_back(b);
                }
                w.hottest.keys = keys;
                return w;
            };
            const uint64_t routed = model.group(WeightGroup::Experts).bytes_per_token;
            // Cold, 2% of 256 tokens' experts missed: fewer bytes than the record decoded, so first touches.
            const ModelProfile touches = with_record(0.98, std::max<uint64_t>(8 * GiB, 6 * routed));
            const Plan on = plan_run(base_cfg(), card, touches, half, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dw = find(on, "device-cache-warm");
            check(on.config.moe.device_cache_mb > 0 && on.config.moe.device_cache_warm &&
                      on.config.moe.device_cache_warm_experts == touches.hottest.keys && dw && dw->value == "on" &&
                      on.config.trial.device_tier == 1,
                  "cache warm: first touches, the cache side's timed load starts warm", dw ? dw->reason : "none");
            // Half of them missed, from a small decoded set: the misses are the cache's size.
            const ModelProfile capacity = with_record(0.5, 64 * MiB);
            const Plan size = plan_run(base_cfg(), card, capacity, half, PlanRequest{}, PlannerPolicy::defaults());
            dw = find(size, "device-cache-warm");
            check(!size.config.moe.device_cache_warm && !size.config.moe.device_cache_warm_experts && dw &&
                      dw->value == "off",
                  "cache warm: misses of a cache too small for its routing, no warm", dw ? dw->reason : "none");
            // The last warm here filled far slower than the probed miss path: the misses move the same bytes
            // from the same place, so they would have cost that too, and the warm stays.
            ModelProfile slow = touches;
            slow.knobs.warm_experts = 100;
            slow.knobs.warm_s = 60.0;
            const Plan sl = plan_run(base_cfg(), card, slow, half, PlanRequest{}, PlannerPolicy::defaults());
            dw = find(sl, "device-cache-warm");
            check(sl.config.moe.device_cache_warm && dw && dw->source == Source::Measured,
                  "cache warm: first touches, a fill measured slower than the probed misses still made",
                  dw ? dw->reason : "none");
            // Half of the cold misses first touches: the fill pays for all its bytes and saves half, unless it
            // was measured cheaper than the misses' path.
            const ModelProfile part = with_record(0.98, (uint64_t) (0.02 * 256 * (double) routed / 2));
            const Plan pa = plan_run(base_cfg(), card, part, half, PlanRequest{}, PlannerPolicy::defaults());
            dw = find(pa, "device-cache-warm");
            check(!pa.config.moe.device_cache_warm && dw && dw->value == "off",
                  "cache warm: half the misses first touches, priced on their path: no warm", dw ? dw->reason : "none");
            ModelProfile part_slow = part;
            part_slow.knobs.warm_experts = 100;
            part_slow.knobs.warm_s = 60.0;
            const Plan ps = plan_run(base_cfg(), card, part_slow, half, PlanRequest{}, PlannerPolicy::defaults());
            check(!ps.config.moe.device_cache_warm, "cache warm: half the misses first touches, a slow fill: no warm");
            ModelProfile part_fast = part;
            part_fast.knobs.warm_experts = (int) part.hottest.cum_bytes.size();
            part_fast.knobs.warm_s = 1e-6;
            const Plan pf = plan_run(base_cfg(), card, part_fast, half, PlanRequest{}, PlannerPolicy::defaults());
            dw = find(pf, "device-cache-warm");
            check(pf.config.moe.device_cache_warm && dw && dw->source == Source::Measured,
                  "cache warm: half the misses first touches, a fill measured cheaper than them: warmed",
                  dw ? dw->reason : "none");
            // A cache lent to a prompt empties before the first answer.
            RunConfig lend = base_cfg();
            lend.moe.device_cache_lend = true;
            PlanRequest lent;
            lent.pinned = {"device-cache-lend"};
            const Plan le = plan_run(lend, card, touches, half, lent, PlannerPolicy::defaults());
            check(le.config.moe.device_cache_mb > 0 && !le.config.moe.device_cache_warm,
                  "cache warm: a cache lent to prompts is not warmed");
            // The caller's choice stands; set on, the record's list is what it warms with.
            RunConfig mine = base_cfg();
            mine.moe.device_cache_warm = true;
            PlanRequest pinned;
            pinned.pinned = {"device-cache-warm"};
            const Plan pi = plan_run(mine, card, capacity, half, pinned, PlannerPolicy::defaults());
            check(pi.config.moe.device_cache_warm && pi.config.moe.device_cache_warm_experts == capacity.hottest.keys &&
                      !find(pi, "device-cache-warm"),
                  "cache warm: pinned on, the record's experts are what it warms with");
            // A draft armed by the caller changes neither: each draft source warms as the plain run does.
            for (DraftSource src : {DraftSource::ngram, DraftSource::mtp, DraftSource::drafter}) {
                RunConfig drafted = base_cfg();
                drafted.spec.source = src;
                drafted.spec.draft_max = 3;
                PlanRequest typed;
                typed.pinned = {"spec"};
                const Plan dp = plan_run(drafted, card, touches, half, typed, PlannerPolicy::defaults());
                dw = find(dp, "device-cache-warm");
                check(dp.config.moe.device_cache_mb > 0 && dp.config.moe.device_cache_warm && dw && dw->value == "on",
                      std::string("cache warm: under a ") + drafted.spec.source_name() + " draft, warmed as plain",
                      dw ? dw->reason : "no decision, cache " + std::to_string(dp.config.moe.device_cache_mb));
            }
            // No record: nothing to warm with, and nothing said.
            const Plan none = plan_run(base_cfg(), card, model, half, PlanRequest{}, PlannerPolicy::defaults());
            check(!none.config.moe.device_cache_warm && !find(none, "device-cache-warm"),
                  "cache warm: no record, no warm");
        }

        // The projector goes on the device with every layer: its bytes come off the card's spare
        // before the cache does, and the host's ledger has no row for it.
        {
            ModelProfile seeing = model;
            seeing.projector_bytes = 1 * GiB;
            const Plan v = plan_run(base_cfg(), card, seeing, half, PlanRequest{}, PlannerPolicy::defaults());
            check(v.config.moe.device_cache_mb == (int) (8 * 1024) && !ledger_row(v, LedgerKind::Projector),
                  "device tier, projector: the device cache is smaller by it, and the host holds none",
                  std::to_string(v.config.moe.device_cache_mb) + " MiB");

            // The fitter reserved its room before placing layers: the spare already excludes it and
            // the device's bytes include it, so the tier charges it no second time.
            Placement reserved = half;
            reserved.device_beside_bytes = 1 * GiB;
            reserved.device_bytes += 1 * GiB;
            const Plan r = plan_run(base_cfg(), card, seeing, reserved, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * pn = find(r, "placement");
            check(r.config.moe.device_cache_mb == (int) (9 * 1024) && !ledger_row(r, LedgerKind::Projector),
                  "device tier, projector reserved by the fitter: the cache is whole, charged once, no host row",
                  std::to_string(r.config.moe.device_cache_mb) + " MiB");
            // The experts' bytes became the cache: what the device still holds is the dense part and
            // the projector, once.
            check(pn && pn->reason.find("on devices " + std::to_string(4 * 1024) + " MiB") != std::string::npos,
                  "device tier, projector reserved by the fitter: the placement counts it on the device",
                  pn ? pn->reason : "none");

            // A partial placement, the common case on a small card: fewer layers than the model has,
            // so no tier is armed, and the projector is still the device's, through the fitter's
            // reservation alone - nowhere else charges it.
            Placement part = reserved;
            part.n_gpu_layers = (int32_t) model.n_layer - 8;
            const Plan q = plan_run(base_cfg(), card, seeing, part, PlanRequest{}, PlannerPolicy::defaults());
            pn = find(q, "placement");
            check(q.config.moe.device_cache_mb == 0 && !ledger_row(q, LedgerKind::Projector) &&
                      q.config.n_gpu_layers == part.n_gpu_layers,
                  "device tier, partial placement with a projector: no tier, no host row, the fitter's layers stand",
                  std::to_string(q.config.moe.device_cache_mb) + " MiB, " + std::to_string(q.config.n_gpu_layers) +
                      " layers");
            check(pn && pn->reason.find("on devices " + std::to_string(13 * 1024) + " MiB") != std::string::npos,
                  "device tier, partial placement with a projector: counted on the device once",
                  pn ? pn->reason : "none");
            // And the plan says why no cache was armed, rather than saying nothing.
            const Decision * dq = find(q, "device-cache-mb");
            check(dq && dq->value == "0" && dq->source == Source::Derived &&
                      dq->reason.find("dense parts are on the host") != std::string::npos,
                  "device tier, partial placement: the plan says the dense parts are not all on the device",
                  dq ? dq->reason : "no decision");

            // One slot short is partial too. llama.cpp counts n_layer + 1 slots, the output last, and
            // fills the devices from the top: n_layer of them leaves the first block on the host,
            // dense part and all, so a cache on the device would be crossed to on every token.
            Placement one_short = reserved;
            one_short.n_gpu_layers = (int32_t) model.n_layer;
            const Plan os = plan_run(base_cfg(), card, seeing, one_short, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * ds = find(os, "device-cache-mb");
            check(os.config.moe.device_cache_mb == 0 && ds && ds->value == "0" &&
                      ds->reason.find("dense parts are on the host") != std::string::npos,
                  "device tier, one slot short: the first block's dense part is on the host, so no tier",
                  ds ? std::to_string(os.config.moe.device_cache_mb) + " MiB: " + ds->reason : "no decision");

            // A device whose memory is the host's: the fitter's placement is set aside, and the
            // projector is a row of the host's ledger, as on a machine with no device at all.
            Placement aside;
            aside.shared_memory_placement = true;
            aside.device_bytes = 3 * GiB;
            const Plan sh = plan_run(base_cfg(), phone(), seeing, aside, PlanRequest{}, PlannerPolicy::defaults());
            const LedgerRow * pr = ledger_row(sh, LedgerKind::Projector);
            check(pr && pr->bytes == 1 * GiB && sh.config.moe.device_cache_mb == 0,
                  "shared-memory device, projector: a host row of its size, no device cache");
        }

        // A device no faster at the experts than the host: the fastest processor is the host, and the
        // fitter's placement stands.
        HardwareProfile even = card;
        even.devices[0].memory_bandwidth_gibs = 70.0;
        const Plan level = plan_on(even, half, PlanRequest{});
        d = find(level, "device-cache-mb");
        check(d && d->value == "0" && level.config.moe.device_cache_mb == 0 && level.config.buft_overrides.size() == 24,
              "device tier, device no faster: the fitter's placement stands", d ? d->reason : "none");

        // Where the cores are slow against the link, the cache wins even on the linear credit: every
        // layer's experts go to the host, and the bytes they held become the cache.
        HardwareProfile slow_cores = card;
        slow_cores.host_bandwidth_gibs = 4.0;
        const Plan tier = plan_on(slow_cores, half, PlanRequest{});
        d = find(tier, "device-cache-mb");
        check(d && d->source == Source::Measured && tier.config.moe.device_cache_mb == (int) (9 * 1024),
              "device tier, cache faster: the expert bytes the fitter placed become the cache",
              std::to_string(tier.config.moe.device_cache_mb));
        check(tier.config.buft_overrides.size() == model.n_layer && tier.config.n_gpu_layers == half.n_gpu_layers,
              "device tier, cache faster: every layer stays on the card and every layer's experts on the host");
        check(!tier.config.prefill.enabled(), "device tier, cache faster: no prefill device beside it");
        // The server's own default overlap, not asked for, is turned off where the cache is armed:
        // left on, the session refused the pair and every server load failed (a 16 GB card).
        {
            RunConfig srv = base_cfg();
            srv.moe.overlap = true;
            const Plan sp = plan_run(srv, slow_cores, model, half, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * od = find(sp, "overlap");
            check(sp.config.moe.device_cache_mb > 0 && !sp.config.moe.overlap && od && od->value == "off" &&
                      validate(sp.config).ok,
                  "device tier, a front-end's default overlap: off beside the cache", od ? od->reason : "none");
        }
        check(validate(tier.config).ok, "device tier, cache faster: a valid config", validate(tier.config).error);

        // Decided by calculation: each side at its measurement where a load timed it, at its price from
        // the probed rates otherwise; the load serves the faster and times its own decode as it serves
        // (MeasuredKnobs::device_cache_tps). No load is opened to try a side.
        {
            const auto tier_on = [&](const HardwareProfile & h, const MeasuredKnobs & k) {
                ModelProfile mm = model;
                mm.knobs = k;
                return plan_run(base_cfg(), h, mm, half, PlanRequest{}, PlannerPolicy::defaults());
            };
            // Nothing measured: the cache is priced far past the fitter's ceiling (13.4 tok/s: its 24
            // host layers' experts, 291.5 MiB a token, at the host's 4 GiB/s, the rest at the card's 881).
            check(tier.config.trial.device_tier == 1,
                  "device tier, nothing measured: the cache is priced faster, served, and timed as it serves",
                  std::to_string(tier.config.trial.device_tier));
            // The same machine over a link that makes every miss the whole token: the fitter's
            // placement is priced faster, so it is the first load's, with no load spent on the cache.
            HardwareProfile dial_up = slow_cores;
            dial_up.devices[0].upload_gibs = 0.05;
            dial_up.devices[0].upload_host_buffer_gibs = 0.0;
            const Plan fitter_first = tier_on(dial_up, MeasuredKnobs{});
            const Decision * e = find(fitter_first, "device-cache-mb");
            check(fitter_first.config.moe.device_cache_mb == 0 && fitter_first.config.trial.device_tier == 0 &&
                      fitter_first.config.buft_overrides.size() == 24 && e && e->source == Source::Derived &&
                      e->reason.find("priced from the probed rates") != std::string::npos,
                  "device tier, nothing measured, misses too slow to upload: the fitter's placement is served first",
                  e ? e->reason : "no decision");
            check(validate(fitter_first.config).ok, "device tier, the fitter's placement first: a valid config",
                  validate(fitter_first.config).error);

            // The cache measured on a load at 1.6 tok/s, under the fitter's price by the margin: the
            // next load serves the fitter's placement and times it.
            MeasuredKnobs once;
            once.device_cache_tps = 1.6;
            const Plan second = tier_on(slow_cores, once);
            e = find(second, "device-cache-mb");
            check(second.config.moe.device_cache_mb == 0 && second.config.trial.device_tier == 0 &&
                      second.config.buft_overrides.size() == 24 && e && e->source == Source::Derived &&
                      e->reason.find("1.60 tok/s with a device cache (measured on a load here) against 6.7") !=
                          std::string::npos,
                  "device tier, the cache measured under the fitter's price: the fitter's placement is served",
                  e ? e->reason : "no decision");
            // A load that drafts serves the side a load without drafts would: these rules serve their
            // measured or priced side and only time it, so drafting changes nothing in what is served (the
            // session records no rate from it, record_side_rate). The side stays named: a failed open still
            // counts against it (record_side_unviable).
            for (const MeasuredKnobs & k : {MeasuredKnobs{}, once}) {
                ModelProfile mm = model;
                mm.knobs = k;
                RunConfig drafting = base_cfg();
                drafting.spec.source = DraftSource::ngram;
                PlanRequest typed;
                typed.pinned = {"spec"};
                const Plan plain = plan_run(base_cfg(), slow_cores, mm, half, typed, PlannerPolicy::defaults());
                const Plan dr = plan_run(drafting, slow_cores, mm, half, typed, PlannerPolicy::defaults());
                check(dr.config.spec.is_ngram() && dr.config.moe.device_cache_mb == plain.config.moe.device_cache_mb &&
                          dr.config.buft_overrides.size() == plain.config.buft_overrides.size() &&
                          dr.config.n_ubatch == plain.config.n_ubatch &&
                          dr.config.n_gpu_layers == plain.config.n_gpu_layers &&
                          dr.config.trial.device_tier == plain.config.trial.device_tier &&
                          dr.config.trial.width_side == plain.config.trial.width_side,
                      std::string("device tier, a drafting load: the side a load without drafts would serve (") +
                          (k.device_cache_tps > 0.0 ? "the cache timed" : "nothing timed") + ")",
                      std::to_string(dr.config.moe.device_cache_mb) + " vs " +
                          std::to_string(plain.config.moe.device_cache_mb));
            }
            check(validate(second.config).ok, "device tier, second load: a valid config",
                  validate(second.config).error);
            // The placement is priced at half its ceiling (6.7 tok/s), what such placements were measured
            // to reach. Measured at 20, or at 15, the cache is past it: it stays, nothing is timed again,
            // and no load runs the slower side. At 5 (5.5 with the margin) the placement's price is past it.
            for (double tps : {20.0, 15.0}) {
                MeasuredKnobs fast;
                fast.device_cache_tps = tps;
                const Plan untimed = tier_on(slow_cores, fast);
                e = find(untimed, "device-cache-mb");
                check(untimed.config.moe.device_cache_mb > 0 && untimed.config.trial.device_tier == -1 && e &&
                          e->reason.find("not past the 10% margin") != std::string::npos && validate(untimed.config).ok,
                      "device tier, the cache measured past the fitter's price: kept, the other side never opened",
                      e ? e->reason : "no decision");
            }

            MeasuredKnobs under;
            under.device_cache_tps = 5.0;
            check(tier_on(slow_cores, under).config.trial.device_tier == 0,
                  "device tier, the cache measured under the fitter's price by the margin: the fitter's placement");

            // A cache measured at 5.8 (6.4 with the margin) is under the placement's 6.7 where the host
            // holds the experts the fitter leaves it. On a host whose memory does not, they stream, a
            // token also waits on flash for them, and the placement's price with those reads is no
            // longer past the cache. Priced on compute alone, an 8 GB card served the fitter's placement
            // for a load at 3.5 tok/s where its price said 11.
            MeasuredKnobs near_cache;
            near_cache.device_cache_tps = 5.8;
            HardwareProfile tight_host = slow_cores;
            tight_host.residency_budget = 3 * GiB;
            const Plan streams = tier_on(tight_host, near_cache);
            e = find(streams, "device-cache-mb");
            check(tier_on(slow_cores, near_cache).config.trial.device_tier == 0 &&
                      streams.config.moe.device_cache_mb > 0 && streams.config.trial.device_tier == -1,
                  "device tier, the fitter's experts stream on this host: its flash reads are in its price",
                  e ? e->reason : "no decision");

            MeasuredKnobs lost = once;
            lost.no_device_cache_tps = 3.94; // the fitter's placement decoded 2.5x faster
            const Plan third = tier_on(slow_cores, lost);
            e = find(third, "device-cache-mb");
            check(third.config.moe.device_cache_mb == 0 && third.config.trial.device_tier == -1 &&
                      third.config.buft_overrides.size() == 24 && e && e->source == Source::Measured &&
                      e->reason.find("1.60 tok/s with a device cache (measured on a load here) against 3.94") !=
                          std::string::npos,
                  "device tier, the fitter's placement measured faster: it is kept, and the plan says by how much",
                  e ? e->reason : "no decision");
            // The fitter's placement measured, the cache only priced: its price past the measurement by
            // the margin brings the cache back, timed as it serves.
            MeasuredKnobs fitter_only;
            fitter_only.no_device_cache_tps = 30.0;
            const Plan back = tier_on(slow_cores, fitter_only);
            check(back.config.moe.device_cache_mb > 0 && back.config.trial.device_tier == 1,
                  "device tier, the fitter's placement measured under the cache's price: the cache, timed");

            MeasuredKnobs won;
            won.device_cache_tps = 17.5;
            won.no_device_cache_tps = 9.9;
            const Plan kept = tier_on(slow_cores, won);
            e = find(kept, "device-cache-mb");
            check(kept.config.moe.device_cache_mb > 0 && kept.config.trial.device_tier == -1 && e &&
                      e->reason.find("17.50 tok/s with a device cache (measured on a load here)") != std::string::npos,
                  "device tier, the cache measured faster: armed, nothing timed again", e ? e->reason : "no decision");

            MeasuredKnobs tie;
            tie.device_cache_tps = 10.0;
            tie.no_device_cache_tps = 10.5; // inside the margin: the cache holds
            const Plan held = tier_on(slow_cores, tie);
            check(held.config.moe.device_cache_mb > 0 && held.config.trial.device_tier == -1,
                  "device tier, the two inside the margin: the cache holds");

            // A request is its prompt too. A card's cache computes a wide pass from the host's experts: on
            // a rented 16 GB card it decoded 52 tok/s against the fitter's 56.8, and computed a 4612-token
            // prompt at 1252 tok/s against 1896. Inside the decode's margin the cache holds; weighed on
            // this machine's long prompts the fitter's placement serves a request sooner, on short prompts
            // the decode decides. With only the cache's prompt timed, or the two timed on prompts of unlike
            // length, the decode decides too, and no load is opened to time a prompt.
            {
                MeasuredKnobs agent;
                agent.device_cache_tps = 52.0;
                agent.no_device_cache_tps = 56.8;
                agent.mix_requests = 1000;
                agent.mix_gen_tokens = 300.0;
                agent.mix_wide_prompt_tokens = 4096.0;
                check(tier_on(slow_cores, agent).config.moe.device_cache_mb > 0,
                      "device tier, no prompt timed: the decode's margin keeps the cache");
                agent.device_cache_prompt_tps = 1252.0;
                agent.device_cache_prompt_at = 4612.0;
                const Plan one = tier_on(slow_cores, agent);
                check(one.config.moe.device_cache_mb > 0 && one.config.trial.device_tier == -1,
                      "device tier, only the cache's prompt timed: the decode decides, no load opened to time one");
                agent.no_device_cache_prompt_tps = 1896.0;
                agent.no_device_cache_prompt_at = 40.0;
                check(tier_on(slow_cores, agent).config.moe.device_cache_mb > 0,
                      "device tier, the two prompts timed at unlike lengths: the decode decides");
                agent.no_device_cache_prompt_at = 4612.0;
                const Plan weighed = tier_on(slow_cores, agent);
                const Decision * dw = find(weighed, "device-cache-mb");
                check(weighed.config.moe.device_cache_mb == 0 && dw && dw->source == Source::Measured &&
                          dw->reason.find("a request here is") != std::string::npos,
                      "device tier, long prompts here: the fitter's placement serves a request sooner",
                      dw ? dw->reason : "no decision");
                agent.mix_gen_tokens = 400.0;
                agent.mix_wide_prompt_tokens = 40.0;
                check(tier_on(slow_cores, agent).config.moe.device_cache_mb > 0,
                      "device tier, short prompts here: the decode decides, the cache holds");
            }

            // The device cache's CPU share is a person's setting: the plan uploads every miss, names no
            // side for it, and says how to set it, on a machine where a price used to nominate one (a
            // host at 66 GiB/s behind a link at 3).
            {
                HardwareProfile slow_link = card;
                slow_link.devices[0].upload_gibs = 3.0;
                slow_link.devices[0].host_hop_seconds = 58e-6;
                const Plan uploaded = tier_on(slow_link, won);
                const Decision * sd = find(uploaded, "device-cache-cpu-share");
                check(uploaded.config.moe.device_cache_mb > 0 && uploaded.config.moe.device_cache_cpu_share == 0.0f &&
                          sd && sd->source == Source::Policy && sd->reason.find("sets it by hand") != std::string::npos,
                      "cpu share: never the plan's, every miss uploaded, and the plan says how to set it",
                      sd ? sd->reason : "no decision");
                PlanRequest pin_share;
                pin_share.pinned.push_back("device-cache-cpu-share");
                RunConfig with_share = base_cfg();
                with_share.moe.device_cache_cpu_share = 0.5f;
                ModelProfile mm = model;
                mm.knobs = won;
                const Plan asked = plan_run(with_share, slow_link, mm, half, pin_share, PlannerPolicy::defaults());
                check(asked.config.moe.device_cache_cpu_share == 0.5f,
                      "cpu share: a share the person set is kept as set");
            }

            // A caller who placed it is not measured against.
            PlanRequest pin;
            pin.pinned.push_back("device-cache-mb");
            const Plan pinned = plan_run(base_cfg(), slow_cores, model, half, pin, PlannerPolicy::defaults());
            check(pinned.config.trial.device_tier == -1, "device tier, pinned by the caller: nothing timed");

            // A side that failed to open here as often as a plan lets it loses; once is the machine's
            // moment, and the price still decides.
            MeasuredKnobs no_cache;
            no_cache.device_cache_unviable = 1;
            check(tier_on(slow_cores, no_cache).config.moe.device_cache_mb > 0,
                  "device tier, the cache failed to open once: still the plan's, on its price");
            no_cache.device_cache_unviable = MeasuredKnobs::unviable_max;
            const Plan fitter_kept = tier_on(slow_cores, no_cache);
            e = find(fitter_kept, "device-cache-mb");
            check(fitter_kept.config.moe.device_cache_mb == 0 && fitter_kept.config.trial.device_tier == -1 &&
                      fitter_kept.config.buft_overrides.size() == 24 && e && e->source == Source::Measured,
                  "device tier, the cache could not be opened: the fitter's placement, nothing timed",
                  e ? e->reason : "no decision");
            MeasuredKnobs no_fitter = once; // the cache measured under the ceiling, the other side unopenable
            no_fitter.no_device_cache_unviable = MeasuredKnobs::unviable_max;
            const Plan cache_kept = tier_on(slow_cores, no_fitter);
            e = find(cache_kept, "device-cache-mb");
            check(cache_kept.config.moe.device_cache_mb > 0 && cache_kept.config.trial.device_tier == -1 && e &&
                      e->reason.find("failed") != std::string::npos,
                  "device tier, the fitter's placement could not be opened: the cache, nothing timed",
                  e ? e->reason : "no decision");
        }

        // The device's rate unmeasured: nothing says it is the faster processor, and nothing moves.
        HardwareProfile no_rate = slow_cores;
        no_rate.devices[0].memory_bandwidth_gibs = 0.0;
        no_rate.devices[0].expert_gibs = 0.0;
        const Plan unpriced = plan_on(no_rate, half, PlanRequest{});
        d = find(unpriced, "device-cache-mb");
        check(d && d->value == "0" && unpriced.config.moe.device_cache_mb == 0 &&
                  unpriced.config.buft_overrides.size() == 24,
              "device tier, device rate unmeasured: the fitter's placement stands");

        // A shared pool has no second tier: the stage says nothing and changes nothing.
        HardwareProfile shared = slow_cores;
        shared.devices[0].shares_host_memory = Tri::Yes;
        const Plan on_shared = plan_on(shared, half, PlanRequest{});
        check(on_shared.config.moe.device_cache_mb == 0, "device tier, shared memory: no device cache");

        // With this model's own routing replayed, a cache holding half the expert set serves most of
        // the routed bytes (91% at half the set on a 125B model measured on such a card): the cache
        // wins on the same fast cores the linear credit lost on, and the plan says where its share came
        // from.
        ModelProfile routed = model;
        routed.hit_curve.measured = true;
        routed.hit_curve.decode_tokens = 256;
        routed.hit_curve.points = {
            {0, 0.0}, {model.expert_bytes / 4, 0.78}, {model.expert_bytes / 2, 0.91}, {model.expert_bytes, 1.0}};
        const Plan curve = plan_run(base_cfg(), card, routed, half, PlanRequest{}, PlannerPolicy::defaults());
        d = find(curve, "device-cache-mb");
        check(d && curve.config.moe.device_cache_mb > 0 &&
                  d->reason.find("from this model's own routing") != std::string::npos,
              "device tier, measured routing: the share is the model's own", d ? d->reason : "none");
        check(curve.config.buft_overrides.size() == model.n_layer,
              "device tier, measured routing: every layer's experts on the host");
        check(!curve.config.moe.record_unstreamed, "device tier, measured routing: nothing more to record");

        // Where the cache's misses come from: the backend's own host memory where it measured faster
        // past the margin and the host holds the copy, the file's mapping otherwise.
        {
            HardwareProfile hb = card;
            hb.devices[0].upload_host_buffer_gibs = 48.0;
            const Plan staged = plan_on(hb, half, PlanRequest{});
            const Decision * e = find(staged, "expert-host-buffer");
            check(staged.regime == Regime::Fits && staged.config.moe.expert_host_buffer == "discrete" && e &&
                      e->source == Source::Measured,
                  "expert host buffer: faster from the backend's host memory, and the copy fits",
                  e ? e->reason : "no decision");
            check(validate(staged.config).ok, "expert host buffer: a valid config", validate(staged.config).error);
            // The same card through a second, slower backend (#806: a Vulkan view of a CUDA card): the
            // first is the one llama.cpp runs, so the copy goes to its host memory, not the view's.
            {
                HardwareProfile dup = hb;
                dup.devices[0].physical_id = "0000:64:00.0";
                ComputeDevice view = dup.devices[0];
                view.name = "view";
                view.expert_gibs /= 2.0;
                view.memory_bandwidth_gibs /= 2.0;
                dup.devices.push_back(view);
                const Plan two_views = plan_on(dup, half, PlanRequest{});
                check(two_views.config.moe.expert_host_buffer == "discrete",
                      "expert host buffer: a card's second backend is never the one named",
                      two_views.config.moe.expert_host_buffer);
                // Every rule sees the card once: the same decisions, word for word, as with one backend.
                std::string differs;
                if (two_views.decisions.size() != staged.decisions.size())
                    differs = std::to_string(two_views.decisions.size()) + " decisions against " +
                              std::to_string(staged.decisions.size());
                for (size_t i = 0; differs.empty() && i < staged.decisions.size(); ++i) {
                    const Decision & a = staged.decisions[i];
                    const Decision & b = two_views.decisions[i];
                    if (a.knob != b.knob || a.value != b.value || a.reason != b.reason)
                        differs = a.knob + "=" + a.value + " against " + b.knob + "=" + b.value;
                }
                check(differs.empty() && two_views.config.moe.device_cache_mb == staged.config.moe.device_cache_mb,
                      "one card, two backends: the plan is the plan of the card alone", differs);
                // The same with the second backend the faster one inside the margin, and with no host
                // copy to name: every decision as with the card alone.
                const auto same_plan = [&](const HardwareProfile & alone, const HardwareProfile & twice) {
                    const Plan a = plan_on(alone, half, PlanRequest{});
                    const Plan b = plan_on(twice, half, PlanRequest{});
                    if (a.decisions.size() != b.decisions.size()) return std::string("decision count");
                    for (size_t i = 0; i < a.decisions.size(); ++i)
                        if (a.decisions[i].knob != b.decisions[i].knob ||
                            a.decisions[i].value != b.decisions[i].value ||
                            a.decisions[i].reason != b.decisions[i].reason)
                            return a.decisions[i].knob + "=" + a.decisions[i].value + " against " +
                                   b.decisions[i].knob + "=" + b.decisions[i].value;
                    return std::string();
                };
                HardwareProfile faster_view = dup;
                faster_view.devices.back().expert_gibs = dup.devices[0].expert_gibs * 1.05;
                faster_view.devices.back().memory_bandwidth_gibs = dup.devices[0].memory_bandwidth_gibs * 1.05;
                const std::string d1 = same_plan(hb, faster_view);
                check(d1.empty(), "one card, two backends, the second faster inside the margin: the card's plan", d1);
                HardwareProfile plain = card, plain_twice = card;
                plain.devices[0].physical_id = plain_twice.devices[0].physical_id = "0000:64:00.0";
                ComputeDevice plain_view = plain_twice.devices[0];
                plain_view.name = "view";
                plain_twice.devices.push_back(plain_view);
                const std::string d2 = same_plan(plain, plain_twice);
                check(d2.empty(), "one card, two backends, no host copy: the card's plan", d2);
            }
            // A tie is noise on a shared bus: the copy, the path the backend's uploads are built for, is
            // the first side; only a mapping faster by the margin keeps the experts in the mapping.
            hb.devices[0].upload_host_buffer_gibs = 25.0;
            const Plan level_hb = plan_on(hb, half, PlanRequest{});
            check(level_hb.config.moe.expert_host_buffer == "discrete",
                  "expert host buffer: inside the margin, the copy is the first side");
            hb.devices[0].upload_host_buffer_gibs = 15.0;
            const Plan slower_hb = plan_on(hb, half, PlanRequest{});
            check(slower_hb.config.moe.expert_host_buffer.empty(),
                  "expert host buffer: the mapping faster by the margin, the mapping stays");

            // Across loads. The device tier already measured, so the copy is the only side left to time.
            {
                ModelProfile seen = model;
                seen.knobs.device_cache_tps = 50.0;
                seen.knobs.no_device_cache_tps = 20.0;
                const auto staged_on = [&](double probe_hb, double with_copy, double without) {
                    HardwareProfile h = hb;
                    h.devices[0].upload_host_buffer_gibs = probe_hb;
                    ModelProfile m2 = seen;
                    m2.knobs.staging_tps = with_copy;
                    m2.knobs.no_staging_tps = without;
                    return plan_run(base_cfg(), h, m2, half, PlanRequest{}, PlannerPolicy::defaults());
                };
                // Nothing timed: the probe picks the first side and this load times it.
                const Plan first = staged_on(25.0, 0.0, 0.0);
                check(first.config.moe.expert_host_buffer == "discrete" && first.config.trial.staging_side == 1 &&
                          first.config.trial.device_tier == -1 && validate(first.config).ok,
                      "expert host buffer, nothing timed: the copy served and timed, one trial at a time",
                      validate(first.config).error);
                // A load that drafts times no side: it serves the side already timed and times nothing.
                {
                    HardwareProfile h = hb;
                    h.devices[0].upload_host_buffer_gibs = 25.0;
                    ModelProfile m2 = seen;
                    m2.knobs.staging_tps = 66.0;
                    RunConfig drafting = base_cfg();
                    drafting.spec.source = DraftSource::ngram;
                    const Plan dr = plan_run(drafting, h, m2, half, PlanRequest{}, PlannerPolicy::defaults());
                    check(dr.config.moe.expert_host_buffer == "discrete" && dr.config.trial.staging_side == -1,
                          "expert host buffer, a drafting load: the timed side served, nothing timed");
                }
                // A draft to time on the same load: the copy's side yields to the draft's, one side a load.
                {
                    ModelProfile headed = seen;
                    headed.has_mtp = true;
                    PlanRequest keep;
                    keep.measure_knobs = true;
                    const Plan both = plan_run(base_cfg(), hb, headed, half, keep, PlannerPolicy::defaults());
                    check(both.config.trial.spec_side >= 0 && both.config.trial.staging_side == -1 &&
                              validate(both.config).ok,
                          "expert host buffer, a draft timed on this load: the copy's side waits",
                          std::to_string(both.config.trial.spec_side) + " spec side, " +
                              std::to_string(both.config.trial.staging_side) + " staging side; " +
                              validate(both.config).error);
                }
                // A draft the loads already settled on: the plan drafts without timing it, and a drafting load
                // keeps no rate for the copy's side (record_side_rate), so the copy is not timed on it. Armed
                // anyway, that trial came back on every load and never closed.
                {
                    ModelProfile headed = seen;
                    headed.has_mtp = true;
                    headed.knobs.spec_tps = 90.0;
                    headed.knobs.no_spec_tps = 60.0;
                    PlanRequest keep;
                    keep.measure_knobs = true;
                    const Plan settled = plan_run(base_cfg(), hb, headed, half, keep, PlannerPolicy::defaults());
                    check(settled.config.spec.is_mtp() && settled.config.trial.spec_side == -1 &&
                              settled.config.trial.staging_side == -1 && validate(settled.config).ok,
                          "expert host buffer, a draft settled on: the copy is not timed on a load that drafts",
                          std::string(settled.config.spec.source_name()) + " draft, " +
                              std::to_string(settled.config.trial.spec_side) + " spec side, " +
                              std::to_string(settled.config.trial.staging_side) + " staging side");
                }
                // Discrete GPU Load 1: device_tier == 1, width_side, and staging_side all yield to MTP;
                // without MTP, device_tier == 1 remains; if MTP fails to open, replan falls back to the
                // undrafted device cache.
                {
                    RunConfig long_ctx = base_cfg();
                    long_ctx.n_ctx = 16384;
                    Placement wide = half;
                    wide.compute_width = 8192;
                    wide.device_compute_per_token = 1 * MiB;
                    wide.device_compute_bytes = (uint64_t) wide.compute_width * wide.device_compute_per_token;
                    wide.host_compute_per_token = 512 * KiB;
                    wide.raw_host_compute_bytes = (uint64_t) wide.compute_width * wide.host_compute_per_token;
                    HardwareProfile h = hb;
                    h.devices[0].upload_host_buffer_gibs = 25.0;
                    PlanRequest keep;
                    keep.measure_knobs = true;

                    ModelProfile l1_headed = model;
                    l1_headed.has_mtp = true;
                    const Plan l1 = plan_run(long_ctx, h, l1_headed, wide, keep, PlannerPolicy::defaults());
                    check(l1.config.moe.device_cache_mb > 0 && l1.config.spec.is_mtp() &&
                              l1.config.trial.spec_side == KnobTrialConfig::spec_side_head &&
                              l1.config.trial.device_tier == -1 && l1.config.trial.width_side == -1 &&
                              l1.config.trial.staging_side == -1 && validate(l1.config).ok,
                          "mtp load 1, discrete GPU: arms MTP immediately and clears device_tier/width/staging",
                          "cache=" + std::to_string(l1.config.moe.device_cache_mb) + " spec=" +
                              l1.config.spec.source_name() + " spec_side=" + std::to_string(l1.config.trial.spec_side) +
                              " tier=" + std::to_string(l1.config.trial.device_tier) +
                              " width=" + std::to_string(l1.config.trial.width_side) + " staging=" +
                              std::to_string(l1.config.trial.staging_side) + "; " + validate(l1.config).error);

                    ModelProfile l1_headless = model;
                    l1_headless.has_mtp = false;
                    const Plan headless = plan_run(long_ctx, h, l1_headless, wide, keep, PlannerPolicy::defaults());
                    check(headless.config.moe.device_cache_mb > 0 && !headless.config.spec.enabled() &&
                              headless.config.trial.device_tier == 1,
                          "mtp load 1, discrete GPU without head: device_tier == 1 stays armed",
                          "tier=" + std::to_string(headless.config.trial.device_tier));

                    ModelProfile l1_unviable = l1_headed;
                    l1_unviable.knobs.spec_unviable = MeasuredKnobs::unviable_max;
                    const Plan recover = plan_run(long_ctx, h, l1_unviable, wide, keep, PlannerPolicy::defaults());
                    check(recover.config.moe.device_cache_mb > 0 && !recover.config.spec.enabled() &&
                              recover.config.trial.device_tier == 1 && validate(recover.config).ok,
                          "mtp load 1, discrete GPU unviable draft: falls back to undrafted device cache",
                          "cache=" + std::to_string(recover.config.moe.device_cache_mb) +
                              " spec=" + recover.config.spec.source_name() + " tier=" +
                              std::to_string(recover.config.trial.device_tier) + "; " + validate(recover.config).error);
                }
                // The copy timed: the next load serves the mapping and times it.
                const Plan second = staged_on(25.0, 66.0, 0.0);
                check(second.config.moe.expert_host_buffer.empty() && second.config.trial.staging_side == 0 &&
                          validate(second.config).ok,
                      "expert host buffer, the copy timed: the mapping served and timed",
                      validate(second.config).error);
                // Every state the decisions timed across loads can be in, on every path a plan is handed
                // over by (one plan, and the --auto sequence that plans again): each load opens, so
                // it times at most one side, and so does the configuration it falls back to.
                {
                    int plans = 0, bad = 0, narrowed = 0;
                    std::string first_bad;
                    // The probed placement as wide as a long context's graph, the fitter's answers at
                    // every narrower width kept with the facts (no fitter runs here): a plan that narrows
                    // the graph is placed again at its width, as --auto does.
                    RunConfig long_ctx = base_cfg();
                    long_ctx.n_ctx = 16384;
                    const auto wide_at = [&](uint64_t per_token, bool head_on_host) {
                        Placement w = half;
                        // The output head left on the host: the devices' share then bounds the graph.
                        if (head_on_host) w.n_gpu_layers = (int32_t) model.n_layer;
                        w.compute_width = 8192;
                        w.device_compute_per_token = per_token;
                        w.device_compute_bytes = (uint64_t) w.compute_width * per_token;
                        w.host_compute_per_token = per_token / 2;
                        w.raw_host_compute_bytes = (uint64_t) w.compute_width * w.host_compute_per_token;
                        return w;
                    };
                    const auto opens = [&](const RunConfig & c) {
                        const ValidationResult v = validate(c);
                        if (!v.ok) return v.error;
                        if (c.fallback) {
                            const ValidationResult f = validate(*c.fallback);
                            if (!f.ok) return "fallback: " + f.error;
                        }
                        return std::string();
                    };
                    for (int tier = 0; tier < 3; ++tier)
                        for (int copy = 0; copy < 4; ++copy)
                            for (int width = 0; width < 3; ++width)
                                for (int head = 0; head < 2; ++head)
                                    for (int measure = 0; measure < 2; ++measure)
                                        for (double probe : {5.0, 25.0, 48.0})
                                            for (uint64_t per_token : {64 * KiB, 1 * MiB, 3 * MiB})
                                                for (bool head_on_host : {false, true}) {
                                                    const Placement wide = wide_at(per_token, head_on_host);
                                                    HardwareProfile h = hb;
                                                    h.devices[0].upload_host_buffer_gibs = probe;
                                                    ModelProfile m2 = model;
                                                    m2.has_mtp = head == 1;
                                                    m2.knobs.device_cache_tps = tier >= 1 ? 50.0 : 0.0;
                                                    m2.knobs.no_device_cache_tps = tier == 2 ? 20.0 : 0.0;
                                                    m2.knobs.staging_tps = copy & 1 ? 66.0 : 0.0;
                                                    m2.knobs.no_staging_tps = copy & 2 ? 44.0 : 0.0;
                                                    m2.knobs.width_narrow =
                                                        width ? 2048 : 0; // the devices' share width here
                                                    m2.knobs.wide_decode_tps = width == 1 ? 50.0 : 0.0;
                                                    m2.knobs.narrow_decode_tps = width == 2 ? 52.0 : 0.0;
                                                    PlanRequest r;
                                                    r.measure_knobs = measure == 1;
                                                    AutoPlan facts;
                                                    facts.hw = h;
                                                    facts.model = m2;
                                                    facts.placement = wide;
                                                    for (uint32_t w = wide.compute_width / 2; w >= 64; w /= 2) {
                                                        AutoPlan::FitKey k;
                                                        k.width = w;
                                                        k.n_ctx = (uint32_t) long_ctx.n_ctx;
                                                        k.type_k = long_ctx.cache_type_k;
                                                        k.type_v = long_ctx.cache_type_v;
                                                        facts.placement_at_width[k] = wide.at_width(w);
                                                    }
                                                    for (const Plan & q : {plan_run(base_cfg(), h, m2, half, r,
                                                                                    PlannerPolicy::defaults()),
                                                                           replan(facts, long_ctx, r, m2.knobs)}) {
                                                        ++plans;
                                                        if (q.config.n_ubatch > 0 && q.config.n_ubatch < 8192)
                                                            ++narrowed;
                                                        const std::string why = opens(q.config);
                                                        if (why.empty()) continue;
                                                        if (!bad++)
                                                            first_bad = "tier " + std::to_string(tier) + ", copy " +
                                                                        std::to_string(copy) + ", width " +
                                                                        std::to_string(width) + ", head " +
                                                                        std::to_string(head) + ": " + why;
                                                    }
                                                }
                    check(bad == 0, "one trial: every load opens, in every state of the decisions timed across loads",
                          std::to_string(bad) + " of " + std::to_string(plans) + "; " + first_bad);
                    check(narrowed > 0, "one trial: the sweep reaches plans placed again at a narrower graph",
                          std::to_string(narrowed) + " of " + std::to_string(plans));
                }
                // The flip: both timed, the copy faster, and a noisy probe now reads the mapping far ahead.
                // The measured win holds and nothing is timed again.
                const Plan flip = staged_on(5.0, 66.0, 44.0);
                const Decision * f = find(flip, "expert-host-buffer");
                check(
                    flip.config.moe.expert_host_buffer == "discrete" && flip.config.trial.staging_side == -1 && f &&
                        f->source == Source::Measured && f->reason.find("66.00 tok/s") != std::string::npos,
                    "expert host buffer, measured faster across loads: a probe that reads the other way cannot undo it",
                    f ? f->reason : "no decision");
                // And the other way round: the mapping measured faster stays, whatever the probe reads.
                const Plan mapped = staged_on(48.0, 40.0, 44.0);
                check(mapped.config.moe.expert_host_buffer.empty() && mapped.config.trial.staging_side == -1,
                      "expert host buffer, the mapping measured faster: no copy, not timed again");
                // Without room for the copy no rate makes one.
                HardwareProfile tight_h = hb;
                tight_h.residency_budget = model.dense_bytes * 2;
                ModelProfile m3 = seen;
                m3.knobs.staging_tps = 66.0;
                m3.knobs.no_staging_tps = 44.0;
                const Plan no_room = plan_run(base_cfg(), tight_h, m3, half, PlanRequest{}, PlannerPolicy::defaults());
                check(no_room.config.moe.expert_host_buffer.empty() && no_room.config.trial.staging_side == -1,
                      "expert host buffer, no room: the measured win does not make a copy");
            }
            // The copy takes the place of the mapped experts the host is already charged for: a host with
            // room for the model and not for the experts twice still takes it, and says it holds them once.
            // Charged twice, every 64 GB machine a 32 GB expert set ran on refused the copy and uploaded
            // its misses at half the rate.
            hb.devices[0].upload_host_buffer_gibs = 48.0;
            hb.residency_budget = model.file_bytes + model.expert_bytes / 2;
            const Plan tight = plan_on(hb, half, PlanRequest{});
            const Decision * et = find(tight, "expert-host-buffer");
            check(tight.regime == Regime::Fits && tight.config.moe.expert_host_buffer == "discrete" && et &&
                      et->reason.find("takes the place") != std::string::npos,
                  "expert host buffer: the copy replaces the mapped experts, it is not charged beside them",
                  et ? et->reason : "no decision");
            // Short of room for the model itself, nothing is resident to copy from: no copy.
            hb.residency_budget = model.dense_bytes * 2;
            const Plan streamed = plan_on(hb, half, PlanRequest{});
            check(streamed.regime != Regime::Fits && streamed.config.moe.expert_host_buffer.empty(),
                  "expert host buffer: a host that cannot hold the model makes no copy");
        }

        // The cache is sized from the card's free memory, not from the fitter's whole layers: what the
        // fitter left free under one more layer joins the bytes it gave the experts.
        {
            Placement spare = half;
            spare.device_split = {{"discrete", (uint32_t) model.n_layer + 1}};
            spare.device_spare = {{"discrete", 2 * GiB}};
            const Plan more = plan_on(slow_cores, spare, PlanRequest{});
            const Decision * e = find(more, "device-cache-mb");
            check(e && more.config.moe.device_cache_mb == (int) (11 * 1024) &&
                      e->reason.find("left free under one more whole layer") != std::string::npos,
                  "device tier, spare memory: the cache takes the whole layers' experts and the remainder",
                  std::to_string(more.config.moe.device_cache_mb) + " MiB");

            // A small card: every dense part fits and not one whole layer does. The cache is armed
            // all the same, on what the dense part left free; before, the card stayed half empty.
            Placement dense_only = spare;
            dense_only.host_expert_layers.clear();
            for (uint32_t il = 0; il < model.n_layer; ++il)
                dense_only.host_expert_layers.push_back(il);
            dense_only.override_patterns = dense_only.all_expert_patterns;
            dense_only.device_bytes = 3 * GiB;
            dense_only.device_spare = {{"discrete", 6 * GiB}};
            const Plan small = plan_on(slow_cores, dense_only, PlanRequest{});
            e = find(small, "device-cache-mb");
            check(e && e->source == Source::Measured && small.config.moe.device_cache_mb == (int) (6 * 1024) &&
                      small.config.buft_overrides.size() == model.n_layer,
                  "device tier, no whole layer fits: the cache takes what the dense part left", e ? e->reason : "none");
            check(validate(small.config).ok, "device tier, no whole layer fits: a valid config",
                  validate(small.config).error);

            // Under one token cycle a cache returns no hits: nothing is armed and the fitter's
            // placement stands, as the RAM cache refuses the same.
            Placement tiny = dense_only;
            tiny.device_spare = {{"discrete", model.token_cycle_bytes / 2}};
            const Plan under = plan_on(slow_cores, tiny, PlanRequest{});
            e = find(under, "device-cache-mb");
            check(e && e->value == "0" && under.config.moe.device_cache_mb == 0 &&
                      e->reason.find("token cycle") != std::string::npos,
                  "device tier, under one token cycle: no cache", e ? e->reason : "none");

            // Two cards: llama.cpp hands each a share of one budget by its layers, so the layers and the
            // budget are decided together. Each card's room under the cache is what it had free, the
            // experts the fitter put on it and its layers' dense part and context; every card must
            // hold its layers' dense part and its share of the budget within that room.
            const double dense_layer =
                (double) (model.group(WeightGroup::Attention).bytes + model.group(WeightGroup::DenseFfn).bytes +
                          model.group(WeightGroup::Other).bytes) /
                (double) model.n_layer;
            const auto fits_every_card = [&](const Plan & p, const std::vector<double> & room) {
                uint32_t layers = 0;
                for (const auto & e : p.config.device_split)
                    layers += (uint32_t) e.second;
                layers -= 1; // the output's slot
                const double budget = (double) p.config.moe.device_cache_mb * (double) MiB;
                for (size_t i = 0; i < p.config.device_split.size(); ++i) {
                    const double n = (double) p.config.device_split[i].second - (i + 1 == room.size() ? 1 : 0);
                    if (n * dense_layer + budget * n / layers > room[i] + (double) MiB) return false;
                }
                return true;
            };
            Placement two = half;
            two.device_split = {{"discrete", 37}, {"second", 12}};
            two.device_spare = {{"discrete", 6 * GiB}, {"second", 1 * GiB}};
            const Plan pair = plan_on(slow_cores, two, PlanRequest{});
            // Layers 0-36 on the first (24 with their experts home, 13 whole), 37-47 and the output on
            // the second (11 whole): the fitter's 9 GiB of experts over its 24 whole layers.
            const double per_whole = 9.0 * (double) GiB / 24.0;
            const std::vector<double> room = {6.0 * GiB + 13 * per_whole + 37 * dense_layer,
                                              1.0 * GiB + 11 * per_whole + 11 * dense_layer};
            const double kept_budget =
                std::min((room[0] - 37 * dense_layer) * 48 / 37, (room[1] - 11 * dense_layer) * 48 / 11);
            check(fits_every_card(pair, room) && pair.config.moe.device_cache_mb > (int) (kept_budget / MiB) &&
                      pair.config.moe.device_cache_mb <= (int) (16 * 1024),
                  "device tier, two cards: every card holds its share, more than the fitter's split allowed",
                  std::to_string(pair.config.moe.device_cache_mb) + " MiB against " +
                      std::to_string((int) (kept_budget / MiB)));
            const Decision * ds = find(pair, "device-split");
            check(ds && pair.config.device_split.size() == 2 && pair.config.device_split[0].second != 37 &&
                      pair.config.device_split[0].second + pair.config.device_split[1].second == 49 &&
                      validate(pair.config).ok,
                  "device tier, two cards: the layers follow the room, every slot still placed",
                  ds ? ds->reason : "no device-split decision");

            // A model with a multi-token-prediction head: llama.cpp counts the head's block as a slot
            // between the blocks and the output, and its fitter puts it on the output's card. A new
            // split keeps it there; walking only the blocks and the output dropped it, so the split
            // placed one slot fewer than n_gpu_layers and the load was refused (Qwen4-35B-A3B on two
            // 12 GB cards: "places 41 layers but ... is 42").
            {
                ModelProfile headed = model;
                headed.has_mtp = true;
                headed.n_mtp_layer = 1;
                Placement two_headed = two;
                two_headed.n_gpu_layers = (int32_t) model.n_layer + 2;
                two_headed.device_split = {{"discrete", 37}, {"second", 13}};
                const Plan hp =
                    plan_run(base_cfg(), slow_cores, headed, two_headed, PlanRequest{}, PlannerPolicy::defaults());
                uint32_t placed = 0;
                for (const auto & e : hp.config.device_split)
                    placed += (uint32_t) e.second;
                check(find(hp, "device-split") && placed == (uint32_t) hp.config.n_gpu_layers && placed == 50 &&
                          validate(hp.config).ok,
                      "device tier, two cards and a head: the new split still places the head's slot",
                      std::to_string(placed) + " of " + std::to_string(hp.config.n_gpu_layers) + ": " +
                          validate(hp.config).error);
            }

            // The case it is for: two equal cards, the fitter's whole layers all on the first (its room
            // is their experts) and dense-only layers on the second. With the fitter's split the first
            // card's share was its 6 layers' worth of the budget, and most of the card stayed empty.
            Placement lopsided = half;
            lopsided.host_expert_layers.clear();
            for (uint32_t il = 6; il < model.n_layer; ++il)
                lopsided.host_expert_layers.push_back(il);
            lopsided.override_patterns.assign(lopsided.all_expert_patterns.begin() + 6,
                                              lopsided.all_expert_patterns.end());
            lopsided.device_split = {{"discrete", 6}, {"second", (uint32_t) model.n_layer + 1 - 6}};
            lopsided.device_spare = {{"discrete", 256 * MiB}, {"second", 4 * GiB}};
            const Plan even = plan_on(slow_cores, lopsided, PlanRequest{});
            const uint64_t six = model.expert_bytes / model.n_moe_layer * 6;
            const std::vector<double> room2 = {256.0 * MiB + (double) six + 6 * dense_layer,
                                               4.0 * GiB + (double) (model.n_layer - 6) * dense_layer};
            const double kept2 =
                std::min((room2[0] - 6 * dense_layer) * model.n_layer / 6,
                         (room2[1] - (model.n_layer - 6) * dense_layer) * model.n_layer / (model.n_layer - 6));
            check(fits_every_card(even, room2) && even.config.moe.device_cache_mb > (int) (kept2 / MiB) &&
                      even.config.device_split[0].second > 6,
                  "device tier, whole layers on one card: the split follows the room the cache leaves",
                  std::to_string(even.config.moe.device_cache_mb) + " MiB against " +
                      std::to_string((int) (kept2 / MiB)));

            // The layers a card takes on are loaded before any cache is made, with nothing to fall back
            // on: each is charged the file's largest dense layer, so a file whose layers differ cannot
            // push the card that takes them past its memory. A card's room for its share is what it
            // holds for the cache (free beyond the fitter's projection and the experts it held), less
            // the bound for each layer it takes on.
            {
                ModelProfile uneven = model;
                uneven.largest_layer_dense_bytes = (uint64_t) (3.0 * dense_layer);
                const Plan safe =
                    plan_run(base_cfg(), slow_cores, uneven, lopsided, PlanRequest{}, PlannerPolicy::defaults());
                const double layers = (double) model.n_layer;
                const double budget = (double) safe.config.moe.device_cache_mb * (double) MiB;
                const double hold[2] = {256.0 * MiB + (double) six, 4.0 * GiB};
                const uint32_t had[2] = {6, model.n_layer - 6};
                bool fits = safe.config.device_split.size() == 2;
                for (size_t i = 0; fits && i < 2; ++i) {
                    const double n = (double) safe.config.device_split[i].second - (i == 1 ? 1 : 0);
                    const double moved = n - (double) had[i];
                    const double charged =
                        moved > 0 ? moved * (double) uneven.largest_layer_dense_bytes : moved * dense_layer;
                    fits = budget * n / layers + charged <= hold[i] + (double) MiB;
                }
                check(fits && safe.config.moe.device_cache_mb > 0,
                      "device tier, layers of different sizes: a card takes on layers at the largest one's size",
                      std::to_string(safe.config.device_split[0].second) + "/" +
                          std::to_string(safe.config.device_split[1].second) + ", " +
                          std::to_string(safe.config.moe.device_cache_mb) + " MiB");

                // Where the file's per-layer bytes are known, the layers a card takes on are charged
                // exactly: the split is contiguous, so it names them. Layer 0, on the first card, is the
                // heavy one; the first card takes on layers from 6 up, of the average size, and is not
                // charged layer 0's size for each.
                ModelProfile known = uneven;
                const double avg = dense_layer;
                known.layer_dense_bytes.assign(model.n_layer, (uint64_t) avg);
                known.layer_dense_bytes[0] = (uint64_t) (3.0 * avg);
                const Plan exact_plan =
                    plan_run(base_cfg(), slow_cores, known, lopsided, PlanRequest{}, PlannerPolicy::defaults());
                const double eb = (double) exact_plan.config.moe.device_cache_mb * (double) MiB;
                bool exact_fits = exact_plan.config.device_split.size() == 2;
                uint32_t at = 0;
                const uint32_t had_from[2] = {0, 6};
                for (size_t i = 0; exact_fits && i < 2; ++i) {
                    const uint32_t n = exact_plan.config.device_split[i].second - (i == 1 ? 1 : 0);
                    double now = 0.0, before = 0.0;
                    for (uint32_t il = at; il < at + n; ++il)
                        now += (double) known.layer_dense_bytes[il];
                    for (uint32_t il = had_from[i]; il < had_from[i] + had[i]; ++il)
                        before += (double) known.layer_dense_bytes[il];
                    exact_fits = eb * n / layers + (now - before) <= hold[i] + (double) MiB;
                    at += n;
                }
                check(exact_fits && exact_plan.config.moe.device_cache_mb > safe.config.moe.device_cache_mb,
                      "device tier, per-layer bytes known: the layers moved are charged exactly, and the cache is "
                      "larger than under the bound",
                      std::to_string(exact_plan.config.moe.device_cache_mb) + " MiB against " +
                          std::to_string(safe.config.moe.device_cache_mb));
            }
        }

        // The caller's placement is the caller's.
        PlanRequest pinned;
        pinned.pinned = {"gpu-layers"};
        const Plan kept = plan_on(slow_cores, half, pinned);
        check(kept.config.moe.device_cache_mb == 0, "device tier, gpu-layers pinned: left alone");
    }

    // ── a device expert cache keeps the prefill device off ─────────────────────────
    {
        HardwareProfile fast = phone();
        fast.host_wide_matmul_gibs = 200.0;
        fast.wide_batch = 128;
        fast.devices[0].wide_matmul_gibs = 1500.0;
        fast.devices[0].wide_identity_ok = Tri::Yes;
        fast.devices[0].identity_ok = Tri::Yes;
        RunConfig c = base_cfg();
        c.moe.device_cache_mb = 2000;
        const Plan p = plan_run(c, fast, model, PlanRequest{});
        const Decision * d = find(p, "prefill-device");
        check(!p.config.prefill.enabled() && d && d->value == "off",
              "device expert cache set: no prefill device beside it");
    }

    // ── the device crossing, priced: a device's dense-only layers come home, or stay ─────────────
    // A card with memory of its own, every layer's dense part on it and only the first eight layers
    // whole (the fitter's order on one device: whole layers first, then dense-only ones), the experts
    // of the other forty on the host and streamed. Each of those forty crosses twice a token.
    {
        ModelProfile m = model;
        m.largest_expert_layer_bytes = 384 * MiB;
        m.largest_layer_dense_bytes = 42 * MiB;
        HardwareProfile h = desktop();
        h.host_bandwidth_gibs = 40.0;
        ComputeDevice & gpu = h.devices[0];
        gpu.usable = Tri::Yes;
        gpu.identity_ok = Tri::Yes;
        gpu.memory_bandwidth_gibs = 300.0;
        gpu.split_seconds = 20e-6;
        Placement split;
        split.fitted = true;
        split.n_gpu_layers = (int32_t) m.n_layer + 1;
        split.device_split = {{"discrete", m.n_layer + 1}};
        for (uint32_t il = 8; il < m.n_layer; ++il)
            split.host_expert_layers.push_back(il);
        for (uint32_t il = 0; il < m.n_layer; ++il)
            split.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        split.override_patterns.assign(split.all_expert_patterns.begin() + 8, split.all_expert_patterns.end());
        split.device_bytes = 6 * GiB;
        split.device_context_bytes = 512 * MiB;
        split.host_resident_bytes = 1 * GiB;
        split.raw_host_context_bytes = 64 * MiB;
        split.raw_host_compute_bytes = 300 * MiB;
        const auto plan_on = [&](const HardwareProfile & hw, const PlanRequest & r) {
            return plan_run(base_cfg(), hw, m, split, r, PlannerPolicy::defaults());
        };

        // A fast link: the device's dense rate saves more than the crossings cost, and the split stands.
        const Plan fast = plan_on(h, PlanRequest{});
        const Decision * d = find(fast, "device-layers");
        check(d && d->value == "40 split" && d->source == Source::Measured &&
                  d->reason.find("so the split stands") != std::string::npos,
              "device crossing, fast link: the dense-only layers stay on the device, priced", d ? d->reason : "none");
        check(fast.config.n_gpu_layers == split.n_gpu_layers && fast.config.buft_overrides.size() == 40,
              "device crossing, fast link: the fitter's placement is applied unchanged");

        // A slow link (a crossing of 2 ms, as across a network): forty layers cost 160 ms a token in
        // crossings alone. They come home whole, the card keeps its eight whole layers and the head at
        // the top, and the plan is made again from that placement.
        HardwareProfile slow = h;
        slow.devices[0].split_seconds = 2e-3;
        const Plan home = plan_on(slow, PlanRequest{});
        d = find(home, "device-layers");
        check(d && d->value == "40 home" && d->source == Source::Measured,
              "device crossing, slow link: the dense-only layers come home", d ? d->reason : "none");
        // The account is what was measured, then the one outcome: the clause the ranking wrote before it
        // funded the move is not carried along.
        check(d && d->reason.rfind("measured, ", 0) == 0 &&
                  d->reason.find("; they come onto the host whole, for ") != std::string::npos &&
                  d->reason.find("did not fund") == std::string::npos,
              "device crossing, slow link: the account carries one outcome", d ? d->reason : "none");
        check(home.config.n_gpu_layers == 9 && home.config.buft_overrides.empty() &&
                  home.config.device_split.size() == 1 && home.config.device_split[0].second == 9,
              "device crossing, slow link: the card keeps its whole layers at the top, nothing overridden",
              std::to_string(home.config.n_gpu_layers));
        check(home.placement.host_expert_layers.size() == 40 && home.placement.host_expert_layers.back() == 39,
              "device crossing, slow link: the forty layers below the card are the host's, experts and all");
        check(home.placement.host_resident_bytes == split.host_resident_bytes + 40 * 42 * MiB + 512 * MiB,
              "device crossing, slow link: the host is charged their dense part and, bounded, the context");
        check(validate(home.config).ok, "device crossing, slow link: a valid config", validate(home.config).error);
        int n_layers_notes = 0;
        for (const Decision & x : home.decisions)
            if (x.knob == "device-layers") ++n_layers_notes;
        check(n_layers_notes == 1, "device crossing, slow link: said once, in the plan made again");

        // The same saving, and no room for what it costs: the ranking leaves the layers where they are.
        HardwareProfile tight = slow;
        tight.residency_budget = 2 * GiB;
        const Plan kept = plan_on(tight, PlanRequest{});
        d = find(kept, "device-layers");
        check(d && d->value == "40 split" && kept.config.n_gpu_layers == split.n_gpu_layers,
              "device crossing, no room: the layers stay split", d ? d->reason : "none");
        check(d && d->reason.rfind("measured, ", 0) == 0 &&
                  d->reason.find("; bringing them home costs the host ") != std::string::npos &&
                  d->reason.find("did not fund") != std::string::npos,
              "device crossing, no room: the account says what the ranking did not fund", d ? d->reason : "none");

        // Unmeasured, nothing moves, and the plan says what it was owed.
        HardwareProfile blind = slow;
        blind.devices[0].split_seconds = 0.0;
        const Plan unpriced = plan_on(blind, PlanRequest{});
        d = find(unpriced, "device-layers");
        check(d && d->source == Source::Unprobed && unpriced.config.n_gpu_layers == split.n_gpu_layers &&
                  unpriced.config.buft_overrides.size() == 40,
              "device crossing, unmeasured: the fitter's placement stands", d ? d->reason : "none");

        // The card keeps as many whole layers, but they become the top ones: where the largest layer the
        // file has would not fit eight times in its free memory, nothing is moved.
        HardwareProfile small = slow;
        small.devices[0].memory_free = 2 * GiB;
        const Plan refused = plan_on(small, PlanRequest{});
        d = find(refused, "device-layers");
        check(d && d->value == "40 split" && d->reason.find("could not be shown") != std::string::npos &&
                  refused.config.n_gpu_layers == split.n_gpu_layers,
              "device crossing, card too small to be sure: the split stands", d ? d->reason : "none");

        // The caller's placement is the caller's.
        PlanRequest pinned;
        pinned.pinned = {"gpu-layers"};
        const Plan as_set = plan_on(slow, pinned);
        check(!find(as_set, "device-layers") && as_set.config.buft_overrides.size() == 40,
              "device crossing, gpu-layers pinned: left alone");

        // The dense rates are the real layer's where host and device were both measured on it: a card
        // whose matrices run slower than the host's on the model's own shapes loses the layers even
        // on the fast link the synthetic GEMV would have kept them on.
        HardwareProfile real = h;
        real.host_dense_gibs = 30.0;
        real.devices[0].dense_gibs = 15.0;
        const Plan real_home = plan_on(real, PlanRequest{});
        d = find(real_home, "device-layers");
        check(d && d->value == "40 home", "device crossing, real layer: slower on its shapes, the layers come home",
              d ? d->reason : "none");
        // Measured on one side only, the pair falls back to the GEMV on both, and the split stands.
        HardwareProfile half_real = h;
        half_real.host_dense_gibs = 30.0;
        const Plan one_side = plan_on(half_real, PlanRequest{});
        d = find(one_side, "device-layers");
        check(d && d->value == "40 split", "device crossing, one side measured: the same experiment on both");
    }

    // ── the device tier reads the host's rate on the real expert block ──────────────────────────
    // The synthetic GEMV read a 48-core host at 77 GiB/s while the decode's experts ran at about 12:
    // priced on the real layer, the cores are slow against the card and the cache wins.
    {
        HardwareProfile card = desktop();
        card.residency_budget = 80 * GiB;
        card.memory_total = 125 * GiB;
        card.host_bandwidth_gibs = 66.0;
        ComputeDevice & gpu = card.devices[0];
        gpu.memory_total = 24 * GiB;
        gpu.memory_free = 23 * GiB;
        gpu.usable = Tri::Yes;
        gpu.runs_expert_op = Tri::Yes;
        gpu.identity_ok = Tri::Yes;
        gpu.memory_bandwidth_gibs = 881.0;
        gpu.upload_gibs = 24.0;
        gpu.split_seconds = 20e-6;
        Placement half;
        half.fitted = true;
        half.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < 24; ++il)
            half.host_expert_layers.push_back(il);
        for (uint32_t il = 0; il < model.n_layer; ++il)
            half.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        half.override_patterns.assign(half.all_expert_patterns.begin(), half.all_expert_patterns.begin() + 24);
        half.device_bytes = 9 * GiB + 3 * GiB;
        HardwareProfile real = card;
        real.host_expert_gibs = 4.0;
        real.devices[0].expert_gibs = 881.0;
        const Plan tier = plan_run(base_cfg(), real, model, half, PlanRequest{}, PlannerPolicy::defaults());
        const Decision * d = find(tier, "device-cache-mb");
        check(d && tier.config.moe.device_cache_mb > 0 &&
                  d->reason.find("measured on this model's own expert block") != std::string::npos,
              "device tier, real layer: the host's own expert rate prices the split", d ? d->reason : "none");
        HardwareProfile host_only = card;
        host_only.host_expert_gibs = 4.0;
        const Plan gemv = plan_run(base_cfg(), host_only, model, half, PlanRequest{}, PlannerPolicy::defaults());
        const Decision * g = find(gemv, "device-cache-mb");
        check(gemv.config.moe.device_cache_mb > 0 && g &&
                  g->reason.find("measured on this model's own expert block") == std::string::npos,
              "device tier, real layer on the host only: both sides from the GEMV, never one of each",
              g ? g->reason : "none");
    }

    // ── one card, two backends: the faster one drives it ────────────────────────────────────────
    // CUDA and Vulkan on one board register a device each, with the same PCI id. The first
    // registered is what llama.cpp keeps; another replaces it only where it measured faster.
    {
        HardwareProfile two = desktop();
        ComputeDevice & a = two.devices[0];
        a.name = "CUDA0";
        a.physical_id = "0000:c1:00.0";
        a.expert_gibs = 489.0;
        ComputeDevice b = a;
        b.name = "Vulkan0";
        b.expert_gibs = 300.0;
        two.devices.push_back(b);
        check(choose_backends(two, 0.10).left_out.empty(), "backends: the first registered holds when it is faster");
        {
            const BackendChoice held = choose_backends(two, 0.10);
            const HardwareProfile seen = one_backend_per_card(two, held);
            bool cuda_in = false, vulkan_in = false;
            for (const ComputeDevice & dv : seen.devices) {
                cuda_in = cuda_in || dv.name == "CUDA0";
                vulkan_in = vulkan_in || dv.name == "Vulkan0";
            }
            check(held.second == std::vector<std::string>{"Vulkan0"} && cuda_in && !vulkan_in &&
                      seen.other_backends.size() == 1 && seen.other_backends[0].name == "Vulkan0",
                  "backends: where the first holds, the rules see it alone and the other is set apart");
        }
        two.devices.back().expert_gibs = 520.0;
        check(choose_backends(two, 0.10).left_out.empty(), "backends: inside the margin, the first holds");
        two.devices.back().expert_gibs = 640.0;
        const BackendChoice won = choose_backends(two, 0.10);
        check(won.left_out == std::vector<std::string>{"CUDA0"} && won.keep == std::vector<std::string>{"Vulkan0"},
              "backends: the faster one past the margin replaces the first");
        const Plan pl = plan_run(base_cfg(), two, model, PlanRequest{});
        const Decision * d = find(pl, "device-list");
        check(pl.config.device_list == std::vector<std::string>{"Vulkan0"} && d && d->source == Source::Measured,
              "backends: the plan lists it and says why", d ? d->reason : "no decision");
        HardwareProfile unknown = two;
        for (ComputeDevice & dv : unknown.devices)
            if (!dv.is_cpu) dv.physical_id.clear();
        check(choose_backends(unknown, 0.10).left_out.empty(),
              "backends: devices of unknown identity are never taken for one card");
        HardwareProfile mixed = two;
        mixed.devices.back().expert_gibs = 0.0;
        mixed.devices.back().memory_bandwidth_gibs = 900.0;
        mixed.devices[0].memory_bandwidth_gibs = 0.0;
        check(choose_backends(mixed, 0.10).left_out.empty(), "backends: figures of different kinds are not compared");
        PlanRequest pinned;
        pinned.pinned = {"devices"};
        check(plan_run(base_cfg(), two, model, pinned).config.device_list.empty(),
              "backends: the caller's devices are the caller's");
        // The caller's devices by name, as "Writing the answer" sets them: the plan keeps exactly those,
        // even where it measured another backend faster.
        {
            RunConfig named = base_cfg();
            std::string err;
            check(find_param("devices")->set(named, "CUDA0", err), "backends: devices take a name", err);
            const Plan kept = plan_run(named, two, model, pinned);
            check(kept.config.device_list == std::vector<std::string>{"CUDA0"} &&
                      kept.config.device_use == DeviceUse::All && !find(kept, "device-list"),
                  "backends: devices named by the caller are kept as named");
        }

        // An integrated GPU beside the card: the choice keeps it (it is a card of its own), and the
        // fitter must not be asked of it, or one layer there sets the card's placement aside too.
        HardwareProfile igpu = two;
        ComputeDevice shared;
        shared.name = "Vulkan1";
        shared.physical_id = "0000:7a:00.0";
        shared.memory_total = 16 * GiB;
        shared.memory_free = 15 * GiB;
        shared.shares_host_memory = Tri::Yes;
        shared.expert_gibs = 40.0;
        igpu.devices.push_back(shared);
        const BackendChoice with_igpu = choose_backends(igpu, 0.10);
        check(with_igpu.keep == std::vector<std::string>{"Vulkan0", "Vulkan1"},
              "backends: an integrated GPU is a card of its own and stays in the choice");
        check(capacity_devices(igpu, with_igpu.keep) == std::vector<std::string>{"Vulkan0"},
              "capacity: the fitter is asked of the card with memory of its own, not of the integrated GPU");
        HardwareProfile only_shared;
        only_shared.devices.push_back(shared);
        check(capacity_devices(only_shared, {"Vulkan1"}) == std::vector<std::string>{"Vulkan1"},
              "capacity: with no device of its own memory the list is left as it is");
        check(capacity_devices(igpu, {}).empty(), "capacity: an empty list stays empty (llama.cpp's default)");
    }

    // ── no device of its own: the new facts change nothing they do not measure ──────────────────
    // On a machine with no device, and on one whose devices share its memory, the real layer's rates
    // (here equal to the GEMV's) and a measured crossing leave the plan byte for byte what it was:
    // no layer is priced onto or off a device, and no flag moves.
    {
        HardwareProfile cpu_only = desktop();
        cpu_only.devices.clear();
        ComputeDevice host;
        host.name = "CPU";
        host.is_cpu = true;
        cpu_only.devices.push_back(host);
        cpu_only.host_bandwidth_gibs = 40.0;
        HardwareProfile phone_m = phone();
        phone_m.host_bandwidth_gibs = 20.0;
        phone_m.devices[0].memory_bandwidth_gibs = 35.0;
        phone_m.devices[0].identity_ok = Tri::Yes;
        HardwareProfile unified_m = unified();
        unified_m.host_bandwidth_gibs = 60.0;
        unified_m.devices[1].memory_bandwidth_gibs = 90.0;
        unified_m.devices[1].identity_ok = Tri::Yes;
        const std::pair<const char *, HardwareProfile> machines[] = {
            {"cpu only", cpu_only},           {"phone", phone()},
            {"phone, measured", phone_m},     {"unified", unified()},
            {"unified, measured", unified_m}, {"hard cap", hard_capped()}};
        for (const auto & mc : machines) {
            HardwareProfile with = mc.second;
            with.host_expert_gibs = with.host_bandwidth_gibs;
            with.host_dense_gibs = with.host_bandwidth_gibs;
            for (ComputeDevice & dv : with.devices) {
                dv.expert_gibs = dv.memory_bandwidth_gibs;
                dv.dense_gibs = dv.memory_bandwidth_gibs;
            }
            HardwareProfile crossing = with;
            for (ComputeDevice & dv : crossing.devices)
                if (!dv.is_cpu) dv.split_seconds = 1e-3;
            const Plan before = plan_run(base_cfg(), mc.second, model, PlanRequest{});
            const Plan after = plan_run(base_cfg(), with, model, PlanRequest{});
            check(before.explain() == after.explain() && before.to_flags() == after.to_flags(),
                  std::string("no device of its own, ") + mc.first + ": the plan is unchanged by the real layer");
            // A measured crossing may change what a note says about a device; it moves no layer.
            const Plan crossed = plan_run(base_cfg(), crossing, model, PlanRequest{});
            check(!find(crossed, "device-layers") && crossed.to_flags() == before.to_flags(),
                  std::string("no device of its own, ") + mc.first + ": a measured crossing moves no layer");
        }
    }

    // ── a row-gathered table larger than the budget, with the model's routing recorded ───────
    // Shaped after DeepSeek V4.1 Flash on a 283 GB control group: a 194 GB Engram table the graph
    // gathers a few KiB of per token, 270 GB of experts, a 210 GB budget. With a recorded hit curve
    // the plan once made the table resident (194 GB held) beside a 210 GB cache, 417 GB committed
    // against 210, and the run was killed when the cache filled.
    {
        ModelProfile big = model;
        big.embedding_tensors = {"token_embd.weight", "per_layer_token_embd.weight"};
        big.group(WeightGroup::Embedding) = {194 * GiB, 13 * KiB, true, true};
        big.expert_bytes = 270 * GiB;
        big.group(WeightGroup::Experts) = {270 * GiB, big.token_cycle_bytes, false, true};
        big.dense_bytes = 194 * GiB + 3 * GiB;
        big.file_bytes = big.expert_bytes + big.dense_bytes;
        big.largest_dense_tensor = 194 * GiB;
        HardwareProfile h = desktop();
        h.residency_budget = 210 * GiB;
        h.memory_total = 2048 * GiB; // a shared host: the control group, not the host, is the bound
        h.host_bandwidth_gibs = 100.0;
        h.storage.refault_mibs = 160.0;
        h.devices.clear();
        ModelProfile curved = big;
        curved.hit_curve.measured = true;
        curved.hit_curve.decode_tokens = 256;
        curved.hit_curve.prefill_tokens = 26;
        curved.hit_curve.points = {{0, 0.0},
                                   {(uint64_t) (0.05 * (double) curved.expert_bytes), 0.30},
                                   {(uint64_t) (0.30 * (double) curved.expert_bytes), 0.85},
                                   {curved.expert_bytes, 0.95}};
        // A short record touches few experts: its curve is flat past them, so a byte of cache there
        // prices at nothing and the table's tiny per-byte saving outranks it.
        ModelProfile flat = big;
        flat.hit_curve.measured = true;
        flat.hit_curve.decode_tokens = 256;
        flat.hit_curve.prefill_tokens = 26;
        flat.hit_curve.points = {{0, 0.0}, {2 * flat.token_cycle_bytes, 0.91}, {flat.expert_bytes, 0.91}};
        for (const auto & mc : {std::make_pair("no record", big), std::make_pair("a record", curved),
                                std::make_pair("a short record", flat)}) {
            const Plan p = plan_run(base_cfg(), h, mc.second, PlanRequest{});
            const GroupPlacement & e = p.allocation.at(WeightGroup::Embedding);
            check(e.lane != Lane::Resident && e.lane != Lane::Pinned && e.resident_bytes == 0,
                  std::string("big table, ") + mc.first + ": a 194 GB row-gathered table is not made resident",
                  std::string(lane_name(e.lane)) + ", " + std::to_string(e.resident_bytes >> 20) + " MiB");
            uint64_t held = p.allocation.cache_bytes;
            for (int i = 0; i < (int) WeightGroup::count; ++i)
                if ((WeightGroup) i != WeightGroup::Experts) held += p.allocation.at((WeightGroup) i).resident_bytes;
            check(held <= h.residency_budget, std::string("big table, ") + mc.first + ": what is held fits the budget",
                  std::to_string(held >> 20) + " MiB held");
            check(p.config.moe.dense_mapped == big.embedding_tensors,
                  std::string("big table, ") + mc.first + ": the run is told to leave the tables mapped");
            // This storage measures a live mapping slowing its reads, which alone would release it;
            // the tables are read through it all run, so it stays.
            const Decision * rel = find(p, "release-mmap");
            check(rel && rel->value == "off" && !p.config.moe.release_mmap,
                  std::string("big table, ") + mc.first + ": a table left mapped keeps the mapping",
                  rel ? rel->value : "no decision");
        }
    }

    // ── a streamed model on a device that reads this same memory: its cache filled in place ──
    // The rule that moves the stream's cache onto a shared-memory device also lends that cache to a wide
    // prompt and sets the fill lanes and the read-ahead; a value the caller typed for any of them stays.
    {
        HardwareProfile uma = unified();
        uma.host_bandwidth_gibs = 60.0;
        ComputeDevice & acc = uma.devices[1];
        acc.usable = Tri::Yes;
        acc.runs_expert_op = Tri::Yes;
        acc.identity_ok = Tri::Yes;
        acc.memory_bandwidth_gibs = 120.0;
        acc.buffer_max_bytes = 64 * GiB; // one buffer holds the cache and the small batches' buffers together
        Placement pl;
        pl.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < model.n_layer; ++il)
            pl.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        pl.compute_width = 8192;
        pl.host_compute_per_token = 256 * KiB; // wide enough that the stream's own width rule narrows the pass
        pl.raw_host_compute_bytes = 8192ull * 256 * KiB;
        pl.n_ctx = 16384;
        RunConfig long_ctx = base_cfg();
        long_ctx.n_ctx = 16384; // a context wider than the widest pass, so the width is the rule's
        const auto plan_on = [&](const PlanRequest & r) {
            return plan_run(long_ctx, uma, model, pl, r, PlannerPolicy::defaults());
        };
        const Plan on = plan_on(PlanRequest{});
        const Decision * d = find(on, "device-cache-mb");
        const bool moved = d && on.config.moe.device_cache_mb > 0 && !on.config.moe.enabled;
        check(moved, "shared cache: the stream's cache moves onto the device", d ? d->reason : "no decision");
        // What the device's backend says it can take bounds the cache with everything else every layer holds
        // there (#860: a driver's working set below the host's memory, overrun at the first command buffer).
        if (moved) {
            const uint64_t unbounded = (uint64_t) on.config.moe.device_cache_mb * MiB;
            const auto with_free = [&](uint64_t free) {
                HardwareProfile h = uma;
                h.devices[1].memory_free = free;
                return plan_run(long_ctx, h, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            };
            const Plan held = with_free(unbounded);
            const Decision * dh = find(held, "device-cache-mb");
            const uint64_t cache = (uint64_t) held.config.moe.device_cache_mb * MiB;
            check(cache > 0 && cache + model.dense_bytes - model.group(WeightGroup::Embedding).bytes < unbounded &&
                      dh && dh->reason.find("held to the") != std::string::npos,
                  "shared cache, the device's own bound: the cache shrinks to what is left beside the rest",
                  dh ? dh->reason : "no decision");
            const Plan none = with_free(model.dense_bytes);
            const Decision * dn = find(none, "device-cache-mb");
            check(none.config.moe.device_cache_mb == 0 && none.config.moe.enabled && dn && dn->value == "0" &&
                      dn->reason.find("short of the") != std::string::npos,
                  "shared cache, no room for a token's experts beside the rest: the stream, and the line says why",
                  dn ? dn->reason : "no decision");
            check(with_free(0).config.moe.device_cache_mb == on.config.moe.device_cache_mb,
                  "shared cache, a backend that states no room: sized as before");
        }
        if (moved) {
            check(on.config.moe.device_cache_lend && on.config.graph_width() > on.config.fallback->graph_width(),
                  "shared cache: the cache is lent to a prompt, its passes widened into that memory",
                  std::to_string(on.config.graph_width()) + " vs " + std::to_string(on.config.fallback->graph_width()));
            // Every line about a setting says the value that runs, not the one the stream had.
            for (const Decision & x : on.decisions) {
                const ParamDesc * row = find_param(x.knob);
                if (!row || row->type == ParamType::Text) continue; // a list is summed up in words
                std::string runs = row->get(on.config);
                if (row->type == ParamType::Bool) runs = runs == "true" ? "on" : "off";
                if (x.knob == "prefill-device") runs = on.config.prefill.enabled() ? runs : "off";
                check(x.value == runs, "shared cache: the line for " + x.knob + " says the value in force",
                      x.value + " said, " + runs + " runs");
            }
            for (const char * knob : {"moe-stream", "cache-mb", "ubatch", "overlap", "prefill-device"})
                check(std::count_if(on.decisions.begin(), on.decisions.end(),
                                    [&](const Decision & x) { return x.knob == knob; }) == 1,
                      std::string("shared cache: ") + knob + " is said once");
            // And every setting the move took says why: none shows a value with no reason behind it.
            for (const char * knob :
                 {"devices", "gpu-layers", "device-cache-fill-lanes", "device-cache-read-ahead", "device-cache-lend"}) {
                const Decision * x = find(on, knob);
                check(x && !x->brief.empty() && !x->reason.empty(), std::string("shared cache: ") + knob + " says why");
            }
            check(!find(on, "force-cache") && !on.config.moe.force_cache && find(on, "experts")->value == acc.name,
                  "shared cache: what only acted on the stream's cache is gone, and the experts are the device's");
            check(on.config.moe.device_cache_fill_lanes > 0 &&
                      on.config.moe.device_cache_read_ahead == (int) model.n_expert_used,
                  "shared cache: fill lanes from the storage probe, read-ahead the router's top-k");
            PlanRequest pinned;
            pinned.pinned = {"device-cache-fill-lanes", "device-cache-read-ahead", "ubatch"};
            RunConfig typed = long_ctx;
            typed.moe.device_cache_fill_lanes = 3;
            typed.moe.device_cache_read_ahead = 0;
            const Plan kept = plan_run(typed, uma, model, pl, pinned, PlannerPolicy::defaults());
            check(kept.config.moe.device_cache_fill_lanes == 3 && kept.config.moe.device_cache_read_ahead == 0 &&
                      kept.config.graph_width() == typed.graph_width(),
                  "shared cache: typed fill lanes, read-ahead and width are kept",
                  std::to_string(kept.config.moe.device_cache_fill_lanes) + " lanes, read-ahead " +
                      std::to_string(kept.config.moe.device_cache_read_ahead) + ", width " +
                      std::to_string(kept.config.graph_width()));
            PlanRequest no_lend;
            no_lend.pinned = {"device-cache-lend"};
            const Plan unlent = plan_on(no_lend);
            check(!unlent.config.moe.device_cache_lend &&
                      unlent.config.graph_width() == unlent.config.fallback->graph_width(),
                  "shared cache: lending typed off keeps the stream's width");
            // A backend whose buffers are smaller than the cache cannot bind it inside its compute buffer: the
            // cache is then memory of its own beside that buffer, and a pass widened on the lend would hold both.
            for (const uint64_t max : {(uint64_t) 0, (uint64_t) 512 * MiB}) {
                HardwareProfile pieces = uma;
                pieces.devices[1].buffer_max_bytes = max;
                const Plan small = plan_run(long_ctx, pieces, model, pl, PlanRequest{}, PlannerPolicy::defaults());
                const std::string what = max ? "a 512 MiB largest buffer" : "a largest buffer never read";
                check(small.config.moe.device_cache_mb > 0 && !small.config.moe.device_cache_lend &&
                          small.config.graph_width() == small.config.fallback->graph_width(),
                      "shared cache: on " + what + " the cache is not lent and the passes keep their width",
                      std::to_string(small.config.moe.device_cache_mb) + " MiB, width " +
                          std::to_string(small.config.graph_width()));
            }
            // Memory the firmware set aside for the device, which the host never counted: the cache is a
            // buffer of the device's own, so it grows by all of what is free there and the stream behind
            // it keeps its own cache, the host's pool unchanged.
            HardwareProfile reserved = uma;
            reserved.devices[1].private_memory_total = reserved.devices[1].private_memory_free = 2 * GiB;
            const Plan grown = plan_run(long_ctx, reserved, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * dg = find(grown, "device-cache-mb");
            check(grown.config.moe.device_cache_mb == on.config.moe.device_cache_mb + 2048 && grown.config.fallback &&
                      grown.config.fallback->moe.cache_mb == on.config.fallback->moe.cache_mb,
                  "shared cache, reserved memory: the device's cache grows by it, the stream behind keeps its own",
                  std::to_string(grown.config.moe.device_cache_mb) + " vs " +
                      std::to_string(on.config.moe.device_cache_mb));
            check(dg && dg->reason.find("own memory beside it, which the host does not count") != std::string::npos,
                  "shared cache, reserved memory: the plan says how much of the cache is the device's own",
                  dg ? dg->reason : "no line");
        }
        // The three ways a miss reaches a slot (miss_read). In place: the fill's lanes read into the slot. Staged (a
        // backend that does not let the host write its buffers in place): the lanes read into host memory and the
        // backend uploads it, one after the other. Copied (no fill lanes): the cache copies each miss out of the
        // mapping on the copying thread (#876: priced at about 22 tok/s on the best lanes, served at 5.5-8.4).
        {
            const auto priced = [](const Plan & p) {
                const Decision * x = find(p, "device-cache-mb");
                return x ? std::strtod(x->reason.c_str(), nullptr) : 0.0; // "N tok/s with every layer on ..."
            };
            const auto reason = [](const Plan & p) {
                const Decision * x = find(p, "device-cache-mb");
                return x ? x->reason : std::string("no decision");
            };
            HardwareProfile fills = uma, stages = uma;
            fills.devices[1].miss_fill = MissFill::InPlace;
            stages.devices[1].miss_fill = MissFill::Staged;
            stages.devices[1].upload_host_buffer_gibs = 0.5; // the backend's own write, repacking as it goes
            stages.devices[1].upload_gibs = 4.0;             // not the staging's source: unused here
            const Plan in_place = plan_run(long_ctx, fills, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            const Plan staged = plan_run(long_ctx, stages, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            check(priced(in_place) > 0.0 && priced(staged) > 0.0 && priced(staged) < priced(in_place) &&
                      reason(staged).find("read into host memory at") != std::string::npos &&
                      reason(staged).find("uploaded at 0.5 GiB/s") != std::string::npos,
                  "shared cache, staged: the lanes' read and the upload from the device's own host memory, in series",
                  reason(staged));
            check(in_place.config.moe.device_cache_read_ahead > 0 &&
                      (staged.config.moe.device_cache_mb == 0 || staged.config.moe.device_cache_read_ahead == 0),
                  "shared cache, staged: no read-ahead, which only a cache filled in place does");
            HardwareProfile unmeasured = stages;
            unmeasured.devices[1].upload_host_buffer_gibs = unmeasured.devices[1].upload_gibs = 0.0;
            const Plan untimed = plan_run(long_ctx, unmeasured, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            check(reason(untimed).find("the upload's own rate unmeasured") != std::string::npos &&
                      std::fabs(priced(untimed) - priced(in_place)) < 1e-6,
                  "shared cache, staged, the upload unmeasured: the read alone prices it, and the plan says so",
                  reason(untimed));
            HardwareProfile slow_upload = stages;
            slow_upload.devices[1].upload_host_buffer_gibs = 0.02;
            const Plan slowed = plan_run(long_ctx, slow_upload, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            check(slowed.config.moe.device_cache_mb == 0 && slowed.config.moe.enabled,
                  "shared cache, staged behind a slow upload: the stream serves", reason(slowed));

            // Copied: no fill lanes, typed by hand. The copy's rate from the surest source: a decode here, the
            // storage probe's timing, else one lane, said to be unmeasured.
            PlanRequest no_fill;
            no_fill.pinned = {"device-cache-fill-lanes"};
            RunConfig unfilled = long_ctx;
            unfilled.moe.device_cache_fill_lanes = 0;
            const Plan copied = plan_run(unfilled, fills, model, pl, no_fill, PlannerPolicy::defaults());
            check(priced(copied) > 0.0 && priced(copied) < priced(in_place) &&
                      reason(copied).find("copied out of the model's mapping") != std::string::npos &&
                      reason(copied).find("on 1 lane (the copy's own rate unmeasured)") != std::string::npos,
                  "shared cache, no fill lanes: copied, one lane stands in, and the plan says so",
                  std::to_string(priced(copied)) + " vs " + std::to_string(priced(in_place)) + ": " + reason(copied));
            HardwareProfile timed_copy = fills;
            timed_copy.storage.mapped_copy_mibs = 40.0;
            const Plan measured = plan_run(unfilled, timed_copy, model, pl, no_fill, PlannerPolicy::defaults());
            check(reason(measured).find("at 40 MiB/s, as the storage probe copied them") != std::string::npos &&
                      priced(measured) > 0.0 && priced(measured) < priced(copied),
                  "shared cache, the copy timed by the probe: its rate prices the miss, below the one-lane stand-in",
                  reason(measured));
            // A decode here measured what a fault cost its steps: with the bytes a fault moves on that path, it
            // prices the copied miss ahead of the probe's timing; without those bytes the probe's timing stands.
            ModelProfile faulted = model;
            faulted.knobs.decode_fault_s = 100e-6;
            HardwareProfile per_fault = timed_copy;
            per_fault.storage.mapped_copy_fault_bytes = 64.0 * 1024.0; // 64 KiB a fault: 625 MiB/s at 100 us
            const Plan decoded = plan_run(unfilled, per_fault, faulted, pl, no_fill, PlannerPolicy::defaults());
            check(reason(decoded).find("at 625 MiB/s, as a decode here faulted them") != std::string::npos,
                  "shared cache, a decode's fault cost: it prices the copied miss ahead of the probe", reason(decoded));
            const Decision * dr = find(decoded, "read-rate");
            check(dr && dr->reason.find("100 us per major fault") != std::string::npos &&
                      dr->source == Source::Measured,
                  "shared cache, a decode's fault cost: the read-rate line says it", dr ? dr->reason : "none");
            const Plan unconverted = plan_run(unfilled, timed_copy, faulted, pl, no_fill, PlannerPolicy::defaults());
            check(reason(unconverted).find("as the storage probe copied them") != std::string::npos,
                  "shared cache, a fault cost with no bytes a fault moves: the probe's timing stands",
                  reason(unconverted));
            // Where the storage's one lane is slow enough the copy loses to the stream; the same lane with the
            // fill on its lanes keeps the cache.
            HardwareProfile slow = fills;
            for (RateSample & s : slow.storage.rate_curve)
                if (s.lanes == 1) s.mib_per_s = 20.0;
            const Plan streamed = plan_run(unfilled, slow, model, pl, no_fill, PlannerPolicy::defaults());
            check(streamed.config.moe.device_cache_mb == 0 && streamed.config.moe.enabled,
                  "shared cache, copied on a slow lane: the stream serves", reason(streamed));
            const Plan kept = plan_run(long_ctx, slow, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            check(kept.config.moe.device_cache_mb > 0,
                  "shared cache, the same slow lane filled in place: the cache still serves, on the best lanes");
        }
        // A backend that runs the expert matmul but not over a view would leave the cache unread: the stream
        // keeps the cores, and the plan says so on the cache's setting. Unasked, the cache stands as before.
        {
            HardwareProfile no_view = uma;
            no_view.devices[1].runs_expert_view = Tri::No;
            const Plan p = plan_run(long_ctx, no_view, model, pl, PlanRequest{}, PlannerPolicy::defaults());
            const Decision * why = find(p, "device-cache-mb");
            check(p.config.moe.device_cache_mb == 0 && p.config.n_gpu_layers == 0 && p.config.moe.enabled && why &&
                      why->value == "0" && why->reason.find("view of a larger tensor") != std::string::npos,
                  "shared cache, a device that refuses a view: streamed on the cores, with the reason",
                  why ? why->reason : "no decision");
            check(plan_run(long_ctx, uma, model, pl, PlanRequest{}, PlannerPolicy::defaults())
                          .config.moe.device_cache_mb > 0,
                  "shared cache, a profile that never asked about a view: the cache serves");
        }
        // A device named to write the answer gets the layers where it can take them, though it is the slower
        // side; where it cannot, the plan says why on the setting, and what writes the answer instead.
        {
            const std::string acc_name = uma.devices[1].name;
            HardwareProfile slow = uma;
            slow.devices[1].memory_bandwidth_gibs = 2.0;
            check(plan_run(long_ctx, slow, model, pl, PlanRequest{}, PlannerPolicy::defaults()).config.n_gpu_layers ==
                      0,
                  "named device: left to the plan, a slower device writes nothing");
            RunConfig typed = long_ctx;
            std::string err;
            check(find_param("devices")->set(typed, acc_name, err), "named device: devices take its name", err);
            PlanRequest named;
            named.pinned = {"devices"};
            const auto on_both = [&](const HardwareProfile & h, const ModelProfile & mp, RunConfig c, PlanRequest r) {
                return plan_run(c, h, mp, pl, r, PlannerPolicy::defaults());
            };
            const Plan given = on_both(slow, model, typed, named);
            check(given.config.n_gpu_layers > 0 && given.config.device_split.size() == 1 &&
                      given.config.device_split.front().first == acc_name && !find(given, "devices"),
                  "named device: it takes every layer though the cores are priced faster, and nothing is unmet");
            // Named for the prompt too: one placement serves both, not two that exclude each other.
            RunConfig both = typed;
            both.prefill.device = acc_name;
            PlanRequest both_named = named;
            both_named.pinned.push_back("prefill-device");
            const Plan two = on_both(slow, model, both, both_named);
            check(two.config.n_gpu_layers > 0 && !two.config.prefill.enabled() && validate(two.config).ok,
                  "named device: named for the prompt as well, its layers read the prompt", validate(two.config).error);
            // A prompt device of the caller's elsewhere stays the only one: the answer is the cores'.
            RunConfig split = typed;
            split.prefill.device = "OTHER0";
            const Plan other = on_both(slow, model, split, both_named);
            const Decision * u = find(other, "devices");
            check(other.config.n_gpu_layers == 0 && other.config.prefill.device == "OTHER0" && u && u->unmet &&
                      u->brief.find("{prefill-device} is set to OTHER0") != std::string::npos,
                  "named device: beside another prompt device it writes nothing, and the plan says so",
                  u ? u->brief : "no decision");
            // The facts that keep it out, each said on the setting.
            HardwareProfile no_op = slow, no_view = slow, wrong = slow, untimed = slow;
            no_op.devices[1].runs_expert_op = Tri::No;
            no_view.devices[1].runs_expert_view = Tri::No;
            wrong.devices[1].identity_ok = Tri::No;
            untimed.devices[1].memory_bandwidth_gibs = 0.0;
            untimed.devices[1].wide_matmul_gibs = 30.0;
            untimed.devices[1].wide_identity_ok = Tri::Yes;
            ModelProfile failed = model;
            failed.knobs.device_cache_unviable = MeasuredKnobs::unviable_max;
            const struct {
                const char * what;
                HardwareProfile hw;
                ModelProfile mp;
                const char * says;
            } kept_out[] = {{"a format it lacks", no_op, model, "in the format of this file"},
                            {"a cache it does not compute from", no_view, model, "from a cache in its memory"},
                            {"results that differ", wrong, model, "did not match the CPU's"},
                            {"no speed measured", untimed, model, "could not be measured"},
                            {"loads that failed", slow, failed, "loads of this model on it failed"}};
            for (const auto & k : kept_out) {
                const Plan p = on_both(k.hw, k.mp, typed, named);
                const Decision * why = find(p, "devices");
                check(p.config.n_gpu_layers == 0 && why && why->unmet && why->value == acc_name &&
                          why->brief.find(k.says) != std::string::npos,
                      std::string("named device: ") + k.what + " keeps it out, and the setting says so",
                      why ? why->brief : "no decision");
            }
            // A cache size of the caller's keeps the stream on the cores: the reason is that setting.
            PlanRequest with_cache = named;
            with_cache.pinned.push_back("cache-mb");
            const Plan cached = on_both(slow, model, typed, with_cache);
            const Decision * cw = find(cached, "devices");
            check(cw && cw->brief.find("{cache-mb}, which you set") != std::string::npos,
                  "named device: a setting of the caller's that keeps it out is named", cw ? cw->brief : "no decision");
        }
        // A size typed by hand asks for this side at that size; the placement is still the plan's. Skipping
        // the side left the stream on the cores beside a cache nothing could use, and the load failed.
        {
            PlanRequest sized;
            sized.pinned = {"device-cache-mb"};
            RunConfig typed = long_ctx;
            typed.moe.device_cache_mb = 3000;
            const Plan p = plan_run(typed, uma, model, pl, sized, PlannerPolicy::defaults());
            const Decision * ds = find(p, "device-cache-mb");
            check(p.config.moe.device_cache_mb == 3000 && !p.config.moe.enabled && p.config.n_gpu_layers > 0 &&
                      p.config.device_use != DeviceUse::CpuOnly && p.config.trial.device_tier == -1 && ds &&
                      ds->source == Source::Operator,
                  "shared cache, size typed: every layer on the device at that size, not timed as the plan's",
                  ds ? ds->reason : "no decision");
            typed.moe.device_cache_mb = 0;
            const Plan none = plan_run(typed, uma, model, pl, sized, PlannerPolicy::defaults());
            check(none.config.moe.device_cache_mb == 0 && none.config.moe.enabled,
                  "shared cache, size typed 0: the stream stays");
        }
        // A request is its prompt too. Both decodes timed, the cache's faster: it serves while no prompt is
        // timed. Once it served prompts here and the stream's prompt is not timed, the stream serves a load
        // to time it; with both, a request's time decides: long prompts here go to the stream, whose prompt
        // runs nearly twice as fast, and short ones to the cache's decode.
        {
            const auto on_cache = [](const Plan & p) {
                return p.config.moe.device_cache_mb > 0 && !p.config.moe.enabled;
            };
            ModelProfile timed = model;
            timed.knobs.device_cache_tps = 24.0;
            timed.knobs.no_device_cache_tps = 17.0;
            timed.knobs.mix_requests = 1000;
            timed.knobs.mix_gen_tokens = 32.0;
            timed.knobs.mix_wide_prompt_tokens = 1500.0;
            const auto plan_with = [&](const ModelProfile & m) {
                return plan_run(long_ctx, uma, m, pl, PlanRequest{}, PlannerPolicy::defaults());
            };
            check(on_cache(plan_with(timed)), "shared cache, prompts untimed: the faster decode serves");
            timed.knobs.device_cache_prompt_tps = 255.0;
            timed.knobs.device_cache_prompt_at = 1505.0;
            check(on_cache(plan_with(timed)), "shared cache, only the cache's prompt timed: the decode decides");
            timed.knobs.no_device_cache_prompt_tps = 470.0;
            timed.knobs.no_device_cache_prompt_at = 1505.0;
            const Plan long_prompts = plan_with(timed);
            const Decision * dl = find(long_prompts, "device-cache-mb");
            check(!on_cache(long_prompts) && dl && dl->reason.find("a request here is") != std::string::npos,
                  "shared cache, long prompts here: the stream, whose prompt is faster, serves a request sooner",
                  dl ? dl->reason : "no decision");
            timed.knobs.mix_gen_tokens = 400.0;
            timed.knobs.mix_wide_prompt_tokens = 40.0;
            const Plan short_prompts = plan_with(timed);
            check(on_cache(short_prompts), "shared cache, short prompts here: the cache's decode decides",
                  find(short_prompts, "device-cache-mb") ? find(short_prompts, "device-cache-mb")->reason : "");
        }
        // No load timed both prompts, and the probe says the device computes one far slower than the cores:
        // the faster decode does not carry a request there. A probe can only rule a side out, so a device
        // whose prompt is as fast or faster, or was not probed, is weighed as before.
        {
            const auto cache_of = [&](const HardwareProfile & h, const ModelProfile & m, const PlanRequest & r) {
                return plan_run(long_ctx, h, m, pl, r, PlannerPolicy::defaults());
            };
            const auto why = [&](const Plan & p) {
                const Decision * d = find(p, "device-cache-mb");
                return d ? d->reason : std::string("no decision");
            };
            const auto on_cache = [](const Plan & p) {
                return p.config.moe.device_cache_mb > 0 && !p.config.moe.enabled;
            };
            const std::string lags = "computes a prompt-wide layer at";
            for (const bool timed : {false, true}) {
                const std::string at = timed ? "decodes timed" : "decodes priced";
                ModelProfile m = model;
                if (timed) {
                    m.knobs.device_cache_tps = 24.0;
                    m.knobs.no_device_cache_tps = 10.0;
                }
                HardwareProfile h = uma;
                h.host_wide_matmul_gibs = 40.0;
                h.devices[1].wide_matmul_gibs = 1.5;
                const Plan slow = cache_of(h, m, PlanRequest{});
                check(!on_cache(slow) && why(slow).find(lags) != std::string::npos,
                      "shared cache, " + at + ", prompts far slower on the device: the stream serves", why(slow));
                h.devices[1].wide_matmul_gibs = 40.0;
                const Plan even = cache_of(h, m, PlanRequest{});
                check(on_cache(even) && why(even).find(lags) == std::string::npos,
                      "shared cache, " + at + ", prompts as fast on the device: the decode decides", why(even));
                h.devices[1].wide_matmul_gibs = 0.0;
                check(on_cache(cache_of(h, m, PlanRequest{})),
                      "shared cache, " + at + ", the device's prompt not probed: the decode decides");
            }
            // The device asked for by hand is not weighed, slow prompt or not.
            HardwareProfile h = uma;
            h.host_wide_matmul_gibs = 40.0;
            h.devices[1].wide_matmul_gibs = 1.5;
            RunConfig typed = long_ctx;
            typed.moe.device_cache_mb = 512;
            PlanRequest sized;
            sized.pinned = {"device-cache-mb"};
            check(plan_run(typed, h, model, pl, sized, PlannerPolicy::defaults()).config.moe.device_cache_mb == 512,
                  "shared cache, size typed on a device slow on prompts: it stands");
        }
    }

    // ── a draft where the plan serves from a device expert cache ──
    // The draft rule asks the plan as it will serve: a device expert cache that holds a verify's experts
    // keeps the verify's reads in memory as a model held whole does, so the model's own head is timed and
    // kept there by the same verdict. Every other decision across loads is settled in the record, so the
    // draft is the one this load times.
    {
        HardwareProfile uma = unified();
        uma.host_bandwidth_gibs = 60.0;
        ComputeDevice & acc = uma.devices[1];
        acc.usable = Tri::Yes;
        acc.runs_expert_op = Tri::Yes;
        acc.identity_ok = Tri::Yes;
        acc.memory_bandwidth_gibs = 120.0;
        Placement pl;
        pl.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < model.n_layer; ++il)
            pl.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        pl.compute_width = 8192;
        pl.host_compute_per_token = 256 * KiB;
        pl.raw_host_compute_bytes = 8192ull * 256 * KiB;
        pl.n_ctx = 16384;
        RunConfig long_ctx = base_cfg();
        long_ctx.n_ctx = 16384;
        ModelProfile settled = model;
        settled.knobs.device_cache_tps = 40.0; // the cache side timed, and faster than the stream's price
        settled.knobs.set_device_answer(acc.name, 1);
        ModelProfile headed = settled;
        headed.has_mtp = true;
        PlanRequest keep;
        keep.measure_knobs = true;
        const auto plan_on = [&](const RunConfig & c, const ModelProfile & m, const PlanRequest & r) {
            return plan_run(c, uma, m, pl, r, PlannerPolicy::defaults());
        };
        const auto on_cache = [](const Plan & p) { return p.config.moe.device_cache_mb > 0 && !p.config.moe.enabled; };

        // Unmeasured: this load drafts, at the policy's width, and times it.
        const Plan first = plan_on(long_ctx, headed, keep);
        const Decision * d = find(first, "spec");
        check(on_cache(first) && first.config.spec.is_mtp() && first.config.trial.spec_side == 1 && d &&
                  d->value == "mtp" && first.config.spec.draft_max == PlannerPolicy::defaults().draft_tokens &&
                  validate(first.config).ok,
              "device-cache draft: a cache holding a verify drafts with the model's head, and times it",
              d ? d->reason : "no decision");
        check(!first.config.fallback || !first.config.fallback->spec.enabled(),
              "device-cache draft: the stream behind the device does not draft");

        // Unified memory Load 1 (no device_cache_tps, unconfirmed device answer): MTP still arms on Load 1
        // alongside answer_device, while fallback (CPU stream) stays undrafted; Load 2 stays settled.
        {
            ModelProfile uma_l1 = model;
            uma_l1.has_mtp = true;
            const Plan l1 = plan_on(long_ctx, uma_l1, keep);
            check(on_cache(l1) && l1.config.spec.is_mtp() &&
                      l1.config.trial.spec_side == KnobTrialConfig::spec_side_head &&
                      l1.config.trial.device_tier == -1 && l1.config.trial.answer_device == acc.name &&
                      (!l1.config.fallback || !l1.config.fallback->spec.enabled()) && validate(l1.config).ok,
                  "mtp load 1, unified memory: arms MTP alongside answer_device, stream fallback undrafted",
                  "cache=" + std::to_string(l1.config.moe.device_cache_mb) + " spec=" + l1.config.spec.source_name() +
                      " spec_side=" + std::to_string(l1.config.trial.spec_side) +
                      " tier=" + std::to_string(l1.config.trial.device_tier) +
                      " answer=" + l1.config.trial.answer_device + "; " + validate(l1.config).error);

            ModelProfile uma_l2 = uma_l1;
            uma_l2.knobs.device_cache_tps = 24.0;
            uma_l2.knobs.device_cache_draft_tps = 34.0;
            uma_l2.knobs.spec_tps = 34.0;
            uma_l2.knobs.no_spec_tps = 24.0;
            uma_l2.knobs.set_device_answer(acc.name, 1);
            const Plan l2 = plan_on(long_ctx, uma_l2, keep);
            check(on_cache(l2) && l2.config.spec.is_mtp() && l2.config.trial.spec_side == -1 &&
                      l2.config.trial.device_tier == -1 && l2.config.trial.width_side == -1 &&
                      l2.config.trial.staging_side == -1 && l2.config.trial.answer_device.empty() &&
                      validate(l2.config).ok,
                  "mtp load 2, unified memory: settled with all trials and answer_device cleared",
                  std::string("spec=") + l2.config.spec.source_name() +
                      " spec_side=" + std::to_string(l2.config.trial.spec_side) + " tier=" +
                      std::to_string(l2.config.trial.device_tier) + " answer=" + l2.config.trial.answer_device);

            // External draft files wait for Load 2 during an unconfirmed answer_device check so peak RAM
            // beside the CPU reference context stays bounded.
            ModelProfile ext_head_m = model;
            ext_head_m.has_mtp = false;
            ext_head_m.mtp_head_file = {"/m/mtp-head.gguf", 600 * MiB};
            const Plan ext_head = plan_on(long_ctx, ext_head_m, keep);
            check(on_cache(ext_head) && !ext_head.config.spec.enabled() && ext_head.config.trial.device_tier == 1 &&
                      ext_head.config.trial.answer_device == acc.name,
                  "mtp load 1, unified memory: external mtp_head_file waits for Load 2 during answer_device");

            ModelProfile ext_dft_m = model;
            ext_dft_m.has_mtp = false;
            ext_dft_m.drafter = {"/m/drafter.gguf", 900 * MiB, 5, 5};
            const Plan ext_dft = plan_on(long_ctx, ext_dft_m, keep);
            check(on_cache(ext_dft) && !ext_dft.config.spec.enabled() && ext_dft.config.trial.device_tier == 1 &&
                      ext_dft.config.trial.answer_device == acc.name,
                  "mtp load 1, unified memory: external drafter waits for Load 2 during answer_device");
        }

        // A head in a file of its own, paired by the front-end: the same side, armed naming the file.
        {
            ModelProfile filed = settled;
            filed.mtp_head_file = {"/m/mtp-head.gguf", 600 * MiB};
            const Plan f = plan_on(long_ctx, filed, keep);
            check(f.config.spec.is_mtp() && f.config.spec.mtp_head == "/m/mtp-head.gguf" &&
                      f.config.trial.spec_side == 1 && validate(f.config).ok,
                  "device-cache draft: a paired head file drafts like the model's own head, naming the file");
            PlanRequest typed = keep;
            typed.pinned = {"mtp-head"};
            check(plan_on(long_ctx, filed, typed).config.spec.is_mtp(),
                  "device-cache draft: a typed mtp-head without spec=mtp is the pairing, not a pin");
            ModelProfile slower = filed;
            slower.knobs.spec_tps = 20.0;
            slower.knobs.no_spec_tps = 24.0;
            const Plan off = plan_on(long_ctx, slower, keep);
            check(!off.config.spec.enabled() && off.config.spec.mtp_head.empty() && validate(off.config).ok,
                  "device-cache draft: a paired head file measured slower is left out, and the run opens");
        }

        // No head: nothing armed, nothing said.
        const Plan headless = plan_on(long_ctx, settled, keep);
        check(on_cache(headless) && !headless.config.spec.enabled() && !find(headless, "spec") &&
                  headless.config.trial.spec_side < 0,
              "device-cache draft: a model without a head arms none");
        check(first.config.moe.device_cache_mb == headless.config.moe.device_cache_mb,
              "device-cache draft, shared memory: the cache is not charged for the draft (the host's ledger is)");

        // Both sides measured: a draft slower, or inside the margin, is turned off; past it, kept.
        for (const auto & c : {std::make_tuple(20.0, 24.0, false), std::make_tuple(25.0, 24.0, false),
                               std::make_tuple(34.6, 24.2, true)}) {
            ModelProfile m = headed;
            m.knobs.spec_tps = std::get<0>(c);
            m.knobs.no_spec_tps = std::get<1>(c);
            const Plan p = plan_on(long_ctx, m, keep);
            const Decision * e = find(p, "spec");
            const bool kept = std::get<2>(c);
            check(on_cache(p) && p.config.spec.is_mtp() == kept && p.config.trial.spec_side < 0 && e &&
                      e->source == Source::Measured && e->value == (kept ? "mtp" : "off"),
                  std::string("device-cache draft, measured ") + (kept ? "faster: kept" : "not faster: off"),
                  e ? e->reason : "no decision");
        }

        // A request is its prompt too: a draft computes every prompt again in a context of its own. Both
        // decodes measured with the draft past the margin; where this machine's requests bring long
        // prompts and both sides' prompts are timed, the draft's slower prompt costs more than its decode
        // saves, and short prompts leave the decode to decide, as does a prompt timed on one side only.
        {
            ModelProfile m = headed;
            m.knobs.spec_tps = 34.6;
            m.knobs.no_spec_tps = 24.2;
            m.knobs.mix_requests = 1000;
            m.knobs.mix_gen_tokens = 300.0;
            m.knobs.mix_wide_prompt_tokens = 4096.0;
            check(plan_on(long_ctx, m, keep).config.spec.is_mtp(),
                  "device-cache draft, no prompt timed: the decode keeps it");
            m.knobs.spec_prompt_tps = 200.0;
            m.knobs.spec_prompt_at = 4096.0;
            const Plan one = plan_on(long_ctx, m, keep);
            check(one.config.spec.is_mtp() && one.config.trial.spec_side < 0,
                  "device-cache draft, only the draft's prompt timed: the decode decides, kept");
            m.knobs.no_spec_prompt_tps = 470.0;
            m.knobs.no_spec_prompt_at = 4096.0;
            const Plan long_prompts = plan_on(long_ctx, m, keep);
            const Decision * dl = find(long_prompts, "spec");
            check(!long_prompts.config.spec.enabled() && dl && dl->source == Source::Measured &&
                      dl->reason.find("a request here is") != std::string::npos,
                  "device-cache draft, long prompts here: no draft, which serves a request sooner",
                  dl ? dl->reason : "no decision");
            m.knobs.mix_gen_tokens = 400.0;
            m.knobs.mix_wide_prompt_tokens = 40.0;
            const Plan chat = plan_on(long_ctx, m, keep);
            check(chat.config.spec.is_mtp() && chat.config.trial.spec_side < 0,
                  "device-cache draft, short prompts here: the draft's decode decides, kept");
        }

        // ── the side is chosen with the draft it would serve with ──
        // The rates of a 16 GB laptop and a 35B MoE model: the cache without a draft timed slower than the
        // stream, and drafting from it the fastest of all. Weighed without its draft the cache lost for good.
        {
            ModelProfile lost_alone = headed;
            lost_alone.knobs.device_cache_tps = 13.4;
            lost_alone.knobs.no_device_cache_tps = 19.8;
            for (const int d : {PlannerPolicy::defaults().draft_tokens, PlannerPolicy::defaults().draft_tokens_wide}) {
                VerifyCurve v;
                v.width = (uint32_t) (1 + d);
                v.bytes_per_step = lost_alone.token_cycle_bytes * 8 / 5;
                v.curve = prior_hit_curve(lost_alone.expert_bytes, lost_alone.token_cycle_bytes);
                lost_alone.verify_curves.push_back(v);
            }
            const auto why = [&](const Plan & p) {
                const Decision * x = find(p, "device-cache-mb");
                return x ? x->reason : std::string("no decision");
            };
            const auto streams = [](const Plan & p) {
                return p.config.moe.enabled && p.config.moe.device_cache_mb == 0 && !p.config.spec.enabled();
            };
            const Plan tried = plan_on(long_ctx, lost_alone, keep);
            check(on_cache(tried) && tried.config.spec.is_mtp() && tried.config.trial.spec_side == 1 &&
                      tried.config.trial.device_tier < 0 && validate(tried.config).ok &&
                      why(tried).find("the model's own head") != std::string::npos,
                  "side with its draft: a cache that lost alone is served once with its draft, and timed", why(tried));
            // The side is weighed at the rate the draft's own rule gives the configuration that serves: asked on a
            // part of it (no fill lanes yet) the same draft was priced on copied misses and never paid.
            const Decision * spec_said = find(tried, "spec");
            const auto rate_after = [](const std::string & text, const std::string & mark) {
                const size_t at = text.find(mark);
                return at == std::string::npos ? -1.0 : std::atof(text.c_str() + at + mark.size());
            };
            const double weighed_at = rate_after(why(tried), "it decodes at ");
            const double served_at = spec_said ? rate_after(spec_said->reason, "on this machine (") : -2.0;
            check(weighed_at > 0.0 && std::fabs(weighed_at - served_at) < 0.02,
                  "side with its draft: weighed at the price of the configuration that serves",
                  std::to_string(weighed_at) + " against " + std::to_string(served_at));
            ModelProfile none = lost_alone;
            none.has_mtp = false;
            check(streams(plan_on(long_ctx, none, keep)), "side with its draft: no draft, the faster stream stays");
            ModelProfile won = lost_alone;
            won.knobs.spec_tps = 33.0;
            won.knobs.no_spec_tps = 15.0;
            won.knobs.spec_accept = 0.6;
            won.knobs.spec_draft = PlannerPolicy::defaults().draft_tokens;
            const Plan kept = plan_on(long_ctx, won, keep);
            check(on_cache(kept) && kept.config.spec.is_mtp() && !names_side(kept.config.trial),
                  "side with its draft: measured faster, the pair stays and no load times anything", why(kept));
            ModelProfile slow = won;
            slow.knobs.spec_tps = 18.0;
            check(streams(plan_on(long_ctx, slow, keep)),
                  "side with its draft: measured slower than the stream, the stream is back",
                  why(plan_on(long_ctx, slow, keep)));
            ModelProfile failed = lost_alone;
            failed.knobs.spec_unviable = MeasuredKnobs::unviable_max;
            check(streams(plan_on(long_ctx, failed, keep)),
                  "side with its draft: a draft whose loads failed here counts for nothing");
            RunConfig sampled = long_ctx;
            sampled.sampling.temp = 0.8f;
            check(streams(plan_on(sampled, lost_alone, keep)),
                  "side with its draft: a session the plan arms no draft in is weighed without one");
            // The head in a file of its own: the plan made again with it armed keeps the side too.
            ModelProfile filed = lost_alone;
            filed.has_mtp = false;
            filed.mtp_head_file = {"/m/mtp-head.gguf", 600 * MiB};
            const Plan f = plan_on(long_ctx, filed, keep);
            check(on_cache(f) && f.config.spec.mtp_head == "/m/mtp-head.gguf" && f.config.trial.spec_side == 1 &&
                      validate(f.config).ok,
                  "side with its draft: a head in a file of its own is weighed the same", why(f));

            // A draft the caller typed: each side at what its drafting loads decoded, never at what it
            // decodes without one, and each is timed until it has that rate.
            RunConfig with_head = long_ctx;
            with_head.spec.source = DraftSource::mtp;
            with_head.spec.draft_max = PlannerPolicy::defaults().draft_tokens;
            PlanRequest pinned = keep;
            pinned.pinned = {"spec"};
            const Plan first_typed = plan_on(with_head, lost_alone, pinned);
            check(on_cache(first_typed) && first_typed.config.trial.device_tier == 1,
                  "typed draft: the sides' rates without a draft do not decide, and this load times its own",
                  why(first_typed));
            ModelProfile both = lost_alone;
            both.knobs.device_cache_draft_tps = 33.0;
            both.knobs.no_device_cache_draft_tps = 21.0;
            const Plan settled_typed = plan_on(with_head, both, pinned);
            check(on_cache(settled_typed) && settled_typed.config.spec.is_mtp() &&
                      !names_side(settled_typed.config.trial),
                  "typed draft: both sides timed drafting, the faster serves every load", why(settled_typed));
            std::swap(both.knobs.device_cache_draft_tps, both.knobs.no_device_cache_draft_tps);
            const Plan other = plan_on(with_head, both, pinned);
            check(other.config.moe.enabled && other.config.spec.is_mtp() && !names_side(other.config.trial),
                  "typed draft: the stream where it drafts faster", why(other));
        }

        // A draft typed by hand is the person's: kept as typed, the rule silent. A width typed alone is
        // the width the rule arms.
        {
            RunConfig typed = long_ctx;
            typed.spec.source = DraftSource::mtp;
            typed.spec.draft_max = 5;
            PlanRequest pinned = keep;
            pinned.pinned = {"spec", "draft"};
            const Plan p = plan_on(typed, headed, pinned);
            check(p.config.spec.is_mtp() && p.config.spec.draft_max == 5 && p.config.trial.spec_side < 0 &&
                      !find(p, "spec"),
                  "device-cache draft: a typed --mtp and --draft are kept");
            RunConfig width = long_ctx;
            width.spec.draft_max = 2;
            PlanRequest width_only = keep;
            width_only.pinned = {"draft"};
            const Plan w = plan_on(width, headed, width_only);
            check(w.config.spec.is_mtp() && w.config.spec.draft_max == 2 && w.config.trial.spec_side == 1,
                  "device-cache draft: a typed --draft alone is the width armed",
                  std::to_string(w.config.spec.draft_max));
        }

        // A cache that holds a token but not a verify's union: no draft. The model's token cycle is set
        // to half the cache this plan gives it, so the cache rule still serves and a verify of 1 + 3
        // tokens is twice what the cache holds.
        {
            const uint64_t cache = (uint64_t) first.config.moe.device_cache_mb << 20;
            ModelProfile wide = headed;
            wide.token_cycle_bytes = cache / 2;
            const Plan p = plan_on(long_ctx, wide, keep);
            const uint64_t got = (uint64_t) p.config.moe.device_cache_mb << 20;
            const bool shaped = on_cache(p) && got >= wide.token_cycle_bytes && got < 4 * wide.token_cycle_bytes;
            check(shaped && !p.config.spec.enabled() && !find(p, "spec"),
                  "device-cache draft: a cache under a verify's union arms none",
                  std::to_string(p.config.moe.device_cache_mb) + " MiB cache, cycle " +
                      std::to_string(wide.token_cycle_bytes >> 20) + " MiB");
        }

        // The stream on the cores: a verify widens its reads from the file, so no draft is offered.
        {
            PlanRequest stream = keep;
            stream.pinned = {"moe-stream"};
            RunConfig streamed = long_ctx;
            streamed.moe.enabled = true;
            const Plan p = plan_on(streamed, headed, stream);
            check(p.config.moe.enabled && p.config.moe.device_cache_mb == 0 && !p.config.spec.enabled() &&
                      !find(p, "spec"),
                  "device-cache draft: the stream on the cores arms none");
        }
    }

    // ── a draft on a card with memory of its own, served from its device expert cache ──
    {
        HardwareProfile card = desktop();
        card.residency_budget = 80 * GiB;
        card.memory_total = 125 * GiB;
        card.host_bandwidth_gibs = 4.0; // slow cores: the device tier serves (the device-tier test above)
        ComputeDevice & gpu = card.devices[0];
        gpu.memory_total = 24 * GiB;
        gpu.memory_free = 23 * GiB;
        gpu.usable = Tri::Yes;
        gpu.runs_expert_op = Tri::Yes;
        gpu.identity_ok = Tri::Yes;
        gpu.memory_bandwidth_gibs = 881.0;
        gpu.upload_gibs = 24.0;
        gpu.split_seconds = 20e-6;
        Placement half;
        half.fitted = true;
        half.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < 24; ++il)
            half.host_expert_layers.push_back(il);
        for (uint32_t il = 0; il < model.n_layer; ++il)
            half.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        half.override_patterns.assign(half.all_expert_patterns.begin(), half.all_expert_patterns.begin() + 24);
        half.device_bytes = 9 * GiB + 3 * GiB;
        ModelProfile headed = model;
        headed.has_mtp = true;
        headed.knobs.device_cache_tps = 40.0;
        headed.knobs.no_device_cache_tps = 20.0;
        PlanRequest keep;
        keep.measure_knobs = true;
        const Plan p = plan_run(base_cfg(), card, headed, half, keep, PlannerPolicy::defaults());
        const Decision * d = find(p, "spec");
        check(p.config.moe.device_cache_mb > 0 && p.config.spec.is_mtp() && p.config.trial.spec_side == 1 &&
                  validate(p.config).ok,
              "device-cache draft, a card: its expert cache holding a verify drafts, and times it",
              d ? d->reason : "no decision");

        // The same card where only the upload from the device's own host buffer was measured: a miss is
        // priced at that rate, as the device tier prices it, so the draft is weighed against a priced
        // decode without one. Pricing the miss on the pageable rate alone left the speculation unpriced.
        {
            HardwareProfile buffered = card;
            buffered.devices[0].upload_gibs = 0.0;
            buffered.devices[0].upload_host_buffer_gibs = 24.0;
            const Plan q = plan_run(base_cfg(), buffered, headed, half, keep, PlannerPolicy::defaults());
            const Decision * dq = find(q, "spec");
            check(q.config.moe.device_cache_mb > 0 && dq && dq->reason.find("priced without") != std::string::npos,
                  "device-cache draft, a card with only its host buffer's upload measured: the draft is priced",
                  dq ? dq->reason : "no decision");
        }

        // The draft's own bytes on the card: its weights (the head's block inside the file), one block's
        // share of the target's KV there, and its own graph's compute at the width a draft context is
        // reserved at (the fitter's slope per token, without the target's intercept). None is in the fitter's
        // placement, so a cache sized without them fills the card the draft then needs (a 24 GB card ran out of
        // memory reserving a draft of 3 beside a 15.2 GB cache).
        Placement busy = half;
        busy.device_context_bytes = 4 * GiB;
        busy.device_compute_bytes = 2 * GiB;
        busy.compute_width = 512;
        busy.device_compute_per_token = 2 * MiB;
        ModelProfile block = headed;
        block.mtp_block_bytes = 1 * GiB;
        const uint32_t width =
            (uint32_t) std::max(1 + PlannerPolicy::defaults().draft_tokens, SpecConfig::draft_context_ubatch);
        const uint64_t charge =
            block.mtp_block_bytes + busy.device_context_bytes / model.n_layer + busy.device_compute_per_token * width;
        ModelProfile no_head = block;
        no_head.has_mtp = false;
        const Plan bare = plan_run(base_cfg(), card, no_head, busy, keep, PlannerPolicy::defaults());
        const int whole = bare.config.moe.device_cache_mb;
        check(whole > 0 && !bare.config.spec.enabled(), "draft on a card: without a draft the cache is whole",
              std::to_string(whole) + " MiB");
        const auto shrunk_by = [&](const Plan & q) { return (uint64_t) (whole - q.config.moe.device_cache_mb) << 20; };
        const auto near = [](uint64_t a, uint64_t b) { return (a > b ? a - b : b - a) <= MiB; }; // MiB rounding

        // The plan arms the head: the cache gives the draft its bytes.
        const Plan armed = plan_run(base_cfg(), card, block, busy, keep, PlannerPolicy::defaults());
        const Decision * da = find(armed, "spec");
        const Decision * dc = find(armed, "device-cache-mb");
        check(armed.config.spec.is_mtp() && near(shrunk_by(armed), charge) && dc &&
                  dc->value == std::to_string(armed.config.moe.device_cache_mb) && da &&
                  da->reason.find("gives the draft") != std::string::npos,
              "draft on a card, armed by the plan: the cache shrinks by the draft's bytes",
              std::to_string(armed.config.moe.device_cache_mb) + " MiB of " + std::to_string(whole) + ", charge " +
                  std::to_string(charge >> 20) + " MiB");
        // The rows of the target's hidden states the head reads are as wide as llama.cpp says: a model with
        // several residual streams hands its head all of them.
        {
            ModelProfile rows = block;
            rows.n_embd = 2048;
            Placement streams = busy;
            streams.head_row_width = 4 * rows.n_embd;
            const Plan one = plan_run(base_cfg(), card, rows, busy, keep, PlannerPolicy::defaults());
            const Plan four = plan_run(base_cfg(), card, rows, streams, keep, PlannerPolicy::defaults());
            const uint64_t row_bytes = 4ull * rows.n_embd * (uint64_t) (one.config.n_ctx + 1);
            check(one.config.spec.is_mtp() && four.config.spec.is_mtp() && near(shrunk_by(one), charge + row_bytes) &&
                      near(shrunk_by(four), charge + 4 * row_bytes),
                  "draft on a card: the head's rows are charged at the width llama.cpp gives them",
                  std::to_string(shrunk_by(one) >> 20) + " and " + std::to_string(shrunk_by(four) >> 20) + " MiB");
        }
        // The draft decided off on its measurements keeps the whole cache.
        {
            ModelProfile timed = block;
            timed.knobs.spec_tps = 30.0;
            timed.knobs.no_spec_tps = 40.0;
            const Plan off = plan_run(base_cfg(), card, timed, busy, keep, PlannerPolicy::defaults());
            check(!off.config.spec.enabled() && off.config.trial.spec_side < 0 &&
                      off.config.moe.device_cache_mb == whole,
                  "draft on a card, no draft decided: the cache is whole");
        }
        // The head timed and the decode without it not: the head is timed again, beside the cache it shrank.
        {
            ModelProfile timed = block;
            timed.knobs.spec_tps = 30.0;
            const Plan again = plan_run(base_cfg(), card, timed, busy, keep, PlannerPolicy::defaults());
            check(again.config.spec.is_mtp() && again.config.trial.spec_side == KnobTrialConfig::spec_side_head &&
                      near(shrunk_by(again), charge),
                  "draft on a card, the side without it untimed: the head's load times it in windows");
        }
        // A draft typed by hand is charged before the cache is sized.
        {
            RunConfig typed = base_cfg();
            typed.spec.source = DraftSource::mtp;
            typed.spec.draft_max = PlannerPolicy::defaults().draft_tokens;
            PlanRequest pinned;
            pinned.pinned = {"spec", "draft"};
            const Plan q = plan_run(typed, card, block, busy, pinned, PlannerPolicy::defaults());
            check(q.config.spec.is_mtp() && near(shrunk_by(q), charge),
                  "draft on a card, typed by hand: the cache shrinks by the draft's bytes",
                  std::to_string(q.config.moe.device_cache_mb) + " MiB of " + std::to_string(whole));
        }
        // The head reads the target's hidden states from rows the target keeps on its output device, F32,
        // n_embd x (batch + 1), the batch being the context (llama.cpp's h_nextn_dev_alloc). On a rented
        // 16 GB card Qwen3.6-35B at a 16k context armed its head beside a 9842 MiB cache that left none of
        // those 128 MiB: the buffer fell back to the host and the next allocation aborted the decode.
        {
            ModelProfile wide = block;
            wide.n_embd = 2048;
            RunConfig long_ctx = base_cfg();
            long_ctx.n_ctx = 16384;
            const Plan bare16 = plan_run(long_ctx, card, ModelProfile(no_head), busy, keep, PlannerPolicy::defaults());
            const Plan armed16 = plan_run(long_ctx, card, wide, busy, keep, PlannerPolicy::defaults());
            const uint64_t rows = 4ull * 2048 * (16384 + 1);
            const uint64_t gave = (uint64_t) (bare16.config.moe.device_cache_mb - armed16.config.moe.device_cache_mb)
                                  << 20;
            check(armed16.config.spec.is_mtp() && rows >> 20 == 128 && near(gave, charge + rows),
                  "draft on a card, the head at a 16k context: the cache also gives the 128 MiB of hidden-state "
                  "rows the target keeps for it",
                  std::to_string(gave >> 20) + " MiB given, " + std::to_string((charge + rows) >> 20) + " MiB wanted");
        }
        // The same head typed by hand (--mtp --draft 3 on that card): charged before the cache is sized, rows
        // and all.
        {
            ModelProfile wide = block;
            wide.n_embd = 2048;
            RunConfig typed16 = base_cfg();
            typed16.n_ctx = 16384;
            typed16.spec.source = DraftSource::mtp;
            typed16.spec.draft_max = PlannerPolicy::defaults().draft_tokens;
            PlanRequest pinned;
            pinned.pinned = {"spec", "draft"};
            RunConfig plain16 = base_cfg();
            plain16.n_ctx = 16384;
            const Plan bare16 = plan_run(plain16, card, wide, busy, pinned, PlannerPolicy::defaults());
            const Plan q = plan_run(typed16, card, wide, busy, pinned, PlannerPolicy::defaults());
            const uint64_t rows = 4ull * 2048 * (16384 + 1);
            const uint64_t gave = (uint64_t) (bare16.config.moe.device_cache_mb - q.config.moe.device_cache_mb) << 20;
            check(q.config.spec.is_mtp() && !bare16.config.spec.enabled() && near(gave, charge + rows),
                  "draft on a card, the head typed by hand at a 16k context: the cache gives its bytes and the "
                  "128 MiB of rows before it is sized",
                  std::to_string(gave >> 20) + " MiB given, " + std::to_string((charge + rows) >> 20) + " MiB wanted");
        }
        // What the device kept after an earlier load's first context was freed (its allocation pool) is left
        // free beside the cache too, and the session told how much the plan left (device_cache_headroom_mb).
        {
            ModelProfile kept = no_head;
            kept.knobs.device_pool_residue_mb = 300.0;
            const Plan q = plan_run(base_cfg(), card, kept, busy, keep, PlannerPolicy::defaults());
            check(q.config.moe.device_cache_mb == whole - 300 && q.config.moe.device_cache_headroom_mb == 300,
                  "device cache: what the device kept after a context on an earlier load is left free",
                  std::to_string(q.config.moe.device_cache_mb) + " MiB of " + std::to_string(whole) + ", headroom " +
                      std::to_string(q.config.moe.device_cache_headroom_mb));
            const Plan none = plan_run(base_cfg(), card, no_head, busy, keep, PlannerPolicy::defaults());
            check(none.config.moe.device_cache_headroom_mb == 0, "device cache: nothing measured, no headroom");
            // What a pass takes there while it is computed is left free beside it, at the width of the
            // graph, from the first load on.
            HardwareProfile working = card;
            for (ComputeDevice & d : working.devices)
                if (!d.is_cpu) {
                    d.pass_work_width = 2 * PlannerPolicy::defaults().ubatch_max_device; // the graph is the half
                    d.pass_work_half_bytes = 500ull << 20;
                    d.pass_work_bytes = 900ull << 20;
                }
            const Plan first = plan_run(base_cfg(), working, no_head, busy, keep, PlannerPolicy::defaults());
            const Plan both = plan_run(base_cfg(), working, kept, busy, keep, PlannerPolicy::defaults());
            check(
                first.config.moe.device_cache_mb == whole - 500 && first.config.moe.device_cache_headroom_mb == 0 &&
                    both.config.moe.device_cache_mb == whole - 800 && both.config.moe.device_cache_headroom_mb == 300,
                "device cache: what a pass takes on the device is left free on the first load, beside what a load kept",
                std::to_string(first.config.moe.device_cache_mb) + " and " +
                    std::to_string(both.config.moe.device_cache_mb) + " MiB of " + std::to_string(whole));
            ComputeDevice line;
            check(line.pass_work_at(8192) == 0, "pass work: 0 where it was not measured");
            line.pass_work_width = 8192;
            line.pass_work_half_bytes = 100;
            line.pass_work_bytes = 300;
            check(line.pass_work_at(512) == 100 && line.pass_work_at(4096) == 100 && line.pass_work_at(6144) == 200 &&
                      line.pass_work_at(8192) == 300 && line.pass_work_at(12288) == 500,
                  "pass work: on the line of the two widths measured, never under the narrower's");
        }
        // A device that failed under the graph on an earlier load (MeasuredKnobs::device_failed_width): the next
        // plan hands it half that width, and says why; a width typed by hand stands, and nothing changes where
        // no failure was recorded.
        {
            const Plan before = plan_run(base_cfg(), card, no_head, busy, keep, PlannerPolicy::defaults());
            const int w0 = before.config.graph_width();
            ModelProfile failed = no_head;
            failed.knobs.device_failed_width = w0;
            const Plan q = plan_run(base_cfg(), card, failed, busy, keep, PlannerPolicy::defaults());
            const Decision * d = find(q, "ubatch");
            check(w0 >= 2 && q.config.graph_width() == w0 / 2 && d && d->source == Source::Measured &&
                      q.config.trial.width_side < 0 && q.config.trial.width_narrow == 0 && validate(q.config).ok,
                  "failed width: a device that failed at the plan's width is handed half of it",
                  std::to_string(w0) + " -> " + std::to_string(q.config.graph_width()));
            ModelProfile wider = no_head;
            wider.knobs.device_failed_width = 4 * w0;
            const Plan r = plan_run(base_cfg(), card, wider, busy, keep, PlannerPolicy::defaults());
            check(r.config.graph_width() == w0,
                  "failed width: a failure wider than twice the plan's width moves nothing");
            RunConfig typed = base_cfg();
            typed.n_ubatch = w0;
            PlanRequest pinned = keep;
            pinned.pinned = {"ubatch"};
            const Plan t = plan_run(typed, card, failed, busy, pinned, PlannerPolicy::defaults());
            check(t.config.graph_width() == w0, "failed width: a width typed by hand stands");
        }
        // The head's compute at its width: at least two rows of logits per position, where the target's
        // slope prices it below that; and what a load measured its context at, where one did.
        {
            ModelProfile vocab = block;
            vocab.n_vocab = 248320;
            const Plan q = plan_run(base_cfg(), card, vocab, busy, keep, PlannerPolicy::defaults());
            const uint64_t floor = 2ull * 4 * 248320 * width;
            const uint64_t slope = busy.device_compute_per_token * width;
            const uint64_t want = charge - slope + std::max(slope, floor);
            check(q.config.spec.is_mtp() && near(shrunk_by(q), want),
                  "draft on a card: the head's compute is at least two rows of logits per position",
                  std::to_string(shrunk_by(q) >> 20) + " MiB given, " + std::to_string(want >> 20) + " wanted");
            ModelProfile measured = vocab;
            measured.knobs.head_context_mb = 62.0;
            const Plan mq = plan_run(base_cfg(), card, measured, busy, keep, PlannerPolicy::defaults());
            const uint64_t kv = busy.device_context_bytes / model.n_layer;
            const uint64_t mwant = want - kv - std::max(slope, floor) + 62 * MiB;
            check(mq.config.spec.is_mtp() && near(shrunk_by(mq), mwant),
                  "draft on a card: the head's context as a load measured it replaces its KV and compute",
                  std::to_string(shrunk_by(mq) >> 20) + " MiB given, " + std::to_string(mwant >> 20) + " wanted");
        }
        // A drafter's context as the front-end that opens one states it, in place of the derivation.
        {
            ModelProfile stated = block;
            stated.draft_context_bytes = 1300 * MiB;
            const Plan q = plan_run(base_cfg(), card, stated, busy, keep, PlannerPolicy::defaults());
            check(q.config.spec.is_mtp() && near(shrunk_by(q), stated.mtp_block_bytes + stated.draft_context_bytes),
                  "draft on a card: a stated draft context is what the cache gives",
                  std::to_string(q.config.moe.device_cache_mb) + " MiB of " + std::to_string(whole));
        }

        // A draft model paired with the model on the card: its file goes on the device beside the cache,
        // and the cache gives it its file, its blocks' KV, its compute, and the buffer the target keeps of
        // the input of the layers it reads (F32, the model's width, per layer read and per batch token).
        {
            ModelProfile paired = no_head;
            paired.n_embd = 2048;
            paired.drafter.path = "/m/drafter.gguf";
            paired.drafter.bytes = 900 * MiB;
            paired.drafter.n_block = 5;
            paired.drafter.target_layers = 5;
            const RunConfig cfg = base_cfg();
            const uint64_t layer_input = 4ull * 5 * 2048 * (uint64_t) cfg.n_ctx; // the session's batch is its context
            const uint64_t want = paired.drafter.bytes + busy.device_context_bytes / model.n_layer * 5 +
                                  busy.device_compute_per_token * width + layer_input;
            const Plan q = plan_run(cfg, card, paired, busy, keep, PlannerPolicy::defaults());
            check(q.config.spec.is_drafter() && q.config.spec.drafter_file == paired.drafter.path &&
                      q.config.spec.drafter_on_devices &&
                      q.config.trial.spec_side == KnobTrialConfig::spec_side_drafter && near(shrunk_by(q), want) &&
                      validate(q.config).ok,
                  "draft model on a card: armed and timed, the cache shrinks by its file, KV, compute and layer "
                  "input",
                  std::to_string(q.config.moe.device_cache_mb) + " MiB of " + std::to_string(whole) + ", charge " +
                      std::to_string(want >> 20) + " MiB");
        }
    }

    // ── which draft: the model's head, a paired draft model, or none, each timed across loads ──
    {
        HardwareProfile uma = unified();
        uma.host_bandwidth_gibs = 60.0;
        ComputeDevice & acc = uma.devices[1];
        acc.usable = Tri::Yes;
        acc.runs_expert_op = Tri::Yes;
        acc.identity_ok = Tri::Yes;
        acc.memory_bandwidth_gibs = 120.0;
        Placement pl;
        pl.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < model.n_layer; ++il)
            pl.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        pl.compute_width = 8192;
        pl.host_compute_per_token = 256 * KiB;
        pl.raw_host_compute_bytes = 8192ull * 256 * KiB;
        pl.n_ctx = 16384;
        RunConfig long_ctx = base_cfg();
        long_ctx.n_ctx = 16384;
        ModelProfile both = model;
        both.has_mtp = true;
        both.drafter.path = "/m/drafter.gguf";
        both.drafter.bytes = 900 * MiB;
        both.drafter.n_block = 5;
        both.drafter.target_layers = 5;
        both.knobs.device_cache_tps = 40.0;
        both.knobs.set_device_answer(acc.name, 1);
        // The model's routing replayed as verifies: a curve that serves `hit` of a verify's union at any
        // cache this plan gives, the union `cycles` token cycles' bytes.
        const auto verify = [&](uint32_t width, double cycles, double hit) {
            VerifyCurve v;
            v.width = width;
            v.bytes_per_step = (uint64_t) (cycles * (double) model.token_cycle_bytes);
            v.curve.measured = true;
            v.curve.points = {{0, 0.0}, {1 * MiB, hit}};
            return v;
        };
        const PlannerPolicy pol = PlannerPolicy::defaults();
        const uint32_t narrow = (uint32_t) (1 + pol.draft_tokens), wide = (uint32_t) (1 + pol.draft_tokens_wide);
        // A cache that holds a verify's union: what the record replays on a machine whose cache holds most
        // of what a verify reads.
        both.verify_curves = {verify(narrow, 1.6, 0.97), verify(wide, 2.0, 0.96)};
        PlanRequest keep;
        keep.measure_knobs = true;
        const auto plan_with = [&](const ModelProfile & m) { return plan_run(long_ctx, uma, m, pl, keep, pol); };
        const auto side_of = [](const Plan & p) { return p.config.trial.spec_side; };

        // One draft a load, the head first, then the draft model; none is timed in their windows.
        const Plan l1 = plan_with(both);
        check(l1.config.spec.is_mtp() && side_of(l1) == KnobTrialConfig::spec_side_head && validate(l1.config).ok,
              "which draft, load 1: the head, timed", find(l1, "spec") ? find(l1, "spec")->reason : std::string());
        ModelProfile m2 = both;
        m2.knobs.spec_tps = 90.0;
        const Plan l2 = plan_with(m2);
        check(l2.config.spec.is_drafter() && l2.config.spec.drafter_file == both.drafter.path &&
                  side_of(l2) == KnobTrialConfig::spec_side_drafter && validate(l2.config).ok,
              "which draft, load 2: the paired draft model, timed",
              find(l2, "spec") ? find(l2, "spec")->reason : std::string("no spec decision"));
        // Unified memory: one pool, so where the draft model is computed is not a placement question.
        check(!l2.config.spec.drafter_on_devices && l2.config.spec.draft_device.empty() &&
                  !find(l2, "drafter-on-devices"),
              "which draft, unified memory: the draft model's home is left as it was");
        ModelProfile m3 = m2;
        m3.knobs.drafter_tps = 112.0;
        const Plan l3 = plan_with(m3);
        // No load without a draft (#887): the fastest draft, the draft model at 112 against the head's 90, is
        // served and timed again, and its windows time the decode without one.
        check(l3.config.spec.is_drafter() && side_of(l3) == KnobTrialConfig::spec_side_drafter &&
                  validate(l3.config).ok,
              "which draft, load 3: the fastest draft again, its windows timing none",
              find(l3, "spec") ? find(l3, "spec")->reason : std::string("no spec decision"));
        ModelProfile m4 = m3;
        m4.knobs.no_spec_tps = 66.0;
        const Plan l4 = plan_with(m4);
        const Decision * d4 = find(l4, "spec");
        check(l4.config.spec.is_drafter() && side_of(l4) < 0 && d4 && d4->value == "drafter" &&
                  d4->source == Source::Measured && validate(l4.config).ok,
              "which draft, all timed: the fastest (the draft model, 112 against the head's 90 and 66) is kept",
              d4 ? d4->reason : "no decision");
        ModelProfile m5 = m4;
        m5.knobs.spec_tps = 70.0;
        m5.knobs.drafter_tps = 71.0;
        const Plan l5 = plan_with(m5);
        check(!l5.config.spec.enabled() && side_of(l5) < 0 && l5.config.spec.drafter_file.empty(),
              "which draft, all timed: the fastest inside the margin over none is off");
        // A draft model whose loads failed is out; the head alone is weighed.
        ModelProfile m6 = m4;
        m6.knobs.drafter_unviable = MeasuredKnobs::unviable_max;
        const Plan l6 = plan_with(m6);
        check(l6.config.spec.is_mtp() && side_of(l6) < 0, "which draft: a draft model that failed to open is out");
        // A draft model alone, no head: it is the one draft timed.
        ModelProfile only = both;
        only.has_mtp = false;
        const Plan l7 = plan_with(only);
        check(l7.config.spec.is_drafter() && side_of(l7) == KnobTrialConfig::spec_side_drafter,
              "which draft: a paired draft model without a head is timed");
        // No pairing, no head: nothing.
        ModelProfile none = only;
        none.drafter = {};
        const Plan l8 = plan_with(none);
        check(!l8.config.spec.enabled() && !find(l8, "spec"), "which draft: no head and no paired draft model, none");

        // The price: what the verify's union costs at this cache decides the draft and its width.
        // A cache that holds both widths' unions: the wide draft is priced faster, and armed.
        const Plan big = plan_with(only);
        check(big.config.spec.is_drafter() && big.config.spec.draft_max == pol.draft_tokens_wide,
              "draft price, a cache holding the wide verify: the draft model at the wide width",
              std::to_string(big.config.spec.draft_max) +
                  (find(big, "spec") ? ": " + find(big, "spec")->reason : std::string()));
        // A cache that holds the narrow verify's union but not the wide one's: the narrow width.
        ModelProfile mid = only;
        mid.verify_curves = {verify(narrow, 1.6, 0.97), verify(wide, 3.5, 0.55)};
        const Plan nar = plan_with(mid);
        check(nar.config.spec.is_drafter() && nar.config.spec.draft_max == pol.draft_tokens,
              "draft price, a cache holding only the narrow verify: the narrow width",
              std::to_string(nar.config.spec.draft_max) +
                  (find(nar, "spec") ? ": " + find(nar, "spec")->reason : std::string()));
        // A cache a verify's union does not fit: every miss read from the file, priced slower than none.
        ModelProfile small = only;
        small.verify_curves = {verify(narrow, 3.0, 0.40), verify(wide, 4.5, 0.30)};
        const Plan sm = plan_with(small);
        check(!sm.config.spec.enabled() && !find(sm, "spec") && side_of(sm) < 0,
              "draft price, a cache a verify does not fit: no draft, not even timed");
        // A measured rate overrides the price: the same small cache, the draft model timed faster.
        ModelProfile timed = small;
        timed.knobs.drafter_tps = 112.0;
        timed.knobs.drafter_accept = 0.65;
        timed.knobs.drafter_draft = pol.draft_tokens_wide;
        timed.knobs.no_spec_tps = 66.0;
        const Plan tm = plan_with(timed);
        const Decision * dt = find(tm, "spec");
        check(tm.config.spec.is_drafter() && side_of(tm) < 0 && tm.config.spec.draft_max == pol.draft_tokens_wide &&
                  dt && dt->source == Source::Measured,
              "draft price: a measured rate past the margin overrides a price against it, at its measured width",
              dt ? dt->reason : "no decision");
        // Without a record there is no price (a verify's union is the routing's overlap, which only a
        // record says): the coarse bound of 1 + draft token cycles holds here, and the loads time it.
        ModelProfile no_record = only;
        no_record.verify_curves.clear();
        const Plan nr = plan_with(no_record);
        check(nr.config.spec.is_drafter() && side_of(nr) == KnobTrialConfig::spec_side_drafter &&
                  nr.config.spec.draft_max == pol.draft_tokens,
              "draft price, no record: unpriced, the coarse bound passes and the load times it at the plan's width",
              find(nr, "spec") ? find(nr, "spec")->reason : std::string());
        // That side streams nothing, so nothing records the routing by itself: without a record of its own
        // a load records it unstreamed, for the next plan to price on - but only a load that times nothing,
        // so no measured rate carries the recording's barriers. This one times the draft model: no record.
        check(!nr.config.moe.record_unstreamed && !find(nr, "record-unstreamed"),
              "routing record: skipped on a load that times a side");
        // Every side measured: the first quiet load records.
        ModelProfile quiet = no_record;
        quiet.knobs.drafter_tps = 112.0;
        quiet.knobs.drafter_accept = 0.65;
        quiet.knobs.drafter_draft = pol.draft_tokens;
        quiet.knobs.no_spec_tps = 66.0;
        quiet.knobs.threads = long_ctx.n_threads; // the thread count's trial settled too
        quiet.knobs.threads_tried = {long_ctx.n_threads, long_ctx.n_threads / 2};
        quiet.knobs.rounds = 2;
        const Plan qp = plan_with(quiet);
        const Decision * rec = find(qp, "record-unstreamed");
        check(!qp.config.trial.enabled() && qp.config.trial.answer_device.empty() && qp.config.moe.record_unstreamed &&
                  rec && rec->value == "on",
              "routing record: armed on the first load that times nothing",
              std::string("trial pending: ") + (qp.config.trial.enabled() ? "yes" : "no") + ", spec side " +
                  std::to_string(qp.config.trial.spec_side) + ", threads " +
                  std::to_string(qp.config.trial.threads.size()));
        ModelProfile recorded = quiet;
        recorded.hit_curve.measured = true;
        recorded.hit_curve.points = {{0, 0.0}, {64 * MiB, 0.9}};
        const Plan rp = plan_with(recorded);
        check(!rp.config.moe.record_unstreamed && !find(rp, "record-unstreamed"),
              "routing record: a model with its own record records nothing more");
        PlanRequest no_keep;
        const Plan nk = plan_run(long_ctx, uma, quiet, pl, no_keep, pol);
        check(!nk.config.moe.record_unstreamed, "routing record: a front-end that keeps no records records nothing");
    }

    // ── #927: a plan never counts on taking back memory nothing can take back ──
    const auto mibs_of = [](uint64_t b) { return std::to_string((unsigned long long) (b >> 20)) + " MiB"; };
    // A stream's cache offered to the kernel stood outside the margin; moved onto a device that reads this
    // same memory, it is a buffer the kernel can neither drop nor compress, so it gives that raise back and
    // the ledger charges it as locked, without the prefill device the device cache replaced.
    {
        HardwareProfile uma = unified();
        uma.discardable_memory = true;
        uma.host_bandwidth_gibs = 60.0;
        ComputeDevice & acc = uma.devices[1];
        acc.usable = Tri::Yes;
        acc.runs_expert_op = Tri::Yes;
        acc.identity_ok = Tri::Yes;
        acc.memory_bandwidth_gibs = 120.0;
        acc.buffer_max_bytes = 64 * GiB;
        Placement pl;
        pl.n_gpu_layers = (int32_t) model.n_layer + 1;
        for (uint32_t il = 0; il < model.n_layer; ++il)
            pl.all_expert_patterns.push_back("blk\\." + std::to_string(il) + "\\.ffn_(up|down|gate)_exps");
        const Plan p = plan_run(base_cfg(), uma, model, pl, PlanRequest{}, PlannerPolicy::defaults());
        const Ledger & l = p.allocation.ledger;
        const uint64_t cache = (uint64_t) p.config.moe.device_cache_mb * MiB;
        const LedgerRow * row = ledger_row(p, LedgerKind::ExpertCache);
        check(cache > 0 && l.offered_raise > 0, "#927 setup: an offered stream cache moved onto the device",
              std::to_string(p.config.moe.device_cache_mb) + " MiB, raise " + mibs_of(l.offered_raise));
        check(row && row->locked && row->bytes / MiB == cache / MiB,
              "#927: the device cache is charged as locked memory, at the size the run holds",
              (row ? mibs_of(row->bytes) + (row->locked ? " locked" : " ordinary") : "no row") + " against " +
                  mibs_of(cache));
        check(l.held + l.offered_raise <= l.holdable_cap,
              "#927: a device cache gives back the raise an offered cache had, and the margin stands whole",
              mibs_of(l.held) + " held, raise " + mibs_of(l.offered_raise) + ", ceiling " + mibs_of(l.holdable_cap));
        check(!ledger_row(p, LedgerKind::Device) && !ledger_row(p, LedgerKind::DeviceSlots),
              "#927: the prefill device the device cache replaced leaves the ledger");
        const Decision * d = find(p, "memory-ledger");
        check(d && d->reason.rfind("held " + std::to_string(l.held / MiB) + " ", 0) == 0,
              "#927: the ledger's line is the one the run holds", d ? d->reason : "no decision");
    }
    // A plan over its ceiling cannot hold any of the difference pinned: the dense set is ordinary memory
    // there, and the ledger's line says the run is over.
    {
        const HardwareProfile h = phone();
        const Plan within = plan_run(base_cfg(), h, model, PlanRequest{});
        check(within.config.moe.dense_weights == DenseWeightsMode::Pinned,
              "#927 setup: within its ceiling the phone pins the dense set");
        Placement big;
        big.raw_host_context_bytes = h.residency_budget - model.dense_bytes / 2;
        const Plan over = plan_run(base_cfg(), h, model, big, PlanRequest{}, PlannerPolicy::defaults());
        const Ledger & l = over.allocation.ledger;
        const LedgerRow * dense = ledger_row(over, LedgerKind::Dense);
        check(l.held > l.holdable_cap, "#927 setup: a context that takes the ceiling",
              mibs_of(l.held) + " of " + mibs_of(l.holdable_cap));
        check(over.config.moe.dense_weights == DenseWeightsMode::Anonymous && !over.allocation.dense_pinned && dense &&
                  !dense->locked,
              "#927: past its ceiling the dense set is held as ordinary memory, never pinned",
              dense_weights_mode_name(over.config.moe.dense_weights));
        const Decision * d = find(over, "memory-ledger");
        check(d && d->brief.find("over the") != std::string::npos, "#927: the ledger's line says the run is over",
              d ? d->brief : "no decision");
        PlanRequest asked;
        asked.pinned = {"dense-weights"};
        RunConfig pinned_cfg = base_cfg();
        pinned_cfg.moe.dense_weights = DenseWeightsMode::Pinned;
        check(plan_run(pinned_cfg, h, model, big, asked, PlannerPolicy::defaults()).config.moe.dense_weights ==
                  DenseWeightsMode::Pinned,
              "#927: a dense policy the caller set is kept");
    }

    // ── every key a rule asks about is a parameter table key ──
    {
        const std::vector<std::string> keys = pinned_keys_in_sources();
        std::string unknown;
        for (const std::string & k : keys)
            if (!find_param(k)) unknown += (unknown.empty() ? "" : ", ") + k;
        check(keys.size() >= 40 && unknown.empty(), "pinned keys: every key a rule asks about is a table key",
              std::to_string(keys.size()) + " keys read; not in the table: " + (unknown.empty() ? "none" : unknown));
    }

    return failures ? 1 : 0;
}
