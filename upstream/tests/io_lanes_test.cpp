// FileReader across lanes: concurrent reads on distinct lanes of ONE reader must each return the
// exact file bytes. This is the regression for a shared asynchronous-submission handle: one
// io_uring ring is not safe for concurrent submitters, and sharing it across lanes corrupted
// expert reads (whole generations of garbage on Qwen1.5-MoE) while a single-lane run stayed
// correct. Each lane now owns its ring; this proves the data, not just the absence of a crash.
//
// Direct mode is requested as well as buffered: the asynchronous path only exists when the
// platform's direct mode is in effect, and on a filesystem that refuses O_DIRECT the reader
// downgrades itself (align() reports what it settled on) - the test still checks the bytes.
#include "file_reader.h"
#include "async_io.h"
#include "pending_ledger.h"
#include "uring_ring.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <deque>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

static unsigned char pattern(uint64_t i) {
    return (unsigned char) ((i * 131u + 7u) & 0xffu);
}

static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
}

// A deterministic ring for the UringReader tests: it serves each prepared read from the real fd
// and keeps the completions in a queue the test controls.
class FakeRing final : public bmoe::Ring {
public:
    struct Op {
        bool cancel;
        bmoe::pio::fd_t fd;
        void * buf;
        size_t len;
        uint64_t off;
        uint64_t id;
    };
    std::vector<Op> prepared;
    std::vector<Op> in_kernel; // submitted reads whose completion the fake has not delivered
    std::deque<std::pair<uint64_t, int>> completions; // (id, result), delivered by wait()
    bool ready_ = true;
    int submits = 0;
    int waits = 0;
    int fail_wait_after = -1; // fail exactly one wait after this many successes
    int permanent_fail_after = -1; // fail every wait after this many successes
    bool cancel_first = true; // order of the cancel CQE and the original one
    bool refuse_cancel = false; // answer the cancel with -ENOENT, keep the original queued
    bool ready() const override { return ready_; }
    bool has_sqe() override { return prepared.size() < 4; }
    void prep_read(bmoe::pio::fd_t fd, void * buf, size_t len, uint64_t off, uint64_t id) override {
        prepared.push_back({false, fd, buf, len, off, id});
    }
    void prep_cancel(uint64_t target, uint64_t tag) override { prepared.push_back({true, 0, nullptr, 0, target, tag}); }
    int submit() override {
        ++submits;
        for (const Op & o : prepared) {
            if (o.cancel) {
                if (refuse_cancel) {
                    completions.push_back({o.id, -2}); // -ENOENT: nothing canceled, original stays
                    continue;
                }
                auto it = std::find_if(completions.begin(), completions.end(),
                                       [&](const std::pair<uint64_t, int> & c) { return c.first == o.off; });
                if (it == completions.end()) {
                    completions.push_back({o.id, -2}); // -ENOENT: the original already completed
                } else {
                    completions.erase(it);
                    if (cancel_first) {
                        completions.push_back({o.id, 0});
                        completions.push_back({o.off, -125}); // -ECANCELED
                    } else {
                        completions.push_back({o.off, -125});
                        completions.push_back({o.id, 0});
                    }
                }
                continue;
            }
            const long long got = bmoe::pio::pread_at(o.fd, o.buf, o.len, o.off);
            in_kernel.push_back(o);
            completions.push_back({o.id, (int) got});
        }
        const int n = (int) prepared.size();
        prepared.clear();
        return n;
    }
    int wait(uint64_t & id, int & res) override {
        const int w = waits++;
        if (permanent_fail_after >= 0 && w >= permanent_fail_after) return -1;
        if (fail_wait_after >= 0 && w >= fail_wait_after) {
            fail_wait_after = -1; // one hard error, then the ring answers again
            return -1;
        }
        if (completions.empty()) return -1;
        id = completions.front().first;
        res = completions.front().second;
        cqe_ = {id, res, true};
        return 0;
    }
    // Non-blocking: -EAGAIN when empty (or an injected error), the head CQE otherwise, unconsumed.
    int peek(uint64_t & id, int & res) override {
        if (peek_error != 0) return peek_error;
        if (completions.empty()) return -EAGAIN;
        id = completions.front().first;
        res = completions.front().second;
        cqe_ = {id, res, true};
        return 0;
    }
    void seen() override {
        if (!cqe_.valid) return; // nothing was handed out
        for (auto it = completions.begin(); it != completions.end(); ++it)
            if (it->first == cqe_.id && it->second == cqe_.res) {
                completions.erase(it);
                break;
            }
        for (size_t i = 0; i < in_kernel.size(); ++i)
            if (in_kernel[i].id == cqe_.id) {
                in_kernel.erase(in_kernel.begin() + (std::ptrdiff_t) i);
                break;
            }
        cqe_.valid = false;
    }

    struct Stored {
        uint64_t id = 0;
        int res = 0;
        bool valid = false;
    };
    Stored cqe_;
    int peek_error = 0; // injected negative errno for the peek error test
};

int main() {
    const std::string path = "io_lanes_scratch.bin";
    const uint64_t size = 8ull << 20; // 8 MiB
    {
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = pattern(i);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) {
            std::printf("[FAIL] cannot create the scratch file\n");
            return 1;
        }
        const size_t w = std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
        if (w != size) {
            std::printf("[FAIL] short scratch write\n");
            return 1;
        }
    }

    int failures = 0;
    auto ck = [&](bool ok, const std::string & what) {
        check(ok, what);
        if (!ok) ++failures;
    };

    // The Ring peek contract, on the deterministic fake: no wait, no consumption, explicit seen.
    {
        FakeRing f;
        uint64_t id = 0;
        int res = 0;
        ck(f.peek(id, res) == -EAGAIN, "peek on an empty CQ returns -EAGAIN without blocking");
        f.completions.push_back({7, 4096});
        ck(f.peek(id, res) == 0 && id == 7 && res == 4096, "peek returns the head CQE");
        uint64_t id2 = 0;
        int res2 = 0;
        ck(f.peek(id2, res2) == 0 && id2 == 7 && f.completions.size() == 1, "a repeated peek does not consume");
        f.seen();
        ck(f.peek(id, res) == -EAGAIN, "after seen the CQE is gone");
        f.completions.push_back({8, 1});
        f.completions.push_back({9, 2});
        f.peek(id, res);
        f.seen();
        ck(f.peek(id, res) == 0 && id == 9, "seen consumes exactly the peeked CQE");
        f.seen();
        f.peek_error = -5;
        ck(f.peek(id, res) == -5, "a ring error is distinct from empty");
    }

    for (int mode = 0; mode < 2; ++mode) {
        const bool direct = mode == 1;
        bmoe::FileReader r;
        if (!r.open(path, 4, direct, 256u << 10)) {
            std::printf("[FAIL] open (direct requested=%d)\n", (int) direct);
            ++failures;
            continue;
        }
        std::printf("[INFO] direct requested=%d effective=%d align=%zu\n", (int) direct, (int) r.direct(), r.align());
        std::atomic<int> bad{0};
        std::vector<std::thread> lanes;
        for (int lane = 0; lane < 4; ++lane) {
            lanes.emplace_back([&, lane] {
                std::vector<unsigned char> buf(20000, 0);
                for (int rep = 0; rep < 40; ++rep) {
                    const uint64_t off = ((uint64_t) (lane * 40 + rep) * 131071ull) % (size - buf.size());
                    if (r.read(lane, buf.data(), off, buf.size()) < 0) {
                        ++bad;
                        continue;
                    }
                    for (size_t i = 0; i < buf.size(); ++i)
                        if (buf[i] != pattern(off + i)) {
                            ++bad;
                            break;
                        }
                }
            });
        }
        for (auto & t : lanes) t.join();
        check(bad.load() == 0, "4 lanes x 40 concurrent reads byte-exact (direct requested=" +
                                  std::to_string((int) direct) + ", " + std::to_string(bad.load()) + " bad)");
        if (bad.load() != 0) ++failures;
    }

    // The real asynchronous backend, when this build has one: submit four independent reads and
    // prove four were in flight at once (the ring's depth), not merely that they completed.
    {
        auto aio = bmoe::make_async_io_reader();
        bmoe::pio::fd_t fd = bmoe::pio::open_read(path.c_str(), false);
        if (!aio || !aio->available() || !bmoe::pio::fd_ok(fd)) {
            std::printf("[SKIP] depth counters: no asynchronous backend on this host\n");
        } else {
            std::vector<unsigned char> buf(4 * 4096);
            bmoe::AsyncReadOp ops[4];
            for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
            int done_n = 0;
            bool ok = true;
            aio->submit(fd, ops, 4, [&](int i, long long got) {
                ++done_n;
                if (got != 4096) ok = false;
                for (int k = 0; k < 4096; ++k)
                    if (buf[(size_t) i * 4096 + k] != pattern((uint64_t) i * 4096 + k)) ok = false;
            });
            const auto depth = aio->test_depth();
            const size_t mapped = aio->ring_mapping_bytes();
            {
                bmoe::PendingLedger ledger;
                const bool has_ledger = aio->pending_snapshot(ledger);
                if (!has_ledger) {
                    std::printf("[SKIP] the ledger: this backend keeps none\n");
                } else {
                    check(ledger.settled() && ledger.outstanding() == 0 && ledger.completed_total == 4,
                          "the real ring's ledger records four completed originals");
                    if (!(ledger.settled() && ledger.completed_total == 4)) ++failures;
                }
            }
            if (bmoe::async_io_ring_mapping_bound() > 0) {
                check(mapped > 0 && mapped <= bmoe::async_io_ring_mapping_bound(),
                      "the real ring mapping fits the pre-reservation bound (" + std::to_string(mapped) + " <= " +
                          std::to_string(bmoe::async_io_ring_mapping_bound()) + ")");
                if (!(mapped > 0 && mapped <= bmoe::async_io_ring_mapping_bound())) ++failures;
            } else {
                std::printf("[SKIP] mapping bound: this backend has no ring\n");
            }
            if (depth.max_in_flight == 0) {
                std::printf("[SKIP] depth counters: this backend does not report them\n");
            } else {
                std::printf("[INFO] depth: submitted=%lld reaped=%lld completed=%lld failed=%lld max_in_flight=%lld\n",
                            depth.submitted, depth.reaped, depth.completed, depth.failed, depth.max_in_flight);
                check(ok && done_n == 4 && depth.max_in_flight >= 4 && depth.submitted == 4 &&
                          depth.reaped == 4 && depth.failed == 0,
                      "four independent reads were in flight at once (max_in_flight >= 4)");
                if (!(ok && done_n == 4 && depth.max_in_flight >= 4)) ++failures;
            }
            bmoe::pio::close_fd(fd);
        }
    }
    // The real UringReader over a deterministic fake ring: four prepared reads, one submit,
    // byte-exact completions. This is the same reader code the kernel runs.
    {
        auto ring = std::unique_ptr<FakeRing>(new FakeRing());
        FakeRing * raw = ring.get();
        auto aio = bmoe::make_async_io_reader_for_test(std::unique_ptr<bmoe::Ring>(std::move(ring)));
        bmoe::pio::fd_t fd = bmoe::pio::open_read(path.c_str(), false);
        if (!aio || !bmoe::pio::fd_ok(fd)) {
            std::printf("[SKIP] fake ring: no io_uring backend in this build\n");
        } else {
            std::vector<unsigned char> buf(4 * 4096);
            bmoe::AsyncReadOp ops[4];
            for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
            int done_n = 0;
            bool bytes_ok = true;
            const bool ok = aio->submit(fd, ops, 4, [&](int i, long long got) {
                ++done_n;
                if (got != 4096) bytes_ok = false;
                for (int k = 0; k < 4096; ++k)
                    if (buf[(size_t) i * 4096 + k] != pattern((uint64_t) i * 4096 + k)) bytes_ok = false;
            });
            check(ok && done_n == 4 && bytes_ok, "the real UringReader over a fake ring reads four ops byte-exact");
            check(raw->submits == 1, "one submit carries the four prepared reads");
        }
        bmoe::pio::close_fd(fd);
    }
    // A hard wait error must cancel and drain every original before the reader returns: the
    // cancel CQE may arrive first, but only the original completion is final.
    {
        auto ring = std::unique_ptr<FakeRing>(new FakeRing());
        FakeRing * raw = ring.get();
        raw->fail_wait_after = 2; // the third wait fails once
        raw->cancel_first = true;
        auto aio = bmoe::make_async_io_reader_for_test(std::unique_ptr<bmoe::Ring>(std::move(ring)));
        bmoe::pio::fd_t fd = bmoe::pio::open_read(path.c_str(), false);
        if (!aio || !bmoe::pio::fd_ok(fd)) {
            std::printf("[SKIP] hard wait error: no io_uring backend in this build\n");
        } else {
            std::vector<unsigned char> buf(4 * 4096);
            bmoe::AsyncReadOp ops[4];
            for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
            std::vector<int> ids;
            const bool ok = aio->submit(fd, ops, 4, [&](int i, long long) { ids.push_back(i); });
            std::sort(ids.begin(), ids.end());
            const std::vector<int> all = {0, 1, 2, 3};
            check(!ok && ids == all, "a hard wait error drains all four originals exactly once");
            bmoe::PendingLedger ledger;
            aio->pending_snapshot(ledger);
            check(ledger.settled(), "a fully drained hard wait is settled: every original was recorded");
            if (!ledger.settled()) ++failures;
        }
        bmoe::pio::close_fd(fd);
    }
    // The same drain under the other orderings: original CQE first, a cancel the kernel
    // refuses (the original is still owed), and a single pending request.
    for (int mode = 0; mode < 3; ++mode) {
        auto ring = std::unique_ptr<FakeRing>(new FakeRing());
        FakeRing * raw = ring.get();
        raw->fail_wait_after = mode == 2 ? 3 : 2;
        raw->cancel_first = mode == 0;
        raw->refuse_cancel = mode == 1;
        auto aio = bmoe::make_async_io_reader_for_test(std::unique_ptr<bmoe::Ring>(std::move(ring)));
        bmoe::pio::fd_t fd = bmoe::pio::open_read(path.c_str(), false);
        if (!aio || !bmoe::pio::fd_ok(fd)) {
            std::printf("[SKIP] ordering %d: no io_uring backend in this build\n", mode);
        } else {
            std::vector<unsigned char> buf(4 * 4096);
            bmoe::AsyncReadOp ops[4];
            for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
            std::vector<int> ids;
            const bool ok = aio->submit(fd, ops, 4, [&](int i, long long) { ids.push_back(i); });
            std::sort(ids.begin(), ids.end());
            const std::vector<int> all = {0, 1, 2, 3};
            const char * what = mode == 0   ? "original CQE first: drained exactly once"
                                : mode == 1 ? "a refused cancel: the originals are still drained"
                                            : "one pending original: drained";
            check(!ok && ids == all, what);
        }
        bmoe::pio::close_fd(fd);
    }
    // A terminal drain failure poisons the lane: the next read is refused and the bounce buffer
    // is never handed to the ring again.
    {
        auto ring = std::unique_ptr<FakeRing>(new FakeRing());
        FakeRing * raw = ring.get();
        raw->permanent_fail_after = 2; // the third wait and every later one fails
        bmoe::FileReader r;
        if (!r.open(path, 1, true, 1u << 20)) {
            check(false, "poisoned lane: open");
        } else if (!r.direct() || bmoe::async_io_ring_mapping_bound() == 0) {
            std::printf("[SKIP] poisoned lane: no ring-backed asynchronous path in this build\n");
            r.close();
        } else {
            r.set_async_io_for_test(0, bmoe::make_async_io_reader_for_test(std::unique_ptr<bmoe::Ring>(std::move(ring))));
            std::vector<unsigned char> buf(1u << 20);
            const long long first = r.read(0, buf.data(), 0, 1u << 20);
            const int submits_after_first = raw->submits;
            // The kernel may still write into a buffer it owns: write into the quarantined one.
            bool late_write = false;
            if (!raw->in_kernel.empty()) {
                const FakeRing::Op o = raw->in_kernel.front();
                std::memset(o.buf, 0xEE, o.len);
                late_write = ((unsigned char *) o.buf)[0] == 0xEE;
            }
            const long long second = r.read(0, buf.data(), 0, 1u << 20);
            check(first < 0 && second < 0 && raw->submits == submits_after_first && late_write,
                  "a poisoned lane refuses the next read; a late kernel write lands in quarantined memory");
            r.close();
        }
    }
    // A poisoned UringReader hands its ring over exactly once; an unpoisoned one hands nothing.
    {
        auto ring = std::unique_ptr<FakeRing>(new FakeRing());
        FakeRing * raw_ring = ring.get();
        raw_ring->permanent_fail_after = 2; // the drain fails: the reader poisons
        auto aio = bmoe::make_async_io_reader_for_test(std::unique_ptr<bmoe::Ring>(std::move(ring)));
        bmoe::pio::fd_t fd = bmoe::pio::open_read(path.c_str(), false);
        if (!aio || !bmoe::pio::fd_ok(fd)) {
            std::printf("[SKIP] ring handover: no io_uring backend in this build\n");
        } else {
            check(aio->take_ring_for_quarantine() == nullptr, "an unpoisoned reader hands no ring over");
            std::vector<unsigned char> buf(4 * 4096);
            bmoe::AsyncReadOp ops[4];
            for (int i = 0; i < 4; ++i) ops[i] = {buf.data() + i * 4096, 4096, (uint64_t) i * 4096};
            aio->submit(fd, ops, 4, [](int, long long) {});
            const bool poisoned_ok = aio->poisoned();
            check(poisoned_ok, "a terminal drain failure poisons the reader");
            if (!poisoned_ok) ++failures;
            {
                bmoe::PendingLedger ledger;
                const bool snap = aio->pending_snapshot(ledger);
                check(snap && ledger.outstanding() >= 1 && !ledger.settled(),
                      "a poisoned ring's ledger keeps what is still owed");
                if (!(snap && ledger.outstanding() >= 1 && !ledger.settled())) ++failures;
            }
            auto taken = aio->take_ring_for_quarantine();
            const bool first_ok = taken != nullptr && taken.get() == raw_ring;
            check(first_ok, "a poisoned reader hands its ring over");
            if (!first_ok) ++failures;
            const bool second_ok = aio->take_ring_for_quarantine() == nullptr;
            check(second_ok, "the ring is handed over exactly once");
            if (!second_ok) ++failures;
            // `taken` destroys the fake ring at scope end: no kernel owns it in this test.
        }
        bmoe::pio::close_fd(fd);
    }
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
