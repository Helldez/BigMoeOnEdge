// probe_bandwidth (core/src/plan/bandwidth_probe.cpp) on every expert format ggml cannot encode
// without importance weights. The probe quantizes synthetic bytes into the model's own expert
// type; for those formats ggml asserts on a missing imatrix, and `--auto` died on a UD-IQ2 model
// before it loaded anything (#321). Which formats they are is asked of ggml, so a format that
// joins the list is covered without this file changing. Host only: devices are not the question.
#include "bmoe/hardware_profile.h"
#include "bmoe/model_profile.h"
#include "bmoe/probe.h"

#include "ggml.h"

#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(cond, what)                                                                                              \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what);                                        \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

int main() {
    bmoe::register_backends();
    bmoe::HardwareProfile base = bmoe::probe_hardware(nullptr);
    std::vector<bmoe::ComputeDevice> host;
    for (const bmoe::ComputeDevice & d : base.devices)
        if (d.is_cpu) host.push_back(d);
    CHECK(!host.empty(), "the host is listed");
    base.devices = host;

    int n = 0;
    for (int t = 0; t < GGML_TYPE_COUNT; ++t) {
        const ggml_type type = (ggml_type) t;
        if (ggml_blck_size(type) <= 0 || !ggml_quantize_requires_imatrix(type)) continue;
        ++n;
        bmoe::HardwareProfile hw = base;
        bmoe::ModelProfile model;
        model.expert_type_id = t;
        model.expert_type_ids = {t};
        bmoe::probe_bandwidth(hw, model); // aborted here before the fix
        CHECK(hw.host_bandwidth_gibs > 0.0, ggml_type_name(type));
    }

    // The expert matmul is asked twice, on a plain weight and on a view of a larger one, as a device
    // expert cache binds its slots. The host runs both, whatever the format.
    for (int t = 0; t < GGML_TYPE_COUNT; ++t) {
        const ggml_type type = (ggml_type) t;
        if (!ggml_is_quantized(type) || ggml_needs_scale(type)) continue;
        bmoe::HardwareProfile hw = base;
        bmoe::ModelProfile model;
        model.n_expert = 8;
        model.n_expert_used = 2;
        model.expert_type_id = t;
        model.expert_type_ids = {t};
        bmoe::probe_device_support(hw, model);
        CHECK(hw.devices.front().runs_expert_view != bmoe::Tri::Unknown, ggml_type_name(type));
        CHECK(hw.devices.front().runs_expert_view == hw.devices.front().runs_expert_op, ggml_type_name(type));
    }
    CHECK(n > 0, "ggml names at least one format that needs importance weights");

    // Every format whose scale lives outside its blocks (FP8, NVFP4: ggml_needs_scale). ggml aborts
    // on a matmul of one without its scale, and the probes built theirs without one: `--auto` on
    // such a model died in the bandwidth probe and the device support question before it loaded.
    int n_scaled = 0;
    for (int t = 0; t < GGML_TYPE_COUNT; ++t) {
        const ggml_type type = (ggml_type) t;
        if (ggml_blck_size(type) <= 0 || !ggml_needs_scale(type)) continue;
        ++n_scaled;
        bmoe::HardwareProfile hw = base;
        bmoe::ModelProfile model;
        model.n_expert = 8;
        model.n_expert_used = 2;
        model.expert_type_id = t;
        model.expert_type_ids = {t};
        bmoe::probe_device_support(hw, model); // aborted here before the fix
        bmoe::probe_bandwidth(hw, model);      // and here
        CHECK(hw.host_bandwidth_gibs > 0.0, ggml_type_name(type));
    }
    CHECK(n_scaled > 0, "ggml names at least one format that needs a weight scale");

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("bandwidth_probe: ok (%d format(s) that need importance weights, %d that need a weight scale)\n", n,
                n_scaled);
    return 0;
}
