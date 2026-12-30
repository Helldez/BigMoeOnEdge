// Prefill on an accelerator, decode on the CPU (bmoe/config.h is the umbrella).
#pragma once

#include <string>

namespace bmoe {

// Prefill on an accelerator, decode on the CPU. Off unless `device` names a ggml device.
//
// Prefill and decode want opposite hardware. A prefill graph is hundreds of tokens wide, so a
// matrix engine (the Hexagon HMX, a GPU) runs it at many times the CPU's rate; a decode graph is
// one token wide, and on unified memory the per-graph boundary cost of an accelerator eats what it
// saves there. So the weights are moved per GRAPH: before a wide prefill graph the layer weights
// are rebound onto the device's own buffer, and afterwards back onto the CPU mapping. The llama.cpp
// scheduler assigns every op to the backend holding its weight, and it re-decides that on every
// graph it builds, so the rebind is all it takes — no llama.cpp change.
//
// The one hazard is graph REUSE: llama.cpp skips rebuilding (and re-scheduling) a graph of the same
// shape as the previous one. The invariant that makes the rebind safe is therefore about widths:
// every graph run on the device is at least `min_tokens` wide and every graph run on the CPU is
// narrower, so two consecutive graphs on different placements never share a shape.
struct PrefillDeviceConfig {
    // ggml device name as the backend registry reports it (e.g. "HTP0" for the Hexagon NPU).
    // Empty = off. A local device only: no front-end registers a remote (RPC) one.
    std::string device;

    // What a device that was found but fails to OPEN its prefill path does to the load. Off, the
    // load fails and says why: a caller who named a device wants to know it is not being used. On,
    // the session falls back to the CPU and runs, which is what a plan that armed the device on
    // its own must ask for - a speed-up the planner chose is never a reason for a model not to load.
    bool best_effort = false;

    // Confirm the device on THIS model before the session keeps it: one prefill of a fixed text
    // computed on the host and on the device, compared row by row. A device that does not pick the
    // host's next token in nearly every row is handed back like one that failed to open
    // (best_effort decides how). The planner's test is one synthetic matmul, which cannot see a
    // fault only the model's own activations trigger: a phone GPU's half-precision prefill turned
    // a model into noise. Whether the device is FASTER is not judged here - at this width cold
    // expert reads dominate - and stays the planner's call. The cost is three short prefills at
    // load; false skips it.
    bool verify = true;
    static constexpr int verify_tokens = 64; // the probe prefill's width, under max_outputs
    // Positions compared, spread across that width. Each is a row of the output head, the model's
    // largest matrix, and from 32 rows up ggml's BLAS backend unpacks a quantized matrix whole into
    // float32 and keeps that scratch, outside every budget (docs/hardware-planning.md). As many rows
    // as stay under that, for the most statistics a narrow product allows.
    static constexpr int verify_rows = 31;
    // Rows whose top token must match the host's. A broken device lands far below it (a fused output
    // left unwritten: 0 of 31; a phone GPU's half-precision prefill: noise); a backend that only rounds
    // differently lands above it, and a higher bar refused a correct NPU at random from load to load
    // (docs/hardware-planning.md).
    static constexpr double verify_min_agree = 0.8; // a double: 0.8f is above 0.8, and eight rows in ten would fail it

    // How many layers of streamed experts the device holds at once (with moe.enabled). Two reads a
    // layer while the one before it computes; one reads each layer at its own routing node, with
    // the device waiting, and costs a layer less of memory. Same result either way.
    int slots = 2;
    static constexpr int slots_min = 1;
    static constexpr int slots_max = 2;

    // Hold the expert slots only while a prefill runs on the device, and give their memory to the
    // expert cache the rest of the time (with moe.enabled). The two are never busy at once: a
    // device prefill reads through the slots and not the cache, a decode through the cache and not
    // the slots. Off, the slots are held for the session and the cache is sized around them. On,
    // the cache keeps its full budget for decode; each prefill evicts as much of it as the slots
    // take and builds them, which is paid in re-reads and in a setup per prompt.
    bool slots_on_demand = false;

    // Narrowest prefill graph sent to the device. A prompt is fed in ubatch-wide pieces; pieces at
    // least this wide run on the device and a shorter tail runs on the CPU. It must exceed every
    // graph width the CPU path uses, which is one token for plain decode — speculation's wider
    // verify batch is excluded by validation for now.
    int min_tokens = 32;

    // Loader threads of the streamed-expert arena (with moe.enabled). Separate from moe.io_threads,
    // which sets the decode's read lanes: a prefill graph has the whole CPU idle while the device
    // computes, and each loader both reads and repacks (a K-quant repack is CPU-heavy), while decode
    // wants few lanes (docs/npu-prefill.md).
    int load_threads = 8;
    static constexpr int load_threads_max = 16;

    // TEST ONLY: sleep this long before the first upload of each layer in the arena. On a tiny
    // model the loaders always beat the graph to the next layer, so a missing barrier would go
    // unnoticed; slowed down, the barrier is the only thing keeping compute behind the loads, and the
    // gate proves it. Never set by a front-end.
    int test_load_delay_us = 0;

    // Read only the experts each device graph routes to, predicted from the previous graph's routing
    // and completed at each routing node (DeviceExpertArena::set_routed); the result is bit for bit
    // the same as reading whole layers, which `false` restores. Only the expert arena of a streamed
    // model reads experts, so elsewhere it has no effect. `routed_full_frac`: a layer routing more
    // than this fraction of its experts gets the next layer read whole.
    bool routed = true;
    float routed_full_frac = 0.85f;

    // Fill the arena from the expert cache where it can: an expert the decode cache holds is copied
    // from RAM instead of read from flash. The arena never admits into the cache and a device graph
    // never evicts from it, so what the cache held before the prompt is what serves it; on a follow-up
    // turn that is most of what the prompt routes to. The bytes are the same either way.
    bool from_cache = true;
    static constexpr float routed_full_frac_min = 0.0f; // exclusive: 0 would read every layer whole
    static constexpr float routed_full_frac_max = 1.0f; // inclusive: 1 never falls back
    // TEST ONLY: in routed mode, skip the reads at the routing node, so the graph computes on whatever
    // the slot held for the experts the prediction missed. The gate uses it to prove it would see that.
    bool test_routed_skip_demand = false;

    static constexpr int min_tokens_floor = 2; // decode is one token wide; this keeps the shapes apart

    // Logit rows a graph may produce, on every run and not only with the device on. llama.cpp
    // reserves compute memory for as many as the ubatch is wide, and a row is the whole vocabulary:
    // 2048 rows of a 248k-token vocabulary were 2 GB of reservation (measured on a 35B-A3B), which
    // starved decode into thrashing. A prompt needs one row; a perplexity pass is fed in pieces this
    // wide instead.
    static constexpr int max_outputs = 128;

    bool enabled() const { return !device.empty(); }
};

} // namespace bmoe
