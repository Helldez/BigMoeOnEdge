#include "platform.h"
#include "user_dirs.h"

#if !defined(_WIN32)
// See run_captured.cpp for why the subprocess header's chdir support is off. Windows opens a URL
// through the shell's own call instead, so the header is left out there.
#define SUBPROCESS_HAVE_CWD 0
#include "sheredom/subprocess.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cwchar>
#include <cwctype>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <climits>
#if TARGET_OS_OSX
#include <SystemConfiguration/SystemConfiguration.h>
#endif
#else
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <climits>
#endif

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>
// The environment a started program inherits (LineProcess); not every libc declares it.
extern char ** environ;
#endif

namespace fs = std::filesystem;

namespace bmoe::server::platform {

namespace {

#if defined(_WIN32)
std::wstring widen(const std::string & s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), w.data(), n);
    return w;
}
#endif

// This machine's network name in UTF-8, "" when the system gives none. A name with bytes outside ASCII is
// left out on POSIX, where nothing says what encoding they are in.
std::string host_name() {
#if defined(_WIN32)
    DWORD n = 0;
    GetComputerNameExW(ComputerNameDnsHostname, nullptr, &n);
    std::wstring w(n, L'\0');
    if (n == 0 || !GetComputerNameExW(ComputerNameDnsHostname, w.data(), &n)) return "";
    w.resize(n);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(bytes, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int) w.size(), out.data(), bytes, nullptr, nullptr);
    return out;
#else
    char buf[256] = {};
    if (gethostname(buf, sizeof(buf) - 1) != 0) return "";
    const std::string name = buf;
    const bool ascii = std::all_of(name.begin(), name.end(), [](char c) { return c > ' ' && c <= '~'; });
    return ascii ? name : "";
#endif
}

// The name the computer's owner gave it, in UTF-8, "" where the system keeps none apart from the network name
// (Windows, the phones).
std::string given_name() {
#if defined(__APPLE__) && TARGET_OS_OSX
    CFStringRef name = SCDynamicStoreCopyComputerName(nullptr, nullptr);
    if (!name) return "";
    std::string out((size_t) CFStringGetMaximumSizeForEncoding(CFStringGetLength(name), kCFStringEncodingUTF8) + 1,
                    '\0');
    const bool ok = CFStringGetCString(name, out.data(), (CFIndex) out.size(), kCFStringEncodingUTF8);
    CFRelease(name);
    return ok ? std::string(out.c_str()) : "";
#elif defined(__linux__)
    std::ifstream in("/etc/machine-info");
    std::stringstream text;
    text << in.rdbuf();
    return pretty_hostname(text.str());
#else
    return "";
#endif
}

std::string trimmed(const std::string & s) {
    const char * blank = " \t\r\n";
    const size_t from = s.find_first_not_of(blank);
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(blank) - from + 1);
}

} // namespace

std::string pretty_hostname(const std::string & machine_info) {
    const std::string key = "PRETTY_HOSTNAME=";
    std::string name;
    for (size_t at = 0; at < machine_info.size();) {
        const size_t end = std::min(machine_info.find('\n', at), machine_info.size());
        const std::string line = trimmed(machine_info.substr(at, end - at));
        at = end + 1;
        if (line.compare(0, key.size(), key) != 0) continue;
        std::string v = line.substr(key.size());
        const char quote = v.size() >= 2 && v.front() == v.back() && (v[0] == '"' || v[0] == '\'') ? v[0] : '\0';
        if (quote) v = v.substr(1, v.size() - 2);
        // The file is read as a shell would: a backslash keeps the next character, but not between single quotes.
        name.clear();
        for (size_t i = 0; i < v.size(); ++i) {
            if (v[i] == '\\' && quote != '\'' && i + 1 < v.size()) ++i;
            name += v[i];
        }
    }
    try {
        (void) json(name).dump(); // throws on bytes that are not UTF-8, which no answer could carry
    } catch (const json::exception &) {
        return "";
    }
    return trimmed(name);
}

std::string computer_name(const std::string & given, const std::string & host_name) {
    const std::string own = trimmed(given);
    if (!own.empty() && own != "localhost") return own;
    const std::string label = host_name.substr(0, host_name.find('.'));
    return label == "localhost" ? "" : label;
}

json host_info() {
    unsigned long long total = 0, avail = 0;
#if defined(_WIN32)
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        total = ms.ullTotalPhys;
        avail = ms.ullAvailPhys;
    }
#elif defined(__APPLE__)
    uint64_t mem = 0;
    size_t len = sizeof(mem);
    if (sysctlbyname("hw.memsize", &mem, &len, nullptr, 0) == 0) total = mem;
    vm_statistics64_data_t vs;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t) &vs, &count) == KERN_SUCCESS)
        avail = (unsigned long long) (vs.free_count + vs.inactive_count) * (unsigned long long) vm_page_size;
#else
    std::ifstream in("/proc/meminfo");
    std::string key;
    unsigned long long kb = 0;
    std::string unit;
    while (in >> key >> kb >> unit) {
        if (key == "MemTotal:") total = kb * 1024ull;
        if (key == "MemAvailable:") avail = kb * 1024ull;
    }
#endif
    return json{{"name", computer_name(given_name(), host_name())},
                {"ram_total_mib", total >> 20},
                {"ram_available_mib", avail >> 20},
                {"cpu_threads", std::thread::hardware_concurrency()}};
}

std::string executable_path() {
#if defined(_WIN32)
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD) buf.size());
        if (n == 0) return "";
        if (n < buf.size()) {
            buf.resize(n);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    return fs::path(buf).u8string();
#elif defined(__APPLE__)
    char buf[PATH_MAX];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return "";
    std::error_code ec;
    const fs::path p = fs::canonical(buf, ec);
    return ec ? "" : p.u8string();
#else
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? "" : p.u8string();
#endif
}

std::string executable_dir() {
    const std::string p = executable_path();
    return p.empty() ? "" : fs::u8path(p).parent_path().u8string();
}

bool redirect_output(const std::string & path, std::string & err) {
    std::error_code ec;
    fs::create_directories(fs::u8path(path).parent_path(), ec);
#if defined(_WIN32)
    const std::wstring w = widen(path);
    const bool ok = _wfreopen(w.c_str(), L"a", stdout) && _wfreopen(w.c_str(), L"a", stderr);
#else
    const bool ok = std::freopen(path.c_str(), "a", stdout) && std::freopen(path.c_str(), "a", stderr);
#endif
    if (!ok) {
        err = "cannot open the log file " + path;
        return false;
    }
    // A file is fully buffered by default: the "listening" line would reach it minutes later. Line
    // buffering on Windows' C runtime is full buffering under another name, so there the streams
    // are not buffered at all: a server's log is a few lines a minute, and a crash keeps its tail.
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::setvbuf(stderr, nullptr, _IOLBF, 0);
#endif
    return true;
}

std::string user_config_dir() {
    return frontend::user_config_dir();
}

std::string default_data_dir() {
    return frontend::default_data_dir();
}

std::string thermal_zone_root() {
#if defined(__linux__)
    return "/sys/class/thermal";
#else
    return "";
#endif
}

const char * build_target() {
#if defined(BMOE_BUILD_TARGET)
    return BMOE_BUILD_TARGET;
#else
    return "";
#endif
}

bool library_loads(const std::string & name) {
    if (name.empty()) return false;
#if defined(_WIN32)
    // The system's own folders only: a driver's library is installed there, and a file of that
    // name beside the program or in the working directory is not the driver.
    HMODULE h = LoadLibraryExW(widen(name).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!h) return false;
    FreeLibrary(h);
    return true;
#else
    void * h = dlopen(name.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!h) return false;
    dlclose(h);
    return true;
#endif
}

void prepare_backend_modules(const std::vector<std::string> & module_paths) {
#if defined(_WIN32)
    // Loaded with its own folder searched for what it links (the vendor runtime the pack carries),
    // and kept loaded: ggml's own load of the same path then finds it in the process.
    for (const std::string & p : module_paths) {
        const fs::path path = fs::u8path(p);
        std::fprintf(stderr, "bmoe: preloading backend pack module %s ...\n", path.filename().u8string().c_str());
        std::fflush(stderr);
        LoadLibraryExW(path.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
#else
    (void) module_paths;
#endif
}

std::tm local_time(std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

std::tm utc_time(std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    return tm;
}

long current_pid() {
#if defined(_WIN32)
    return (long) GetCurrentProcessId();
#else
    return (long) getpid();
#endif
}

bool process_alive(long pid) {
    if (pid <= 0) return false;
#if defined(_WIN32)
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD) pid);
    if (!h) return false;
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
#else
    // A process of another user answers EPERM: it is there.
    return kill((pid_t) pid, 0) == 0 || errno == EPERM;
#endif
}

void open_url(const std::string & url) {
#if defined(_WIN32)
    ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__) && TARGET_OS_IPHONE
    // An app there has no browser to start and no shell to start it with; the app is the UI.
    (void) url;
#else
    // The opener is started directly, the URL one argument of it: no shell reads it. Its output is
    // read and dropped on a thread of its own, which also reaps it, so neither the opener nor a
    // browser it starts can block on a full pipe and the server never waits for either.
#if defined(__APPLE__)
    const char * opener = "open";
#else
    const char * opener = "xdg-open";
#endif
    const char * cmd[] = {opener, url.c_str(), nullptr};
    auto * proc = new subprocess_s;
    const int opts = subprocess_option_search_user_path | subprocess_option_inherit_environment |
                     subprocess_option_combined_stdout_stderr;
    if (subprocess_create(cmd, opts, proc) != 0) {
        delete proc;
        return;
    }
    std::thread([proc] {
        if (FILE * out = subprocess_stdout(proc)) {
            char buf[256];
            while (std::fread(buf, 1, sizeof(buf), out) > 0) {
            }
        }
        int rc = 0;
        subprocess_join(proc, &rc);
        subprocess_destroy(proc);
        delete proc;
    }).detach();
#endif
}

std::string hf_hub_dir() {
    return frontend::hf_hub_dir();
}

std::string home_dir() {
    return frontend::home_dir();
}

namespace {
// 127.0.0.0/8 and 169.254.0.0/16 (a link with no address handed out) reach nobody else.
bool shown_lan_address(uint32_t host_order) {
    return (host_order >> 24) != 127 && (host_order >> 16) != 0xA9FE && host_order != 0;
}
} // namespace

std::vector<std::string> lan_addresses() {
    std::vector<std::string> out;
    const auto add = [&out](const in_addr & a) {
        if (!shown_lan_address(ntohl(a.s_addr))) return;
        char buf[INET_ADDRSTRLEN] = {0};
        if (!inet_ntop(AF_INET, &a, buf, sizeof(buf))) return;
        if (std::find(out.begin(), out.end(), buf) == out.end()) out.emplace_back(buf);
    };
#if defined(_WIN32)
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buf;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; tries < 3 && rc == ERROR_BUFFER_OVERFLOW; ++tries) {
        buf.resize(size);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &size);
    }
    if (rc != NO_ERROR) return out;
    for (auto * a = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        for (auto * u = a->FirstUnicastAddress; u; u = u->Next)
            if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET)
                add(reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr)->sin_addr);
    }
#else
    ifaddrs * list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    for (const ifaddrs * i = list; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP))
            add(reinterpret_cast<const sockaddr_in *>(i->ifa_addr)->sin_addr);
    freeifaddrs(list);
#endif
    return out;
}

bool windows_paths() {
#if defined(_WIN32)
    return true;
#else
    return false;
#endif
}

const char * os_name() {
#if defined(_WIN32)
    return "Windows";
#elif defined(__ANDROID__)
    return "Android";
#elif defined(__APPLE__) && TARGET_OS_IPHONE
    return "iOS";
#elif defined(__APPLE__)
    return "macOS";
#else
    return "Linux";
#endif
}

bool can_run_commands() {
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    return false;
#else
    return true;
#endif
}

namespace {
// How often a running command is looked at for its deadline and a stop while it writes nothing.
constexpr int k_command_poll_ms = 50;

void keep_output(CommandResult & r, const char * data, size_t n, size_t max_output) {
    const size_t room = r.output.size() < max_output ? max_output - r.output.size() : 0;
    if (n > room) r.truncated = true;
    r.output.append(data, n < room ? n : room);
}
} // namespace

CommandResult run_command(const std::string & command,
                          const std::string & cwd,
                          int timeout_s,
                          size_t max_output,
                          const std::atomic<bool> & stop) {
    CommandResult r;
    if (!can_run_commands()) {
        r.error = "this platform does not let the server start a command";
        return r;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    const auto overdue = [&] {
        if (stop.load())
            r.stopped = true;
        else if (std::chrono::steady_clock::now() >= deadline)
            r.timed_out = true;
        return r.stopped || r.timed_out;
    };
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        r.error = "could not create a pipe for the command";
        return r;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    // /d skips AutoRun, /s keeps the quoting of the command as written.
    std::wstring line = L"cmd.exe /d /s /c \"" + widen(command) + L"\"";
    const std::wstring wcwd = widen(cwd);
    // A job holds the command and everything it starts, so a timeout or a stop ends them all.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
    const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                                   nullptr, wcwd.c_str(), &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        if (job) CloseHandle(job);
        r.error = "could not start cmd.exe";
        return r;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    r.started = true;
    char buf[4096];
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break; // every writer closed it
        if (avail > 0) {
            DWORD n = 0;
            if (!ReadFile(rd, buf, (DWORD) std::min<size_t>(sizeof(buf), avail), &n, nullptr) || n == 0) break;
            keep_output(r, buf, n, max_output);
            continue;
        }
        if (overdue()) break;
        if (WaitForSingleObject(pi.hProcess, k_command_poll_ms) == WAIT_OBJECT_0) {
            // Ended: read what is left, without waiting on a child it left holding the pipe.
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD n = 0;
                if (!ReadFile(rd, buf, (DWORD) std::min<size_t>(sizeof(buf), avail), &n, nullptr) || n == 0) break;
                keep_output(r, buf, n, max_output);
            }
            break;
        }
    }
    if (r.stopped || r.timed_out) {
        if (job)
            TerminateJobObject(job, 1);
        else
            TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, INFINITE);
    } else {
        DWORD code = 0;
        WaitForSingleObject(pi.hProcess, INFINITE);
        if (GetExitCodeProcess(pi.hProcess, &code)) r.exit_code = (int) code;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    if (job) CloseHandle(job); // KILL_ON_JOB_CLOSE: whatever the command left running ends here
    return r;
#else
#if defined(__ANDROID__)
    const char * shell = "/system/bin/sh";
#else
    const char * shell = "/bin/sh";
#endif
    int fds[2];
    if (pipe(fds) != 0) {
        r.error = "could not create a pipe for the command";
        return r;
    }
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    // Everything the child needs is made before fork: between fork and exec it may only make calls
    // that are safe in a copy of a threaded process.
    const char * c_cwd = cwd.c_str();
    const char * c_cmd = command.c_str();
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        r.error = "could not start a process";
        return r;
    }
    if (pid == 0) {
        setpgid(0, 0);
        if (chdir(c_cwd) != 0) _exit(126);
        const int in = open("/dev/null", O_RDONLY);
        if (in >= 0) dup2(in, 0);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        execl(shell, "sh", "-c", c_cmd, (char *) nullptr);
        _exit(127);
    }
    setpgid(pid, pid); // also here: whichever of the two runs first, the group exists before a kill
    close(fds[1]);
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    r.started = true;
    char buf[4096];
    bool eof = false;
    int status = 0;
    bool reaped = false;
    while (!eof || !reaped) {
        if (overdue()) break;
        if (!eof) {
            pollfd p{fds[0], POLLIN, 0};
            const int pr = poll(&p, 1, k_command_poll_ms);
            if (pr > 0) {
                const ssize_t n = read(fds[0], buf, sizeof(buf));
                if (n > 0)
                    keep_output(r, buf, (size_t) n, max_output);
                else if (n == 0 || (errno != EAGAIN && errno != EINTR))
                    eof = true;
            }
        }
        if (!reaped) {
            const pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid)
                reaped = true;
            else if (eof)
                std::this_thread::sleep_for(std::chrono::milliseconds(k_command_poll_ms));
        }
        // The shell is gone and the pipe is still open: a background child holds it. The command
        // has answered; what it left running is ended below with its group.
        if (reaped && !eof) {
            ssize_t n;
            while ((n = read(fds[0], buf, sizeof(buf))) > 0)
                keep_output(r, buf, (size_t) n, max_output);
            break;
        }
    }
    close(fds[0]);
    // The whole group, whatever happened: a command never outlives its tool call.
    kill(-pid, SIGKILL);
    if (!reaped) waitpid(pid, &status, 0);
    if (!r.stopped && !r.timed_out && WIFEXITED(status)) r.exit_code = WEXITSTATUS(status);
    return r;
#endif
}

bool started_by_double_click() {
#if defined(_WIN32)
    // A terminal the user already had open also holds the console; one Explorer created for us
    // holds only us.
    DWORD pid;
    return GetConsoleProcessList(&pid, 1) == 1;
#else
    return false;
#endif
}

// ---- programs the server talks to ----

std::string find_program(const std::string & program) {
    if (program.empty()) return "";
    std::error_code ec;
    if (program.find('/') != std::string::npos || program.find('\\') != std::string::npos)
        return fs::is_regular_file(fs::u8path(program), ec) ? program : "";
#if defined(_WIN32)
    // SearchPath reads PATH itself; a name without an extension is tried as each of these.
    for (const wchar_t * ext : {L".exe", L".cmd", L".bat", L".com"}) {
        wchar_t buf[MAX_PATH];
        const DWORD n = SearchPathW(nullptr, widen(program).c_str(), ext, MAX_PATH, buf, nullptr);
        if (n > 0 && n < MAX_PATH) return fs::path(buf).u8string();
    }
    return "";
#else
    // The one environment read of this file: where the person's programs are. The person's folders
    // are read in frontend/user_dirs.cpp.
    const char * path = std::getenv("PATH");
    std::string dirs = path ? path : "/usr/local/bin:/usr/bin:/bin";
    size_t start = 0;
    for (;;) {
        const size_t colon = dirs.find(':', start);
        const std::string dir = dirs.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (!dir.empty()) {
            const fs::path cand = fs::u8path(dir) / fs::u8path(program);
            if (fs::is_regular_file(cand, ec) && access(cand.c_str(), X_OK) == 0) return cand.u8string();
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return "";
#endif
}

#if defined(_WIN32)
namespace {
std::string lower_ascii(std::string s) {
    for (char & c : s)
        if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
    return s;
}

// One argument as CommandLineToArgvW reads it back: quoted, with the backslashes before a quote
// doubled.
std::wstring quote_arg(const std::wstring & a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}
} // namespace

struct LineProcess::Impl {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE in = nullptr;  // the program's stdin, written here
    HANDLE out = nullptr; // its stdout, read here
    std::mutex write_m;
    std::string pending; // read past the last line handed out
    std::atomic<bool> stopped{false};
};
#else
struct LineProcess::Impl {
    pid_t pid = -1;
    int in = -1;          // the program's stdin, written here
    FILE * out = nullptr; // its stdout, read here
    std::mutex write_m;
    std::atomic<bool> stopped{false};
};
#endif

LineProcess::LineProcess(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::unique_ptr<LineProcess> LineProcess::start(const std::vector<std::string> & argv,
                                                const std::string & cwd,
                                                std::string & err,
                                                const std::map<std::string, std::string> & env) {
    if (!can_run_commands()) {
        err = "this platform does not let the server start a program";
        return nullptr;
    }
    if (argv.empty()) {
        err = "no program to start";
        return nullptr;
    }
    const std::string exe = find_program(argv[0]);
    if (exe.empty()) {
        err = argv[0] + " is not installed (it is not on PATH)";
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE in_rd = nullptr, in_wr = nullptr, out_rd = nullptr, out_wr = nullptr;
    if (!CreatePipe(&in_rd, &in_wr, &sa, 0) || !CreatePipe(&out_rd, &out_wr, &sa, 0)) {
        err = "could not create the pipes for " + argv[0];
        return nullptr;
    }
    SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_rd;
    si.hStdOutput = out_wr;
    si.hStdError = nul;
    std::wstring line;
    const std::string ext = lower_ascii(fs::u8path(exe).extension().u8string());
    // A batch file (npx.cmd) is cmd.exe's to run; /d skips AutoRun, /s keeps the quoting as written.
    const bool batch = ext == ".cmd" || ext == ".bat";
    std::wstring args = quote_arg(widen(exe));
    for (size_t i = 1; i < argv.size(); ++i)
        args += L" " + quote_arg(widen(argv[i]));
    line = batch ? L"cmd.exe /d /s /c \"" + args + L"\"" : args;
    impl->job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (impl->job) SetInformationJobObject(impl->job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
    // The environment as a block (NAME=value, NUL after each, one more at the end): this process's,
    // with `env` replacing a name it has (Windows names ignore case) or added after it.
    std::wstring block;
    if (!env.empty()) {
        std::map<std::wstring, std::wstring> merged;
        const auto upper = [](std::wstring w) {
            for (wchar_t & c : w)
                c = (wchar_t) towupper(c);
            return w;
        };
        if (wchar_t * all = GetEnvironmentStringsW()) {
            for (const wchar_t * e = all; *e; e += wcslen(e) + 1) {
                const std::wstring entry = e;
                const size_t eq = entry.find(L'=', 1); // `=C:=C:\` entries start with '='
                if (eq != std::wstring::npos) merged[upper(entry.substr(0, eq))] = entry;
            }
            FreeEnvironmentStringsW(all);
        }
        for (const auto & [k, v] : env)
            merged[upper(widen(k))] = widen(k) + L"=" + widen(v);
        for (const auto & [k, entry] : merged) {
            block += entry;
            block += L'\0';
        }
        block += L'\0';
    }
    PROCESS_INFORMATION pi{};
    const std::wstring wcwd = widen(cwd);
    const BOOL ok =
        CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                       CREATE_SUSPENDED | CREATE_NO_WINDOW | (env.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT),
                       env.empty() ? nullptr : (LPVOID) block.data(), cwd.empty() ? nullptr : wcwd.c_str(), &si, &pi);
    CloseHandle(in_rd);
    CloseHandle(out_wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(in_wr);
        CloseHandle(out_rd);
        if (impl->job) CloseHandle(impl->job);
        err = "could not start " + argv[0];
        return nullptr;
    }
    if (impl->job) AssignProcessToJobObject(impl->job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    impl->process = pi.hProcess;
    impl->in = in_wr;
    impl->out = out_rd;
#else
    // A program that ended is written to as a closed pipe: an error, not a signal.
    signal(SIGPIPE, SIG_IGN);
    int in[2], out[2];
    if (pipe(in) != 0) {
        err = "could not create the pipes for " + argv[0];
        return nullptr;
    }
    if (pipe(out) != 0) {
        close(in[0]);
        close(in[1]);
        err = "could not create the pipes for " + argv[0];
        return nullptr;
    }
    for (int fd : {in[0], in[1], out[0], out[1]})
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    // Everything the child needs is made before fork (see run_command).
    std::vector<std::string> args = argv;
    args[0] = exe;
    std::vector<char *> c_argv;
    for (std::string & a : args)
        c_argv.push_back(a.data());
    c_argv.push_back(nullptr);
    // The environment, made before fork too: this process's, with `env` replacing or added.
    std::vector<std::string> env_entries;
    for (char ** e = environ; e && *e; ++e) {
        const std::string entry = *e;
        if (!env.count(entry.substr(0, entry.find('=')))) env_entries.push_back(entry);
    }
    for (const auto & [k, v] : env)
        env_entries.push_back(k + "=" + v);
    std::vector<char *> c_env;
    for (std::string & e : env_entries)
        c_env.push_back(e.data());
    c_env.push_back(nullptr);
    const char * c_cwd = cwd.c_str();
    const bool has_cwd = !cwd.empty();
    const pid_t pid = fork();
    if (pid < 0) {
        for (int fd : {in[0], in[1], out[0], out[1]})
            close(fd);
        err = "could not start a process";
        return nullptr;
    }
    if (pid == 0) {
        setpgid(0, 0);
        if (has_cwd && chdir(c_cwd) != 0) _exit(126);
        dup2(in[0], 0);
        dup2(out[1], 1);
        const int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 2);
        execve(c_argv[0], c_argv.data(), c_env.data());
        _exit(127);
    }
    setpgid(pid, pid);
    close(in[0]);
    close(out[1]);
    impl->pid = pid;
    impl->in = in[1];
    impl->out = fdopen(out[0], "r");
    if (!impl->out) {
        close(out[0]);
        kill(-pid, SIGKILL);
        waitpid(pid, nullptr, 0);
        close(impl->in);
        err = "could not read from " + argv[0];
        return nullptr;
    }
#endif
    return std::unique_ptr<LineProcess>(new LineProcess(std::move(impl)));
}

bool LineProcess::write_line(const std::string & line) {
    std::lock_guard<std::mutex> lk(impl_->write_m);
    if (impl_->stopped) return false;
    const std::string data = line + "\n";
    size_t done = 0;
    while (done < data.size()) {
#if defined(_WIN32)
        DWORD n = 0;
        if (!WriteFile(impl_->in, data.data() + done, (DWORD) (data.size() - done), &n, nullptr) || n == 0)
            return false;
#else
        const ssize_t n = write(impl_->in, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
#endif
        done += (size_t) n;
    }
    return true;
}

bool LineProcess::read_line(std::string & line) {
    line.clear();
#if defined(_WIN32)
    for (;;) {
        const size_t nl = impl_->pending.find('\n');
        if (nl != std::string::npos) {
            line = impl_->pending.substr(0, nl);
            impl_->pending.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        char buf[4096];
        DWORD n = 0;
        if (!ReadFile(impl_->out, buf, sizeof(buf), &n, nullptr) || n == 0) return false;
        impl_->pending.append(buf, n);
    }
#else
    char * buf = nullptr;
    size_t cap = 0;
    const ssize_t n = getline(&buf, &cap, impl_->out);
    if (n < 0) {
        std::free(buf);
        return false;
    }
    line.assign(buf, (size_t) n);
    std::free(buf);
    if (!line.empty() && line.back() == '\n') line.pop_back();
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
#endif
}

void LineProcess::stop() {
    if (impl_->stopped.exchange(true)) return;
#if defined(_WIN32)
    if (impl_->job)
        TerminateJobObject(impl_->job, 1);
    else
        TerminateProcess(impl_->process, 1);
#else
    kill(-impl_->pid, SIGKILL);
#endif
}

LineProcess::~LineProcess() {
    stop();
#if defined(_WIN32)
    WaitForSingleObject(impl_->process, INFINITE);
    CloseHandle(impl_->in);
    CloseHandle(impl_->out);
    CloseHandle(impl_->process);
    if (impl_->job) CloseHandle(impl_->job);
#else
    close(impl_->in);
    fclose(impl_->out);
    waitpid(impl_->pid, nullptr, 0);
#endif
}

} // namespace bmoe::server::platform
