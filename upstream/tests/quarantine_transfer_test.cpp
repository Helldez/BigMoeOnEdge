// Stage 2D: FileReader integration with the process-wide quarantine.
//
// Covers the chain: the atomic reservation at open (before any ring), the mapping check against
// that reservation, the release of every non-poisoned lease, the ring + bounce + lease transfer
// at close before the readers are destroyed, and the shared ownership that keeps the runtime
// alive after its creator is gone. The asynchronous reader is a deterministic fake behind
// BMOE_TEST_SEAMS; no kernel behaviour is claimed here.
#include "file_reader.h"
#include "async_io.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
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
static void skip(const char * what) { std::printf("[SKIP] %s\n", what); }

static unsigned char pattern(uint64_t i) {
    return (unsigned char) ((i * 131u + 7u) & 0xffu);
}

// A ring that counts its destruction: quarantine must keep this at zero.
class FakeRing final : public Ring {
public:
    explicit FakeRing(size_t mapping) : mapping_(mapping) {}
    ~FakeRing() override { ++destroyed; }
    bool ready() const override { return true; }
    bool has_sqe() override { return true; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    // A minimal CQ for the tracker prototype: the test pushes completions after the transfer.
    int peek(uint64_t & id, int & res) override {
        if (completions.empty()) return -EAGAIN;
        id = completions.front().first;
        res = completions.front().second;
        return 0;
    }
    void seen() override {
        if (!completions.empty()) completions.pop_front();
    }
    size_t mapping_bytes() const override { return mapping_; }

    static std::atomic<int> destroyed;
    size_t mapping_;
    std::deque<std::pair<uint64_t, int>> completions;
};
std::atomic<int> FakeRing::destroyed{0};

// The asynchronous reader FileReader sees. It serves reads synchronously from the real fd,
// and can fail a submission with the poison latch latched (the terminal-drain outcome).
class FakeAsync final : public AsyncIOReader {
public:
    FakeAsync() : ledger{next_ring_identity()} {}
    explicit FakeAsync(std::unique_ptr<FakeRing> ring) : ring_(std::move(ring)), ledger{next_ring_identity()} {}
    bool available() const override { return true; }
    bool poisoned() const override { return poisoned_; }
    size_t ring_mapping_bytes() const override { return ring_ ? ring_->mapping_bytes() : 0; }
    std::unique_ptr<Ring> take_ring_for_quarantine() override {
        if (!poisoned_) return nullptr;
        return std::move(ring_);
    }
    bool pending_snapshot(PendingLedger & out) const override {
        out = ledger;
        return true;
    }
    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        ++submits;
        last_buf = ops[0].buf;
        last_len = ops[0].len;
        // The same bookkeeping the real reader does: register before the SQE, accept after.
        ledger.begin_epoch();
        for (int i = 0; i < n; ++i) ledger.prepare((uint8_t) i);
        if (poison) {
            for (int i = 0; i < n; ++i) ledger.accepted((uint8_t) i); // the kernel took them, the drain failed
            poisoned_ = true;
            return false;
        }
        for (int i = 0; i < n; ++i) {
            ledger.accepted((uint8_t) i);
            const long long got = pio::pread_at(fd, ops[i].buf, ops[i].len, ops[i].off);
            ledger.on_cqe((uint64_t) i, (int32_t) got);
            done(i, got);
        }
        return true;
    }

    std::size_t outstanding() const { return ledger.outstanding(); }
    bool poison = false;
    bool poisoned_ = false;
    int submits = 0;
    void * last_buf = nullptr;
    size_t last_len = 0;

private:
    std::unique_ptr<FakeRing> ring_;
    PendingLedger ledger;
};

// The factory open() uses (FileReader::set_async_io_factory_for_test): one fake per lane, with
// the mapping the next case asked for.
static std::deque<size_t> g_mappings;
static std::vector<FakeRing *> g_rings;
static std::vector<FakeAsync *> g_fakes;
static int g_factory_calls = 0;

static std::unique_ptr<AsyncIOReader> test_factory() {
    ++g_factory_calls;
    size_t mapping = 4096;
    if (!g_mappings.empty()) {
        mapping = g_mappings.front();
        g_mappings.pop_front();
    }
    std::unique_ptr<FakeRing> ring(new FakeRing(mapping));
    g_rings.push_back(ring.get());
    FakeAsync * fake = new FakeAsync(std::move(ring));
    g_fakes.push_back(fake);
    return std::unique_ptr<AsyncIOReader>(fake);
}

static void reset_factory() {
    g_mappings.clear();
    g_rings.clear();
    g_fakes.clear();
    g_factory_calls = 0;
    FileReader::set_async_io_factory_for_test(&test_factory);
}

static constexpr size_t kMaxRead = 1u << 20;

int main() {
    const std::string path = "quarantine_transfer_scratch.bin";
    const uint64_t size = 8ull << 20;
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = pattern(i);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 1;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }
    // Capacity 256 in the runtime; these limits are wide enough for 8 lanes of
    // (bounce + ring bound). Synthetic test values, not production defaults.
    const Limits lim{8 * (2u << 20), 8, 8, 8};
    const bool can_lease = async_io_ring_mapping_bound() > 0;
    std::vector<unsigned char> buf(kMaxRead);

    // A: a healthy reader reserves, activates, and releases its lease; the ring is destroyed
    // normally because nothing was poisoned.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(lim);
        const int destroyed_before = FakeRing::destroyed.load();
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 1, true, kMaxRead), "A: opens");
        if (!r.direct()) {
            skip("A: O_DIRECT not in effect, the asynchronous path does not exist here");
            r.close();
        } else {
            if (can_lease) check(rt->stats().budget.active == 1, "A: one active lease while open");
            check(r.read(0, buf.data(), 0, buf.size()) >= (long long) buf.size(), "A: reads");
            bool bytes_ok = true;
            for (size_t i = 0; i < buf.size() && bytes_ok; ++i) bytes_ok = buf[i] == pattern(i);
            check(bytes_ok, "A: the bytes are exact");
            r.close();
            if (can_lease) {
                const Stats s = rt->stats().budget;
                check(s.total_bytes == 0 && s.active == 0 && s.quarantined == 0, "A: the lease is released");
                check(rt->stats().actual_mapping_bytes == 0, "A: the admitted mapping is withdrawn");
            }
            check(FakeRing::destroyed.load() == destroyed_before + 1, "A: a healthy ring is destroyed");
            check(rt->stats().stored == 0, "A: nothing is quarantined");
        }
    }

    // B: a poisoned lane hands ring + bounce + lease over at close, before the reader dies.
    // A late kernel write lands in the quarantined bounce, which is never freed or reused.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(lim);
        const int destroyed_before = FakeRing::destroyed.load();
        void * bounce = nullptr;
        FakeRing * ring = nullptr;
        {
            FileReader r;
            r.set_quarantine_runtime(rt);
            check(r.open(path, 1, true, kMaxRead), "B: opens");
            if (!r.direct()) {
                skip("B: O_DIRECT not in effect");
            } else {
                FakeAsync * fake = g_fakes.at(0);
                fake->poison = true;
                check(r.read(0, buf.data(), 0, buf.size()) < 0, "B: the poisoned read fails");
                check(r.read(0, buf.data(), 0, buf.size()) < 0, "B: the next read is refused");
                bounce = fake->last_buf;
                ring = g_rings.at(0);
                check(bounce != nullptr, "B: the bounce is known from the submitted op");
                std::memset(bounce, 0xEE, 4096); // the kernel writing after the drain gave up
                r.close();
                if (can_lease) {
                    check(rt->stats().stored == 1, "B: one bundle is adopted at close");
                    const auto e = rt->entry(0);
                    check(e.used && e.ring == ring && e.bounce == bounce,
                          "B: the ring and the bounce are the ones the lane owned");
                    check(e.ledger_outstanding >= 1 && !e.ledger_settled && e.ledger_ring_id != 0,
                          "B: the bundle keeps the ledger's outstanding requests and its ring identity");
                    check(e.lease_id != 0 && e.lease_generation != 0,
                          "B: the ledger is stamped with the lease id and generation");
                    check(e.lease_state == State::Quarantined, "B: the lease is quarantined, not released");
                    const Stats s = rt->stats().budget;
                    check(s.quarantined == 1 && s.total_bytes == e.bounce_bytes + async_io_ring_mapping_bound(),
                          "B: the budget keeps the quarantined counters");
                    check(rt->stats().poisoned_lanes == 1, "B: the poisoned lane is counted");
                } else {
                    // No ring means no lease: the fail-closed adoption retains the bundle instead.
                    check(rt->stats().stored == 0 && rt->stats().emergency >= 1,
                          "B: without a ring the bundle is retained in the emergency store");
                }
                check(FakeRing::destroyed.load() == destroyed_before, "B: the ring is not destroyed");
                check(((unsigned char *) bounce)[0] == 0xEE, "B: the late write is still in quarantined memory");
                r.close(); // second close: no double adopt
                if (can_lease) check(rt->stats().stored == 1, "B: a second close does not adopt again");
                else check(rt->stats().emergency == 1, "B: a second close does not retain again");
            }
        }
        if (can_lease) {
            check(rt->stats().stored == 1, "B: the quarantine survives the FileReader destruction");
            check(rt->stats().budget.quarantined == 1, "B: the accounting survives too");
        }

        // The tracker prototype runs on an explicitly leased bundle, so it covers the same path
        // on every backend. (In a build without a ring the FileReader's own poisoned bundle has
        // no lease: the fail-closed adoption retains it in the emergency store instead.)
        if (!can_lease)
            check(rt->stats().stored == 0 && rt->stats().emergency >= 1,
                  "B: without a ring the poisoned bundle is retained in the emergency store");
        {
            quarantine::Request req;
            req.bounce_bytes = 4096;
            req.ring_mapping_bytes = 4096;
            req.rings = 1;
            req.fds = 1;
            Lease l;
            check(rt->hooks()->reserve(&req, 1, &l), "B: a tracker lease is reserved");
            check(l.activate() && l.quarantine(), "B: the tracker lease is quarantined");
            FakeRing * fr = new FakeRing(4096);
            PendingLedger led;
            led.ring_id = next_ring_identity();
            led.lease_id = l.id();
            led.lease_generation = l.generation();
            led.begin_epoch();
            led.prepare(0);
            led.accepted(0);
            led.prepare(1);
            led.accepted(1);
            QuarantineBundle tb;
            tb.ring.reset(fr);
            tb.bounce = (void *) 0x1;
            tb.bounce_bytes = 1;
            tb.lease = std::move(l);
            tb.ledger = led;
            check(rt->hooks()->adopt(tb), "B: a bundle with a valid lease is adopted");
            const std::size_t slot = can_lease ? 1 : 0;
            fr->completions.push_back({PendingLedger::cancel_tag | 0, -114}); // -EALREADY
            TrackerTotals t = rt->track_all_once();
            check(t.cancels == 1 && t.originals == 0, "B: a cancel CQE is tracked as a cancel");
            check(rt->entry(slot).ledger_outstanding == 2, "B: the cancel did not complete the originals");
            fr->completions.push_back({0, 4096});
            fr->completions.push_back({1, 4096});
            t = rt->track_all_once();
            check(t.originals == 2 && rt->entry(slot).ledger_settled,
                  "B: the original CQEs settle the retained ledger");
            fr->completions.push_back({99, 0});
            t = rt->track_all_once();
            check(t.unknown == 1, "B: an unknown CQE is counted, never dropped silently");
        }
    }

    // C: no quarantine capacity means no ring is created; the synchronous path stays correct.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(Limits{0, 0, 0, 8});
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 2, true, kMaxRead), "C: opens without quarantine capacity");
        if (r.direct() && can_lease) check(g_factory_calls == 0, "C: no ring was created");
        else skip("C: no ring backend, the reservation is not consulted");
        check(r.read(1, buf.data(), 4096, buf.size()) >= (long long) buf.size(), "C: the synchronous read works");
        bool bytes_ok = true;
        for (size_t i = 0; i < buf.size() && bytes_ok; ++i) bytes_ok = buf[i] == pattern(4096 + i);
        check(bytes_ok, "C: the bytes are exact");
        r.close();
        check(rt->stats().budget.total_bytes == 0 && rt->stats().stored == 0, "C: nothing was charged");
        if (can_lease) check(rt->stats().rejections == 1, "C: the refusal is counted");
    }

    // D: a ring whose mapping exceeds the reservation is refused before any I/O; every ring of
    // the reader is torn down and every lease released (partial init rolls back completely).
    {
        reset_factory();
        g_mappings = {4096, 1u << 20}; // lane 0 fits, lane 1 does not
        auto rt = QuarantineRuntime::create(lim);
        const int destroyed_before = FakeRing::destroyed.load();
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 2, true, kMaxRead), "D: opens");
        if (!r.direct() || !can_lease) {
            skip("D: no ring-backed asynchronous path in this build");
            r.close();
        } else {
            check(g_factory_calls == 2, "D: both rings were created before the check");
            check(FakeRing::destroyed.load() == destroyed_before + 2, "D: both rings were torn down");
            const Stats s = rt->stats().budget;
            check(s.total_bytes == 0 && s.reserved == 0 && s.active == 0, "D: every lease was released");
            check(rt->stats().actual_mapping_bytes == 0, "D: no mapping is left admitted");
            check(r.read(1, buf.data(), 4096, buf.size()) >= (long long) buf.size(),
                  "D: the synchronous fallback reads");
            r.close();
            check(rt->stats().stored == 0, "D: nothing was quarantined");
        }
    }

    // E: the batch reservation is atomic across lanes: four lanes against two entries grant none.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(Limits{8 * (2u << 20), 8, 8, 2});
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 4, true, kMaxRead), "E: opens");
        if (r.direct() && can_lease) check(g_factory_calls == 0, "E: no ring was created when the batch is refused");
        else skip("E: no ring backend, the batch is not consulted");
        check(rt->stats().budget.total_bytes == 0, "E: no counter moved");
        check(r.read(3, buf.data(), 8192, buf.size()) >= (long long) buf.size(), "E: lane 3 still reads");
        r.close();
    }

    // F: two poisoned lanes of one reader share the runtime: two entries, one per lane.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 2, true, kMaxRead), "F: opens");
        if (!r.direct()) {
            skip("F: O_DIRECT not in effect");
        } else {
            g_fakes[0]->poison = true;
            g_fakes[1]->poison = true;
            check(r.read(0, buf.data(), 0, buf.size()) < 0 && r.read(1, buf.data(), 0, buf.size()) < 0,
                  "F: both lanes poison");
            r.close();
            if (can_lease) {
                check(rt->stats().stored == 2, "F: one entry per poisoned lane");
                check(rt->stats().budget.quarantined == 2, "F: two leases are quarantined");
                check(rt->stats().poisoned_lanes == 2, "F: two poisoned lanes are counted");
            } else {
                check(rt->stats().emergency == 2,
                      "F: without a ring both poisoned lanes are retained in the emergency store");
            }
        }
    }

    // G: shared ownership - the reader keeps the runtime alive after its creator is gone.
    {
        reset_factory();
        FileReader r;
        {
            auto rt = QuarantineRuntime::create(lim);
            r.set_quarantine_runtime(rt);
        } // the last external owner dies here; r still holds a reference
        check(r.open(path, 1, true, kMaxRead), "G: opens after the runtime's creator is gone");
        check(r.read(0, buf.data(), 0, buf.size()) >= (long long) buf.size(), "G: reads");
        r.close();
    }

    // H: a bounce may not grow past what a quarantine reservation covers. With the runtime the
    // oversized read is refused before any allocation; without it the historical growth stays.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 1, true, 64u << 10), "H: opens with a 64 KiB read window");
        if (!r.direct()) {
            skip("H: O_DIRECT not in effect");
        } else {
            check(r.read(0, buf.data(), 0, 32u << 10) >= (long long) (32u << 10), "H: a read inside the window works");
            check(r.read(0, buf.data(), 0, 256u << 10) < 0, "H: a read past the quarantined window is refused");
            check(r.read(0, buf.data(), 0, 32u << 10) >= (long long) (32u << 10), "H: the lane still works after");
        }
        r.close();

        FileReader plain;
        check(plain.open(path, 1, true, 64u << 10), "H: a reader without quarantine opens");
        if (plain.direct()) {
            check(plain.read(0, buf.data(), 0, 256u << 10) >= (long long) (256u << 10),
                  "H: without quarantine the bounce still grows");
        }
        plain.close();
    }

    // I: many FileReaders share one runtime under contention. The budget admits at most its
    // configured lanes; the rest fall back to the synchronous path and every read stays exact.
    {
        reset_factory();
        FileReader::set_async_io_factory_for_test(nullptr); // the real ring backend
        auto rt = QuarantineRuntime::create(Limits{8 * (2u << 20), 4, 4, 4});
        std::atomic<int> bad{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < 8; ++t) {
            ts.emplace_back([&, t] {
                FileReader r;
                r.set_quarantine_runtime(rt);
                if (!r.open(path, 1, true, kMaxRead)) {
                    ++bad;
                    return;
                }
                std::vector<unsigned char> local(64u << 10);
                const uint64_t off = (uint64_t) t * local.size();
                if (r.read(0, local.data(), off, local.size()) < 0) {
                    ++bad;
                    r.close();
                    return;
                }
                for (size_t i = 0; i < local.size(); ++i) {
                    if (local[i] != pattern(off + i)) {
                        ++bad;
                        break;
                    }
                }
                r.close();
            });
        }
        for (auto & t : ts) t.join();
        check(bad.load() == 0, "I: eight concurrent FileReaders read byte-exact");
        const QuarantineStats s = rt->stats();
        check(s.budget.active == 0 && s.budget.quarantined == 0 && s.budget.total_bytes == 0 && s.stored == 0,
              "I: every lease is released, nothing is left accounted");
        check(rt->check_invariants(), "I: invariants hold after the contention");
    }

    // J: a FileReader created the way every engine component creates one (no explicit runtime)
    // attaches the process-wide owner; the same owner is shared, not copied.
    {
        reset_factory();
        QuarantineRuntime::reset_process_for_test();
        std::string err;
        check(QuarantineRuntime::configure(lim, err), "J: the process owner is configured");
        auto rt = QuarantineRuntime::process();
        FileReader r;
        check(r.open(path, 1, true, kMaxRead), "J: opens without an explicit runtime");
        if (r.direct() && can_lease) {
            check(rt->stats().budget.active == 1, "J: the lane reserved on the process owner");
            check(r.read(0, buf.data(), 0, buf.size()) >= (long long) buf.size(), "J: reads");
            r.close();
            check(rt->stats().budget.total_bytes == 0, "J: the lease is released");
        } else {
            skip("J: no ring-backed asynchronous path in this build");
            r.close();
        }
        QuarantineRuntime::reset_process_for_test();
    }

    // K: the feature gate, enabled through the test seam, runs one tracking pass at close.
    {
        reset_factory();
        auto rt = QuarantineRuntime::create(lim);
        rt->set_tracker_enabled_for_test(true);
        FileReader r;
        r.set_quarantine_runtime(rt);
        check(r.open(path, 1, true, kMaxRead), "K: opens");
        if (!r.direct()) {
            skip("K: O_DIRECT not in effect");
        } else {
            g_fakes.at(0)->poison = true;
            check(r.read(0, buf.data(), 0, buf.size()) < 0, "K: the poisoned read fails");
            const std::size_t owed = g_fakes.at(0)->outstanding();
            for (uint64_t id = 0; id < owed; ++id)
                g_rings.at(0)->completions.push_back({id, 4096}); // the originals arrive while retained
            r.close();
            if (can_lease) check(rt->entry(0).ledger_settled, "K: with the gate on, close tracked the originals");
            else check(rt->stats().emergency == 1,
                      "K: without a ring the bundle is retained in the emergency store, which the tracker does not scan");
            if (can_lease) check(rt->entry(0).lease_state == State::Quarantined, "K: the lease is still quarantined");
        }
        rt->set_tracker_enabled_for_test(false);
    }

    FileReader::set_async_io_factory_for_test(nullptr);
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
