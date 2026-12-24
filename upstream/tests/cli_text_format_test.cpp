// The CLI's plain-text formatting rules (upstream/cli/text_format.h):
//   O-1 - the prompt is separated from the answer;
//   O-2 - the length-stop notice is shown only when the token budget stopped the run.
// Pure policy over two integers and one string: no model, no ring, no I/O.
#include "text_format.h"

#include <cstdio>
#include <string>

using namespace bmoe::cli;

static int failures = 0;
static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

int main() {
    // O-1: one blank line after the prompt, exactly one newline if it already ends with one.
    check(std::string(prompt_answer_separator("hello")) == "\n\n", "a prompt without a newline gets two");
    check(std::string(prompt_answer_separator("hello\n")) == "\n", "a prompt ending in a newline gets one");
    check(std::string(prompt_answer_separator("")) == "", "an empty prompt gets no separator");
    check(std::string(prompt_answer_separator("multi\nline\nprompt")) == "\n\n", "internal newlines do not change it");

    // O-2: the engine's length-stop criterion is n_generated == n_predict.
    check(!stopped_at_token_limit(1, 32), "a natural end before the budget gives no notice");
    check(!stopped_at_token_limit(31, 32), "one token before the budget gives no notice");
    check(stopped_at_token_limit(32, 32), "hitting the budget gives the notice");
    check(stopped_at_token_limit(33, 32), "an over-count is still a length stop (defensive)");
    check(!stopped_at_token_limit(0, 0), "no budget and no tokens gives no notice");
    check(stopped_at_token_limit(0, 1) == false, "zero of one is not a length stop");

    std::printf(failures ? "FAILURES %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
