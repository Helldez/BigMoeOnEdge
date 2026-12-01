#include "memory_topology.h"

#include <cstring>

namespace bmoe::detail {

// One line per API, compiled where that API is, and each line answers both questions: a backend
// without a line answers nothing to either, which leaves its device the host's memory, measured in
// probe_device_costs. An API that has no answer to one of them says so in its line.
NativeMemory native_memory(const char * backend, const char * description) {
    if (!backend || !description || !*description) return {};
#if defined(BMOE_HAVE_METAL_MEMORY_PROBE)
    // Metal's heaps are the unified pool itself: nothing besides the host's to report.
    if (std::strcmp(backend, "MTL") == 0) return {metal_memory_sharing(description), {}};
#endif
#if defined(BMOE_HAVE_OPENCL_MEMORY_PROBE)
    // OpenCL reports one global memory size, with no split between the device's own and the host's.
    if (std::strcmp(backend, "OpenCL") == 0) return {opencl_memory_sharing(description), {}};
#endif
#if defined(BMOE_HAVE_VULKAN_MEMORY_PROBE)
    // Vulkan's device type already says integrated (IGPU), so sharing is left to it.
    if (std::strcmp(backend, "Vulkan") == 0) return {Tri::Unknown, vulkan_device_local_memory(description)};
#endif
    return {};
}

} // namespace bmoe::detail
