// The knob trial's policy (core/src/engine/knob_trial.h), on synthetic decode steps: an arm's true
// seconds per token, a deterministic noise, a drift over the run, and a cache that fills before it
// settles. What is checked is the verdict and when the measuring starts, never a timing: the session
// does the timing, this decides on what it is given. Plus the record a verdict is kept as
// (bmoe/measured_knobs.h).

#include "../core/src/engine/knob_trial.h"
#include "bmoe/measured_knobs.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace bmoe;

namespace {

int failures = 0;

void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

// A reproducible noise in [-1, 1]: the same run every time, so a verdict is a property of the policy.
struct Noise {
    uint64_t x;
    double next() {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        return ((double) (x >> 11) / (double) (1ull << 53)) * 2.0 - 1.0;
    }
};

struct Sim {
    // Seconds per token of `arm` at step `t` of the run, before noise.
    std::function<double(int arm, int t)> spt;
    double noise = 0.0; // relative, uniform
    uint64_t seed = 1;
    // The cache's hit rate at step t (lookups per token fixed at 100); -1 for no cache.
    std::function<double(int t)> hit = [](int) { return 0.8; };
    int max_steps = 2000;
};

struct Outcome {
    bool done = false;
    int winner = -1;
    int steps = 0;         // steps fed until the verdict
    int settled_at = -1;   // the step the measuring started
    std::vector<int> arms; // the arm each step ran under
    std::vector<double> gains;
    int apart = 0; // arms given up on one window apart from the incumbent
};

Outcome run(KnobTrial & k, const Sim & sim, int n_cand) {
    Outcome o;
    Noise n{sim.seed};
    for (int t = 0; t < sim.max_steps && !k.done(); ++t) {
        if (o.settled_at < 0 && !k.settling()) o.settled_at = t;
        const int arm = k.arm();
        o.arms.push_back(arm);
        const double s = sim.spt(arm, t) * (1.0 + sim.noise * n.next());
        const double h = sim.hit(t);
        if (h < 0.0)
            k.record(s, 1, 0, 0);
        else
            k.record(s, 1, 100, (uint64_t) std::lround(100.0 * h));
        o.apart += k.last_abandoned() && k.last_abandoned_apart();
        o.steps = t + 1;
    }
    o.done = k.done();
    o.winner = k.winner();
    for (int c = 1; c <= n_cand; ++c)
        o.gains.push_back(k.gain(c));
    return o;
}

} // namespace

int main() {
    KnobTrialPolicy pol; // the defaults the session runs with, but for the window
    pol.window_tokens = 4;

    // ── noise alone: two equal arms under 10% noise per token never produce a winner ──
    {
        int wins = 0;
        for (uint64_t seed = 1; seed <= 50; ++seed) {
            KnobTrial k(1, false, pol);
            Sim sim;
            sim.spt = [](int, int) { return 0.050; };
            sim.noise = 0.10;
            sim.seed = seed;
            const Outcome o = run(k, sim, 1);
            wins += o.done && o.winner != 0;
        }
        check(wins == 0,
              "noise: equal arms under 10% noise, 50 seeds, no candidate wins (" + std::to_string(wins) + " did)");
    }

    // ── a real win: 25% faster wins every time under 10% noise ──
    {
        int wins = 0;
        for (uint64_t seed = 1; seed <= 50; ++seed) {
            KnobTrial k(1, false, pol);
            Sim sim;
            sim.spt = [](int arm, int) { return arm == 1 ? 0.040 : 0.050; };
            sim.noise = 0.10;
            sim.seed = seed;
            const Outcome o = run(k, sim, 1);
            wins += o.done && o.winner == 1;
        }
        check(wins == 50,
              "win: a candidate 25% faster under 10% noise wins on all 50 seeds (" + std::to_string(wins) + ")");
    }

    // ── a tie inside the margin: 5% faster is not a win ──
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.050 / 1.05 : 0.050; };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 0, "tie: 5% faster, inside the 10% margin, holds the incumbent");
        check(std::fabs(o.gains[0] - 1.05) < 1e-9, "tie: the gain it reports is the 5% it measured");
    }
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.050 / 1.12 : 0.050; };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 1, "margin: 12% faster, past the 10% margin, wins");
    }

    // ── drift: the machine slows to twice the time per token over the trial (a phone heating), or speeds up ──
    // A comparison of the incumbent first and the candidate after would call the candidate 30%+
    // slower or faster depending on the direction; bracketed windows see no difference.
    {
        bool ok = true;
        for (const double slope : {+0.03, -0.01}) {
            KnobTrial k(1, false, pol);
            Sim sim;
            sim.spt = [slope](int, int t) { return 0.050 * (1.0 + slope * t); };
            const Outcome o = run(k, sim, 1);
            ok &= o.done && o.winner == 0 && std::fabs(o.gains[0] - 1.0) < 0.01;
        }
        check(ok, "drift: a linear slowdown or speedup over the run, equal arms: no winner, gain within 1%");
    }
    {
        // Drift and a real 20% win together: the win survives a slowdown that is larger than it.
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int t) { return (arm == 1 ? 0.050 / 1.2 : 0.050) * (1.0 + 0.03 * t); };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 1 && std::fabs(o.gains[0] - 1.2) < 0.05,
              "drift: a 20% win under a slowdown of 2x over the run is still measured as ~20%");
    }

    // ── one stalled window does not decide it: the median of the rounds does ──
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        // The candidate is 25% faster, but one of its windows met a stall elsewhere in the machine,
        // which slowed three of its four tokens. A slowdown of every token of a window past the
        // incumbent's whole range is judged as the arm's own (the `apart` checks below).
        sim.spt = [](int arm, int t) {
            const double base = arm == 1 ? 0.040 : 0.050;
            return (t >= 7 && t < 11) ? base * 8.0 : base;
        };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 1, "outlier: one stalled window does not overturn three rounds' median");
    }

    // ── two candidates: the faster one past the margin wins, and the schedule brackets each ──
    {
        KnobTrial k(2, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 0 ? 0.050 : arm == 1 ? 0.045 : 0.038; };
        const Outcome o = run(k, sim, 2);
        check(o.done && o.winner == 2, "two candidates: the one 32% faster wins over the one 11% faster");
        const std::vector<int> & sch = k.schedule();
        bool bracketed = sch.front() == 0 && sch.back() == 0 && sch.size() == 1 + 2 * 2 * (size_t) pol.rounds;
        for (size_t i = 1; i + 1 < sch.size(); i += 2)
            bracketed &= sch[i] != 0 && sch[i - 1] == 0 && sch[i + 1] == 0;
        check(bracketed, "two candidates: every candidate window sits between two incumbent windows");
    }

    // ── settling: nothing is measured while the cache fills ──
    {
        KnobTrial k(1, true, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.040 : 0.050; };
        // The hit rate climbs 10 points a window for the first 24 steps, then holds.
        sim.hit = [](int t) { return t < 24 ? 0.2 + 0.025 * t : 0.8; };
        const Outcome o = run(k, sim, 1);
        bool incumbent_while_settling = true;
        for (int t = 0; t < o.settled_at && t < (int) o.arms.size(); ++t)
            incumbent_while_settling &= o.arms[t] == 0;
        check(o.settled_at >= 24,
              "settle: measuring starts only once two windows hit alike (step " + std::to_string(o.settled_at) + ")");
        check(incumbent_while_settling, "settle: every step before it runs the incumbent");
        check(o.done && o.winner == 1, "settle: the trial then measures and decides");
    }
    {
        KnobTrial k(1, true, pol);
        Sim sim;
        sim.spt = [](int, int) { return 0.050; };
        sim.hit = [](int t) { return (t / 4) % 2 ? 0.2 : 0.9; }; // never settles
        const Outcome o = run(k, sim, 1);
        check(o.settled_at == pol.settle_windows_max * pol.window_tokens + pol.warm_tokens,
              "settle: a cache that never settles is measured after the policy's window count");
    }
    {
        KnobTrial k(1, true, pol);
        Sim sim;
        sim.spt = [](int, int) { return 0.050; };
        sim.hit = [](int) { return -1.0; }; // no cache
        const Outcome o = run(k, sim, 1);
        check(o.settled_at == pol.window_tokens + pol.warm_tokens,
              "settle: with no cache there is nothing to wait for");
    }

    // ── warm-up and interruption ──
    {
        KnobTrial k(1, false, pol);
        // The first window opens after the warm-up step, which is not timed.
        k.record(100.0, 1, 0, 0); // a cold step: would dominate any window it entered
        for (int i = 0; i < pol.window_tokens; ++i)
            k.record(0.05, 1, 0, 0);
        const bool first_ok =
            k.window_seconds_per_token().size() == 1 && std::fabs(k.window_seconds_per_token()[0] - 0.05) < 1e-12;
        check(first_ok, "warm-up: the step after a switch is not timed");
        // A request ends inside a candidate window: what it had is dropped.
        k.record(0.04, 1, 0, 0); // warm-up of the switch to the candidate
        k.record(9.0, 1, 0, 0);
        k.interrupt();
        k.record(9.0, 1, 0, 0); // the warm-up again, after the next prompt
        for (int i = 0; i < pol.window_tokens; ++i)
            k.record(0.04, 1, 0, 0);
        const auto & w = k.window_seconds_per_token();
        check(w.size() == 2 && std::fabs(w[1] - 0.04) < 1e-12 && k.arm() == 0,
              "interrupt: a window cut by the end of a request is measured afresh, not merged");
    }
    {
        // A speculative step yields several tokens at once: it is timed whole.
        KnobTrial k(1, false, pol);
        k.record(0.05, 1, 0, 0); // warm-up
        k.record(0.20, 4, 0, 0);
        check(k.window_seconds_per_token().size() == 1 && std::fabs(k.window_seconds_per_token()[0] - 0.05) < 1e-12,
              "speculation: a step of four tokens counts four tokens of its wall");
    }
    {
        KnobTrial none(0, true, pol);
        check(none.done() && none.winner() == 0 && none.arm() == 0, "no candidates: done at once, the incumbent");
    }

    // ── the record a verdict is kept as ──
    {
        MeasuredKnobs a;
        a.hardware = "00112233aabbccdd";
        a.engine = "0.35.1";
        a.threads = 6;
        a.threads_tried = {8, 6, 10};
        a.threads_gain = 1.1534;
        a.overlap = 1;
        a.overlap_incumbent = 0;
        a.overlap_gain = 1.12;
        a.rounds = 3;
        MeasuredKnobs b = a;
        b.hardware = "ffeeddccbbaa0011";
        b.overlap = -1;
        b.overlap_incumbent = -1;
        std::vector<MeasuredKnobs> back;
        std::string err;
        const bool parsed = parse_measured_knobs(format_measured_knobs({a, b}), back, err);
        check(parsed && back.size() == 2 && back[0].threads == 6 && back[0].threads_tried == a.threads_tried &&
                  std::fabs(back[0].threads_gain - 1.1534) < 1e-9 && back[0].overlap == 1 &&
                  back[0].overlap_incumbent == 0 && back[1].overlap == -1 && back[1].hardware == b.hardware,
              "record: two machines' verdicts read back as written" + (parsed ? "" : " (" + err + ")"));
        check(find_measured_knobs(back, a.hardware, "0.35.1") && !find_measured_knobs(back, a.hardware, "0.36.0"),
              "record: a verdict is this machine's AND this engine's");
        std::vector<MeasuredKnobs> bad;
        MeasuredKnobs a2 = a;
        a2.threads = 8;
        keep_measured_knobs(back, a2);
        check(back.size() == 2 && find_measured_knobs(back, a.hardware, "0.35.1")->threads == 8,
              "record: keeping a machine's verdict replaces the one it had");
        // An upgrade: the same machine's record from the engine before goes, another machine's stays.
        {
            std::vector<MeasuredKnobs> up = back;
            MeasuredKnobs newer = a;
            newer.engine = "0.36.0";
            keep_measured_knobs(up, newer);
            check(up.size() == 2 && !find_measured_knobs(up, a.hardware, "0.35.1") &&
                      find_measured_knobs(up, a.hardware, "0.36.0") && find_measured_knobs(up, b.hardware, "0.35.1"),
                  "record: keeping a newer engine's verdict drops that machine's older one, not another machine's");
        }
        // The device tier is measured across loads: each load brings one side, and keeping it must not
        // lose the other side or the knobs an earlier load measured.
        MeasuredKnobs on;
        on.hardware = a.hardware;
        on.engine = a.engine;
        on.device_cache_tps = 1.6;
        keep_measured_knobs(back, on);
        MeasuredKnobs off = on;
        off.device_cache_tps = 0.0;
        off.no_device_cache_tps = 3.94;
        keep_measured_knobs(back, off);
        const MeasuredKnobs * kept = find_measured_knobs(back, a.hardware, "0.35.1");
        check(kept && kept->threads == 8 && kept->overlap == 1 && std::fabs(kept->device_cache_tps - 1.6) < 1e-9 &&
                  std::fabs(kept->no_device_cache_tps - 3.94) < 1e-9 && kept->verdicts() == 4,
              "record: each load's side of the device tier is merged, nothing an earlier load measured is lost");
        std::vector<MeasuredKnobs> again;
        check(parse_measured_knobs(format_measured_knobs(back), again, err) && again.size() == 2 &&
                  std::fabs(find_measured_knobs(again, a.hardware, "0.35.1")->no_device_cache_tps - 3.94) < 1e-3,
              "record: the device tier's rates read back as written");
        check(!parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b device_cache_tps=-1\n", bad, err),
              "record: a negative rate is refused");
        // The graph width: each side's rates and the usage they are weighed by, merged across loads; a
        // different narrow width starts the comparison afresh.
        MeasuredKnobs w1;
        w1.hardware = a.hardware;
        w1.engine = a.engine;
        w1.width_narrow = 512;
        w1.wide_decode_tps = 14.2;
        w1.wide_prefill_tps = 610.0;
        w1.usage_requests = 3;
        w1.usage_gen_tokens = 480.0;
        w1.usage_long_prompt_tokens = 9500.0;
        keep_measured_knobs(back, w1);
        MeasuredKnobs w2 = w1;
        w2.wide_decode_tps = w2.wide_prefill_tps = 0.0;
        w2.narrow_decode_tps = 19.4;
        w2.narrow_prefill_tps = 104.0;
        keep_measured_knobs(back, w2);
        const MeasuredKnobs * kw = find_measured_knobs(back, a.hardware, "0.35.1");
        check(kw && kw->width_narrow == 512 && std::fabs(kw->wide_decode_tps - 14.2) < 1e-9 &&
                  std::fabs(kw->narrow_prefill_tps - 104.0) < 1e-9 && kw->usage_requests == 3 &&
                  std::fabs(kw->device_cache_tps - 1.6) < 1e-9,
              "record: the width's two sides are merged, with what else was measured");
        std::vector<MeasuredKnobs> wback;
        check(parse_measured_knobs(format_measured_knobs(back), wback, err) &&
                  find_measured_knobs(wback, a.hardware, "0.35.1")->width_narrow == 512 &&
                  std::fabs(find_measured_knobs(wback, a.hardware, "0.35.1")->usage_long_prompt_tokens - 9500.0) < 1e-3,
              "record: the width's rates and usage read back as written");
        // The width in force: kept, read back, and dropped with the comparison it was decided in.
        MeasuredKnobs wh;
        wh.hardware = a.hardware;
        wh.engine = a.engine;
        wh.width_narrow = 512;
        wh.width_held = 0;
        keep_measured_knobs(back, wh);
        std::vector<MeasuredKnobs> hback;
        check(find_measured_knobs(back, a.hardware, "0.35.1")->width_held == 0 &&
                  parse_measured_knobs(format_measured_knobs(back), hback, err) &&
                  find_measured_knobs(hback, a.hardware, "0.35.1")->width_held == 0 &&
                  std::fabs(find_measured_knobs(hback, a.hardware, "0.35.1")->wide_decode_tps - 14.2) < 1e-9,
              "record: the width in force is kept beside the rates and reads back");
        // What the last warm of a device cache cost: kept, read back.
        {
            MeasuredKnobs wm;
            wm.hardware = a.hardware;
            wm.engine = a.engine;
            wm.warm_experts = 1200;
            wm.warm_s = 1.25;
            std::vector<MeasuredKnobs> wr = back;
            keep_measured_knobs(wr, wm);
            std::vector<MeasuredKnobs> wback;
            const MeasuredKnobs * k = nullptr;
            check(parse_measured_knobs(format_measured_knobs(wr), wback, err) &&
                      (k = find_measured_knobs(wback, a.hardware, "0.35.1")) && k->warm_experts == 1200 &&
                      std::fabs(k->warm_s - 1.25) < 1e-9,
                  "record: the last warm of a device cache reads back");
        }
        MeasuredKnobs w3 = w1;
        w3.width_narrow = 1024;
        w3.wide_prefill_tps = 0.0;
        w3.wide_decode_tps = 15.0;
        keep_measured_knobs(back, w3);
        kw = find_measured_knobs(back, a.hardware, "0.35.1");
        check(kw && kw->width_narrow == 1024 && std::fabs(kw->wide_decode_tps - 15.0) < 1e-9 &&
                  kw->narrow_decode_tps == 0.0 && kw->narrow_prefill_tps == 0.0 && kw->width_held == -1,
              "record: another narrow width drops what was measured against the old one");
        check(!parse_measured_knobs("bmoe-measured-knobs 1\nthreads=4\n", bad, err),
              "record: a line naming no machine is refused");
        check(!parse_measured_knobs("something else\n", bad, err), "record: another format is refused");
        check(parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b threads=4 later_key=1\n", bad, err) &&
                  bad.size() == 1 && bad[0].threads == 4,
              "record: a key a later engine added is read past");

        // The decode's own cost: read back as written, merged whole, counted so a front-end keeps it,
        // and absent from a record an earlier engine wrote.
        MeasuredKnobs dc;
        dc.hardware = a.hardware;
        dc.engine = a.engine;
        dc.decode_compute_s = 0.064125;
        dc.decode_threads = 4;
        dc.decode_hit = 0.8125;
        dc.decode_cache_mib = 1536.0;
        dc.decode_gpu_layers = 0;
        dc.decode_device_cache_mb = 0;
        check(dc.verdicts() == 2, "record: a measured decode cost counts, so a front-end keeps the grown record");
        std::vector<MeasuredKnobs> dback;
        check(parse_measured_knobs(format_measured_knobs({dc}), dback, err) && dback.size() == 1 &&
                  std::fabs(dback[0].decode_compute_s - 0.064125) < 1e-9 && dback[0].decode_threads == 4 &&
                  std::fabs(dback[0].decode_hit - 0.8125) < 1e-9 &&
                  std::fabs(dback[0].decode_cache_mib - 1536.0) < 1e-9,
              "record: the decode's cost reads back as written");
        // A model held whole on its devices runs at n_gpu_layers -1, every layer: the record it writes is
        // read back, not refused with every other verdict beside it (on a 24 GB card each load after one
        // that measured the decode's cost started the plan's measurements over).
        {
            MeasuredKnobs whole = dc;
            whole.decode_gpu_layers = -1;
            whole.no_spec_tps = 134.46;
            std::vector<MeasuredKnobs> wb;
            check(parse_measured_knobs(format_measured_knobs({whole}), wb, err) && wb.size() == 1 &&
                      wb[0].decode_gpu_layers == -1 && std::fabs(wb[0].no_spec_tps - 134.46) < 1e-9,
                  "record: a decode measured with every layer on the devices reads back");
            std::vector<MeasuredKnobs> nb;
            check(!parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b decode_gpu_layers=-2\n", nb, err),
                  "record: a layer count below every layer is refused");
        }
        keep_measured_knobs(back, dc);
        const MeasuredKnobs * kd = find_measured_knobs(back, a.hardware, "0.35.1");
        check(kd && kd->decode_threads == 4 && std::fabs(kd->decode_hit - 0.8125) < 1e-9 && kd->width_narrow == 1024,
              "record: the decode's cost is merged beside what else was measured");
        MeasuredKnobs dc2 = dc;
        dc2.decode_compute_s = 0.05;
        dc2.decode_threads = 6;
        dc2.decode_hit = -1.0;
        dc2.decode_cache_mib = 0.0;
        keep_measured_knobs(back, dc2);
        kd = find_measured_knobs(back, a.hardware, "0.35.1");
        check(kd && kd->decode_threads == 6 && kd->decode_hit == -1.0 && std::fabs(kd->decode_compute_s - 0.05) < 1e-12,
              "record: a later load's decode cost replaces the whole measurement, never half of it");
        std::vector<MeasuredKnobs> old;
        check(parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b threads=4 overlap=1 rounds=3\n", old,
                                   err) &&
                  old.size() == 1 && old[0].decode_compute_s == 0.0 && old[0].decode_hit == -1.0 &&
                  old[0].decode_threads == 0 && old[0].verdicts() == 2,
              "record: one written before the decode's cost was recorded reads as not measured");
        check(!parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b decode_hit=1.5\n", bad, err),
              "record: a hit rate past 1 is refused");

        // What a shared device reported free when the model failed to open on it: written beside the
        // failure, merged with it, and gone once the side is measured.
        {
            MeasuredKnobs sf;
            sf.hardware = a.hardware;
            sf.engine = a.engine;
            sf.shared_device_unviable = MeasuredKnobs::unviable_max;
            sf.shared_device_unviable_free_mib = 7941;
            std::vector<MeasuredKnobs> fback;
            check(format_measured_knobs({sf}).find("shared_device_unviable_free_mib=7941") != std::string::npos &&
                      parse_measured_knobs(format_measured_knobs({sf}), fback, err) && fback.size() == 1 &&
                      fback[0].shared_device_unviable_free_mib == 7941 &&
                      fback[0].shared_device_unviable == MeasuredKnobs::unviable_max,
                  "record: a failed shared device's room reads back beside its failure");
            check(format_measured_knobs({dc}).find("unviable_free") == std::string::npos,
                  "record: no failure, no room written");
            check(!parse_measured_knobs(
                      "bmoe-measured-knobs 1\nhardware=a engine=b shared_device_unviable_free_mib=-1\n", bad, err),
                  "record: a negative room is refused");
            std::vector<MeasuredKnobs> kept;
            keep_measured_knobs(kept, sf);
            MeasuredKnobs later = sf;
            later.shared_device_unviable_free_mib = 8000;
            keep_measured_knobs(kept, later);
            check(kept.size() == 1 && kept[0].shared_device_unviable_free_mib == 8000,
                  "record: a later failure's room replaces the earlier one");
            KnobTrialConfig on_device;
            on_device.shared_device_side = 1;
            record_side_rate(on_device, 30.0, kept[0]);
            check(kept[0].shared_device_unviable == 0 && kept[0].shared_device_unviable_free_mib == 0,
                  "record: the side measured since, the failure and its room are gone");
            MeasuredKnobs cleared = sf;
            cleared.shared_device_unviable = 0;
            cleared.shared_device_unviable_free_mib = 0;
            cleared.shared_device_tps = 31.0;
            std::vector<MeasuredKnobs> merged;
            keep_measured_knobs(merged, sf);
            keep_measured_knobs(merged, cleared);
            check(merged.size() == 1 && merged[0].shared_device_unviable == 0 &&
                      merged[0].shared_device_unviable_free_mib == 0,
                  "record: a rate handed on clears the failure and its room together");
        }

        // The draft head's two sides: read back as written, recorded by the side a load ran, counted as
        // a failed open on that side, and cleared by a rate measured since.
        {
            MeasuredKnobs dh;
            dh.hardware = a.hardware;
            dh.engine = a.engine;
            KnobTrialConfig drafting;
            drafting.spec_side = 1;
            check(names_side(drafting), "record: the draft head's side is a side of a decision across loads");
            record_side_unviable(drafting, dh);
            check(dh.spec_unviable == 1 && dh.no_spec_unviable == 0, "record: a failed open counts on its side");
            std::vector<MeasuredKnobs> dback;
            check(parse_measured_knobs(format_measured_knobs({dh}), dback, err) && dback.size() == 1 &&
                      dback[0].spec_unviable == 1,
                  "record: the draft head's failed open reads back");
            record_side_rate(drafting, 36.0, dh, /*drafted*/ true); // the draft's own side, drafting
            KnobTrialConfig plain;
            plain.spec_side = 0;
            record_side_rate(plain, 30.0, dh);
            check(dh.spec_unviable == 0 && dh.spec_tps == 36.0 && dh.no_spec_tps == 30.0 && dh.verdicts() == 2,
                  "record: both sides' rates, the failure cleared");
            dback.clear();
            check(parse_measured_knobs(format_measured_knobs({dh}), dback, err) && dback.size() == 1 &&
                      std::fabs(dback[0].spec_tps - 36.0) < 1e-9 && std::fabs(dback[0].no_spec_tps - 30.0) < 1e-9,
                  "record: the draft head's rates read back as written");
            // A load that drafts records no other side: its rate counts the accepted drafts.
            {
                MeasuredKnobs before;
                before.device_cache_tps = 40.0;
                before.wide_decode_tps = 42.0;
                before.shared_device_tps = 43.0;
                MeasuredKnobs drafted = before;
                KnobTrialConfig sides[3];
                sides[0].device_tier = 0;
                sides[1].width_side = 0;
                sides[1].width_narrow = 512;
                sides[2].shared_device_side = 0;
                for (const KnobTrialConfig & side : sides)
                    record_side_rate(side, 151.6, drafted, /*drafted*/ true);
                check(drafted.device_cache_tps == 40.0 && drafted.no_device_cache_tps == 0.0 &&
                          drafted.wide_decode_tps == 42.0 && drafted.narrow_decode_tps == 0.0 &&
                          drafted.shared_device_tps == 43.0 && drafted.no_shared_device_tps == 0.0,
                      "record: a drafting load leaves the device tier's, width's and shared device's rates");
                // The device tier keeps it apart, as what that side decodes while drafting.
                check(drafted.no_device_cache_draft_tps == 151.6 && drafted.device_cache_draft_tps == 0.0 &&
                          drafted.verdicts() == before.verdicts() + 1,
                      "record: the device tier's side keeps a drafting load's rate apart");
                drafted.hardware = a.hardware;
                drafted.engine = a.engine;
                std::vector<MeasuredKnobs> read;
                check(parse_measured_knobs(format_measured_knobs({drafted}), read, err) && read.size() == 1 &&
                          read[0].no_device_cache_draft_tps == 151.6 && read[0].device_cache_tps == 40.0,
                      "record: the drafting rate reads back as written");
                MeasuredKnobs next;
                next.hardware = a.hardware;
                next.engine = a.engine;
                next.device_cache_draft_tps = 33.0;
                keep_measured_knobs(read, next);
                check(read.size() == 1 && read[0].device_cache_draft_tps == 33.0 &&
                          read[0].no_device_cache_draft_tps == 151.6,
                      "record: one side's drafting rate handed on leaves the other's");
            }
            std::vector<MeasuredKnobs> kept = {dback[0]};
            MeasuredKnobs later;
            later.hardware = a.hardware;
            later.engine = a.engine;
            later.no_spec_tps = 31.0;
            keep_measured_knobs(kept, later);
            check(kept.size() == 1 && kept[0].spec_tps == 36.0 && kept[0].no_spec_tps == 31.0,
                  "record: a later side's rate merges beside the other");
            // The draft model's side: its own rate and failures, beside the head's.
            KnobTrialConfig model_draft;
            model_draft.spec_side = KnobTrialConfig::spec_side_drafter;
            record_side_unviable(model_draft, kept[0]);
            check(kept[0].drafter_unviable == 1 && kept[0].spec_unviable == 0,
                  "record: a draft model's failed open counts on its own side");
            record_side_rate(model_draft, 112.0, kept[0]);
            std::vector<MeasuredKnobs> mback;
            check(parse_measured_knobs(format_measured_knobs({kept[0]}), mback, err) && mback.size() == 1 &&
                      std::fabs(mback[0].drafter_tps - 112.0) < 1e-9 && mback[0].drafter_unviable == 0 &&
                      std::fabs(mback[0].spec_tps - 36.0) < 1e-9,
                  "record: the draft model's rate reads back beside the head's, the failure cleared");
            record_side_accept(model_draft, 0.65, 5, kept[0]);
            record_side_accept(plain, 0.9, 3, kept[0]); // a side without a draft keeps no acceptance
            mback.clear();
            check(parse_measured_knobs(format_measured_knobs({kept[0]}), mback, err) && mback.size() == 1 &&
                      std::fabs(mback[0].drafter_accept - 0.65) < 1e-4 && mback[0].drafter_draft == 5 &&
                      mback[0].spec_draft == 0,
                  "record: a draft model's acceptance and width read back; a side without a draft keeps none");
            // The draft model's pass by its home and width: read back, merged beside the other home, and
            // answered only at the width it was measured at.
            const int before = kept[0].verdicts();
            record_drafter_pass(/*on_devices*/ false, 5, 0.020, kept[0]);
            record_drafter_pass(false, 5, 0.0, kept[0]); // nothing measured: nothing kept
            check(kept[0].verdicts() == before + 1 && drafter_pass(kept[0], false, 5) == 0.020 &&
                      drafter_pass(kept[0], false, 3) == 0.0 && drafter_pass(kept[0], true, 5) == 0.0,
                  "record: a draft model's pass on the host counts, at its width only");
            MeasuredKnobs dev_pass;
            dev_pass.hardware = a.hardware;
            dev_pass.engine = a.engine;
            record_drafter_pass(true, 5, 0.0015, dev_pass);
            keep_measured_knobs(kept, dev_pass);
            mback.clear();
            check(parse_measured_knobs(format_measured_knobs({kept[0]}), mback, err) && mback.size() == 1 &&
                      std::fabs(drafter_pass(mback[0], false, 5) - 0.020) < 1e-9 &&
                      std::fabs(drafter_pass(mback[0], true, 5) - 0.0015) < 1e-9,
                  "record: a draft model's pass on each home reads back, the later home merged beside the other");
            // A draft's context and the device's pool residue, as loads measured them: read back, the
            // residue merged as the most any load found.
            MeasuredKnobs ctx_rec;
            ctx_rec.hardware = a.hardware;
            ctx_rec.engine = a.engine;
            check(ctx_rec.device_pool_residue_mb < 0.0 && ctx_rec.verdicts() == 0, "record: no residue measured");
            ctx_rec.head_context_mb = 62.0;
            ctx_rec.device_pool_residue_mb = 300.0;
            check(ctx_rec.verdicts() == 2, "record: a draft's context and the pool residue count");
            keep_measured_knobs(kept, ctx_rec);
            MeasuredKnobs less = ctx_rec;
            less.head_context_mb = 0.0;
            less.device_pool_residue_mb = 40.0;
            keep_measured_knobs(kept, less);
            mback.clear();
            check(parse_measured_knobs(format_measured_knobs({kept[0]}), mback, err) && mback.size() == 1 &&
                      std::fabs(mback[0].head_context_mb - 62.0) < 1e-6 &&
                      std::fabs(mback[0].device_pool_residue_mb - 300.0) < 1e-6 && mback[0].drafter_context_mb == 0.0,
                  "record: the head's context reads back, and the residue keeps the most a load found");
            // The width a device failed under: counted, read back, and merged as the narrowest any load failed at.
            MeasuredKnobs lost;
            lost.hardware = a.hardware;
            lost.engine = a.engine;
            lost.device_failed_width = 8192;
            check(lost.verdicts() == 1, "record: a device's failure counts");
            std::vector<MeasuredKnobs> lk;
            keep_measured_knobs(lk, lost);
            lost.device_failed_width = 4096;
            keep_measured_knobs(lk, lost);
            lost.device_failed_width = 0; // a later load that did not fail forgets nothing
            keep_measured_knobs(lk, lost);
            mback.clear();
            check(parse_measured_knobs(format_measured_knobs(lk), mback, err) && mback.size() == 1 &&
                      mback[0].device_failed_width == 4096,
                  "record: the narrowest width a device failed at reads back");
            // What a failure may be laid to: a pass as wide as the narrowest graph a plan chooses, or as wide as
            // the run's own graph; never a prompt of a few tokens, whose half would slow every later one.
            MeasuredKnobs f;
            check(!f.keep_failed_width(20, 2048) && f.device_failed_width == 0,
                  "failed width: a short prompt's pass is not kept");
            check(f.keep_failed_width(2048, 2048) && f.device_failed_width == 2048,
                  "failed width: a full pass is kept");
            check(f.keep_failed_width(900, 2048) && f.device_failed_width == 900 && f.keep_failed_width(1500, 2048) &&
                      f.device_failed_width == 900,
                  "failed width: the narrowest wide pass is kept");
            check(f.keep_failed_width(256, 256) && f.device_failed_width == 256,
                  "failed width: a graph already narrow is kept at its own width");
        }
        // The device tier's prompt rates, as the loads that ran each side measured them: counted and read back.
        {
            MeasuredKnobs pr;
            pr.hardware = a.hardware;
            pr.engine = a.engine;
            pr.device_cache_prompt_tps = 255.0;
            pr.no_device_cache_prompt_tps = 470.0;
            check(pr.verdicts() == 2, "record: both sides' prompt rates count");
            std::vector<MeasuredKnobs> prback;
            check(parse_measured_knobs(format_measured_knobs({pr}), prback, err) && prback.size() == 1 &&
                      std::fabs(prback[0].device_cache_prompt_tps - 255.0) < 1e-9 &&
                      std::fabs(prback[0].no_device_cache_prompt_tps - 470.0) < 1e-9,
                  "record: both sides' prompt rates read back as written");
        }
        // The draft decision's prompt rates: counted, read back as written, merged beside the decode's, and
        // filed by record_prompt_rate under every side a load ran, timed or not.
        {
            MeasuredKnobs sp;
            sp.hardware = a.hardware;
            sp.engine = a.engine;
            sp.spec_prompt_tps = 1390.0;
            sp.drafter_prompt_tps = 900.0;
            sp.no_spec_prompt_tps = 3208.0;
            check(sp.verdicts() == 3, "record: the draft sides' prompt rates count");
            std::vector<MeasuredKnobs> spback;
            check(parse_measured_knobs(format_measured_knobs({sp}), spback, err) && spback.size() == 1 &&
                      std::fabs(spback[0].spec_prompt_tps - 1390.0) < 1e-9 &&
                      std::fabs(spback[0].drafter_prompt_tps - 900.0) < 1e-9 &&
                      std::fabs(spback[0].no_spec_prompt_tps - 3208.0) < 1e-9,
                  "record: the draft sides' prompt rates read back as written");
            std::vector<MeasuredKnobs> kept;
            MeasuredKnobs decode = sp;
            decode.spec_prompt_tps = decode.drafter_prompt_tps = decode.no_spec_prompt_tps = 0.0;
            decode.spec_tps = 107.0;
            keep_measured_knobs(kept, sp);
            keep_measured_knobs(kept, decode);
            check(kept.size() == 1 && kept[0].spec_tps == 107.0 && kept[0].spec_prompt_tps == 1390.0 &&
                      kept[0].no_spec_prompt_tps == 3208.0,
                  "record: a load that served no prompt keeps the prompt rates measured before it");

            MeasuredKnobs filed;
            KnobTrialConfig cache_head;
            cache_head.device_tier = 1;
            cache_head.spec_side = KnobTrialConfig::spec_side_head;
            record_prompt_rate(cache_head, 1252.0, 4612.0, filed);
            check(filed.device_cache_prompt_tps == 1252.0 && filed.spec_prompt_tps == 1252.0 &&
                      filed.device_cache_prompt_at == 4612.0 && filed.spec_prompt_at == 4612.0 &&
                      filed.no_device_cache_prompt_tps == 0.0 && filed.no_spec_prompt_tps == 0.0,
                  "record: a load's prompt rate is filed under its tier side and its draft side");
            KnobTrialConfig whole_none;
            whole_none.spec_side = 0;
            record_prompt_rate(whole_none, 3208.0, 4612.0, filed);
            check(filed.no_spec_prompt_tps == 3208.0 && filed.device_cache_prompt_tps == 1252.0 &&
                      filed.no_device_cache_prompt_tps == 0.0,
                  "record: a model held whole files no tier side, and a load without a draft the no-draft side");
            KnobTrialConfig untouched;
            record_prompt_rate(untouched, 500.0, 4612.0, filed);
            record_prompt_rate(cache_head, 0.0, 4612.0, filed);
            check(filed.verdicts() == 3, "record: no side, or no rate, files nothing");
            std::vector<MeasuredKnobs> lenback;
            filed.hardware = "h";
            filed.engine = "e";
            check(parse_measured_knobs(format_measured_knobs({filed}), lenback, err) && lenback.size() == 1 &&
                      lenback[0].spec_prompt_at == 4612.0 && lenback[0].no_spec_prompt_at == 4612.0 &&
                      lenback[0].no_device_cache_prompt_at == 0.0,
                  "record: a prompt rate's length is written beside it and read back");
        }
        // The experts' copy's two sides, as the loads that served them timed them: counted, read back as
        // written, merged beside what else was measured, and set by the load that timed its side.
        {
            MeasuredKnobs st;
            st.hardware = a.hardware;
            st.engine = a.engine;
            st.staging_tps = 66.0;
            st.no_staging_tps = 44.0;
            check(st.verdicts() == 2, "record: both sides of the experts' copy count");
            std::vector<MeasuredKnobs> stback;
            check(parse_measured_knobs(format_measured_knobs({st}), stback, err) && stback.size() == 1 &&
                      std::fabs(stback[0].staging_tps - 66.0) < 1e-9 &&
                      std::fabs(stback[0].no_staging_tps - 44.0) < 1e-9,
                  "record: the experts' copy's rates read back as written");
            std::vector<MeasuredKnobs> kept;
            MeasuredKnobs first = st;
            first.no_staging_tps = 0.0;
            keep_measured_knobs(kept, first);
            MeasuredKnobs second = st;
            second.staging_tps = 0.0;
            keep_measured_knobs(kept, second);
            check(kept.size() == 1 && std::fabs(kept[0].staging_tps - 66.0) < 1e-9 &&
                      std::fabs(kept[0].no_staging_tps - 44.0) < 1e-9,
                  "record: a load timing one side keeps the other's rate");
            KnobTrialConfig copy_side;
            copy_side.staging_side = 1;
            MeasuredKnobs timed;
            record_side_rate(copy_side, 61.5, timed);
            check(names_side(copy_side) && std::fabs(timed.staging_tps - 61.5) < 1e-9 && timed.no_staging_tps == 0.0,
                  "record: a load serving the copy times the copy's side");
            // A load that drafts records no side: its rate counts the accepted drafts.
            MeasuredKnobs before = timed;
            before.device_cache_tps = 40.0;
            before.wide_decode_tps = 41.0;
            before.shared_device_tps = 42.0;
            MeasuredKnobs drafted = before;
            KnobTrialConfig sides[4];
            sides[0].staging_side = 0;
            sides[1].device_tier = 1;
            sides[2].width_side = 1;
            sides[2].width_narrow = 512;
            sides[3].shared_device_side = 1;
            for (const KnobTrialConfig & side : sides)
                record_side_rate(side, 151.6, drafted, /*drafted*/ true);
            check(drafted.staging_tps == before.staging_tps && drafted.no_staging_tps == 0.0 &&
                      drafted.device_cache_tps == 40.0 && drafted.wide_decode_tps == 41.0 &&
                      drafted.shared_device_tps == 42.0 && drafted.device_cache_draft_tps == 151.6 &&
                      drafted.verdicts() == before.verdicts() + 1,
                  "record: a drafting load leaves every side's rate as it was, the device tier's drafting one apart");
        }

        // The decode's flash, beside its cost: the lanes' read rate and what a major fault cost a step, read
        // back as written and replaced with the cost whole.
        {
            MeasuredKnobs rd;
            rd.hardware = a.hardware;
            rd.engine = a.engine;
            rd.decode_compute_s = 0.05;
            rd.decode_threads = 6;
            rd.decode_read_mibs = 812.5;
            rd.decode_io_lanes = 4;
            rd.decode_fault_s = 270e-6;
            std::vector<MeasuredKnobs> rdb;
            check(parse_measured_knobs(format_measured_knobs({rd}), rdb, err) && rdb.size() == 1 &&
                      std::fabs(rdb[0].decode_read_mibs - 812.5) < 1e-9 && rdb[0].decode_io_lanes == 4 &&
                      std::fabs(rdb[0].decode_fault_s - 270e-6) < 1e-12,
                  "record: the decode's read rate and fault cost read back as written");
            std::vector<MeasuredKnobs> kept = {rd};
            MeasuredKnobs later = rd;
            later.decode_read_mibs = 0.0; // a later load overlapped its reads, and took no faults that varied
            later.decode_io_lanes = 0;
            later.decode_fault_s = 0.0;
            keep_measured_knobs(kept, later);
            check(kept.size() == 1 && kept[0].decode_read_mibs == 0.0 && kept[0].decode_fault_s == 0.0,
                  "record: a later decode's cost replaces the read rate and the fault cost with it");
            const std::string none = format_measured_knobs({later});
            check(none.find("decode_read_mibs") == std::string::npos &&
                      none.find("decode_fault_s") == std::string::npos,
                  "record: nothing measured, no key");
        }

        // What a major fault cost a step, fitted over the steps: the slope of a step's seconds on its faults.
        {
            FaultCost fc;
            check(fc.seconds_per_fault() == 0.0, "fault cost: no step, no cost");
            fc.add(100, 0.090);
            check(fc.seconds_per_fault() == 0.0, "fault cost: one step separates nothing");
            fc.add(100, 0.095);
            check(fc.seconds_per_fault() == 0.0, "fault cost: faults that never varied separate nothing");
            FaultCost line;
            for (uint64_t f : {0u, 50u, 200u, 400u, 1000u})
                line.add(f, 0.067 + 270e-6 * (double) f);
            check(std::fabs(line.seconds_per_fault() - 270e-6) < 1e-12 && line.steps() == 5,
                  "fault cost: the slope of seconds on faults");
            FaultCost free_faults;
            for (uint64_t f : {0u, 50u, 200u})
                free_faults.add(f, 0.1 - 1e-5 * (double) f);
            check(free_faults.seconds_per_fault() == 0.0, "fault cost: faults that cost nothing measurable, none");
        }

        // Every side of every decision fixed at load, through the one table the record walks: a load that
        // names the side records its rate there and nowhere else, the rate reads back as written and
        // counts, a failed open counts against the side where the decision keeps failed opens (the
        // experts' copy keeps none), and a rate measured since clears it.
        {
            struct Expect {
                int KnobTrialConfig::*decision;
                int value;
                double MeasuredKnobs::*rate;
                int MeasuredKnobs::*unviable;
            };
            using T = KnobTrialConfig;
            using K = MeasuredKnobs;
            const Expect every[] = {
                {&T::device_tier, 1, &K::device_cache_tps, &K::device_cache_unviable},
                {&T::device_tier, 0, &K::no_device_cache_tps, &K::no_device_cache_unviable},
                {&T::width_side, 1, &K::wide_decode_tps, &K::wide_unviable},
                {&T::width_side, 0, &K::narrow_decode_tps, &K::narrow_unviable},
                {&T::shared_device_side, 1, &K::shared_device_tps, &K::shared_device_unviable},
                {&T::shared_device_side, 0, &K::no_shared_device_tps, &K::no_shared_device_unviable},
                {&T::staging_side, 1, &K::staging_tps, nullptr},
                {&T::staging_side, 0, &K::no_staging_tps, nullptr},
                {&T::spec_side, T::spec_side_head, &K::spec_tps, &K::spec_unviable},
                {&T::spec_side, T::spec_side_drafter, &K::drafter_tps, &K::drafter_unviable},
                {&T::spec_side, 0, &K::no_spec_tps, &K::no_spec_unviable},
            };
            for (const Expect & e : every) {
                T side;
                side.*e.decision = e.value;
                side.width_narrow = 512;
                const std::string name = "record: side " + std::to_string(e.value) + " of a decision";
                MeasuredKnobs r;
                r.hardware = a.hardware;
                r.engine = a.engine;
                record_side_rate(side, 12.5, r);
                int set = 0;
                for (const Expect & o : every)
                    set += r.*o.rate > 0.0;
                check(names_side(side) && r.*e.rate == 12.5 && set == 1 && r.verdicts() == 1,
                      name + ": its load's rate lands on that side alone");
                std::vector<MeasuredKnobs> rb;
                check(parse_measured_knobs(format_measured_knobs({r}), rb, err) && rb.size() == 1 &&
                          std::fabs(rb[0].*e.rate - 12.5) < 1e-9 && rb[0].verdicts() == 1,
                      name + ": reads back as written");
                MeasuredKnobs f;
                f.hardware = a.hardware;
                f.engine = a.engine;
                record_side_unviable(side, f);
                record_side_unviable(side, f);
                if (e.unviable) {
                    check(unviable_count(side, f) == &(f.*e.unviable) && f.*e.unviable == 2,
                          name + ": failed opens count against it");
                    std::vector<MeasuredKnobs> fb;
                    check(parse_measured_knobs(format_measured_knobs({f}), fb, err) && fb.size() == 1 &&
                              fb[0].*e.unviable == 2,
                          name + ": failed opens read back");
                    std::vector<MeasuredKnobs> kept = {f};
                    keep_measured_knobs(kept, r);
                    check(kept.size() == 1 && kept[0].*e.unviable == 0 && kept[0].*e.rate == 12.5,
                          name + ": a rate measured since clears its failed opens");
                } else {
                    check(!unviable_count(side, f) && f.verdicts() == 0, name + ": keeps no failed opens");
                }
            }
        }

        // The shared-memory device's prompt rates, as the load that compared the answers timed them: read
        // back as written, counted, merged beside the decode rates, and absent from an earlier record.
        MeasuredKnobs sp;
        sp.hardware = a.hardware;
        sp.engine = a.engine;
        sp.shared_device_tps = 29.5;
        sp.no_shared_device_tps = 33.3;
        sp.shared_device_prompt_tps = 146.0;
        sp.no_shared_device_prompt_tps = 103.0;
        check(sp.verdicts() == 4, "record: both sides' prompt rates count, so a front-end keeps the grown record");
        std::vector<MeasuredKnobs> sback;
        check(parse_measured_knobs(format_measured_knobs({sp}), sback, err) && sback.size() == 1 &&
                  std::fabs(sback[0].shared_device_prompt_tps - 146.0) < 1e-9 &&
                  std::fabs(sback[0].no_shared_device_prompt_tps - 103.0) < 1e-9 &&
                  std::fabs(sback[0].shared_device_tps - 29.5) < 1e-9,
              "record: the shared device's prompt rates read back as written");
        keep_measured_knobs(back, sp);
        const MeasuredKnobs * ks = find_measured_knobs(back, a.hardware, a.engine);
        check(ks && std::fabs(ks->shared_device_prompt_tps - 146.0) < 1e-9 &&
                  std::fabs(ks->no_shared_device_prompt_tps - 103.0) < 1e-9,
              "record: the prompt rates are merged beside what else was measured");
        MeasuredKnobs decode_only = sp;
        decode_only.shared_device_prompt_tps = decode_only.no_shared_device_prompt_tps = 0.0;
        keep_measured_knobs(back, decode_only);
        ks = find_measured_knobs(back, a.hardware, a.engine);
        check(ks && std::fabs(ks->shared_device_prompt_tps - 146.0) < 1e-9,
              "record: a later load that timed only the decode keeps the prompt rates measured before");
        check(format_measured_knobs({dc}).find("prompt_tps") == std::string::npos, "record: no prompt timed, no key");
        check(old.size() == 1 && old[0].shared_device_prompt_tps == 0.0 && old[0].no_shared_device_prompt_tps == 0.0,
              "record: one written before the prompt rates were recorded reads as not measured");
        check(
            !parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b shared_device_prompt_tps=-1\n", bad, err),
            "record: a negative prompt rate is refused");

        // Failed opens of a side (MeasuredKnobs::*_unviable): written as a count per side only when there is
        // one, read back, counted as a verdict, grown by a later failure, cleared by a rate for the side,
        // reset with another narrow width, and read past by an engine that does not know a side's name.
        MeasuredKnobs uv;
        uv.hardware = a.hardware;
        uv.engine = "0.42.0";
        check(format_measured_knobs({uv}).find("unviable") == std::string::npos,
              "record: no side failed, no unviable key");
        uv.no_device_cache_unviable = 1;
        uv.width_narrow = 2048;
        uv.narrow_unviable = 2;
        std::vector<MeasuredKnobs> uback;
        check(format_measured_knobs({uv}).find("unviable=no_device_cache:1,narrow:2") != std::string::npos &&
                  parse_measured_knobs(format_measured_knobs({uv}), uback, err) && uback.size() == 1 &&
                  uback[0].no_device_cache_unviable == 1 && uback[0].narrow_unviable == 2 &&
                  uback[0].device_cache_unviable == 0 && uback[0].verdicts() == 2,
              "record: the failed opens read back, per side, and count as verdicts");
        check(parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b unviable=wide,later_side:3\n", uback,
                                   err) &&
                  uback.size() == 1 && uback[0].wide_unviable == 1,
              "record: a bare side is one failure, and a side from a later engine is read past");
        check(parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b threads=4 unviable=,wide:0,narrow:x,"
                                   "device_cache:2\n",
                                   uback, err) &&
                  uback.size() == 1 && uback[0].threads == 4 && uback[0].wide_unviable == 0 &&
                  uback[0].narrow_unviable == 0 && uback[0].device_cache_unviable == 2,
              "record: a part it cannot read is read past, and the rest of the record holds");
        // The prefill devices' words: written only when there is one, one per device, read back, merged.
        check(format_measured_knobs({uv}).find("prefill=") == std::string::npos, "record: no prefill device, no key");
        MeasuredKnobs pv = uv;
        pv.set_prefill_word({"HTP0", -1, 0});
        std::vector<MeasuredKnobs> pback;
        check(format_measured_knobs({pv}).find("prefill=HTP0:refused") != std::string::npos &&
                  parse_measured_knobs(format_measured_knobs({pv}), pback, err) && pback.size() == 1 &&
                  pback[0].prefill.size() == 1 && pback[0].prefill_refused("HTP0") && !pback[0].prefill_refused("GPU0"),
              "record: a refused prefill device reads back, for that device only");
        MeasuredKnobs armed;
        armed.hardware = uv.hardware;
        armed.engine = uv.engine;
        armed.set_prefill_word({"HTP0", 0, 1});
        check(armed.verdicts() == 1 && !armed.prefill_refused("HTP0"),
              "record: one load that armed a device and never said counts, and the device is tried again");
        const MeasuredKnobs twice = armed.armed_unconfirmed("HTP0");
        std::vector<MeasuredKnobs> tback;
        check(twice.prefill_word("HTP0")->unconfirmed == 2 && twice.prefill_refused("HTP0") &&
                  format_measured_knobs({twice}).find("prefill=HTP0:unconfirmed-2") != std::string::npos &&
                  parse_measured_knobs(format_measured_knobs({twice}), tback, err) && tback.size() == 1 &&
                  tback[0].prefill_word("HTP0")->unconfirmed == 2 && tback[0].prefill_refused("HTP0"),
              "record: two loads in a row that never said keep the device out, and read back so");
        check(armed.armed_unconfirmed("GPU0").prefill_word("GPU0")->unconfirmed == 1,
              "record: another device's count starts afresh");
        std::vector<MeasuredKnobs> pkept = {armed};
        MeasuredKnobs opened = armed;
        opened.set_prefill_word({"HTP0", 1, 0});
        keep_measured_knobs(pkept, opened);
        check(pkept[0].prefill_word("HTP0")->verdict == 1 && pkept[0].prefill_word("HTP0")->unconfirmed == 0 &&
                  !pkept[0].prefill_refused("HTP0"),
              "record: the session's word replaces the unconfirmed one");
        // A second device's word leaves the first's: a refused NPU stays refused when the GPU is kept.
        {
            std::vector<MeasuredKnobs> two = {pv};
            MeasuredKnobs gpu = uv;
            gpu.prefill.clear();
            gpu.set_prefill_word({"GPU0", 1, 0});
            keep_measured_knobs(two, gpu);
            std::vector<MeasuredKnobs> twoback;
            check(two[0].prefill.size() == 2 && two[0].prefill_refused("HTP0") && !two[0].prefill_refused("GPU0") &&
                      parse_measured_knobs(format_measured_knobs(two), twoback, err) &&
                      twoback[0].prefill_refused("HTP0") && twoback[0].prefill_word("GPU0")->verdict == 1,
                  "record: one word per device, a second device's word does not clear the first's");
        }
        // A session that could not open the device is one more load that did not keep it, not a refusal.
        {
            std::vector<MeasuredKnobs> v = {armed}; // HTP0 unconfirmed once, written before the open
            MeasuredKnobs failed_open = armed;
            failed_open.prefill.clear();
            failed_open.set_prefill_word({"HTP0", 0, 0});
            keep_measured_knobs(v, failed_open);
            check(v[0].prefill_word("HTP0")->verdict == 0 && v[0].prefill_word("HTP0")->unconfirmed == 1 &&
                      !v[0].prefill_refused("HTP0"),
                  "record: a device that would not open once is tried again");
            std::vector<MeasuredKnobs> fresh = {uv};
            keep_measured_knobs(fresh, failed_open);
            check(fresh[0].prefill_word("HTP0")->unconfirmed == 1,
                  "record: an open failure with no earlier mark counts as one");
        }
        check(parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b prefill=HTP0:maybe,GPU0:kept\n", pback,
                                   err) &&
                  pback.size() == 1 && !pback[0].prefill_word("HTP0") && pback[0].prefill_word("GPU0"),
              "record: a prefill word it cannot read is read past, the others hold");
        // The devices' answer words: written only when there is one, one per device, read back, merged.
        check(format_measured_knobs({uv}).find("device_answer=") == std::string::npos && uv.device_answer("GPU0") == 0,
              "record: no device compared, no key, and no word for any");
        {
            MeasuredKnobs av = uv;
            const int before = av.verdicts();
            av.set_device_answer("GPU0", -1);
            av.set_device_answer("GPU1", 1);
            av.set_device_answer("GPU2", 0); // says nothing: not kept
            av.set_device_answer("", 1);
            std::vector<MeasuredKnobs> aback;
            check(av.device_answers.size() == 2 && av.verdicts() == before + 2,
                  "record: a word per device compared, each one a verdict a front-end keeps");
            check(format_measured_knobs({av}).find("device_answer=GPU0:differs,GPU1:confirmed") != std::string::npos &&
                      parse_measured_knobs(format_measured_knobs({av}), aback, err) && aback.size() == 1 &&
                      aback[0].device_answer("GPU0") == -1 && aback[0].device_answer("GPU1") == 1 &&
                      aback[0].device_answer("GPU2") == 0,
                  "record: the answer words read back, each for its own device");
            // A later load's word replaces that device's and leaves the others; a load that compared
            // nothing leaves them all.
            std::vector<MeasuredKnobs> akept = {av};
            MeasuredKnobs later = uv;
            later.set_device_answer("GPU0", 1);
            keep_measured_knobs(akept, later);
            check(akept[0].device_answer("GPU0") == 1 && akept[0].device_answer("GPU1") == 1 &&
                      akept[0].device_answers.size() == 2,
                  "record: a later comparison replaces that device's word only");
            keep_measured_knobs(akept, uv);
            check(akept[0].device_answer("GPU0") == 1 && akept[0].device_answer("GPU1") == 1,
                  "record: a load that compared nothing keeps the words");
            MeasuredKnobs only;
            only.hardware = "hw";
            only.engine = "e";
            only.set_device_answer("GPU0", -1);
            check(!only.empty() && only.verdicts() == 1, "record: a word alone is a record worth keeping");
            check(parse_measured_knobs(
                      "bmoe-measured-knobs 1\nhardware=a engine=b device_answer=GPU0:perhaps,:confirmed,GPU1:differs\n",
                      aback, err) &&
                      aback.size() == 1 && aback[0].device_answer("GPU0") == 0 &&
                      aback[0].device_answer("GPU1") == -1 && aback[0].device_answers.size() == 1,
                  "record: an answer word it cannot read is read past, the others hold");
        }
        std::vector<MeasuredKnobs> ukept = {uv};
        MeasuredKnobs again_failed = uv;
        again_failed.no_device_cache_unviable = 2;
        keep_measured_knobs(ukept, again_failed);
        check(ukept[0].no_device_cache_unviable == 2, "record: a later failure grows the count");
        MeasuredKnobs served_load;
        served_load.hardware = uv.hardware;
        served_load.engine = uv.engine;
        served_load.threads = 4;
        keep_measured_knobs(ukept, served_load);
        check(ukept[0].no_device_cache_unviable == 2 && ukept[0].narrow_unviable == 2,
              "record: a load that measured nothing of the side leaves its count");
        MeasuredKnobs timed_later = served_load;
        timed_later.no_device_cache_tps = 8.0;
        keep_measured_knobs(ukept, timed_later);
        check(ukept[0].no_device_cache_unviable == 0 && ukept[0].no_device_cache_tps == 8.0 &&
                  ukept[0].narrow_unviable == 2,
              "record: a side timed later opened after all; the other failure stays");
        // A load handing on the side's old rate with a new failure: the failure stands. A new rate
        // clears it.
        std::vector<MeasuredKnobs> rated = {served_load};
        rated[0].device_cache_tps = 12.0;
        MeasuredKnobs failed_again = rated[0];
        failed_again.device_cache_unviable = 1;
        keep_measured_knobs(rated, failed_again);
        check(rated[0].device_cache_unviable == 1, "record: a failure handed on beside the side's old rate is kept");
        MeasuredKnobs opened_now = failed_again;
        opened_now.device_cache_unviable = 0;
        opened_now.device_cache_tps = 12.5;
        keep_measured_knobs(rated, opened_now);
        check(rated[0].device_cache_unviable == 0 && rated[0].device_cache_tps == 12.5,
              "record: a rate measured since clears it");
        MeasuredKnobs other_narrow = served_load;
        other_narrow.width_narrow = 4096;
        keep_measured_knobs(ukept, other_narrow);
        check(ukept[0].narrow_unviable == 0 && ukept[0].width_narrow == 4096,
              "record: a failure at another narrow width answers nothing at the new one");

        // The request mix: recorded on every load, read back as written, counted so a front-end keeps
        // it as it grows, replaced whole by a later load that served requests, and absent from a record
        // an earlier engine wrote. The host's prefill rate survives a load whose long prompts all ran
        // on a device.
        MeasuredKnobs mx;
        mx.hardware = a.hardware;
        mx.engine = a.engine;
        mx.mix_requests = 4;
        mx.mix_gen_tokens = 120.5;
        mx.mix_wide_prompt_tokens = 1054.0;
        mx.host_prefill_tps = 8.64;
        check(mx.verdicts() == 5, "record: each request of the mix counts, so a front-end keeps the grown record");
        std::vector<MeasuredKnobs> mback;
        check(parse_measured_knobs(format_measured_knobs({mx}), mback, err) && mback.size() == 1 &&
                  mback[0].mix_requests == 4 && std::fabs(mback[0].mix_gen_tokens - 120.5) < 1e-9 &&
                  std::fabs(mback[0].mix_wide_prompt_tokens - 1054.0) < 1e-9 &&
                  std::fabs(mback[0].host_prefill_tps - 8.64) < 1e-9,
              "record: the request mix reads back as written");
        keep_measured_knobs(back, mx);
        MeasuredKnobs mx2 = mx;
        mx2.mix_requests = 1;
        mx2.mix_gen_tokens = 2000.0;
        mx2.mix_wide_prompt_tokens = 0.0;
        mx2.host_prefill_tps = 0.0; // every long prompt of this load ran on the device, or there was none
        keep_measured_knobs(back, mx2);
        const MeasuredKnobs * km = find_measured_knobs(back, a.hardware, "0.35.1");
        check(km && km->mix_requests == 1 && km->mix_gen_tokens == 2000.0 && km->mix_wide_prompt_tokens == 0.0 &&
                  std::fabs(km->host_prefill_tps - 8.64) < 1e-9 && km->decode_threads == 6,
              "record: a later load's mix replaces the mix whole, and keeps the host's prefill rate it did not "
              "measure");
        check(old[0].mix_requests == 0 && old[0].host_prefill_tps == 0.0,
              "record: one written before the mix was recorded reads as not recorded");
        check(!parse_measured_knobs("bmoe-measured-knobs 1\nhardware=a engine=b mix_requests=-1\n", bad, err),
              "record: a negative request count is refused");
    }
    {
        HardwareProfile hw;
        hw.n_cores = 10;
        hw.core_classes = {4, 6};
        hw.memory_total = 16ull << 30;
        hw.residency_budget = 9ull << 30;
        ComputeDevice gpu;
        gpu.name = "GPU0";
        gpu.memory_total = 8ull << 30;
        gpu.memory_free = 6ull << 30;
        hw.devices.push_back(gpu);
        const std::string fp = hardware_fingerprint(hw);
        HardwareProfile later = hw;
        later.residency_budget = 4ull << 30; // the budget moves between loads
        later.devices[0].memory_free = 1ull << 30;
        later.host_bandwidth_gibs = 77.0; // and so does every measured rate
        later.best_threads = 6;
        check(fp.size() == 16 && hardware_fingerprint(later) == fp,
              "fingerprint: free memory and measured rates do not change the machine");
        HardwareProfile other = hw;
        other.devices[0].memory_total = 16ull << 30;
        HardwareProfile fewer = hw;
        fewer.core_classes = {4, 4};
        fewer.n_cores = 8;
        check(hardware_fingerprint(other) != fp && hardware_fingerprint(fewer) != fp,
              "fingerprint: another device or another processor is another machine");
    }

    // ── settled: a candidate that can no longer win stops being measured ──
    // Three rounds of eight tokens at ten times the pace tripled a phone's first answer; with three
    // rounds, two losing ones settle the median, and the third would only repeat them. The brake
    // must not read those windows either (the session's concern). An ordinary loss, 20% under 15%
    // noise per token, whose windows overlap the incumbent's: the median settles it, not one window.
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.060 : 0.050; };
        sim.noise = 0.15;
        const Outcome o = run(k, sim, 1);
        int cand_steps = 0;
        for (int a : o.arms)
            cand_steps += a == 1;
        check(o.done && o.winner == 0, "settled: 20% slower holds the incumbent");
        check(k.abandoned(1) && k.rounds(1) == 2 && o.apart == 0,
              "settled: the candidate stopped on the median, with two rounds on record (" +
                  std::to_string(k.rounds(1)) + ")");
        check(cand_steps == 2 * (pol.window_tokens + pol.warm_tokens),
              "settled: the candidate ran two windows and their warm-ups only (" + std::to_string(cand_steps) +
                  " steps)");
        // Incumbent, candidate, incumbent, candidate, incumbent: five windows, each after a warm-up.
        check(o.steps <= 5 * (pol.window_tokens + pol.warm_tokens),
              "settled: the trial ended after the bracketing window (" + std::to_string(o.steps) + " steps)");
    }
    // ── apart: a window slower in every token than the incumbent's whole range ends the candidate ──
    // On a phone, eight decode threads against four ran each token about twenty times slower, and the
    // median's second losing window was another 18 s of stutter. One window decides that: its fastest
    // token is past the incumbent's slowest by more than the incumbent's spread and the margin.
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 1.000 : 0.050; };
        sim.noise = 0.10;
        const Outcome o = run(k, sim, 1);
        int cand_steps = 0;
        for (int a : o.arms)
            cand_steps += a == 1;
        check(o.done && o.winner == 0 && k.abandoned(1) && k.rounds(1) == 1 && o.apart == 1,
              "apart: twenty times slower stops after one round (" + std::to_string(k.rounds(1)) + ")");
        // Cut inside its window: once more than half of its tokens are past the bar, and with them
        // the seconds the whole window may spend.
        check(cand_steps == pol.warm_tokens + pol.window_tokens / 2 + 1,
              "apart: the candidate's window is cut after more than half of it (" + std::to_string(cand_steps) +
                  " steps)");
        check(o.steps <= 3 * (pol.window_tokens + pol.warm_tokens),
              "apart: the trial ended after the bracketing window (" + std::to_string(o.steps) + " steps)");
        check(k.gain(1) > 0.0 && k.gain(1) < 0.1, "apart: the round it ran stays on record as the loss it measured");
    }
    // ── apart beside another candidate: the slow one leaves the schedule, the other is measured through ──
    // The phone's trial: {2, 8} against 4, eight the collapse. Its later windows are skipped, the
    // other candidate keeps its rounds.
    {
        KnobTrial k(2, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 2 ? 1.000 : arm == 1 ? 0.040 : 0.050; };
        sim.noise = 0.05;
        const Outcome o = run(k, sim, 2);
        int slow_steps = 0;
        for (int a : o.arms)
            slow_steps += a == 2;
        check(o.done && o.winner == 1 && k.abandoned(2) && !k.abandoned(1) && k.rounds(2) == 1 &&
                  k.rounds(1) == pol.rounds,
              "apart: the collapsing candidate stops after one round, the 25% faster one keeps its rounds and wins");
        check(slow_steps == pol.warm_tokens + pol.window_tokens / 2 + 1,
              "apart: the schedule skips the collapsing candidate's later windows (" + std::to_string(slow_steps) +
                  " steps)");
        bool bracketed = true;
        const std::vector<int> & s = k.schedule();
        for (size_t j = 0; j < s.size(); ++j)
            if (s[j] != 0 && (j == 0 || j + 1 >= s.size() || s[j - 1] != 0 || s[j + 1] != 0)) bracketed = false;
        check(bracketed && s.front() == 0 && s.back() == 0,
              "apart: the schedule left keeps every candidate window between two incumbent windows");
    }
    // ── settled beside a real win: the slow candidate stops, the fast one is measured through and wins ──
    {
        KnobTrial k(2, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.500 : arm == 2 ? 0.040 : 0.050; };
        sim.noise = 0.05;
        const Outcome o = run(k, sim, 2);
        check(o.done && o.winner == 2 && k.abandoned(1) && !k.abandoned(2) && k.rounds(2) == pol.rounds,
              "settled: the slow candidate stops, the 25% faster one keeps its rounds and wins");
    }
    // ── a few percent slower in one window settles nothing: inside the margin, not apart ──
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.0525 : 0.050; };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 0 && o.apart == 0 && k.rounds(1) == 2,
              "apart: 5% slower in every token is not ended by one window; the median settles it after two");
    }
    // ── one losing round settles nothing: a 25% faster candidate whose first window stalled ──
    // A stall slows some tokens of a window: the window's average is past the incumbent's by far, its
    // fastest token is not, and the median decides as before.
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int t) {
            if (arm != 1) return 0.050;
            return (t >= 6 && t < 8) ? 0.400 : 0.040; // half of its first window
        };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 1 && !k.abandoned(1) && k.rounds(1) == pol.rounds,
              "settled: one stalled round is measured through, and the candidate still wins");
    }
    // ── the incumbent's own spread raises the bar: a loss inside it is not ended by one window ──
    // Its tokens alternate 50 and 100 ms (a range of two); a candidate at 150 ms a token, twice the
    // incumbent's mean, is still inside what that range allows, and the median decides it. The same
    // candidate against a steady incumbent at the same mean is apart, and ends after one window.
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int t) { return arm == 1 ? 0.150 : (t % 2 ? 0.100 : 0.050); };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 0 && o.apart == 0 && k.rounds(1) == 2,
              "spread: a loss within the incumbent's own range is settled by the median, not one window");
        KnobTrial steady(1, false, pol);
        Sim flat;
        flat.spt = [](int arm, int) { return arm == 1 ? 0.150 : 0.075; };
        const Outcome f = run(steady, flat, 1);
        check(f.done && f.winner == 0 && f.apart == 1 && steady.rounds(1) == 1,
              "spread: the same loss against a steady incumbent is apart after one window");
    }
    // ── the phone's collapse at the session's own window: cut after more than half of it ──
    // Four threads near 0.11 s a token, eight at 2.4-3.0 s: the window #539 left ran nine steps of
    // stutter, where five past the bar (and the seconds the whole window may spend) decide it.
    {
        KnobTrialPolicy session_pol; // the session's window
        KnobTrial k(1, false, session_pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 2.6 : 0.11; };
        sim.noise = 0.15;
        const Outcome o = run(k, sim, 1);
        int cand_steps = 0;
        for (int a : o.arms)
            cand_steps += a == 1;
        check(o.done && o.winner == 0 && o.apart == 1 && k.rounds(1) == 1 &&
                  cand_steps == session_pol.warm_tokens + session_pol.window_tokens / 2 + 1,
              "cut: a collapse at the session's window costs its warm-up and five tokens, not nine (" +
                  std::to_string(cand_steps) + " steps)");
    }
    // ── a stall over half of a window cuts nothing: the faster candidate is measured through and wins ──
    {
        KnobTrialPolicy session_pol;
        KnobTrial k(1, false, session_pol);
        Sim sim;
        const int first_cand = session_pol.warm_tokens + session_pol.window_tokens + session_pol.warm_tokens;
        sim.spt = [first_cand, &session_pol](int arm, int t) {
            if (arm != 1) return 0.050;
            return (t >= first_cand && t < first_cand + session_pol.window_tokens / 2) ? 0.800 : 0.040;
        };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 1 && !k.abandoned(1) && o.apart == 0,
              "cut: a stall over half of the candidate's window is not a collapse; it still wins");
    }
    // ── a tie inside the margin is settled too: measured for two rounds, not three ──
    {
        KnobTrial k(1, false, pol);
        Sim sim;
        sim.spt = [](int arm, int) { return arm == 1 ? 0.050 / 1.05 : 0.050; };
        const Outcome o = run(k, sim, 1);
        check(o.done && o.winner == 0 && k.abandoned(1) && k.rounds(1) == 2,
              "settled: 5% faster cannot reach the margin after two rounds and stops there");
    }

    // ── the rate probe: one side of the device tier, timed ──
    {
        KnobTrialPolicy rp;
        rp.window_tokens = 4;
        // A cache in view settles as the trial does, then times 2 * rounds + 1 windows and gives their median.
        RateProbe r(/*settle*/ true, /*hits_visible*/ true, rp);
        // One step a window (the first is the warm-up), one stalled window in five.
        for (int w = 0; w < 1000 && !r.done(); ++w) {
            const double spt = w % 5 == 3 ? 0.5 : 0.1;
            r.record(spt * rp.window_tokens, rp.window_tokens, 100, 90);
        }
        check(r.done() && r.windows() == r.windows_wanted() && r.windows_wanted() == 2 * rp.rounds + 1 &&
                  std::fabs(r.tokens_per_second() - 10.0) < 1e-6,
              "rate probe: the median of 2 * rounds + 1 windows, a stalled window does not move it");
        check(std::fabs(r.hit_rate() - 0.9) < 1e-12, "rate probe: the hit rate of the timed windows");
        check(RateProbe(false, true, rp).hit_rate() == -1.0, "rate probe: no lookups, no hit rate");
        // A device cache out of view: the longest settle the trial makes, whatever the counters say.
        RateProbe blind(true, /*hits_visible*/ false, rp);
        int steps = 0;
        while (blind.settling() && steps < 10000) {
            blind.record(0.1, 1, 0, 0);
            ++steps;
        }
        check(steps == rp.settle_windows_max * rp.window_tokens + rp.warm_tokens,
              "rate probe: a cache out of view waits settle_windows_max windows");
        RateProbe now(/*settle*/ false, true, rp);
        check(!now.settling() && now.tokens_per_second() == 0.0, "rate probe: no settle, no rate before it is done");
        now.record(0.1, 2, 0, 0);
        now.interrupt();
        now.record(0.1, 1, 0, 0); // the warm-up after an interruption is not timed
        check(now.windows() == 0, "rate probe: an interruption drops the window in progress");
    }

    // ── the bar a candidate is judged apart by ──
    {
        // The bar is the reference's slowest step times its range or the margin, whichever is wider.
        check(std::fabs(apart_bar(0.10, 0.11, 0.05) - 0.11 * 1.1) < 1e-12, "apart bar: a noisy reference, its range");
        check(std::fabs(apart_bar(0.10, 0.10, 0.05) - 0.10 * 1.05) < 1e-12, "apart bar: a steady one, the margin");
        check(apart_bar(0.0, 0.1, 0.05) == 0.0, "apart bar: no reference, no bar");
    }
    // ── a cache out of view: the rate probe waits the longest settle ──
    {
        KnobTrialPolicy rp;
        rp.window_tokens = 4;
        RateProbe blind(/*settle*/ true, /*hits_visible*/ false, rp);
        for (int i = 0; i < rp.warm_tokens; ++i)
            blind.record(1.0, 1, 0, 0); // the warm-up after the prefill, not timed
        int w = 0;
        for (; w < 100 && blind.settling(); ++w)
            for (int i = 0; i < rp.window_tokens; ++i)
                blind.record(0.1, 1, 0, 0);
        check(w == rp.settle_windows_max, "rate settle: a cache out of view waits the longest");
    }

    // ── the record's text, byte for byte: every key a record carries, and a merge of two ──
    {
        MeasuredKnobs f;
        f.hardware = "hw";
        f.engine = "0.0.0";
        f.threads = 6;
        f.threads_tried = {4, 6, 8};
        f.threads_gain = 0.12345;
        f.overlap = 1;
        f.overlap_incumbent = 0;
        f.overlap_gain = 0.0712;
        f.rounds = 3;
        double rate = 1.0;
        for (double * d : {&f.device_cache_tps,
                           &f.no_device_cache_tps,
                           &f.device_cache_prompt_tps,
                           &f.no_device_cache_prompt_tps,
                           &f.device_cache_prompt_at,
                           &f.no_device_cache_prompt_at,
                           &f.shared_device_tps,
                           &f.no_shared_device_tps,
                           &f.shared_device_prompt_tps,
                           &f.no_shared_device_prompt_tps,
                           &f.spec_tps,
                           &f.no_spec_tps,
                           &f.drafter_tps,
                           &f.spec_prompt_tps,
                           &f.drafter_prompt_tps,
                           &f.no_spec_prompt_tps,
                           &f.spec_prompt_at,
                           &f.drafter_prompt_at,
                           &f.no_spec_prompt_at,
                           &f.staging_tps,
                           &f.no_staging_tps,
                           &f.wide_decode_tps,
                           &f.narrow_decode_tps,
                           &f.wide_prefill_tps,
                           &f.narrow_prefill_tps})
            *d = (rate += 1.0625);
        f.spec_accept = 0.75;
        f.drafter_accept = 0.5;
        f.spec_draft = 3;
        f.drafter_draft = 5;
        f.drafter_pass_device_s = 0.0015;
        f.drafter_pass_host_s = 0.02;
        f.drafter_pass_device_draft = 5;
        f.drafter_pass_host_draft = 4;
        f.head_graph_s = 0.0005;
        f.head_round_s = 0.0106;
        f.head_context_mb = 36.5;
        f.drafter_context_mb = 17.25;
        f.device_pool_residue_mb = 300.125;
        f.width_narrow = 512;
        f.usage_gen_tokens = 300.5;
        f.usage_long_prompt_tokens = 4096.25;
        f.usage_requests = 7;
        f.width_held = 1;
        f.device_failed_width = 4096;
        f.decode_compute_s = 0.0371234;
        f.decode_threads = 6;
        f.decode_hit = 0.8512;
        f.decode_cache_mib = 5983.25;
        f.decode_gpu_layers = -1;
        f.decode_device_cache_mb = 955;
        f.mix_requests = 9;
        f.mix_gen_tokens = 250.5;
        f.mix_wide_prompt_tokens = 1500.75;
        f.host_prefill_tps = 470.125;
        f.warm_experts = 128;
        f.warm_s = 1.5;
        f.device_cache_unviable = 1;
        f.no_spec_unviable = 2;
        f.shared_device_unviable = 1;
        f.shared_device_unviable_free_mib = 7941;
        f.prefill = {{"NPU0", 1, 0}, {"GPU0", 0, 2}, {"GPU1", -1, 0}, {"GPU2", 0, 1}};
        f.device_answers = {{"MTL0", 1}, {"GPU1", -1}};
        MeasuredKnobs bare;
        bare.hardware = "hw2";
        bare.engine = "0.0.1";
        const std::string want =
            "bmoe-measured-knobs 1\n"
            "hardware=hw engine=0.0.0 threads=6 threads_tried=4,6,8 threads_gain=0.1235 overlap=1 "
            "overlap_incumbent=0 overlap_gain=0.0712 rounds=3 device_cache_tps=2.062 "
            "device_cache_prompt_tps=4.188 device_cache_prompt_at=6.312 no_device_cache_tps=3.125 "
            "no_device_cache_prompt_tps=5.250 no_device_cache_prompt_at=7.375 wide_decode_tps=24.375 "
            "wide_prefill_tps=26.500 narrow_decode_tps=25.438 narrow_prefill_tps=27.562 "
            "shared_device_tps=8.438 shared_device_prompt_tps=10.562 no_shared_device_tps=9.500 "
            "no_shared_device_prompt_tps=11.625 staging_tps=22.250 no_staging_tps=23.312 spec_tps=12.688 "
            "spec_prompt_tps=15.875 spec_prompt_at=19.062 no_spec_tps=13.750 no_spec_prompt_tps=18.000 "
            "no_spec_prompt_at=21.188 drafter_tps=14.812 drafter_prompt_tps=16.938 drafter_prompt_at=20.125 "
            "width_narrow=512 usage_gen_tokens=300.500 usage_long_prompt_tokens=4096.250 usage_requests=7 "
            "width_held=1 warm_experts=128 warm_s=1.500 spec_accept=0.7500 spec_draft=3 "
            "drafter_accept=0.5000 drafter_draft=5 head_context_mb=36.50 drafter_context_mb=17.25 "
            "device_pool_residue_mb=300.12 device_failed_width=4096 drafter_pass_device_s=0.001500 "
            "drafter_pass_device_draft=5 drafter_pass_host_s=0.020000 drafter_pass_host_draft=4 "
            "head_graph_s=0.000500 head_round_s=0.010600 "
            "decode_compute_s=0.037123 decode_threads=6 decode_hit=0.8512 decode_cache_mib=5983.2 "
            "decode_gpu_layers=-1 decode_device_cache_mb=955 mix_requests=9 mix_gen_tokens=250.500 "
            "mix_wide_prompt_tokens=1500.750 host_prefill_tps=470.125 "
            "unviable=device_cache:1,shared_device:1,no_spec:2 shared_device_unviable_free_mib=7941 "
            "prefill=NPU0:kept,GPU0:unconfirmed-2,GPU1:refused,GPU2:unconfirmed "
            "device_answer=MTL0:confirmed,GPU1:differs\n"
            "hardware=hw2 engine=0.0.1 threads=0 threads_gain=0.0000 overlap=-1 overlap_incumbent=-1 "
            "overlap_gain=0.0000 rounds=0 width_narrow=0 usage_gen_tokens=0.000 "
            "usage_long_prompt_tokens=0.000 usage_requests=0 width_held=-1 decode_compute_s=0.000000 "
            "decode_threads=0 decode_hit=-1.0000 decode_cache_mib=0.0 decode_gpu_layers=0 "
            "decode_device_cache_mb=0 mix_requests=0 mix_gen_tokens=0.000 mix_wide_prompt_tokens=0.000 "
            "host_prefill_tps=0.000\n";
        const std::string got = format_measured_knobs({f, bare});
        if (got != want) std::printf("%s", got.c_str());
        check(got == want, "record text: every key in its place and precision");
        std::vector<MeasuredKnobs> back;
        std::string err;
        check(parse_measured_knobs(got, back, err) && back.size() == 2 && format_measured_knobs(back) == got,
              "record text: read back, it writes the same bytes");
        check(f.verdicts() == 59 && bare.verdicts() == 0, "record text: every measurement counted");
        // A merge: what the later record carries replaces, what it does not is kept.
        MeasuredKnobs later;
        later.hardware = "hw";
        later.engine = "0.0.0";
        later.overlap = 0;
        later.overlap_incumbent = 1;
        later.overlap_gain = 0.25;
        later.rounds = 4;
        later.device_pool_residue_mb = 100.0;
        later.device_failed_width = 8192;
        later.decode_hit = 0.5;
        later.decode_compute_s = 0.05;
        later.mix_requests = 2;
        later.mix_gen_tokens = 10.0;
        later.host_prefill_tps = 99.0;
        later.spec_tps = 50.0;
        later.drafter_draft = 2;
        later.drafter_accept = 0.25;
        later.head_context_mb = 40.0;
        std::vector<MeasuredKnobs> kept = back;
        keep_measured_knobs(kept, later);
        const std::string merged = format_measured_knobs(kept);
        const std::string want_merged =
            "bmoe-measured-knobs 1\n"
            "hardware=hw engine=0.0.0 threads=6 threads_tried=4,6,8 threads_gain=0.1235 overlap=0 "
            "overlap_incumbent=1 overlap_gain=0.2500 rounds=4 device_cache_tps=2.062 "
            "device_cache_prompt_tps=4.188 device_cache_prompt_at=6.312 no_device_cache_tps=3.125 "
            "no_device_cache_prompt_tps=5.250 no_device_cache_prompt_at=7.375 wide_decode_tps=24.375 "
            "wide_prefill_tps=26.500 narrow_decode_tps=25.438 narrow_prefill_tps=27.562 "
            "shared_device_tps=8.438 shared_device_prompt_tps=10.562 no_shared_device_tps=9.500 "
            "no_shared_device_prompt_tps=11.625 staging_tps=22.250 no_staging_tps=23.312 spec_tps=50.000 "
            "spec_prompt_tps=15.875 spec_prompt_at=19.062 no_spec_tps=13.750 no_spec_prompt_tps=18.000 "
            "no_spec_prompt_at=21.188 drafter_tps=14.812 drafter_prompt_tps=16.938 drafter_prompt_at=20.125 "
            "width_narrow=512 usage_gen_tokens=300.500 usage_long_prompt_tokens=4096.250 usage_requests=7 "
            "width_held=1 warm_experts=128 warm_s=1.500 spec_accept=0.7500 spec_draft=3 "
            "drafter_accept=0.2500 drafter_draft=2 head_context_mb=40.00 drafter_context_mb=17.25 "
            "device_pool_residue_mb=300.12 device_failed_width=4096 drafter_pass_device_s=0.001500 "
            "drafter_pass_device_draft=5 drafter_pass_host_s=0.020000 drafter_pass_host_draft=4 "
            "head_graph_s=0.000500 head_round_s=0.010600 "
            "decode_compute_s=0.050000 decode_threads=0 decode_hit=0.5000 decode_cache_mib=0.0 "
            "decode_gpu_layers=0 decode_device_cache_mb=0 mix_requests=2 mix_gen_tokens=10.000 "
            "mix_wide_prompt_tokens=0.000 host_prefill_tps=99.000 "
            "unviable=device_cache:1,shared_device:1,no_spec:2 shared_device_unviable_free_mib=7941 "
            "prefill=NPU0:kept,GPU0:unconfirmed-2,GPU1:refused,GPU2:unconfirmed "
            "device_answer=MTL0:confirmed,GPU1:differs\n"
            "hardware=hw2 engine=0.0.1 threads=0 threads_gain=0.0000 overlap=-1 overlap_incumbent=-1 "
            "overlap_gain=0.0000 rounds=0 width_narrow=0 usage_gen_tokens=0.000 "
            "usage_long_prompt_tokens=0.000 usage_requests=0 width_held=-1 decode_compute_s=0.000000 "
            "decode_threads=0 decode_hit=-1.0000 decode_cache_mib=0.0 decode_gpu_layers=0 "
            "decode_device_cache_mb=0 mix_requests=0 mix_gen_tokens=0.000 mix_wide_prompt_tokens=0.000 "
            "host_prefill_tps=0.000\n";
        if (merged != want_merged) std::printf("%s", merged.c_str());
        check(merged == want_merged, "record text: a merge keeps what the later record does not carry");
    }

    if (failures) {
        std::printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("\nall knob-trial checks passed\n");
    return 0;
}
