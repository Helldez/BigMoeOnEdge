// Memory figures: the machine's, this process's, and the file mappings it holds.
#include "pio_internal.h"

namespace bmoe::pio {

// Portable on purpose: the map is a directory of small text files, so the reading is testable on any
// host against a tree of its own, and only Linux points it at the kernel's copy.
uint64_t firmware_map_bytes(const char * root) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!root || !fs::is_directory(root, ec)) return 0;
    const auto read_line = [](const fs::path & p) {
        std::string s;
        if (FILE * f = std::fopen(p.string().c_str(), "r")) {
            char b[64] = {};
            if (std::fgets(b, sizeof(b), f)) s = b;
            std::fclose(f);
        }
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
            s.pop_back();
        return s;
    };
    uint64_t total = 0;
    for (const fs::directory_entry & e : fs::directory_iterator(root, ec)) {
        const std::string type = read_line(e.path() / "type");
        // Memory, usable or held back by the firmware. The rest of a map (ACPI's own tables, ranges a
        // device decodes) is not memory a device could have been given.
        if (type != "System RAM" && type != "Reserved") continue;
        const std::string a = read_line(e.path() / "start"), b = read_line(e.path() / "end");
        if (a.empty() || b.empty()) return 0;
        char * end = nullptr;
        const unsigned long long lo = std::strtoull(a.c_str(), &end, 16);
        if (*end) return 0;
        const unsigned long long hi = std::strtoull(b.c_str(), &end, 16);
        if (*end || hi < lo) return 0; // a map this does not read is no evidence
        total += (uint64_t) (hi - lo + 1);
    }
    return total;
}

#if defined(_WIN32)

bool file_mapped_regions(const char * /*basename*/, std::vector<MappedRegion> & /*out*/) {
    return false; // no /proc/self/maps; the host gates do not exercise dense residency
}

uint64_t mem_available_bytes() {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    return GlobalMemoryStatusEx(&ms) ? (uint64_t) ms.ullAvailPhys : 0;
}

// ullAvailPageFile is what this process can still commit: the commit limit less the system's
// commit charge, capped by a job object's own limit where one applies.
uint64_t mem_commit_left_bytes() {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return 0;
    return ms.ullAvailPageFile > 0 ? (uint64_t) ms.ullAvailPageFile : 1; // 1: at the limit, not unlimited
}

uint64_t mem_total_bytes() {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    return GlobalMemoryStatusEx(&ms) ? (uint64_t) ms.ullTotalPhys : 0;
}

uint64_t mem_installed_bytes() {
    ULONGLONG kib = 0;
    return GetPhysicallyInstalledSystemMemory(&kib) ? (uint64_t) kib * 1024ull : 0;
}

bool process_memory(ProcessMemory * /*out*/) {
    return false;
}

bool device_memory(DeviceMemory * out) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return false;
    out->available_bytes = (uint64_t) ms.ullAvailPhys;
    out->free_bytes = (uint64_t) ms.ullAvailPhys; // no separate "free vs reclaimable" here
    out->swap_free_bytes = (uint64_t) ms.ullAvailPageFile;
    return true;
}

// The commit limit is RAM plus the pagefiles, so a limit above RAM is a pagefile that exists. What
// the memory manager compresses first is not published to a process, so it is not claimed.
bool reclaim_facts(ReclaimFacts * out) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return false;
    out->swaps = ms.ullTotalPageFile > ms.ullTotalPhys;
    return true;
}

#else

#if defined(__APPLE__)
// Darwin's counterpart of /proc/meminfo is the host's own page accounting.
bool host_vm(vm_statistics64_data_t * vm) {
    static const mach_port_t host = mach_host_self(); // a send right; taken once, not per call
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    return host_statistics64(host, HOST_VM_INFO64, (host_info64_t) vm, &n) == KERN_SUCCESS;
}
// Pages nobody is using, as the kernel counts them: free_count includes the speculative read-ahead
// pages, which are file-backed and counted again under external.
uint64_t host_free_pages(const vm_statistics64_data_t & vm) {
    return vm.free_count > vm.speculative_count ? vm.free_count - vm.speculative_count : 0;
}
// The same definition as MemAvailable, built from the parts Darwin publishes: what can be handed
// out without compressing anything — free pages, file-backed pages (dropped, not compressed) and
// purgeable ones. It inherits MemAvailable's blind spot on purpose, so the two stay comparable: a
// mapped model's resident pages are file-backed and count as available here too.
uint64_t host_available_pages(const vm_statistics64_data_t & vm) {
    return host_free_pages(vm) + vm.external_page_count + vm.purgeable_count;
}
#endif

// Scan a "Key: <n> kB" file for the keys we want in one pass, rather than one open per field. True
// when any key read non-zero. `seen`, where given, marks each key whose line was read, so a caller
// can tell a key that reads 0 from one that is absent. Unused on Apple, which asks the kernel for
// the same figures (task_info, sysctl).
namespace {
[[maybe_unused]] bool
scan_kb_file(const char * path, const char * const * keys, uint64_t * out, int n, bool * seen = nullptr) {
    FILE * f = std::fopen(path, "re");
    if (!f) return false;
    char line[256];
    int found = 0;
    while (found < n && std::fgets(line, sizeof(line), f)) {
        for (int i = 0; i < n; ++i) {
            if (out[i]) continue; // already have it
            const size_t klen = std::strlen(keys[i]);
            if (std::strncmp(line, keys[i], klen) != 0 || line[klen] != ':') continue;
            unsigned long long kb = 0;
            if (std::sscanf(line + klen + 1, " %llu kB", &kb) == 1) {
                out[i] = (uint64_t) kb * 1024ull;
                if (seen) seen[i] = true;
                ++found;
            }
            break;
        }
    }
    std::fclose(f);
    return found > 0;
}
} // namespace

uint64_t mem_total_bytes() {
    static const char * const keys[] = {"MemTotal"};
    uint64_t mem_total = 0;
    bool seen = false;
    scan_kb_file("/proc/meminfo", keys, &mem_total, 1, &seen);
    if (seen) return mem_total;
#if defined(_SC_PHYS_PAGES)
    const long total = sysconf(_SC_PHYS_PAGES);
    const long psz = sysconf(_SC_PAGESIZE);
    if (total > 0 && psz > 0) return (uint64_t) total * (uint64_t) psz;
#endif
    return 0;
}

uint64_t mem_installed_bytes() {
    // The firmware's memory map as the kernel kept it, readable by any process where the platform has
    // one (x86); absent elsewhere, which answers 0.
    return firmware_map_bytes("/sys/firmware/memmap");
}

uint64_t mem_available_bytes() {
#if defined(__APPLE__)
#if TARGET_OS_IPHONE
    // A process here has a share of its own and is ended for exceeding it, so what the system has
    // free says nothing about what this process may still take: the kernel publishes the share's
    // remainder instead. 0 is "not published" (the simulator runs on the host's kernel and has no
    // share), and the host's own figure below is then the one that applies.
    if (const size_t left = os_proc_available_memory()) return (uint64_t) left;
#endif
    vm_statistics64_data_t vm;
    if (host_vm(&vm)) return host_available_pages(vm) * (uint64_t) vm_page();
#endif
    // Linux/Android: MemAvailable is the kernel's own estimate of what can be allocated without
    // swapping (it accounts for reclaimable page cache), which is exactly the sizing signal we want,
    // capped by what this process's control group still lets it take: in a container the machine's
    // free memory is not this process's to use (a rented box reported 103 GB available inside an
    // 85 GiB group).
    {
        static const char * const keys[] = {"MemAvailable"};
        uint64_t available = 0;
        bool seen = false;
        scan_kb_file("/proc/meminfo", keys, &available, 1, &seen);
        if (seen) {
            const uint64_t group = cgroup_memory_left();
            return group ? std::min(available, group) : available;
        }
    }
    // Fallback where /proc is absent (the BSDs): free physical pages. An underestimate — it omits
    // reclaimable cache — but non-zero and safe to size a cache against.
#if defined(_SC_AVPHYS_PAGES)
    const long pages = sysconf(_SC_AVPHYS_PAGES);
    const long ps = sysconf(_SC_PAGESIZE);
    if (pages > 0 && ps > 0) return (uint64_t) pages * (uint64_t) ps;
#endif
    return 0;
}

// Linux refuses an allocation at commit time only under strict accounting (vm.overcommit_memory
// = 2): CommitLimit less Committed_AS then. Elsewhere an allocation is backed as it is touched, and
// what can be backed is `mem_available_bytes`, so there is no commit limit to report.
uint64_t mem_commit_left_bytes() {
#if defined(__linux__)
    int mode = -1;
    if (FILE * f = std::fopen("/proc/sys/vm/overcommit_memory", "re")) {
        if (std::fscanf(f, "%d", &mode) != 1) mode = -1;
        std::fclose(f);
    }
    if (mode != 2) return 0;
    static const char * const keys[] = {"CommitLimit", "Committed_AS"};
    uint64_t v[2] = {0, 0};
    bool seen[2] = {false, false};
    scan_kb_file("/proc/meminfo", keys, v, 2, seen);
    if (!seen[0] || !seen[1]) return 0;
    // At the limit the answer is "nothing left", which 0 cannot say: one byte says it.
    return v[0] > v[1] ? v[0] - v[1] : 1;
#else
    return 0;
#endif
}

#if defined(__APPLE__)
// The task's own ledger carries the same split /proc/self/status does: internal pages are the
// anonymous ones, external the file-backed ones, and what the compressor holds is the anonymous
// memory already taken back — the role zram plays in VmSwap.
bool process_memory(ProcessMemory * out) {
    task_vm_info_data_t ti{};
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t) &ti, &n) != KERN_SUCCESS || n < TASK_VM_INFO_REV0_COUNT)
        return false;
    ProcessMemory sample;
    sample.rss_bytes = ti.resident_size;
    sample.rss_anon_bytes = ti.internal;
    sample.rss_file_bytes = ti.external;
    sample.swap_bytes = ti.compressed;
    // Older kernels can successfully return an earlier revision of this variable-length reply.
    if (n >= TASK_VM_INFO_REV1_COUNT) {
        sample.process_footprint_known = true;
        sample.process_footprint_bytes = ti.phys_footprint;
    }
#if TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR && !TARGET_OS_MACCATALYST
    // This build runs in an app on the device. Zero is a real exhausted allowance there; the
    // simulator has no app limit and must stay unknown. The API also returns zero for non-app
    // processes, which are not a supported execution context for the device engine.
    sample.process_headroom_known = true;
    sample.process_headroom_bytes = (uint64_t) os_proc_available_memory();
#endif
    *out = sample;
    return true;
}

bool device_memory(DeviceMemory * out) {
    vm_statistics64_data_t vm;
    if (!host_vm(&vm)) return false;
    out->available_bytes = host_available_pages(vm) * (uint64_t) vm_page();
    out->free_bytes = host_free_pages(vm) * (uint64_t) vm_page();
    // Swap files are created on demand, so "free" is what is left of the ones that exist now.
    struct xsw_usage sw;
    size_t len = sizeof(sw);
    out->swap_free_bytes = sysctlbyname("vm.swapusage", &sw, &len, nullptr, 0) == 0 ? sw.xsu_avail : 0;
    const uint64_t inactive = vm.inactive_count, file_backed = vm.external_page_count;
    out->idle_anon_bytes = (inactive > file_backed ? inactive - file_backed : 0) * (uint64_t) vm_page();
    out->compressed_stored_bytes = vm.total_uncompressed_pages_in_compressor * (uint64_t) vm_page();
    out->compressed_held_bytes = (uint64_t) vm.compressor_page_count * (uint64_t) vm_page();
    return true;
}

bool reclaim_facts(ReclaimFacts * out) {
#if TARGET_OS_IPHONE
    // The share's remainder is published only where there is a share: 0 on the simulator, which
    // runs on the host's kernel and is answered by the host's facts below.
    out->own_share_left = (uint64_t) os_proc_available_memory();
#endif
    vm_statistics64_data_t vm;
    if (!host_vm(&vm)) return out->own_share_left > 0;
    // Compressions since boot: a kernel that compresses has done so within seconds of starting.
    out->compresses = vm.compressions > 0;
    // Swap files are created on demand, so an empty total says nothing; the switch does.
    int enabled = 0;
    size_t len = sizeof(enabled);
    struct xsw_usage sw;
    size_t swlen = sizeof(sw);
    out->swaps = (sysctlbyname("vm.swap_enabled", &enabled, &len, nullptr, 0) == 0 && enabled != 0) ||
                 (sysctlbyname("vm.swapusage", &sw, &swlen, nullptr, 0) == 0 && sw.xsu_total > 0);
    return true;
}
#else
bool process_memory(ProcessMemory * out) {
    static const char * const keys[] = {"VmRSS", "RssAnon", "RssFile", "VmSwap"};
    uint64_t v[4] = {0, 0, 0, 0};
    if (!scan_kb_file("/proc/self/status", keys, v, 4)) return false;
    ProcessMemory sample;
    sample.rss_bytes = v[0];
    sample.rss_anon_bytes = v[1];
    sample.rss_file_bytes = v[2];
    sample.swap_bytes = v[3];
    // A control group's limit is the bytes left before the kernel ends this process, the same
    // fact an app's own share is where the platform keeps one.
    if (const uint64_t left = cgroup_memory_left()) {
        sample.process_headroom_known = true;
        sample.process_headroom_bytes = left;
    }
    *out = sample;
    return true;
}

bool device_memory(DeviceMemory * out) {
    static const char * const keys[] = {"MemAvailable", "MemFree", "SwapFree", "Inactive(anon)"};
    uint64_t v[4] = {0, 0, 0, 0};
    if (!scan_kb_file("/proc/meminfo", keys, v, 4)) return false;
    out->available_bytes = v[0];
    out->free_bytes = v[1];
    out->swap_free_bytes = v[2];
    out->idle_anon_bytes = v[3];
    // The compressed block device's own counters: bytes stored, then bytes they occupy. Unreadable
    // to an unprivileged process on some systems, which leaves both at 0.
    if (FILE * f = std::fopen("/sys/block/zram0/mm_stat", "re")) {
        unsigned long long stored = 0, held = 0;
        if (std::fscanf(f, "%llu %llu", &stored, &held) == 2) {
            out->compressed_stored_bytes = stored;
            out->compressed_held_bytes = held;
        }
        std::fclose(f);
    }
    return true;
}

// What the machine reclaims INTO. /proc/swaps would say directly, but an unprivileged process on
// Android may not read it (nor a zram device's own files). Two things it CAN see suffice: whether a
// zram block device EXISTS (the directory entry is visible even where its files are not) and
// whether /proc/meminfo reports any swap at all. A zram device that is swapped to means anonymous
// memory is compressed in RAM; swap without zram means it is written out.
//
// Any zram device, not the first: devices are numbered as they are added, and a machine that
// removed zram0 or configures several swaps on zram1.. compresses just the same. Where the listing
// is refused, the device the kernel creates first is still asked for by name.
bool reclaim_facts(ReclaimFacts * out) {
    static const char * const keys[] = {"SwapTotal"};
    uint64_t swap_total = 0;
    if (!scan_kb_file("/proc/meminfo", keys, &swap_total, 1)) return false;
    bool has_zram = false;
    if (DIR * d = ::opendir("/sys/block")) {
        while (const dirent * e = ::readdir(d)) {
            if (std::strncmp(e->d_name, "zram", 4) == 0) {
                has_zram = true;
                break;
            }
        }
        ::closedir(d);
    }
    if (!has_zram) {
        struct stat st {};
        has_zram = ::stat("/sys/block/zram0", &st) == 0;
    }
    out->swaps = swap_total > 0;
    out->compresses = has_zram && out->swaps;
    // A control group with a finite limit ends the process past it, whatever the machine could
    // still compress or swap: the group's remainder is this process's share.
    out->own_share_left = cgroup_memory_left();
    return true;
}
#endif

#if defined(__APPLE__) && TARGET_OS_IPHONE
// The address-space walk below is not offered to an app here, so the question goes unanswered and
// the caller reports the mapping's residency as unmeasured.
bool file_mapped_regions(const char *, std::vector<MappedRegion> &) {
    return false;
}
#elif defined(__APPLE__)
// Darwin has no /proc. The same question — which of this process's regions map this file, and from
// which file offset — is answered by walking its own address space: PROC_PIDREGIONPATHINFO returns
// the region containing or following an address together with the vnode path behind it, and asking
// about oneself needs no entitlement.
bool file_mapped_regions(const char * basename, std::vector<MappedRegion> & out) {
    const size_t blen = std::strlen(basename);
    const pid_t pid = getpid();
    bool any = false;
    uint64_t addr = 0;
    for (;;) {
        struct proc_regionwithpathinfo info;
        if (proc_pidinfo(pid, PROC_PIDREGIONPATHINFO, addr, &info, sizeof(info)) != (int) sizeof(info)) break;
        const uint64_t start = info.prp_prinfo.pri_address;
        const uint64_t size = info.prp_prinfo.pri_size;
        if (size == 0 || start + size <= addr) break; // no forward progress: the walk is over
        addr = start + size;
        const char * path = info.prp_vip.vip_path;
        const size_t plen = strnlen(path, sizeof(info.prp_vip.vip_path));
        if (plen < blen || std::strncmp(path + plen - blen, basename, blen) != 0) continue;
        out.push_back({(uintptr_t) start, (uintptr_t) (start + size), info.prp_prinfo.pri_offset});
        any = true;
    }
    return any;
}
#else
bool file_mapped_regions(const char * basename, std::vector<MappedRegion> & out) {
    FILE * f = std::fopen("/proc/self/maps", "re");
    if (!f) return false;
    const size_t blen = std::strlen(basename);
    char line[512];
    bool any = false;
    // Each line: "start-end perms offset dev inode   pathname". We want the VMAs whose pathname ends
    // with the model's file name — an mmap of a large file appears as one or more such VMAs.
    while (std::fgets(line, sizeof(line), f)) {
        unsigned long long start = 0, end = 0, off = 0;
        // The pathname is the last field; sscanf %n gives us where the fixed part ended so we can
        // scan the remainder for it without copying.
        int consumed = 0;
        if (std::sscanf(line, "%llx-%llx %*s %llx %*s %*s %n", &start, &end, &off, &consumed) < 3) continue;
        const char * path = line + consumed;
        // Trim the trailing newline and any leading spaces %n may have left.
        while (*path == ' ')
            ++path;
        size_t plen = std::strlen(path);
        while (plen && (path[plen - 1] == '\n' || path[plen - 1] == ' '))
            --plen;
        if (plen < blen) continue;
        if (std::strncmp(path + plen - blen, basename, blen) != 0) continue;
        out.push_back({(uintptr_t) start, (uintptr_t) end, (uint64_t) off});
        any = true;
    }
    std::fclose(f);
    return any;
}
#endif

#endif

} // namespace bmoe::pio
