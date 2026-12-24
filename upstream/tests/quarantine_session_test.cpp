// Stage 2F: model-backed qualification of the quarantine runtime through the real engine.
//
// Every case loads and generates with a real (tiny) MoE gguf through run()/Session::open, so the
// FileReaders are the ones ExpertStreamSource, DenseWeights, RowStream and the arena create - not
// a stand-alone FileReader. The assertions are the process-wide accounting: leases held while the
// run is alive, everything released after it closes, refusals counted, one owner across sessions.
//
// argv[1]: a single-file model. argv[2]: the first shard of a split model (optional; when absent
// the multi-shard exhaustion case is skipped).
#include "bmoe/config.h"
#include "bmoe/metrics.h"
#include "bmoe/probe.h"
#include "bmoe/runtime.h"
#include "bmoe/session.h"
#include "async_io.h"
#include "quarantine_runtime.h"

#include "ggml-backend.h"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }

// Captures what the engine sent the metrics sink: RunInfo is the backend actually chosen,
// RunSummary is what the CSV trailer would record.
struct Capture final : IMetricsSink {
    RunInfo info;
    bool got_info = false;
    RunSummary summary;
    bool got_summary = false;
    void on_run_info(const RunInfo & r) override {
        info = r;
        got_info = true;
    }
    void on_token(const TokenMetrics &) override {}
    void on_summary(const RunSummary & s) override {
        summary = s;
        got_summary = true;
    }
};

static RunConfig base(const std::string & model) {
    RunConfig c;
    c.model_path = model;
    c.prompt = "hello";
    c.n_predict = 4;
    c.moe.enabled = true; // streaming: ExpertStreamSource + the dense loader
    c.moe.o_direct = true;
    c.moe.io_threads = 4;
    c.moe.cache_mb = 0; // no cache: the readers still open
    return c;
}

static RunResult go(const RunConfig & c, Capture & cap) {
    RunOutputs out;
    out.sink = &cap;
    return run(c, out);
}

// Forwards to the capture and to the CSV sink, so one run feeds both the assertions and the file
// whose trailer is checked against the RunSummary.
struct Tee final : IMetricsSink {
    Capture * cap = nullptr;
    IMetricsSink * csv = nullptr;
    void on_run_info(const RunInfo & r) override {
        cap->on_run_info(r);
        if (csv) csv->on_run_info(r);
    }
    void on_token(const TokenMetrics & m) override {
        if (csv) csv->on_token(m);
    }
    void on_summary(const RunSummary & s) override {
        cap->on_summary(s);
        if (csv) csv->on_summary(s);
    }
};

static bool empty_now(const char * name) {
    auto rt = QuarantineRuntime::process();
    if (!rt) return true;
    const QuarantineStats s = rt->stats();
    const bool ok = s.budget.total_bytes == 0 && s.budget.active == 0 && s.budget.reserved == 0 &&
                    s.budget.quarantined == 0 && s.actual_mapping_bytes == 0 && rt->check_invariants();
    check(ok, std::string(name) + ": the process accounting is empty");
    return ok;
}

// A ring that counts its destruction, and an async reader that latches the terminal drain failure
// (the poison) on its first submission. Injected through Session's test-only open() overload, so
// the real model, the real ExpertStreamSource and the real FileReader run unchanged.
class PoisonRing final : public Ring {
public:
    ~PoisonRing() override { ++destroyed; }
    bool ready() const override { return true; }
    bool has_sqe() override { return true; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    void seen() override {}
    size_t mapping_bytes() const override { return 4096; }
    static std::atomic<int> destroyed;
};
std::atomic<int> PoisonRing::destroyed{0};

class PoisonAsync final : public AsyncIOReader {
public:
    PoisonAsync() : ring_(new PoisonRing()) {}
    bool available() const override { return true; }
    bool poisoned() const override { return poisoned_; }
    size_t ring_mapping_bytes() const override { return ring_ ? ring_->mapping_bytes() : 0; }
    std::unique_ptr<Ring> take_ring_for_quarantine() override {
        if (!poisoned_) return nullptr;
        return std::move(ring_);
    }
    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        ++submits;
        if (submits < poison_after) { // serve normally until the injection point
            for (int i = 0; i < n; ++i) done(i, pio::pread_at(fd, ops[i].buf, ops[i].len, ops[i].off));
            return true;
        }
        poisoned_ = true; // the drain could not prove the kernel was done
        return false;
    }
    PoisonRing * ring() const { return ring_.get(); }
    long long submits = 0;
    int poison_after = 1;

private:
    std::unique_ptr<PoisonRing> ring_;
    bool poisoned_ = false;
};

int main(int argc, char ** argv) {
    if (argc < 2) {
        std::printf("usage: %s MODEL [SPLIT_MODEL_FIRST_SHARD]\n", argv[0]);
        return 2;
    }
    const std::string model = argv[1];
    const std::string split_model = argc > 2 ? argv[2] : "";
    // Without a ring backend (POSIX-only build) no lane ever reserves, so the lease checks are
    // not applicable there; the model-backed runs themselves still are.
    const bool can_lease = async_io_ring_mapping_bound() > 0;

    // Devices, once: the arena needs a non-CPU backend, which this host may not have.
    bool non_cpu_device = false;
    std::string device_name;
    for (int i = 0; i < (int) ggml_backend_dev_count(); ++i) {
        ggml_backend_dev_t d = ggml_backend_dev_get((size_t) i);
        if (ggml_backend_dev_type(d) != GGML_BACKEND_DEVICE_TYPE_CPU) {
            non_cpu_device = true;
            device_name = ggml_backend_dev_name(d);
            break;
        }
    }
    std::printf("[INFO] non-CPU device: %s\n", non_cpu_device ? device_name.c_str() : "none");

    // 1: Quarantine Disabled (the default): no runtime, no counters.
    {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        const RunResult r = go(base(model), cap);
        check(r.ok, "1: the model loads and generates with quarantine disabled");
        check(QuarantineRuntime::process() == nullptr, "1: no runtime is created");
        check(cap.got_summary && !cap.summary.quarantine.enabled && cap.summary.quarantine.total_bytes == 0,
              "1: the summary says disabled, not exhausted");
    }

    // 2: Quarantine Enabled with a sufficient budget: leases held during the run, all released
    // after it, the real backend recorded, and the CSV trailer agreeing with the RunSummary.
    {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        RunConfig c = base(model);
        c.quarantine = {16u << 20, 64, 64, 64};
        const char * csv_path = "quarantine_session_metrics.csv";
        RunResult r;
        {
            auto csv = make_csv_metrics_sink(csv_path);
            Tee tee;
            tee.cap = &cap;
            tee.csv = csv.get();
            RunOutputs out;
            out.sink = &tee;
            r = run(c, out);
            csv.reset(); // flush and close before reading
        }
        check(r.ok, "2: the model loads and generates with a sufficient budget");
        check(cap.got_info && cap.info.moe_stream, "2: streaming ran");
        std::printf("[INFO] backend o_direct=%d io_threads=%d\n", (int) cap.info.o_direct, cap.info.io_threads);
        if (can_lease) {
            check(cap.got_summary && cap.summary.quarantine.enabled, "2: the summary says enabled");
            check(cap.summary.quarantine.active > 0, "2: lanes held active leases while the run was live");
            check(cap.summary.quarantine.rings > 0 && cap.summary.quarantine.fds > 0,
                  "2: rings and fds are accounted");
            check(cap.summary.quarantine.actual_mapping_bytes > 0, "2: the actual ring mapping is reported");
            check(cap.summary.quarantine.rejections == 0, "2: nothing was refused");
            check(cap.summary.quarantine.quarantined == 0, "2: nothing was quarantined");
            std::printf("[INFO] quarantine summary: active=%u rings=%u fds=%u stored=%u total_bytes=%llu "
                        "bounce=%llu mapped=%llu mapping=%llu\n",
                        cap.summary.quarantine.active, cap.summary.quarantine.rings, cap.summary.quarantine.fds,
                        cap.summary.quarantine.stored, (unsigned long long) cap.summary.quarantine.total_bytes,
                        (unsigned long long) cap.summary.quarantine.bounce_bytes,
                        (unsigned long long) cap.summary.quarantine.mapped_bytes,
                        (unsigned long long) cap.summary.quarantine.actual_mapping_bytes);
        } else {
            skip("2: no ring backend, there is nothing to reserve");
        }
        std::ifstream in(csv_path);
        std::string line, summary;
        while (std::getline(in, line))
            if (line.rfind("# summary", 0) == 0) summary = line;
        check(!summary.empty(), "2: the CSV trailer exists");
        check(summary.find("quarantine_enabled=1") != std::string::npos, "2: the CSV says enabled");
        check(summary.find("quarantine_active=" + std::to_string(r.summary.quarantine.active)) != std::string::npos,
              "2: the CSV's active count matches the RunSummary");
        check(summary.find("quarantine_rings=" + std::to_string(r.summary.quarantine.rings)) != std::string::npos,
              "2: the CSV's ring count matches the RunSummary");
        check(summary.find("quarantine_stored=" + std::to_string(r.summary.quarantine.stored)) != std::string::npos,
              "2: the CSV's stored count matches the RunSummary");
        std::remove(csv_path);
        empty_now("2");
    }

    // 3: Quarantine Enabled with an insufficient budget: the run still succeeds on the
    // synchronous fallback, and the refusals are counted instead of being silent.
    {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        RunConfig c = base(model);
        c.quarantine = {16u << 20, 64, 64, 1}; // one entry, below the four lanes
        const RunResult r = go(c, cap);
        check(r.ok, "3: the run succeeds with an insufficient budget (sync fallback)");
        if (can_lease) {
            check(cap.got_summary && cap.summary.quarantine.enabled, "3: the summary says enabled");
            check(cap.summary.quarantine.rejections > 0, "3: the refusals are visible");
        } else {
            skip("3: no ring backend");
        }
        empty_now("3");
    }

    // 4: Invalid configuration: entries above the registry capacity fail the run with a reason.
    {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        RunConfig c = base(model);
        c.quarantine = {16u << 20, 64, 64, 100000};
        const RunResult r = go(c, cap);
        check(!r.ok && r.error.find("quarantine") != std::string::npos,
              "4: the invalid configuration is refused with a reason");
        check(QuarantineRuntime::process() == nullptr, "4: no runtime is installed");
    }

    // 5: Budget exhaustion while several shard readers are created.
    if (split_model.empty()) {
        skip("5: no split model given");
    } else {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        RunConfig c = base(split_model);
        c.quarantine = {16u << 20, 64, 64, 4}; // exactly one shard's lanes
        const RunResult r = go(c, cap);
        check(r.ok, "5: the split model still runs");
        if (can_lease) check(cap.got_summary && cap.summary.quarantine.rejections >= 1,
                             "5: at least one later shard reader was refused");
        else skip("5: no ring backend");
        empty_now("5");
    }

    // 6: Two Sessions at once share one owner; closing both empties it.
    {
        QuarantineRuntime::reset_process_for_test();
        RunConfig c = base(model);
        c.quarantine = {16u << 20, 64, 64, 64};
        const SessionConfig sc = session_config_from(c);
        std::string err;
        std::unique_ptr<Session> s1 = Session::open(sc, err);
        check(s1 != nullptr, "6: the first session opens");
        auto rt1 = QuarantineRuntime::process();
        std::unique_ptr<Session> s2 = Session::open(sc, err);
        check(s2 != nullptr, "6: the second session opens");
        check(rt1 != nullptr && QuarantineRuntime::process() == rt1, "6: both sessions share the same owner");
        if (can_lease) check(rt1 && rt1->stats().budget.active > 0, "6: their readers hold leases on the one budget");
        else skip("6: no ring backend");
        s1.reset();
        s2.reset();
        empty_now("6");
        QuarantineRuntime::reset_process_for_test();
    }

    // 7: RowStream enabled: the policy runs and the quarantine accounting stays consistent.
    {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        RunConfig c = base(model);
        c.moe.row_stream = true;
        c.moe.row_stream_mb = 4;
        c.quarantine = {16u << 20, 64, 64, 64};
        const RunResult r = go(c, cap);
        check(r.ok, "7: the row-stream configuration runs");
        check(cap.summary.row_rows > 0 || cap.summary.row_table_mib > 0,
              "7: RowStream actually engaged on this model");
        if (!(cap.summary.row_rows > 0 || cap.summary.row_table_mib > 0))
            std::printf("[INFO] RowStream did not engage on this fixture (no row-gathered table)\n");
        empty_now("7");
    }

    // 8: DeviceArena: needs a non-CPU backend and the prefill device path.
    if (!non_cpu_device) {
        skip("8: DeviceArena is BLOCKED on this host: no non-CPU backend device");
    } else {
        QuarantineRuntime::reset_process_for_test();
        Capture cap;
        RunConfig c = base(model);
        c.prefill.device = device_name;
        c.quarantine = {16u << 20, 64, 64, 64};
        const RunResult r = go(c, cap);
        check(r.ok, "8: the prefill-device configuration runs");
        check(cap.summary.prefill_device_tokens > 0, "8: the device prefill actually ran");
        empty_now("8");
    }

    // 9: Poisoning through a real session, in a small matrix. A poisoned demand read must stop
    // the run with the stream error named - never an ok result on stale expert slots - and the
    // ring + bounce + lease are quarantined at close. Multi-lane poisoning is covered at the
    // FileReader level (quarantine_transfer F).
    if (!can_lease) {
        skip("9: no ring backend");
    } else {
        struct PoisonCase {
            const char * name;
            int poison_after;
            bool overlap;
            int io_threads;
        };
        const PoisonCase cases[] = {
            {"9a non-overlap io=1, poison on the first submit", 1, false, 1},
            {"9b non-overlap io=1, poison after 150 submits", 150, false, 1},
            {"9c overlap io=4, poison on the first submit", 1, true, 4},
            {"9d non-overlap io=2, poison on the first submit", 1, false, 2},
            {"9e non-overlap io=4, poison on the first submit", 1, false, 4},
            {"9f non-overlap io=8, poison on the first submit", 1, false, 8},
        };
        for (const PoisonCase & pc : cases) {
            const std::string name = pc.name;
            if (pc.overlap && !expert_ready_hook_available()) {
                skip(name + ": no expert-ready hook in this backend");
                continue;
            }
            QuarantineRuntime::reset_process_for_test();
            RunConfig c = base(model);
            c.moe.io_threads = pc.io_threads;
            c.moe.overlap = pc.overlap;
            c.quarantine = {16u << 20, 64, 64, 64};
            const SessionConfig sc = session_config_from(c);
            auto poison = std::unique_ptr<PoisonAsync>(new PoisonAsync());
            poison->poison_after = pc.poison_after;
            PoisonAsync * poison_raw = poison.get();
            PoisonRing * ring = poison->ring();
            std::string err;
            std::unique_ptr<Session> s = Session::open(sc, err, nullptr, nullptr, nullptr,
                                                      std::unique_ptr<AsyncIOReader>(std::move(poison)));
            check(s != nullptr, name + ": the session opens with the injected poison reader");
            if (!s) continue;
            const int destroyed_before = PoisonRing::destroyed.load();
            GenerateRequest req;
            req.prompt = "The quick brown fox jumps over the lazy dog, again and again and again.";
            req.n_predict = 8;
            req.clear_kv = true;
            const RunResult res = s->generate(req);
            if (poison_raw->submits == 0) {
                skip(name + ": the injected lane received no submit (seam reaches lane 0 only)");
                s.reset();
                QuarantineRuntime::reset_process_for_test();
                continue;
            }
            std::printf("[INFO] %s: ok=%d gen=%d err=\"%s\"\n", pc.name, (int) res.ok, res.summary.n_generated,
                        res.error.c_str());
            check(!res.ok, name + ": the generation does not report ok");
            check(res.error.find("expert stream I/O failed") != std::string::npos,
                  name + ": the stream error is named");
            if (pc.overlap)
                check(res.error.find("overlap") != std::string::npos, name + ": the overlap wording is kept");
            auto rt = QuarantineRuntime::process();
            check(rt && rt->stats().poisoned_lanes >= 1, name + ": a lane was poisoned");
            s.reset();
            check(rt && rt->stats().stored >= 1, name + ": the bundle is quarantined at close");
            check(rt && rt->stats().budget.quarantined >= 1, name + ": the lease stays quarantined");
            check(PoisonRing::destroyed.load() == destroyed_before, name + ": the ring is not destroyed");
            check(rt && rt->check_invariants(), name + ": invariants hold after the transfer");
            QuarantineRuntime::reset_process_for_test();
        }
    }

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
