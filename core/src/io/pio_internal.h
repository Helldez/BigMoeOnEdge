#pragma once

// What the platform_io adapter's files share: the system headers each platform's half needs, the
// shims that let one call site serve every POSIX target, and the few helpers more than one topic
// asks. Internal to core/src/io: everything a caller uses is declared in platform_io.h.

#include "platform_io.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

// System headers MUST be included at global scope, never inside the namespace below:
// <cstdlib> etc. do `using ::abs;` and would otherwise be pulled into bmoe::pio, where
// ::abs is not visible (GCC hard-errors; MSVC happened to tolerate it).
#if defined(_WIN32)
#include <windows.h>
#include <psapi.h> // QueryWorkingSetEx: kernel32's K32 export on every supported Windows
#include <malloc.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>
#else
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <cmath>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <dirent.h>
#include <chrono>
#include <string>
#include <ctime>
#ifndef O_DIRECT
#define O_DIRECT 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0 // absent on some BSDs; the mapping is simply charged as usual there
#endif
#if defined(__linux__)
#include <sys/syscall.h> // statx by number; see direct_alignment
#endif
#if defined(__ANDROID__)
#include <android/api-level.h>       // whether the sandbox admits statx; see direct_alignment
#include <android/hardware_buffer.h> // reclaim-exempt allocation; see pinned_alloc
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach-o/dyld.h> // this executable's own path; see run_self
#include <mach/mach.h>
#include <mach/vm_purgable.h> // discardable cache spans; see vm_offer
#include <sys/sysctl.h>
#if TARGET_OS_IPHONE
#include <os/proc.h> // this process's own share of memory; see mem_available_bytes
#else
#include <libproc.h> // this process's own regions; see file_mapped_regions
#endif
#endif
#endif

namespace bmoe::pio {

#if defined(__APPLE__)
// Darwin's counterpart of /proc/meminfo is the host's own page accounting (pio_memory.cpp), read by
// the memory figures and by the wired-memory limit alike.
bool host_vm(vm_statistics64_data_t * vm);
uint64_t host_free_pages(const vm_statistics64_data_t & vm);
uint64_t host_available_pages(const vm_statistics64_data_t & vm);
#endif

} // namespace bmoe::pio
