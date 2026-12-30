// The real-layer probe (core/src/plan/layer_probe.cpp) must hand MUL_MAT_ID its routing indices in the
// layout llama.cpp's graph does: ggml_argsort_top_k returns k columns of a table one row of n_expert
// wide per token, so the row stride counts the experts of the weight, not k. A backend may size a
// buffer from that stride (OpenCL's router reorder does), and a probe that packed the k indices ended
// inside it on experts in an IQ format, on a layer the model itself computes (#972).
//
// The device here is this build's CPU registered a second time as a GPU with memory of its own, with
// its graph compute watched: every graph the probe builds for a device passes through it, at decode
// width, at prefill width and at the widths the pass work is measured at.
#include "bmoe/hardware_profile.h"
#include "bmoe/model_profile.h"
#include "bmoe/planner.h"
#include "bmoe/probe.h"

#include "ggml-backend-impl.h"
#include "ggml-backend.h"
#include "ggml.h"
#include "layer_probe.h"

#include <cstdio>
#include <set>

static int failures = 0;
#define CHECK(cond, what)                                                                                              \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what);                                        \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static ggml_backend_dev_t s_cpu = nullptr;
static enum ggml_status (*s_compute)(ggml_backend_t, ggml_cgraph *) = nullptr;
static std::set<int64_t> s_widths; // how many tokens wide the routed matmuls seen were
static int s_packed = 0;           // those whose row stride is not the weight's expert count
static bool s_telling = true;      // whether k was under the expert count, where the two layouts differ

static enum ggml_status watched_compute(ggml_backend_t backend, ggml_cgraph * gf) {
    for (int i = 0; i < ggml_graph_n_nodes(gf); ++i) {
        const ggml_tensor * n = ggml_graph_node(gf, i);
        if (n->op != GGML_OP_MUL_MAT_ID) continue;
        const ggml_tensor *weight = n->src[0], *ids = n->src[2];
        s_widths.insert(ids->ne[1]);
        if (ids->nb[1] != (size_t) weight->ne[2] * ids->nb[0]) ++s_packed;
        if (ids->ne[0] >= weight->ne[2]) s_telling = false;
    }
    return s_compute(backend, gf);
}
static ggml_backend_t open_watched(ggml_backend_dev_t, const char * params) {
    ggml_backend_t b = ggml_backend_dev_init(s_cpu, params);
    if (!b) return nullptr;
    s_compute = b->iface.graph_compute;
    b->iface.graph_compute = watched_compute;
    return b;
}
static const char * watched_name(ggml_backend_dev_t) {
    return "watched";
}
static enum ggml_backend_dev_type watched_type(ggml_backend_dev_t) {
    return GGML_BACKEND_DEVICE_TYPE_GPU;
}
static void watched_memory(ggml_backend_dev_t, size_t * free, size_t * total) {
    *free = *total = (size_t) 2 << 30;
}

int main(int argc, char ** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s model.gguf\n", argv[0]);
        return 2;
    }
    bmoe::register_backends();
    const bmoe::HardwareProfile all = bmoe::probe_hardware(nullptr);
    s_cpu = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_CPU);
    CHECK(s_cpu != nullptr, "the host's device is registered");
    if (!s_cpu) return 1;

    static ggml_backend_device dev = *s_cpu;
    dev.iface.get_name = watched_name;
    dev.iface.get_type = watched_type;
    dev.iface.get_memory = watched_memory;
    dev.iface.init_backend = open_watched;
    ggml_backend_device_register(&dev);

    // The host and the watched device alone, whatever else this machine has.
    bmoe::HardwareProfile hw = all;
    hw.devices.clear();
    for (const bmoe::ComputeDevice & d : all.devices)
        if (d.is_cpu) hw.devices.push_back(d);
    if (hw.best_threads == 0) hw.best_threads = 2;
    bmoe::ComputeDevice watched;
    watched.name = "watched";
    watched.shares_host_memory = bmoe::Tri::No;
    hw.devices.push_back(watched);

    const bmoe::ModelProfile model = bmoe::probe_model(argv[1]);
    CHECK(bmoe::detail::probe_real_layer(hw, model), "the probe reads and runs this model's layer");

    const int64_t widest = bmoe::PlannerPolicy::defaults().ubatch_max_device;
    CHECK(s_widths.count(1) == 1, "the decode graphs were seen");
    CHECK(s_widths.count(widest / 2) == 1 && s_widths.count(widest) == 1, "the pass-work graphs were seen");
    CHECK(s_widths.size() >= 4, "the prefill graph was seen");
    CHECK(s_telling, "the fixture routes to fewer experts than it holds, or both layouts are one");
    CHECK(s_packed == 0, "every routed matmul strides its indices by the weight's expert count");
    // The same indices, read through the stride: the device still agrees with the host.
    const bmoe::ComputeDevice & d = hw.devices.back();
    CHECK(d.identity_ok == bmoe::Tri::Yes, "the decode-width results agree with the host's");
    CHECK(d.wide_identity_ok == bmoe::Tri::Yes, "the prefill-width results agree with the host's");
    CHECK(d.pass_work_width == (uint32_t) widest, "the pass work was measured");

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed (%d packed)\n", failures, s_packed);
        return 1;
    }
    std::printf("layer_probe: ok (%zu widths)\n", s_widths.size());
    return 0;
}
