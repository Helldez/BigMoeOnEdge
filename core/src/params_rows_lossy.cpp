// The lossy and diagnostics rows of the parameter table (params.cpp builds it).

#include "params_rows.h"

namespace bmoe::param_rows {

// ── lossy ──────────────────────────────────────────────────────────────────────────────────────────
void lossy_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        // llama.cpp's names and flags, so a command line written for llama-server reads the same here.
        std::vector<std::pair<KvCacheType, ParamChoice>> kv_types;
        for (KvCacheType k : k_kv_cache_types)
            kv_types.push_back({k, {kv_cache_type_name(k), kv_cache_type_name(k)}});
        const auto kv_row = [&](const char * key, const char * short_flag, const char * label, const char * help,
                                const char * details, Field<KvCacheType> field) {
            ParamDesc d = row(key, label, G::Lossy, L::Advanced, help);
            d.type = ParamType::Choice;
            d.short_flag = short_flag;
            d.value_hint = "TYPE";
            d.lossy = true;
            d.details = details;
            bind_choice<KvCacheType>(d, field, kv_types);
            t.push_back(d);
        };
        kv_row("cache-type-k", "-ctk", "Key cache type",
               "Type of the stored attention keys, as in llama.cpp. q8_0, the default, takes half of f16's memory. "
               "f16 is lossless.",
               "q4_0 saves more memory but can show in long chats. The memory saved goes to the expert cache.",
               [](RunConfig & c) -> KvCacheType & { return c.cache_type_k; });
        kv_row("cache-type-v", "-ctv", "Value cache type",
               "Type of the stored attention values, as in llama.cpp. A quantized type needs flash attention, "
               "else f16 is used.",
               "The same trade as Key cache type, for the values.",
               [](RunConfig & c) -> KvCacheType & { return c.cache_type_v; });
    }
    {
        ParamDesc d =
            row("n-expert-used", "Active experts", G::Lossy, L::Advanced,
                "Experts used per token. Fewer is faster but changes the answers. 0 keeps the model's own number.");
        d.value_hint = "N";
        d.lossy = true;
        bounds(d, 0, RunConfig::n_expert_used_max, "experts");
        special(d, "0", "the model's own");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_expert_used; });
        d.details = "Fewer experts make the answers worse. Keep 0 unless speed matters more than quality.";
        guide(d, "Closer to the full model and slower.", "Faster with worse answers. 0 keeps the model's own.",
              {"0", "2", "4", "6", "8"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("drop-cold-experts", "Drop cold experts", G::Lossy, L::Advanced,
                          "Skip an uncached expert whose weight is below F times its fair share. Changes the answers. "
                          "Needs the cache. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        d.lossy = true;
        bounds(d, 0.0, MoeStreamConfig::drop_cold_frac_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.moe.drop_cold_frac; });
        d.details = "Faster on a slow drive, but the answers change and a rerun may differ. 0 keeps every expert.";
        guide(d, "Faster on slow storage, with worse answers.", "Closer to the full model. 0 skips nothing.",
              {"0", "0.1", "0.25", "0.5", "0.75", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("drop-renorm", "Renormalise after drop", G::Lossy, L::Debug,
                          "After dropping experts, rescale the rest so their weights still add up.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--drop-no-renorm", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.drop_renorm; });
        guide(d, "Skipped experts change the answer less.", "Keeps the weights as they are, for comparison.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("drop-in-prefill", "Drop in prefill", G::Lossy, L::Debug,
                "Drop experts while reading the prompt too. Off by default, since the cold cache makes it costly.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--drop-in-prefill", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.drop_prefill; });
        guide(d, "Prompts read faster but less accurately.", "Prompts are read in full.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("expert-substitute", "Expert substitution", G::Lossy, L::Experimental,
                          "Nudge routing toward experts already in RAM by L times the score range. Changes the "
                          "answers. Needs the cache. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "L";
        d.lossy = true;
        bounds(d, 0.0, MoeStreamConfig::substitute_lambda_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.moe.substitute_lambda; });
        guide(d, "Fewer reads, answers change more.", "Closer to the full model. 0 changes nothing.",
              {"0", "0.05", "0.1", "0.25", "0.5", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("route-ahead", "Route experts early", G::Lossy, L::Experimental,
                          "Use routing predicted N layers early, so reads never miss. Changes the answers. Not with "
                          "prefetch or drafts. 0 is off.");
        d.value_hint = "N";
        d.lossy = true;
        bounds(d, 0, MoeStreamConfig::route_ahead_max, "layers");
        typical(d, usual::route_ahead_lo, usual::route_ahead_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.route_ahead; });
        guide(d, "More time to read, answers change more.", "Closer to the full model. 0 turns it off.",
              {"0", "1", "2", "4"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("gate-mirror", "Route-ahead int8 gates", G::Lossy, L::Experimental,
                          "With route-ahead, predict with int8 copies of the router weights. auto times both at load "
                          "and keeps the faster.");
        d.type = ParamType::Choice;
        d.value_hint = "auto|on|off";
        bind_choice<GateMirror>(d, [](RunConfig & c) -> GateMirror & { return c.moe.gate_mirror; },
                                {{GateMirror::Auto, {"auto", "auto"}},
                                 {GateMirror::On, {"on", "int8"}},
                                 {GateMirror::Off, {"off", "float"}}});
        t.push_back(d);
    }
}

// ── diagnostics ────────────────────────────────────────────────────────────────────────────────────
void diagnostics_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d =
            row("predict-log", "Prediction probe", G::Diagnostics, L::Debug,
                "Measure how much routing could be known a layer early. It costs time, so it is not for benchmarks.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--predict-log", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.predict_log; });
        guide(d, "Writes the measurement and slows the answer.", "Normal speed.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("llama-debug", "llama.cpp debug log", G::Diagnostics, L::Debug,
                          "Show llama.cpp's own debug log lines, about 1200 per load. For debugging llama.cpp.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--llama-debug", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.llama_debug_log; });
        guide(d, "Shows every line llama.cpp writes.", "Keeps the log short.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("load-all", "Load all experts", G::Diagnostics, L::Debug,
                          "Read every expert for each token, as a baseline for comparisons.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--load-all", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.load_all; });
        guide(d, "Reads everything, very slowly, for comparison.", "Reads only what a token needs.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-pin", "Pin the cache", G::Cache, L::Advanced,
                          "Lock cached experts in RAM so the system cannot swap or compress them.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-cache-pin", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_pin; });
        d.details = "Faster under memory pressure, but the locked memory is taken from other apps.";
        guide(d, "Steady speed when memory runs short. Other apps get less.",
              "The system may take the memory back, which slows answers.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-discard", "Drop, never swap", G::Cache, L::Advanced,
                          "Let the system drop cached experts under memory pressure instead of swapping. A dropped "
                          "expert is read again from the file.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-cache-discard", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_discard; });
        d.details = "Avoids swap writes, which wear flash, and frees memory for other apps under pressure. It replaces "
                    "pinning where the platform supports it.";
        guide(d, "Other apps can take the memory, with no writes to storage.",
              "The system may swap the cache out, which wears flash storage.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-discard-drop", "Drop at once", G::Diagnostics, L::Debug,
                          "Tests only. Drops an offered expert just before it is reused, so the re-read is exercised.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--cache-discard-drop", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_discard_drop; });
        guide(d, "Tests the read that follows a dropped expert.", "Normal use.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-brake", "Brake under pressure", G::Cache, L::Advanced,
                          "Halve the expert cache when the system starts taking it back mid-run. It only shrinks, "
                          "never below one token's needs.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--no-cache-brake", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_brake; });
        guide(d, "Gives memory back when the system needs it.",
              "The cache keeps its size, and speed may collapse when memory runs short.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-half-life", "Cache eviction half-life", G::Cache, L::Advanced,
                          "Which cached expert to drop. 0 drops the least recently used. Above 0, each use counts half "
                          "after this many tokens.");
        d.value_hint = "TOKENS";
        bounds(d, 0, MoeStreamConfig::cache_freq_half_life_max, "tokens");
        special(d, "0", "least recently used");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.cache_freq_half_life; });
        guide(d, "Keeps experts used often over time.", "Follows what the last tokens used.",
              {"0", "4", "8", "16", "32", "64"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("cache-prefill-cold", "Prefill admits cold", G::Cache, L::Advanced,
                          "Experts a long prompt reads on the CPU enter the cache first in line to drop. Same output.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--cache-prefill-cold", "true"}, {"--no-cache-prefill-cold", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_prefill_cold; });
        guide(d, "The experts your answers use stay in the cache.", "A long prompt can push them out.");
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "cache-pin-fit", "Fit the cache to the lock", G::Cache, L::Advanced,
            "If the system stops pinning partway, shrink the cache to what it pinned. --auto sets it where that pays.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--cache-pin-fit", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.cache_pin_fit; });
        guide(d, "The whole cache stays locked, at a smaller size.", "The cache keeps its size, part of it unlocked.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("force-cache", "Force cache size", G::Diagnostics, L::Debug,
                          "Tests only. Allows a cache smaller than one token's working set.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--force-cache", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.force_cache; });
        guide(d, "Allows a size too small to help.", "Refuses a cache too small to help.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefetch-sync", "Synchronous prefetch", G::Diagnostics, L::Debug,
                          "Tests only. Finishes each read-ahead before returning.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefetch-sync", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.prefetch_sync; });
        guide(d, "Each read finishes first, so tests repeat exactly.", "Reads run in the background.");
        t.push_back(d);
    }
}

} // namespace bmoe::param_rows
