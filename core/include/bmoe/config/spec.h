// Speculative decoding: where a step's draft comes from and how wide it is (bmoe/config.h is the
// umbrella).
#pragma once

#include <string>

namespace bmoe {

// Where the draft tokens of a speculative step come from. The verify half of the loop is identical
// for every source; only the producer differs, and with it what a draft costs.
enum class DraftSource {
    none,    // no speculation: one token per decode
    mtp,     // the model's own trained multi-token-prediction head (needs the nextn block)
    ngram,   // prompt-lookup over prompt + generated tokens (needs nothing from the model)
    drafter, // a draft model trained for this one, in a file of its own (SpecConfig::drafter_file)
};

// Self-speculative decoding: draft draft_max continuation tokens, then verify all of them in ONE
// decode and accept the longest prefix that agrees with what the target would have produced: its
// argmax, or under a sampling chain a draw from that chain, one per emitted token. Nothing is
// approximated and no weight is skipped, so this is a latency optimisation, not a quality trade.
//
// It is NOT byte-identical the way overlap and prefetch are, and must not be used in a byte-identity
// gate. Verification evaluates 1 + draft_max positions in one batch, and a batched matmul is not
// bit-identical to that many single-token ones; on a near-tie the argmax can flip (docs/mtp.md has
// the measurement). The caveat is a property of the batched verify, so it applies to every draft
// source.
//
// Why it can win, and why it can lose. Verifying N positions in one decode reads the dense weights
// and each routed expert ONCE for N tokens instead of N times, which is the whole prize: on a
// DRAM-bandwidth-bound host it amortises the measured bottleneck directly, and on a flash-streamed
// device it amortises latency-to-ready. The counterweight is that the N verify positions route
// INDEPENDENTLY, so a layer's read set widens toward N*k experts instead of k. Measured at draft 3
// on the host, that widening is 97.1% of the extra bytes a speculated run streams — it is what the
// choice of source cannot change. Default off until the A/B says otherwise on the target device.
struct SpecConfig {
    DraftSource source = DraftSource::none;

    // MTP only. A GGUF holding the model's trained MTP head on its own, for a model file that ships
    // without it: llama.cpp's converter writes one (convert_hf_to_gguf.py --mtp). Empty uses the head
    // inside the model file. The head is opened as a model of its own and drafts in a context that
    // reads the target's hidden states, as llama.cpp's own speculative driver loads a draft head.
    std::string mtp_head;
    // MTP only, with a head file: the head's weights on the devices the target's layers are on
    // (true) or on the host (false). The planner sets it where a device computes this model's
    // experts faster than the host by the margin - the head's block is one more expert block - and
    // the head fits in the bytes the capacity fitter gave the experts, which it takes from the
    // device expert cache; the target's own placement is untouched. Drafting on slow host cores can
    // cost more than the head saves (docs/mtp.md).
    bool mtp_head_on_devices = false;

    // Drafter only. A GGUF holding a draft model trained for this one: a small network that reads the
    // target's hidden states and proposes the next tokens (a block-diffusion drafter proposes a whole
    // block in one pass). What kind of drafter it is - and so which graph drafts and how it is driven -
    // is read from the file's header by llama.cpp's speculative driver; nothing here names one. A file
    // that turns out to hold an MTP head is driven as one, the same as {mtp-head}.
    std::string drafter_file;
    // Drafter only: the drafter's weights on the devices the target's layers are on (true) or on the
    // host (false). The same decision as mtp_head_on_devices, taken by the same planner rule.
    bool drafter_on_devices = false;

    // MTP head file or drafter, on the devices: the one device that computes the draft, by its
    // backend name. Empty leaves it to llama.cpp, which spreads it over the devices the target uses by
    // their free memory. The planner names the device that computes dense weights fastest where there
    // are several, since a draft runs every verify step and a slower card or a split costs each one.
    std::string draft_device;

    // Tokens drafted per verify batch. The verify decode is 1 + draft_max positions wide, so this
    // sets both the ceiling on tokens-per-decode and the width of the read-set widening above.
    // Past the source's acceptance horizon the extra drafts are rejected and paid for anyway, which
    // is why the useful range is small; 3 is upstream's default for a single trained head.
    int draft_max = 3;
    // The narrowest ubatch a draft context is reserved at: it computes 1 + draft_max positions
    // at decode, a prompt chunk in pieces this wide at prefill (Session::open, and the placement
    // probe that fits it beside the target).
    static constexpr int draft_context_ubatch = 32;
    // MTP only. The head's context keeps one compute graph per catch-up width, instead of one graph that
    // is rebuilt on the host every round as the number of accepted tokens changes. Same tokens; it saves
    // the rebuild and holds a small graph more per width. Nothing under a device expert cache of the
    // context's own or several devices in a pipeline: llama.cpp keeps the one graph there.
    // The planner sets it where the rebuild, measured here, is a share of a round worth saving.
    bool draft_graphs = false;

    // MTP and drafter. Confidence floor for continuing to draft, as the head's own probability for the
    // token it is proposing. At 0 the head is asked for draft_max tokens unconditionally, however
    // unsure it is; above 0 it stops as soon as its best candidate falls below this, making the
    // draft width adaptive per step at no cost.
    //
    // This is the cheap half of expert-cost-aware drafting, and on a streamed device it pays twice:
    // a draft not made is a pass through the MTP block (with its own MoE FFN) that does not happen,
    // AND one fewer position in the verify batch, so one fewer independent routing widening the
    // layer's read set. A rejected draft costs both of those and buys nothing.
    //
    // 0 by default — it is the width the host measurement was taken at, and the useful value is a
    // property of the device's balance between drafting cost and acceptance, so it is a knob to
    // measure rather than a constant to guess.
    float draft_p_min = 0.0f;

    // N-gram only. Shortest suffix match that is allowed to draft. This is the whole economics of
    // the n-gram source: below it the step drafts NOTHING and costs exactly a plain decode, so the
    // floor of the feature is the baseline rather than a loss. Raising it buys precision (fewer,
    // better drafts) at the cost of coverage. 3 because free prose rarely repeats a trigram, which
    // is what keeps prose runs on the floor while copy-heavy segments still match.
    int ngram_min_match = 3;

    // N-gram only. Longest suffix considered when looking for a match. A cap, not a target: it
    // bounds the per-step scan (O(corpus * ngram_max_match)) and stops a long verbatim quote from
    // making every step scan its full length for no additional selectivity.
    int ngram_max_match = 12;

    static constexpr int draft_max_limit = 8;
    static constexpr int ngram_match_limit = 64;
    static constexpr float draft_p_min_max = 1.0f; // a probability: only drafts the head is sure of

    bool enabled() const { return source != DraftSource::none; }
    // As a run reports it (RunInfo::spec, the CLI's summary lines): the choice's own value.
    const char * source_name() const {
        switch (source) {
        case DraftSource::mtp:
            return "mtp";
        case DraftSource::ngram:
            return "ngram";
        case DraftSource::drafter:
            return "drafter";
        case DraftSource::none:
            break;
        }
        return "off";
    }
    bool is_mtp() const { return source == DraftSource::mtp; }
    bool is_ngram() const { return source == DraftSource::ngram; }
    bool is_drafter() const { return source == DraftSource::drafter; }
    // The draft is produced by weights, in a context of its own that llama.cpp's speculative driver
    // runs beside the target: the model's head or a drafter. The n-gram source needs neither.
    bool uses_driver() const { return is_mtp() || is_drafter(); }
    // The file the draft weights are loaded from when they are not the model file's own: the head
    // file or the drafter. Empty for a head inside the model, and for a source that has no weights.
    const std::string & draft_file() const { return is_drafter() ? drafter_file : mtp_head; }
    bool has_draft_file() const { return uses_driver() && !draft_file().empty(); }
    bool draft_file_on_devices() const { return is_drafter() ? drafter_on_devices : mtp_head_on_devices; }
    // The model's own head, read from the model file: the one draft source the streamer serves.
    bool head_in_model() const { return is_mtp() && mtp_head.empty(); }
};

} // namespace bmoe
