// A platform-neutral handle for asynchronous, cache-bypassing reads.
//
// The expert reader hands a few aligned read requests to one of these and copies
// each slice as its completion arrives, so the next read is already in flight
// while the CPU copies the previous one. The implementations:
//
//   io_uring_reader.cpp  Linux (not Android): io_uring, when the kernel and the
//                        runtime allow it. Guarded by __linux__ && !__ANDROID__ and
//                        BMOE_HAVE_IO_URING, which CMake defines only when liburing
//                        was found.
//   posix_reader.cpp     everywhere else (Windows, macOS, Android, BSD): plain
//                        pread, which is exactly what the reader did before, so
//                        nothing regresses where no asynchronous submission exists.
//
// Windows IOCP is deliberately not wired in yet. An overlapped-handle
// implementation cannot be compiled or tested from this Linux tree, and a blind
// Windows path is precisely what would break that build; the factory returns the
// portable reader there until a Windows host can verify it.
#pragma once

#include "platform_io.h"
#include "pending_ledger.h"
#include "uring_ring.h"

#include "bmoe/config.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace bmoe {

struct AsyncReadOp {
    void * buf;   // destination, aligned to the direct granule
    size_t len;   // aligned length
    uint64_t off; // aligned file offset
};

class AsyncIOReader {
public:
    virtual ~AsyncIOReader() = default;
    // Whether this reader can actually submit asynchronously on this host.
    virtual bool available() const = 0;
    // Whether this reader can no longer prove that the kernel is done with the buffers of a
    // submitted request (a terminal drain failure). Latched: once true it never goes back, so
    // a caller can never reuse the reader as if it were safe. A broken ring that drained
    // completely is NOT poisoned.
    virtual bool poisoned() const { return false; }

    // Submit every op on `fd`, calling done(i, result) as each completes (result = bytes
    // moved, or -1 on error), in completion order. Returns false when the submission
    // itself failed; the caller then falls back to the synchronous read path.
    virtual bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                        const std::function<void(int, long long)> & done) = 0;

    // The mapped bytes of this reader's ring, 0 where the backend has no ring (the portable
    // pread reader). Read once after construction to check the ring against the quarantine
    // reservation made before it existed.
    virtual size_t ring_mapping_bytes() const { return 0; }
    // Hands the ring over for quarantine. A poisoned reader is the only one that returns one:
    // the kernel may still own its memory, so it must outlive the reader. After a non-null
    // return the reader no longer owns the ring and its destructor must not tear it down.
    virtual std::unique_ptr<Ring> take_ring_for_quarantine() { return nullptr; }
    // Copies the pending-request ledger (Stage 2L): what this ring sent to the kernel and what is
    // still owed. Taken at close, before the reader is destroyed, and kept with the quarantine.
    // False for a backend that keeps no ledger (the portable pread path).
    virtual bool pending_snapshot(PendingLedger & /*out*/) const { return false; }

#ifdef BMOE_TEST_SEAMS
    // Test only: submission-depth counters. Zero for a backend that does not report them, so a
    // test can tell "not measured" from "depth 0".
    struct DepthStats {
        long long submitted = 0;
        long long completed = 0;
        long long failed = 0;
        long long reaped = 0;
        long long max_in_flight = 0;
    };
    virtual DepthStats test_depth() const { return {}; }
#endif
};

#ifdef BMOE_TEST_SEAMS
class Ring;
// Test only: the real io_uring reader over a caller-supplied ring (a deterministic fake).
// Null where this build has no io_uring backend.
std::unique_ptr<AsyncIOReader> make_async_io_reader_for_test(std::unique_ptr<Ring> ring);
// Test only: the real io_uring ring with no reader around it, so a test can own CQ consumption
// directly (RealRing::peek/wait/seen on a real kernel). Null where this build has no io_uring
// backend. The ring fd stays open until the returned object is destroyed.
std::unique_ptr<Ring> make_ring_for_test();
#endif

std::unique_ptr<AsyncIOReader> make_async_io_reader();

// Backend-explicit form. IoUring returns null when this build has no io_uring reader, so a caller
// that requested it fails loudly instead of being served POSIX silently. Auto is "io_uring where
// built, POSIX otherwise" and is the default of the no-argument overload above.
std::unique_ptr<AsyncIOReader> make_async_io_reader(IoBackend backend);

// A conservative upper bound on one ring's mapped virtual bytes, computed before any ring
// exists so the quarantine budget can be reserved first. 0 where this backend has no ring
// (the portable pread reader). The real mapping is checked against it after init.
size_t async_io_ring_mapping_bound();
size_t async_io_ring_mapping_bound(IoBackend backend);

#if defined(__linux__) && !defined(__ANDROID__) && defined(BMOE_HAVE_IO_URING)
// Internal to bmoe_core: the io_uring implementations, dispatched by posix_reader.cpp.
std::unique_ptr<AsyncIOReader> make_uring_async_io_reader();
size_t uring_async_io_ring_mapping_bound();
#ifdef BMOE_TEST_SEAMS
std::unique_ptr<AsyncIOReader> make_uring_async_io_reader_for_test(std::unique_ptr<Ring> ring);
std::unique_ptr<Ring> make_uring_ring_for_test();
#endif
#endif

} // namespace bmoe
