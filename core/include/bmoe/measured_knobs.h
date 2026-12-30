// What a session measured about this model's lossless knobs on this machine, kept between loads.
//
// The decode thread count and whether reads overlap compute change no output, and which setting
// decodes faster is a property of this machine running this model, not something a rule over
// either can predict: the thread rule from core classes was shipped and withdrawn in a day, and
// overlap measured +5% on one phone and +8-14% on one laptop with nothing in the plan able to say
// where it stops paying. So the first real request of a session measures them, interleaved on the
// user's own answer (RunConfig::trial), and hands the winner back as a value. The front-end keeps it
// against the model file's fingerprint, beside the model's routing; the next plan of the same model
// on the same machine and engine starts from it and measures nothing. See
// docs/measured-planning.md (Step 2).
//
// Pure: no llama.cpp, no I/O, no clock. The text format is a string in and a string out; where it
// is stored is the front-end's decision.
#pragma once

#include "bmoe/config.h"
#include "bmoe/hardware_profile.h"

#include <string>
#include <vector>

namespace bmoe {

struct MeasuredKnobs {
    // The decisions fixed at load (the device tier, the graph width, the shared-memory device, the
    // experts' copy, the draft) keep each side's decode rate, prompt rate and failed opens in the
    // fields below. One table in measured_knobs.cpp (k_load_sides) names them, and every reading,
    // writing, merging and counting of a side walks it: a new decision is its fields here and its rows
    // there. Every other figure is one row of the record's field table there (k_fields), likewise.
    //
    // Whose measurement this is: the machine (hardware_fingerprint) and the engine version
    // (bmoe::version()) it was measured with. The model is the file it is kept under.
    std::string hardware;
    std::string engine;

    // The decode thread count that won, 0 when not measured. `threads_tried` lists every count the
    // trial decoded with, the incumbent first; `threads_gain` is how much faster the winner decoded
    // than the incumbent, or, when the incumbent held, the best candidate's figure (below the margin).
    int threads = 0;
    std::vector<int> threads_tried;
    double threads_gain = 0.0;

    // Overlap: -1 not measured, 0 off, 1 on. `overlap_incumbent` is the setting the trial started
    // from, and `overlap_gain` how much faster the other one decoded than it (below the margin: the
    // incumbent held).
    int overlap = -1;
    int overlap_incumbent = -1;
    double overlap_gain = 0.0;

    int rounds = 0; // timed windows per candidate behind each verdict

    // The device tier, decided across loads rather than inside one: a device expert cache is fixed
    // when a context is created, so the two placements cannot alternate within an answer. The plan
    // prices both and names the faster (the planner's choose_device_tier); the load that serves a side
    // measures its decode rate as it serves, and a plan made after it reads that side at its
    // measurement. Tokens per second, 0 when that side was not measured. A rule could not
    // tell the two apart: a cache holding a tenth of a 355B model's experts on a PCIe 3 link decoded
    // at 1.6 tok/s where the fitter's placement did 3.9, and a cache on a 12 GB card won 17.5 to 9.9.
    double device_cache_tps = 0.0;
    double no_device_cache_tps = 0.0;
    // The same two sides on a load whose caller armed the draft (SpecConfig::uses_driver with spec typed):
    // its rate counts the accepted drafts, so it is compared only with the other side's drafting too. The
    // draft does not rank the sides as the plain decode does: on a 16 GB laptop a 35B model with its own
    // head decoded 33 tok/s from the device's cache and 21 streamed, and without it 13 to 23 and 21.
    double device_cache_draft_tps = 0.0;
    double no_device_cache_draft_tps = 0.0;
    // The same two sides' prompt rate, in tokens per second over the prompts a load served on that side
    // as wide as a device computes one (the request mix's, MeasuredKnobs::mix_*), 0 when that side served
    // none. Every load records the side it ran, timed or not. The decode alone does not rank the sides
    // for a request: on a 16 GB unified-memory laptop a device cache in that memory decoded a 35B model
    // 40% faster than the stream and computed a 1505-token prompt at 255 tok/s against 470, so a plan
    // that read the decode alone doubled a long prompt's first token (the planner's shared_device_cache).
    double device_cache_prompt_tps = 0.0;
    double no_device_cache_prompt_tps = 0.0;
    // The prompt length each was measured at, as spec_prompt_at.
    double device_cache_prompt_at = 0.0;
    double no_device_cache_prompt_at = 0.0;

    // Where a model held in memory runs on a machine whose devices read the host's own memory, decided
    // across loads (the planner's choose_shared_device): the decode rate with every layer on the device
    // and on the cores, in tokens per second, 0 when that side was not measured. Capacity does not
    // decide it, since the model is in the same memory either way, and no probe of a part of the model
    // predicts the whole: on one unified-memory laptop the one-token probe read the cores 60% ahead while
    // the model itself decoded 54 tok/s on the GPU against 40 on the cores.
    double shared_device_tps = 0.0;
    double no_shared_device_tps = 0.0;
    // The same two sides' prompt rate, in prompt tokens per second, as the load that compared their
    // answers timed it: one graph each, as wide as the session computes a prompt (device_answer.h,
    // answer_prompt_widths). 0 where not timed. With both, a plan weighs a request by the rule that load
    // decided by (bmoe/serving_side.h) instead of the probes' one-layer matmul, which a GPU and the
    // cores can rank the other way round at a narrower width.
    double shared_device_prompt_tps = 0.0;
    double no_shared_device_prompt_tps = 0.0;

    // What warming a device expert cache at load cost the last load that warmed one (the planner's
    // choose_cache_warm): the experts filled, the hottest of the model's routing record first, and the
    // seconds the fill took. 0 where no load warmed one. The plan prices the next warm at this rate.
    int warm_experts = 0;
    double warm_s = 0.0;
    // Whether a model held whole drafts with its own MTP block, decided across loads (the planner's
    // choose_spec): the decode rate with the head drafting and without, in tokens per second as a
    // person reads them (accepted tokens over the time spent, the draft's own passes included), 0 when
    // that side was not measured. The
    // draft context is created with the target's, so the two cannot alternate within an answer. Its
    // sign is the machine's: the head paid 18% on a 24 GB card with the model resident and 40% split
    // between a card and the host, and lost on a 16 GB laptop where the model streamed, because a
    // verify widens the experts a step reads.
    double spec_tps = 0.0;
    double no_spec_tps = 0.0;
    // The same with the draft model the front-end paired with this one drafting (spec=drafter), against
    // the same no_spec_tps: a third side of the same decision. On a rented 24 GB card a block-diffusion
    // drafter at a draft of 5 took a 125B model from 66 to 110-114 tok/s on code.
    double drafter_tps = 0.0;
    // The prompt rate with each of those three in force (the head, the draft model, none), over the
    // prompts a load served as wide as a device computes one, 0 when that side served none. Every load
    // records the side it ran, timed or not (record_prompt_rate). A draft computes every prompt again in
    // a context of its own, narrower than the target's, so the decode alone does not rank the sides for a
    // request: on a rented pair of 16 GB cards holding a 35B model whole the head took the decode from 83
    // to 107 tok/s and a 4612-token prompt from 3208 to 1390 tok/s (the planner's choose_spec).
    double spec_prompt_tps = 0.0;
    double drafter_prompt_tps = 0.0;
    double no_spec_prompt_tps = 0.0;
    // The prompt length each of those rates was measured at (the token-weighted mean of the prompts that
    // load served), 0 with the rate: a plan compares two sides' prompt rates only where they were
    // measured on prompts alike in length (prompt_lengths_alike, bmoe/serving_side.h).
    double spec_prompt_at = 0.0;
    double drafter_prompt_at = 0.0;
    double no_spec_prompt_at = 0.0;
    // What each draft's timed load accepted: the share of drafted tokens the model confirmed
    // (mtp_accepted over mtp_drafted) and the width it drafted at, 0 where unmeasured. The plan prices
    // a draft's other widths from it (draft pricing), and arms a measured draft at the width it was
    // measured at.
    double spec_accept = 0.0, drafter_accept = 0.0;
    int spec_draft = 0, drafter_draft = 0;
    // Whether the device expert cache's misses upload from a copy of the experts in the device's own
    // host memory (MoeStreamConfig::expert_host_buffer), decided across loads (the planner's
    // choose_expert_staging): the decode rate with the copy and without it, in tokens per second, 0
    // when that side was not measured. The copy is made at load. The probe that compares the two
    // upload paths is a reading of a shared bus: on a rented card shared with other tenants it named
    // one side on a load and the other on the next, and the copy was worth 66 against 44 tok/s. Once a
    // load has timed both sides, those rates decide and the probe no longer can.
    double staging_tps = 0.0;
    double no_staging_tps = 0.0;
    // The draft model's own pass per verify step, in seconds, as a load that drafted with it measured it,
    // by where it was computed (drafter-on-devices) and at the width it drafted at; 0 where unmeasured.
    // Where a draft model is computed is priced from its pass there (place_draft_file), and its weights
    // over the dense rate are no measure of it on the host: on a rented 16 GB card a 345 MiB block-diffusion
    // drafter took 16-24 ms a token on the CPU, against 1-2 ms on a 24 GB card's device.
    double drafter_pass_device_s = 0.0, drafter_pass_host_s = 0.0;
    int drafter_pass_device_draft = 0, drafter_pass_host_draft = 0;
    // One round with the model's head drafting, in seconds: what the host spent rebuilding the head
    // context's graph in it, and the whole round (verify and draft); 0 where unmeasured. Their ratio is the
    // most that keeping one graph per width can save (SpecConfig::draft_graphs). Measured only on loads
    // that rebuild the graph.
    double head_graph_s = 0.0, head_round_s = 0.0;
    // What a draft's own context took on the device as a load opened it there, in MiB (its KV, its
    // compute and output buffers, read as the device's free memory before and after): the head's in the
    // model, and a draft model's on the device; 0 where unmeasured. The plan charges it in place of its
    // derivation (draft_device_bytes): the head's compute priced off the target's slope came to ~0 at its
    // width on a rented 16 GB card, where llama.cpp reserved 36-62 MiB for it.
    double head_context_mb = 0.0, drafter_context_mb = 0.0;
    // What the device the expert cache is on kept after a context was freed, beyond nothing, in MiB: its
    // free memory before the session's first context and after that context went, -1 where unmeasured.
    // The backend's allocation pool grows with the decodes the first context runs (the device answer
    // check's) and keeps what it took: on a rented 16 GB card ~300 MiB, which a cache sized from the
    // fitter's free memory then left a draft's 17 MiB short of. The plan leaves that much free
    // (RunConfig's device_cache_headroom_mb).
    double device_pool_residue_mb = -1.0;

    // The graph width, decided across loads where a wide graph's compute buffers take device memory
    // the experts would use (the planner's choose_graph_width). A wide graph prefills a long prompt in
    // one pass; a narrow one leaves the experts more of the card. Which wins is a property of this
    // machine AND of how it is used: on two 24 GB cards with one model the narrow graph decoded 37%
    // faster, and the wide one prefilled a 9.5k-token prompt several times faster. So each load times
    // both halves, and the plan weighs them by the requests this machine actually serves.
    // `width_narrow` is the narrow width compared (0: none); the rates are tokens per second, the
    // prefill ones over prompts longer than `width_narrow` only (where the width makes a difference),
    // 0 when that side or that kind of prompt was not seen.
    int width_narrow = 0;
    double wide_decode_tps = 0.0, narrow_decode_tps = 0.0;
    double wide_prefill_tps = 0.0, narrow_prefill_tps = 0.0;
    // What the requests of the last load that measured a side looked like: per request, the tokens
    // decoded and the prompt tokens beyond the narrow width (prefilled after reuse), over `usage_requests`.
    double usage_gen_tokens = 0.0, usage_long_prompt_tokens = 0.0;
    int usage_requests = 0;
    // The width a load ran as decided, not as a side timed: 1 the full width, 0 `width_narrow`, -1 none
    // recorded. The margin a decision asks for guards this one: the other width takes over only when it
    // is faster by the margin, so the same measurements weighed again do not swing the graph from one
    // load to the next (two 16 GB cards, one model: narrow 11% ahead on the decode alone, then
    // 9% on the requests served, back to the full width and 4 GB less device cache).
    int width_held = -1;

    // The graph width a turn was being computed at when a compute backend failed under it, the
    // narrowest of the record's loads; 0 where none has. A backend that loses its device in the middle
    // of a graph (a driver resetting it after a submission ran past its watchdog, as a device lost on
    // some cards with 8192-token passes over a 32k prompt looked like, #775) has said nothing about
    // which node, but the work one graph hands a device grows with its width: so the next plan halves
    // it (the planner's cap_failed_width), and a failure at the narrower width halves it again. A
    // machine whose backend never fails never writes it, and its plans are what they were.
    int device_failed_width = 0;

    // What the decode itself cost here, the coefficient a run's own counters correct
    // (docs/measured-planning.md, "The decode's own cost"). The plan prices decode compute from a
    // probed matmul rate and the cache from a replay of the routing, and neither sees all a token
    // pays: a one-token decode on a phone also pays per-op and thread-synchronisation costs the
    // probe does not. Measured on a 12 GB phone, a small model at Q8_0: predicted 0.037 s/token at a 95%
    // credited hit rate, measured 0.107 at 77-85%, compute alone ~64 ms. So every load times its
    // decode once the cache has settled (the trial's windows, after any knob trial so no switch is in
    // them), and the next plan calibrates its prices by it (the planner's calibrate_decode_cost).
    //
    // `decode_compute_s`: the median window's compute seconds per token, flash waits and cache
    // management excluded (the CSV's compute_ms); 0 when not measured. `decode_threads` is the decode
    // thread count it ran at, `decode_hit` the expert cache's hit rate over the same windows (-1: not
    // seen) at a host cache of `decode_cache_mib`, and `decode_gpu_layers` / `decode_device_cache_mb`
    // the placement it ran under: a figure only answers for a plan of the same configuration. Its layer count
    // is RunConfig::n_gpu_layers as the load ran it, -1 for every layer (a model the plan holds whole on its
    // devices).
    double decode_compute_s = 0.0;
    int decode_threads = 0;
    double decode_hit = -1.0;
    double decode_cache_mib = 0.0;
    int decode_gpu_layers = 0;
    int decode_device_cache_mb = 0;
    // The flash those same steps waited on, two ways, replaced whole with the decode's cost.
    // `decode_read_mibs`: MiB the read lanes delivered per second they spent reading (under overlap, their
    // busy time over the lane count, which can only make the rate read high), and `decode_io_lanes` the
    // lanes it ran (MoeStreamConfig::io_threads); 0 where nothing was read on lanes. The plan's flash price
    // is the storage probe's rate on the model's own file, which a decode reading beside its compute may
    // not reach (planner.cpp, calibrate_storage).
    // `decode_fault_s`: the seconds a step spent per major fault it took, fitted over the same steps
    // (FaultCost); 0 where the platform counts no faults or the steps' faults did not vary. The reads no
    // lane makes: a device expert cache that copies its misses out of the mapping faults them in on the
    // copying thread, and the step's time is where they show.
    double decode_read_mibs = 0.0;
    int decode_io_lanes = 0;
    double decode_fault_s = 0.0;

    // How this machine is used, recorded on every load that answered a request: what a trade between
    // the prompt and the answer is priced by (the planner's fit_prefill_device). A prefill device whose
    // room takes the expert cache away speeds every long prompt and slows every decoded token, and
    // which wins is the requests', not the hardware's: on a 12 GB phone a 1054-token prompt prefilled
    // in 122 s on the cores, where the same phone's NPU prefilled another model 8x faster, and a long
    // answer from a short prompt is the opposite case. Per request, over `mix_requests` of the last
    // load that served any: `mix_gen_tokens` decoded, and `mix_wide_prompt_tokens` prefilled (after
    // reuse) in prompts at least as wide as the narrowest graph a device is handed
    // (PrefillDeviceConfig::min_tokens): the part a device would take, since shorter prompts run on
    // the host either way. `host_prefill_tps` is the host's rate over those prompts where the host ran
    // them, 0 when it ran none.
    int mix_requests = 0;
    double mix_gen_tokens = 0.0, mix_wide_prompt_tokens = 0.0;
    double host_prefill_tps = 0.0;

    // Failed opens of each side of a decision across loads, on this machine and engine (the record's
    // own scope): a served load that could not load that configuration, most likely short of device
    // memory, and opened the plan's other side in its place. Kept between loads, since the next plan
    // would otherwise name the side again and every load would open it, fail, and fall back. A side
    // loses in every plan made on the record once it has failed `unviable_max` times: one failure may
    // be the machine's moment (another program holding the card's memory, a driver's hiccup), so the
    // side is opened once more, with the other still behind it; two are the side. A rate measured for
    // the side clears it, and a new engine version starts a new record. The width's two are for
    // `width_narrow` only, as its rates are.
    static constexpr int unviable_max = 2;
    int device_cache_unviable = 0, no_device_cache_unviable = 0;
    int wide_unviable = 0, narrow_unviable = 0;
    int shared_device_unviable = 0, no_shared_device_unviable = 0;
    int spec_unviable = 0, no_spec_unviable = 0, drafter_unviable = 0;
    // What the device the model failed to open on said it had free when it failed, in MiB, as its
    // backend reports it (0: not known). A device's room is its driver's to give and can grow (another
    // program lets go of it, a setting raises it), so a plan names the device again where it now
    // reports more than that (PlannerPolicy::shared_device_regrowth), the cores still behind it; until then the
    // failure stands and no load pays for a second one.
    uint64_t shared_device_unviable_free_mib = 0;

    // What came of each prefill device a load armed for this model, on this machine and engine, one
    // word per device: `verdict` 1 where the session kept it, -1 where its check on this model refused
    // it, 0 where a load armed it and never said or could not open it - a front-end writes that before
    // the session opens, so a load that never returns leaves it - with `unconfirmed` counting such loads
    // in a row. A plan does not arm a device refused here, nor one that many loads in a row never kept
    // (the planner's survey_prefill): one may be a person closing the app mid-load or another program
    // holding the card's memory for a moment, two in a row are the device. One word per device, so a
    // second device's word never clears the first's: a machine with two that qualify would otherwise
    // arm the refused one again every other load. Measured on a 12 GB phone: an NPU that gives one
    // model wrong results (its top token in 25 of 31 positions) and, with that backend's host buffer
    // on, never returns from that model's first layer. A new engine starts a new record, and tries the
    // device again.
    struct PrefillWord {
        std::string device;
        int verdict = 0;
        int unconfirmed = 0;
    };
    static constexpr int prefill_unconfirmed_max = 2;
    std::vector<PrefillWord> prefill;
    const PrefillWord * prefill_word(const std::string & device) const {
        for (const PrefillWord & w : prefill)
            if (w.device == device) return &w;
        return nullptr;
    }
    // Replaces `device`'s word, or adds one.
    void set_prefill_word(const PrefillWord & w) {
        for (PrefillWord & x : prefill)
            if (x.device == w.device) {
                x = w;
                return;
            }
        prefill.push_back(w);
    }
    bool prefill_refused(const std::string & device) const {
        const PrefillWord * w = device.empty() ? nullptr : prefill_word(device);
        return w && (w->verdict < 0 || (w->verdict == 0 && w->unconfirmed >= prefill_unconfirmed_max));
    }
    // The record a front-end keeps before opening a session that arms `device`: this device's count of
    // loads that armed it and never kept it, one more.
    MeasuredKnobs armed_unconfirmed(const std::string & device) const {
        MeasuredKnobs r;
        r.hardware = hardware;
        r.engine = engine;
        const PrefillWord * w = prefill_word(device);
        r.prefill.push_back({device, 0, (w && w->verdict == 0 ? w->unconfirmed : 0) + 1});
        return r;
    }

    // Whether this model's answers on a device matched the cores', on this machine and engine, one
    // word per device: `verdict` 1 where a load compared them and they matched, -1 where they differed;
    // a device with no word was never compared. The probes a plan reads each compute a part of a model
    // in isolation (a synthetic matmul, one layer's matrices), and a device can pass every one of them
    // and still not compute a given model: on a 16 GB unified-memory laptop one small vision model wrote
    // one repeated character with every layer on the GPU and sane text on the cores, where two other
    // models were correct on the same GPU. So a load whose plan moved the whole model onto a device
    // decodes a short sequence on both before it serves (KnobTrialConfig::answer_device), and the word
    // is kept: a plan does not move this model onto a device that differed here, and does not ask a
    // device that matched to be compared again (the planner's choose_shared_device). A new engine starts
    // a new record, and compares again.
    struct AnswerWord {
        std::string device;
        int verdict = 0;
    };
    std::vector<AnswerWord> device_answers;
    // 1 matched, -1 differed, 0 never compared.
    int device_answer(const std::string & device) const {
        for (const AnswerWord & w : device_answers)
            if (w.device == device) return w.verdict;
        return 0;
    }
    // Replaces `device`'s word, or adds one. A word that says nothing (0) is not kept.
    void set_device_answer(const std::string & device, int verdict) {
        if (device.empty() || verdict == 0) return;
        for (AnswerWord & w : device_answers)
            if (w.device == device) {
                w.verdict = verdict;
                return;
            }
        device_answers.push_back({device, verdict});
    }

    bool empty() const { return verdicts() == 0; }
    // How many measurements this record carries: a front-end keeps a record again when it grows. The
    // requests a width trial has seen count too, so the usage it weighs the two widths by is kept as it
    // grows rather than as the first request left it; so do the requests of the mix.
    int verdicts() const;

    // Keep `pass`, the widest pass of a prompt a device failed under in graphs `graph_width` wide, as
    // device_failed_width where it is the narrowest so far. True where it was one that can be laid to the
    // width: as wide as the narrowest graph a plan chooses (PlannerPolicy::ubatch_min), or as this run's own.
    // A device lost under a prompt of twenty tokens was not lost for their number, and half of twenty would
    // slow every later prompt.
    bool keep_failed_width(int pass, int graph_width);
};

// The hardware facts a stored measurement is valid for, as 16 hex digits: the core count and
// classes, the host's total memory, and each compute device's name and own memory. Facts that do
// not move between loads, never a rate or a free-memory figure: what was measured about the
// machine stays valid when the memory that happened to be free does not.
std::string hardware_fingerprint(const HardwareProfile & hw);

// The records kept for one model, one line per (machine, engine), and back. False with `error` set
// when the text is not this format.
std::string format_measured_knobs(const std::vector<MeasuredKnobs> & records);
bool parse_measured_knobs(const std::string & text, std::vector<MeasuredKnobs> & out, std::string & error);

// Put `rec` in `records`, merged into the one of the same machine and engine: each measurement `rec`
// carries replaces that one, and what it does not carry is kept. A load measures what its plan left
// unmeasured, so the record of the load before holds the rest. The same machine's records from
// another engine are dropped: no plan of this engine reads them.
void keep_measured_knobs(std::vector<MeasuredKnobs> & records, const MeasuredKnobs & rec);

// The decode rate of a load that ran the side `trial` names (KnobTrialConfig::device_tier, width_side,
// shared_device_side, staging_side or spec_side), put where a plan reads it. One decision per load, in that
// order, so a rate never answers two questions measured under one placement. Nothing when `trial`
// names no side. A load that drafted (`drafted`: SpecConfig::enabled) keeps the draft's own side
// (spec_side), or a side that has a rate for drafting loads (device_cache_draft_tps) in that rate, and
// nothing else: its tokens per second count the accepted drafts, so they compare with no side timed
// without them. On a rented 24 GB card an n-gram load recorded
// 151.6 tok/s for the file's mapping against 105.3 for the experts' copy, and every load after turned
// the copy off and decoded 30-40% slower.
void record_side_rate(const KnobTrialConfig & trial,
                      double tokens_per_second,
                      MeasuredKnobs & rec,
                      bool drafted = false);
// A load's prompt rate, over the prompts it served as wide as a device computes one, put under the side
// of each decision `served` names that keeps a prompt rate: `served` names the sides the load ran, in a
// trial's terms, whether or not it timed any (its decode is timed against a switch, a prompt never is).
// `prompt_at` is the prompt length the rate was measured at (the token-weighted mean of those prompts),
// kept beside it where the side keeps one. Nothing for a rate that is not positive.
void record_prompt_rate(const KnobTrialConfig & served, double prompt_tps, double prompt_at, MeasuredKnobs & rec);
// A draft side's acceptance (the share of drafted tokens confirmed) and the width it drafted at, beside
// its rate: what the plan prices that draft's other widths from. Nothing for a side without a draft.
void record_side_accept(const KnobTrialConfig & trial, double accepted_share, int draft, MeasuredKnobs & rec);
// The draft model's pass per verify step on the home it was computed on, at the width it drafted at
// (MeasuredKnobs::drafter_pass_*): kept by any load that drafted with a draft model, since the pass is
// the draft's own whatever side the load times. Nothing for a pass that is not positive.
void record_drafter_pass(bool on_devices, int draft, double seconds, MeasuredKnobs & rec);
// The head's round as a load that rebuilds its graph measured it (MeasuredKnobs::head_graph_s, head_round_s).
// Nothing unless both are positive and the rebuild fits in the round.
void record_head_round(double graph_s, double round_s, MeasuredKnobs & rec);
// What `rec` measured the draft model's pass at on that home and width, 0 where it did not.
double drafter_pass(const MeasuredKnobs & rec, bool on_devices, int draft);
// The same side, one more failed open on its count (MeasuredKnobs::*_unviable).
void record_side_unviable(const KnobTrialConfig & trial, MeasuredKnobs & rec);
// The failed-open count of the side `trial` names, null when it names none.
int * unviable_count(const KnobTrialConfig & trial, MeasuredKnobs & rec);
// Whether `trial` names a side of a decision across loads: the load serves that side and times it.
bool names_side(const KnobTrialConfig & trial);

// The record of this machine and engine, or null.
const MeasuredKnobs * find_measured_knobs(const std::vector<MeasuredKnobs> & records,
                                          const std::string & hardware,
                                          const std::string & engine);

} // namespace bmoe
