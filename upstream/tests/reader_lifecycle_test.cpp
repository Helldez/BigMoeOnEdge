// FileReader lifecycle: close() against reads that are in flight, reads that arrive after close
// has begun, lane/fd bounds, and the retention of a poisoned lane's resources.
//
// EVERY check here is FakeRing evidence. The asynchronous reader and its ring are deterministic
// fakes behind BMOE_TEST_SEAMS, so a check says what FileReader did with the answers it was given -
// never what a real kernel does or guarantees. Ordering between threads is established with a
// latch pair (the fake signals when it is entered and waits until the test releases it); a bounded
// wait is used only to give a wrong implementation a chance to fail, never to order events.
//
// The contract this file pins down (F-03):
//   - close() must not free or destroy a lane's fd, bounce, ring or reader while a read is in
//     flight on it; it may wait for the read to finish;
//   - a read that starts after close has begun is refused (-1) and touches neither ring nor bounce;
//   - lane and fd accesses are bounds-checked: an invalid lane is -1, never an index;
//   - a poisoned lane still transfers ring + bounce + ledger + lease at close and nothing is freed;
//   - two concurrent closes never destroy or adopt anything twice.

#include "async_io.h"
#include "file_reader.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
// Every check in this file comes from the deterministic fakes below, never from a real kernel:
// the label is part of the check, not something each message has to remember.
static void check(bool ok, const std::string & what) {
    std::printf("[%s] FakeRing evidence - %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }

static unsigned char pattern(uint64_t i) { return (unsigned char) ((i * 131u + 7u) & 0xffu); }

static bool matches(const std::vector<unsigned char> & buf, uint64_t off) {
    for (size_t i = 0; i < buf.size(); ++i)
        if (buf[i] != pattern(off + i)) return false;
    return true;
}

static constexpr size_t kMaxRead = 1u << 20;

// A latch pair: a thread signals it entered a region, then waits until the test releases it.
struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    int entered = 0;
    bool released = false;

    void enter() {
        std::lock_guard<std::mutex> lk(mu);
        ++entered;
        cv.notify_all();
    }
    bool wait_entered(int n, std::chrono::milliseconds limit = std::chrono::seconds(10)) {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, limit, [&] { return entered >= n; });
    }
    void wait_release() {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return released; });
    }
    void release() {
        std::lock_guard<std::mutex> lk(mu);
        released = true;
        cv.notify_all();
    }
};

// Bounded polling is only a failure watchdog: no ordering decision is taken by elapsed time.
static bool wait_flag(const std::atomic<bool> & flag, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!flag.load()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// What the fake ring observed about its own destruction: a retained ring must never reach 1.
struct RingFate {
    std::atomic<int> destroyed{0};
};

class FakeRing final : public Ring {
public:
    FakeRing(RingFate * fate, size_t mapping) : fate_(fate), mapping_(mapping) {}
    ~FakeRing() override {
        if (fate_) ++fate_->destroyed;
    }
    bool ready() const override { return true; }
    bool has_sqe() override { return true; }
    void prep_read(pio::fd_t, void *, size_t, uint64_t, uint64_t) override {}
    void prep_cancel(uint64_t, uint64_t) override {}
    int submit() override { return 0; }
    int wait(uint64_t &, int &) override { return -1; }
    void seen() override {}
    size_t mapping_bytes() const override { return mapping_; }

private:
    RingFate * fate_;
    size_t mapping_;
};

class GatedAsync;

struct FakeConfig {
    std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    std::shared_ptr<RingFate> fate = std::make_shared<RingFate>();
    bool hold_before_io = false; // block at submit entry: no request has been prepared yet
    bool hold_after_io = false;  // block after the reads were accepted: the I/O is in flight
    bool poison = false;        // accept the ledger entries, then report a terminal drain failure
    size_t mapping = 4096;
    std::atomic<bool> block_mapping_once{false};  // hold close() inside ring_mapping_bytes()
    std::atomic<bool> block_snapshot_once{false}; // hold close() inside pending_snapshot()
    std::atomic<int> submits{0};
    std::atomic<int> mapping_calls{0};
    std::vector<GatedAsync *> created;
};

// The asynchronous reader FileReader sees. It serves reads synchronously from the real fd, can
// hold them at either side of the I/O, and can fail a submission with the poison latch latched
// (the terminal-drain outcome). Its counters live in FakeConfig, which outlives it: after close
// destroys the reader the test can still read what it did.
class GatedAsync final : public AsyncIOReader {
public:
    explicit GatedAsync(FakeConfig * cfg)
        : cfg_(cfg), ring_(new FakeRing(cfg->fate.get(), cfg->mapping)), ledger{next_ring_identity()} {}

    bool available() const override { return true; }
    bool poisoned() const override { return poisoned_; }

    size_t ring_mapping_bytes() const override {
        ++cfg_->mapping_calls;
        if (cfg_->block_mapping_once.exchange(false)) {
            cfg_->gate->enter();
            cfg_->gate->wait_release();
        }
        return ring_ ? ring_->mapping_bytes() : 0;
    }

    std::unique_ptr<Ring> take_ring_for_quarantine() override {
        if (!poisoned_) return nullptr;
        return std::move(ring_);
    }

    bool pending_snapshot(PendingLedger & out) const override {
        if (cfg_->block_snapshot_once.exchange(false)) {
            cfg_->gate->enter();
            cfg_->gate->wait_release();
        }
        out = ledger;
        return true;
    }

    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        ++cfg_->submits;
        if (cfg_->hold_before_io) {
            cfg_->gate->enter();
            cfg_->gate->wait_release();
        }
        // The same bookkeeping the real reader does: register before the SQE, accept after.
        ledger.begin_epoch();
        for (int i = 0; i < n; ++i) ledger.prepare((uint8_t) i);
        std::vector<long long> got((size_t) n, -1);
        if (cfg_->poison) {
            for (int i = 0; i < n; ++i) ledger.accepted((uint8_t) i); // the kernel took them, the drain failed
            poisoned_ = true;
            last_buf = ops[0].buf;
            last_len = ops[0].len;
            return false;
        }
        for (int i = 0; i < n; ++i) {
            ledger.accepted((uint8_t) i);
            got[(size_t) i] = pio::pread_at(fd, ops[i].buf, ops[i].len, ops[i].off);
        }
        if (cfg_->hold_after_io) {
            cfg_->gate->enter();
            cfg_->gate->wait_release();
        }
        for (int i = 0; i < n; ++i) {
            ledger.on_cqe((uint64_t) i, (int32_t) got[(size_t) i]);
            done(i, got[(size_t) i]);
        }
        last_buf = ops[0].buf;
        last_len = ops[0].len;
        return true;
    }

    // Read by the test only while the submit thread is parked in the gate.
    std::size_t outstanding() const { return ledger.outstanding(); }
    Ring * ring_ptr() { return ring_.get(); }

    FakeConfig * cfg_;
    std::unique_ptr<FakeRing> ring_;
    PendingLedger ledger;
    bool poisoned_ = false;
    void * last_buf = nullptr;
    size_t last_len = 0;
};

static FakeConfig * g_cfg = nullptr;

static std::unique_ptr<AsyncIOReader> gated_factory() {
    std::unique_ptr<GatedAsync> fake(new GatedAsync(g_cfg));
    g_cfg->created.push_back(fake.get());
    return std::unique_ptr<AsyncIOReader>(std::move(fake));
}

// Installs the factory for one case and restores the real one at scope end.
struct FactoryScope {
    FakeConfig cfg;
    FactoryScope() {
        g_cfg = &cfg;
        FileReader::set_async_io_factory_for_test(&gated_factory);
    }
    ~FactoryScope() {
        FileReader::set_async_io_factory_for_test(nullptr);
        g_cfg = nullptr;
    }
};

// The asynchronous path exists only where the platform's direct mode rejects unaligned reads -
// the same condition FileReader::open uses for aligned_reads_.
static bool async_lane(FileReader & r) { return r.direct() && pio::direct_needs_alignment(); }

int main() {
    QuarantineRuntime::reset_process_for_test();

    const std::string path = "reader_lifecycle_scratch.bin";
    const uint64_t size = 8ull << 20;
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = pattern(i);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::printf("[FAIL] cannot create the scratch file\n");
            return 2;
        }
        const size_t w = std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
        if (w != size) {
            std::printf("[FAIL] short scratch write\n");
            return 2;
        }
    }
    // Wider than any reservation this file makes; synthetic test values, not production defaults.
    const Limits lim{64u << 20, 64, 64, 64};

    // Bounds: a lane is an index into per-lane pools only when it is inside them.
    {
        std::vector<unsigned char> buf(kMaxRead, 0);
        FileReader never_opened;
        check(never_opened.read(0, buf.data(), 0, buf.size()) == -1,
              "a read on a never-opened reader is refused");
        never_opened.close();
        never_opened.close(); // idempotent on an empty reader
    }
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        FileReader r;
        check(r.open(path, 2, true, kMaxRead), "bounds: opens two lanes");
        std::vector<unsigned char> buf(kMaxRead, 0);
        check(r.read(1, buf.data(), 0, buf.size()) >= (long long) buf.size(),
              "the valid lane reads before the bounds checks");
        check(r.read(-1, buf.data(), 0, buf.size()) == -1, "lane -1 is refused");
        check(r.read(2, buf.data(), 0, buf.size()) == -1, "lane == lanes() is refused");
        check(r.read(1 << 20, buf.data(), 0, buf.size()) == -1, "a lane far past the pool is refused");
        check(r.read(1, buf.data(), 0, buf.size()) >= (long long) buf.size(),
              "the valid lane still reads after the refusals");
        r.close();
        check(r.read(0, buf.data(), 0, buf.size()) == -1, "a read after close is refused");
    }

    // Close while a read is in flight, before any I/O was issued: the read must still complete,
    // the ring must not be destroyed under it.
    {
        FactoryScope fs;
        fs.cfg.hold_before_io = true;
        FileReader r;
        check(r.open(path, 1, true, kMaxRead), "close before I/O: opens");
        if (!async_lane(r)) {
            skip("close before I/O: O_DIRECT is not in effect on this storage");
            r.close();
        } else {
            std::vector<unsigned char> buf(kMaxRead, 0);
            std::atomic<long long> result{-2};
            std::thread reader([&] { result = r.read(0, buf.data(), 0, kMaxRead); });
            check(fs.cfg.gate->wait_entered(1), "the read reached the fake before any I/O");
            std::atomic<bool> close_done{false};
            std::thread closer([&] {
                r.close();
                close_done = true;
            });
            const bool returned = wait_flag(close_done, std::chrono::milliseconds(250));
            check(!returned || fs.cfg.fate->destroyed.load() == 0,
                  "close does not destroy the ring while the read is in flight");
            fs.cfg.gate->release();
            reader.join();
            closer.join();
            check(result.load() >= (long long) kMaxRead, "the in-flight read completes after close began");
            check(fs.cfg.fate->destroyed.load() == 1, "the ring is destroyed exactly once, after the read");
            check(matches(buf, 0), "the in-flight read's bytes are exact");
        }
    }

    // Close while the I/O is actually in flight: the ledger already owns accepted requests.
    {
        FactoryScope fs;
        fs.cfg.hold_after_io = true;
        FileReader r;
        check(r.open(path, 1, true, kMaxRead), "close in flight: opens");
        if (!async_lane(r)) {
            skip("close in flight: O_DIRECT is not in effect on this storage");
            r.close();
        } else {
            std::vector<unsigned char> buf(kMaxRead, 0);
            std::atomic<long long> result{-2};
            std::thread reader([&] { result = r.read(0, buf.data(), 0, kMaxRead); });
            check(fs.cfg.gate->wait_entered(1), "the I/O was issued and is waiting for its completions");
            check(fs.cfg.created.at(0)->outstanding() >= 1,
                  "the ledger holds the accepted requests while they are in flight");
            std::atomic<bool> close_done{false};
            std::thread closer([&] {
                r.close();
                close_done = true;
            });
            const bool returned = wait_flag(close_done, std::chrono::milliseconds(250));
            check(!returned || fs.cfg.fate->destroyed.load() == 0,
                  "close does not destroy the ring while its I/O is in flight");
            fs.cfg.gate->release();
            reader.join();
            closer.join();
            check(result.load() >= (long long) kMaxRead, "the in-flight I/O completes after close began");
            check(fs.cfg.fate->destroyed.load() == 1, "the ring is destroyed exactly once, after the I/O");
            check(matches(buf, 0), "the in-flight I/O's bytes are exact");
        }
    }

    // A read that starts after close began: close is held inside the fake's teardown (a latch
    // proves it), then the read is issued. It must be refused before ring or bounce is touched.
    {
        FactoryScope fs;
        FileReader r;
        check(r.open(path, 1, true, kMaxRead), "read after close: opens");
        if (!async_lane(r)) {
            skip("read after close: O_DIRECT is not in effect on this storage");
            r.close();
        } else {
            fs.cfg.block_mapping_once = true;
            std::thread closer([&] { r.close(); });
            check(fs.cfg.gate->wait_entered(1), "close has begun (it reached the ring teardown)");
            std::vector<unsigned char> buf(kMaxRead, 0x5A);
            std::atomic<long long> result{-2};
            std::thread reader([&] { result = r.read(0, buf.data(), 0, kMaxRead); });
            fs.cfg.gate->release();
            reader.join();
            closer.join();
            check(result.load() == -1, "a read that starts after close began is refused");
            check(fs.cfg.submits.load() == 0, "the refused read never reaches the ring");
            bool untouched = true;
            for (unsigned char c : buf)
                if (c != 0x5A) untouched = false;
            check(untouched, "the refused read leaves its destination untouched");
        }
    }

    // Two concurrent closes of one reader: exactly one teardown, exactly one accounting release.
    {
        FactoryScope fs;
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt), "two closes: the runtime is set before open");
        check(r.open(path, 1, true, kMaxRead), "two closes: opens");
        if (!async_lane(r)) {
            skip("two closes: O_DIRECT is not in effect on this storage");
            r.close();
        } else {
            fs.cfg.block_mapping_once = true;
            std::thread c1([&] { r.close(); });
            check(fs.cfg.gate->wait_entered(1), "the first close reached the ring teardown");
            std::thread c2([&] { r.close(); });
            fs.cfg.gate->release();
            c1.join();
            c2.join();
            check(fs.cfg.fate->destroyed.load() == 1, "two concurrent closes destroy the ring exactly once");
            check(rt->stats().actual_mapping_bytes == 0, "the admitted mapping is withdrawn exactly once");
            check(rt->stats().budget.total_bytes == 0 && rt->stats().budget.active == 0,
                  "the lease is released exactly once");
            check(rt->check_invariants(), "the accounting is consistent after two closes");
        }
    }

    // Two concurrent closes of a poisoned lane: the bundle is adopted exactly once, the ring is
    // never destroyed, and the lease is quarantined exactly once.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        fs.cfg.poison = true;
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt), "concurrent adoption: the runtime is set before open");
        check(r.open(path, 1, true, kMaxRead), "concurrent adoption: opens");
        if (!async_lane(r)) {
            skip("concurrent adoption: O_DIRECT is not in effect on this storage");
        } else {
            std::vector<unsigned char> buf(kMaxRead, 0);
            check(r.read(0, buf.data(), 0, kMaxRead) < 0, "the lane poisons before the two closes");
            fs.cfg.block_snapshot_once = true;
            std::thread c1([&] { r.close(); });
            check(fs.cfg.gate->wait_entered(1), "the first close reached the ledger snapshot");
            std::thread c2([&] { r.close(); });
            fs.cfg.gate->release();
            c1.join();
            c2.join();
            if (async_io_ring_mapping_bound() > 0) {
                check(rt->stats().stored == 1, "two concurrent closes adopt the bundle exactly once");
            } else {
                // No ring means no lease: the fail-closed adoption retains the bundle instead.
                check(rt->stats().stored == 0 && rt->stats().emergency == 1,
                      "without a ring the bundle is retained in the emergency store exactly once");
            }
            check(fs.cfg.fate->destroyed.load() == 0, "the retained ring is never destroyed");
            if (async_io_ring_mapping_bound() > 0)
                check(rt->entry(0).lease_state == State::Quarantined, "the lease is quarantined exactly once");
            else
                skip("concurrent adoption: no ring backend, there is no lease to quarantine");
            check(rt->check_invariants(), "the accounting is consistent after the concurrent adoption");
        }
    }

    // More than one read in flight on distinct lanes (the contract's thread-safe case): close
    // waits for all of them, and both rings are destroyed exactly once afterwards.
    {
        FactoryScope fs;
        fs.cfg.hold_before_io = true;
        FileReader r;
        check(r.open(path, 2, true, kMaxRead), "two reads: opens two lanes");
        if (!async_lane(r)) {
            skip("two reads: O_DIRECT is not in effect on this storage");
            r.close();
        } else {
            std::vector<unsigned char> b0(kMaxRead, 0), b1(kMaxRead, 0);
            std::atomic<long long> r0{-2}, r1{-2};
            std::thread t0([&] { r0 = r.read(0, b0.data(), 0, kMaxRead); });
            std::thread t1([&] { r1 = r.read(1, b1.data(), 0, kMaxRead); });
            check(fs.cfg.gate->wait_entered(2), "both reads reached the fake");
            std::atomic<bool> close_done{false};
            std::thread closer([&] {
                r.close();
                close_done = true;
            });
            const bool returned = wait_flag(close_done, std::chrono::milliseconds(250));
            check(!returned || fs.cfg.fate->destroyed.load() == 0,
                  "close does not destroy either ring while both reads are in flight");
            fs.cfg.gate->release();
            t0.join();
            t1.join();
            closer.join();
            check(r0.load() >= (long long) kMaxRead && r1.load() >= (long long) kMaxRead,
                  "both in-flight reads complete after close began");
            check(fs.cfg.fate->destroyed.load() == 2, "both rings are destroyed exactly once");
            check(matches(b0, 0) && matches(b1, 0), "both reads' bytes are exact");
        }
    }

    // Close after the original completion: the ordinary path still tears the ring down once.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        FileReader r;
        check(r.open(path, 1, true, kMaxRead), "close after the CQE: opens");
        const bool async = async_lane(r);
        std::vector<unsigned char> buf(kMaxRead, 0);
        check(r.read(0, buf.data(), 0, kMaxRead) >= (long long) kMaxRead, "the read completes before close");
        check(matches(buf, 0), "its bytes are exact");
        r.close();
        if (async) check(fs.cfg.fate->destroyed.load() == 1, "the ring is destroyed once at close");
        check(r.read(0, buf.data(), 0, kMaxRead) == -1, "no read is accepted after close");
    }

    // Close after poisoning: the ledger still owes requests whose CQEs never arrived. The ring,
    // the bounce, the ledger and the lease move to quarantine, and nothing is freed.
    {
        FactoryScope fs;
        fs.cfg.gate->release();
        fs.cfg.poison = true;
        auto rt = QuarantineRuntime::create(lim);
        FileReader r;
        check(r.set_quarantine_runtime(rt), "poisoned close: the runtime is set before open");
        check(r.open(path, 1, true, kMaxRead), "poisoned close: opens");
        std::vector<unsigned char> buf(kMaxRead, 0xA5);
        const long long got = r.read(0, buf.data(), 0, kMaxRead);
        if (!async_lane(r)) {
            skip("poisoned close: O_DIRECT is not in effect on this storage");
        } else {
            check(got < 0, "the poisoned read fails");
            GatedAsync * const fake = fs.cfg.created.at(0);
            void * const bounce = fake->last_buf;
            Ring * const ring = fake->ring_ptr();
            check(bounce != nullptr, "the bounce is known from the accepted SQE");
            r.close();
            if (async_io_ring_mapping_bound() > 0) {
                check(rt->stats().stored == 1, "one bundle is adopted at close");
                const auto e = rt->entry(0);
                check(e.used && e.ring == ring && e.bounce == bounce, "the ring and the bounce are the lane's own");
                check(e.ledger_outstanding >= 1 && !e.ledger_settled, "the ledger keeps the unproven requests");
                check(e.lease_state == State::Quarantined, "the lease is quarantined, not released");
            } else {
                check(rt->stats().stored == 0 && rt->stats().emergency == 1,
                      "without a ring the bundle is retained in the emergency store");
            }
            check(fs.cfg.fate->destroyed.load() == 0, "the ring is retained, never destroyed");
            std::memset(bounce, 0xEE, 64);
            check(((unsigned char *) bounce)[0] == 0xEE, "a late write lands in the retained bounce");
            r.close();
            if (async_io_ring_mapping_bound() > 0)
                check(rt->stats().stored == 1, "a second close adopts nothing again");
            else
                check(rt->stats().emergency == 1, "a second close retains nothing again");
            std::vector<unsigned char> next(4096, 0x5A);
            const int submits_before = fs.cfg.submits.load();
            check(r.read(0, next.data(), 0, next.size()) == -1, "no read touches the lane after close");
            check(fs.cfg.submits.load() == submits_before, "the refused read never reaches the ring");
            bool untouched = true;
            for (unsigned char c : next)
                if (c != 0x5A) untouched = false;
            check(untouched, "the refused read leaves its destination untouched");
            check(rt->check_invariants(), "the quarantine accounting is consistent");
        }
    }

    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
