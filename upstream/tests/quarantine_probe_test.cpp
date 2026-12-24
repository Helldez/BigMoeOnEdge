// Stage 2E: the storage probe (probe_storage, run by probe_and_plan before any Session) opens
// real FileReaders. This proves they go through the process-wide quarantine owner instead of an
// independent budget: with a budget too small for the probe's four lanes the runtime counts the
// refusals, and with a fitting budget the accounting is empty again afterwards.
//
// No kernel claim: the probe reads a scratch file, and the quarantine interaction checked here is
// the reservation/release bookkeeping.
#include "bmoe/probe.h"
#include "async_io.h"
#include "quarantine_runtime.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

int main() {
    const std::string path = "quarantine_probe_scratch.bin";
    const uint64_t size = 8ull << 20;
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = (unsigned char) ((i * 131u + 7u) & 0xffu);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 1;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }

    QuarantineRuntime::reset_process_for_test();
    std::string err;
    // Without a ring backend nothing is ever reserved, so the probe is not consultable there.
    const bool can_lease = async_io_ring_mapping_bound() > 0;

    // 1: a budget that cannot cover the probe's four lanes is consulted, and its refusal counted.
    {
        check(QuarantineRuntime::configure(Limits{1u << 20, 1, 1, 1}, err), "1: a one-entry process budget");
        HardwareProfile hw;
        probe_storage(hw, path.c_str(), 512u << 10);
        auto rt = QuarantineRuntime::process();
        const QuarantineStats s = rt ? rt->stats() : QuarantineStats{};
        if (can_lease) {
            check(rt != nullptr && s.rejections >= 1, "1: the probe's reader asked the process budget");
        } else {
            std::printf("[SKIP] 1: this backend has no ring, there is nothing to reserve\n");
        }
        check(s.budget.total_bytes == 0 && s.budget.active == 0, "1: and left nothing accounted");
        check(s.actual_mapping_bytes == 0, "1: and no mapping is left admitted");
    }

    // 2: a fitting budget admits the probe's lanes and is empty again at the end.
    {
        QuarantineRuntime::reset_process_for_test();
        check(QuarantineRuntime::configure(Limits{32u << 20, 8, 8, 8}, err), "2: a fitting process budget");
        HardwareProfile hw;
        probe_storage(hw, path.c_str(), 512u << 10);
        auto rt = QuarantineRuntime::process();
        const QuarantineStats s = rt ? rt->stats() : QuarantineStats{};
        if (can_lease) {
            check(rt != nullptr && s.rejections == 0, "2: nothing was refused");
        } else {
            std::printf("[SKIP] 2: this backend has no ring\n");
        }
        check(s.budget.total_bytes == 0 && s.budget.active == 0 && s.budget.reserved == 0,
              "2: every probe lease is released");
        check(s.actual_mapping_bytes == 0, "2: every probe ring mapping is withdrawn");
        check(rt && rt->check_invariants(), "2: invariants hold");
    }

    QuarantineRuntime::reset_process_for_test();
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
