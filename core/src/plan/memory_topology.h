#pragma once

#include "bmoe/hardware_profile.h"

namespace bmoe::detail {

// A flat allocation delta can miss shared pages already charged to the process. It cannot
// contradict positive evidence that the device uses the host's physical pool.
inline Tri refine_memory_sharing(Tri known, Tri measured) {
    if (known == Tri::Yes || measured == Tri::Unknown) return known;
    return measured;
}

// The pinned Metal backend uses the system default physical device. A description mismatch
// leaves topology unknown rather than assigning another device's memory to this one.
Tri metal_memory_sharing(const char * description);

// OpenCL's CL_DEVICE_HOST_UNIFIED_MEMORY, for the device whose CL_DEVICE_NAME is the description
// (ggml's OpenCL backend reports that name as the description). Read through the OpenCL library
// the backend already loaded into this process, never one loaded here: on a system without OpenCL
// the backend is not loaded and the answer is Unknown. Several devices of that name must agree.
Tri opencl_memory_sharing(const char * description);

// What a device's own API reports as memory local to the device, and what is free of it. Not yet the
// device's own in the profile's sense: on some integrated GPUs a driver reports the host's pool, or
// the share of it the device may map, as device-local, so a figure from here becomes private memory
// only through `private_memory` below. Zero where the API is not present, does not find the device by
// the description ggml gave it, or devices of that description disagree.
struct DeviceLocalMemory {
    uint64_t total = 0;        // every device-local heap
    uint64_t free = 0;         // what is free of them
    uint64_t largest_free = 0; // what is free of the largest one: a buffer lives in one heap, whole
};

// What a device's own API says about its memory: the same two questions for every backend, asked
// once the device is open (probe_device_memory). `shared`: whether the device's memory is the host's,
// for a backend whose ggml device type does not say it (one that reports every device as GPU,
// integrated or not), answered by the driver as a fixed property where measuring what an allocation
// costs the host is a reading of a noisy figure. `local`: the heaps it calls its own. Each backend's
// line answers both, and says Unknown / nothing where its API has no answer, a device the API does
// not find by the description ggml gave it, or a driver that does not answer; a backend with no
// line answers nothing to both. `backend` is the ggml registry's name for the backend.
struct NativeMemory {
    Tri shared = Tri::Unknown;
    DeviceLocalMemory local;
};
NativeMemory native_memory(const char * backend, const char * description);

// Vulkan's DEVICE_LOCAL heaps for the device whose deviceName is the description, read through the
// loader the backend already loaded into this process, never one loaded here.
DeviceLocalMemory vulkan_device_local_memory(const char * description);

// Vulkan's VkPhysicalDeviceType for the device whose deviceName is the description: DISCRETE_GPU is
// memory of its own (No), INTEGRATED_GPU the host's (Yes), any other type Unknown. Read through the
// loader the backend already loaded into this process, never one loaded here.
Tri vulkan_memory_sharing(const char * description);

// Device-local memory counts as the device's own only where ALL of it fits in the memory installed
// that the operating system does not count. Memory the firmware set aside for the device lies in that
// gap and nowhere else; device-local memory larger than the gap is, at least in part, the host's own
// pool reported again, and no share of it can be told apart. So the answer is all or nothing, and
// nothing where the installed size is unknown: the device is then the host's memory and no more.
//
// And what of it is free counts only in the buffers the backend actually allocates: a buffer is placed
// whole in one heap, so a heap smaller than the backend's buffer (`block`, ggml's largest buffer of
// the device's type) is passed over and the buffer lands in the host's memory. Measured on a laptop
// whose firmware reserved 1 GiB in heaps of 768 and 256 MiB: a 4.8 GB model held on the GPU in 1 GiB
// buffers raised the reserved memory in use by 38 MiB and the shared by 5.1 GB. So the usable part is
// the whole buffers the largest heap takes; an unknown buffer size takes none.
inline DeviceLocalMemory private_memory(DeviceLocalMemory local, uint64_t installed, uint64_t visible, uint64_t block) {
    if (local.total == 0 || installed <= visible || local.total > installed - visible) return {};
    const uint64_t largest = local.largest_free < local.free ? local.largest_free : local.free;
    const uint64_t usable = block > 0 ? largest / block * block : 0;
    return {local.total, usable, usable};
}

} // namespace bmoe::detail
