// Stage 2O: the project's RealRing, PendingLedger, QuarantineManager and tracker over a REAL
// kernel io_uring ring (make_ring_for_test). No FakeRing anywhere in this file.
//
// Safety: every buffer stays alive until process end. Nothing is freed or reclaimed, even when a
// ledger settles. A ring is adopted into the manager with a real Lease; the manager releases it at
// destruction rather than destroying it under a possible kernel request.
#include "async_io.h"
#include "bmoe/quarantine_budget.h"
#include "pending_ledger.h"
#include "platform_io.h"
#include "quarantine_manager.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

using namespace bmoe;
using namespace bmoe::quarantine;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}
static void skip(const std::string & what) { std::printf("[SKIP] %s\n", what.c_str()); }

static constexpr uint64_t kSlice = 4096;

// Adopts a ring and its ledger into `manager` under a fresh, quarantined lease.
static bool adopt(QuarantineBudget<8> & budget, QuarantineManager<8> & manager, std::unique_ptr<Ring> ring,
                  PendingLedger ledger, void * bounce, size_t bounce_bytes) {
    Request req;
    req.bounce_bytes = bounce_bytes;
    req.ring_mapping_bytes = ring->mapping_bytes();
    req.rings = 1;
    req.fds = 1;
    Lease lease;
    if (!budget.reserve(&req, 1, &lease)) return false;
    if (!lease.activate()) return false;
    if (!lease.quarantine()) return false;
    ledger.lease_id = lease.id();
    ledger.lease_generation = lease.generation();
    QuarantineBundle bundle;
    bundle.ring = std::move(ring);
    bundle.bounce = bounce;
    bundle.bounce_bytes = bounce_bytes;
    bundle.lease = std::move(lease);
    bundle.ledger = ledger;
    return manager.adopt(bundle);
}

// Runs bounded tracking passes until the bundle's ledger settles. The retry budget only decides
// whether this experiment observed the CQEs; it is never a proof of completion.
static bool track_until_settled(QuarantineManager<8> & manager, std::size_t slot, TrackerResult & total,
                                int attempts = 1000) {
    for (int a = 0; a < attempts; ++a) {
        TrackerResult tr;
        if (!manager.track_once(slot, tr)) return false;
        total.originals += tr.originals;
        total.cancels += tr.cancels;
        total.unknown += tr.unknown;
        total.errors += tr.errors;
        total.empty = tr.empty;
        total.settled = tr.settled;
        if (tr.settled) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// A: four real reads, two reaped by the owner, the rest harvested by the tracker after adoption.
static void case_harvest(const std::string & path, std::vector<void *> & keep) {
    std::printf("\n== A: RealRing harvest after ownership transfer ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("A: no io_uring backend in this build");
        return;
    }
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    pio::fd_t fd = pio::open_read(path.c_str(), true);
    void * b = pio::alloc_aligned(kSlice, 4 * kSlice);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    for (uint8_t i = 0; i < 4; ++i) {
        check(ledger.prepare(i), "A: request registered before its SQE");
        if (!ring->has_sqe()) {
            check(false, "A: SQE space");
            return;
        }
        ring->prep_read(fd, (char *) b + i * kSlice, kSlice, i * kSlice, i);
    }
    const int submitted = ring->submit();
    for (int i = 0; i < submitted; ++i) ledger.accepted((uint8_t) i);
    check(submitted == 4, "A: four requests were accepted");
    for (int k = 0; k < 2; ++k) {
        uint64_t id = 0;
        int res = 0;
        int rc = 0;
        while ((rc = ring->peek(id, res)) == -EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(rc == 0, "A: the owner peeked a completion");
        ledger.on_cqe(id, res);
        ring->seen();
    }
    check(ledger.outstanding() == 2, "A: two requests are left outstanding");
    check(adopt(budget, manager, std::move(ring), ledger, b, 4 * kSlice), "A: the ring is adopted");
    check(manager.entry(0).ledger_outstanding == 2, "A: the bundle kept the outstanding count");
    TrackerResult total;
    check(track_until_settled(manager, 0, total), "A: the tracker settled the retained ring");
    check(total.originals == 2 && manager.entry(0).ledger_settled,
          "A: the two remaining originals were harvested through RealRing::peek");
    TrackerResult again;
    manager.track_once(0, again);
    check(again.empty == 1 && again.originals == 0, "A: nothing is delivered twice after settling");
    pio::close_fd(fd);
}

// B: a cancel is submitted, the ring adopted before any CQE is reaped, the tracker harvests both.
static void case_cancel_before_original(std::vector<void *> & keep) {
    std::printf("\n== B: cancel CQE before original CQE ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("B: no io_uring backend");
        return;
    }
    int fds[2];
    if (pipe(fds) != 0) return;
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    void * b = pio::alloc_aligned(kSlice, kSlice);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    check(ledger.prepare(0), "B: registered");
    ring->prep_read(fds[0], b, kSlice, 0, 0);
    const int first = ring->submit();
    ledger.accepted(0);
    check(first == 1, "B: the read is accepted");
    ring->prep_cancel(0, PendingLedger::cancel_tag | 0);
    ledger.request_cancel(0);
    ring->submit();
    check(adopt(budget, manager, std::move(ring), ledger, b, kSlice), "B: adopted before any CQE was reaped");
    TrackerResult total;
    check(track_until_settled(manager, 0, total), "B: the tracker settles after both CQEs");
    check(total.cancels == 1 && total.originals == 1, "B: one cancel CQE and one original CQE");
    check(manager.entry(0).ledger_completed_total == 1, "B: the cancel did not count as a completion");
    close(fds[0]);
    close(fds[1]);
}

// C: -EALREADY, recorded by peeking the cancel CQE without consuming it before adoption.
static void case_ealready(const std::string & path, std::vector<void *> & keep) {
    std::printf("\n== C: -EALREADY ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("C: no io_uring backend");
        return;
    }
    QuarantineBudget<8> budget(Limits{64u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    pio::fd_t fd = pio::open_read(path.c_str(), true);
    void * b = pio::alloc_aligned(kSlice, 16u << 20);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    ledger.prepare(0);
    ring->prep_read(fd, b, 16u << 20, 0, 0);
    ring->submit();
    ledger.accepted(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ring->prep_cancel(0, PendingLedger::cancel_tag | 0);
    ledger.request_cancel(0);
    ring->submit();
    // Look at the head without consuming it: record the cancel's result if it arrives first.
    int cancel_res = 999;
    bool cancel_first = false;
    for (int a = 0; a < 1000; ++a) {
        uint64_t id = 0;
        int res = 0;
        const int rc = ring->peek(id, res);
        if (rc == 0) {
            if ((id & PendingLedger::cancel_tag) != 0) {
                cancel_res = res;
                cancel_first = true;
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::printf("[INFO] cancel CQE peeked first: %s res=%d\n", cancel_first ? "yes" : "no", cancel_res);
    if (cancel_first && cancel_res == -EALREADY) {
        check(true, "C: -EALREADY observed; the original was still outstanding");
    } else {
        skip("C: -EALREADY not reproduced this run (timing)");
    }
    check(adopt(budget, manager, std::move(ring), ledger, b, 16u << 20), "C: adopted");
    TrackerResult total;
    check(track_until_settled(manager, 0, total), "C: the tracker settles after the original");
    check(total.originals == 1, "C: exactly one original CQE was counted");
    pio::close_fd(fd);
}

// D: -ENOENT: the original completed before the cancel was submitted.
static void case_enoent(const std::string & path, std::vector<void *> & keep) {
    std::printf("\n== D: -ENOENT ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("D: no io_uring backend");
        return;
    }
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    pio::fd_t fd = pio::open_read(path.c_str(), true);
    void * b = pio::alloc_aligned(kSlice, kSlice);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    ledger.prepare(0);
    ring->prep_read(fd, b, kSlice, 0, 0);
    ring->submit();
    ledger.accepted(0);
    {
        uint64_t id = 0;
        int res = 0;
        while (ring->peek(id, res) == -EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ledger.on_cqe(id, res);
        ring->seen();
    }
    ring->prep_cancel(0, PendingLedger::cancel_tag | 0);
    ring->submit();
    int cancel_res = 999;
    for (int a = 0; a < 1000; ++a) {
        uint64_t id = 0;
        int res = 0;
        if (ring->peek(id, res) == 0) {
            if ((id & PendingLedger::cancel_tag) != 0) cancel_res = res;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::printf("[INFO] late cancel result=%d\n", cancel_res);
    check(adopt(budget, manager, std::move(ring), ledger, b, kSlice), "D: adopted");
    TrackerResult total;
    track_until_settled(manager, 0, total);
    check(total.cancels == 1 && total.originals == 0 && manager.entry(0).ledger_completed_total == 1,
          "D: the late cancel CQE does not complete again");
    pio::close_fd(fd);
}

// E: a failed request still delivers an original CQE.
static void case_failed_original(std::vector<void *> & keep) {
    std::printf("\n== E: failed original ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("E: no io_uring backend");
        return;
    }
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    void * b = pio::alloc_aligned(kSlice, kSlice);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    ledger.prepare(0);
    ring->prep_read(-1, b, kSlice, 0, 0); // an invalid fd: the request fails, but completes
    ring->submit();
    ledger.accepted(0);
    check(adopt(budget, manager, std::move(ring), ledger, b, kSlice), "E: adopted");
    TrackerResult total;
    check(track_until_settled(manager, 0, total), "E: settled by the original CQE");
    check(total.originals == 1 && manager.entry(0).ledger_completed_total == 1,
          "E: a failed request is an original completion");
}

// F: no original yet: outstanding stays positive; after the data arrives the tracker harvests it.
static void case_pending(std::vector<void *> & keep) {
    std::printf("\n== F: pending request ==\n");
    std::unique_ptr<Ring> ring = make_ring_for_test();
    if (!ring) {
        skip("F: no io_uring backend");
        return;
    }
    int fds[2];
    if (pipe(fds) != 0) return;
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    void * b = pio::alloc_aligned(kSlice, kSlice);
    keep.push_back(b);
    PendingLedger ledger;
    ledger.ring_id = next_ring_identity();
    ledger.begin_epoch();
    ledger.prepare(0);
    ring->prep_read(fds[0], b, kSlice, 0, 0);
    ring->submit();
    ledger.accepted(0);
    check(adopt(budget, manager, std::move(ring), ledger, b, kSlice), "F: adopted while pending");
    TrackerResult tr;
    manager.track_once(0, tr);
    check(tr.empty == 1 && !tr.settled && manager.entry(0).ledger_outstanding == 1,
          "F: with no original CQE the request stays outstanding");
    const char byte = 'x';
    if (write(fds[1], &byte, 1) == 1) {
        TrackerResult total;
        check(track_until_settled(manager, 0, total), "F: after the data arrives it is harvested");
        check(total.originals == 1, "F: one original");
    }
    close(fds[0]);
    close(fds[1]);
}

// G: two real rings, two bundles, harvested independently.
static void case_two_rings(const std::string & path, std::vector<void *> & keep) {
    std::printf("\n== G: two real rings ==\n");
    std::unique_ptr<Ring> r1 = make_ring_for_test();
    std::unique_ptr<Ring> r2 = make_ring_for_test();
    if (!r1 || !r2) {
        skip("G: no io_uring backend");
        return;
    }
    QuarantineBudget<8> budget(Limits{8u << 20, 8, 8, 8});
    QuarantineManager<8> manager;
    pio::fd_t fd = pio::open_read(path.c_str(), true);
    void * b1 = pio::alloc_aligned(kSlice, kSlice);
    void * b2 = pio::alloc_aligned(kSlice, kSlice);
    keep.push_back(b1);
    keep.push_back(b2);
    PendingLedger l1, l2;
    l1.ring_id = next_ring_identity();
    l2.ring_id = next_ring_identity();
    for (PendingLedger * l : {&l1, &l2}) {
        l->begin_epoch();
        l->prepare(0);
    }
    r1->prep_read(fd, b1, kSlice, 0, 0);
    r1->submit();
    l1.accepted(0);
    r2->prep_read(fd, b2, kSlice, kSlice, 0);
    r2->submit();
    l2.accepted(0);
    check(adopt(budget, manager, std::move(r1), l1, b1, kSlice), "G: ring 1 adopted");
    check(adopt(budget, manager, std::move(r2), l2, b2, kSlice), "G: ring 2 adopted");
    TrackerResult t1, t2;
    check(track_until_settled(manager, 0, t1), "G: ring 1 settled");
    check(track_until_settled(manager, 1, t2), "G: ring 2 settled");
    check(t1.originals == 1 && t2.originals == 1, "G: each ring harvested its own original");
    pio::close_fd(fd);
}

int main() {
    const std::string path = "realring_tracker_scratch.bin";
    {
        const uint64_t size = 8ull << 20;
        std::vector<unsigned char> all(size);
        for (uint64_t i = 0; i < size; ++i) all[i] = (unsigned char) ((i * 131u + 7u) & 0xffu);
        FILE * f = std::fopen(path.c_str(), "wb");
        if (!f) return 2;
        std::fwrite(all.data(), 1, size, f);
        std::fclose(f);
    }
    std::vector<void *> keep; // every buffer lives until process end
    case_harvest(path, keep);
    case_cancel_before_original(keep);
    case_ealready(path, keep);
    case_enoent(path, keep);
    case_failed_original(keep);
    case_pending(keep);
    case_two_rings(path, keep);
    std::printf("\n%zu buffers kept alive (never freed)\n", keep.size());
    std::remove(path.c_str());
    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
