#pragma once

#include "bmoe/hardware_profile.h"

namespace bmoe::detail {

// A flat allocation delta can miss shared pages already charged to the process. It cannot
// contradict positive evidence that the device uses the host's physical pool.
inline Tri refine_memory_sharing(Tri known, Tri measured) {
    if (known == Tri::Yes || measured == Tri::Unknown) return known;
    return measured;
}

// What a device's own API says about its memory, for a backend whose ggml device type does not say
// it (a backend that reports every device as GPU, integrated or not). The device's driver answers
// the question as a fixed property, the same on every run, where measuring what an allocation costs
// the host is a reading of a noisy figure. One answer per API, each compiled where its API is
// present; Unknown for any other backend, a device the API does not find by the description ggml
// gave it, or a driver that does not answer. `backend` is the ggml registry's name for the backend.
Tri native_memory_sharing(const char * backend, const char * description);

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
    uint64_t total = 0;
    uint64_t free = 0;
};
DeviceLocalMemory native_device_local_memory(const char * backend, const char * description);

// Vulkan's DEVICE_LOCAL heaps for the device whose deviceName is the description, read through the
// loader the backend already loaded into this process, never one loaded here.
DeviceLocalMemory vulkan_device_local_memory(const char * description);

// Device-local memory counts as the device's own only where ALL of it fits in the memory installed
// that the operating system does not count. Memory the firmware set aside for the device lies in that
// gap and nowhere else; device-local memory larger than the gap is, at least in part, the host's own
// pool reported again, and no share of it can be told apart. So the answer is all or nothing, and
// nothing where the installed size is unknown: the device is then the host's memory and no more.
inline DeviceLocalMemory private_memory(DeviceLocalMemory local, uint64_t installed, uint64_t visible) {
    if (local.total == 0 || installed <= visible || local.total > installed - visible) return {};
    return {local.total, local.free < local.total ? local.free : local.total};
}

} // namespace bmoe::detail
