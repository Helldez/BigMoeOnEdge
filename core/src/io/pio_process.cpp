// This process: its fault and CPU counters, its own path, and a second copy of it for work that can end one.
#include "pio_internal.h"

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace bmoe::pio {

namespace {
// What the platform names as this executable can be a link to it: an installer that puts a link on
// PATH and the files in a folder of their own, a package manager's shim. Everything a release ships
// sits beside the file itself, so the path that counts is the one with every link resolved. Where
// it cannot be resolved the name as given is still the best answer there is.
std::string without_links(const std::string & path) {
    if (path.empty()) return path;
    // UTF-8 in and out, as every path here is: read as the system's own narrow encoding, a path
    // outside it would not resolve, and one inside it would come back in bytes that are not UTF-8.
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::canonical(std::filesystem::u8path(path), ec);
    return ec ? path : real.u8string();
}
} // namespace

#if defined(_WIN32)

// No per-process count of HARD faults is published here: PageFaultCount adds the soft ones, which
// would read a cheap remap as a flash stall. So this stays unmeasured (0), and the dense residency
// sensor above is the instrument that sees a refaulting dense set on this platform.
uint64_t major_faults() {
    return 0;
}
bool major_faults_counted() {
    return false;
}
double process_cpu_seconds() {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0.0;
    auto secs = [](const FILETIME & f) {
        return (double) (((uint64_t) f.dwHighDateTime << 32) | f.dwLowDateTime) * 1e-7; // 100 ns ticks
    };
    return secs(kernel) + secs(user);
}

size_t fault_bytes() {
    return vm_page();
}

#else

uint64_t major_faults() {
    // ru_majflt counts faults that required a backing-store read (the ones that stall on flash).
    // RUSAGE_SELF aggregates every thread of the process, matching the multi-threaded decode.
    struct rusage ru;
    return getrusage(RUSAGE_SELF, &ru) == 0 ? (uint64_t) ru.ru_majflt : 0;
}
bool major_faults_counted() {
    return true;
}

double process_cpu_seconds() {
    // Total CPU consumed across all threads. Divided by wall×threads downstream, this is the
    // occupancy signal that tells a frequency cap / preemption apart from genuine heavy compute.
#if defined(CLOCK_PROCESS_CPUTIME_ID)
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0) return (double) ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
    return 0.0;
}

size_t fault_bytes() {
    // One major fault brings back one page. The kernel can fault a cluster in around a single miss,
    // so this is the floor of what a fault moved, not an upper bound — it under-reports rather than
    // inventing, which is the right direction for a number a reader will compare against real reads.
    return vm_page();
}

#endif

// ── A second process, for work that can end one ─────────────────────────────────────────
#if defined(_WIN32)

namespace {
// Between UTF-8, which every path here is written in, and what the system's own calls take.
std::wstring widen(const std::string & s, UINT code_page) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(code_page, 0, s.data(), (int) s.size(), nullptr, 0);
    std::wstring w((size_t) (n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(code_page, 0, s.data(), (int) s.size(), w.data(), n);
    return w;
}
std::string narrow_utf8(const wchar_t * w, size_t len) {
    if (len == 0) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, (int) len, nullptr, 0, nullptr, nullptr);
    std::string s((size_t) (n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, (int) len, s.data(), n, nullptr, nullptr);
    return s;
}
} // namespace

// Asked of the system in its own wide characters and returned as UTF-8. Asked in the narrow form, a
// folder named in the system's code page came back in that code page's bytes, and the first reader
// that took them for UTF-8 (the listing of the backends beside the executable) threw: a release
// unpacked under such a folder ended at start (#677).
std::string self_path() {
    wchar_t buf[4096];
    const DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD) (sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return "";
    return without_links(narrow_utf8(buf, (size_t) n));
}

bool can_run_self() {
    return !self_path().empty();
}

ModuleFacts probe_module(const std::string & path) {
    ModuleFacts facts;
    const std::wstring file = widen(path, CP_UTF8);
    // Log a loader error in the caller instead of letting a Windows dialog hold the start.
    // The error mode belongs to this thread so other work in the process keeps its own mode.
    DWORD previous_mode = 0;
    const BOOL suppressed = SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, &previous_mode);
    const HMODULE handle = LoadLibraryW(file.c_str());
    const DWORD error = handle ? ERROR_SUCCESS : GetLastError();
    if (handle) {
        facts.loaded = true;
        facts.backend_init = GetProcAddress(handle, "ggml_backend_init") != nullptr;
        using ScoreFunction = int (*)(void);
        if (facts.backend_init)
            if (const auto score = (ScoreFunction) GetProcAddress(handle, "ggml_backend_score")) facts.score = score();
        FreeLibrary(handle);
    }
    if (suppressed) SetThreadErrorMode(previous_mode, nullptr);
    if (!handle) facts.load_error = "Win32 error " + std::to_string(error);
    return facts;
}

namespace {
// One argument, quoted the way the C runtime of the child reads it back: a quote is escaped, and
// backslashes are literal except the run that precedes a quote or the end, which is doubled.
void append_quoted(std::string & cmd, const std::string & a) {
    cmd += ' ';
    cmd += '"';
    size_t bs = 0;
    for (char c : a) {
        if (c == '\\') {
            ++bs;
            continue;
        }
        if (c == '"') {
            cmd.append(bs * 2 + 1, '\\');
        } else {
            cmd.append(bs, '\\');
        }
        bs = 0;
        cmd += c;
    }
    cmd.append(bs * 2, '\\');
    cmd += '"';
}

// Whatever the pipe holds right now, appended to the tail kept for the caller.
void drain_pipe(HANDLE rd, std::string * out, size_t keep) {
    // Even a driver printing in a tight loop must give the deadline a turn.
    for (size_t drained = 0; drained < keep;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) return;
        char buf[8192];
        DWORD want = avail < (DWORD) sizeof(buf) ? avail : (DWORD) sizeof(buf);
        DWORD n = 0;
        if (!ReadFile(rd, buf, want, &n, nullptr) || n == 0) return;
        drained += n;
        if (out) {
            out->append(buf, (size_t) n);
            if (out->size() > 2 * keep) out->erase(0, out->size() - keep);
        }
    }
}
} // namespace

ChildResult run_self(const std::vector<std::string> & args, double timeout_seconds, std::string * out) {
    ChildResult r;
    const std::string path = self_path();
    if (path.empty()) return r;

    // One pipe carries the child's stdout and stderr; only the parent's end stays uninherited.
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return r;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    std::string cmd;
    append_quoted(cmd, path);
    for (const std::string & a : args)
        append_quoted(cmd, a);
    // The arguments are in the encoding this process was given its own in (its code page, UTF-8
    // where the executable's manifest says so); the executable's path is UTF-8 whatever that is.
    std::wstring cmdline = widen(cmd.substr(1), CP_ACP); // without the leading space
    const std::wstring wpath = widen(path, CP_UTF8);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(wpath.c_str(), cmdline.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        return r;
    }

    // Wait for the process even if it closed both streams. The pipe is polled rather than read
    // blocking, because a blocking read has no deadline and a child that never answers is the
    // case this exists for.
    const size_t keep = 1u << 20;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
    bool timed_out = false;
    for (;;) {
        drain_pipe(rd, out, keep);
        const double left = std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0.0) {
            timed_out = true;
            break;
        }
        const DWORD slice = left * 1000.0 < 100.0 ? (DWORD) (left * 1000.0) + 1 : 100;
        if (WaitForSingleObject(pi.hProcess, slice) == WAIT_OBJECT_0) {
            drain_pipe(rd, out, keep); // what it wrote last
            break;
        }
    }
    CloseHandle(rd);
    if (timed_out) TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (timed_out) {
        r.outcome = ChildOutcome::TimedOut;
    } else if (code >= 0xC0000000u) {
        // An NTSTATUS: the child died of an exception (an access violation is 0xC0000005), which is
        // this platform's way of saying what a signal says elsewhere.
        r.outcome = ChildOutcome::Signalled;
        r.code = (int) code;
    } else {
        r.outcome = ChildOutcome::Exited;
        r.code = (int) code;
    }
    return r;
}

#else

} // namespace bmoe::pio
extern char ** environ;
namespace bmoe::pio {

std::string self_path() {
#if defined(__APPLE__)
    char buf[4096];
    uint32_t n = sizeof(buf);
    if (_NSGetExecutablePath(buf, &n) != 0) return "";
    return without_links(buf);
#else
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = 0;
    return without_links(buf);
#endif
}

bool can_run_self() {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    // An app may not start a process, its own executable included: the spawn is refused, and a
    // refusal would read as a device whose probe could not be run. Say so before anyone asks.
    return false;
#else
    return !self_path().empty();
#endif
}

ModuleFacts probe_module(const std::string & path) {
    ModuleFacts facts;
    // Resolve dependencies the same way as the pinned ggml variant probe.
    void * handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        if (const char * error = dlerror()) facts.load_error = error;
        return facts;
    }
    facts.loaded = true;
    facts.backend_init = dlsym(handle, "ggml_backend_init") != nullptr;
    using ScoreFunction = int (*)(void);
    if (facts.backend_init)
        if (const auto score = (ScoreFunction) dlsym(handle, "ggml_backend_score")) facts.score = score();
    dlclose(handle);
    return facts;
}

ChildResult run_self(const std::vector<std::string> & args, double timeout_seconds, std::string * out) {
    ChildResult r;
    const std::string path = self_path();
    int fds[2];
    if (path.empty() || pipe(fds) != 0) return r;

    std::vector<char *> argv;
    argv.push_back(const_cast<char *>(path.c_str()));
    for (const std::string & a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, path.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return r;
    }

    // Read until the child closes its end or its time is up. Only the tail is kept: the line a
    // caller wants is the last thing a well-behaved child prints, and a backend can be chatty.
    const size_t keep = 1u << 20;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_seconds);
    bool timed_out = false;
    for (;;) {
        const double left = std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0.0) {
            timed_out = true;
            break;
        }
        struct pollfd pf {
            fds[0], POLLIN, 0
        };
        const int pr = poll(&pf, 1, (int) std::min(left * 1000.0, 1000.0));
        if (pr < 0 && errno == EINTR) continue;
        if (pr < 0) break;
        if (pr == 0) continue;
        char buf[8192];
        const ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n <= 0) break; // the child closed its end
        if (out) {
            out->append(buf, (size_t) n);
            if (out->size() > 2 * keep) out->erase(0, out->size() - keep);
        }
    }
    close(fds[0]);
    // EOF can precede a hang in the driver, including during process teardown.
    int status = 0;
    while (!timed_out) {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        if (done < 0 && errno != EINTR) return r;
        timed_out = std::chrono::steady_clock::now() >= deadline;
        if (!timed_out) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (timed_out) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }
    if (timed_out) {
        r.outcome = ChildOutcome::TimedOut;
    } else if (WIFSIGNALED(status)) {
        r.outcome = ChildOutcome::Signalled;
        r.code = WTERMSIG(status);
    } else {
        r.outcome = ChildOutcome::Exited;
        r.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    return r;
}

#endif

} // namespace bmoe::pio
