// Stage 2D: QuarantineRuntime, the process owner. Limits validation, the process instance's
// configure/replace rules, shared lifetime and the counters a front-end observes. No FileReader
// and no kernel I/O here.
#include "quarantine_runtime.h"

#include "bmoe/params.h"
#include "bmoe/session.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

static Request one_request(uint64_t bounce = 4096, uint64_t mapping = 4096) {
    Request r;
    r.bounce_bytes = bounce;
    r.ring_mapping_bytes = mapping;
    r.rings = 1;
    r.fds = 1;
    return r;
}

int main() {
    // 1: invalid limits are detected, never clamped.
    {
        auto rt = QuarantineRuntime::create(Limits{1u << 20, 1, 1, (uint32_t) kQuarantineCapacity + 1});
        check(!rt->limits_valid(), "1: max_entries above the registry capacity is invalid");
        Request req = one_request();
        Lease l;
        check(!rt->hooks()->reserve(&req, 1, &l) && !l.valid(), "1: an invalid budget admits nothing");
        check(!rt->check_invariants(), "1: the invariant check rejects invalid limits");
    }

    // 2: zero limits are valid but admit nothing (the documented meaning).
    {
        auto rt = QuarantineRuntime::create(Limits{});
        check(rt->limits_valid(), "2: all-zero limits are structurally valid");
        check(rt->check_invariants(), "2: and the empty accounting is consistent");
        Request req = one_request();
        Lease l;
        check(!rt->hooks()->reserve(&req, 1, &l) && !l.valid(), "2: but nothing can be granted");
    }

    // 3: a reservation walks the lease states and the counters follow.
    {
        auto rt = QuarantineRuntime::create(Limits{1u << 20, 4, 4, 4});
        Request req = one_request();
        Lease l;
        check(rt->hooks()->reserve(&req, 1, &l) && l.state() == State::Reserved, "3: reserved");
        check(rt->stats().budget.reserved == 1, "3: the counter says reserved");
        check(l.activate() && rt->stats().budget.active == 1, "3: active");
        check(l.quarantine() && rt->stats().budget.quarantined == 1, "3: quarantined keeps the counters");
        check(rt->check_invariants(), "3: invariants hold");
    }

    // 4-9: the process instance: created once, same limits share it, different limits only
    // replace an empty one, all-zero disables an empty one.
    {
        QuarantineRuntime::reset_process_for_test();
        const Limits a{1u << 20, 4, 4, 4};
        const Limits b{2u << 20, 4, 4, 4};
        check(QuarantineRuntime::process() == nullptr, "4: no process runtime by default (disabled)");
        std::string err;
        check(QuarantineRuntime::configure(a, err), "5: configure creates it");
        auto p1 = QuarantineRuntime::process();
        check(p1 != nullptr && p1->limits().max_bytes == a.max_bytes, "5: process() returns it");
        check(QuarantineRuntime::configure(a, err) && QuarantineRuntime::process() == p1,
              "6: the same limits keep the same owner");
        check(QuarantineRuntime::configure(b, err), "7: different limits replace an empty runtime");
        auto p2 = QuarantineRuntime::process();
        check(p2 != nullptr && p2 != p1 && p2->limits().max_bytes == b.max_bytes, "7: the new owner is installed");
        Lease held;
        Request req = one_request();
        check(p2->hooks()->reserve(&req, 1, &held), "8: a reservation is held");
        err.clear();
        check(!QuarantineRuntime::configure(a, err) && !err.empty(), "8: limits cannot change while it holds resources");
        err.clear();
        check(!QuarantineRuntime::configure(Limits{}, err) && !err.empty(), "8: it cannot be disabled either");
        held = Lease(); // release the reservation
        check(QuarantineRuntime::configure(Limits{}, err), "9: all-zero disables an empty runtime");
        check(QuarantineRuntime::process() == nullptr, "9: the process owner is gone");
    }

    // 10: the counters FileReader feeds are visible.
    {
        auto rt = QuarantineRuntime::create(Limits{1u << 20, 4, 4, 4});
        rt->note_rejection();
        rt->note_rejection();
        rt->note_poisoned();
        rt->note_ring_admitted(8192);
        rt->note_ring_gone(4096);
        const QuarantineStats s = rt->stats();
        check(s.enabled && s.rejections == 2 && s.poisoned_lanes == 1 && s.actual_mapping_bytes == 4096,
              "10: rejections, poisoned lanes and actual mapping are reported");
    }

    // 11-12: concurrent reservations through the one process budget never overshoot.
    {
        QuarantineRuntime::reset_process_for_test();
        std::string err;
        check(QuarantineRuntime::configure(Limits{4 * 8192, 4, 4, 4}, err), "11: the process budget is 4 entries");
        auto rt = QuarantineRuntime::process();
        std::mutex held_mu;
        std::vector<Lease> held;
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t) {
            ts.emplace_back([&] {
                for (int i = 0; i < 50; ++i) {
                    Lease l;
                    Request req = one_request();
                    if (rt->hooks()->reserve(&req, 1, &l)) {
                        l.activate();
                        std::lock_guard<std::mutex> lk(held_mu);
                        held.push_back(std::move(l));
                    }
                }
            });
        }
        for (auto & t : ts) t.join();
        const Stats s = rt->stats().budget;
        check(held.size() == 4 && s.active == 4 && rt->check_invariants(),
              "12: exactly the process budget is granted under contention");
        held.clear();
        QuarantineRuntime::reset_process_for_test();
    }

    // 13: registry exhaustion refuses the batch, atomically.
    {
        auto rt = QuarantineRuntime::create(Limits{1u << 20, 4, 4, 2});
        Request req = one_request();
        Lease two[2];
        check(rt->hooks()->reserve(&req, 1, &two[0]) && rt->hooks()->reserve(&req, 1, &two[1]),
              "13: the registry fills");
        Lease extra;
        check(!rt->hooks()->reserve(&req, 1, &extra) && !extra.valid(), "13: the next one is refused");
        const Stats s = rt->stats().budget;
        check(s.total_bytes == 2 * 8192 && s.reserved == 2, "13: nothing moved on the refusal");
    }

    // 14-16: the session open path configures the process runtime from SessionConfig before load,
    // several sessions share it, and a changed configuration replaces an empty one.
    {
        QuarantineRuntime::reset_process_for_test();
        SessionConfig sc;
        sc.model_path = "definitely-not-a-model.gguf";
        sc.quarantine.max_bytes = 1u << 20;
        sc.quarantine.max_rings = 1;
        sc.quarantine.max_fds = 1;
        sc.quarantine.max_entries = 1;
        std::string err;
        auto s = Session::open(sc, err);
        check(s == nullptr, "14: a missing model fails the open");
        auto rt = QuarantineRuntime::process();
        check(rt != nullptr && rt->limits().max_bytes == sc.quarantine.max_bytes,
              "14: the session configured the process runtime before loading");

        auto again = Session::open(sc, err);
        check(again == nullptr && QuarantineRuntime::process() == rt,
              "15: a second session shares the same owner, not a new budget");

        SessionConfig other = sc;
        other.quarantine.max_bytes = 2u << 20;
        auto third = Session::open(other, err);
        check(third == nullptr && QuarantineRuntime::process() != rt &&
                  QuarantineRuntime::process()->limits().max_bytes == other.quarantine.max_bytes,
              "16: different limits replace an empty owner");

        QuarantineRuntime::reset_process_for_test();
    }

    // 17: the four settings are visible in the front-end parameter surfaces.
    {
        RunConfig def;
        const std::string table = params_json(def);
        const std::string values = config_json(def);
        for (const char * key : {"quarantine-max-mib", "quarantine-max-rings", "quarantine-max-fds",
                                 "quarantine-max-entries"}) {
            check(table.find(std::string("\"key\":\"") + key + "\"") != std::string::npos,
                  std::string("17: params_json exposes ") + key);
            check(values.find(std::string("\"") + key + "\"") != std::string::npos,
                  std::string("17: config_json exposes ") + key);
        }
        const ParamDesc * d = find_param("quarantine-max-entries");
        check(d != nullptr && d->flag == "--quarantine-max-entries", "17: the CLI flag is table-driven");
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
