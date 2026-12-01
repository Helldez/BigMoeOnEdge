#include "memory_topology.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace bmoe::detail {

namespace {

// The Vulkan loader ggml's backend linked, if it is in this process. Never loaded here, for the
// reason the OpenCL answer gives: where the backend's module was not loaded there is nothing to ask,
// and another copy could resolve to a different driver than the one the backend computes on.
PFN_vkGetInstanceProcAddr loaded_vulkan_loader() {
#if defined(_WIN32)
    HMODULE lib = GetModuleHandleA("vulkan-1.dll");
    return lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr")) : nullptr;
#else
    for (const char * file : {"libvulkan.so.1", "libvulkan.so", "libvulkan.1.dylib", "libMoltenVK.dylib"}) {
        void * lib = dlopen(file, RTLD_NOW | RTLD_NOLOAD);
        if (!lib) continue;
        void * sym = dlsym(lib, "vkGetInstanceProcAddr");
        dlclose(lib); // the reference NOLOAD took; the backend's own keeps the library loaded
        if (sym) return reinterpret_cast<PFN_vkGetInstanceProcAddr>(sym);
    }
    return nullptr;
#endif
}

bool has_device_extension(PFN_vkEnumerateDeviceExtensionProperties enumerate, VkPhysicalDevice dev, const char * name) {
    uint32_t n = 0;
    if (enumerate(dev, nullptr, &n, nullptr) != VK_SUCCESS || n == 0) return false;
    std::vector<VkExtensionProperties> ext(n);
    if (enumerate(dev, nullptr, &n, ext.data()) != VK_SUCCESS) return false;
    for (const VkExtensionProperties & e : ext)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

// An instance of our own on the loader the backend already loaded, destroyed with this. The backend's
// instance is not reachable through ggml's API, and what is read here is a property of the physical
// device, the same through any instance.
struct OwnInstance {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkDestroyInstance destroy = nullptr;
    explicit OwnInstance(uint32_t api_version) {
        gipa = loaded_vulkan_loader();
        if (!gipa) return;
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
        if (!create) return;
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.apiVersion = api_version;
        VkInstanceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pApplicationInfo = &app;
        if (create(&ci, nullptr, &instance) != VK_SUCCESS) instance = VK_NULL_HANDLE;
        if (instance) destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    }
    ~OwnInstance() {
        if (instance && destroy) destroy(instance, nullptr);
    }
    OwnInstance(const OwnInstance &) = delete;
    OwnInstance & operator=(const OwnInstance &) = delete;
    bool ok() const { return instance != VK_NULL_HANDLE && destroy != nullptr; }
};

} // namespace

// The DEVICE_LOCAL heaps of the device whose deviceName is the description (ggml's Vulkan backend
// reports that name as the description), and what is left of them under the driver's budget where it
// states one. Read through an instance of our own on the loader the backend already loaded: the
// backend's instance is not reachable through ggml's API, and the heaps are a property of the physical
// device, the same through any instance. Several devices of that name must agree.
DeviceLocalMemory vulkan_device_local_memory(const char * description) {
    if (!description || !*description) return {};
    const PFN_vkGetInstanceProcAddr gipa = loaded_vulkan_loader();
    if (!gipa) return {};
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    const auto instance_version =
        reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(nullptr, "vkEnumerateInstanceVersion"));
    if (!create_instance) return {};

    // The budget needs vkGetPhysicalDeviceMemoryProperties2, core from 1.1; a 1.0 loader answers the
    // heap sizes alone, and what is free is then read as all of it.
    uint32_t loader_version = VK_API_VERSION_1_0;
    if (instance_version && instance_version(&loader_version) != VK_SUCCESS) loader_version = VK_API_VERSION_1_0;
    const bool v11 = loader_version >= VK_API_VERSION_1_1;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = v11 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (create_instance(&ci, nullptr, &instance) != VK_SUCCESS || instance == VK_NULL_HANDLE) return {};

    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    const auto enumerate =
        reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto properties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
    const auto memory2 = v11 ? reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(
                                   gipa(instance, "vkGetPhysicalDeviceMemoryProperties2"))
                             : nullptr;
    const auto extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gipa(instance, "vkEnumerateDeviceExtensionProperties"));

    DeviceLocalMemory found;
    bool seen = false, disagree = false;
    uint32_t n = 0;
    if (destroy && enumerate && properties && memory && extensions && enumerate(instance, &n, nullptr) == VK_SUCCESS &&
        n > 0) {
        std::vector<VkPhysicalDevice> devices(n);
        if (enumerate(instance, &n, devices.data()) != VK_SUCCESS) n = 0;
        for (uint32_t i = 0; i < n; ++i) {
            VkPhysicalDeviceProperties p{};
            properties(devices[i], &p);
            if (std::strcmp(p.deviceName, description) != 0) continue;

            VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
            budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
            VkPhysicalDeviceMemoryProperties2 mp2{};
            mp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
            const bool budgeted = memory2 && has_device_extension(extensions, devices[i], "VK_EXT_memory_budget");
            if (budgeted) {
                mp2.pNext = &budget;
                memory2(devices[i], &mp2);
            } else {
                memory(devices[i], &mp2.memoryProperties);
            }

            DeviceLocalMemory m;
            const VkPhysicalDeviceMemoryProperties & mp = mp2.memoryProperties;
            for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) {
                if (!(mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
                const uint64_t size = mp.memoryHeaps[h].size;
                m.total += size;
                // A driver may state a budget past the heap itself; the heap is the ceiling.
                const uint64_t cap = budgeted ? std::min<uint64_t>(budget.heapBudget[h], size) : size;
                const uint64_t used = budgeted ? budget.heapUsage[h] : 0;
                const uint64_t free = cap > used ? cap - used : 0;
                m.free += free;
                if (free > m.largest_free) m.largest_free = free;
            }
            if (seen && m.total != found.total) disagree = true; // same name, different memory
            if (!seen || m.free < found.free) found = m;         // the smaller free, should they differ
            seen = true;
        }
    }
    if (destroy) destroy(instance, nullptr);
    return seen && !disagree ? found : DeviceLocalMemory{};
}

// The device's type as its driver states it, for the device whose deviceName is the description: a
// discrete GPU has memory of its own, an integrated one reads the host's. ggml's Vulkan backend passes
// on only the second (IGPU), and a GPU type alone is no evidence of separate memory (Metal reports it on
// unified memory), so without this a discrete card's memory was settled only by watching what an
// allocation took from the host, a reading a container's figures can blur; read as shared, the card's
// memory was charged to the host and the model streamed (#775). Any other type (virtual, CPU, other)
// says nothing about where the memory is and answers Unknown, as does a name whose devices disagree.
Tri vulkan_memory_sharing(const char * description) {
    if (!description || !*description) return Tri::Unknown;
    const OwnInstance vk(VK_API_VERSION_1_0);
    if (!vk.ok()) return Tri::Unknown;
    const auto enumerate =
        reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(vk.gipa(vk.instance, "vkEnumeratePhysicalDevices"));
    const auto properties =
        reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(vk.gipa(vk.instance, "vkGetPhysicalDeviceProperties"));
    uint32_t n = 0;
    if (!enumerate || !properties || enumerate(vk.instance, &n, nullptr) != VK_SUCCESS || n == 0) return Tri::Unknown;
    std::vector<VkPhysicalDevice> devices(n);
    if (enumerate(vk.instance, &n, devices.data()) != VK_SUCCESS) return Tri::Unknown;
    Tri found = Tri::Unknown;
    bool seen = false;
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p{};
        properties(devices[i], &p);
        if (std::strcmp(p.deviceName, description) != 0) continue;
        const Tri answer = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? Tri::No
                           : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? Tri::Yes
                                                                                    : Tri::Unknown;
        if (seen && answer != found) return Tri::Unknown; // same name, different memory
        found = answer;
        seen = true;
    }
    return found;
}

} // namespace bmoe::detail
