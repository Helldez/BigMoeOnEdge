// The knobs a load measures on its first real request, and the sides of the decisions taken across
// loads that it times (bmoe/config.h is the umbrella).
#pragma once

#include <string>
#include <vector>

namespace bmoe {

// Lossless knobs measured on the first real request (docs/measured-planning.md, Step 2). Empty by
// default, and then nothing is measured: the plan arms it when the front-end keeps the result
// (bmoe/measured_knobs.h), or a person does by hand. Once the cache's hit rate has settled, decode
// windows alternate between the incumbent and each candidate, A B A B, every window decoding the
// user's own answer; a candidate replaces the incumbent only if it decodes faster by the planner's
// device margin in the median of its rounds. The winner stays for the rest of the session and is
// returned (Session::measured_knobs). Changes no output: every knob here is lossless.
struct KnobTrialConfig {
    // Decode thread counts tried against n_threads, at most threads_max_candidates. Switched live
    // (llama_set_n_threads); prefill keeps n_threads_batch.
    std::vector<int> threads;
    // Also try the other setting of moe.overlap. Switched live between two decodes, by giving the
    // streamer's first read lane a worker of its own or taking it back; needs streaming, the
    // expert-ready hook, and no layer on a device (overlap changes how a context offloads, which is
    // fixed when it is created).
    bool overlap = false;
    // Tokens per timed window. Small values are for tests: a window of a token or two times the
    // noise of one token.
    int window_tokens = 8;
    // The device tier's side this load measures, decided across loads (MeasuredKnobs::device_cache_tps):
    // 1 times the decode with a device expert cache armed, 0 without one, -1 times neither. Nothing
    // switches: the load runs the side the plan gave it, and its decode rate is measured once the
    // knobs above have their verdicts, so their switches are not in its windows.
    int device_tier = -1;
    // The graph width's side this load measures, decided across loads (MeasuredKnobs::width_narrow):
    // 1 the plan's own width, 0 the narrower `width_narrow`; -1 neither. The load times its decode as
    // above, and its prefill over the prompts longer than `width_narrow`, the only ones the width
    // changes, with the requests it served, which the plan weighs the two sides by.
    int width_side = -1;
    int width_narrow = 0;
    // Where a resident model runs on a machine whose devices read the host's own memory, decided across
    // loads (MeasuredKnobs::shared_device_tps): 1 times the decode with every layer on the device the
    // plan named (device_split), 0 with every layer on the cores; -1 neither. Which engine decodes the
    // model is fixed when it is loaded, so a side is timed by a load that serves it.
    int shared_device_side = -1;
    // Whether the model drafts, and with which draft, decided across loads (MeasuredKnobs::spec_tps,
    // drafter_tps, no_spec_tps): spec_side_head times the decode with the model's own head drafting
    // (spec=mtp), spec_side_drafter with the draft model paired with it (spec=drafter), 0 without a
    // draft; -1 none. The draft context is created with the target's, so a side is timed by a load
    // that serves it.
    int spec_side = -1;
    static constexpr int spec_side_head = 1;
    static constexpr int spec_side_drafter = 2;
    // Whether the device expert cache's misses upload from a copy of the experts in the device's own
    // host memory (MoeStreamConfig::expert_host_buffer), decided across loads
    // (MeasuredKnobs::staging_tps): 1 times the decode with the copy, 0 without it; -1 neither. The
    // copy is made at load, so a side is timed by a load that serves it.
    int staging_side = -1;
    // The device whose answers for this model the load compares with the cores' before it serves
    // (ggml's name for it, the key the verdict is kept under: MeasuredKnobs::device_answers); empty,
    // nothing is compared. A plan that moves a whole model onto a device by its own choice asks for
    // it, because the probes that let the device through each compute a part of a model in isolation
    // and none of them is this model's output: on a 16 GB unified-memory laptop one small vision model
    // wrote one repeated character with every layer on the GPU and sane text on the cores, where two
    // other models were correct on the same GPU and every probe passed for all three. The load decodes
    // a short fixed sequence on the placement as opened and on a host-only instance of the same file,
    // and a placement that does not pick the cores' next token is not served from: the session reopens
    // on the cores (engine/device_answer.h). Not a timed side: it measures no rate and switches nothing.
    std::string answer_device;
    // Which side then serves, decided by that same load on this model: the comparison decodes the
    // model on the device and on the cores anyway, so it times both (a token decoded alone, and a
    // graph as wide as a prompt) and the session keeps the side a request is shorter on, reopening on
    // the cores where they are faster by the trial's margin. This is the prompt tokens a request
    // brings per decoded token, the weight of the wide timing against the narrow one; below 0 nothing
    // is weighed and a device whose answers match keeps the model, as before. A plan asks for it where
    // no load has measured both sides on this machine: the probes of a part of a model that let the
    // device through do not say which side decodes the model faster (MeasuredKnobs::shared_device_tps
    // has the measurements), and the model itself does, at the first load.
    float answer_prompt_per_token = -1.0f;
    static constexpr float answer_prompt_per_token_max = 1e6f;
    // TEST ONLY: the comparison sees the device's rows shifted by one token, so a gate reaches the
    // refusal on a device that computes correctly. Never set by a front-end.
    bool test_answer_differs = false;

    bool enabled() const {
        return !threads.empty() || overlap || device_tier >= 0 || width_side >= 0 || shared_device_side >= 0 ||
               spec_side >= 0 || staging_side >= 0;
    }

    static constexpr int threads_max_candidates = 2;
    static constexpr int window_tokens_max = 256;
};

} // namespace bmoe
