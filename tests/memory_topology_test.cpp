#include "memory_topology.h"

#include "../io/platform_io.h"
#include "bmoe/probe.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using bmoe::Tri;
using bmoe::detail::refine_memory_sharing;

int main() {
    int failures = 0;
    const auto check = [&](bool condition, const char * name) {
        std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", name);
        if (!condition) ++failures;
    };

    check(refine_memory_sharing(Tri::Yes, Tri::No) == Tri::Yes,
          "a flat allocation delta cannot turn a known shared pool into extra capacity");
    check(refine_memory_sharing(Tri::Yes, Tri::Unknown) == Tri::Yes,
          "an unavailable sample preserves known shared memory");
    check(refine_memory_sharing(Tri::Unknown, Tri::Yes) == Tri::Yes,
          "a positive allocation charge establishes shared memory");
    check(refine_memory_sharing(Tri::No, Tri::Yes) == Tri::Yes,
          "a host charge takes precedence over an earlier separate-memory conclusion");
    check(refine_memory_sharing(Tri::No, Tri::Unknown) == Tri::No,
          "an unavailable sample preserves a known separate pool");
    check(refine_memory_sharing(Tri::Unknown, Tri::No) == Tri::No,
          "the allocation probe retains its existing separate-memory path");

    // The native answer is asked by backend; a backend with no native answer, or no description to
    // find the device by, says nothing rather than guessing.
    check(bmoe::detail::native_memory(nullptr, "any").shared == Tri::Unknown, "no backend name means unknown");
    check(bmoe::detail::native_memory("MTL", nullptr).shared == Tri::Unknown, "no description means unknown");
    check(bmoe::detail::native_memory("a backend with no native answer", "any device").shared == Tri::Unknown,
          "a backend this probe does not ask is left to the device type and the allocation probe");
    // Device-local memory is the device's own only where all of it fits in what is installed and not
    // counted by the system. The figures are a 16 GiB laptop whose firmware set 1 GiB aside for its
    // integrated GPU (the system counts 14.83 GiB), and the same GPU reported by a driver that maps
    // half the host's memory as device-local.
    {
        using bmoe::detail::DeviceLocalMemory;
        using bmoe::detail::private_memory;
        constexpr uint64_t MiB = 1ull << 20, GiB = 1ull << 30;
        const uint64_t installed = 16 * GiB, visible = 15186 * MiB, block = 1 * GiB;
        // That laptop's two heaps, 768 and 256 MiB: its own, and too small for one 1 GiB buffer.
        const DeviceLocalMemory carve = private_memory({1024 * MiB, 973 * MiB, 730 * MiB}, installed, visible, block);
        check(carve.total == 1024 * MiB && carve.free == 0,
              "device-local memory inside the uncounted gap is the device's own, usable only in whole buffers");
        check(private_memory({1024 * MiB, 973 * MiB, 730 * MiB}, installed, visible, 256 * MiB).free == 512 * MiB,
              "smaller buffers: as many whole ones as the largest heap takes");
        check(private_memory({8 * GiB, 8 * GiB, 8 * GiB}, installed, visible, block).total == 0,
              "device-local memory larger than the gap is the host's pool reported again: none of it counts");
        check(private_memory({1024 * MiB, 973 * MiB, 730 * MiB}, 0, visible, block).total == 0,
              "an unknown installed size establishes nothing");
        check(private_memory({1024 * MiB, 973 * MiB, 730 * MiB}, visible, visible, block).total == 0,
              "no gap (unified memory the system counts whole): nothing is private");
        check(private_memory({1024 * MiB, 973 * MiB, 730 * MiB}, installed, visible, 0).free == 0,
              "an unknown buffer size credits nothing");
        // A 128 GiB machine whose firmware gave its GPU 96 GiB as one heap, 95.6 GiB of it free.
        const DeviceLocalMemory large =
            private_memory({96 * GiB, 97894 * MiB, 97894 * MiB}, 128 * GiB, 31 * GiB, block);
        check(large.total == 96 * GiB && large.free == 95 * GiB,
              "a large reserve in one heap: the whole buffers it takes, the part of one left over not counted");
        check(bmoe::detail::native_memory("a backend with no heap answer", "any device").local.total == 0,
              "a backend this probe does not ask leaves the device the host's memory");
        check(bmoe::detail::native_memory(nullptr, "any").local.total == 0, "no backend name: nothing");
    }
    // The firmware's memory map, in the kernel's layout: RAM and reserved ranges count, the rest does
    // not, and a map this cannot read is no evidence. The ranges are a 16 GiB machine whose firmware
    // reserved 1 GiB for its integrated GPU, beside an ACPI table.
    {
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / "bmoe_firmware_map_test";
        std::error_code ec;
        fs::remove_all(root, ec);
        const auto range = [&](const char * n, const char * start, const char * end, const char * type) {
            fs::create_directories(root / n);
            std::ofstream(root / n / "start") << start << std::endl;
            std::ofstream(root / n / "end") << end << std::endl;
            std::ofstream(root / n / "type") << type << std::endl;
        };
        range("0", "0x0", "0x3bfffffff", "System RAM");       // 15 GiB
        range("1", "0x3c0000000", "0x3ffffffff", "Reserved"); // 1 GiB set aside
        range("2", "0x400000000", "0x4000fffff", "ACPI Tables");
        using bmoe::pio::firmware_map_bytes;
        check(firmware_map_bytes(root.string().c_str()) == 16ull << 30,
              "firmware map: RAM and reserved ranges are the memory installed, the ACPI table is not");
        check(firmware_map_bytes((root / "absent").string().c_str()) == 0, "firmware map: no map means unknown");
        range("3", "0x500000000", "not a number", "Reserved");
        check(firmware_map_bytes(root.string().c_str()) == 0, "firmware map: a range it cannot read is no evidence");
        fs::remove_all(root, ec);
    }
#if defined(BMOE_HAVE_VULKAN_MEMORY_PROBE)
    check(bmoe::detail::vulkan_device_local_memory(nullptr).total == 0, "Vulkan: no description means nothing");
    check(bmoe::detail::vulkan_device_local_memory("not a Vulkan device").total == 0,
          "Vulkan: a description no device has cannot borrow another device's heaps");
#endif
#if defined(BMOE_HAVE_OPENCL_MEMORY_PROBE)
    check(bmoe::detail::opencl_memory_sharing(nullptr) == Tri::Unknown, "OpenCL: no description means unknown");
    check(bmoe::detail::opencl_memory_sharing("not an OpenCL device") == Tri::Unknown,
          "OpenCL: a description no device has cannot borrow another device's topology");
#endif

#if defined(BMOE_HAVE_METAL_MEMORY_PROBE)
    check(bmoe::detail::metal_memory_sharing(nullptr) == Tri::Unknown, "no device description means unknown");
    check(bmoe::detail::metal_memory_sharing("not a native Metal device") == Tri::Unknown,
          "a description mismatch cannot borrow another device's topology");
    bmoe::register_backends();
    bmoe::HardwareProfile hw = bmoe::probe_hardware(nullptr);
    bmoe::probe_device_memory(hw);
    for (const auto & device : hw.devices) {
        if (device.name != "MTL0") continue;
        const Tri native = bmoe::detail::metal_memory_sharing(device.description.c_str());
        if (native == Tri::Unknown) {
            std::puts("[SKIP] native Metal topology unavailable or description does not match");
            continue;
        }
        check(device.shares_host_memory == native,
              "the device memory probe carries native Metal topology into the profile");
        bmoe::ComputeDevice roundtrip = device;
        check(bmoe::device_facts_from_text(bmoe::device_facts_to_text(device), roundtrip) &&
                  roundtrip.shares_host_memory == native,
              "the isolated-probe protocol preserves native topology");
    }
#endif
    return failures ? 1 : 0;
}
