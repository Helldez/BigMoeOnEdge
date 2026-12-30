// Locked and reclaim-exempt memory: what may be locked in place, and the stores that keep it.
#include "pio_internal.h"

namespace bmoe::pio {

// ── Reclaim-exempt allocation ────────────────────────────────────────────────────────────
// One section for every platform: Android and Darwin have such a store, everywhere else this
// reports "unsupported" and callers fall back to an ordinary allocation. Declared in the header with the measured
// properties and the reason the ceiling is a lock boundary rather than an allocation one.
LockLimit intersect_lock_limits(LockLimit a, LockLimit b) {
    if ((a.known && a.bytes == 0) || (b.known && b.bytes == 0)) return {0, true};
    return {std::min<uint64_t>(a.bytes, b.bytes), a.known && b.known};
}

LockLimit remaining_lock_limit(LockLimit limit, uint64_t held, bool held_known) {
    if (limit.known && limit.bytes == 0) return limit;
    if (limit.bytes == lock_unbounded) return limit;
    if (!held_known) return {limit.bytes, false};
    return {limit.bytes > held ? limit.bytes - held : 0, limit.known};
}

uint64_t lockable_bytes() {
    return lockable_limit().bytes;
}

uint64_t lock_in_place_bytes() {
    return lock_in_place_limit().bytes;
}

#if !defined(_WIN32)
namespace {
// What this process may lock in place, as the kernel's own per-process limit states it.
LockLimit memlock_limit() {
    struct rlimit r {};
    if (getrlimit(RLIMIT_MEMLOCK, &r) != 0) return {};
    return {r.rlim_cur == RLIM_INFINITY ? lock_unbounded : (uint64_t) r.rlim_cur, true};
}
} // namespace
#endif

#if defined(__ANDROID__)

namespace {
// AHardwareBuffer is API 26. A build whose minimum is older (Termux's toolchain targets 24) binds it
// weakly (core/CMakeLists.txt), and the attribute makes a use of these two outside the check in
// ahwb() a build error.
__attribute__((availability(android, introduced = 26))) bool ahwb_alloc(size_t sz, PinnedAlloc * out) {
    AHardwareBuffer_Desc d{};
    d.width = (uint32_t) sz; // BLOB: width IS the byte count, and height must be 1
    d.height = 1;
    d.layers = 1;
    d.format = AHARDWAREBUFFER_FORMAT_BLOB;
    // CPU_READ_OFTEN asks gralloc for a cacheable mapping. Measured: the hint makes no difference
    // here (CPU_READ_RARELY reads identically), but asking for what we actually do is still right —
    // another gralloc may honour it.
    d.usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;

    AHardwareBuffer * buf = nullptr;
    int err = AHardwareBuffer_allocate(&d, &buf);
    if (err != 0 || !buf) {
        out->refused_by = "AHardwareBuffer_allocate";
        out->error = err;
        return false;
    }
    void * p = nullptr;
    err = AHardwareBuffer_lock(buf, d.usage, -1, nullptr, &p);
    if (err != 0 || !p) {
        AHardwareBuffer_release(buf);
        out->refused_by = "AHardwareBuffer_lock";
        out->error = err;
        return false;
    }
    out->base = p;
    out->handle = buf;
    out->size = sz;
    return true;
}

__attribute__((availability(android, introduced = 26))) void ahwb_release(PinnedAlloc * a) {
    AHardwareBuffer * buf = (AHardwareBuffer *) a->handle;
    AHardwareBuffer_unlock(buf, nullptr);
    AHardwareBuffer_release(buf);
}

struct Ahwb {
    bool (*alloc)(size_t, PinnedAlloc *);
    void (*release)(PinnedAlloc *);
};

// The one place that asks the device. Below API 26 there is no such store: null, and every function
// below answers as the last branch does, the same "absent" the plan reads on a platform without
// one. Where the minimum is 26 or more, the check folds to true.
const Ahwb * ahwb() {
    if (__builtin_available(android 26, *)) {
        static constexpr Ahwb calls{ahwb_alloc, ahwb_release};
        return &calls;
    }
    return nullptr;
}
} // namespace

// A dma-buf is charged to no limit this process can read: gralloc publishes no total, so the
// answer is "unbounded here" and the caller bounds it by what the process may hold. Locking in
// place is a different store with a different answer - the vendor caps it at a few pages.
LockLimit lockable_limit() {
    if (!ahwb()) return {0, true};
    return {lock_unbounded, true};
}
LockLimit lock_in_place_limit() {
    return memlock_limit();
}

size_t pinned_max_bytes() {
    // The lock path uses a signed 32-bit type: AHardwareBuffer_lock returns EINVAL at exactly 2^31
    // bytes while 2^31 - 1 succeeds, even though allocation reaches the 32-bit width cap of 4 GiB.
    // Probing this at runtime would cost a multi-GiB allocation at startup to learn a constant, so
    // it is stated here and verified by `bmoe-membench --probe-max` instead.
    if (!ahwb()) return 0;
    return 0x7FFFFFFFu;
}

bool pinned_alloc(size_t sz, PinnedAlloc * out) {
    const Ahwb * calls = ahwb();
    if (!calls || !out || sz == 0 || sz > pinned_max_bytes()) return false;
    return calls->alloc(sz, out);
}

void pinned_free(PinnedAlloc * a) {
    const Ahwb * calls = ahwb();
    if (!calls || !a || !a->handle) return; // a handle comes only from pinned_alloc
    calls->release(a);
    a->base = nullptr;
    a->handle = nullptr;
    a->size = 0;
}

#elif defined(__APPLE__)

namespace {
LockLimit wire_limit(const char * name) {
    uint64_t limit = 0;
    size_t len = sizeof(limit);
    if (sysctlbyname(name, &limit, &len, nullptr, 0) != 0) return {};
    return {limit, true};
}
} // namespace

// Darwin's reclaim-exempt store is wired memory: an anonymous mapping the process has locked, which
// the kernel neither swaps nor compresses. Any process may ask, up to a system-wide limit that is
// most of RAM, so the limit is read rather than assumed.
size_t pinned_max_bytes() {
    const LockLimit limit = wire_limit("vm.user_wire_limit");
    return limit.known ? (size_t) limit.bytes : 0;
}
// What is left of that limit, and the limit is GLOBAL: it bounds the wired memory of the whole
// system, the kernel's own included, not this process's share of it. Measured by locking anonymous
// memory in 32 MiB steps until the kernel refused: 10336 MiB granted where the limit less the
// system's wired count stood at 10368, on a machine whose limit is 12451. So a device that wires
// its buffers, or any other process that locks memory, shrinks this without this process having
// allocated anything - which is why it is read each time rather than derived from the limit.
LockLimit lockable_limit() {
    const LockLimit global = wire_limit("vm.global_user_wire_limit");
    vm_statistics64_data_t vm{};
    const bool usage_known = host_vm(&vm);
    const uint64_t wired = usage_known ? (uint64_t) vm.wire_count * (uint64_t) vm_page() : 0;
    const LockLimit left = remaining_lock_limit(global, wired, usage_known);
    // These queries can be denied independently. Keep every finite bound that did answer without
    // turning a denied sysctl into a zero grant; mlock remains the authority on an actual request.
    return intersect_lock_limits(left, intersect_lock_limits(wire_limit("vm.user_wire_limit"), memlock_limit()));
}
// One store: a wired anonymous mapping is the same thing whether it was locked when it was
// allocated or afterwards.
LockLimit lock_in_place_limit() {
    return lockable_limit();
}
bool pinned_alloc(size_t sz, PinnedAlloc * out) {
    if (!sz || !out) return false;
    void * p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        out->refused_by = "mmap";
        out->error = errno;
        return false;
    }
    if (mlock(p, sz) != 0) { // over the limit: say so by failing, as a full device would
        out->refused_by = "mlock";
        out->error = errno;
        munmap(p, sz);
        return false;
    }
    out->base = p;
    out->handle = nullptr;
    out->size = sz;
    return true;
}
void pinned_free(PinnedAlloc * a) {
    if (!a || !a->base) return;
    munmap(a->base, a->size);
    *a = PinnedAlloc{};
}

#else

size_t pinned_max_bytes() {
    return 0;
}
// No reclaim-exempt allocation here, so nothing to total. Locking in place is whatever the
// process limit says, and on Windows nothing: VirtualLock is bounded by a working-set quota that
// is not ours to raise, which is why vm_pin declines there.
LockLimit lockable_limit() {
    return {0, true};
}
LockLimit lock_in_place_limit() {
#if defined(_WIN32)
    return {0, true};
#else
    return memlock_limit();
#endif
}
bool pinned_alloc(size_t, PinnedAlloc *) {
    return false;
}
void pinned_free(PinnedAlloc *) {}

#endif

} // namespace bmoe::pio
