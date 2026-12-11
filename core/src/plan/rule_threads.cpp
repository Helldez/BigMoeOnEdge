// Threads: the core classes are a fact; the counts are measured, swept or derived from them. See planner.cpp for how
// the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {
namespace {

// The rate the thread sweep measured at `n` threads, 0 when it did not ask that count.
double swept_rate(const HardwareProfile & hw, int n) {
    for (const HardwareProfile::ThreadRate & r : hw.thread_rates)
        if ((int) r.threads == n) return r.gibs;
    return 0.0;
}

// The thread counts a trial tries against the incumbent: where a barrier would start or stop
// waiting on a slower class (the running sums of the core classes), every core, and half of them
// where all are alike (a machine with two hardware threads a core reports both). The ones nearest
// the incumbent first, as many as the trial takes.
//
// Less a count the sweep already answered: one above the incumbent that the sweep measured short of
// the trial's margin over it (`min_win`). The sweep ran it with every core to itself; a decode runs
// it beside the expert reads, which take cores of their own, so more threads only meet more
// contention there, and a count that could not win alone cannot win under load. Measured on a
// phone: eight threads against four, every core, ran each decoded token about twenty times slower.
// A count below the incumbent stays: what the reads take from the cores is what the sweep cannot see,
// and leaving them cores is what such a count tries. `skipped` gets the counts left out.
std::vector<int>
thread_candidates(const HardwareProfile & hw, int incumbent, double min_win, std::vector<int> & skipped) {
    std::vector<int> pool;
    uint32_t sum = 0;
    for (uint32_t k : hw.core_classes) {
        sum += k;
        pool.push_back((int) sum);
    }
    if (hw.n_cores) pool.push_back((int) hw.n_cores);
    // On cores that are alike, one thread per physical core: the count the topology gives, and where the
    // probe could not read it, half the CPUs, the two-way multithreading most such machines have, as a
    // count the trial times rather than one the plan trusts.
    if (hw.core_classes.size() <= 1 && hw.n_cores >= 2) {
        if (hw.threads_per_core > 1)
            pool.push_back((int) (hw.n_cores / hw.threads_per_core));
        else if (hw.threads_per_core == 0)
            pool.push_back((int) hw.n_cores / 2);
    }
    std::sort(pool.begin(), pool.end());
    pool.erase(std::unique(pool.begin(), pool.end()), pool.end());
    pool.erase(std::remove_if(pool.begin(), pool.end(),
                              [&](int n) {
                                  // A class sum past the cores this process may use is a count the
                                  // quota or the affinity mask would only time-slice.
                                  return n < 1 || n > RunConfig::threads_max || n == incumbent ||
                                         (hw.n_cores > 0 && n > (int) hw.n_cores);
                              }),
               pool.end());
    const double at_incumbent = swept_rate(hw, incumbent);
    pool.erase(std::remove_if(pool.begin(), pool.end(),
                              [&](int n) {
                                  const double rate = swept_rate(hw, n);
                                  const bool answered = n > incumbent && at_incumbent > 0.0 && rate > 0.0 &&
                                                        rate < at_incumbent * (1.0 + min_win);
                                  if (answered) skipped.push_back(n);
                                  return answered;
                              }),
               pool.end());
    std::stable_sort(pool.begin(), pool.end(),
                     [&](int a, int b) { return std::abs(a - incumbent) < std::abs(b - incumbent); });
    if ((int) pool.size() > KnobTrialConfig::threads_max_candidates)
        pool.resize((size_t) KnobTrialConfig::threads_max_candidates);
    return pool;
}

std::string thread_list(const std::vector<int> & v, const char * last_sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i)
        out += (i == 0 ? "" : i + 1 == v.size() ? last_sep : ", ") + std::to_string(v[i]);
    return out;
}

// A count an earlier load measured on this model. Prefill is a different load, compute-bound where
// a streamed decode is not, and was not part of the measurement: it keeps the count it would have had.
void apply_measured_threads(Planning & s, int would_have) {
    RunConfig & c = s.p.config;
    const MeasuredKnobs & mk = s.model.knobs;
    c.n_threads = mk.threads;
    std::string prefill;
    if (c.n_threads_batch == 0 && would_have != mk.threads && !s.req.is_pinned("threads-batch")) {
        c.n_threads_batch = would_have;
        prefill = "; prefill keeps " + u64s((uint64_t) would_have) + ", which the trial did not measure";
    }
    std::vector<int> others;
    for (int n : mk.threads_tried)
        if (n != mk.threads) others.push_back(n);
    // A record that names no incumbent tried (an older or hand-written one) has no other count to have
    // been beaten by: the count held.
    const bool held = mk.threads_tried.empty() || mk.threads_tried.front() == mk.threads;
    const std::string n = u64s((uint64_t) mk.threads);
    s.note("threads", n, Source::Measured,
           n + " threads: measured on this model, the fastest decode " +
               (others.empty() ? std::string("here.") : "against " + thread_list(others, " and ") + "."),
           "measured on this model: an earlier load's first answer decoded in alternating windows with " +
               thread_list(mk.threads_tried, " and ") + " threads, " + u64s((uint64_t) std::max(0, mk.rounds)) +
               " rounds each between two of the incumbent's; " +
               (held ? "the best other count was " + gain_pct(mk.threads_gain) + ", inside the " + margin_pct(s) +
                           " margin, so " + n + " held"
                     : n + " was " + gain_pct(mk.threads_gain) + " against " +
                           u64s((uint64_t) mk.threads_tried.front()) + ", past the " + margin_pct(s) + " margin") +
               prefill);
}

// The trial of the count, armed when the front-end keeps its verdict and nothing measured it yet.
void arm_thread_trial(Planning & s) {
    RunConfig & c = s.p.config;
    // dt:plan.threads.trial
    if (!s.req.measure_knobs || s.req.is_pinned("trial-threads") || !c.trial.threads.empty()) return;
    std::vector<int> skipped;
    const std::vector<int> cand = thread_candidates(s.hw, c.n_threads, s.pol.min_backend_win, skipped);
    // What the sweep already answered, said in the note that follows or, with nothing left to try, alone.
    std::string answered;
    if (!skipped.empty())
        answered = "; " + thread_list(skipped, " and ") + (skipped.size() == 1 ? " is" : " are") +
                   " not tried: the sweep measured " + (skipped.size() == 1 ? "it" : "them") + " short of " +
                   margin_pct(s) + " over " + u64s((uint64_t) c.n_threads) +
                   " with every core to itself, and a decode's expert reads only take cores away";
    if (cand.empty()) {
        if (!skipped.empty())
            s.note("trial-threads", "none", Source::Measured,
                   "The first answer measures no other thread count: the sweep already answered.",
                   "the counts a trial would try against " + u64s((uint64_t) c.n_threads) + " are answered" + answered);
        return;
    }
    c.trial.threads = cand;
    std::string value;
    for (size_t i = 0; i < cand.size(); ++i)
        value += (i ? "," : "") + std::to_string(cand[i]);
    s.note("trial-threads", value, Source::Policy,
           "The first answer measures " + thread_list(cand, " and ") + " threads against " +
               u64s((uint64_t) c.n_threads) + ".",
           "the thread count changes no output and which one decodes fastest is this machine's answer, not a "
           "rule's: once the cache has settled the first real request alternates decode windows between " +
               u64s((uint64_t) c.n_threads) + " and " + thread_list(cand, " and ") +
               " (where a slower class of core starts, every core, or half of them where all are alike), and "
               "switches only to a count " +
               margin_pct(s) + " faster in the median of its rounds; the next load starts from the verdict" + answered);
}

void choose_threads_unmeasured(Planning & s) {
    const HardwareProfile & hw = s.hw;
    RunConfig & c = s.p.config;
    if (hw.best_threads > 0) {
        c.n_threads = (int) hw.best_threads;
        s.note("threads", u64s(hw.best_threads), Source::Measured,
               u64s(hw.best_threads) + " threads: the fastest count measured on this model's format.",
               "swept over the thread counts this machine has, on a matmul in this model's own quantized format, "
               "which is the material that matters: a sweep in F32 can pick a count the quantized kernels are "
               "much slower at");
    } else if (hw.core_classes.size() > 1) {
        std::string shape;
        for (size_t k = 0; k < hw.core_classes.size(); ++k)
            shape += (k ? " + " : "") + u64s(hw.core_classes[k]);
        s.note("threads", u64s((uint64_t) c.n_threads), Source::Unprobed,
               "The default thread count: the cores differ, and no sweep has measured them.",
               "this machine's cores are not alike (" + shape +
                   " by reported maximum frequency), which is measured - but the rule that turned that "
                   "into a count was refuted on a machine of exactly this shape, so the default stands "
                   "until a thread sweep says otherwise");
    } else if (hw.core_classes.size() == 1) {
        s.note("threads", u64s((uint64_t) c.n_threads), Source::Derived,
               "The default thread count: every core is alike, nothing to tune.",
               "every core here is alike, so there is no slower class to spill onto and the count is not "
               "the planner's to improve");
    } else {
        s.note("threads", u64s((uint64_t) c.n_threads), Source::Unprobed,
               "The default thread count: the kinds of core here are unknown.",
               "this machine does not report per-core maximum frequencies, so its core classes are unknown");
    }
}

} // namespace

// ── threads: the classes are a fact, the rule that read them was wrong ─────────
// The rule here used to set the count to the fast class, reasoning that every thread meets the same
// barrier so a thread on a slower core sets the pace rather than adding to it. Sound, and refuted by
// the first heterogeneous machine it met: a phone with two prime cores and six others got two
// threads instead of four, and decode compute went from 0.127 to 0.195 s/token - 4.24 tok/s down to
// 2.68. Losing half the threads costs more than the barrier's imbalance does, and nothing here knows
// where that trade turns over.
//
// So the classes stay as a measured fact, printed because they are worth knowing, and the knob keeps
// its default. Deriving a count from them would need a thread sweep on the machine itself, which is
// a probe this does not have. The same applies to prefill: it is compute-bound and plausibly wants
// every core, and "plausibly" is exactly what this planner does not ship.
void choose_threads(Planning & s) {
    const HardwareProfile & hw = s.hw;
    RunConfig & c = s.p.config;
    if (s.req.is_pinned("threads")) return;
    // dt:plan.threads
    if (s.model.knobs.threads > 0) {
        apply_measured_threads(s, hw.best_threads > 0 ? (int) hw.best_threads : c.n_threads);
        return;
    }
    choose_threads_unmeasured(s);
    arm_thread_trial(s);
}
} // namespace plan_rules

} // namespace bmoe
