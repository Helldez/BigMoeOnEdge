// The model, generation and sampling rows of the parameter table (params.cpp builds it).

#include "params_rows.h"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace bmoe::param_rows {

// ── model ──────────────────────────────────────────────────────────────────────────────────────────
void model_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row("model", "Model file", G::Model, L::Basic,
                          "The GGUF file to load. For a model split into several files, the first one.");
        d.type = ParamType::Path;
        d.short_flag = "-m";
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.model_path; });
        d.details = "The Models screen sets this for you.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("mmproj", "Projector file", G::Companions, L::Advanced,
                          "The projector file (an mmproj GGUF) that lets the model read images. Empty: text only.");
        d.type = ParamType::Text;
        d.companion = CompanionKind::Projector;
        d.automatic_label = "Automatic";
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.mmproj; });
        d.details = "Automatic uses the projector beside the model that was made for it, and a model without one reads "
                    "text only. A model downloaded from the Models screen brings its own.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("image-max-tokens", "Image tokens", G::Companions, L::Advanced,
                          "Most tokens one image may take. 0 uses the projector's own limit.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        special(d, "0", "the projector's own limit");
        bind_int(d, [](RunConfig & c) -> int & { return c.image_max_tokens; });
        d.details = "Each image token costs as much as a prompt token, and a photo at the projector's limit can take "
                    "minutes on a phone. A few hundred tokens read a scene or a page.";
        guide(d, "Reads small text and detail better, but each image takes longer.",
              "Images are read faster, with less detail.", {"0", "256", "512", "1024", "2048", "4096"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("lora", "LoRA adapter", G::Companions, L::Advanced,
                          "A LoRA adapter (a GGUF) applied to the model, which then answers the way it was tuned to.");
        d.type = ParamType::Text;
        d.companion = CompanionKind::Adapter;
        d.automatic_label = "None";
        d.value_hint = "PATH";
        bind_string(d, [](RunConfig & c) -> std::string & { return c.lora.file; });
        d.details = "An adapter works only with the model it was made for. It is never applied unless you choose it, "
                    "because it changes the answers.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("lora-scale", "LoRA strength", G::Companions, L::Advanced,
                          "How strongly the LoRA adapter is applied. 1 is the strength it was trained at.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, LoraConfig::scale_max);
        typical(d, usual::lora_scale_lo, usual::lora_scale_hi);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.lora.scale; });
        d.details = "Lower it when the adapter takes over too much of the model's own way of answering. It does "
                    "nothing without an adapter.";
        guide(d, "Follows the adapter more. Well above 1, answers can fall apart.", "Stays closer to the model itself.",
              {"0.25", "0.5", "0.75", "1", "1.25", "1.5"});
        t.push_back(d);
    }
}

// ── generation ─────────────────────────────────────────────────────────────────────────────────────
void generation_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row("n-predict", "Max tokens", G::Generation, L::Basic, "Most tokens in one answer.");
        d.short_flag = "-n";
        d.value_hint = "N";
        d.scope = ParamScope::Request;
        bounds(d, 0, RunConfig::tokens_max, "tokens");
        typical(d, usual::n_predict_lo, usual::n_predict_hi);
        special(d, "0", "as far as the context goes");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_predict; });
        d.details =
            "0 lets an answer run until the context is full. A limit cuts long answers short, long reasoning included.";
        guide(d, "Long answers and long reasoning fit.", "Answers stop sooner, sometimes mid-sentence.",
              {"0", "256", "512", "1024", "2048", "4096", "8192"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("think", "Thinking", G::Generation, L::Basic,
                          "Let a reasoning model think before it answers. Off by default.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--think", "true"}, {"--no-think", "false"}};
        d.scope = ParamScope::Request;
        bind_bool(d, [](RunConfig & c) -> bool & { return c.think; });
        d.details = "On is better on hard questions but slower. Models that do not reason ignore it.";
        guide(d, "Better on hard questions, slower to answer.", "Answers at once.");
        t.push_back(d);
    }
    {
        ParamDesc d = row("reasoning-effort", "Reasoning effort", G::Generation, L::Advanced,
                          "How hard a reasoning model thinks, such as low or high. Empty uses the model's default. "
                          "none or off turns thinking off.");
        d.type = ParamType::Text;
        d.value_hint = "LEVEL";
        d.scope = ParamScope::Request;
        bind_string(d, [](RunConfig & c) -> std::string & { return c.reasoning_effort; });
        d.details = "Any level other than none or off turns thinking on. A model whose template has no levels ignores "
                    "it, so use the reasoning budget there.";
        guide(d, "Thinks longer, better on hard questions.", "Answers sooner.", {"none", "low", "medium", "high"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("reasoning-budget", "Reasoning budget", G::Generation, L::Advanced,
                          "Most tokens spent reasoning before the answer: -1 no limit, 0 none. A model that always "
                          "reasons gets 0 when Thinking is off.");
        d.value_hint = "N";
        d.scope = ParamScope::Request;
        bounds(d, RunConfig::reasoning_budget_unlimited, RunConfig::tokens_max, "tokens");
        special(d, "-1", "no limit");
        special(d, "0", "no reasoning tokens");
        bind_int(d, [](RunConfig & c) -> int & { return c.reasoning_budget; });
        d.details = "A budget makes a thinking model answer sooner, sometimes less carefully. Models without a "
                    "reasoning section ignore it.";
        guide(d, "More room to reason, longer wait.", "Answers sooner, sometimes less carefully.",
              {"-1", "0", "512", "1024", "2048", "4096", "8192"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("agent-rounds", "Agent rounds before asking", G::Generation, L::Advanced,
                          "Rounds of tool calls the agent makes on one message before it asks whether to go on. 0 "
                          "never asks.");
        d.value_hint = "N";
        d.scope = ParamScope::Request;
        bounds(d, RunConfig::agent_rounds_never_ask, RunConfig::agent_rounds_max, "rounds");
        special(d, "0", "never asks");
        bind_int(d, [](RunConfig & c) -> int & { return c.agent_rounds; });
        d.details = "Going on keeps everything the agent has read so far, so nothing is read again. A scheduled task "
                    "has nobody to ask and stops at this count.";
        guide(d, "Long tasks run further on their own.", "You are asked sooner, so a stuck agent wastes less time.",
              {"0", "10", "30", "60", "100", "200"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("ctx-size", "Context", G::Generation, L::Basic,
                          "How many tokens of the conversation the model keeps in view. A larger context takes RAM "
                          "from the expert cache.");
        d.short_flag = "-c";
        d.value_hint = "N";
        bounds(d, 1, RunConfig::tokens_max, "tokens");
        typical(d, usual::ctx_lo, usual::ctx_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.n_ctx; });
        d.details = "16384 suits chat. Long agent sessions want 32768 or more.";
        guide(d, "Remembers longer chats and files, but uses more memory.",
              "Leaves memory for speed, but long chats lose their start.",
              {"2048", "4096", "8192", "16384", "32768", "65536", "131072"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("threads", "Compute threads", G::Devices, L::Basic, "CPU threads that compute the answer.");
        d.short_flag = "-t";
        d.value_hint = "N";
        bounds(d, 1, RunConfig::threads_max, "threads");
        typical(d, usual::threads_lo, usual::threads_hi);
        bind_int(d, [](RunConfig & c) -> int & { return c.n_threads; });
        d.details = "The plan measures this machine and picks the count. Lower it to leave cores free for other apps.";
        guide(d, "Can be faster, until memory is the limit. Uses more power.",
              "Runs cooler and leaves cores for other apps.",
              {"1", "2", "4", "6", "8", "10", "12", "16", "24", "32", "48", "64"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("threads-batch", "Prefill threads", G::Devices, L::Advanced,
                          "CPU threads that read a prompt. 0 uses the same count as Compute threads.");
        d.value_hint = "N";
        bounds(d, 0, RunConfig::threads_max, "threads");
        typical(d, usual::threads_batch_lo, usual::threads_batch_hi);
        special(d, "0", "same as the compute threads");
        bind_int(d, [](RunConfig & c) -> int & { return c.n_threads_batch; });
        d.details = "Reading a prompt is limited by compute, so more threads help here even when they do not speed up "
                    "the answer.";
        guide(d, "Reads long prompts faster and uses more power.", "Runs cooler while a prompt is read.",
              {"0", "2", "4", "6", "8", "10", "12", "16", "24", "32", "48", "64"});
        t.push_back(d);
    }
    {
        ParamDesc d = row(
            "trial-threads", "Thread counts to measure", G::Devices, L::Experimental,
            trial_help("One or two thread counts, as N or N,M, to time against Compute threads on the first answer."));
        d.type = ParamType::Text;
        d.value_hint = "N[,M]";
        d.get = [](const RunConfig & c) {
            std::string s;
            for (size_t i = 0; i < c.trial.threads.size(); ++i)
                s += (i ? "," : "") + std::to_string(c.trial.threads[i]);
            return s;
        };
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            std::vector<int> v;
            size_t at = 0;
            while (at < s.size()) {
                const size_t comma = std::min(s.find(',', at), s.size());
                long long n = 0;
                if (!parse_int(s.substr(at, comma - at), 1, RunConfig::threads_max, n, err)) return false;
                v.push_back((int) n);
                at = comma + 1;
                if (comma + 1 == s.size()) {
                    err = "expects N or N,M, got '" + s + "'";
                    return false;
                }
            }
            c.trial.threads = std::move(v);
            return true;
        };
        d.details = "A count replaces Compute threads only if it decodes clearly faster.";
        t.push_back(d);
    }
    {
        ParamDesc d = row("trial-window", "Tokens per measured window", G::Diagnostics, L::Debug,
                          "Tokens in each timed window of a measurement. Small values are for tests.");
        d.value_hint = "N";
        bounds(d, 1, KnobTrialConfig::window_tokens_max, "tokens");
        bind_int(d, [](RunConfig & c) -> int & { return c.trial.window_tokens; });
        guide(d, "Steadier timings, longer measurement.", "Quicker measurement, noisier timings.",
              {"4", "8", "16", "32", "64"});
        t.push_back(d);
    }
    {
        ParamDesc d =
            row("chatml", "Wrap in chat turns", G::Generation, L::Advanced,
                "Wrap the prompt in the model's own chat format. Chat apps always turn it on. Off sends raw text.");
        d.type = ParamType::Bool;
        d.flag.clear();
        d.switches = {{"--chatml", "true"}};
        bind_bool(d, [](RunConfig & c) -> bool & { return c.chatml; });
        guide(d, "Right for chat models.", "Sends your text as it is, for models that only continue text.");
        t.push_back(d);
    }
}

// ── sampling ───────────────────────────────────────────────────────────────────────────────────────
void sampling_rows(std::vector<ParamDesc> & t) {
    using G = ParamGroup;
    using L = ParamLevel;
    {
        ParamDesc d = row(
            "temp", "Temperature", G::Sampling, L::Basic,
            "How random the answer is. 0 always picks the likeliest token. Above 0 samples, after top-k and top-p.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, SamplingConfig::temp_max);
        typical(d, usual::temp_lo, usual::temp_hi);
        special(d, "0", "greedy");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.temp; });
        d.details = "0 gives the same answer every time, and speculative drafts gain most there. 0.6 to 1.0 reads more "
                    "naturally and helps a model stuck repeating itself.";
        guide(d, "More varied answers, with more mistakes.", "More predictable answers. 0 repeats the same answer.",
              {"0", "0.2", "0.4", "0.6", "0.7", "0.8", "1", "1.2"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("top-k", "Top-k", G::Sampling, L::Advanced,
                          "When sampling, choose only among this many likeliest tokens. 0 turns it off.");
        d.value_hint = "N";
        bounds(d, 0, SamplingConfig::top_k_max, "candidates");
        typical(d, usual::top_k_lo, usual::top_k_hi);
        special(d, "0", "off");
        bind_int(d, [](RunConfig & c) -> int & { return c.sampling.top_k; });
        d.details = "Applies only with Temperature above 0. 40 is common.";
        guide(d, "Rarer words can appear.", "Keeps to the likeliest words.", {"0", "10", "20", "40", "64", "100"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("top-p", "Top-p", G::Sampling, L::Advanced,
                          "When sampling, choose only among the likeliest tokens that cover this share of probability. "
                          "1 turns it off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, 0.0, SamplingConfig::top_p_max);
        typical(d, usual::top_p_lo, usual::top_p_hi);
        special(d, "1", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.top_p; });
        d.details = "Applies only with Temperature above 0. 0.95 is common.";
        guide(d, "Rarer words can appear.", "Keeps to the likeliest words.", {"0.5", "0.8", "0.9", "0.95", "1"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("seed", "Seed", G::Sampling, L::Advanced,
                          "Random seed for sampling. " + std::to_string(SamplingConfig::seed_random) +
                              " draws a new seed each run.");
        // Picks which answer of the same distribution comes out, not how good it is: a value to
        // replay a run with, typed on a command line, not a choice a form asks a person to make.
        d.form = false;
        d.value_hint = "N";
        at_least(d, 0);
        special(d, std::to_string(SamplingConfig::seed_random), "random per run");
        d.get = [](const RunConfig & c) { return std::to_string(c.sampling.seed); };
        d.set = [](RunConfig & c, const std::string & s, std::string & err) {
            long long v = 0;
            if (!parse_int(s, 0, std::numeric_limits<uint32_t>::max(), v, err)) return false;
            c.sampling.seed = (uint32_t) v;
            return true;
        };
        d.details = "With Temperature above 0, the same seed gives the same answer again.";
        guide(d, "Any fixed number repeats the same answer to the same prompt.",
              "The random setting gives a new answer each time.", {"4294967295", "0", "1", "42"});
        t.push_back(d);
    }
    // The penalties a request may set (RequestSampling), as the defaults for one that sets none. No
    // typical range: the right one is the model's, from its card.
    {
        ParamDesc d =
            row("presence-penalty", "Presence penalty", G::Sampling, L::Advanced,
                "Lowers the score of any token already in the penalty window, however often it appeared. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, -SamplingConfig::penalty_max, SamplingConfig::penalty_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.presence_penalty; });
        d.details = "Some model cards recommend it against repetition. It works at any Temperature, for requests that "
                    "send no penalty of their own.";
        guide(d, "Moves to new words and topics sooner.", "Lets the model repeat itself. Below 0 favours repeats.",
              {"0", "0.5", "1", "1.5", "2"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("frequency-penalty", "Frequency penalty", G::Sampling, L::Advanced,
                          "Lowers a token's score more each time it appeared in the penalty window. 0 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, -SamplingConfig::penalty_max, SamplingConfig::penalty_max);
        special(d, "0", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.frequency_penalty; });
        d.details = "Like the presence penalty, but it grows with each repeat. It works at any Temperature, for "
                    "requests that send no penalty of their own.";
        guide(d, "Fewer repeated words. Too high makes odd sentences.",
              "Lets the model repeat itself. Below 0 favours repeats.", {"0", "0.2", "0.5", "1", "1.5"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("repeat-penalty", "Repeat penalty", G::Sampling, L::Advanced,
                          "Divides the score of each token in the penalty window by this. 1 is off.");
        d.type = ParamType::Float;
        d.value_hint = "F";
        bounds(d, SamplingConfig::repeat_penalty_min, SamplingConfig::repeat_penalty_max);
        special(d, "1", "off");
        bind_float(d, [](RunConfig & c) -> float & { return c.sampling.repeat_penalty; });
        d.details = "llama.cpp's older penalty, which some model cards give instead of the presence penalty. It works "
                    "at any Temperature, for requests that send no penalty of their own.";
        guide(d, "Fewer loops. Too high makes odd sentences.", "Closer to 1 changes less. Below 1 favours repeats.",
              {"1", "1.05", "1.1", "1.2", "1.3"});
        t.push_back(d);
    }
    {
        ParamDesc d = row("repeat-last-n", "Penalty window", G::Sampling, L::Advanced,
                          "How many recent tokens, the prompt's included, the penalties look back over.");
        d.value_hint = "N";
        at_least(d, SamplingConfig::penalty_last_n_ctx, "tokens");
        special(d, std::to_string(SamplingConfig::penalty_last_n_ctx), "whole context");
        special(d, "0", "penalties off");
        bind_int(d, [](RunConfig & c) -> int & { return c.sampling.penalty_last_n; });
        d.details = std::to_string(SamplingConfig::penalty_last_n_default) +
                    " is llama.cpp's default. A loop of whole paragraphs needs the whole context, and requests that "
                    "send no window use this one.";
        guide(d, "Catches loops of whole paragraphs.", "Only recent repeats count.",
              {"-1", "0", "64", "128", "256", "512"});
        t.push_back(d);
    }
}

} // namespace bmoe::param_rows
