// io_uring backend: Linux only, and only when CMake found liburing.
//
// Kept in its own translation unit so that no other platform ever sees
// <liburing.h>: the guards below make this file empty on Windows, macOS and
// Android, and posix_reader.cpp provides the factory there.
//
// The ring calls go through the small Ring interface (uring_ring.h) so a test
// can drive this same reader over a deterministic fake ring.
#include "async_io.h"
#include "uring_ring.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(BMOE_HAVE_IO_URING)

#include <liburing.h>

#include <cerrno>
#include <cstdint>

namespace bmoe {
namespace {

constexpr unsigned kDepth = 4;
static_assert(PendingLedger::capacity == kDepth, "the ledger holds exactly one ring's depth");

// The real ring: liburing, unchanged semantics, behind Ring.
class RealRing final : public Ring {
public:
    RealRing() { ready_ = io_uring_queue_init(kDepth, &ring_, 0) >= 0; }
    ~RealRing() override {
        if (ready_) io_uring_queue_exit(&ring_);
    }
    bool ready() const override { return ready_; }
    bool has_sqe() override { return io_uring_sq_space_left(&ring_) > 0; }
    void prep_read(pio::fd_t fd, void * buf, size_t len, uint64_t off, uint64_t id) override {
        io_uring_sqe * sqe = io_uring_get_sqe(&ring_);
        io_uring_prep_read(sqe, fd, buf, len, off);
        io_uring_sqe_set_data64(sqe, id);
    }
    void prep_cancel(uint64_t target, uint64_t tag) override {
        io_uring_sqe * sqe = io_uring_get_sqe(&ring_);
        io_uring_prep_cancel64(sqe, target, 0);
        io_uring_sqe_set_data64(sqe, tag);
    }
    int submit() override { return io_uring_submit(&ring_); }
    int wait(uint64_t & id, int & res) override {
        io_uring_cqe * cqe = nullptr;
        const int rc = io_uring_wait_cqe(&ring_, &cqe);
        if (rc < 0) return rc;
        id = io_uring_cqe_get_data64(cqe);
        res = cqe->res;
        cqe_ = cqe;
        return 0;
    }
    // io_uring_peek_cqe does not consume the CQE; seen() (io_uring_cqe_seen) does. Repeated
    // peeks return the same head, and after seen() it is gone.
    int peek(uint64_t & id, int & res) override {
        io_uring_cqe * cqe = nullptr;
        const int rc = io_uring_peek_cqe(&ring_, &cqe);
        if (rc < 0) return rc; // -EAGAIN when nothing is ready
        id = io_uring_cqe_get_data64(cqe);
        res = cqe->res;
        cqe_ = cqe;
        return 0;
    }
    void seen() override {
        if (!cqe_) return; // nothing was handed out: consume nothing
        io_uring_cqe_seen(&ring_, cqe_);
        cqe_ = nullptr;
    }
    // What the ring actually maps: the SQ/CQ ring (ONE mapping when the kernel shares it,
    // IORING_FEAT_SINGLE_MMAP) plus the SQE array, each rounded up to the page mmap() works in.
    // Not the sum of the raw fields: sq.ring_sz is a requested length (192 here), the mapping is
    // page-granular, and cq.ring_sz aliases sq.ring_sz under SINGLE_MMAP. Measured on this host,
    // kDepth = 4: raw fields 640, actual VA 8192 (one page + one page).
    size_t mapping_bytes() const override {
        if (!ready_) return 0;
        const size_t page = pio::vm_page();
        const size_t ring = (ring_.features & IORING_FEAT_SINGLE_MMAP) ? ring_.sq.ring_sz
                                                                     : ring_.sq.ring_sz + ring_.cq.ring_sz;
        const size_t sqes = (size_t) ring_.sq.ring_entries * sizeof(io_uring_sqe);
        const auto page_up = [page](size_t n) { return ((n + page - 1) / page) * page; };
        return page_up(ring) + page_up(sqes);
    }

private:
    struct io_uring ring_{};
    io_uring_cqe * cqe_ = nullptr;
    bool ready_ = false;
};

class UringReader final : public AsyncIOReader {
public:
    UringReader() : ring_(new RealRing()) { ledger_.ring_id = next_ring_identity(); }
#ifdef BMOE_TEST_SEAMS
    explicit UringReader(std::unique_ptr<Ring> ring) : ring_(std::move(ring)) { ledger_.ring_id = next_ring_identity(); }
#endif
    bool available() const override { return ring_ && ring_->ready(); }
    bool poisoned() const override { return poisoned_; }
    size_t ring_mapping_bytes() const override { return ring_ ? ring_->mapping_bytes() : 0; }
    std::unique_ptr<Ring> take_ring_for_quarantine() override {
        if (!poisoned_) return nullptr;
        return std::move(ring_);
    }
    ~UringReader() override {
        // A poisoned reader may still have kernel-visible operations: keep the ring and its
        // resources alive for the rest of the process instead of tearing them down under them.
        // A ring already handed to quarantine is no longer ours.
        if (poisoned_ && ring_) (void) ring_.release();
    }

    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        if (!available() || broken_ || n <= 0 || n > (int) kDepth) return false;
        // Record every request BEFORE its SQE exists: a kernel-visible request must never be
        // untracked. A full ledger (an earlier request still unresolved) is fail-closed.
        ledger_.begin_epoch();
        for (int i = 0; i < n; ++i) {
            if (!ledger_.prepare((uint8_t) i)) {
                for (int j = 0; j < i; ++j) ledger_.abandon((uint8_t) j);
                broken_ = true;
                // Either this call already queued SQEs (i > 0) or an earlier epoch left a
                // request with the kernel: neither can be proven safe at teardown, so retain.
                if (i > 0 || ledger_.outstanding() > 0) poisoned_ = true;
                return false;
            }
            if (!ring_->has_sqe()) {
                // Queued SQEs would otherwise be submitted later, after the caller reused their
                // buffers. Never submit on this ring again - and never tear it down either:
                // queued SQEs are not proven harmless when the ring is destroyed.
                for (int j = 0; j <= i; ++j) ledger_.abandon((uint8_t) j);
                broken_ = true;
                poisoned_ = true;
                return false;
            }
            ring_->prep_read(fd, ops[i].buf, ops[i].len, ops[i].off, (uint64_t) i);
        }
        // One submit, no retry. A negative return (-EINTR included) is ambiguous: the enter may
        // already have consumed a prefix of these SQEs, and Ring cannot say how many. A retry
        // would flush from the SQ head and publish the rest, so there must be no retry.
        const int submitted = ring_->submit();
        if (submitted < 0 || submitted > n) {
            // Assume the kernel may own every SQE: record all of them as Submitted so no
            // original CQE is ever discarded as Unknown, and latch poison. The ring and the
            // bounce are retained and this ring is never submitted or torn down again.
            for (int i = 0; i < n; ++i) ledger_.accepted((uint8_t) i);
            broken_ = true;
            poisoned_ = true;
            return false;
        }
        // Exactly the ids the kernel accepted are Submitted; the rest it did not take.
        for (int i = 0; i < submitted; ++i) ledger_.accepted((uint8_t) i);
        for (int i = submitted; i < n; ++i) ledger_.abandon((uint8_t) i);
#ifdef BMOE_TEST_SEAMS
        if (submitted > 0) {
            submitted_ += submitted;
            in_flight_ += submitted;
            if (in_flight_ > max_in_flight_) max_in_flight_ = in_flight_;
        }
#endif
        if (submitted < n) {
            // Partial submit: SQEs submitted..n-1 are still queued in the SQ ring. Any later
            // submit - the cancel path below - would publish them after the ledger classified
            // them Abandoned, and their originals would be discarded as Unknown while the
            // kernel still wrote into the bounce. Queued SQEs are not proven harmless at
            // teardown either, so latch poison: no further submit, no teardown, no bounce reuse.
            broken_ = true;
            poisoned_ = true;
            return false;
        }
        // Reap exactly what went out. A hard wait error does not mean the kernel stopped
        // touching the buffers: cancel what is left and drain every ORIGINAL completion
        // before returning.
        constexpr uint64_t kCancelTag = PendingLedger::cancel_tag;
        bool finished[kDepth] = {};
        int finalized = 0;
        int rc = 0;
        while (finalized < submitted) {
            uint64_t id = 0;
            int res = 0;
            do {
                rc = ring_->wait(id, res);
            } while (rc == -EINTR);
            if (rc < 0) break;
            ring_->seen();
            ledger_.on_cqe(id, (int32_t) res); // cancel CQEs mark a cancel fact, never a completion
            if ((id & kCancelTag) != 0) continue; // a cancel completion is not an original
            if (id >= (uint64_t) submitted || finished[id]) continue; // duplicate: never delivered twice
            finished[id] = true;
            ++finalized;
            done((int) id, (long long) res);
#ifdef BMOE_TEST_SEAMS
            ++reaped_;
            --in_flight_;
            if (res < 0) ++failed_; else ++completed_;
#endif
        }
        if (finalized < submitted) {
            broken_ = true;
            // Ask the kernel to cancel what has not completed, then keep draining. A cancel
            // completion never stands in for the original: only the original is final.
            for (uint64_t id = 0; id < (uint64_t) submitted; ++id) {
                if (finished[id] || !ring_->has_sqe()) continue;
                ring_->prep_cancel(id, kCancelTag | id);
                ledger_.request_cancel((uint8_t) id);
            }
            int cs;
            do {
                cs = ring_->submit();
            } while (cs == -EINTR);
            (void) cs; // a refused cancel is fine: the original still completes on its own
            while (finalized < submitted) {
                uint64_t id = 0;
                int res = 0;
                do {
                    rc = ring_->wait(id, res);
                } while (rc == -EINTR);
                if (rc < 0) break; // cannot prove the end: the caller must not free the buffers
                ring_->seen();
                ledger_.on_cqe(id, (int32_t) res);
                if ((id & kCancelTag) != 0) continue;
                if (id >= (uint64_t) submitted || finished[id]) continue;
                finished[id] = true;
                ++finalized;
                done((int) id, (long long) res);
#ifdef BMOE_TEST_SEAMS
                ++reaped_;
                --in_flight_;
                if (res < 0) ++failed_; else ++completed_;
#endif
            }
            if (finalized < submitted) poisoned_ = true; // latched: the buffers stay uncertain
            return false;
        }
        return true;
    }

    bool pending_snapshot(PendingLedger & out) const override {
        out = ledger_;
        return true;
    }

#ifdef BMOE_TEST_SEAMS
    DepthStats test_depth() const override {
        DepthStats s;
        s.submitted = submitted_;
        s.completed = completed_;
        s.failed = failed_;
        s.reaped = reaped_;
        s.max_in_flight = max_in_flight_;
        return s;
    }
#endif

private:
    std::unique_ptr<Ring> ring_;
    // Identity and state of every request this ring sent to the kernel. It travels with the ring
    // into quarantine, where it records what is still owed.
    PendingLedger ledger_;
    bool broken_ = false; // a submit or wait failed: never touch this ring again
    bool poisoned_ = false; // terminal drain failure: the kernel may still own the buffers
#ifdef BMOE_TEST_SEAMS
    long long submitted_ = 0, completed_ = 0, failed_ = 0, reaped_ = 0, in_flight_ = 0, max_in_flight_ = 0;
#endif
};

} // namespace

std::unique_ptr<AsyncIOReader> make_uring_async_io_reader() {
    return std::unique_ptr<AsyncIOReader>(new UringReader());
}

// One page each for the SQ and CQ rings (kDepth is tiny enough that neither exceeds one) and a
// page for the SQE array, plus the array itself if a page cannot hold it. The kernel may share
// the SQ/CQ mapping (SINGLE_MMAP), but that is only known after init, so the bound assumes the
// worst case of two separate mappings. Measured: 8192 actual VA for kDepth = 4 at 4 KiB pages
// (one shared ring page + one SQE page), so this 12288 bound is conservative, never short.
size_t uring_async_io_ring_mapping_bound() {
    const size_t page = pio::vm_page();
    const size_t sqe_bytes = (size_t) kDepth * sizeof(io_uring_sqe);
    return 2 * page + ((sqe_bytes + page - 1) / page) * page;
}

#ifdef BMOE_TEST_SEAMS
std::unique_ptr<AsyncIOReader> make_uring_async_io_reader_for_test(std::unique_ptr<Ring> ring) {
    return std::unique_ptr<AsyncIOReader>(new UringReader(std::move(ring)));
}

std::unique_ptr<Ring> make_uring_ring_for_test() {
    std::unique_ptr<RealRing> ring(new RealRing());
    if (!ring->ready()) return nullptr;
    return ring;
}
#endif

} // namespace bmoe

#endif // __linux__ && !__ANDROID__ && BMOE_HAVE_IO_URING
