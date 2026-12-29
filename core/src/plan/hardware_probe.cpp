// The machine half of the planner's input. See bmoe/probe.h for the boundary this file is on
// the wrong side of, deliberately: platform conditionals belong here and nowhere above.

#include "bmoe/probe.h"
#include "bmoe/log.h"

#include "../io/platform_io.h"
#include "../engine/llama_log.h"
#include "memory_topology.h"
#include "open_device.h"
#include "../moe/expert_slot_layout.h"
#include "../moe/weight_matmul.h"
#include "../util/backend_procs.h"

#include "ggml-backend.h"
#include "ggml.h"

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(__linux__)
#include <sched.h>
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX // windows.h's max() macro would shadow std::max below
#endif
#include <windows.h>
#endif

namespace bmoe {

namespace {

// What a reclaim costs here. The question the dense policy actually asks is not "which OS is this"
// but "if the kernel wants this memory back, what happens to us", and the answer is read from the
// kernel's own accounting rather than from a platform name: whether this process has a share of its
// own that it is ended for exceeding, whether anonymous memory is compressed first, and whether a
// swap exists. A desktop Linux with zram configured is Compress, and gets the phone's policy for
// the phone's reason; a phone whose kernel keeps a per-process share is Kill whoever made it.
Overflow probe_anon_overflow() {
    pio::ReclaimFacts f;
    if (!pio::reclaim_facts(&f)) return Overflow::Unknown;
    if (f.own_share_left > 0) return Overflow::Kill;
    if (f.compresses) return Overflow::Compress;
    if (f.swaps) return Overflow::Swap;
    // Nothing to reclaim into: anonymous memory cannot be evicted, and pressure ends in a kill.
    return Overflow::Kill;
}

// The core classes this machine has, fastest first, as counts. A barrier waits for its slowest
// participant, so a thread rule that reads a core COUNT on a heterogeneous processor is reading the
// wrong number: on one twenty-core machine the tenth thread is the last fast core and the eleventh
// costs throughput. Where the classes cannot be read the vector stays empty, which every rule reads
// as "this machine did not say" rather than as "every core is alike".
#if defined(__linux__)
// The CPUs this process may be scheduled on, by number; empty where the mask cannot be read.
std::vector<uint32_t> affinity_cpus() {
    std::vector<uint32_t> out;
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) != 0) return out;
    for (uint32_t cpu = 0; cpu < (uint32_t) CPU_SETSIZE; ++cpu)
        if (CPU_ISSET(cpu, &set)) out.push_back(cpu);
    return out;
}
#endif

// The cores this process can keep busy: the CPUs it may be scheduled on, and no more than a
// control group's quota lets it run at once. Either one leaves every core of the machine visible,
// so the count of the machine is not the count of the process: a container given 32 CPUs of 128
// sweeps to the wrong thread count and measures its rates in a burst it cannot sustain.
uint32_t usable_cores() {
    uint32_t n = std::thread::hardware_concurrency();
#if defined(__linux__)
    const size_t allowed = affinity_cpus().size();
    if (allowed > 0 && (n == 0 || allowed < n)) n = (uint32_t) allowed;
#endif
    const uint32_t quota = pio::cgroup_cpu_limit();
    return quota > 0 && (n == 0 || quota < n) ? quota : n;
}

void probe_core_classes(HardwareProfile & h) {
#if defined(__linux__)
    // Group the CPUs by the maximum frequency the kernel reports for each. It is a fact about this
    // machine, published per CPU, and it needs no table of processor names to interpret. The CPUs
    // are the ones this process may run on, which a quota does not narrow: it bounds how many run
    // at once, not which.
    std::vector<uint32_t> cpus = affinity_cpus();
    if (cpus.empty())
        for (uint32_t cpu = 0; cpu < std::thread::hardware_concurrency(); ++cpu)
            cpus.push_back(cpu);
    std::vector<uint64_t> khz;
    for (uint32_t cpu : cpus) {
        char path[128];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/cpufreq/cpuinfo_max_freq", cpu);
        FILE * f = std::fopen(path, "re");
        if (!f) return; // partial information about a heterogeneous machine is worse than none
        unsigned long long v = 0;
        const int n = std::fscanf(f, "%llu", &v);
        std::fclose(f);
        if (n != 1 || v == 0) return;
        khz.push_back((uint64_t) v);
    }
    if (khz.empty()) return;
    std::sort(khz.begin(), khz.end(), std::greater<uint64_t>());
    for (size_t i = 0; i < khz.size();) {
        size_t j = i;
        while (j < khz.size() && khz[j] == khz[i])
            ++j;
        h.core_classes.push_back((uint32_t) (j - i));
        i = j;
    }
#elif defined(__APPLE__)
    // The kernel publishes the classes themselves, fastest first, each with its CPU count.
    uint32_t levels = 0;
    size_t len = sizeof(levels);
    if (sysctlbyname("hw.nperflevels", &levels, &len, nullptr, 0) != 0 || levels == 0) return;
    std::vector<uint32_t> classes;
    for (uint32_t i = 0; i < levels; ++i) {
        char name[64];
        std::snprintf(name, sizeof(name), "hw.perflevel%u.logicalcpu", i);
        uint32_t n = 0;
        len = sizeof(n);
        if (sysctlbyname(name, &n, &len, nullptr, 0) != 0 || n == 0) return; // all the classes or none
        classes.push_back(n);
    }
    h.core_classes = classes;
#else
    // Nothing here reports classes for free. A machine whose cores are alike is still describable,
    // but claiming that without evidence is exactly the guess this design refuses to make.
    (void) h;
#endif
}

#if defined(__linux__)
// The CPUs a kernel CPU list names ("0-3,8,10-11"), counted; 0 where it does not parse.
uint32_t cpu_list_count(const char * s) {
    uint32_t n = 0;
    while (*s && *s != '\n') {
        char * end = nullptr;
        const unsigned long lo = std::strtoul(s, &end, 10);
        if (end == s) return 0;
        unsigned long hi = lo;
        s = end;
        if (*s == '-') {
            hi = std::strtoul(s + 1, &end, 10);
            if (end == s + 1 || hi < lo) return 0;
            s = end;
        }
        n += (uint32_t) (hi - lo + 1);
        if (*s == ',') ++s;
    }
    return n;
}
#endif

// How many hardware threads share a physical core, from the topology the kernel publishes. A machine
// whose CPUs do not all say the same is left unknown, as a partial answer about core classes is.
void probe_threads_per_core(HardwareProfile & h) {
#if defined(__linux__)
    std::vector<uint32_t> cpus = affinity_cpus();
    if (cpus.empty())
        for (uint32_t cpu = 0; cpu < std::thread::hardware_concurrency(); ++cpu)
            cpus.push_back(cpu);
    uint32_t per_core = 0;
    for (uint32_t cpu : cpus) {
        uint32_t n = 0;
        // core_cpus_list is the current name of thread_siblings_list; older kernels have only the latter.
        for (const char * leaf : {"core_cpus_list", "thread_siblings_list"}) {
            char path[128];
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/topology/%s", cpu, leaf);
            FILE * f = std::fopen(path, "re");
            if (!f) continue;
            char line[256] = {};
            const bool read = std::fgets(line, sizeof(line), f) != nullptr;
            std::fclose(f);
            if (read) n = cpu_list_count(line);
            break;
        }
        if (n == 0 || (per_core != 0 && n != per_core)) return;
        per_core = n;
    }
    h.threads_per_core = per_core;
#elif defined(__APPLE__)
    int32_t logical = 0, physical = 0;
    size_t len = sizeof(logical);
    if (sysctlbyname("hw.logicalcpu", &logical, &len, nullptr, 0) != 0) return;
    len = sizeof(physical);
    if (sysctlbyname("hw.physicalcpu", &physical, &len, nullptr, 0) != 0) return;
    if (logical > 0 && physical > 0 && logical % physical == 0) h.threads_per_core = (uint32_t) (logical / physical);
#elif defined(_WIN32)
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) return;
    std::vector<char> buf(bytes);
    auto * info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(buf.data());
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, info, &bytes)) return;
    uint32_t per_core = 0;
    for (DWORD off = 0; off < bytes;) {
        const auto * e = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(buf.data() + off);
        if (e->Size == 0) return;
        if (e->Relationship == RelationProcessorCore) {
            uint32_t n = 0;
            for (WORD g = 0; g < e->Processor.GroupCount; ++g)
                for (KAFFINITY m = e->Processor.GroupMask[g].Mask; m; m &= m - 1)
                    ++n;
            if (n == 0 || (per_core != 0 && n != per_core)) return;
            per_core = n;
        }
        off += e->Size;
    }
    h.threads_per_core = per_core;
#else
    (void) h;
#endif
}

// Lists the devices from what each one declares (ggml_backend_dev_get_props) and nothing else: no
// device is opened here, and no buffer type is asked anything. This runs in every process that
// looks at the machine, the server's included, outside the isolation that protects the plan from a
// driver that ends its process; and a backend's buffer type is not safe to ask before the backend
// is opened on every backend (OpenCL's max size read a context that only opening creates, and
// killed the server on Adreno phones). Every question that needs the device is in
// probe_device_memory, asked the same way of every backend.
// The function a backend's registry exports where the host writes that backend's buffers in place: the name
// llama.cpp's MoE cache asks for (src/llama-moe-cache.cpp) before it fills a miss in place, so the probe asks
// the same question by the same name.
constexpr const char * k_host_base_proc = bmoe::procs::k_buffer_host_base;

void probe_devices(HardwareProfile & h) {
    // Nothing is registered before llama_backend_init(); an empty list here simply means the caller
    // probed early, and every rule that reads devices treats it as "no device-local memory".
    const size_t n_reg = ggml_backend_reg_count();
    for (size_t i = 0; i < n_reg; ++i) {
        ggml_backend_reg_t reg = ggml_backend_reg_get(i);
        if (!reg) continue;
        const size_t n_dev = ggml_backend_reg_dev_count(reg);
        for (size_t j = 0; j < n_dev; ++j) {
            ggml_backend_dev_t dev = ggml_backend_reg_dev_get(reg, j);
            if (!dev) continue;
            ggml_backend_dev_props props{};
            ggml_backend_dev_get_props(dev, &props);
            // An accelerator in ggml's sense (BLAS, AMX, ...) is not somewhere work can be placed:
            // it is a library the host's own graphs call into for some operations, registered as a
            // device because that is how a backend is made known. It computes on the host's memory
            // with the host's cores, holds no weights of its own, and llama.cpp never places a layer
            // on it. The device type says so, whatever the library is called; listed, it was probed
            // as if it were a device and reported at 0 GiB/s on every plan (#290). A GPU or NPU
            // backend (Hexagon among them) reports GPU or IGPU and is kept.
            if (props.type == GGML_BACKEND_DEVICE_TYPE_ACCEL) continue;

            ComputeDevice d;
            d.name = props.name ? props.name : "";
            const char * reg_name = ggml_backend_reg_name(reg);
            d.backend = reg_name ? reg_name : "";
            d.description = props.description ? props.description : "";
            d.physical_id = props.device_id ? props.device_id : "";
            d.memory_free = props.memory_free;
            d.memory_total = props.memory_total;
            d.is_cpu = props.type == GGML_BACKEND_DEVICE_TYPE_CPU;
            // The device TYPE may only ever narrow this to "shared", never to "its own". The CPU's
            // memory is the host's by definition, and a device that calls itself integrated is
            // claiming shared memory - a claim worth believing, because believing it errs safe.
            // `TYPE_GPU` is not the opposite claim: Metal reports it on unified-memory hardware, so
            // taking it as evidence of separate memory is how one physical pool gets counted twice.
            // The driver's own answers and the buffer questions come later, once the device is open
            // (probe_device_memory); until then it stays Unknown - read as shared.
            if (d.is_cpu || props.type == GGML_BACKEND_DEVICE_TYPE_IGPU) d.shares_host_memory = Tri::Yes;
            // The host's memory is the CPU's by definition: it computes out of it, and a weight we
            // read there can be rebound. Every other device is asked in probe_device_memory.
            if (d.is_cpu) {
                d.host_buffer = Tri::Yes;
                d.rebindable = true;
            }
            // Two more capabilities the device declares for free. Whether it can copy while it
            // computes is a plain fact. Whether it can wrap memory we already own - the one thing a
            // streamed expert would need - is NOT, and the mapping below is asymmetric on purpose.
            //
            // `caps.buffer_from_host_ptr` is a declaration, and a false one does not establish
            // absence. In the pinned submodule the Vulkan, OpenCL and SYCL devices each report it
            // false while wiring a complete implementation into their device interface: Vulkan's
            // imports host memory through an extension whose success is per-device and per-call, so
            // there is nothing it could honestly promise in a blanket capability, and it promises
            // nothing. A rule reading No here would conclude "closed" about the backends that run on
            // the machines this project targets.
            //
            // Nor can we settle it by trying. Unlike its neighbour `get_host_buffer_type`, which
            // null-checks the interface pointer and returns nothing, `ggml_backend_dev_buffer_from_
            // host_ptr` calls straight through - so an attempt on a device that genuinely lacks it
            // dereferences null instead of declining. Until an instrument exists that can separate
            // the two, a yes is a fact and everything else is Unknown: the same shape as the
            // mapping-serialisation probe, and for the same reason.
            d.host_ptr_buffers = props.caps.buffer_from_host_ptr ? Tri::Yes : Tri::Unknown;
            d.async_copies = props.caps.async ? Tri::Yes : Tri::No;
            // Whether this device's buffers come out of the total the process locks against. The
            // CPU's are ordinary host memory and do not. For the rest it is a property of how the
            // platform backs a device allocation, which no call here reports: Unknown, which the
            // ledger charges like a yes - the reading that cannot overcommit, and the one observed
            // where it was measured (a device prefill took the system's wired count to 14.4 GB of 16).
            if (d.is_cpu) d.buffers_locked = Tri::No;
            // Whether a device cache's misses can be read into its slots in place: the function llama.cpp's
            // cache asks the device's registry for. Its absence is a fact (the cache then stages each miss in
            // host memory and uploads it); its presence promises no more than the export.
            if (!d.is_cpu)
                d.miss_fill =
                    ggml_backend_reg_get_proc_address(reg, k_host_base_proc) ? MissFill::InPlace : MissFill::Staged;
            h.devices.push_back(std::move(d));
        }
    }
}

} // namespace

// How many backends this binary carries, and how many it found beside itself. Recorded rather than
// recomputed, because the difference is only visible at the moment of loading — and it is the
// difference between two answers a plan must never conflate: "this machine has no accelerator" and
// "this build never went to look".
uint32_t g_backends_linked = 0;
uint32_t g_backends_loaded = 0;
bool g_backends_looked = false;

namespace {

// How ggml names a backend module (ggml-backend-reg.cpp: backend_filename_prefix/extension).
#if defined(_WIN32)
constexpr const char * kModulePrefix = "ggml-";
constexpr const char * kModuleExtension = ".dll";
#else
constexpr const char * kModulePrefix = "libggml-";
constexpr const char * kModuleExtension = ".so";
#endif

// "cuda" for libggml-cuda.so, "cpu" for libggml-cpu-haswell.so; "" for a file that is no module.
std::string module_backend(const std::string & file) {
    const std::string prefix = kModulePrefix, ext = kModuleExtension;
    if (file.size() <= prefix.size() + ext.size() || file.compare(0, prefix.size(), prefix) != 0 ||
        file.compare(file.size() - ext.size(), ext.size(), ext) != 0)
        return "";
    const std::string rest = file.substr(prefix.size(), file.size() - prefix.size() - ext.size());
    const size_t dash = rest.find('-');
    return dash == std::string::npos ? rest : rest.substr(0, dash);
}

std::vector<std::string> files_in(const std::string & dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(std::filesystem::u8path(dir), ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code fec;
        if (it->is_regular_file(fec)) out.push_back(it->path().filename().u8string());
    }
    return out;
}

} // namespace

BackendVariant choose_backend_module(const std::vector<BackendVariant> & variants, const std::string & base) {
    BackendVariant winner{base, 0};
    for (const BackendVariant & variant : variants) {
        // dt:plan.facts.backend-variant
        if (variant.score > winner.score) winner = variant;
    }
    return winner;
}

namespace {

// One module load, with the lines a start's log needs: what is being loaded, printed before the
// load — a driver can stop a module's init for as long as the process lives (#862), and this is
// the line such a start leaves as its last — then what came of it and how long it took.
void load_module_logged(const std::string & path, BackendLoadGuard * guard, BackendStep step = BackendStep::Load) {
    // dt:plan.facts.backend-probe
    if (guard && !guard->begin(path, step)) return;
    const size_t slash = path.find_last_of("/\\");
    const std::string file = slash == std::string::npos ? path : path.substr(slash + 1);
    log_printf(LogLevel::Info, "loading backend module %s ...", file.c_str());
    const auto t0 = std::chrono::steady_clock::now();
    const ggml_backend_reg_t reg = ggml_backend_load(path.c_str());
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
    if (guard) guard->finish();
    if (reg)
        log_printf(LogLevel::Info, "backend module %s registered %s in %lld ms", file.c_str(),
                   ggml_backend_reg_name(reg), (long long) ms.count());
    else
        log_printf(LogLevel::Warn, "backend module %s did not register in %lld ms", file.c_str(),
                   (long long) ms.count());
}

void load_backend_modules_of(const std::filesystem::path & dir,
                             const std::vector<std::string> & files,
                             const std::string & backend,
                             BackendLoadGuard * guard) {
    const std::string base_name = kModulePrefix + backend + kModuleExtension;
    std::string base;
    std::vector<BackendVariant> variants;
    for (const std::string & file : files) {
        if (file == base_name) {
            // As in ggml, the base needs no score probe. Open it only if it is selected.
            base = file;
            continue;
        }
        const std::string path = (dir / std::filesystem::u8path(file)).u8string();
        if (guard && !guard->begin(path, BackendStep::Inspect)) continue;
        log_printf(LogLevel::Info, "reading backend module %s exports ...", file.c_str());
        const pio::ModuleFacts facts = pio::probe_module(path);
        if (guard) guard->finish();
        if (!facts.loaded) {
            const char * reason = facts.load_error.empty() ? "the system loader refused it" : facts.load_error.c_str();
            log_printf(LogLevel::Warn, "skipping backend module %s: %s", file.c_str(), reason);
            continue;
        }
        if (!facts.backend_init) {
            log_printf(LogLevel::Warn, "skipping backend module %s: missing ggml_backend_init", file.c_str());
            continue;
        }
        variants.push_back({file, facts.score});
    }
    const BackendVariant winner = choose_backend_module(variants, base);
    if (winner.file.empty()) return;
    if (winner.score > 0)
        log_printf(LogLevel::Info, "backend module choice for %s: %s (score %d) of %zu variants", backend.c_str(),
                   winner.file.c_str(), winner.score, variants.size());
    load_module_logged((dir / std::filesystem::u8path(winner.file)).u8string(), guard);
}

} // namespace

std::vector<std::string> extra_backend_modules(const std::string & exe_dir,
                                               const std::vector<std::string> & extra_dirs) {
    std::set<std::string> taken, beside_exe;
    for (const std::string & f : files_in(exe_dir)) {
        beside_exe.insert(f);
        const std::string b = module_backend(f);
        if (!b.empty()) taken.insert(b);
    }
    std::vector<std::string> out;
    for (const std::string & dir : extra_dirs) {
        if (dir.empty()) continue;
        // Per backend, the module named after it alone when there is one, else the first variant.
        std::map<std::string, std::string> pick;
        std::vector<std::string> files = files_in(dir);
        std::sort(files.begin(), files.end());
        for (const std::string & f : files) {
            const std::string b = module_backend(f);
            if (b.empty() || beside_exe.count(f) || taken.count(b)) continue;
            const bool plain = f == kModulePrefix + b + kModuleExtension;
            if (!pick.count(b) || plain) pick[b] = f;
        }
        for (const auto & [b, f] : pick) {
            taken.insert(b);
            out.push_back((std::filesystem::u8path(dir) / std::filesystem::u8path(f)).u8string());
        }
    }
    return out;
}

void register_backends(const std::vector<std::string> & extra_dirs,
                       const std::string & explicit_module,
                       BackendLoadGuard * guard) {
    // Once: llama_backend_init() loads nothing when the registry is already filled, and a second
    // pass here would count the modules the first one loaded as linked in.
    if (g_backends_looked) return;
    // The first thing every front-end and every probe child does with llama.cpp, so the log bridge
    // goes in here: loading the backends already logs, and so does every model load after it.
    detail::install_llama_log();
    // What the registry holds before anything is loaded is what came linked in (the CPU backend
    // in a build that links it, nothing in one that loads it). Then the modules, one load at a
    // time with its line before it — a driver can stop a module's init for as long as the process
    // lives (#862), and the load it stopped is the one the log names. Left to itself ggml looks
    // for libraries named after each backend in the working directory too, which is wherever the
    // process happened to be started from; only the directory the executable is in is a place a
    // release put files, and a module it did not ship is not loaded. Within that folder the
    // choice is ggml's own: the best of a backend's variants by the score they export, the CPU's
    // modules last.
    g_backends_linked = (uint32_t) ggml_backend_reg_count();
    const std::string self = pio::self_path();
    if (!self.empty()) {
        const size_t slash = self.find_last_of("/\\");
        const std::string dir = slash == std::string::npos ? std::string(".") : self.substr(0, slash);
        // Follow the pinned ggml pass (ggml-backend-reg.cpp). Device order is part of the
        // planner's hardware fingerprint. Other module names need an explicit path or a pack.
        static constexpr const char * pass_order[] = {"blas",   "zendnn",  "zdnn", "cann",     "cuda",   "hip",
                                                      "hrx",    "metal",   "rpc",  "sycl",     "vulkan", "virtgpu",
                                                      "opencl", "hexagon", "musa", "openvino", "cpu"};
        std::map<std::string, std::vector<std::string>> by_backend;
        for (const std::string & file : files_in(dir)) {
            const std::string backend = module_backend(file);
            if (!backend.empty()) by_backend[backend].push_back(file);
        }
        const std::filesystem::path module_dir = std::filesystem::u8path(dir);
        for (const char * backend : pass_order) {
            const auto modules = by_backend.find(backend);
            if (modules != by_backend.end())
                load_backend_modules_of(module_dir, modules->second, backend,
                                        modules->first == "cpu" ? nullptr : guard);
        }
        if (!explicit_module.empty()) load_module_logged(explicit_module, guard);
        // Then the folders the front-end installed backends into, one module per backend the
        // executable's folder did not already supply, so no device is registered twice.
        for (const std::string & m : extra_backend_modules(dir, extra_dirs))
            load_module_logged(m, guard, BackendStep::Pack);
    } else {
        ggml_backend_load_all();
    }
    const uint32_t after = (uint32_t) ggml_backend_reg_count();
    g_backends_loaded = after > g_backends_linked ? after - g_backends_linked : 0;
    g_backends_looked = true;
}

BackendInventory backend_inventory() {
    BackendInventory inv;
    inv.linked = g_backends_linked;
    inv.loaded_at_runtime = g_backends_loaded;
    inv.looked = g_backends_looked;
    for (size_t i = 0; i < ggml_backend_reg_count(); ++i) {
        ggml_backend_reg_t reg = ggml_backend_reg_get(i);
        if (!reg) continue;
        inv.names.push_back(ggml_backend_reg_name(reg));
        // Read from what a backend offers, not from its name. A backend whose devices are added by
        // naming a server is remote: it offers nothing local whatever this machine has. The host's
        // own backend and a library the host calls into have devices of their own kind. Anything
        // else could offer a device here, and offering none on this machine is then the answer.
        if (ggml_backend_reg_get_proc_address(reg, bmoe::procs::k_rpc_add_server)) continue;
        const size_t n = ggml_backend_reg_dev_count(reg);
        bool host_side = n > 0;
        for (size_t j = 0; j < n; ++j) {
            ggml_backend_dev_t dev = ggml_backend_reg_dev_get(reg, j);
            const enum ggml_backend_dev_type t = ggml_backend_dev_type(dev);
            if (t != GGML_BACKEND_DEVICE_TYPE_CPU && t != GGML_BACKEND_DEVICE_TYPE_ACCEL) host_side = false;
            if (t == GGML_BACKEND_DEVICE_TYPE_GPU || t == GGML_BACKEND_DEVICE_TYPE_IGPU) {
                const char * d = ggml_backend_dev_description(dev);
                inv.graphics.push_back({ggml_backend_reg_name(reg), d ? d : ""});
            }
        }
        if (!host_side) ++inv.placeable;
    }
    return inv;
}

HardwareProfile probe_hardware(const char * model_path) {
    HardwareProfile h;

    h.residency_budget = pio::mem_available_bytes();
    h.memory_total = pio::mem_total_bytes();
    h.memory_installed = pio::mem_installed_bytes();
    h.anon_overflow = probe_anon_overflow();
    h.reclaim_exempt_max = pio::pinned_max_bytes();
    // A denied query is not a zero grant or a measured unlimited store. Carry its uncertainty
    // beside any independently known finite bound so the plan can make a bounded runtime attempt.
    const pio::LockLimit lockable = pio::lockable_limit();
    const pio::LockLimit in_place = pio::lock_in_place_limit();
    h.lockable_bytes = lockable.bytes;
    h.lockable_bytes_known = lockable.known;
    h.lock_in_place_bytes = in_place.bytes;
    h.lock_in_place_bytes_known = in_place.known;
    h.discardable_memory = pio::vm_discard_supported();
    h.n_cores = usable_cores();
    probe_core_classes(h);
    probe_threads_per_core(h);

    const BackendInventory inv = backend_inventory();
    h.backends_linked = inv.linked;
    h.backends_loaded = inv.loaded_at_runtime;
    h.backends_looked = inv.looked;
    h.backends_placeable = inv.placeable;

    probe_devices(h);

    if (model_path && *model_path) {
        // Whether uncached reads are actually in effect is a property of this path, not of the
        // platform: the same device answers yes on one filesystem and declines on another. Ask the
        // open what it got rather than reconstructing it from what was requested.
        bool effective = false;
        pio::fd_t fd = pio::open_read(model_path, /*direct=*/true, &effective);
        if (pio::fd_ok(fd)) {
            h.storage.direct_ok = effective ? Tri::Yes : Tri::No;
            pio::close_fd(fd);
        }
    }

    // Left Unknown on purpose: both cost real I/O to answer, and a plan that says "unprobed" is
    // worth more than one that assumes. See bmoe/probe.h.
    h.storage.mapping_serialises_reads = Tri::Unknown;

    h.label = std::to_string(h.n_cores) + " cores, " + std::to_string((unsigned long long) (h.residency_budget >> 20)) +
              " MiB available of " + std::to_string((unsigned long long) (h.memory_total >> 20)) + " MiB";
    return h;
}

void probe_device_memory(HardwareProfile & hw) {
    for (ComputeDevice & d : hw.devices) {
        if (d.is_cpu) continue;        // the host's memory is answered by definition in probe_devices
        if (!d.probe_here()) continue; // asked in another process, or found unusable there
        ggml_backend_dev_t dev = ggml_backend_dev_by_name(d.name.c_str());
        if (!dev) continue;
        // 1. Open the device. Opening is the one step every backend defines as making the device
        // ready, so after it every question below is safe on every backend; without it, which ones
        // are depends on the backend. A device that will not open is one nothing can run on.
        std::string why;
        ggml_backend_t backend = detail::open_device(dev, &why);
        if (!backend) {
            d.usable = Tri::No;
            d.unusable_reason = "its backend could not be opened (" + why + ")";
            continue;
        }
        const char * api = ggml_backend_reg_name(ggml_backend_dev_backend_reg(dev));

        // 2. What the device's own API says about its memory, for a backend whose device type does
        // not say it (one that reports every device as GPU, integrated or not): whether it is the
        // host's, answered by the driver as a fixed property; the allocation delta in
        // probe_device_costs stays for whatever neither tells. And the heaps it calls its own.
        const detail::NativeMemory native = detail::native_memory(api, d.description.c_str());
        d.shares_host_memory = detail::refine_memory_sharing(d.shares_host_memory, native.shared);

        // 3. A device that reads the host's memory may hold memory besides it that the host never
        // counted. ggml's own figure cannot say: for an integrated device a backend may sum every
        // heap it can map, the host's among them. So the heaps count only where the gap between what
        // is installed and what the system counts can hold all of them, and only in the whole
        // buffers the backend allocates, its largest of this device's type (detail::private_memory).
        ggml_backend_buffer_type_t buft = ggml_backend_dev_buffer_type(dev);
        const uint64_t block = buft ? (uint64_t) ggml_backend_buft_get_max_size(buft) : 0;
        d.buffer_max_bytes = block;
        if (d.reads_host_memory()) {
            const detail::DeviceLocalMemory own =
                detail::private_memory(native.local, hw.memory_installed, hw.memory_total, block);
            d.private_memory_total = own.total;
            d.private_memory_free = own.free;
        }

        // 4. Whether this device will execute over memory the host owns. Asking the backend for a
        // host buffer type is the question; a device that answers is one we can read flash into
        // and it can compute out of, which is exactly the pair of properties a streamed expert
        // needs. Host memory has it by definition, and a device with memory of its own may still
        // offer it - which is the difference between an accelerator that can serve streamed
        // experts and one that can only be handed a copy it repacks.
        d.host_buffer = d.reads_host_memory() || ggml_backend_dev_host_buffer_type(dev) != nullptr ? Tri::Yes : Tri::No;
        // Only a host address can be repointed at bytes we read ourselves, which is the
        // condition the expert streamer exists under. A device-local buffer's pointer is not one.
        d.rebindable = is_yes(d.host_buffer);

        ggml_backend_free(backend);
    }
}

void probe_device_support(HardwareProfile & hw, const ModelProfile & model) {
    if (model.expert_type_id < 0 || model.n_expert == 0) return; // nothing to ask about

    // Build the real operation in a context that allocates no tensor data: a MUL_MAT_ID over a 3-D
    // expert tensor of this model's own type and shape. Asking about the actual node is the whole
    // point - a table of "supported formats" would go stale the moment a backend gains a kernel,
    // and would have to be written once per vendor.
    ggml_init_params ip{};
    ip.mem_size = 4 * 1024 * 1024;
    ip.mem_buffer = nullptr;
    ip.no_alloc = true;
    ggml_context * ctx = ggml_init(ip);
    if (!ctx) return;

    // One op per expert layout the file carries: a mixed quant is executed in every one of its
    // formats, so a device that lacks a kernel for any of them cannot run the experts as a whole.
    // Asked for each rather than for the commonest, which is what this used to do.
    // Each is asked twice: over the weight as the file holds it, and over a view of a larger one, as a
    // device expert cache binds its slots (ComputeDevice::runs_expert_view).
    std::vector<ggml_tensor *> ops, view_ops;
    const std::vector<int> types =
        model.expert_type_ids.empty() ? std::vector<int>{model.expert_type_id} : model.expert_type_ids;
    for (int id : types) {
        const ggml_type type = (ggml_type) id;
        const int64_t blk = ggml_blck_size(type);
        if (blk <= 0) continue;
        // Shapes only have to be legal and representative; the graph is never run.
        const int64_t n_embd = blk * 8;
        const int64_t n_ff = blk * 8;
        const int64_t n_used = (int64_t) (model.n_expert_used ? model.n_expert_used : 1);

        // Shapes follow ggml_mul_mat_id's own contract: `as` is 3-D with one matrix per expert,
        // `b` is 3-D whose ne[2] is the token count, and `ids` is 2-D [n_expert_used, n_tokens].
        // One token is enough to ask the question, and keeping it at one keeps the assertions
        // trivially satisfied.
        ggml_tensor * w = ggml_new_tensor_3d(ctx, type, n_embd, n_ff, (int64_t) model.n_expert);
        ggml_tensor * x = ggml_new_tensor_3d(ctx, GGML_TYPE_F32, n_embd, 1, 1);
        ggml_tensor * ids = ggml_new_tensor_2d(ctx, GGML_TYPE_I32, n_used, 1);
        // One slot more than the layer reads, as the cache allocates its own.
        ggml_tensor * bank = ggml_new_tensor_3d(ctx, type, n_embd, n_ff, (int64_t) model.n_expert + 1);
        if (!w || !x || !ids || !bank) continue;
        ggml_tensor * slots =
            ggml_view_3d(ctx, bank, n_embd, n_ff, (int64_t) model.n_expert, bank->nb[1], bank->nb[2], 0);
        ops.push_back(weight_mul_mat_id(ctx, w, x, ids));
        view_ops.push_back(weight_mul_mat_id(ctx, slots, x, ids));
    }
    if (!ops.empty() && ops.size() == types.size()) {
        for (ComputeDevice & d : hw.devices) {
            if (!d.is_cpu && !d.probe_here()) continue; // asked in another process, or unusable
            ggml_backend_dev_t dev = ggml_backend_dev_by_name(d.name.c_str());
            if (!dev) continue;
            const auto runs_all = [dev](const std::vector<ggml_tensor *> & asked) {
                return std::all_of(asked.begin(), asked.end(),
                                   [dev](ggml_tensor * op) { return ggml_backend_dev_supports_op(dev, op); })
                           ? Tri::Yes
                           : Tri::No;
            };
            d.runs_expert_op = runs_all(ops);
            d.runs_expert_view = runs_all(view_ops);

            // Ask whether this device's buffer layout lets the prefill arena address and write one
            // routed expert at a time (the same geometric check DeviceExpertArena::size_slots runs).
            if (ggml_backend_buffer_type_t dev_buft = ggml_backend_dev_buffer_type(dev)) {
                const SliceSetCheckFn slice_fn = device_slice_set_fn(dev);
                bool checked = false;
                bool all_ok = true;
                if (!model.expert_specs.empty()) {
                    for (const ModelProfile::ExpertTensorSpec & spec : model.expert_specs) {
                        const ExpertSlotLayout sl = check_expert_slot_layout(
                            dev_buft, (ggml_type) spec.type_id, spec.ne0, spec.ne1, (int64_t) model.n_expert, slice_fn);
                        if (sl.failure == ExpertSlotLayout::Failure::BadArgs) continue;
                        checked = true;
                        if (!sl.ok) {
                            all_ok = false;
                            break;
                        }
                    }
                } else {
                    for (int id : types) {
                        const ggml_type type = (ggml_type) id;
                        const int64_t blk = ggml_blck_size(type);
                        if (blk <= 0) continue;
                        const ExpertSlotLayout sl = check_expert_slot_layout(dev_buft, type, blk * 8, blk * 8,
                                                                             (int64_t) model.n_expert, slice_fn);
                        if (sl.failure == ExpertSlotLayout::Failure::BadArgs) continue;
                        checked = true;
                        if (!sl.ok) {
                            all_ok = false;
                            break;
                        }
                    }
                }
                if (checked) d.addresses_one_expert = all_ok ? Tri::Yes : Tri::No;
            }

            // A device that executes this layout only out of a buffer type of its own needs the
            // weight converted at load. For a streamed expert that is fatal rather than merely
            // costly: the streamer's whole mechanism is rebinding `data` onto the file's native
            // layout, and a repack is precisely what replaces that layout.
            // Ask about the buffer type this weight would ACTUALLY live in. For a streamed
            // expert that is the host buffer where one is offered, not the device's default:
            // a discrete accelerator's own buffer needs a repack and its host buffer does not,
            // and reading the wrong one of the two is the difference between "this device
            // cannot serve streamed experts" and the truth.
            ggml_backend_buffer_type_t buft = ggml_backend_dev_host_buffer_type(dev);
            if (!buft) buft = ggml_backend_dev_buffer_type(dev);
            d.needs_repack = (buft && !ggml_backend_buft_is_host(buft)) ? Tri::Yes : Tri::No;
        }
    }
    ggml_free(ctx);
}

} // namespace bmoe
