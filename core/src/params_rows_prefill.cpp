// The prefill device, decide, prefetch and speculation rows of the parameter table (params.cpp builds it).

#include "params_rows.h"

namespace bmoe::param_rows {

// ── prefill device ─────────────────────────────────────────────────────────────────────────────────
void prefill_device_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row("prefill-device", "Reading your message", G::Devices, L::Advanced,
                          "Device that reads long prompts, such as HTP0 or MTL0, while the CPU writes the answer. "
                          "Empty or cpu is none.");
        d.form = true;
        d.type = ParamType::Text;
        d.value_hint = "D|cpu";
        d.device_choices = DeviceChoices::Prompt;
        d.device_help = "The part that reads long messages. A graphics card or an NPU is often much faster at it.";
        // None reads as the CPU, so a form shows the choice that says so rather than a blank one.
        d.get = [](const RunConfig & c) { return c.prefill.device.empty() ? std::string("cpu") : c.prefill.device; };
        d.set = [](RunConfig & c, const std::string & s, std::string &) {
            std::string lower = s;
            for (char & ch : lower)
                ch = (char) std::tolower((unsigned char) ch);
            // The CPU reads the prompt when no device does: naming it is naming none.
            c.prefill.device = lower == "cpu" ? std::string() : s;
            return true;
        };
        d.details = "An NPU or GPU can read long prompts much faster than the processor. Automatic uses one only where "
                    "it measured faster with the same results.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-best-effort", "Prefill device is optional", G::Prefill, L::Experimental,
                          "If the prefill device fails to start, read the prompt on the CPU instead of failing the "
                          "load. --auto sets it.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-best-effort", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.best_effort; });
        guide(d, "The model loads even if that device fails.", "A failing device stops the load, so you notice.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-verify", "Confirm the prefill device", G::Prefill, L::Experimental,
                          "Before using a prefill device, check it picks the CPU's tokens on a short text. Costs three "
                          "short prefills at load.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-verify", "true"}, {"--no-prefill-verify", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.verify; });
        guide(d, "Wrong results are caught before you see them. The load takes a little longer.",
              "The load is shorter, with no check.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("prefill-min-tokens", "Prefill device width", G::Prefill, L::Experimental,
                "Shortest prompt piece, in tokens, sent to the prefill device. A shorter tail runs on the CPU.");
        d.value_hint = "N";
        at_least(d, PrefillDeviceConfig::min_tokens_floor, "tokens");
        typical(d, PrefillDeviceConfig::min_tokens_floor, usual::prefill_min_tokens_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.prefill.min_tokens; });
        guide(d, "Short prompts stay on the processor.", "Even short prompts go to the device.",
              {"2", "16", "32", "64", "128"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-slots", "Prefill expert slots", G::Prefill, L::Experimental,
                          "Layers of experts the prefill device holds at once. 2 reads ahead while it computes. 1 "
                          "saves a layer of memory.");
        d.value_hint = "N";
        bounds(d, PrefillDeviceConfig::slots_min, PrefillDeviceConfig::slots_max, "layers");
        bind_int(d, [](RunConfig & c) -> int & { return c.prefill.slots; });
        guide(d, "2 reads the next layer while this one computes.", "1 uses less memory and is slower.", {"1", "2"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-slots-on-demand", "Prefill slots share the cache", G::Prefill, L::Experimental,
                          "Hold the prefill device's expert slots only while a prompt is read, and give their memory "
                          "to the expert cache otherwise.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-slots-on-demand", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.slots_on_demand; });
        guide(d, "The answer's cache gets that memory back.",
              "Each prompt starts without setting up the memory again.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-loaders", "Prefill loaders", G::Prefill, L::Experimental,
                          "Threads that load experts from flash for the prefill device. The answer uses Read lanes.");
        d.value_hint = "N";
        bounds(d, 1, PrefillDeviceConfig::load_threads_max, "threads");
        typical(d, usual::prefill_loaders_lo, usual::prefill_loaders_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.prefill.load_threads; });
        guide(d, "Experts load faster on quick storage.", "Uses fewer cores and reads at once.",
              {"1", "2", "4", "6", "8", "12", "16"});
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("prefill-routed", "Routed prefill reads", G::Prefill, L::Experimental,
                "With a prefill device, read only the experts each pass uses instead of all of them. Same output.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-routed", "true"}, {"--no-prefill-routed", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.routed; });
        guide(d, "Reads less from storage.", "Reads every expert, which can win on very long prompts.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("prefill-from-cache", "Prefill reads the cache", G::Prefill, L::Advanced,
                          "With a prefill device, copy experts the cache already holds from RAM instead of reading "
                          "flash again. Same output.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--prefill-from-cache", "true"}, {"--no-prefill-from-cache", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.prefill.from_cache; });
        guide(d, "Skips reads for experts already in memory.", "Reads them from storage again.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("prefill-routed-full", "Read a busy layer whole", G::Prefill, L::Experimental,
                "Read the next layer whole once a layer uses more than this share of its experts, from 0 to 1.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, PrefillDeviceConfig::routed_full_frac_min, PrefillDeviceConfig::routed_full_frac_max);
        typical(d, usual::routed_full_lo, usual::routed_full_hi);
        bind_float(d, [](RunConfig & c) -> float & { return c.prefill.routed_full_frac; });
        guide(d, "Reads single experts more often.", "Reads whole layers sooner, in one pass.",
              {"0.5", "0.7", "0.8", "0.85", "0.9", "1"});
        t.push_back(d);
    }
}

// ── decide ─────────────────────────────────────────────────────────────────────────────────────────
void decide_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d =
            row("decide", "Decide requests", G::Generation, L::Advanced,
                "With --session, accept decide requests, which pick one of several choices from a single prompt pass.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--decide", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.decide.enabled; });
        guide(d, "Programs can ask the model to pick from a list.", "Those requests are refused.");
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "decide-prefix-cache", "Decide prefix cache", G::Generation, L::Advanced,
            "With decide, reuse the state of a shared prompt start. auto turns it on where long prompts cost more.");
        d.type = ParamType::Choice;
        d.value_hint = "auto|on|off";
        bind_choice<PrefixCacheMode>(d, [](RunConfig & c) -> PrefixCacheMode & { return c.decide.prefix_cache; },
                                     {{PrefixCacheMode::Auto, {"auto", "auto"}},
                                      {PrefixCacheMode::On, {"on", "on"}},
                                      {PrefixCacheMode::Off, {"off", "off"}}});
        t.push_back(d);
    }
    {
        ParamDesc d = row("decide-probe", "Decide probe", G::Diagnostics, L::Experimental,
                          "With decide, append each decision's routing and per-layer answers to this JSONL file.");
        d.type = ParamType::Path;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.decide.probe_path; });
        t.push_back(d);
    }
}

// ── prefetch ───────────────────────────────────────────────────────────────────────────────────────
void prefetch_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d =
            row("prefetch", "Temporal prefetch", G::Prefetch, L::Advanced,
                "Read ahead, for the next K layers, the experts the previous token used. Needs the cache. 0 is off.");
        d.value_hint = "K";
        bounds(d, 0, MoeStreamConfig::prefetch_layers_max, "layers");
        typical(d, usual::prefetch_lo, usual::prefetch_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.prefetch_layers; });
        guide(d, "Reads further ahead, with more wasted reads.", "Fewer wasted reads. 0 turns it off.",
              {"0", "1", "2", "4"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("predict-prefetch", "Predictive prefetch", G::Prefetch, L::Experimental,
                          "Read the experts the next layer is predicted to use, and keep them from eviction. Needs the "
                          "cache. Not with Temporal prefetch.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--predict-prefetch", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.moe.predict_prefetch; });
        guide(d, "Fewer waits when the guess is right.", "No extra reads.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("predict-spec-max", "Predicted misses read", G::Prefetch, L::Experimental,
                "Most predicted experts per layer read ahead. 0 only protects predicted experts already cached.");
        d.value_hint = "N";
        bounds(d, 0, MoeStreamConfig::predict_spec_max_limit, "reads");
        typical(d, usual::predict_spec_lo, usual::predict_spec_hi);
        special(d, "0", "retention only");
        bind_int(d, [](RunConfig & c) -> int & { return c.moe.predict_spec_max; });
        guide(d, "Fewer waits when the guesses are right, more wasted reads.", "Fewer wasted reads.",
              {"0", "1", "2", "4", "8"});
        t.push_back(d);
    }
}

// ── speculation ────────────────────────────────────────────────────────────────────────────────────
void speculation_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row("spec", "Speculative drafts", G::Speculation, L::Advanced,
                          "Guess tokens ahead and verify them in one pass. mtp uses the model's own head, ngram the "
                          "text so far, drafter a draft model.");
        d.form = true;
        d.type = ParamType::Choice;
        d.flag.clear();
        d.value_hint = "mtp|ngram|drafter";
        d.switches = {{"--mtp", "mtp"}, {"--ngram", "ngram"}, {"--drafter", "drafter"}};
        d.exclusive_switches = true;
        bind_choice<DraftSource>(d, [](RunConfig & c) -> DraftSource & { return c.spec.source; },
                                 {{DraftSource::none, {"none", "off"}},
                                  {DraftSource::mtp, {"mtp", "MTP head"}},
                                  {DraftSource::ngram, {"ngram", "n-gram lookup"}},
                                  {DraftSource::drafter, {"drafter", "Draft model"}}});
        d.details = "A guess is kept only where it is the token the model would pick, so the answer is the same. Gains "
                    "depend on the model and shrink as Temperature rises.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("draft", "Draft width", G::Speculation, L::Advanced, "Tokens drafted before each verify.");
        d.value_hint = "N";
        bounds(d, 1, SpecConfig::draft_max_limit, "tokens");
        typical(d, usual::draft_lo, usual::draft_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.spec.draft_max; });
        guide(d, "Faster on predictable text, slower when the guesses miss.", "Less work lost on wrong guesses.",
              {"1", "2", "3", "4", "5", "6", "8"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("mtp-head", "MTP head file", G::Speculation, L::Advanced,
                          "The model's MTP head, where it comes in a file of its own. Empty uses the head inside the "
                          "model.");
        d.details = "Automatic uses the head inside the model, or the one file beside it that holds its head. "
                    "A file is read where drafts come from the model's head, or where a plan finds that faster.";
        d.type = ParamType::Text;
        d.companion = CompanionKind::DraftHead;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.spec.mtp_head; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("mtp-head-on-devices", "MTP head on devices", G::Speculation, L::Advanced,
                          "Load the MTP head file on the devices instead of the host. Set by the plan.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--mtp-head-on-devices", "true"}, {"--no-mtp-head-on-devices", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.spec.mtp_head_on_devices; });
        guide(d, "Guesses are faster on a quick card.", "Leaves the card's memory for the model.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("drafter-file", "Draft model file", G::Speculation, L::Advanced,
                          "A small model trained to guess this model's next tokens, such as a DFlash or DSpark "
                          "drafter.");
        d.details = "Automatic uses the one draft model beside this model that was trained for it; with several, "
                    "choose one. It is read where drafts come from a draft model, or where a plan finds that faster.";
        d.type = ParamType::Text;
        d.companion = CompanionKind::Drafter;
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.spec.drafter_file; });
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("drafter-on-devices", "Draft model on devices", G::Speculation, L::Advanced,
                "Load the draft model on the devices instead of the host. Set by the plan where that is faster.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--drafter-on-devices", "true"}, {"--no-drafter-on-devices", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.spec.drafter_on_devices; });
        guide(d, "Guesses are faster on a quick card.", "Leaves the card's memory for the model.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("draft-device", "Draft device", G::Devices, L::Advanced,
                          "The one device that computes the MTP head file or draft model. Empty spreads it over the "
                          "model's devices. Set by the plan.");
        d.type = ParamType::Text;
        d.value_hint = "DEVICE";
        d.device_choices = DeviceChoices::One;
        d.device_help = "The device that runs the draft model.";
        d.device_none_label = "Spread over the model's devices";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.spec.draft_device; });
        t.push_back(d);
    }
    {
        ParamDesc d = row("draft-graphs", "Draft graphs kept", G::Speculation, L::Experimental,
                          "Keep one compute graph per width for the MTP head instead of rebuilding one every "
                          "round. Set by the plan. Output unchanged.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--draft-graphs", "true"}, {"--no-draft-graphs", "false"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.spec.draft_graphs; });
        guide(d, "Less work between guesses on a fast card.", "Uses a little less memory.");
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("mtp-p-min", "Draft confidence floor", G::Speculation, L::Advanced,
                "Stop drafting when the best guess's probability falls below this. 0 always drafts the full width.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, SpecConfig::draft_p_min_max);
        special(d, "0", "always the full width");
        bind_float(d, [](RunConfig & c) -> float & { return c.spec.draft_p_min; });
        guide(d, "Only confident guesses are tried.", "More guesses, more of them wrong.",
              {"0", "0.3", "0.5", "0.7", "0.9"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("ngram-min-match", "N-gram min match", G::Speculation, L::Advanced,
                          "For ngram drafts, the fewest matching tokens needed to draft.");
        d.value_hint = "N";
        bounds(d, 1, SpecConfig::ngram_match_limit, "tokens");
        typical(d, usual::ngram_min_lo, usual::ngram_min_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.spec.ngram_min_match; });
        guide(d, "Fewer guesses, more often right.", "More guesses, more often wrong.", {"2", "3", "4", "6", "8"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("ngram-max-match", "N-gram max match", G::Speculation, L::Advanced,
                          "For ngram drafts, the longest run of recent tokens looked up.");
        d.value_hint = "N";
        bounds(d, 1, SpecConfig::ngram_match_limit, "tokens");
        typical(d, usual::ngram_max_lo, usual::ngram_max_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.spec.ngram_max_match; });
        guide(d, "Finds longer repeated passages.", "Looks at less text.", {"4", "8", "12", "16", "32"});
        t.push_back(d);
    }
}

} // namespace bmoe::param_rows
