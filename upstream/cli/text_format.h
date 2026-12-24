#pragma once
// Small, pure output-formatting rules for bmoe-cli (Stage CLI usability: O-1 and O-2).
//
// Kept out of main.cpp so they can be unit-tested without a model: the CLI itself has no test
// harness. The structured outputs (--progress, --session, CSV) never go through these helpers.
#include <string>

namespace bmoe::cli {

// O-1: what separates an echoed prompt from the streamed answer in plain-text mode.
// A newline when the prompt has none, then one blank line; nothing for an empty prompt.
inline const char * prompt_answer_separator(const std::string & prompt) {
    if (prompt.empty()) return "";
    return prompt.back() == '\n' ? "\n" : "\n\n";
}

// O-2: whether the run stopped at the token budget instead of the model's own end.
// This is the engine's own length-stop criterion: RunSummary::n_generated == n_predict, the same
// test session.cpp uses to decide that the turn is incomplete. n_predict is the effective budget
// (the request's -n, or less when the context had less room), so it covers both length stops.
// It is not a guess from the answer text, and a cancel is the caller's to exclude.
//
// Known edge: if the model's very next token would have been end-of-generation exactly when the
// budget ran out, the answer may in fact be complete. The engine never asks that token, so the
// stop reason is still "budget"; the notice therefore says "may be truncated", never "is".
inline bool stopped_at_token_limit(int n_generated, int n_predict) {
    return n_predict > 0 && n_generated >= n_predict;
}

} // namespace bmoe::cli
