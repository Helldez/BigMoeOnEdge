// A LoRA adapter over streamed experts: the adapter's deltas are added beside each multiplication, so
// what the streamer serves is still the base weight, and the answer must be the resident run's to the
// byte, on every expert layout the fixtures have (scripts/make-tiny-lora.py puts a delta on each
// expert tensor).
//
//   bmoe_lora_session_test <tiny-moe.gguf> <its adapter.gguf> [<another model's adapter.gguf>]
#include "bmoe/probe.h"
#include "bmoe/session.h"

#include <cstdio>
#include <memory>
#include <string>

namespace {
int failures = 0;

void check(bool ok, const std::string & name, const std::string & detail = {}) {
    std::printf("[%s] %s%s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    if (!ok) ++failures;
}

bmoe::SessionConfig config(const std::string & model, const std::string & adapter, float scale = 1.0f) {
    bmoe::SessionConfig cfg;
    cfg.model_path = model;
    cfg.lora.file = adapter;
    cfg.lora.scale = scale;
    cfg.n_threads = 2;
    cfg.n_ctx = 256;
    cfg.n_batch = 128;
    cfg.n_ubatch = 64;
    cfg.device_use = bmoe::DeviceUse::CpuOnly;
    return cfg;
}

bmoe::SessionConfig streamed(bmoe::SessionConfig cfg, int cache_mb) {
    cfg.moe.enabled = true;
    cfg.moe.cache_mb = cache_mb;
    cfg.moe.force_cache = cache_mb > 0;
    cfg.moe.io_threads = 2;
    return cfg;
}

// The answer of one greedy run, or "" with the failure counted.
std::string answer(const bmoe::SessionConfig & cfg, const std::string & name) {
    std::string err;
    std::unique_ptr<bmoe::Session> s = bmoe::Session::open(cfg, err);
    if (!s) {
        check(false, name, "did not open: " + err);
        return {};
    }
    bmoe::GenerateRequest req;
    req.prompt = "The quick brown fox";
    req.n_predict = 24;
    const bmoe::RunResult r = s->generate(req);
    check((bool) r && !r.generated_text.empty(), name + " answers", r.error);
    return r.generated_text;
}
} // namespace

int main(int argc, char ** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <tiny-moe.gguf> <adapter.gguf> [<another model's adapter.gguf>]\n", argv[0]);
        return 2;
    }
    const std::string model = argv[1], adapter = argv[2];

    const std::string base = answer(config(model, ""), "the model alone");
    const std::string adapted = answer(config(model, adapter), "the model with its adapter, held");
    check(base != adapted, "the adapter changes the answer");
    check(answer(config(model, adapter, 0.0f), "strength 0") == base, "strength 0 is the model alone");

    const bmoe::SessionConfig with = config(model, adapter);
    check(answer(streamed(with, 0), "streamed, cache off") == adapted, "streamed, cache off == held");
    check(answer(streamed(with, 2), "streamed, small cache") == adapted, "streamed, small cache == held");
    bmoe::SessionConfig dense = streamed(with, 0);
    dense.moe.dense_weights = bmoe::DenseWeightsMode::Anonymous;
    check(answer(dense, "streamed, dense weights rebound") == adapted, "streamed, dense weights rebound == held");
    if (bmoe::expert_ready_hook_available()) {
        bmoe::SessionConfig overlap = streamed(with, 2);
        overlap.moe.overlap = true;
        check(answer(overlap, "streamed under overlap") == adapted, "streamed under overlap == held");
    }

    check(bmoe::probe_lora_fits(model.c_str(), adapter.c_str()), "the adapter fits its model by the files alone");
    check(!bmoe::probe_lora_fits(model.c_str(), model.c_str()), "a model is no adapter");
    if (argc > 3) {
        const std::string other = argv[3];
        std::string err;
        check(!bmoe::probe_lora_fits(model.c_str(), other.c_str()), "another model's adapter does not fit");
        check(!bmoe::Session::open(config(model, other), err) && err.find(other) != std::string::npos,
              "another model's adapter is refused at load, by name", err);
    }
    return failures == 0 ? 0 : 1;
}
