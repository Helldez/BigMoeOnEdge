// A real Session with a cuttable KV and with a recurrent state (two CTest fixtures).
#include "bmoe/session.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace bmoe;

namespace {
int failures = 0;
void check(bool ok, const char * label) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) ++failures;
}
} // namespace

int main(int argc, char ** argv) {
    if (argc != 2) return 2;
    SessionConfig cfg;
    cfg.model_path = argv[1];
    cfg.n_ctx = 512;
    cfg.n_batch = 64;
    cfg.n_ubatch = 32;
    cfg.n_threads = 2;
    cfg.chatml = true;
    cfg.device_use = DeviceUse::CpuOnly;
    cfg.checkpoint_min_step = 1;
    std::string error;
    auto session = Session::open(cfg, error);
    if (!session) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    GenerateRequest req;
    req.n_predict = 3;
    req.think = false;
    req.clear_kv = false;
    req.messages = {{"system", "The planet is Mars."}, {"user", "Hello."}};
    check(session->generate(req).ok, "a real prior turn fills the prefix cache");
    req.messages.pop_back();
    for (int i = 0; i < 10; ++i) {
        req.messages.push_back({"user", "Question " + std::to_string(i) + std::string(32, 'q')});
        req.messages.push_back({"assistant", "Answer " + std::to_string(i) + std::string(16, 'a')});
    }
    req.messages.push_back({"user", "Which planet?"});
    check(session->generate(req).error_kind == RunError::ContextFull, "ordinary requests keep the context error");

    // An independent oracle: each retained suffix rendered by the actual template and counted
    // by the actual vocabulary. Find the longest one which leaves half the window free.
    GenerateRequest fresh = req;
    size_t expected = 0;
    for (size_t i = 0; i < 10; ++i) {
        std::string prompt;
        if (!session->render_chat(fresh, prompt, error)) return 1;
        if (session->tokenize(prompt, true, true).size() <= size_t(cfg.n_ctx / 2)) break;
        fresh.messages.erase(fresh.messages.begin() + 1, fresh.messages.begin() + 3);
        ++expected;
    }
    int cached = -1;
    req.on_prefill = [&](const PrefillProgress & p) { cached = p.cached; };
    req.trim_chat_history = true;
    std::atomic<bool> stop{true};
    req.stop = &stop;
    const auto cancelled = session->generate(req);
    check(cancelled.ok && cancelled.cancelled && cancelled.dropped_messages == 0,
          "a stopped sizing probe leaves the conversation and its window alone");
    req.stop = nullptr;
    const auto trimmed = session->generate(req);
    check(trimmed.ok && expected > 0 && trimmed.dropped_turns == expected && trimmed.dropped_messages == 2 * expected,
          "the system and the longest fitting recent suffix survive; the dropped count is exact");
    check(cached == 0, "the first prefill after trimming reused no KV or checkpoint");

    fresh.clear_kv = true;
    const auto reference = session->generate(fresh);
    check(reference.ok && trimmed.summary.n_prompt == reference.summary.n_prompt &&
              trimmed.generated_text == reference.generated_text && trimmed.reasoning_text == reference.reasoning_text,
          "the trimmed reply agrees with a fresh prefill of the same history");
    req.messages.back().content = std::string(245, 'z');
    const auto latest = session->generate(req);
    check(latest.ok && latest.dropped_turns == 10 && latest.summary.n_prompt > cfg.n_ctx / 2,
          "a latest turn larger than the target is kept when it fits the real context");
    req.messages.back().content = std::string(800, 'z');
    check(session->generate(req).error_kind == RunError::ContextFull, "even the last user cannot fit");
    req.messages = {{"system", std::string(800, 's')}, {"user", "old"}, {"assistant", "reply"}, {"user", "new"}};
    check(session->generate(req).error_kind == RunError::ContextFull, "an oversized system prompt is never discarded");
    return failures != 0;
}
