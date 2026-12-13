// platform::run_captured (platform.h): the one place a program is run to its end with its output
// read, for the init system's tools, the system's own commands and curl's short requests.
#include "platform.h"

// The server never starts a child in a directory of its own, and the header's detection of the
// chdir file action trusts any libc that is not glibc or Apple's to have it, which bionic does not
// (its _np spelling arrives with API 34). Off everywhere, so the one header compiles on every libc.
#define SUBPROCESS_HAVE_CWD 0
#include "sheredom/subprocess.h"

#include <cstdio>

namespace bmoe::server::platform {

Captured run_captured(const std::vector<std::string> & argv) {
    Captured c;
    std::vector<const char *> cmd;
    for (const std::string & a : argv)
        cmd.push_back(a.c_str());
    cmd.push_back(nullptr);
    subprocess_s proc;
    const int opts = subprocess_option_search_user_path | subprocess_option_inherit_environment |
                     subprocess_option_no_window | subprocess_option_combined_stdout_stderr;
    if (subprocess_create(cmd.data(), opts, &proc) != 0) return c;
    c.started = true;
    // Read before the join: a listing can be longer than a pipe holds.
    if (FILE * out = subprocess_stdout(&proc)) {
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof buf, out)) > 0)
            c.output.append(buf, n);
    }
    subprocess_join(&proc, &c.code);
    subprocess_destroy(&proc);
    return c;
}

} // namespace bmoe::server::platform
