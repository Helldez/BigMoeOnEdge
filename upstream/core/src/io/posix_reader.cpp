// Portable backend: plain positioned reads on the calling lane thread.
//
// Always compiled. It is the POSIX lane implementation and the dispatcher between it and the
// io_uring reader in a build that found liburing (io_uring_reader.cpp). On every other platform
// it is the only implementation.
#include "async_io.h"
#include "uring_ring.h"

namespace bmoe {
namespace {

class PosixReader final : public AsyncIOReader {
public:
    bool available() const override { return true; }
    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        for (int i = 0; i < n; ++i) {
            long long moved = 0;
            while (moved < (long long) ops[i].len) {
                const long long got = pio::pread_at(fd, (char *) ops[i].buf + moved, ops[i].len - (size_t) moved,
                                                   ops[i].off + (uint64_t) moved);
                if (got <= 0) {
                    done(i, -1);
                    return true;
                }
                moved += got;
            }
            done(i, moved);
        }
        return true;
    }
};

} // namespace

// The io_uring reader exists only where liburing was found (io_uring_reader.cpp's own guard).
#if defined(__linux__) && !defined(__ANDROID__) && defined(BMOE_HAVE_IO_URING)
#define BMOE_HAS_URING_READER 1
#endif

std::unique_ptr<AsyncIOReader> make_posix_async_io_reader() {
    return std::unique_ptr<AsyncIOReader>(new PosixReader());
}

// The one place the backend is chosen at run time. IoUring never degrades to POSIX here: a build
// without it returns null so the caller can refuse the run with a clear message.
std::unique_ptr<AsyncIOReader> make_async_io_reader(IoBackend backend) {
    if (backend == IoBackend::Posix) return make_posix_async_io_reader();
#if defined(BMOE_HAS_URING_READER)
    if (backend == IoBackend::IoUring || backend == IoBackend::Auto) return make_uring_async_io_reader();
#else
    if (backend == IoBackend::IoUring) return nullptr; // requested, not built
#endif
    return make_posix_async_io_reader(); // Auto in a build with no ring
}

std::unique_ptr<AsyncIOReader> make_async_io_reader() { return make_async_io_reader(IoBackend::Auto); }

size_t async_io_ring_mapping_bound(IoBackend backend) {
#if defined(BMOE_HAS_URING_READER)
    if (backend == IoBackend::IoUring || backend == IoBackend::Auto) return uring_async_io_ring_mapping_bound();
#else
    (void) backend;
#endif
    return 0; // the POSIX backend has no ring: nothing to reserve for quarantine
}

size_t async_io_ring_mapping_bound() { return async_io_ring_mapping_bound(IoBackend::Auto); }

#ifdef BMOE_TEST_SEAMS
// The test seams mean "the real io_uring reader over a caller-supplied ring", so they follow the
// io_uring implementation wherever it was built, whatever the production default is.
std::unique_ptr<AsyncIOReader> make_async_io_reader_for_test(std::unique_ptr<Ring> ring) {
#if defined(BMOE_HAS_URING_READER)
    return make_uring_async_io_reader_for_test(std::move(ring));
#else
    (void) ring;
    return nullptr; // no ring to fake on this platform
#endif
}
std::unique_ptr<Ring> make_ring_for_test() {
#if defined(BMOE_HAS_URING_READER)
    return make_uring_ring_for_test();
#else
    return nullptr; // no io_uring backend on this platform
#endif
}
#endif

} // namespace bmoe
