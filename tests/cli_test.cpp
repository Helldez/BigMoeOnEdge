// bmoe-cli's own policy, with no model: the session's request lines read as JSON (an escape outside
// ASCII decoded as JSON decodes it), and a flag missing its value ending the run with 1 rather than
// leaving the process from inside the parser.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "cli.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace bmoe;
using namespace bmoe::cli;

static int failures = 0;

static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

static void session_line_tests() {
    const RunConfig cfg;
    {
        SessionCmd c;
        // é is one character of two UTF-8 bytes; 😀 a surrogate pair, one of four.
        const std::string cmd = parse_session_line(R"({"cmd":"generate","id":7,"prompt":"café 😀\n"})", cfg, c);
        check(cmd == "generate" && c.kind == SessionCmd::kGenerate, "generate is read");
        check(c.id == 7, "the id is read");
        check(c.prompt == "caf\xc3\xa9 \xf0\x9f\x98\x80\n", "\\u escapes decode to UTF-8, a surrogate pair included");
        check(c.n_predict == cfg.n_predict && c.clear_kv, "what the line leaves out is the process's");
    }
    {
        SessionCmd c;
        const std::string cmd = parse_session_line(
            R"({"cmd":"decide","id":3,"prefix":"A","choices":["yès","no"],"reuse_prefix":false})", cfg, c);
        check(cmd == "decide" && c.kind == SessionCmd::kDecide, "decide is read");
        check(c.choices == std::vector<std::string>{"y\xc3\xa8s", "no"}, "the choices are read and decoded");
        check(!c.reuse_prefix, "a boolean false is read");
    }
    {
        SessionCmd c;
        check(parse_session_line(R"({"cmd":"cancel"})", cfg, c) == "cancel", "cancel is named");
        check(parse_session_line("not json", cfg, c).empty(), "a line that is not JSON names no command");
        check(parse_session_line(R"(["cmd"])", cfg, c).empty(), "a line that is not an object names no command");
    }
}

static int parse(std::vector<std::string> args, CliOptions & o, bool & went_on) {
    std::vector<char *> argv;
    for (std::string & a : args)
        argv.push_back(a.data());
    const std::optional<int> rc = parse_args((int) argv.size(), argv.data(), o);
    went_on = !rc;
    return rc.value_or(-1);
}

static void args_tests() {
    bool went_on = false;
    {
        CliOptions o;
        check(parse({"bmoe-cli", "--csv"}, o, went_on) == 1 && !went_on, "a flag missing its value ends with 1");
    }
    {
        CliOptions o;
        parse({"bmoe-cli", "-m", "model.gguf", "-p", "hi", "--session"}, o, went_on);
        check(went_on && o.cfg.model_path == "model.gguf" && o.cfg.prompt == "hi" && o.session_mode,
              "flags and table parameters are read and the run goes on");
        check(o.seen.count("model") == 1, "a typed parameter is seen");
    }
}

int main() {
    session_line_tests();
    args_tests();
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all cli checks passed\n");
    return 0;
}
