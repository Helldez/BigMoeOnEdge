// Files: descriptors, positioned reads, the page cache's copy of a file, and the alignment a cache-bypassing read must
// keep.
#include "pio_internal.h"

namespace bmoe::pio {

#if defined(_WIN32)

const fd_t fd_invalid = (void *) INVALID_HANDLE_VALUE;
bool fd_ok(fd_t fd) {
    return fd != (void *) INVALID_HANDLE_VALUE;
}

fd_t open_read(const char * path, bool direct, bool * effective_direct) {
    DWORD flags = FILE_ATTRIBUTE_NORMAL | (direct ? FILE_FLAG_NO_BUFFERING : 0);
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, flags, nullptr);
    if (effective_direct) *effective_direct = direct && fd_ok((fd_t) h);
    return (fd_t) h;
}

void close_fd(fd_t fd) {
    if (fd_ok(fd)) CloseHandle((HANDLE) fd);
}

long long pread_at(fd_t fd, void * buf, size_t count, uint64_t off) {
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (DWORD) (off & 0xFFFFFFFFull);
    ov.OffsetHigh = (DWORD) (off >> 32);
    // FILE_FLAG_NO_BUFFERING rejects a length that is not a multiple of the sector
    // size, so cap per-call length to a sector-aligned 1 GiB chunk (0x7FFFFFFF is odd).
    DWORD to_read = count > 0x40000000ull ? 0x40000000ul : (DWORD) count;
    DWORD got = 0;
    if (!ReadFile((HANDLE) fd, buf, to_read, &got, &ov)) {
        return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    }
    return (long long) got;
}

uint64_t file_size(fd_t fd) {
    LARGE_INTEGER sz;
    return GetFileSizeEx((HANDLE) fd, &sz) ? (uint64_t) sz.QuadPart : 0;
}

void drop_file_cache(const char * /*path*/) {
    // No posix_fadvise; the standby list is the system's to trim.
}
void drop_file_cache_range(const char * /*path*/, uint64_t /*offset*/, uint64_t /*size*/) {
    // As above.
}
bool drops_file_cache() {
    return false;
}

#else

const fd_t fd_invalid = -1;
bool fd_ok(fd_t fd) {
    return fd >= 0;
}

fd_t open_read(const char * path, bool direct, bool * effective_direct) {
#if defined(__APPLE__)
    // No O_DIRECT here (the shim above leaves it 0), so a direct request is an ordinary open plus
    // F_NOCACHE: ask the kernel not to keep this descriptor's pages. That is the whole of Apple's
    // uncached mode — a caching hint on the fd, not an I/O mode — so a refusal is a downgrade to
    // buffered for the caller to report, never a reason to fail a perfectly good descriptor.
    const fd_t fd = open(path, O_RDONLY | O_CLOEXEC);
    const bool ok = fd_ok(fd) && direct && fcntl(fd, F_NOCACHE, 1) == 0;
    if (effective_direct) *effective_direct = ok;
    return fd;
#else
    const fd_t fd = open(path, O_RDONLY | O_CLOEXEC | (direct ? O_DIRECT : 0));
    if (effective_direct) *effective_direct = direct && fd_ok(fd);
    return fd;
#endif
}

void close_fd(fd_t fd) {
    if (fd_ok(fd)) close(fd);
}

long long pread_at(fd_t fd, void * buf, size_t count, uint64_t off) {
    return (long long) pread(fd, buf, count, (off_t) off);
}

uint64_t file_size(fd_t fd) {
    // fstat rather than a seek pair: every consumer reads with pread, so the fd's file position is
    // never used — and mutating shared fd state to answer a question about the file is a trap waiting
    // for the first caller that does rely on the position.
    struct stat st;
    return fstat(fd, &st) == 0 && st.st_size > 0 ? (uint64_t) st.st_size : 0;
}

void drop_file_cache(const char * path) {
#if defined(__APPLE__)
    (void) path; // no posix_fadvise on Darwin
#else
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED); // advice only: a failure keeps the pages
    ::close(fd);
#endif
}
void drop_file_cache_range(const char * path, uint64_t offset, uint64_t size) {
#if defined(__APPLE__)
    (void) path, (void) offset, (void) size; // no posix_fadvise on Darwin
#else
    if (size == 0) return;
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    posix_fadvise(fd, (off_t) offset, (off_t) size, POSIX_FADV_DONTNEED); // advice only, as above
    ::close(fd);
#endif
}
bool drops_file_cache() {
#if defined(__APPLE__)
    return false;
#else
    return true;
#endif
}

#endif

// ── Cache-bypass read semantics ─────────────────────────────────────────────────────────
bool direct_needs_alignment() {
#if defined(__APPLE__)
    return false; // F_NOCACHE is a caching hint, not an I/O mode: plain preads stay fully general
#else
    return true; // O_DIRECT / FILE_FLAG_NO_BUFFERING reject unaligned windows
#endif
}

namespace {

// The smallest granule a direct read is cut to. No storage has a sector below 512 bytes, and an
// aligned allocation smaller than a pointer is not one posix_memalign accepts.
constexpr uint64_t direct_align_min = 512;

// A stated alignment as a granule the readers can mask with: a power of two, raised to the floor;
// 0 when the value is not one.
[[maybe_unused]] size_t as_granule(uint64_t a) {
    if (a == 0 || (a & (a - 1)) != 0) return 0;
    return (size_t) (a < direct_align_min ? direct_align_min : a);
}

} // namespace

#if defined(_WIN32)
size_t direct_alignment(fd_t fd) {
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0602 // FileStorageInfo: Windows 8 and later
    FILE_STORAGE_INFO si;
    memset(&si, 0, sizeof(si));
    if (!fd_ok(fd) || !GetFileInformationByHandleEx((HANDLE) fd, FileStorageInfo, &si, sizeof(si))) return 0;
    // NO_BUFFERING wants offsets and lengths in whole logical sectors and buffers on the physical
    // sector the filesystem works in; one granule must satisfy both, so it is the larger.
    uint64_t a = (uint64_t) si.LogicalBytesPerSector;
    if ((uint64_t) si.FileSystemEffectivePhysicalBytesPerSectorForAtomicity > a)
        a = (uint64_t) si.FileSystemEffectivePhysicalBytesPerSectorForAtomicity;
    return as_granule(a);
#else
    (void) fd;
    return 0;
#endif
}
#else
namespace {

// What the kernel states as this file's direct-I/O alignment, or 0 where it cannot be asked. Issued
// by syscall number: bionic declares the wrapper only from API 30 and glibc only from 2.28, and
// the number is what both of them call.
size_t statx_dio_align(int fd) {
#if defined(__linux__) && defined(__NR_statx) && defined(STATX_DIOALIGN) && defined(AT_EMPTY_PATH)
#if defined(__ANDROID__)
    // An app's sandbox admits the syscalls bionic itself issues, and bionic issues statx from API
    // 30. Below that the call is not refused but trapped, and the trap ends the process.
    if (android_get_device_api_level() < 30) return 0;
#endif
    struct statx stx;
    memset(&stx, 0, sizeof(stx));
    if (syscall(__NR_statx, fd, "", AT_EMPTY_PATH, STATX_DIOALIGN, &stx) != 0) return 0;
    // A kernel older than the field leaves the mask bit clear; an offset alignment of 0 is the
    // kernel saying this file takes no direct I/O at all. Either way, it did not answer.
    if (!(stx.stx_mask & STATX_DIOALIGN) || stx.stx_dio_offset_align == 0) return 0;
    uint64_t a = (uint64_t) stx.stx_dio_offset_align;
    if ((uint64_t) stx.stx_dio_mem_align > a) a = (uint64_t) stx.stx_dio_mem_align;
    return as_granule(a);
#else
    (void) fd;
    return 0;
#endif
}

// The largest block size a local filesystem formats with (ext4, XFS and btrfs stop at 64 KiB; f2fs
// uses 4 or 16 KiB). A larger "block size" is a transfer-size hint - network and FUSE filesystems report
// their read size in that field - and taking it as a granule would only inflate every window.
constexpr uint64_t direct_align_block_max = 64 * 1024;

// A filesystem's block size taken as a direct-read granule, or 0 when the field is not one.
size_t block_granule(uint64_t bsize) {
    return bsize > direct_align_block_max ? 0 : as_granule(bsize);
}

} // namespace

size_t direct_alignment(fd_t fd) {
    if (!fd_ok(fd)) return 0;
    // The kernel's answer is the legality floor: a window aligned to a multiple of it is legal too.
    // Reading at exactly 512 bytes where it allows that (ext4 on a 512-byte-sector NVMe) is a
    // throughput change on the very SSDs this project has measured punishing small reads, and it
    // has not been measured, so the granule stays at least the value every direct read used before
    // the alignment was asked for. A measured win is what moves this line, not the probe.
    if (const size_t a = statx_dio_align(fd)) return a < direct_align_fallback ? direct_align_fallback : a;
    // The filesystem's fundamental block (f_frsize; f_bsize is the preferred transfer size on some
    // systems, Apple's among them). Not what O_DIRECT is specified against - that is the device's
    // logical block, or the filesystem's own where it is stricter (f2fs) - but a filesystem block
    // is a whole number of device blocks, so it is the stricter of the two.
    struct statvfs sv;
    memset(&sv, 0, sizeof(sv));
    if (fstatvfs(fd, &sv) != 0) return 0;
    const size_t b = block_granule((uint64_t) (sv.f_frsize ? sv.f_frsize : sv.f_bsize));
    if (b == 0) return 0;
#if defined(__APPLE__)
    return b; // no alignment contract to fall short of: the block is reported as it is
#else
    // Never under the fallback on a block size alone: a granule too large costs a little over-read,
    // one too small fails every read, and the block size is weaker evidence than the 4096 every
    // direct read has used so far. Only the kernel's own answer above may go under it.
    return b < direct_align_fallback ? direct_align_fallback : b;
#endif
}
#endif

} // namespace bmoe::pio
