// The knobs each settled by one fact: I/O lanes, direct I/O, the mapping's release, lossy options,
// the gate mirror, and overlap. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

// ── the I/O policy: from the machine's own rate curve, never from a class name ──
void choose_io_lanes(Planning & s) {
    MoeStreamConfig & moe = s.p.config.moe;
    if (s.pinned("io-threads", u64s((uint64_t) moe.io_threads))) return;
    const uint32_t want = s.hw.storage.best_lanes((uint32_t) s.model.expert_slice_bytes);
    // dt:plan.io-lanes
    if (want > 0) {
        const int lanes = std::min<int>((int) want, MoeStreamConfig::io_threads_max);
        moe.io_threads = std::max(1, lanes);
        s.note("io-threads", u64s((uint64_t) moe.io_threads), Source::Measured,
               u64s((uint64_t) moe.io_threads) + " parallel reads: the fastest rate this storage gave.",
               "the highest measured rate for this model's " + u64s(s.model.expert_slice_bytes >> 10) +
                   " KiB expert slice on this storage");
    } else {
        s.note("io-threads", u64s((uint64_t) moe.io_threads), Source::Unprobed,
               u64s((uint64_t) moe.io_threads) + " parallel reads, the default: storage speed was not measured.",
               "no read-rate curve for this machine; keeping the default lane count");
    }
}

void choose_direct_io(Planning & s) {
    MoeStreamConfig & moe = s.p.config.moe;
    if (s.pinned("o-direct", moe.o_direct ? "on" : "off")) return;
    // dt:plan.direct-io
    if (s.hw.storage.direct_ok == Tri::Yes) {
        moe.o_direct = true;
        s.note("o-direct", "on", Source::Measured, "Reads bypass the page cache: checked correct on this storage.",
               "uncached reads return correct bytes on this path");
    } else if (s.hw.storage.direct_ok == Tri::No) {
        moe.o_direct = false;
        s.note("o-direct", "off", Source::Measured, "Reads go through the page cache: uncached reads came back wrong.",
               "uncached reads do not return correct bytes on this path, so they are not used");
    } else {
        s.note("o-direct", moe.o_direct ? "on" : "off", Source::Unprobed,
               "Unchecked here: the reader tests uncached reads itself and falls back.",
               "unverified here; the reader checks at open and falls back to buffered reads by itself");
    }
}

void choose_release_mmap(Planning & s) {
    MoeStreamConfig & moe = s.p.config.moe;
    const StorageFacts & storage = s.hw.storage;
    if (s.pinned("release-mmap", moe.release_mmap ? "on" : "off")) return;
    // Carrying a multi-token-prediction block is not the same as using one: llama.cpp does not load
    // that block unless the run asks for it, and an unloaded block holds no pointer into the
    // mapping. Testing the file instead of the run would silently disable this on every model that
    // merely ships an MTP head, which is most of them.
    const bool mtp_in_use = s.model.has_mtp && s.p.config.spec.is_mtp();
    // A table the plan leaves mapped (dense_mapped) is read through the mapping for the whole run,
    // so it is a live pointer like a tied head: the release would have nothing left to drop but the
    // pages that table is gathered from.
    const bool safe_shape = !s.model.tied_output_head && !mtp_in_use && moe.dense_weights != DenseWeightsMode::Mmap &&
                            moe.dense_mapped.empty();
    // Safety is reported before the probe, because it is the stronger constraint: on a shape that
    // keeps a live pointer into the mapping, measuring the storage would change nothing.
    // dt:plan.release-mmap
    if (!safe_shape) {
        s.note("release-mmap", "off", Source::Derived, "The model's file mapping stays: this run still reads from it.",
               "this run keeps a live pointer into the mapping (a tied head, a draft block, a dense "
               "policy that stays mapped, or a table left mapped), so the mapping cannot be released whatever "
               "the storage does");
    } else if (card_holds_model(s)) {
        // The session's check sees the pointers the capture pass observed on the host, not what a
        // device's own upload path still reads: a field report crashed inside a graphics driver on
        // every answer with the mapping released and ran clean with it kept, layers on a card of
        // its own. A device that only computes the prompt holds none of the model between turns,
        // and the run it serves is the one the release speeds up (the cores decode), so it stays.
        s.note("release-mmap", "off", Source::Derived,
               "The model's file mapping stays: a graphics card holds part of the model.",
               "a card with memory of its own holds layers or experts of this run, and its driver may "
               "still read the model's mapping after the host has stopped (a field report crashed in the "
               "driver with it released), so the plan keeps it; " +
                   flag_spelling("release-mmap", "true") + " turns it on by hand");
    } else if (storage.mapping_serialises_reads == Tri::Yes) {
        moe.release_mmap = true;
        s.note("release-mmap", "on", Source::Measured,
               "The file mapping is dropped after load: it slowed reads to " +
                   u64s((uint64_t) storage.rate_mapped_mibs) + " from " + u64s((uint64_t) storage.rate_unmapped_mibs) +
                   " MiB/s.",
               "a live mapping of the model serialises this storage's concurrent uncached reads (" +
                   u64s((uint64_t) storage.rate_mapped_mibs) + " vs " + u64s((uint64_t) storage.rate_unmapped_mibs) +
                   " MiB/s), and this model's shape keeps no pointer that would survive the release "
                   "(the session checks again before doing it)");
    } else {
        s.note("release-mmap", moe.release_mmap ? "on" : "off", Source::Unprobed,
               storage.rate_unmapped_mibs > 0.0
                   ? "The file mapping stays: no slowdown was seen, though the test can miss one."
                   : "The file mapping stays: whether it slows reads was not measured.",
               storage.rate_unmapped_mibs > 0.0
                   ? "the storage probe did not see a live mapping slow its reads here (" +
                         u64s((uint64_t) storage.rate_mapped_mibs) + " vs " +
                         u64s((uint64_t) storage.rate_unmapped_mibs) +
                         " MiB/s), but it is an instrument validated only in the positive direction, so "
                         "that is not evidence there is nothing to gain: try " +
                         flag_spelling("release-mmap", "true") + " and measure"
                   : "whether a live mapping serialises reads was not measured on this machine");
    }
}

// ── everything lossy: the caller's authority, never ours ────────────────────────
void disarm_lossy(Planning & s) {
    MoeStreamConfig & moe = s.p.config.moe;
    const bool lossy_pinned =
        s.req.is_pinned("drop-cold-experts") || s.req.is_pinned("expert-substitute") || s.req.is_pinned("route-ahead");
    // dt:plan.lossy
    if (lossy_pinned) {
        s.note("lossy", "as set", Source::Operator, "A setting that changes the output is on, as you set it.",
               "the caller armed a lossy policy explicitly");
        return;
    }
    moe.drop_cold_frac = 0.0f;
    moe.substitute_lambda = 0.0f;
    moe.route_ahead = 0;
    if (s.req.quality_budget <= 0.0f)
        s.note("lossy", "off", Source::Policy, "Nothing that changes the output is turned on.",
               "no quality budget was given, and a policy that changes the output must never arm itself");
    else
        s.note("lossy", "off", Source::Unprobed,
               "Nothing that changes the output is turned on: its cost is not measured yet.",
               "a quality budget was given, but no measured mapping from a perplexity cost to a lever value "
               "exists yet, so spending it would be a guess");
}
namespace {

// ── route-ahead's gate GEMV: the int8 mirror or the float weights ───────────────
// The mirror reads a quarter of the bytes and pays a quantization of the activation per call, so it
// wins where bytes are scarce and loses where they are not - measured both ways, on a phone and on
// an x86 host. That is a bandwidth-against-arithmetic fact of the machine, timed by the probe on the
// run's own kernels and the model's own gate shape; the faster path is taken, a tie to the mirror,
// because the probe ran alone and a decode beside it only makes bytes dearer. Unmeasured, the knob
// stays auto and the session times it at load the same way.
std::string gate_mirror_name(GateMirror m) {
    return m == GateMirror::On ? "on" : m == GateMirror::Off ? "off" : "auto";
}

std::string us_text(double us) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), us < 10.0 ? "%.1f" : "%.0f", us);
    return buf;
}
} // namespace

void choose_gate_mirror(Planning & s) {
    MoeStreamConfig & moe = s.p.config.moe;
    if (moe.route_ahead <= 0) return; // nothing reads it: no decision to explain
    if (s.pinned("gate-mirror", gate_mirror_name(moe.gate_mirror))) return;
    const double f = s.hw.gate_gemv_f32_us, q = s.hw.gate_gemv_int8_us;
    // dt:plan.gate-mirror
    if (f > 0.0 && q > 0.0) {
        const bool mirror = q <= f;
        moe.gate_mirror = mirror ? GateMirror::On : GateMirror::Off;
        const std::string times = us_text(q) + " us int8 against " + us_text(f) + " us float per layer";
        s.note("gate-mirror", gate_mirror_name(moe.gate_mirror), Source::Measured,
               mirror ? "Route-ahead ranks experts on int8 gates: faster on this machine."
                      : "Route-ahead ranks experts on the gates' own weights: faster on this machine.",
               "the prediction's gate GEMV, timed both ways on this model's gate shape: " + times +
                   (mirror ? "; a quarter of the bytes buys more here than quantizing the activation costs"
                           : "; bytes are cheap enough here that quantizing the activation costs more than "
                             "the mirror saves"));
    } else {
        s.note("gate-mirror", gate_mirror_name(moe.gate_mirror), Source::Unprobed,
               "Route-ahead's gate format is chosen when the model loads.",
               "the gate GEMV was not timed by this plan, so the session times both forms at load and keeps "
               "the faster");
    }
}
namespace {

// ── overlap: named, not armed ──────────────────────────────────────────────────
// Hiding compute behind the reads is not a quality choice - the output is byte-identical - and it is
// worth about 5% on the phone this was measured on, where a plan without it lost to a hand-written
// recipe that had it. It is still not armed, and the reason is the same one that withdrew the thread
// rule below: one machine's evidence is not a rule. What the plan can do honestly is say the knob
// exists and that the caller is the one who knows.
//
// So the answer is measured, on this model and this machine: the first real request alternates
// decode windows with it on and off (docs/measured-planning.md, Step 2), and a load after that starts
// from the verdict. Only where the trial can switch it - streaming, and every layer on the host,
// since with one on a device overlap changes how the context offloads and that is fixed at creation.
// The same condition holds a stored verdict: one measured on a host-only run says nothing about a
// placement that crosses to a device.
// A device-side expert cache, when there is one, is a second condition of the same kind: it refuses
// overlap, so neither the trial nor a verdict may arm it there.
bool overlap_switchable(const RunConfig & c) {
    return c.moe.enabled && c.n_gpu_layers == 0 && !c.moe.io_two_wave && !c.moe.prefetch_sync;
}
} // namespace

std::string gain_pct(double gain) {
    char b[16];
    std::snprintf(b, sizeof(b), "%+.0f%%", 100.0 * (gain - 1.0));
    return b;
}

std::string margin_pct(const Planning & s) {
    return u64s((uint64_t) (s.pol.min_backend_win * 100.0f + 0.5f)) + "%";
}
namespace {

// With layers on a device and no device cache, overlap is what keeps a prompt on the host: it turns
// off llama.cpp's offload of host-held weights in a wide graph (offloads_wide_matmuls), so every
// such matmul of a prompt runs on the cores, where serial streaming lets the device take them. The
// placed layers still compute their own weights on the device; what is lost is the copy of the
// host's. Measured on a laptop with a discrete GPU and 25 of 41 layers placed: overlap cost 2.1x of
// the prefill on a 2.7k-token prompt and 4.5x on a 20.7k one, and bought no decode (#645). Read
// from the guard itself, so the plan names exactly the runs the session takes the offload from.
bool overlap_keeps_prompts_on_host(const RunConfig & c) {
    // dt:plan.overlap.prompts
    if (!c.moe.overlap || offloads_wide_matmuls(c)) return false;
    MoeStreamConfig serial = c.moe;
    serial.overlap = false;
    return offloads_wide_matmuls(serial, c.n_gpu_layers, c.prefill.enabled());
}

// The devices holding the run's layers, for a line that names them, and how much faster than the
// host the fastest of them measured on a wide matmul, where it was measured.
std::string placed_devices(const RunConfig & c) {
    std::string out;
    for (const auto & d : c.device_split)
        if (d.second > 0) out += (out.empty() ? "" : ", ") + d.first;
    return out.empty() ? std::string("the device") : out;
}

std::string placed_wide_ratio(const Planning & s) {
    const double host = s.hw.host_wide_matmul_gibs;
    double best = 0.0;
    for (const auto & split : s.p.config.device_split)
        for (const ComputeDevice & d : s.hw.devices)
            if (!d.is_cpu && d.name == split.first && split.second > 0) best = std::max(best, d.wide_matmul_gibs);
    if (host <= 0.0 || best <= 0.0) return "";
    char b[96];
    std::snprintf(b, sizeof(b), "; its wide matmuls measured %.1fx the host's", best / host);
    return b;
}
} // namespace

void note_overlap(Planning & s) {
    RunConfig & c = s.p.config;
    if (s.req.is_pinned("overlap")) {
        // The caller's setting stands, and the plan says what it costs them.
        if (overlap_keeps_prompts_on_host(c)) {
            const std::string devs = placed_devices(c);
            s.note("overlap", "on", Source::Operator,
                   "On, as you set it: prompts run on the host's cores, not on " + devs + ".",
                   "set by the caller; with layers on " + devs +
                       ", overlap turns off the offload of the host's weights in a prompt's wide matmuls, so they "
                       "run on the cores, where serial streaming lets " +
                       devs + " take them" + placed_wide_ratio(s) + ": pass " + flag_spelling("overlap", "false") +
                       " for serial streaming");
        }
        return;
    }
    // dt:plan.overlap
    if (c.moe.device_cache_mb > 0) return; // the device tier decided it, and said so
    // A front-end's own default overlap (the server arms it wherever the hook is available), with
    // layers on a device and no cache there: off, so the prompts reach the device. A caller who asked
    // for it never reaches here.
    if (overlap_keeps_prompts_on_host(c)) {
        const std::string devs = placed_devices(c);
        c.moe.overlap = c.moe.io_two_wave = false;
        c.trial.overlap = false;
        s.note("overlap", "off", Source::Derived,
               "Off: with layers on " + devs + ", overlap keeps prompts on the host.",
               "overlap turns off the offload of the host's weights in a prompt's wide matmuls, so with layers on " +
                   devs +
                   " and no expert cache there every one of them would run on the cores; serial streaming "
                   "lets " +
                   devs + " take them" + placed_wide_ratio(s) + ". Pass " + flag_spelling("overlap", "true") +
                   " to keep it");
        return;
    }
    const MeasuredKnobs & mk = s.model.knobs;
    if (mk.overlap >= 0 && overlap_switchable(c)) {
        const bool on = mk.overlap == 1;
        const bool switched = mk.overlap_incumbent >= 0 && mk.overlap_incumbent != mk.overlap;
        const char * value = on ? "on" : "off";
        const char * other = on ? "off" : "on";
        c.moe.overlap = on;
        s.note("overlap", value, Source::Measured,
               std::string(on ? "On" : "Off") + ": measured on this model, " +
                   (switched ? "it decoded " + gain_pct(mk.overlap_gain) + " against " + other + "."
                             : std::string(other) + " was no faster here (" + gain_pct(mk.overlap_gain) + ")."),
               "measured on this model: an earlier load's first answer decoded in alternating windows with overlap "
               "on and off, " +
                   u64s((uint64_t) std::max(0, mk.rounds)) +
                   " rounds of the one tried, each between two of the other; " +
                   (switched ? std::string(value) + " was " + gain_pct(mk.overlap_gain) + " against " + other +
                                   ", past the " + margin_pct(s) + " margin"
                             : std::string(other) + " was " + gain_pct(mk.overlap_gain) + ", inside the " +
                                   margin_pct(s) + " margin, so " + value + " held"));
        return;
    }
    // The trial is symmetric: a caller whose default is on (a server that arms it wherever the hook
    // exists) has it measured against off, by the same margin.
    if (s.req.measure_knobs && overlap_switchable(c) && !s.req.is_pinned("trial-overlap")) {
        c.trial.overlap = true;
        const bool on = c.moe.overlap;
        s.note("overlap", on ? "on" : "off", Source::Unprobed,
               std::string(on ? "On" : "Off") + " until the first answer measures it against " + (on ? "off." : "on."),
               "hiding compute behind the reads changes no output and has measured faster, but one machine is not a "
               "rule: the first real request alternates decode windows with it on and off once the cache has "
               "settled, and switches it only if the other setting decodes " +
                   margin_pct(s) + " faster; the next load starts from the verdict");
        return;
    }
    if (c.moe.overlap) return;
    s.note("overlap", "off", Source::Unprobed, "Off: it changes no output, but its gain here is unmeasured.",
           "hiding compute behind the reads changes no output and has measured faster, but one machine is not "
           "a rule and nothing here predicts where it stops paying: pass " +
               flag_spelling("overlap", "true"));
}
} // namespace plan_rules

} // namespace bmoe
