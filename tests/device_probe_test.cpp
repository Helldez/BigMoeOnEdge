// probe_devices (core/src/plan/hardware_probe.cpp): which of ggml's registered devices the planner
// is told about. The rule under test is a fact, not a name: a device ggml registers as an
// accelerator (BLAS, AMX, ...) is a library the host's graphs call into and never a placement
// target, so it is left out of the profile; every other device (CPU, GPU, integrated GPU, an NPU
// that registers as a GPU) is kept. Run against this build's real registry, so on a build that
// links BLAS (macOS by default) the exclusion is exercised, and on any build the keep side is.
#include "bmoe/hardware_profile.h"
#include "bmoe/probe.h"

#include "../core/src/plan/open_device.h"
#include "ggml-backend-impl.h"
#include "ggml-backend.h"

#include <cstdio>
#include <stdexcept>
#include <string>

static int failures = 0;
#define CHECK(cond, what)                                                                                              \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what);                                        \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

// device_computes: what tells a device that is lost from a graph that failed once. The device here is this
// build's CPU with its graph compute replaced, in the three ways a backend answers for a device it lost.
static enum ggml_status graph_fails(ggml_backend_t, ggml_cgraph *) {
    return GGML_STATUS_FAILED;
}
static enum ggml_status graph_throws(ggml_backend_t, ggml_cgraph *) {
    throw std::runtime_error("device lost");
}
static enum ggml_status graph_undone(ggml_backend_t, ggml_cgraph *) {
    return GGML_STATUS_SUCCESS; // reported done, nothing written
}
static enum ggml_status (*s_compute)(ggml_backend_t, ggml_cgraph *) = nullptr;
static ggml_backend_dev_t s_cpu = nullptr;
static ggml_backend_t open_replaced(ggml_backend_dev_t, const char * params) {
    ggml_backend_t b = ggml_backend_dev_init(s_cpu, params);
    if (b && s_compute) b->iface.graph_compute = s_compute;
    return b;
}
static ggml_backend_t open_nothing(ggml_backend_dev_t, const char *) {
    return nullptr;
}

static void lost_device_checks() {
    s_cpu = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_CPU);
    CHECK(s_cpu != nullptr, "the host's device is registered");
    if (!s_cpu) return;
    ggml_backend_device dev = *s_cpu;
    dev.iface.init_backend = open_replaced;
    CHECK(bmoe::detail::device_computes(&dev), "a device that computes is not lost");
    s_compute = graph_fails;
    CHECK(!bmoe::detail::device_computes(&dev), "a device whose graphs fail is lost");
    s_compute = graph_throws;
    CHECK(!bmoe::detail::device_computes(&dev), "a device whose graphs throw is lost");
    s_compute = graph_undone;
    CHECK(!bmoe::detail::device_computes(&dev), "a device that reports a graph it did not compute is lost");
    dev.iface.init_backend = open_nothing;
    CHECK(!bmoe::detail::device_computes(&dev), "a device that does not open is lost");
}

int main() {
    bmoe::register_backends();
    lost_device_checks();
    const bmoe::HardwareProfile hw = bmoe::probe_hardware(nullptr);

    const auto listed = [&](const std::string & name) {
        for (const bmoe::ComputeDevice & d : hw.devices)
            if (d.name == name) return true;
        return false;
    };

    int n_accel = 0, n_kept = 0;
    for (size_t i = 0; i < ggml_backend_dev_count(); ++i) {
        ggml_backend_dev_t dev = ggml_backend_dev_get(i);
        const std::string name = ggml_backend_dev_name(dev);
        if (ggml_backend_dev_type(dev) == GGML_BACKEND_DEVICE_TYPE_ACCEL) {
            ++n_accel;
            CHECK(!listed(name), ("an accelerator is not a device: " + name).c_str());
        } else {
            ++n_kept;
            CHECK(listed(name), ("a placeable device is listed: " + name).c_str());
        }
    }
    CHECK(hw.devices.size() == (size_t) n_kept, "the profile lists exactly the placeable devices");
    bool has_cpu = false;
    for (const bmoe::ComputeDevice & d : hw.devices)
        has_cpu = has_cpu || d.is_cpu;
    CHECK(has_cpu, "the host is always listed");

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("device_probe: ok (%d listed, %d accelerator(s) left out)\n", n_kept, n_accel);
    return 0;
}
