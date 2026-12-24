// The cache brake's policy, replayed on per-token compute traces measured on real machines.
//
// The traces are the `compute_ms` column of runs that were kept: a 12 GB phone whose system took the
// engine's memory back at the default budget and ended the run, the same phone at a small budget that
// ran clean, and a 16 GB desktop at the same small budget. What is checked is when the policy calls a
// stall. Whether a stall moves the budget is the residency sample's to say, which no trace can replay.

#include "../core/src/engine/cache_brake.h"

#include <cstdio>
#include <vector>

using bmoe::CacheBrake;

namespace {

int failures = 0;

void check(bool ok, const char * what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

// The 1-based index of the first token the policy calls a stall, or 0 for none.
int first_stall(const std::vector<double> & compute_ms) {
    CacheBrake b;
    for (size_t i = 0; i < compute_ms.size(); ++i)
        if (b.stalled(compute_ms[i] / 1000.0)) return (int) i + 1;
    return 0;
}

} // namespace

int main() {
    // Phone, default budget (4864 MiB held): its own compressed memory jumped at token 26, compute
    // collapsed from 28 on, and the system ended the run at 32. Token 17 was slow with nothing lost.
    const std::vector<double> phone_full = {78,  84,  106, 105, 122, 87,  84,   85,   84,  83,   84,
                                            83,  81,  96,  93,  91,  270, 164,  102,  84,  84,   101,
                                            141, 126, 200, 213, 109, 557, 1210, 3428, 990, 52194};
    // Phone, 814 MiB cache: 48 tokens, no kill.
    const std::vector<double> phone_small = {206, 165, 163, 140, 137, 134, 110, 100, 93,  93,  101, 99,
                                             105, 122, 88,  98,  99,  89,  118, 126, 108, 200, 92,  98,
                                             177, 108, 110, 164, 140, 125, 132, 118, 110, 105, 99,  101,
                                             96,  103, 108, 112, 99,  97,  101, 104, 98,  100, 103, 99};
    // Desktop, 814 MiB cache, steady.
    const std::vector<double> desktop = {160, 150, 140, 135, 120, 118, 125, 122, 119, 121, 117, 123, 120, 119,
                                         124, 118, 122, 121, 120, 125, 119, 118, 123, 122, 120, 121, 119, 124};

    const int s_full = first_stall(phone_full);
    check(s_full == 17, "the phone's slow token 17 is a stall: the residency sample is what tells it from memory");
    {
        CacheBrake b;
        int stalls = 0, first_after_17 = 0;
        for (size_t i = 0; i < phone_full.size(); ++i)
            if (b.stalled(phone_full[i] / 1000.0)) {
                ++stalls;
                if (i + 1 > 17 && !first_after_17) first_after_17 = (int) i + 1;
            }
        check(first_after_17 > 0 && first_after_17 <= 28,
              "the phone's collapse is called by token 28, before the tokens that took seconds");
        check(b.reference() > 0.07 && b.reference() < 0.12,
              "the reference stays at the phone's steady compute, not dragged up by the stalls");
        std::printf("       phone at the default budget: %d stall(s), the first after token 17 at %d\n", stalls,
                    first_after_17);
    }
    check(first_stall(desktop) == 0, "a steady desktop run never stalls, so it never pays for a sample");
    {
        CacheBrake b;
        int stalls = 0;
        for (double c : phone_small)
            stalls += b.stalled(c / 1000.0);
        std::printf("       phone at 814 MiB: %d stall(s)\n", stalls);
        check(stalls <= 2, "the phone's clean run calls at most a couple of stalls, each one only a sample");
    }

    check(CacheBrake::braked(2539u << 20, 581ull << 20) == (2539u << 20) / 2, "a brake halves the budget");
    check(CacheBrake::braked(1000u << 20, 581ull << 20) == (581ull << 20), "never under one token's cycle");
    check(CacheBrake::braked(581ull << 20, 581ull << 20) == (581ull << 20), "at the floor there is nothing left to give");

    {
        CacheBrake b;
        bool any = false;
        for (int i = 0; i < 7; ++i)
            any |= b.stalled(i == 6 ? 10.0 : 0.1);
        check(!any && b.reference() == 0.0, "nothing is a stall before the warm-up has set a reference");
    }

    // ── Test A: no pressure ───────────────────────────────────────────────────────
    {
        CacheBrake b;
        int stalls = 0;
        for (int i = 0; i < 64; ++i)
            stalls += b.stalled(0.100);
        check(stalls == 0, "A: a steady run never stalls");
        check(b.reference() > 0.099 && b.reference() < 0.101, "A: the reference is the steady compute");
    }
    {
        // Exactly 2x is the threshold: just under is no stall, at it is.
        CacheBrake b;
        for (int i = 0; i < 16; ++i)
            b.stalled(0.100);
        check(!b.stalled(0.199), "A: just under twice the reference is not a stall");
        check(b.stalled(0.200), "A: exactly twice the reference is a stall");
    }

    // ── Test B: transient pressure is one episode, not a cascade ─────────────────
    {
        CacheBrake b;
        for (int i = 0; i < 12; ++i)
            b.stalled(0.100);
        check(b.stalled(0.250), "B: one slow token is a stall");
        b.on_shrink(); // what the session does when the budget actually moved
        int after = 0;
        for (int i = 0; i < 12; ++i)
            after += b.stalled(0.100);
        check(after == 0, "B: after the brake and a cooldown, a recovered run stalls no more");
    }

    // ── Test C: the same pressure re-signalled does not compound ────────────────
    {
        CacheBrake b;
        for (int i = 0; i < 12; ++i)
            b.stalled(0.100);
        check(b.stalled(0.250), "C: the first signal stalls");
        b.on_shrink();
        int repeats = 0;
        for (int i = 0; i < 16; ++i)
            repeats += b.stalled(0.250); // the same slow compute, over and over
        check(repeats == 0, "C: the same signal repeated after a brake is not a second brake");
    }

    // ── Test D: a further real degradation is still caught ──────────────────────
    {
        CacheBrake b;
        for (int i = 0; i < 12; ++i)
            b.stalled(0.100);
        check(b.stalled(0.250), "D: the first signal stalls");
        b.on_shrink();
        int stalls = 0;
        for (int i = 0; i < 16; ++i)
            stalls += b.stalled(0.500); // worse than the old reference, now the new steady state
        check(stalls == 0, "D: a new steady state re-bases the reference instead of stalling forever");
        check(b.stalled(1.200), "D: a later 2x degradation of the new steady state still stalls");
    }

    // ── Test E: recovery, and the brake is not disabled ─────────────────────────
    {
        CacheBrake b;
        for (int i = 0; i < 12; ++i)
            b.stalled(0.100);
        b.on_shrink();
        check(b.reference() == 0.0, "E: a brake drops the old reference");
        for (int i = 0; i < 20; ++i)
            b.stalled(0.100);
        check(b.stalled(0.300), "E: after recovery a new spike still stalls (the brake is not disabled)");
    }

    // ── Policy replay: the session's confirmed brake path on a scripted trace ────────────────────
    // Mirrors Session::Impl::brake_cache (session.cpp): a stall is only a brake when the residency
    // sample also reports lost pages, and the budget then halves down to the floor.
    {
        struct Replay {
            CacheBrake brake;
            size_t budget = 7920ull << 20, floor = 581ull << 20;
            bool lost = false;       // scripted answer of cache_lost_frac()
            int samples = 0;         // times the residency sample was asked
            std::vector<size_t> path; // budget after each brake
            bool token(double compute_s) {
                if (!brake.stalled(compute_s)) return false;
                ++samples;
                if (!lost) return false;
                const size_t next = CacheBrake::braked(budget, floor);
                if (next >= budget) return false;
                budget = next;
                path.push_back(budget);
                brake.on_shrink();
                return true;
            }
        };
        Replay r;
        for (int i = 0; i < 12; ++i)
            r.token(0.100);
        // 1. A slow token with no lost pages is not a brake.
        check(!r.token(0.250) && r.samples == 1 && r.path.empty(),
              "replay: a slow token without lost pages does not brake");
        // 2. The same signal with lost pages: one brake, 7920 -> 3960, reference re-based.
        r.lost = true;
        check(r.token(0.250) && r.path.size() == 1 && r.path[0] == (3960ull << 20),
              "replay: one confirmed stall brakes once (7920 -> 3960)");
        check(r.brake.reference() == 0.0, "replay: the brake re-bases the reference");
        // 3-4. The old signal repeated: no brake during the cooldown, and the window re-fills
        //      with the new regime while it waits.
        int repeats = 0;
        for (int i = 0; i < 16; ++i)
            repeats += r.token(0.250);
        check(repeats == 0, "replay: the same old signal never brakes again");
        check(r.brake.reference() > 0.249 && r.brake.reference() < 0.251,
              "replay: the reference is rebuilt from the post-brake tokens");
        // 5. A real new degradation (2x the new reference) is still caught: 3960 -> 1980.
        check(r.token(0.600) && r.path.size() == 2 && r.path[1] == (1980ull << 20),
              "replay: a later 2x degradation is still caught (3960 -> 1980)");
        // 6-7. And it does not compound either.
        int again = 0;
        for (int i = 0; i < 8; ++i)
            again += r.token(0.600);
        check(again == 0, "replay: the new signal does not compound");
        // 8. At the floor there is nothing left to give.
        Replay at_floor;
        at_floor.budget = 600ull << 20;
        at_floor.floor = 581ull << 20;
        at_floor.lost = true;
        for (int i = 0; i < 12; ++i)
            at_floor.token(0.100);
        check(at_floor.token(0.250) && at_floor.path.size() == 1 && at_floor.path[0] == (581ull << 20),
              "replay: a brake stops at the token cycle");
        at_floor.brake.on_shrink();
        for (int i = 0; i < 20; ++i)
            at_floor.token(0.300);
        check(at_floor.path.size() == 1, "replay: at the floor no further brake is recorded");
    }

    return failures ? 1 : 0;
}
