#include "memory_topology.h"

#include <cstring>

namespace bmoe::detail {

// One line per API whose own answer says more than ggml's device type, compiled where that API is.
// A backend that reports every device as GPU (Metal, OpenCL) needs its API to tell integrated from
// not. One that reports IGPU for an integrated device (Vulkan, CUDA, SYCL) has already said "shared"
// where it is, but its GPU type is not the claim "its own memory"; Vulkan's driver makes that claim
// as a type of its own (DISCRETE_GPU), so it gets a line too.
Tri native_memory_sharing(const char * backend, const char * description) {
    if (!backend || !description || !*description) return Tri::Unknown;
#if defined(BMOE_HAVE_METAL_MEMORY_PROBE)
    if (std::strcmp(backend, "MTL") == 0) return metal_memory_sharing(description);
#endif
#if defined(BMOE_HAVE_OPENCL_MEMORY_PROBE)
    if (std::strcmp(backend, "OpenCL") == 0) return opencl_memory_sharing(description);
#endif
#if defined(BMOE_HAVE_VULKAN_MEMORY_PROBE)
    if (std::strcmp(backend, "Vulkan") == 0) return vulkan_memory_sharing(description);
#endif
    return Tri::Unknown;
}

// One line per API that reports a device's heaps. A backend without one leaves the device the host's.
DeviceLocalMemory native_device_local_memory(const char * backend, const char * description) {
    if (!backend || !description || !*description) return {};
#if defined(BMOE_HAVE_VULKAN_MEMORY_PROBE)
    if (std::strcmp(backend, "Vulkan") == 0) return vulkan_device_local_memory(description);
#endif
    return {};
}

} // namespace bmoe::detail
