// A pooled, positioned file reader with optional cache-bypassing I/O (O_DIRECT on POSIX,
// FILE_FLAG_NO_BUFFERING on Windows, F_NOCACHE on Apple).
//
// One reader owns N lane fds and N bounce buffers, so N threads can read distinct byte ranges of the
// same file concurrently without contending. Where the platform's direct mode is an I/O mode that
// rejects unaligned access (O_DIRECT, NO_BUFFERING), a direct read aligns its window to the read
// alignment, pulls it into the lane's bounce buffer, and memcpy's the requested interior out — the
// mechanics those modes require. Apple's F_NOCACHE is not such a mode — a caching hint on the
// descriptor — so a direct reader there keeps ordinary pread semantics and skips the bounce
// entirely; see pio::direct_needs_alignment(). `direct` is a property of the reader, chosen by
// whoever opens it: the expert streamer and the dense-weights loader each construct their own, so
// one can bypass the page cache while the other does not — the two decisions are independent, not
// a shared global.
//
// The O_DIRECT request is verified once at open: on storage where a direct read returns garbage
// (some FUSE-backed emulated volumes) the reader silently falls back to buffered I/O for the file,
// so a caller never has to reason about the storage — it asks for direct and gets correct bytes.
// direct() reports the effective mode after all of that, which is what telemetry must print, not
// what the caller requested.
#pragma once

#include "bmoe/config.h"
#include "bmoe/quarantine_budget.h"
#include "platform_io.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace bmoe {

class AsyncIOReader;
class QuarantineRuntime;

// Lifetime: the object must outlive every call into it. read() and close() are safe against
// each other (the internal lifecycle guard below), but that guard cannot make destruction safe
// while another thread may still enter a method: an owner that destroys a reader while others
// may call read() must first guarantee that no new call starts. The engine does this by joining
// its I/O threads before clearing readers (ExpertStreamSource::shutdown, DeviceExpertArena).
class FileReader {
public:
    FileReader();
    ~FileReader();

    FileReader(const FileReader &) = delete;
    FileReader & operator=(const FileReader &) = delete;

    // Open `path` with `lanes` independent primary fds (+ a buffered fd per lane for the sub-alignment
    // EOF tail an alignment-constrained direct read cannot cover) and an aligned bounce per lane sized
    // for a read of up to `max_read` bytes (a larger read grows its lane's bounce). `direct` requests
    // cache bypass; it is verified and silently downgraded where the platform or the storage refuses
    // or mis-serves it — direct() then reports the effective mode. Reads align to the granule the
    // platform states for this file (pio::direct_alignment, asked of the descriptor just opened)
    // where the platform's direct mode demands it. Returns false on any open/alloc failure.
    bool open(const std::string & path, int lanes, bool direct, size_t max_read,
              IoBackend backend = IoBackend::Auto);
    // Tears the reader down. Safe against a concurrent read(): close refuses new reads as soon as
    // it starts, waits for every read already admitted to return, and only then closes fds, frees
    // bounces and destroys rings (a poisoned lane's ring and bounce still go to quarantine first).
    // Repeated and concurrent closes are safe: one performs the teardown, the others wait for it.
    // It may block behind in-flight I/O, but never while holding a lock a read needs to finish.
    void close();
    // Close every fd and open the same file again with the same lanes and bounce size; the alignment
    // is asked again of the new descriptor.
    // Exists for one reason: on Windows an unbuffered handle opened while the file had a live
    // section keeps serialising against it even after the section is gone, so once the model's
    // mapping is released the lanes must be reopened to read at the drive's rate (see
    // mapping_release.h). Not thread-safe: no read may be in flight on any lane. Accounting is kept.
    bool reopen();

    // Whether reads are admitted right now. False once close() has started, even before the
    // teardown finishes.
    bool is_open() const;
    bool direct() const { return direct_; } // the effective cache-bypass mode, not the request
    uint64_t file_size() const { return fsize_; }
    int lanes() const;
    // The granule this reader's direct windows are cut to: what the platform stated for the file, or
    // pio::direct_align_fallback where it said nothing - align_reported() tells the two apart, and
    // only a reported value is a fact about the storage.
    size_t align() const { return align_; }
    bool align_reported() const { return align_reported_; }
    // The alignment a caller's DESTINATION buffer for these reads should have: the read granule, and
    // never less than a page, so a buffer the vm_* calls later clip to pages holds whole pages.
    size_t buffer_align() const;

    // Read `nbytes` at file offset `off` into `dst`, on `lane` (0 <= lane < lanes()). Thread-safe
    // across distinct lanes — each has its own fd and bounce — and against close(): a read is
    // admitted only while the reader is open, and close() waits for it before freeing anything it
    // uses. One thread per lane: a lane's ring and poison latch are not shared (two reads on the
    // same lane are unsupported). Returns -1 once close() has started, or for a lane out of range.
    // Returns what was actually pulled from the drive — the aligned window (>= nbytes) where the
    // platform's direct mode requires one, exactly the requested bytes otherwise — which is what
    // the bandwidth must be judged against;
    // or -1 on I/O error or on a range that runs past the end of the file (all of `nbytes` is
    // written, or the read fails). A zero-length read is a no-op returning 0. The lane's bounce grows
    // if a windowed read needs more.
    long long read(int lane, void * dst, uint64_t off, uint64_t nbytes);

#ifdef BMOE_TEST_SEAMS
    // Test only: route one lane's asynchronous reads through `reader` (fault injection).
    // Never called by production code; the seam is compiled out of production builds.
    void set_async_io_for_test(int lane, std::unique_ptr<AsyncIOReader> reader);
    // Test only: the per-lane factory open() uses instead of make_async_io_reader().
    // Null restores the real factory.
    static void set_async_io_factory_for_test(std::unique_ptr<AsyncIOReader> (*factory)());
    static std::unique_ptr<AsyncIOReader> (*async_io_factory_for_test_)();
#endif

    // Optional process-wide quarantine accounting. open() attaches the process runtime when
    // none was set explicitly; a runtime set here is held by shared_ptr, so the reader keeps it
    // alive even if its creator is gone (no dangling hook). Wire it before open(): a call while
    // the reader is open is refused (false, logged), because the leases already taken belong to
    // the runtime in force at open. Null and no process runtime (the default) keeps the
    // pre-Stage-2B behaviour. Returns whether the runtime was changed.
    bool set_quarantine_runtime(std::shared_ptr<QuarantineRuntime> runtime);

    // Aggregate accounting since open, summed across lanes.
    long long read_bytes() const { return read_bytes_.load(std::memory_order_relaxed); }
    long long syscall_ns() const { return syscall_ns_.load(std::memory_order_relaxed); }

private:
    // Lifecycle guard for read() vs close(). A read is admitted only while Open and holds
    // in_flight_ until it returns; close() moves to Closing (no new reads), waits for
    // in_flight_ == 0, then tears down. The mutex is held only across the transitions: never
    // across a read's I/O, and never while close waits (drained_ releases it), so a read can
    // always finish and close cannot deadlock with one.
    enum class Lifecycle { Closed, Open, Closing };
    bool begin_read(int lane);
    void end_read();
    // The teardown half of close(): requires lifecycle_mu_ held and no read in flight (close()
    // calls it after draining, in state Closing; open()'s failure paths call it in state Closed,
    // where the mutex itself proves no read was admitted). No lifecycle transition happens here.
    void close_resources();
    // RAII: one admitted read holds the in-flight count for its whole duration, on every return.
    struct ReadScope {
        explicit ReadScope(FileReader & reader) : reader_(reader) {}
        ~ReadScope() { reader_.end_read(); }
        ReadScope(const ReadScope &) = delete;
        ReadScope & operator=(const ReadScope &) = delete;
        FileReader & reader_;
    };
    mutable std::mutex lifecycle_mu_;
    std::condition_variable drained_;
    Lifecycle lifecycle_ = Lifecycle::Closed;
    size_t in_flight_ = 0;

    std::vector<pio::fd_t> fds_;     // primary (cache-bypassing where achieved) per lane
    std::vector<pio::fd_t> fds_buf_; // buffered fallback per lane, for the sub-alignment EOF tail
    std::vector<void *> bounces_;
    // Per lane: its reader reported a terminal drain failure. The lane refuses new reads and
    // its bounce is never reused or freed (bounded quarantine, see close()).
    std::vector<uint8_t> lane_poisoned_;    std::vector<size_t> bounce_sz_;
    size_t align_ = pio::direct_align_fallback;
    bool align_reported_ = false;
    uint64_t fsize_ = 0;
    bool direct_ = false;        // cache bypass actually in effect for the fds (uncached descriptors),
                                 // after the open's own report and every fallback
    bool aligned_reads_ = false; // direct_ AND the platform's direct mode rejects unaligned reads —
                                 // gates the read mechanics: window rounding, bounce, buffered tail fd
    // What open() was asked for, so reopen() can ask for the same thing again. direct_ above is the
    // outcome, which a reopen must be free to reach on its own rather than inherit.
    std::string path_;
    int lanes_ = 0;
    bool direct_req_ = false;
    size_t max_read_ = 0;
    // What the async lanes were asked for; reopen() replays it so a backend never changes silently.
    IoBackend async_backend_ = IoBackend::Auto;
    // Asynchronous submission for the aligned read window, ONE per lane: an io_uring ring is
    // not safe for concurrent submitters, and lanes read in parallel by design. io_uring where
    // the platform and the kernel allow it, the portable pread path everywhere else (async_io.h).
    std::vector<std::unique_ptr<AsyncIOReader>> async_io_;
    // Quarantine accounting, one lease per lane that owns a ring (see set_quarantine_runtime).
    // A poisoned lane's lease is moved into its bundle at close and stays Quarantined for the
    // process lifetime; every other lease is released. Shared ownership: the runtime outlives
    // this reader if it must.
    std::shared_ptr<QuarantineRuntime> quarantine_;
    bool quarantine_explicit_ = false; // wired by the setter: never re-snapshot the process one
    bool quarantine_pinned_ = false;   // this reader holds a pin on quarantine_
    std::vector<quarantine::Lease> lane_leases_;
    std::atomic<long long> read_bytes_{0};
    std::atomic<long long> syscall_ns_{0};
};

} // namespace bmoe
