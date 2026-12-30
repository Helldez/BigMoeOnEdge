// The streaming, cache and memory rows of the parameter table (params.cpp builds it).

#include "params_rows.h"

#include <cstdlib>
#include <limits>

namespace bmoe::param_rows {

// ── streaming ──────────────────────────────────────────────────────────────────────────────────────
void streaming_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row(
            "moe-stream", "Expert streaming", G::Streaming, L::Basic,
            "Read only the experts each token needs from storage. Off runs plain llama.cpp on mmap, as a baseline.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--moe-stream", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.enabled; });
        d.details = "On, only the experts each token needs are read from storage, and recent ones stay in RAM. Turn it "
                    "off only for a model that fits in RAM with room to spare.";
        guide(d, "Runs models larger than your memory.", "Faster only when the whole model fits in memory.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("device-cache-mb", "Device expert cache", G::Cache, L::Experimental,
                "Keep experts in a device's own memory, up to this many MiB, and compute them there. 0 is off.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_mb; });
        d.details = "Needs the layers on that device and their experts kept on the host. With several cards "
                    "this is the total, shared among them by the layers each holds.";
        guide(d, "Fewer uploads and faster answers, until the card is full.",
              "Leaves the card's memory for other uses.",
              {"0", "1024", "2048", "4096", "8192", "12288", "16384", "24576"});
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("device-cache-headroom-mb", "Device cache headroom", G::Cache, L::Experimental,
                "MiB a device expert cache leaves free on its device for the backend's own use. Set by the plan.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        special(d, "0", "nothing beyond the accounted buffers");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_headroom_mb; });
        guide(d, "Less risk that the card runs out of memory.", "More room for the cache.",
              {"0", "256", "512", "1024", "2048"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("expert-host-buffer", "Experts in a device's host memory", G::Cache, L::Experimental,
                          "Keep a copy of the experts in this device's host memory so cache misses upload faster. "
                          "Takes their size in RAM again. Empty is off.");
        d.type = ParamType::Text;
        d.value_hint = "DEVICE";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.moe.expert_host_buffer; });
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "device-cache-cpu-share", "Device cache misses on the CPU", G::Cache, L::Experimental,
            "Share of a full device cache's misses the CPU computes instead of uploading them. 0 uploads every miss.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, MoeStreamConfig::device_cache_cpu_share_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.moe.device_cache_cpu_share; });
        d.details = "Experimental. Below 1 the cache keeps learning which experts are hot.";
        guide(d, "The processor does more, which helps on a slow link to the card.",
              "The card does more, after more uploads.", {"0", "0.25", "0.5", "0.75", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-fill-lanes", "Device cache fill lanes", G::Cache, L::Experimental,
                          "On shared memory, read device cache misses straight from the model file on this many lanes. "
                          "0 copies them.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::io_threads_max, "lanes");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_fill_lanes; });
        d.details = "Experimental. For a machine whose graphics share the main memory.";
        guide(d, "More reads at once, if the storage keeps up.", "0 copies the experts from memory instead.",
              {"0", "1", "2", "4", "8"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-fill-delay-us", "Device cache fill delay", G::Diagnostics, L::Debug,
                          "Tests only. Delays each background cache fill by this many microseconds to expose a read "
                          "before it lands. 0 is off.");
        d.value_hint = "US";
        bounds(d, 0, MoeStreamConfig::device_cache_fill_delay_us_max, "us");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_fill_delay_us; });
        guide(d, "Exposes a read that comes too early.", "0 adds no delay.", {"0", "100", "1000", "10000"});
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "device-cache-lend", "Device cache lent to prompts", G::Cache, L::Experimental,
            "Lend the device expert cache's memory to long prompts. It empties before each prompt and refills after.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--device-cache-lend", "true"}, {"--no-device-cache-lend", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.device_cache_lend; });
        d.details = "Experimental. Needs a device cache and no misses computed on the CPU.";
        guide(d, "Long prompts get more memory. The answer starts with an empty cache.",
              "The cache stays warm between messages.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-warm", "Device cache warmed at load", G::Cache, L::Experimental,
                          "Fill the device expert cache at load with the experts this model used most before. Needs "
                          "the routing record.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--device-cache-warm", "true"}, {"--no-device-cache-warm", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.device_cache_warm; });
        d.details = "Experimental. The plan sets it where a short session would otherwise pay those first uploads.";
        guide(d, "The first answer is faster, the load longer.", "The load is shorter, the first answer slower.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-cache-read-ahead", "Device cache read-ahead", G::Cache, L::Experimental,
                          "With a device expert cache, fetch this many predicted experts per token for the next layer "
                          "early. 0 is off.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::device_cache_read_ahead_max, "experts");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.device_cache_read_ahead; });
        d.details = "Experimental. Works only where the host writes the cache in place.";
        guide(d, "Fewer waits when the guesses are right, wasted reads when they are not.", "No wasted reads.",
              {"0", "2", "4", "8", "16"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("io-threads", "Read lanes", G::Streaming, L::Advanced,
                          "Parallel reads of experts from storage. 1 reads one at a time.");
        d.value_hint = "N";
        bounds(d, 1, MoeStreamConfig::io_threads_max, "lanes");
        typical(d, usual::io_threads_lo, usual::io_threads_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.io_threads; });
        d.details = "The plan measures the storage and picks the fastest count.";
        guide(d, "Faster on quick storage.", "Better on slow storage, which parallel reads can slow down.",
              {"1", "2", "3", "4", "6", "8"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("o-direct", "Direct I/O", G::Streaming, L::Advanced,
                          "Read experts past the system's file cache, so the same bytes are not held twice.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-odirect", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.o_direct; });
        d.details = "The plan checks that it reads correctly on this storage.";
        guide(d, "Uses less memory.", "Can help if the storage reads badly without the system's cache.");
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "overlap", "Overlap I/O", G::Streaming, L::Advanced,
            "Read the next experts while the current ones compute. Same answer. Needs this build's llama.cpp hook.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--overlap", "true"}, {"--no-overlap", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.overlap; });
        d.details = "Often faster. The plan keeps it only where it measures faster, and turns it off where a device "
                    "holds layers without an expert cache.";
        guide(d, "Less waiting for storage.", "Use this if answers got slower with it on.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("io-two-wave", "Start reads in two waves", G::Streaming, L::Experimental,
                "Start a layer's first reads before the rest, so reading begins sooner. Needs overlap and the cache.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--io-two-wave", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.io_two_wave; });
        guide(d, "Reading starts sooner.", "All of a layer's reads start together.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-overlap", "Measure overlap", G::Streaming, L::Experimental,
                          trial_help("Time the other overlap setting on the first answer and keep the faster. Needs "
                                     "every layer on the host."));
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--trial-overlap", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.trial.overlap; });
        guide(d, "The first answer also measures which way is faster.", "Nothing is measured.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-device-cache", "Measure the device tier", G::Cache, L::Experimental,
                trial_help("Time decode with (1) or without (0) a device expert cache, to compare loads. -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.device_tier; });
        guide(d, "1 times the cache, 0 times running without it.", "-1 measures nothing.", {"-1", "0", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-shared-device", "Measure the shared-memory device", G::Memory, L::Experimental,
                trial_help(
                    "On shared memory, time decode on the device (1) or the cores (0), to compare loads. -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.shared_device_side; });
        guide(d, "1 times the graphics side, 0 the processor.", "-1 measures nothing.", {"-1", "0", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "trial-spec", "Measure the draft", G::Speculation, L::Experimental,
            trial_help(
                "Time decode with the MTP head (1) or a draft model (2), plus no-draft windows; 0 without. -1 off."));
        d.value_hint = "N";
        bounds(d, -1, KnobTrialConfig::spec_side_drafter, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.spec_side; });
        guide(d, "1 times the model's own head, 2 the draft model, 0 neither.", "-1 measures nothing.",
              {"-1", "0", "1", "2"});
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-expert-host-buffer", "Measure the experts' copy", G::Cache, L::Experimental,
                trial_help("Time decode with (1) or without (0) the experts' host copy, to compare loads. -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.staging_side; });
        guide(d, "1 times the copy, 0 times running without it.", "-1 measures nothing.", {"-1", "0", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-device-answer", "Check the device's answers", G::Memory, L::Experimental,
                          "Before serving, compare device NAME's tokens with the cores' and reopen on the cores if "
                          "they differ. Set by the plan.");
        d.type = ParamType::Text;
        d.value_hint = "NAME";
        d.device_choices = DeviceChoices::One;
        d.device_none_label = "No check";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.trial.answer_device; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-answer-mix", "Keep the faster side of the check", G::Memory, L::Experimental,
                          "With the device check, time both sides and serve from the faster. F is prompt tokens per "
                          "answer token. Set by the plan.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, -1.0, KnobTrialConfig::answer_prompt_per_token_max);
        special(d, "-1", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.trial.answer_prompt_per_token; });
        guide(d, "Long prompts count more in the choice.", "Long answers count more. -1 is off.",
              {"-1", "0.5", "1", "4", "16"});
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("trial-width", "Measure the graph width", G::Prefill, L::Experimental,
                trial_help(
                    "Time decode and long prompts at the plan's width (1) or at --trial-width-narrow (0). -1 is off."));
        d.value_hint = "N";
        bounds(d, -1, 1, "side");
        special(d, "-1", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.width_side; });
        guide(d, "1 times the plan's width, 0 the narrower one.", "-1 measures nothing.", {"-1", "0", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-width-narrow", "Narrow graph width compared", G::Prefill, L::Experimental,
                          "The narrower width, in tokens, that --trial-width compares. Set alone, it only records "
                          "requests. 0 is none. Set by the plan.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        special(d, "0", "none");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.width_narrow; });
        guide(d, "Closer to the plan's width.", "A narrower pass to compare. 0 compares nothing.",
              {"0", "128", "256", "512", "1024"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("release-mmap", "Unmap the file after load", G::Streaming, L::Advanced,
                          "Unmap the model file once nothing reads it after load. Needs dense weights anon or pinned.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--release-mmap", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.release_mmap; });
        d.details = "Turn it on for Windows, where the open mapping slows parallel reads.";
        guide(d, "Parallel reads are faster on Windows.", "Needed when part of the model is still read from the file.");
        t.push_back(d);
    }
}

// ── cache ──────────────────────────────────────────────────────────────────────────────────────────
void cache_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row("cache-mb", "Expert cache", G::Cache, L::Basic,
                          "RAM that keeps experts once read, in MiB. auto sizes it from free RAM at load. 0 is off.");
        d.value_hint = "N|auto";
        d.accepts_auto = true;
        at_least(d, 0, "MiB");
        typical(d, MoeStreamConfig::cache_min_mb, usual::cache_hi_mb);
        special(d, "0", "off");
        d.get = [](const RunConfig & c) {
            return c.moe.cache_auto ? std::string("auto") : std::to_string(c.moe.cache_mb);
        };
        // One value, two fields: a budget and auto-sizing are the two ways to say how big the cache
        // is, so setting either clears the other and the last one given wins.
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            if (s == "auto") {
                c.moe.cache_auto = true;
                c.moe.cache_mb = 0;
                return true;
            }
            long long v = 0;
            if (!parse_int(s, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), v, err)) {
                err = "expects a size in MiB or auto, got '" + s + "'";
                return false;
            }
            c.moe.cache_auto = false;
            c.moe.cache_mb = (int) v;
            return true;
        };
        d.details = "Larger means fewer reads and faster tokens, up to the size of all the experts. Below " +
                    std::to_string(MoeStreamConfig::cache_min_mb) +
                    " MiB it holds less than one token needs and only churns.";
        guide(d, "Faster answers, less memory for other apps.", "More memory for other apps, more reads from storage.",
              {"0", "1536", "2048", "3072", "4096", "6144", "8192", "12288", "16384", "24576", "32768", "49152",
               "65536"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-floor-mb", "Cache: RAM to leave", G::Cache, L::Advanced,
                          "With the cache on auto, the RAM in MiB to leave free for the rest of the system.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        typical(d, usual::cache_floor_lo_mb, usual::cache_floor_hi_mb);
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.cache_floor_mb; });
        guide(d, "Other apps stay responsive, answers may slow down.",
              "More memory for the model. Other apps may be closed.", {"1024", "1536", "2048", "3072", "4096", "8192"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-ceil-mb", "Cache: ceiling", G::Cache, L::Advanced,
                          "Most MiB a cache sized by auto or by the plan may take. 0 is no cap.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        special(d, "0", "no cap");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.cache_ceil_mb; });
        guide(d, "The cache may grow further.", "Keeps the cache small. 0 sets no limit.",
              {"0", "2048", "4096", "8192", "16384", "32768"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("routing-record", "Routing recorded for planning", G::Cache, L::Advanced,
                          "Record which experts the first N tokens use, so the next --auto plan sizes the cache from "
                          "them. 0 is off.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::routing_record_tokens_max, "tokens");
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.routing_record_tokens; });
        guide(d, "The next plan knows this model better, after a slower first answer.",
              "Less recording, a rougher plan. 0 records nothing.", {"0", "128", "256", "512", "1024"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("record-unstreamed", "Record without streaming", G::Cache, L::Advanced,
                          "Record the routing even when not streaming, at a small cost per token until the record is "
                          "full. --auto sets it.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--record-unstreamed", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.record_unstreamed; });
        guide(d, "The next plan knows which experts you use.", "No recording cost.");
        t.push_back(d);
    }
}

// ── memory ─────────────────────────────────────────────────────────────────────────────────────────
void memory_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row("dense-weights", "Dense weights", G::Memory, L::Advanced,
                          "How the non-expert weights stay in memory: mmap, warm (read ahead), anon (copied) or pinned "
                          "(locked). ahwb still means pinned.");
        d.type = ParamType::Choice;
        d.value_hint = "mmap|warm|anon|pinned";
        d.switches = {{"--no-warm-dense", "mmap", true}, {"--dense-odirect", "anon", true}};
        using M = DenseWeightsMode;
        bind_choice<M>(d, [](RunConfig & c) -> M & { return c.moe.dense_weights; },
                       {{M::Mmap, {dense_weights_mode_name(M::Mmap), "mapped from the file"}},
                        {M::Warmed, {dense_weights_mode_name(M::Warmed), "mapped and read ahead"}},
                        {M::Anonymous, {dense_weights_mode_name(M::Anonymous), "copied into memory"}},
                        {M::Pinned, {dense_weights_mode_name(M::Pinned), "pinned in memory"}}},
                       {{"ahwb", M::Pinned}});
        d.details = "Warm suits a model that fits in RAM. Copied or pinned avoids re-reading from storage under memory "
                    "pressure, and pinned memory is taken from other apps.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("ubatch", "Batch width", G::Memory, L::Advanced,
                          "Most tokens computed in one pass. 0 is the context size, up to " +
                              std::to_string(RunConfig::ubatch_auto_max) +
                              ". Smaller gives RAM to the expert cache but reads prompts slower.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        typical(d, usual::ubatch_lo, usual::ubatch_hi);
        special(d, "0", "as wide as the context, up to " + std::to_string(RunConfig::ubatch_auto_max));
        bind_int(d, [](RunConfig & c) -> int & { return c.n_ubatch; });
        d.details = "Wider reads long prompts faster but takes memory from the expert cache, and --auto picks it from "
                    "this machine's memory. It does not change how fast the answer is written.";
        guide(d, "Reads long prompts faster and uses more memory.",
              "Leaves memory for the cache, but long prompts take longer.",
              {"0", "128", "256", "512", "1024", "2048", "4096", "8192"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("ctx-checkpoints", "Context checkpoints", G::Memory, L::Advanced,
                          "Saved copies of the model's state, so an edited follow-up restarts near the edit instead of "
                          "from the start. 0 is off.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::ctx_checkpoints_max, "checkpoints");
        typical(d, usual::ctx_checkpoints_lo, usual::ctx_checkpoints_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.ctx_checkpoints; });
        d.details = "Only for models whose state cannot be cut anywhere, such as recurrent or sliding-window ones. "
                    "Each copy takes memory.";
        guide(d, "Editing an older message restarts faster.",
              "Uses less memory, but an edit may reread the whole chat.", {"0", "4", "8", "16", "32"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("checkpoint-min-step", "Checkpoint spacing", G::Memory, L::Debug,
                          "Fewest tokens between two context checkpoints. The last user message and every prompt's end "
                          "always get one. 0 is no minimum.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        typical(d, usual::checkpoint_step_lo, usual::checkpoint_step_hi);
        special(d, "0", "no minimum");
        bind_int(d, [](RunConfig & c) -> int & { return c.checkpoint_min_step; });
        guide(d, "Fewer copies, less memory.", "An edit restarts closer to where you made it.",
              {"0", "1024", "2048", "4096", "8192", "16384"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("row-stream", "Row-stream tables", G::Memory, L::Advanced,
                          "Read lookup tables such as the token embedding from flash instead of RAM.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--row-stream", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.row_stream; });
        guide(d, "Frees the memory those tables use.", "Avoids a small read for each token.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("row-stream-mb", "Row-stream window", G::Memory, L::Advanced,
                          "RAM in MiB kept for tables read from flash.");
        d.value_hint = "N";
        at_least(d, 0, "MiB");
        typical(d, usual::row_stream_lo_mb, usual::row_stream_hi_mb);
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.row_stream_mb; });
        guide(d, "Fewer reads from storage.", "Less memory used.", {"32", "64", "128", "256"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("gpu-layers", "Layers on a device", G::Memory, L::Advanced,
                          "Layers held on a compute device such as a graphics card, counted from the top. 0 keeps them "
                          "all on the host.");
        d.form = true;
        d.value_hint = "N";
        bounds(d, 0, RunConfig::n_gpu_layers_max, "layers");
        special(d, "0", "all on the host");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_gpu_layers; });
        d.details = "Much faster than streaming, since their experts stay on the device. The plan fills the device as "
                    "far as it fits.";
        guide(d, "Faster, until the card's memory is full. Too many and the load fails.",
              "Uses less of the card's memory and is slower.", {"0", "8", "16", "24", "32", "48", "64", "99"});
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "dense-mapped", "Tables left mapped", G::Memory, L::Debug,
            "Dense tables left mapped from the file instead of copied, by name, separated by ';'. Set by the plan.");
        d.type = ParamType::Text;
        d.value_hint = "NAMES";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const std::string & n : c.moe.dense_mapped)
                s += (s.empty() ? "" : ";") + n;
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            c.moe.dense_mapped.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(';', a);
                c.moe.dense_mapped.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        d.details = "Tables read only a few rows per token stay mapped, which saves gigabytes.";
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "tensor-overrides", "Tensor placement", G::Memory, L::Debug,
            "Tensors kept on the host, as regex patterns separated by ';'. Set by the plan. Empty keeps none back.");
        d.type = ParamType::Text;
        d.value_hint = "PATTERNS";
        // One string for a list: ';' does not occur in the fitter's patterns, which are plain regexes.
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const std::string & p : c.buft_overrides)
                s += (s.empty() ? "" : ";") + p;
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            c.buft_overrides.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(';', a);
                c.buft_overrides.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-split", "Layers per device", G::Memory, L::Debug,
                          "Layers each device takes, as NAME:LAYERS pairs separated by ','. Set by the plan. Empty "
                          "splits by free memory.");
        d.type = ParamType::Text;
        d.value_hint = "NAME:N,...";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const auto & e : c.device_split)
                s += (s.empty() ? "" : ",") + e.first + ":" + std::to_string(e.second);
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            c.device_split.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(',', a);
                const std::string item = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
                const size_t colon = item.rfind(':');
                char * end = nullptr;
                const long n = colon == std::string::npos ? -1 : std::strtol(item.c_str() + colon + 1, &end, 10);
                if (colon == 0 || n < 1 || n > RunConfig::n_gpu_layers_max || !end || *end) {
                    err = "expected NAME:LAYERS with LAYERS in [1, " + std::to_string(RunConfig::n_gpu_layers_max) +
                          "], got '" + item + "'";
                    return false;
                }
                c.device_split.emplace_back(item.substr(0, colon), (int) n);
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        t.push_back(d);
    }
    {
        ParamDesc d = row("device-list", "Device backends", G::Devices, L::Advanced,
                          "Devices llama.cpp may use, by name (',' between names on the command line). Empty: every "
                          "device it finds.");
        d.type = ParamType::Text;
        d.value_hint = "NAMES";
        d.device_choices = DeviceChoices::Backends;
        d.device_help = "The devices the engine may use at all.";
        d.device_none_label = "Every device it finds";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (const std::string & n : c.device_list)
                s += (s.empty() ? "" : ",") + n;
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            c.device_list.clear();
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(',', a);
                c.device_list.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            return true;
        };
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("devices", "Writing the answer", G::Devices, L::Advanced,
                "Devices that write the answer beside the CPU: auto, all, cpu, or device names separated by ','.");
        d.form = true;
        d.type = ParamType::Choice;
        d.value_hint = "auto|all|cpu|NAMES";
        d.device_choices = DeviceChoices::Answer;
        d.device_help = "The parts of this machine that write the answer.";
        const std::vector<std::pair<DeviceUse, ParamChoice>> uses = {{DeviceUse::Auto, {"auto", "auto"}},
                                                                     {DeviceUse::All, {"all", "all"}},
                                                                     {DeviceUse::CpuOnly, {"cpu", "CPU only"}}};
        for (const auto & u : uses)
            d.choices.push_back(u.second);
        // Every device and some devices by name are one setting: a person picks "the processor and this
        // card" in one place, not "all" here and a list in another. The list stays its own row too
        // (device-list), which --auto sets where two backends drive one card.
        d.get = [uses](const RunConfig & c) {
            if (c.device_use == DeviceUse::All && !c.device_list.empty()) {
                std::string s;
                for (const std::string & n : c.device_list)
                    s += (s.empty() ? "" : ",") + n;
                return s;
            }
            for (const auto & u : uses)
                if (u.first == c.device_use) return u.second.value;
            return std::string();
        };
        d.set = [uses](RunConfig & c, const std::string & s, std::string & err) {
            for (const auto & u : uses)
                if (u.second.value == s) {
                    c.device_use = u.first;
                    return true;
                }
            std::vector<std::string> names;
            for (size_t a = 0; !s.empty();) {
                const size_t b = s.find(',', a);
                names.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
                if (names.back().empty()) break;
                if (b == std::string::npos) break;
                a = b + 1;
            }
            if (names.empty() || names.back().empty()) {
                err = "expects auto|all|cpu or device names separated by ',', got '" + s + "'";
                return false;
            }
            c.device_use = DeviceUse::All;
            c.device_list = std::move(names);
            return true;
        };
        d.details =
            "Automatic puts the model where it runs fastest. A device you pick holds the model's layers if it can, "
            "even where it is slower; if it cannot, this setting says why.";
        t.push_back(d);
    }
}

} // namespace bmoe::param_rows
