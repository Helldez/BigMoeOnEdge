// Serialization regression for the CSV `# summary` trailer (core/src/metrics/csv_metrics_sink.cpp).
//
// The trailer is what scripts/bench-report.sh and the phone app read back, and its prefill keys
// must carry the same raw values BMOE_DONE prints — same names, same units, no normalization.
// This drives the sink directly with a filled RunSummary and asserts the emitted tokens, so a
// renamed key, a dropped field or a unit change fails here instead of in someone's analysis
// script.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "bmoe/metrics.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <memory>
#include <string>

using namespace bmoe;

static int failures = 0;

// The trailer is whitespace-separated key=value tokens; asserting the exact token also pins the
// printf precision, which is part of the contract (values must round the way BMOE_DONE rounds).
static void expect_key(const std::string & line, const char * key, const char * wanted) {
    const std::string pat = std::string(key) + "=" + wanted;
    if (line.find(pat) != std::string::npos) {
        std::printf("[PASS] summary %s\n", key);
    } else {
        std::printf("[FAIL] summary %s\n  wanted token '%s' in:\n  %s\n", key, pat.c_str(), line.c_str());
        ++failures;
    }
}

static void expect(bool ok, const char * what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

// One decode row, with the accounting fields the engine would have written for it.
static TokenMetrics decode_row(double wall, double flash, double mgmt, double compute, bool overlap, double io = 0.0) {
    TokenMetrics m;
    m.wall_ms = wall;
    m.flash_wait_ms = flash;
    m.mgmt_ms = mgmt;
    m.compute_ms = compute;
    m.io_ms = io;
    m.overlap_actual = overlap;
    m.flash_wait_from_stall = overlap;
    m.accounting_issue = decode_row_issue(wall, flash, mgmt, compute);
    return m;
}

int main(int argc, char ** argv) {
    // ── decode accounting ────────────────────────────────────────────────────────────
    // The row is the unit: it either closes (wall = flash + mgmt + compute) or is excluded with a
    // reason, and every session mean is taken over the rows that closed - never a mix of the two.
    {
        // Test 1: overlap OFF, the blocking read time is the flash term.
        TokenMetrics m = decode_row(100.0, 40.0, 5.0, 55.0, false);
        expect(m.accounting_issue[0] == '\0' && !m.overlap_actual, "accounting: an OFF row closes");
        // Test 2: overlap ON, the stall union is the flash term.
        m = decode_row(100.0, 60.0, 5.0, 35.0, true);
        expect(m.accounting_issue[0] == '\0' && m.overlap_actual, "accounting: an ON row closes");
        // Test 3/4/5: the state kept is the sample's, not the request's, and each row keeps its own
        // when it changes mid-session (a mixed session).
        DecodeAccounting acc;
        acc.add(decode_row(100.0, 40.0, 5.0, 55.0, false));
        acc.add(decode_row(100.0, 60.0, 5.0, 35.0, true));
        expect(acc.rows == 2 && acc.overlap_off == 1 && acc.overlap_on == 1,
               "accounting: a mixed session keeps each row's actual state");
        expect(acc.mean_flash_ms() == 50.0, "accounting: the flash mean is over both rows' own terms");
        // Test 6: lane-busy I/O larger than wall is fine - io is not part of the identity.
        m = decode_row(100.0, 30.0, 5.0, 65.0, true, 250.0);
        expect(m.accounting_issue[0] == '\0', "accounting: lane-busy I/O larger than wall does not break the row");
        // Test 7: per-token arithmetic over a fan of rows.
        bool all_close = true;
        for (int i = 1; i < 100; ++i) {
            const double w = 1.0 + i, f = i * 0.1, mg = i * 0.01;
            all_close = all_close && decode_row_issue(w, f, mg, w - f - mg)[0] == '\0';
        }
        expect(all_close, "accounting: every constructed row closes");
        // Test 8: the session means close because all four come from the same sums.
        DecodeAccounting a2;
        a2.add(decode_row(100.0, 40.0, 5.0, 55.0, false));
        a2.add(decode_row(200.0, 90.0, 10.0, 100.0, true));
        a2.add(decode_row(300.0, 150.0, 15.0, 135.0, true));
        expect(std::abs(a2.mean_wall_ms() - (a2.mean_flash_ms() + a2.mean_mgmt_ms() + a2.mean_compute_ms())) < 1e-9,
               "accounting: mean wall is the sum of the three means");
        // Test 10: invalid rows are excluded, never repaired into a valid-looking one.
        DecodeAccounting bad;
        bad.add(decode_row(std::nan(""), 1.0, 1.0, 1.0, false));
        bad.add(decode_row(100.0, std::numeric_limits<double>::infinity(), 1.0, 1.0, false));
        bad.add(decode_row(100.0, -1.0, 1.0, 100.0, false));
        bad.add(decode_row(0.0, 0.0, 0.0, 0.0, false));
        bad.add(decode_row(100.0, 40.0, 5.0, 40.0, false));
        expect(bad.rows == 0 && bad.excluded == 5, "accounting: invalid rows are excluded, not repaired");
        expect(bad.mean_wall_ms() == 0.0, "accounting: no valid row means zero, not a division by zero");
        // Test 11: an empty session.
        DecodeAccounting empty;
        expect(empty.mean_wall_ms() == 0.0 && empty.mean_flash_ms() == 0.0 && empty.rows == 0,
               "accounting: an empty session has zero means");
    }

    // Next to the test binary's invocation, in the test working directory: parallel ctest runs
    // each get their own file and nothing is left behind.
    const std::string out = argc > 1 ? argv[1] : "csv-summary-test.csv";
    std::unique_ptr<IMetricsSink> sink = make_csv_metrics_sink(out);
    if (!sink) {
        std::printf("[FAIL] could not open %s for writing\n", out.c_str());
        return 1;
    }
    RunInfo r; // defaults: the preamble is not what this test is about
    sink->on_run_info(r);

    RunSummary s;                     // value-init: every other field zero, only the five under test are set
    s.prefill_cpu_seconds = 12.3456;  // %.3f -> 12.346
    s.prefill_read_mib = 4096.5;      // %.1f -> 4096.5
    s.prefill_io_seconds = 3.4567;    // %.3f -> 3.457
    s.prefill_stall_seconds = 2.7182; // %.3f -> 2.718
    s.prefill_mgmt_seconds = 1.4142;  // %.3f -> 1.414
    s.prefill_device_tokens = 1536;
    s.prefill_device_nodes = 4321;
    s.prefill_device_read_mib = 18432.04;     // %.1f -> 18432.0
    s.prefill_device_stall_seconds = 0.12345; // %.3f -> 0.123
    // The decode accounting the MoE means come from: counts, their wall and flash term.
    s.decode_rows = 109;
    s.decode_rows_excluded = 5;
    s.decode_overlap_on = 26;
    s.decode_overlap_off = 83;
    s.moe_mean_wall_s_per_token = 0.8096;   // %.3f -> 0.810
    s.moe_flash_wait_s_per_token = 0.3438;  // %.3f -> 0.344
    s.quarantine.enabled = true;
    s.quarantine.quarantined = 3;
    s.quarantine.stored = 2;
    s.quarantine.rejections = 7;
    sink->on_summary(s);
    sink.reset(); // the destructor closes and flushes the file

    std::ifstream in(out);
    std::string line, summary;
    while (std::getline(in, line))
        if (line.rfind("# summary", 0) == 0) summary = line;
    if (summary.empty()) {
        std::printf("[FAIL] no '# summary' line in %s\n", out.c_str());
        ++failures;
    } else {
        expect_key(summary, "prefill_cpu_s", "12.346");
        expect_key(summary, "prefill_read_mib", "4096.5");
        expect_key(summary, "prefill_io_s", "3.457");
        expect_key(summary, "prefill_stall_s", "2.718");
        expect_key(summary, "prefill_mgmt_s", "1.414");
        expect_key(summary, "prefill_dev_tokens", "1536");
        expect_key(summary, "prefill_dev_nodes", "4321");
        expect_key(summary, "prefill_dev_read_mib", "18432.0");
        expect_key(summary, "prefill_dev_stall_s", "0.123");
        expect_key(summary, "decode_rows", "109");
        expect_key(summary, "decode_rows_excluded", "5");
        expect_key(summary, "overlap_rows_on", "26");
        expect_key(summary, "overlap_rows_off", "83");
        expect_key(summary, "mean_wall_s/tok", "0.810");
        expect_key(summary, "flash_wait_s/tok", "0.344");
        expect_key(summary, "quarantine_enabled", "1");
        expect_key(summary, "quarantine_quarantined", "3");
        expect_key(summary, "quarantine_stored", "2");
        expect_key(summary, "quarantine_rejections", "7");
    }
    std::remove(out.c_str());
    return failures ? 1 : 0;
}
