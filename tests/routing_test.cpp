// Unit tests for the routing trace the planner reads (core/src/plan/routing.cpp).
//
// The replay is the planner's hit rate, so it has to be the engine's: it is checked to the third
// decimal against scripts/route-replay.py's LRU row on the three phone traces archived in
// docs/bench-data/2026-07-15-route-trace, whose cumulative figures at the run's own budget are the
// hit rates those runs recorded (74.9, 76.8 and 32.4%). The expected values below are the script's
// output (`--policies lru --budgets 500,1000,2000,3000,4000 --csv`), not this file's.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG.

#include "bmoe/routing.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace bmoe;

static int failures = 0;

static void check(bool cond, const std::string & name, const std::string & detail = "") {
    if (cond) {
        std::printf("[PASS] %s\n", name.c_str());
    } else {
        std::printf("[FAIL] %s%s%s\n", name.c_str(), detail.empty() ? "" : " - ", detail.c_str());
        ++failures;
    }
}

static std::string slurp(const std::string & path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

static const double MiB = 1024.0 * 1024.0;

struct Expected {
    double budget_mib, hit_pct_cum, hit_pct_decode, read_mib;
};

static void replay_matches_script(const char * tag,
                                  const std::vector<Expected> & rows,
                                  double run_budget_mib,
                                  double recorded_pct) {
    const std::string path = std::string(BMOE_ROUTE_TRACE_DIR) + "/" + tag + ".route.csv";
    RoutingTrace t;
    std::string err;
    const bool ok = parse_routing_trace(slurp(path), t, err);
    check(ok, std::string(tag) + ": the archived --route-trace parses", err);
    if (!ok) return;
    for (const Expected & e : rows) {
        const ReplayCounts r = replay_lru(t, (uint64_t) (e.budget_mib * MiB));
        char got[160];
        std::snprintf(got, sizeof(got), "%.3f / %.3f / %.1f against %.3f / %.3f / %.1f", 100.0 * r.hit(),
                      100.0 * r.decode_hit(), r.read_bytes / MiB, e.hit_pct_cum, e.hit_pct_decode, e.read_mib);
        check(std::fabs(100.0 * r.hit() - e.hit_pct_cum) < 0.0005 &&
                  std::fabs(100.0 * r.decode_hit() - e.hit_pct_decode) < 0.0005 &&
                  std::fabs(r.read_bytes / MiB - e.read_mib) < 0.05,
              std::string(tag) + ": LRU replay at " + std::to_string((int) e.budget_mib) +
                  " MiB matches route-replay.py",
              got);
    }
    const ReplayCounts run = replay_lru(t, (uint64_t) (run_budget_mib * MiB));
    char got[64];
    std::snprintf(got, sizeof(got), "%.1f%%", 100.0 * run.hit());
    check(std::fabs(std::round(1000.0 * run.hit()) / 10.0 - recorded_pct) < 1e-9,
          std::string(tag) + ": the replay reproduces the hit rate the run recorded", got);

    // The curve: from nothing to the whole set, non-decreasing, and at the run's budget where the
    // replay put it (interpolation between two points never leaves the two points' range).
    const HitCurve c = hit_curve(t, k_hit_curve_points, 0);
    bool mono = c.measured && c.points.size() == k_hit_curve_points + 1 && c.points.front().cache_bytes == 0;
    for (size_t i = 1; i < c.points.size(); ++i)
        mono = mono && c.points[i].hit >= c.points[i - 1].hit && c.points[i].cache_bytes > c.points[i - 1].cache_bytes;
    check(mono, std::string(tag) + ": the curve is non-decreasing from 0 to the whole set");
    check(c.points.back().cache_bytes == t.expert_set_bytes(), std::string(tag) + ": the curve ends at the expert set");
    bool share_mono = true;
    double last = -1.0;
    for (uint64_t b = 0; b <= t.expert_set_bytes() + (64ull << 20); b += 37ull << 20) {
        const double h = c.hit_share(b);
        share_mono = share_mono && h >= last && h >= 0.0 && h <= 1.0;
        last = h;
    }
    check(share_mono, std::string(tag) + ": hit_share is monotone in [0, 1] at any size");

    // The decayed-frequency replay (the engine's default eviction): where LRU's first row hits
    // nothing (a budget under one token's experts), it hits; at every budget it reads no more than
    // the miss count allows; and with a half-life of 0 it is the LRU replay exactly.
    const ReplayCounts lru0 = replay_cache(t, (uint64_t) (rows.front().budget_mib * MiB), 0);
    const ReplayCounts lru1 = replay_lru(t, (uint64_t) (rows.front().budget_mib * MiB));
    check(lru0.hits == lru1.hits && lru0.read_bytes == lru1.read_bytes,
          std::string(tag) + ": replay_cache at half-life 0 is the LRU replay");
    if (rows.front().hit_pct_decode == 0.0) {
        const ReplayCounts f = replay_cache(t, (uint64_t) (rows.front().budget_mib * MiB), 8);
        char got[64];
        std::snprintf(got, sizeof(got), "%.2f%% decode hit", 100.0 * f.decode_hit());
        check(f.decode_hit() > 0.05,
              std::string(tag) + ": under one token cycle, decayed frequency hits where LRU does not", got);
    }
    const HitCurve fc = hit_curve(t, k_hit_curve_points, 8);
    bool fmono = fc.measured && fc.points.size() == k_hit_curve_points + 1;
    for (size_t i = 1; i < fc.points.size(); ++i)
        fmono = fmono && fc.points[i].hit >= fc.points[i - 1].hit;
    check(fmono, std::string(tag) + ": the decayed-frequency curve is non-decreasing");
    // Every point is the replay at its size, whether or not the curve replayed it: it stops at the
    // first size nothing was evicted at, and the sizes past it must be what a replay would have said.
    for (const int half_life : {0, 8}) {
        const HitCurve & curve = half_life ? fc : c;
        bool same = curve.points.size() == k_hit_curve_points + 1;
        double best = 0.0;
        uint32_t unbound = 0;
        for (uint32_t i = 1; same && i <= k_hit_curve_points; ++i) {
            const ReplayCounts r = replay_cache(t, curve.points[i].cache_bytes, half_life);
            best = std::max(best, r.decode_hit());
            unbound += r.evictions == 0;
            same = curve.points[i].hit == best;
        }
        check(same, std::string(tag) + ": every curve point is the replay at its size, half-life " +
                        std::to_string(half_life));
        check(unbound > 0 && replay_cache(t, 0, half_life).evictions > 0,
              std::string(tag) + ": the record leaves part of the set untouched, so some sizes never evict (" +
                  std::to_string(unbound) + " of " + std::to_string(k_hit_curve_points) + ")");
    }
}

int main() {
    replay_matches_script("qwen",
                          {{500, 0.000, 0.000, 107715.0},
                           {1000, 35.141, 37.679, 70208.5},
                           {2000, 52.740, 56.548, 51252.3},
                           {3000, 65.858, 70.614, 37007.0},
                           {4000, 74.880, 80.287, 27213.7}},
                          4000, 74.9);
    replay_matches_script("gemma",
                          {{500, 0.000, 0.000, 92362.0},
                           {1000, 33.819, 36.076, 61308.0},
                           {2000, 58.268, 62.157, 38651.3},
                           {3000, 68.525, 73.099, 29175.9},
                           {4000, 76.784, 81.910, 21539.7}},
                          4000, 76.8);
    replay_matches_script("gptoss",
                          {{500, 0.000, 0.000, 80368.4},
                           {1000, 12.769, 17.665, 70106.5},
                           {2000, 22.322, 30.881, 62428.9},
                           {3000, 32.408, 44.835, 54322.8},
                           {4000, 37.380, 51.714, 50326.4}},
                          3000, 32.4);

    // ── a small trace, by hand ──────────────────────────────────────────────────────────────
    // Two blocks of four experts, 10 bytes each. A prompt of two tokens, then three decoded ones.
    RoutingTrace t;
    t.n_layer = 2;
    t.n_expert = 4;
    t.n_expert_used = 2;
    t.expert_bytes = {10, 10};
    t.prefill_tokens = 2;
    t.decode_tokens = 3;
    t.batches = {
        {0, false, {0, 1, 1, 2}}, {1, false, {3, 0, 3, 1}}, // the prompt: one batch per block
        {0, true, {0, 1}},        {1, true, {3, 0}},        // token 1
        {0, true, {1, 2}},        {1, true, {3, 2}},        // token 2
        {0, true, {0, 1}},        {1, true, {3, 1}},        // token 3
    };

    // A repeat inside a batch is not a lookup: 3 + 3 prompt lookups, 12 decode ones.
    {
        const ReplayCounts all = replay_lru(t, 80);
        check(all.lookups == 18 && all.decode_lookups == 12, "a repeat in a batch promotes and is not looked up",
              std::to_string(all.lookups) + " / " + std::to_string(all.decode_lookups));
        // Everything fits: the 6 prompt experts and the one new expert (1:2) are the only misses.
        check(all.hits == 11 && all.decode_hits == 11 && all.read_bytes == 70,
              "a cache that holds the set misses each expert once",
              std::to_string(all.hits) + " hits, " + std::to_string(all.read_bytes) + " bytes");
        // A budget of nothing keeps only the batch's own entries until the next batch.
        const ReplayCounts none = replay_lru(t, 0);
        check(none.hits == 0, "a budget of nothing serves nothing", std::to_string(none.hits));
    }

    // The text form reads back as the same trace, and so replays the same.
    {
        RoutingTrace back;
        std::string err;
        const bool ok = parse_routing_trace(format_routing_trace(t), back, err);
        check(ok && back.batches.size() == t.batches.size() && back.decode_tokens == 3 && back.prefill_tokens == 2 &&
                  back.n_expert_used == 2 && back.expert_bytes == t.expert_bytes,
              "format -> parse round-trips", err);
        bool same = ok;
        for (size_t i = 0; same && i < t.batches.size(); ++i)
            same = back.batches[i].layer == t.batches[i].layer && back.batches[i].decode == t.batches[i].decode &&
                   back.batches[i].experts == t.batches[i].experts;
        check(same, "format -> parse keeps every batch as it was");
        for (uint64_t b : {0ull, 20ull, 30ull, 50ull, 80ull})
            check(replay_lru(back, b).hits == replay_lru(t, b).hits,
                  "a read-back trace replays the same at " + std::to_string((unsigned long long) b));
        RoutingTrace bad;
        check(!parse_routing_trace("hello\n", bad, err), "text that is not a trace is refused", err);
        check(!parse_routing_trace("# bmoe routing v1\n# n_layer=1 n_expert=4 n_expert_used=1\np 0 1\n", bad, err),
              "a layer without expert bytes is refused, never priced as free", err);
        // An id past the model's experts, in the route-trace CSV: the replay indexes its tables by
        // layer and id, so this used to write past them. The preamble may come after the rows.
        const std::string csv_head = "# route_trace v1\nturn,phase,step,layer,slot,expert,w,x,y\n";
        const std::string csv_tail = "# n_layer=1 n_expert=4 n_expert_used=1\n# layer=0 expert_bytes=10\n";
        check(parse_routing_trace(csv_head + "0,1,0,0,0,3,0,0,0\n" + csv_tail, bad, err) && bad.batches.size() == 1,
              "a route-trace CSV with its ids in range is read", err);
        check(!parse_routing_trace(csv_head + "0,1,0,0,0,300,0,0,0\n" + csv_tail, bad, err) &&
                  err.find("out of range") != std::string::npos,
              "a route-trace CSV row with an id past the experts is refused", err);
        check(!parse_routing_trace(csv_head + "0,1,0,0,0,4294967297,0,0,0\n" + csv_tail, bad, err),
              "a route-trace CSV row with an id past 32 bits is refused, not wrapped", err);
    }

    // attach_routing: a trace is this model's only if it matches the file and the run.
    {
        ModelProfile m;
        m.ok = true;
        m.is_moe = true;
        m.n_expert = 4;
        m.n_expert_used = 2;
        m.moe_layers = {0, 1};
        m.expert_bytes = 80;
        RoutingTrace longer = t;
        for (int i = 0; i < 40; ++i) {
            longer.batches.push_back({0, true, {0, 1}});
            longer.batches.push_back({1, true, {3, 0}});
        }
        longer.decode_tokens = 43;
        attach_routing(m, longer, 2, 0);
        check(m.hit_curve.measured && m.hit_curve.rejected.empty(), "a matching trace gives the model its curve",
              m.hit_curve.rejected);
        check(m.hit_curve.hit_share(80) > 0.9, "the whole set serves nearly every decode lookup");
        check(!m.hottest.empty() && m.hottest.cum_bytes.size() == m.hottest.keys->size(),
              "a matching trace gives the model its hottest experts too");
        attach_routing(m, longer, 1, 0);
        check(m.hottest.empty(), "a refused trace leaves no experts to warm with");
        check(!m.hit_curve.measured && !m.hit_curve.rejected.empty(), "another top-k is another routing: refused",
              m.hit_curve.rejected);
        attach_routing(m, t, 2, 0);
        check(!m.hit_curve.measured && !m.hit_curve.rejected.empty(), "a trace too short to be a curve is refused",
              m.hit_curve.rejected);
        ModelProfile other = m;
        other.expert_bytes = 160;
        attach_routing(other, longer, 2, 0);
        check(!other.hit_curve.measured, "another model's expert set is refused", other.hit_curve.rejected);
        other = m;
        other.moe_layers = {0, 1, 2};
        attach_routing(other, longer, 2, 0);
        check(!other.hit_curve.measured, "another model's blocks are refused", other.hit_curve.rejected);
        check(HitCurve{}.hit_share(1ull << 40) == 0.0, "an absent curve credits nothing by itself");
    }

    // The hottest experts: decoded batches counted, the prompt's left out, ties in layer then expert order;
    // their bytes summed in that order, and what a cache of a size holds of them.
    {
        RoutingTrace t;
        t.n_layer = 2;
        t.n_expert = 4;
        t.expert_bytes = {10, 30};
        t.batches = {{0, false, {0, 1, 2, 3}}, {0, true, {2, 3}}, {1, true, {1, 3}}, {0, true, {3}}};
        const ModelProfile::HotExperts hot = hottest_experts(t);
        const std::vector<uint32_t> want = {(0u << 16) | 3, (0u << 16) | 2, (1u << 16) | 1, (1u << 16) | 3};
        check(!hot.empty() && *hot.keys == want, "hottest experts: decoded counts first, then layer and expert order");
        check(hot.cum_bytes == std::vector<uint64_t>{10, 20, 50, 80}, "hottest experts: their bytes summed in order");
        size_t n = 0;
        check(hot.held_bytes(49, &n) == 20 && n == 2 && hot.held_bytes(80, &n) == 80 && n == 4 &&
                  hot.held_bytes(5, &n) == 0 && n == 0,
              "hottest experts: a cache holds the hottest whole experts its bytes take");
        t.batches.resize(1);
        check(hottest_experts(t).keys->size() == 4, "hottest experts: a prompt-only trace counts its prompt");
    }

    std::printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "OK", failures);
    // A trace replayed as verifies: every `width` decoded tokens become one step, per layer the union of
    // what they picked, the prompt's batches left as they were.
    {
        RoutingTrace t;
        t.n_layer = 2;
        t.n_expert = 8;
        t.n_expert_used = 2;
        t.expert_bytes = {100, 100};
        t.batches = {{0, false, {0, 1, 2}}, {1, false, {3, 4}}, // the prompt
                     {0, true, {0, 1}},     {1, true, {2, 3}},  // token 1
                     {0, true, {1, 5}},     {1, true, {3, 4}},  // token 2
                     {0, true, {6, 7}},     {1, true, {2, 3}}}; // token 3
        t.prefill_tokens = 4;
        t.decode_tokens = 3;
        uint64_t per_step = 0;
        const RoutingTrace v = verify_trace(t, 2, per_step);
        check(v.batches.size() == 6 && !v.batches[0].decode && v.batches[2].experts == std::vector<int32_t>{0, 1, 5} &&
                  v.batches[3].experts == std::vector<int32_t>{2, 3, 4} && v.decode_tokens == 2,
              "verify trace: two tokens are one step, per layer the union of their experts");
        check(per_step == (uint64_t) ((3 + 3 + 2 + 2) * 100 / 2),
              "verify trace: the bytes a step routes through, on average", std::to_string(per_step));
        uint64_t one = 0;
        const RoutingTrace same = verify_trace(t, 1, one);
        check(same.batches.size() == t.batches.size() && one == 400, "verify trace: a width of one is the trace itself",
              std::to_string(one));

        // The same three tokens as a load that drafts records them: two positions verified at once, then one.
        RoutingTrace drafted = t;
        drafted.batches = {t.batches[0], t.batches[1], {0, true, {0, 1, 1, 5}}, {1, true, {2, 3, 3, 4}},
                           t.batches[6], t.batches[7]};
        const auto same_batches = [](const RoutingTrace & a, const RoutingTrace & b) {
            if (a.batches.size() != b.batches.size()) return false;
            for (size_t i = 0; i < a.batches.size(); ++i)
                if (a.batches[i].layer != b.batches[i].layer || a.batches[i].decode != b.batches[i].decode ||
                    a.batches[i].experts != b.batches[i].experts)
                    return false;
            return true;
        };
        check(same_batches(per_token_trace(drafted), t),
              "per-token trace: a drafted load's steps are the tokens in them");
        check(same_batches(per_token_trace(t), t), "per-token trace: a plain load's trace is unchanged");
        RoutingTrace odd = t;
        odd.batches[2].experts = {0, 1, 5};
        check(same_batches(per_token_trace(odd), odd), "per-token trace: a batch of no whole number of picks stays");
    }

    return failures ? 1 : 0;
}
