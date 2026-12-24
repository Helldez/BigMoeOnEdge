#include "file_reader.h"
#include "async_io.h"
#include "bmoe/log.h"
#include "quarantine_manager.h"
#include "quarantine_runtime.h"
#include "uring_ring.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <system_error>
#include <vector>

namespace bmoe {

using clock_t_ = std::chrono::steady_clock;

// Out of line with the destructor: async_io_ holds an incomplete type in the header.
FileReader::FileReader() = default;

#ifdef BMOE_TEST_SEAMS
std::unique_ptr<AsyncIOReader> (*FileReader::async_io_factory_for_test_)() = nullptr;

void FileReader::set_async_io_factory_for_test(std::unique_ptr<AsyncIOReader> (*factory)()) {
    async_io_factory_for_test_ = factory;
}

void FileReader::set_async_io_for_test(int lane, std::unique_ptr<AsyncIOReader> reader) {
    if (lane < 0) return;
    if ((size_t) lane >= async_io_.size()) async_io_.resize((size_t) lane + 1);
    async_io_[(size_t) lane] = std::move(reader);
}
#endif

FileReader::~FileReader() {
    close();
}

bool FileReader::open(const std::string & path, int lanes, bool direct, size_t max_read, IoBackend backend) {
    // Held for the whole open: a read or close that arrives meanwhile is serialized behind it
    // instead of seeing a half-built reader. A read is refused either way (state != Open).
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    if (lifecycle_ != Lifecycle::Closed) return false;
    // Recorded after the guard: a refused call must not overwrite what reopen() replays.
    path_ = path;
    lanes_ = lanes;
    direct_req_ = direct;
    max_read_ = max_read;
    async_backend_ = backend;
    direct_ = direct;
    const int n = lanes < 1 ? 1 : lanes;

    pio::fd_t primary = pio::open_read(path.c_str(), direct, &direct_); // direct_ := the open's real outcome
    if (!pio::fd_ok(primary) && direct) { // the platform refused the direct open outright — try buffered
        direct_ = false;
        primary = pio::open_read(path.c_str(), false);
    }
    if (!pio::fd_ok(primary)) {
        log_printf(LogLevel::Error, "open %s failed", path.c_str());
        return false;
    }
    fsize_ = pio::file_size(primary);
    // Asked of the descriptor the reads will use, so the granule is the one for the filesystem this
    // path is actually on. Asked even when the read is buffered: it is also what the storage probe
    // reports, and the question costs one stat.
    const size_t stated = pio::direct_alignment(primary);
    align_reported_ = stated != 0;
    align_ = align_reported_ ? stated : pio::direct_align_fallback;
    // A window starts up to one granule before the read and ends up to one granule after it.
    const size_t bounce_cap = max_read + 2 * align_;

    // The read mechanics follow the platform's direct MODE, not the direct FACT: O_DIRECT and
    // FILE_FLAG_NO_BUFFERING reject unaligned windows and need the bounce and the buffered tail fd;
    // Apple's F_NOCACHE is a caching hint, so an uncached reader there keeps plain preads.
    aligned_reads_ = direct_ && pio::direct_needs_alignment();

    // Verify O_DIRECT actually returns correct bytes on this storage. On some emulated / FUSE-backed
    // volumes (e.g. an app-private dir under /storage/emulated) the open SUCCEEDS but direct reads
    // return garbage, silently corrupting weights → nonsense output. Compare one aligned block read
    // directly against the same block read buffered; on any mismatch, fall back to buffered I/O for
    // this file. On real filesystems (adb-pushed models, desktop) the two match and O_DIRECT is kept.
    if (aligned_reads_ && fsize_ >= (uint64_t) align_) {
        uint64_t voff = (fsize_ / 2) & ~(uint64_t) (align_ - 1);
        if (voff + align_ > fsize_) voff = 0;
        void * dbuf = pio::alloc_aligned(align_, align_);
        pio::fd_t vfd = pio::open_read(path.c_str(), false);
        if (dbuf && pio::fd_ok(vfd)) {
            std::vector<char> bbuf(align_);
            const long long want = (long long) align_;
            const long long gd = pio::pread_at(primary, dbuf, align_, voff);
            const long long gb = pio::pread_at(vfd, bbuf.data(), align_, voff);
            const bool bad = gd != want || gb != want || std::memcmp(dbuf, bbuf.data(), align_) != 0;
            if (bad) {
                log_printf(LogLevel::Warn, "O_DIRECT returns wrong data on this storage — using buffered I/O");
                direct_ = false;
                pio::close_fd(primary);
                primary = pio::open_read(path.c_str(), false);
            }
        }
        if (dbuf) pio::aligned_free(dbuf);
        if (pio::fd_ok(vfd)) pio::close_fd(vfd);
        if (!pio::fd_ok(primary)) {
            log_printf(LogLevel::Error, "reopen after O_DIRECT check failed");
            return false;
        }
        aligned_reads_ = aligned_reads_ && direct_; // a verify downgrade reverts the mechanics too
    }

    // A private fd + bounce per lane so concurrent reads never contend. Lane 0 inherits the fd already
    // opened (and verified) above; the rest open their own.
    fds_.assign(n, pio::fd_invalid);
    fds_buf_.assign(n, pio::fd_invalid);
    bounces_.assign(n, nullptr);
    bounce_sz_.assign(n, 0);
    for (int lane = 0; lane < n; ++lane) {
        fds_[lane] = (lane == 0) ? primary : pio::open_read(path.c_str(), direct_);
        fds_buf_[lane] = aligned_reads_ ? pio::open_read(path.c_str(), false) : pio::fd_invalid;
        if (!pio::fd_ok(fds_[lane])) {
            log_printf(LogLevel::Error, "lane %d open failed", lane);
            close_resources();
            return false;
        }
        // Not fatal — the buffered fd is only needed for a read that runs into a sub-alignment EOF
        // tail, which expert slices never do. But say so here, where the cause (fd pressure) is still
        // visible, rather than leaving a later tail read to fail with an unexplained EINVAL.
        if (aligned_reads_ && !pio::fd_ok(fds_buf_[lane]))
            log_printf(LogLevel::Warn, "lane %d buffered tail fd unavailable — EOF-tail reads will fail", lane);
        // No bounce where reads stay plain (Apple F_NOCACHE): a per-lane aligned reservation next to
        // the expert cache would buy nothing there.
        bounces_[lane] = aligned_reads_ ? pio::alloc_aligned(align_, bounce_cap) : nullptr;
        if (aligned_reads_ && !bounces_[lane]) {
            log_printf(LogLevel::Error, "lane %d bounce alloc failed", lane);
            close_resources();
            return false;
        }
        bounce_sz_[lane] = aligned_reads_ ? bounce_cap : 0;
    }
    // Asynchronous submission where this platform has one, one ring per lane (a ring is not
    // safe for concurrent submitters). A reader that reports unavailable (no io_uring on this
    // kernel or sandbox) leaves the synchronous path below exactly as it was.
    //
    // With quarantine hooks wired, the reservation happens BEFORE any ring exists: it is the
    // capacity that lets a poisoned lane hand its ring over later. The ring's actual mapping
    // is checked against that reservation right after init; an excess tears every ring down
    // (no I/O has run yet) and falls back to the synchronous path, which cannot leave a
    // kernel-owned buffer behind. No limits are chosen here: the front-end owns them.
    const bool require_uring = backend == IoBackend::IoUring;
    if (require_uring && !aligned_reads_) {
        log_printf(LogLevel::Error,
                   "io_uring was requested but this open has no aligned direct path: keep {o-direct} on, or use "
                   "{io-backend=posix}");
        close_resources();
        return false;
    }
    bool async_allowed = aligned_reads_;
    bool reserved = false;
    const size_t ring_bound = async_allowed ? async_io_ring_mapping_bound(backend) : 0;
    if (require_uring && ring_bound == 0) {
        log_printf(LogLevel::Error,
                   "io_uring was requested but this build has no io_uring reader (it was built without "
                   "liburing): use {io-backend=posix}");
        close_resources();
        return false;
    }
    // The runtime is bound and PINNED before reserving: configure() takes the same process mutex,
    // so it can neither replace nor disable it between the snapshot and the reservation, nor
    // while the leases exist (Stage 2U, F-01). Null means quarantine is disabled (the default).
    // With no ring backend there is nothing to pin and the runtime is only observed.
    if (ring_bound > 0) {
        if (!quarantine_explicit_) quarantine_ = QuarantineRuntime::process_pinned();
        else if (quarantine_) QuarantineRuntime::pin(quarantine_);
        quarantine_pinned_ = quarantine_ != nullptr;
    } else if (!quarantine_explicit_ && !quarantine_) {
        quarantine_ = QuarantineRuntime::process();
    }
    QuarantineHooks * const hooks = quarantine_ ? quarantine_->hooks() : nullptr;
    if (async_allowed && hooks && ring_bound > 0) {
        {
            std::vector<quarantine::Request> reqs((size_t) n);
            for (int lane = 0; lane < n; ++lane) {
                reqs[(size_t) lane].bounce_bytes = bounce_sz_[(size_t) lane];
                reqs[(size_t) lane].ring_mapping_bytes = ring_bound;
                reqs[(size_t) lane].rings = 1;
                reqs[(size_t) lane].fds = 1;
            }
            lane_leases_.clear();
            lane_leases_.resize((size_t) n);
            reserved = hooks->reserve(reqs.data(), (size_t) n, lane_leases_.data());
            if (!reserved) {
                // No lease was taken: do not keep configure() blocked by a pin.
                if (quarantine_pinned_) {
                    quarantine_->unpin();
                    quarantine_pinned_ = false;
                }
                quarantine_->note_rejection();
                if (!quarantine_->limits_valid()) {
                    log_printf(LogLevel::Error,
                               "invalid quarantine limits ({quarantine-max-entries} above the registry capacity) "
                               "- asynchronous reads off");
                } else {
                    // Say which limit refused: a silent performance fallback is not acceptable.
                    const quarantine::Stats st = quarantine_->stats().budget;
                    const quarantine::Limits & lim = quarantine_->limits();
                    const char * why = ((uint32_t) n > lim.max_entries || st.free_entries < (uint32_t) n) ? "entries"
                                       : (st.rings + (uint32_t) n > lim.max_rings)                   ? "rings"
                                       : (st.fds + (uint32_t) n > lim.max_fds)                       ? "fds"
                                                                                                   : "bytes";
                    log_printf(LogLevel::Warn,
                               "quarantine budget exhausted (%s): %d lanes - asynchronous reads off", why, n);
                }
                async_allowed = false;
                if (require_uring) {
                    // An explicit io_uring request is never downgraded.
                    close_resources();
                    return false;
                }
            }
        }
    }
    if (async_allowed) {
        async_io_.resize(n);
        bool mapping_overflow = false;
        bool async_failed = false;
        size_t admitted_bytes = 0;
        for (int lane = 0; lane < n; ++lane) {
#ifdef BMOE_TEST_SEAMS
            async_io_[lane] =
                async_io_factory_for_test_ ? async_io_factory_for_test_() : make_async_io_reader(backend);
#else
            async_io_[lane] = make_async_io_reader(backend);
#endif
            if (async_io_[lane] && !async_io_[lane]->available()) {
                if (require_uring) async_failed = true;
                async_io_[lane].reset();
            }
            if (!async_io_[lane]) {
                if (reserved) lane_leases_[(size_t) lane] = quarantine::Lease();
                continue;
            }
            if (reserved) {
                const size_t actual = async_io_[lane]->ring_mapping_bytes();
                if (actual > ring_bound) {
                    mapping_overflow = true; // the reservation does not cover this ring
                    continue;
                }
                if (actual > 0) {
                    lane_leases_[(size_t) lane].activate();
                    quarantine_->note_ring_admitted(actual);
                    admitted_bytes += actual;
                } else {
                    lane_leases_[(size_t) lane] = quarantine::Lease(); // no ring to quarantine
                }
            }
        }
        if (mapping_overflow || async_failed) {
            // Nothing was submitted yet: destroying these rings is safe. Never keep a ring the
            // reservation does not cover, and never mix it into the synchronous path.
            if (admitted_bytes > 0) quarantine_->note_ring_gone(admitted_bytes);
            async_io_.clear();
            for (quarantine::Lease & l : lane_leases_) l = quarantine::Lease();
            if (mapping_overflow)
                log_printf(LogLevel::Error,
                           "ring mapping exceeds its quarantine reservation - asynchronous reads off");
            else
                log_printf(LogLevel::Error,
                           "io_uring was requested but a lane's ring could not be initialized - failing instead of "
                           "falling back");
            if (require_uring) {
                close_resources();
                return false;
            }
        }
    }
    {
        int ring_lanes = 0;
        for (const std::unique_ptr<AsyncIOReader> & r : async_io_)
            if (r && r->ring_mapping_bytes() > 0) ++ring_lanes;
        if (async_io_.empty())
            log_printf(LogLevel::Info, "async I/O: synchronous (%d lanes, no lane reader)", n);
        else if (ring_lanes > 0)
            log_printf(LogLevel::Info, "async I/O: io_uring (%d of %d lanes with a ring)", ring_lanes, n);
        else
            log_printf(LogLevel::Info, "async I/O: posix (%d lanes, no ring)", n);
    }
    lane_poisoned_.assign((size_t) n, 0);
    lifecycle_ = Lifecycle::Open; // publish the fully built reader to read()
    return true;
}

bool FileReader::begin_read(int lane) {
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    if (lifecycle_ != Lifecycle::Open) return false; // closed, closing, or never opened
    // Every per-lane vector is sized by a successful open(). Check them all before read()
    // indexes any of them: a bad lane is an error, never an out-of-bounds access.
    if (lane < 0 || (size_t) lane >= fds_.size() || (size_t) lane >= fds_buf_.size() ||
        (size_t) lane >= bounces_.size() || (size_t) lane >= bounce_sz_.size())
        return false;
    ++in_flight_;
    return true;
}

void FileReader::end_read() {
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    if (in_flight_ > 0) --in_flight_;
    if (in_flight_ == 0) drained_.notify_all();
}

long long FileReader::read(int lane, void * dst, uint64_t off, uint64_t nbytes) {
    if (nbytes == 0) return 0; // no-op: touches nothing, so it stays valid after close
    if (!begin_read(lane)) {
        log_printf(LogLevel::Error, "read on lane %d refused: reader closed or closing, or lane out of range", lane);
        return -1;
    }
    ReadScope read_scope(*this); // ends the read on every return below
    const pio::fd_t fd = fds_[lane];
    if ((size_t) lane < lane_poisoned_.size() && lane_poisoned_[(size_t) lane]) {
        log_printf(LogLevel::Error, "read on a poisoned lane %d refused", lane);
        return -1;
    }

    // Every caller asks for bytes a gguf header says the file holds. A range that ends past the end
    // of the file is a header pointing outside it (a truncated download, a damaged shard): an error,
    // never a short read the caller would take for weights, nor a window padded with whatever the
    // bounce held before. Written so off + nbytes cannot overflow.
    if (fsize_ && (off > fsize_ || nbytes > fsize_ - off)) {
        log_printf(LogLevel::Error, "read of %llu bytes at %llu runs past the end of %s (%llu bytes)",
                   (unsigned long long) nbytes, (unsigned long long) off, path_.c_str(), (unsigned long long) fsize_);
        return -1;
    }

    // Plain reads: no alignment constraint, so the bounce buys nothing. Read straight into the
    // caller's memory. This is the path for any reader whose direct mode imposes no alignment — the
    // fallback after a refused open or a failed open-time verify, and Apple's F_NOCACHE, which is
    // uncached without being an I/O mode. It must not also pay an extra copy of every byte plus a
    // leading partial-block over-read just to share the mechanics O_DIRECT needs.
    if (!aligned_reads_) {
        const uint64_t end = off + nbytes; // inside the file: checked above
        const auto t0 = clock_t_::now();
        for (uint64_t a = off; a < end;) {
            long long got = pio::pread_at(fd, (char *) dst + (a - off), (size_t) (end - a), a);
            if (got <= 0) {
                log_printf(LogLevel::Error, "pread failed at %llu", (unsigned long long) a);
                return -1;
            }
            a += (uint64_t) got;
        }
        const auto t1 = clock_t_::now();
        syscall_ns_.fetch_add((long long) std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        const long long moved = (long long) (end - off);
        read_bytes_.fetch_add(moved);
        return moved; // no aligned window here: what was asked for is what was pulled
    }

    const uint64_t a0 = off & ~(uint64_t) (align_ - 1);
    const uint64_t a1 = (off + nbytes + align_ - 1) & ~(uint64_t) (align_ - 1);
    const size_t len = (size_t) (a1 - a0);
    if (bounce_sz_[lane] < len) {
        // A lane with an asynchronous reader may be quarantined, and its bounce was reserved at
        // the size open() allocated: growing it here would own more memory than the budget
        // accounts, and a later poisoning would hand the excess over unaccounted. max_read
        // covers every read a caller declared; a larger window is refused, never allocated
        // first. Without quarantine the historical growth stays.
        if (quarantine_ && (size_t) lane < async_io_.size() && async_io_[lane]) {
            log_printf(LogLevel::Error,
                       "read window %zu exceeds the quarantined bounce capacity %zu on lane %d - refused",
                       len, bounce_sz_[lane], lane);
            return -1;
        }
        // Clear the size BEFORE the allocation: on failure the lane must look empty, not keep
        // advertising the freed buffer's capacity — a later smaller read would skip the realloc and
        // pread into a null pointer, turning one transient OOM into a permanently dead lane.
        if (bounces_[lane]) pio::aligned_free(bounces_[lane]);
        bounces_[lane] = nullptr;
        bounce_sz_[lane] = 0;
        bounces_[lane] = pio::alloc_aligned(align_, len);
        if (!bounces_[lane]) {
            log_printf(LogLevel::Error, "bounce realloc %zu failed", len);
            return -1;
        }
        bounce_sz_[lane] = len;
    }
    char * b = (char *) bounces_[lane];
    const pio::fd_t fd_buf = fds_buf_[lane];
    // The aligned window may round past the end of the file; the request itself does not.
    const uint64_t read_end = (fsize_ && a1 > fsize_) ? fsize_ : a1;
    const uint64_t bulk_end = read_end & ~(uint64_t) (align_ - 1);

    const auto t0 = clock_t_::now();
    // Copy the part of one completed read window that the request wants.
    const auto copy_range = [&](uint64_t h0, uint64_t h1) {
        const uint64_t c0 = std::max<uint64_t>(h0, off);
        const uint64_t c1 = std::min<uint64_t>(h1, off + nbytes);
        if (c1 > c0) std::memcpy((char *) dst + (c0 - off), b + (c0 - a0), (size_t) (c1 - c0));
    };
    // Asynchronous path: split the aligned bulk into as many parts as the ring holds, submit
    // them together, and copy each part as it completes. Falls back to the plain loop whenever
    // submission is refused.
    bool copied_async = false;
    const uint64_t bulk_len = bulk_end - a0;
    constexpr int kParts = 4; // the ring's depth: all four are in flight at once
    if (lane < (int) async_io_.size() && async_io_[lane] && bulk_len >= kParts * (uint64_t) align_ &&
        bulk_len % (uint64_t) align_ == 0) {
        const uint64_t step = (bulk_len / kParts) & ~(uint64_t) (align_ - 1);
        uint64_t part[kParts + 1];
        for (int i = 0; i < kParts; ++i)
            part[i] = a0 + step * (uint64_t) i;
        part[kParts] = bulk_end; // the remainder rides on the last part
        AsyncReadOp ops[kParts];
        for (int i = 0; i < kParts; ++i)
            ops[i] = {b + (part[i] - a0), (size_t) (part[i + 1] - part[i]), part[i]};
        bool op_failed = false;
        const bool submitted = async_io_[lane]->submit(fd, ops, kParts, [&](int i, long long got) {
            if (got <= 0) {
                op_failed = true;
                return;
            }
            const uint64_t h0 = part[i];
            const uint64_t want = part[i + 1] - part[i];
            uint64_t done = (uint64_t) got;
            // A short completion leaves part of the window unfilled: finish it here, retrying
            // until every requested byte arrived (a read cut short is not an error). A failed
            // retry is an error, never a partially filled window handed to the caller.
            while (done < want) {
                const long long more = pio::pread_at(fd, b + (h0 - a0) + done, (size_t) (want - done), h0 + done);
                if (more <= 0) {
                    op_failed = true;
                    return;
                }
                done += (uint64_t) more;
            }
            copy_range(h0, h0 + want);
        });
        if (submitted) {
            if (op_failed) {
                log_printf(LogLevel::Error, "asynchronous read failed at %llu", (unsigned long long) a0);
                return -1;
            }
            copied_async = true;
        } else if (async_io_[lane]->poisoned()) {
            // The reader could not prove the end of the kernel's access to the bounce buffer:
            // this lane is done. Its buffer is quarantined, never reused or freed.
            lane_poisoned_[(size_t) lane] = 1;
            if (quarantine_) quarantine_->note_poisoned();
            log_printf(LogLevel::Error, "lane %d poisoned: terminal io_uring drain failure", lane);
            return -1;
        } else if (async_backend_ == IoBackend::IoUring) {
            // The caller asked for io_uring: a refused submission is a failure, never a quiet
            // continuation on the synchronous path.
            log_printf(LogLevel::Error,
                       "io_uring submission was refused on lane %d; not falling back to synchronous reads", lane);
            return -1;
        }
    }
    if (!copied_async) {
        for (uint64_t a = a0; a < bulk_end;) {
            long long got = pio::pread_at(fd, b + (a - a0), (size_t) (bulk_end - a), a);
            if (got <= 0) {
                log_printf(LogLevel::Error, "pread failed at %llu", (unsigned long long) a);
                return -1;
            }
            a += (uint64_t) got;
        }
    }
    if (bulk_end < read_end && !pio::fd_ok(fd_buf)) {
        // The O_DIRECT fd would reject the sub-alignment length outright; say what is actually wrong.
        log_printf(LogLevel::Error, "EOF tail at %llu needs the buffered fd, which failed to open",
                   (unsigned long long) bulk_end);
        return -1;
    }
    for (uint64_t a = bulk_end; a < read_end;) { // sub-alignment EOF tail via the buffered fd
        long long got = pio::pread_at(fd_buf, b + (a - a0), (size_t) (read_end - a), a);
        if (got <= 0) {
            log_printf(LogLevel::Error, "tail pread failed at %llu", (unsigned long long) a);
            return -1;
        }
        a += (uint64_t) got;
    }
    const auto t1 = clock_t_::now();
    syscall_ns_.fetch_add((long long) std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    if (copied_async) {
        // The bulk halves were copied on completion; only the sub-alignment EOF tail,
        // read after them, is still missing from the destination.
        copy_range(bulk_end, read_end);
    } else {
        std::memcpy(dst, b + (off - a0), (size_t) nbytes);
    }
    const long long window = (long long) (read_end - a0);
    read_bytes_.fetch_add(window);
    return window; // the aligned window pulled — what the effective bandwidth is judged against
}

bool FileReader::reopen() {
    if (!is_open()) return false;
    const std::string path = path_;
    const int lanes = lanes_;
    const bool direct = direct_req_;
    const size_t max_read = max_read_;
    const IoBackend backend = async_backend_;
    close();
    return open(path, lanes, direct, max_read, backend);
}

size_t FileReader::buffer_align() const {
    const size_t page = pio::vm_page();
    return align_ > page ? align_ : page;
}

bool FileReader::is_open() const {
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    return lifecycle_ == Lifecycle::Open;
}

int FileReader::lanes() const {
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    return (int) fds_.size();
}

void FileReader::close() {
    std::unique_lock<std::mutex> lk(lifecycle_mu_);
    if (lifecycle_ == Lifecycle::Closing) {
        // Another close already owns the teardown. Waiting for it is what makes a concurrent
        // second close (and the destructor racing a close) safe: it never touches the same fds,
        // bounces, leases or rings twice.
        drained_.wait(lk, [this] { return lifecycle_ == Lifecycle::Closed; });
        return;
    }
    lifecycle_ = Lifecycle::Closing; // even from Closed: a concurrent close must wait for us
    // New reads are refused from here on; every read admitted before must return before any
    // resource it uses is closed or freed. drained_ releases the mutex while waiting, so a read
    // can always finish its end_read().
    drained_.wait(lk, [this] { return in_flight_ == 0; });
    try {
        close_resources();
    } catch (...) {
        // A failed teardown must not leave a second close waiting forever: publish the state
        // anyway (a later close retries on the remaining resources) and rethrow.
        lifecycle_ = Lifecycle::Closed;
        lk.unlock();
        drained_.notify_all();
        throw;
    }
    lifecycle_ = Lifecycle::Closed;
    lk.unlock();
    drained_.notify_all(); // wake closes that waited for this teardown
}

void FileReader::close_resources() {
    // A poisoned lane's ring and bounce may still be owned by the kernel. Hand them - with the
    // lease that accounts for them - to the process-wide quarantine BEFORE the readers are
    // destroyed: async_io_.clear() below would otherwise tear the ring down first.
    QuarantineHooks * const hooks = quarantine_ ? quarantine_->hooks() : nullptr;
    for (size_t i = 0; i < async_io_.size(); ++i) {
        if (!async_io_[i]) continue;
        const size_t mapped = async_io_[i]->ring_mapping_bytes();
        const bool poisoned = i < lane_poisoned_.size() && lane_poisoned_[i];
        if (!poisoned) {
            // This ring is about to be destroyed by async_io_.clear(). Only a lane whose lease
            // was admitted is counted, so the gauge can never go negative.
            if (quarantine_ && mapped > 0 && i < lane_leases_.size() && lane_leases_[i].valid())
                quarantine_->note_ring_gone(mapped);
            continue;
        }
        QuarantineBundle bundle;
        bool adopted = false;
        try {
            bundle.ring = async_io_[i]->take_ring_for_quarantine();
            // The ledger is taken before the reader dies: what this ring sent and what it still owes.
            async_io_[i]->pending_snapshot(bundle.ledger);
            if (i < bounces_.size()) {
                bundle.bounce = bounces_[i];
                bundle.bounce_bytes = i < bounce_sz_.size() ? bounce_sz_[i] : 0;
                bounces_[i] = nullptr;
            }
            if (i < lane_leases_.size()) {
                bundle.lease = std::move(lane_leases_[i]);
                if (bundle.lease.valid() && bundle.lease.state() == quarantine::State::Reserved)
                    bundle.lease.activate();
                if (bundle.lease.valid() && !bundle.lease.quarantine())
                    log_printf(LogLevel::Error, "lane %zu: lease could not be quarantined", i);
                if (bundle.lease.valid()) {
                    bundle.ledger.lease_id = bundle.lease.id();
                    bundle.ledger.lease_generation = bundle.lease.generation();
                }
            }
            adopted = hooks && hooks->adopt(bundle);
        } catch (const std::system_error & e) {
            // A budget lock failure unwinds the transfer. The bundle still owns whatever was
            // moved into it, so keep it instead of letting its destructor drop the record.
            log_printf(LogLevel::Error, "lane %zu: quarantine transfer failed: %s", i, e.what());
        }
        if (adopted) {
            log_printf(LogLevel::Warn, "lane %zu quarantined: ring, bounce and lease retained", i);
            continue;
        }
        if (!bundle.ring && !bundle.bounce && !bundle.lease.valid()) {
            log_printf(LogLevel::Warn, "lane %zu: nothing to quarantine", i);
            continue;
        }
        // Adoption failed (no sink, no free entry, failed validation or a lock failure). The
        // bundle must not be dropped: keep the whole record in the manager's emergency store.
        // Best effort first, move a lease that is still Reserved/Active to Quarantined so even
        // destroying the record could never give the accounting back.
        if (hooks) {
            try {
                if (bundle.lease.valid()) {
                    if (bundle.lease.state() == quarantine::State::Reserved) bundle.lease.activate();
                    if (bundle.lease.state() == quarantine::State::Active) bundle.lease.quarantine();
                }
            } catch (const std::system_error &) {
                // The handle is retained below either way; nothing is released here.
            }
            if (hooks->retain_emergency(bundle)) {
                log_printf(LogLevel::Warn,
                           "lane %zu: quarantine adoption failed; bundle kept in emergency retention", i);
                continue;
            }
        }
        // Last resort: no sink, or the emergency store is full. Keep the historical
        // release-and-leak behaviour (the ring is released, never destroyed; the bounce is never
        // freed) but say loudly that the record is lost.
        log_printf(LogLevel::Error,
                   "lane %zu: quarantine adoption failed and emergency retention is unavailable or full "
                   "- ring released, bounce and ledger unreachable, lease record lost",
                   i);
    }
    async_io_.clear();
    // Prototype only, and off by default: with the gate on, one bounded non-blocking pass over the
    // stored bundles records any completions the rings still hold. It never frees or reclaims.
    if (quarantine_ && quarantine_->tracker_enabled()) {
        const TrackerTotals t = quarantine_->track_all_once();
        log_printf(LogLevel::Info,
                   "quarantine tracker: rings=%d cqes=%d originals=%d cancels=%d unknown=%d errors=%d", t.rings,
                   t.cqes, t.originals, t.cancels, t.unknown, t.errors);
    }
    for (pio::fd_t fd : fds_)
        if (pio::fd_ok(fd)) pio::close_fd(fd);
    for (pio::fd_t fd : fds_buf_)
        if (pio::fd_ok(fd)) pio::close_fd(fd);
    for (size_t i = 0; i < bounces_.size(); ++i) {
        if (i < lane_poisoned_.size() && lane_poisoned_[i]) {
            // Quarantined: the kernel may still own this buffer. Keep it for the rest of the
            // process rather than freeing it under a pending operation. Bounded by the lane count.
            bounces_[i] = nullptr;
            continue;
        }
        if (bounces_[i]) pio::aligned_free(bounces_[i]);
    }
    // Every lease whose lane was not poisoned gives its reservation back; the poisoned ones
    // live in the manager now.
    for (quarantine::Lease & l : lane_leases_) l = quarantine::Lease();
    lane_leases_.clear();
    lane_poisoned_.clear();
    fds_.clear();
    fds_buf_.clear();
    bounces_.clear();
    bounce_sz_.clear();
    // Every lease is adopted or released now: let configure() replace or disable the runtime
    // again. An implicit binding is dropped so a reopen re-snapshots the current process one.
    if (quarantine_pinned_ && quarantine_) {
        quarantine_->unpin();
        quarantine_pinned_ = false;
    }
    if (!quarantine_explicit_) quarantine_.reset();
}

bool FileReader::set_quarantine_runtime(std::shared_ptr<QuarantineRuntime> runtime) {
    std::lock_guard<std::mutex> lk(lifecycle_mu_);
    if (lifecycle_ != Lifecycle::Closed || quarantine_pinned_) {
        log_printf(LogLevel::Error, "quarantine runtime cannot be changed while the reader is open");
        return false;
    }
    quarantine_ = std::move(runtime);
    quarantine_explicit_ = quarantine_ != nullptr;
    return true;
}

} // namespace bmoe
