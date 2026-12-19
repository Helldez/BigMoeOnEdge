#include "supervisor.h"

#include "backend_start.h"
#include "listen_port.h"

#define SUBPROCESS_HAVE_CWD 0
#include "sheredom/subprocess.h"

#include <cpp-httplib/httplib.h>

#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace bmoe::desktop {

namespace {

constexpr auto kPollInterval = std::chrono::milliseconds(250);
constexpr time_t kProbeTimeoutS = 1;
// Lines of the server's log a failure to start quotes.
constexpr size_t kLogTailLines = 12;

std::string log_tail(const std::string & path) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    std::deque<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(line);
        if (lines.size() > kLogTailLines) lines.pop_front();
    }
    std::string out;
    for (const std::string & l : lines)
        out += l + "\n";
    return out;
}

ServerReadiness readiness(int port) {
    httplib::Client c("127.0.0.1", port);
    c.set_connection_timeout(kProbeTimeoutS, 0);
    c.set_read_timeout(kProbeTimeoutS, 0);
    const auto res = c.Get(kServerReadyPath);
    return res ? server_readiness(res->status, res->body) : ServerReadiness{};
}

} // namespace

struct ServerSupervisor::Child {
    subprocess_s proc{};
};

ServerSupervisor::ServerSupervisor(std::string log_path, std::function<void(int)> on_exit)
    : log_path_(std::move(log_path)), on_exit_(std::move(on_exit)) {}

ServerSupervisor::~ServerSupervisor() {
    stop();
}

bool ServerSupervisor::start(const ServerLaunch & launch,
                             const std::string & port_file,
                             int & port,
                             std::string & err,
                             bool & stuck_after_bind,
                             const std::function<void(const std::string &)> & progress) {
    stop();
    std::unique_lock<std::mutex> lk(m_);
    std::error_code ec;
    port = 0;
    stuck_after_bind = false;
    // A port file left by an earlier run would send the window to whatever holds that port now.
    fs::remove(fs::u8path(port_file), ec);
    fs::create_directories(fs::u8path(log_path_).parent_path(), ec);
    // The previous run's log is kept beside this one: a crash is read after the restart.
    fs::rename(fs::u8path(log_path_), fs::u8path(log_path_ + ".1"), ec);

    std::vector<const char *> argv{launch.server_path.c_str()};
    for (const std::string & a : launch.args)
        argv.push_back(a.c_str());
    argv.push_back(nullptr);
    auto child = std::make_unique<Child>();
    // No console window for it on Windows, its output into the log, the app's environment.
    const int opts =
        subprocess_option_inherit_environment | subprocess_option_no_window | subprocess_option_combined_stdout_stderr;
    if (subprocess_create(argv.data(), opts, &child->proc) != 0) {
        err = "could not start " + launch.server_path;
        return false;
    }
    stopping_ = false;
    exited_ = false;
    running_ = true;
    Child * c = child.get();
    child_ = std::move(child);
    // Copies the server's output into its log until it ends, then reaps it; an end nobody asked
    // for is reported.
    reader_ = std::thread([this, c] {
        std::ofstream log(fs::u8path(log_path_), std::ios::binary | std::ios::trunc);
        // Line by line, so the log is current while the server runs (a block read would wait for
        // a full buffer).
        if (FILE * out = subprocess_stdout(&c->proc)) {
            char buf[4096];
            while (std::fgets(buf, sizeof(buf), out)) {
                log << buf;
                log.flush();
            }
        }
        int rc = 0;
        subprocess_join(&c->proc, &rc);
        status_ = rc;
        exited_ = true;
        running_ = false;
        if (!stopping_ && on_exit_) on_exit_(rc);
    });

    // Waited for without the lock, so a quit meanwhile stops it at once.
    lk.unlock();
    auto budget = kServerStartTimeout;
    auto deadline = std::chrono::steady_clock::now() + budget;
    int step = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (stopping_) {
            err = "stopped while starting";
            return false;
        }
        if (exited_) {
            err = "bmoe-server stopped as it started (exit status " + std::to_string(status_) + "):\n" +
                  log_tail(log_path_);
            return false;
        }
        if (port == 0) port = server::read_port_file(port_file);
        if (port > 0) {
            const auto reply = readiness(port);
            if (reply.serving) return true;
            // Repeated replies from a wedged driver cannot renew the deadline.
            if (reply.step > step) {
                step = reply.step;
                const auto allowance =
                    reply.probing ? std::chrono::seconds(frontend::kBackendProbeSeconds) : std::chrono::seconds::zero();
                budget = kServerStartTimeout + allowance;
                deadline = std::chrono::steady_clock::now() + budget;
                progress(reply.module);
            }
        }
        std::this_thread::sleep_for(kPollInterval);
    }
    if (port > 0) {
        // The port file is written once the socket is bound, before any backend loads, so a port
        // known while the process lives is a start stopped partway through — a compute backend
        // module whose load did not return stops one here. The log's end says how far it got, and
        // an empty log is itself the clue: a start stopped before its first line. The port is not
        // the thing to point at.
        stuck_after_bind = true;
        err = "bmoe-server took its port but made no progress for " + std::to_string(budget.count()) +
              " s. The most likely cause is a compute backend module that did not finish loading.\n" +
              log_tail(log_path_);
    } else {
        err = "bmoe-server did not say which port it took in " + std::to_string(kServerStartTimeout.count()) + " s";
    }
    return false;
}

void ServerSupervisor::stop() {
    std::lock_guard<std::mutex> lk(m_);
    if (!child_) return;
    stopping_ = true;
    if (!exited_) subprocess_terminate(&child_->proc);
    if (reader_.joinable()) reader_.join();
    subprocess_destroy(&child_->proc);
    child_.reset();
    running_ = false;
}

} // namespace bmoe::desktop
