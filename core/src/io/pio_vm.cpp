// Address space: aligned buffers, reserve/commit/evict, discardable spans, residency.
#include "pio_internal.h"

namespace bmoe::pio {

#if !defined(_WIN32)
// mincore's vector argument is `unsigned char *` on Linux/Android but `char *` on the BSDs and
// macOS. Name the difference once instead of casting blind at the call site.
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
using mincore_vec_t = char;
#else
using mincore_vec_t = unsigned char;
#endif
#endif

#if defined(_WIN32)

void * alloc_aligned(size_t align, size_t sz) {
    return _aligned_malloc(sz, align);
}
void aligned_free(void * p) {
    if (p) _aligned_free(p);
}

size_t vm_page() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (size_t) si.dwPageSize;
}
void * vm_reserve(size_t sz) {
    return VirtualAlloc(nullptr, sz, MEM_RESERVE, PAGE_READWRITE);
}
bool vm_commit(void * p, size_t sz) {
    return VirtualAlloc(p, sz, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}
bool vm_pin(void * /*p*/, size_t /*sz*/) {
    return false; // VirtualLock is bounded by the working-set quota, which is not ours to raise
}
void vm_evict(void * p, size_t sz) {
    if (sz) VirtualFree(p, sz, MEM_DECOMMIT);
}
void vm_release(void * p, size_t /*sz*/) {
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}
namespace {
// OfferVirtualMemory arrived in Windows 8.1; resolved at run time so the build never depends on it.
using OfferFn = DWORD(WINAPI *)(PVOID, SIZE_T, DWORD);
using ReclaimFn = DWORD(WINAPI *)(PVOID, SIZE_T);
struct OfferApi {
    OfferFn offer = nullptr;
    ReclaimFn reclaim = nullptr;
    OfferApi() {
        if (HMODULE k = GetModuleHandleW(L"kernel32.dll")) {
            offer = (OfferFn) (void *) GetProcAddress(k, "OfferVirtualMemory");
            reclaim = (ReclaimFn) (void *) GetProcAddress(k, "ReclaimVirtualMemory");
        }
    }
};
const OfferApi & offer_api() {
    static const OfferApi api;
    return api;
}
} // namespace
bool vm_discard_supported() {
    // The API exists, but it does not pay here: OfferVirtualMemory takes the range out of the working
    // set and makes it PAGE_NOACCESS at once, kept or not, and the offer and the reclaim each cost
    // microseconds per page (about 1 ms per 1.7 MiB entry, twice that with the decode threads busy),
    // paid on every reuse of an offered entry. Measured on a 15 GB Windows 11 PC with
    // Qwen3.6-35B-A3B Q4_K_M: decode 2.2-2.9 tok/s offered against 3.7-4.8 with an ordinary cache, the
    // same bytes and hits, the whole gap in cache management. Until an offer that keeps its pages
    // mapped is found, the cache here is ordinary memory, as it was before the discardable cache.
    return false;
}
bool vm_commit_discardable(void * p, size_t sz) {
    return vm_commit(p, sz);
}
bool vm_offer(void * p, size_t sz) {
    constexpr DWORD offer_priority_low = 2; // VmOfferPriorityLow: taken before ordinary standby pages
    return sz && vm_discard_supported() && offer_api().offer(p, sz, offer_priority_low) == ERROR_SUCCESS;
}
bool vm_reclaim(void * p, size_t sz) {
    if (!sz || !vm_discard_supported()) return true;
    // ERROR_BUSY: some pages were discarded. The range is committed again either way.
    return offer_api().reclaim(p, sz) == ERROR_SUCCESS;
}
int vm_offered_held(const void * /*p*/, size_t /*sz*/) {
    // An offered range leaves the working set and turns PAGE_NOACCESS the moment it is offered, kept
    // or not, so QueryWorkingSetEx reads every offer as gone. Only ReclaimVirtualMemory tells, and
    // that takes the range back.
    return -1;
}
void vm_drop_file_pages(void * /*p*/, size_t /*sz*/) {
    // File-backed views cannot be decommitted (MEM_DECOMMIT is only valid for VirtualAlloc'd pages),
    // and the host build never mmaps the model for streaming — so there is nothing to drop.
}
bool vm_drops_file_pages() {
    return false;
}

void vm_drop_anon_pages(void * /*p*/, size_t /*sz*/) {
    // MEM_DECOMMIT would turn the owner's next write into an access violation, and MEM_RESET is only
    // defined for VirtualAlloc'd regions, which a heap allocation need not be. The host build has no
    // prefill device that moves state away, so keeping the pages costs nothing here.
}

void vm_advise_random(void * /*p*/, size_t /*sz*/) {
    // No readahead to tame on a host build that never streams; the gates do not measure I/O.
}

// The same question mincore answers elsewhere, asked of this process's working set: a page whose
// entry is Valid is resident. Clipped to whole pages exactly as the POSIX version is, so the two
// fractions mean the same thing.
bool vm_resident_sample(const void * p, size_t sz, size_t * sampled, size_t * resident) {
    const size_t page = vm_page();
    uintptr_t a0 = ((uintptr_t) p + page - 1) & ~(uintptr_t) (page - 1);
    uintptr_t a1 = ((uintptr_t) p + sz) & ~(uintptr_t) (page - 1);
    if (a1 <= a0) return true;
    PSAPI_WORKING_SET_EX_INFORMATION info[256];
    for (uintptr_t a = a0; a < a1;) {
        const size_t want = std::min<size_t>((size_t) (a1 - a) / page, sizeof(info) / sizeof(info[0]));
        for (size_t i = 0; i < want; ++i)
            info[i].VirtualAddress = (PVOID) (a + i * page);
        if (!QueryWorkingSetEx(GetCurrentProcess(), info, (DWORD) (want * sizeof(info[0])))) return false;
        for (size_t i = 0; i < want; ++i)
            *resident += (size_t) info[i].VirtualAttributes.Valid;
        *sampled += want;
        a += want * page;
    }
    return true;
}

#else

void * alloc_aligned(size_t align, size_t sz) {
    void * p = nullptr;
    return posix_memalign(&p, align, sz) == 0 ? p : nullptr;
}
void aligned_free(void * p) {
    free(p);
}

size_t vm_page() {
    // sysconf does not fail for this name in practice; if it ever did, the smallest page any target
    // has is the one value that cannot make a page-clipped range spill outside its allocation.
    constexpr size_t smallest_page = 4096;
    long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? (size_t) ps : smallest_page;
}
void * vm_reserve(size_t sz) {
    // MAP_NORESERVE makes the "address-only" contract true rather than merely true-by-default: these
    // spans are reserved at full expert-set size but only ever committed for resident slices, so the
    // untouched remainder must not be charged against the commit limit (which is what strict
    // overcommit would do, refusing a reservation the cache never intends to fill).
    void * p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}
bool vm_commit(void * /*p*/, size_t /*sz*/) {
    return true; // POSIX commits on first touch
}
namespace {
std::atomic<bool> g_pinned_any{false};
}
bool vm_pin(void * p, size_t sz) {
    if (!sz) return true;
    if (mlock(p, sz) != 0) return false;
    g_pinned_any.store(true, std::memory_order_relaxed);
    return true;
}
void vm_evict(void * p, size_t sz) {
    if (!sz) return;
#if defined(__APPLE__)
    // Darwin's MADV_DONTNEED is advice and frees nothing: the pages of an evicted expert stay
    // dirty and anonymous, so the process grows towards the whole expert set whatever the cache
    // budget says, and the kernel answers by compressing it - the live cache included. Every hit
    // then pays a decompression that no fault counter shows. Measured on a 16 GB machine with a
    // 9 GB budget: 8.4 GB of this process in the compressor and decode at a third of its rate.
    // Mapping fresh zero-fill pages over the span is the release that cannot be declined; the
    // address stays valid, which is the contract.
    if (mmap(p, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) !=
        MAP_FAILED)
        return;
    madvise(p, sz, MADV_FREE); // lazily, if the remap was refused
#else
    // A locked range refuses MADV_DONTNEED, so a pinned slice is unlocked before it is dropped.
    if (g_pinned_any.load(std::memory_order_relaxed)) munlock(p, sz);
    madvise(p, sz, MADV_DONTNEED);
#endif
}
void vm_release(void * p, size_t sz) {
    if (p) munmap(p, sz);
}
#if defined(__APPLE__)
bool vm_discard_supported() {
    return true;
}
bool vm_commit_discardable(void * p, size_t sz) {
    // A purgeable object at exactly this span, replacing the zero-fill mapping vm_evict left there.
    // Measured on a 16 GB machine under 9 GB of pressure: every volatile object emptied, nothing
    // swapped; a state change costs ~0.5 us where madvise(MADV_FREE_REUSE) costs ~25 us per 1.7 MB.
    vm_address_t a = (vm_address_t) p;
    return vm_allocate(mach_task_self(), &a, sz, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE | VM_FLAGS_PURGABLE) ==
               KERN_SUCCESS &&
           a == (vm_address_t) p;
}
bool vm_offer(void * p, size_t sz) {
    if (!sz) return false;
    int state = VM_PURGABLE_VOLATILE;
    return vm_purgable_control(mach_task_self(), (vm_address_t) p, VM_PURGABLE_SET_STATE, &state) == KERN_SUCCESS;
}
bool vm_reclaim(void * p, size_t sz) {
    if (!sz) return true;
    int state = VM_PURGABLE_NONVOLATILE;
    if (vm_purgable_control(mach_task_self(), (vm_address_t) p, VM_PURGABLE_SET_STATE, &state) != KERN_SUCCESS)
        return false; // not an object we offered: the caller re-reads, which is always safe
    // The previous state comes back in `state`; an emptied object is zero-fill from here on.
    return (state & VM_PURGABLE_STATE_MASK) != VM_PURGABLE_EMPTY;
}
#elif defined(__linux__) && defined(MADV_FREE) // Linux and Android: "a write cancels the free" is Linux semantics
bool vm_discard_supported() {
    return true;
}
bool vm_commit_discardable(void * p, size_t sz) {
    return vm_commit(p, sz);
}
bool vm_offer(void * p, size_t sz) {
    // Refused (EINVAL) on kernels before 4.5 and on locked ranges: the span stays ordinary memory.
    return sz && madvise(p, sz, MADV_FREE) == 0;
}
bool vm_reclaim(void * p, size_t sz) {
    if (!sz) return true;
    // A write to a page cancels its pending free; a page already freed comes back as a fresh zero
    // page whatever is written to it. So: write one word back to itself, THEN look at a different
    // word. Once written the page can no longer be dropped, so a page that reads non-zero away from
    // the written word is the one that was offered. The order is what makes it race-free - checking
    // first would let the kernel drop the page between the check and the use.
    // A page whose every other word is zero reads as dropped although it may not be: that costs a
    // read, never a wrong answer, and the scan stops at the first non-zero word on any real weight.
    const size_t page = vm_page(), words = page / sizeof(uint64_t);
    bool intact = true;
    for (char * pg = (char *) p; pg < (char *) p + sz; pg += page) {
        volatile uint64_t * w = (volatile uint64_t *) pg;
        w[0] = w[0];
        if (!intact) continue; // the caller refills the whole span; the writes above still cancel frees
        size_t i = 1;
        while (i < words && w[i] == 0)
            ++i;
        intact = i < words;
    }
    return intact;
}
#else
bool vm_discard_supported() {
    return false;
}
bool vm_commit_discardable(void * p, size_t sz) {
    return vm_commit(p, sz);
}
bool vm_offer(void *, size_t) {
    return false;
}
bool vm_reclaim(void *, size_t) {
    return true;
}
#endif
void vm_drop_file_pages(void * p, size_t sz) {
    // MADV_DONTNEED on the model's clean, read-only MAP_PRIVATE mapping drops the resident pages; the
    // next access refaults them from the file. The tensor was rebound onto its anon copy, so nothing
    // touches this range again — the drop just reclaims the double residency, it does not lose data.
    if (sz) madvise(p, sz, MADV_DONTNEED);
}
bool vm_drops_file_pages() {
    return true;
}

void vm_drop_anon_pages(void * p, size_t sz) {
    // On private anonymous memory MADV_DONTNEED frees the pages and leaves the range mapped: a later
    // read sees zeros, a later write faults in a fresh page. Advice only; a failure keeps the pages.
    if (sz) madvise(p, sz, MADV_DONTNEED);
}

void vm_advise_random(void * p, size_t sz) {
    // MADV_RANDOM disables readahead for the range: each fault maps exactly the page that faulted.
    // Advice only, so a failure changes nothing but the readahead and is not worth reporting.
    if (sz) madvise(p, sz, MADV_RANDOM);
}

bool vm_resident_sample(const void * p, size_t sz, size_t * sampled, size_t * resident) {
    if (!p || sz == 0) return true; // an empty range is measured, and holds nothing
    const size_t page = vm_page();
    // Clip to the pages FULLY inside the range, matching how the eviction path releases them: an
    // edge page shared with a neighbouring slice belongs to that neighbour, not to this sample.
    uintptr_t a0 = ((uintptr_t) p + page - 1) & ~(uintptr_t) (page - 1);
    uintptr_t a1 = ((uintptr_t) p + sz) & ~(uintptr_t) (page - 1);
    if (a1 <= a0) return true;
    unsigned char vec[512]; // one byte per page: 512 pages (2 MiB at 4 KiB pages) per syscall
    for (uintptr_t a = a0; a < a1;) {
        const size_t want = std::min<size_t>((size_t) (a1 - a) / page, sizeof(vec));
        if (mincore((void *) a, want * page, (mincore_vec_t *) vec) != 0) return false;
        for (size_t i = 0; i < want; ++i)
            *resident += (size_t) (vec[i] & 1u); // bit 0 = the page is resident
        *sampled += want;
        a += want * page;
    }
    return true;
}
int vm_offered_held(const void * p, size_t sz) {
    // An offered page stays mapped until the kernel takes it, so residency is the answer. One page
    // tells for the span: the kernel drops an offered span whole on every platform that reports it.
    size_t sampled = 0, resident = 0;
    if (!vm_resident_sample(p, std::min(sz, vm_page()), &sampled, &resident) || sampled == 0) return -1;
    return resident != 0 ? 1 : 0;
}

#endif

} // namespace bmoe::pio
