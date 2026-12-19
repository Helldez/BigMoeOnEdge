#include "backend_start.h"

#include "backend_env.h"
#include "bmoe/log.h"
#include "bmoe/probe.h"
#include "bmoe/version.h"
#include "platform_io.h"

#include "ggml-backend.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace bmoe::frontend {
namespace {

#if defined(BMOE_PROBE_MODULES)
constexpr bool kProbeModules = true;
#else
constexpr bool kProbeModules = false;
#endif
constexpr const char * kProbe = "--probe-backends";
constexpr const char * kReturned = "BMOE_BACKEND_RETURNED";

const char * operation(BackendStep step) {
    if (step == BackendStep::Inspect) return "inspect";
    if (step == BackendStep::Pack) return "pack";
    return "load";
}

// A variant's score returning says nothing about its init. Keep the two answers separate,
// including for files with the same name in different installations. The engine's version is part
// of the key: a refusal is a fact about one release's start, and the release after it (new modules,
// often a driver updated meanwhile) asks again instead of leaving a backend off for good.
fs::path record_for(const std::string & data_dir, const fs::path & path, BackendStep step) {
    if (data_dir.empty()) return {};
    std::error_code ec;
    const fs::path absolute = fs::absolute(path, ec);
    if (ec) return {};
    const auto size = fs::file_size(path, ec);
    if (ec) return {};
    const auto time = fs::last_write_time(path, ec);
    if (ec) return {};
    const std::string key = absolute.u8string() + "\n" + std::to_string(size) + "\n" +
                            std::to_string(static_cast<int64_t>(time.time_since_epoch().count())) + "\n" +
                            operation(step) + "\n" + version();
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : key)
        hash = (hash ^ c) * 1099511628211ull;
    return fs::u8path(data_dir) / "backend-probes" / (std::to_string(hash) + ".state");
}

// The state itself is the marker. Replacing "ready" before entering the loader means
// an abrupt exit never needs a destructor to tell the next start to ask again.
bool save(const fs::path & file, const std::string & state) {
    if (file.empty()) return false;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) return false;
    fs::path tmp = file;
    tmp += "." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp";
    std::ofstream out(tmp, std::ios::binary);
    out << state << '\n';
    out.close();
    if (out) {
        fs::rename(tmp, file, ec);
        if (!ec) return true;
    }
    fs::remove(tmp, ec);
    return false;
}

class Guard final : public BackendLoadGuard {
public:
    explicit Guard(const BackendStart & start) : start_(start) {}

    bool begin(const std::string & path, BackendStep step) override {
        const fs::path module = fs::u8path(path);
        const std::string file = module.filename().u8string();
        record_ = record_for(start_.data_dir, module, step);
        std::string state;
        if (!record_.empty()) {
            std::ifstream in(record_, std::ios::binary);
            std::getline(in, state);
        }
        if (state == "timeout" || state == "crashed") return skip(file, state, true);

        // The device child is already isolated by its parent. It honours negative records,
        // but must never recurse or overwrite a parent's in-flight marker.
        if (!start_.device_child) {
            // Trust an old success only if this start can leave evidence of an interrupted load.
            const bool marked = state == "ready" && save(record_, "loading");
            if (!marked) {
                if (start_.progress) start_.progress(file, true);
                log_printf(LogLevel::Info, "probing backend module %s (%s) ...", file.c_str(), operation(step));
                std::string output;
                const auto result = pio::run_self({kProbe, operation(step), path}, start_.timeout_seconds, &output);
                if (result.outcome == pio::ChildOutcome::TimedOut) return skip(file, "timeout", false);
                if (result.outcome == pio::ChildOutcome::Signalled) return skip(file, "crashed", false);
                const std::string line = std::string("\n") + kReturned;
                const bool returned =
                    output.find(line + "\n") != std::string::npos || output.find(line + "\r\n") != std::string::npos;
                if (result.outcome != pio::ChildOutcome::Exited || result.code != 0 || !returned)
                    return skip(file, "incomplete", false);
            }
            if (start_.progress) start_.progress(file, false);
            if (!marked && !save(record_, "loading")) {
                log_printf(LogLevel::Warn, "cannot mark the load of %s in backend-probes", file.c_str());
                record_.clear();
            }
        }
        if (step == BackendStep::Pack && start_.prepare) start_.prepare({path});
        return true;
    }

    void finish() override {
        if (!start_.device_child && !record_.empty() && !save(record_, "ready"))
            log_printf(LogLevel::Warn, "could not remember the backend load in %s",
                       record_.filename().u8string().c_str());
    }

    std::vector<std::string> warnings;

private:
    bool skip(const std::string & file, const std::string & state, bool remembered) {
        const bool kept = remembered || (state != "incomplete" && save(record_, state));
        std::string why;
        if (state == "timeout")
            why = "did not finish loading in " + std::to_string(start_.timeout_seconds) + " s";
        else if (state == "crashed")
            why = "ended its probe process";
        else
            why = "could not be checked in a child process";
        std::string warning = file + " " + why + (remembered ? " on an earlier start" : "") + ". Started without it. ";
        if (kept)
            warning += "To retry, remove backend-probes/" + record_.filename().u8string() +
                       " from the data folder and restart.";
        else
            warning += "Restart to try again.";
        log_printf(LogLevel::Warn, "%s", warning.c_str());
        warnings.push_back(std::move(warning));
        return false;
    }

    const BackendStart & start_;
    fs::path record_;
};

} // namespace

std::optional<int> backend_probe_child(int argc, char ** argv, PreparePack prepare) {
    if (!kProbeModules || argc < 2 || std::string(argv[1]) != kProbe) return std::nullopt;
    if (argc != 4) return 2;
    const std::string action = argv[2], path = argv[3];
    if (action == "inspect") {
        pio::probe_module(path);
    } else {
        if (action == "pack" && prepare)
            prepare({path});
        else if (action != "load")
            return 2;
        ggml_backend_load(path.c_str());
    }
    // An unsupported module may return null. This child answers only whether the call
    // returned. The normal loader still decides which variants and devices to register.
    std::printf("\n%s\n", kReturned);
    std::fflush(stdout);
    return 0;
}

std::vector<std::string> start_backends(const BackendStart & start) {
    const auto explicit_module = explicit_backend_module();
    if (!kProbeModules || !pio::can_run_self()) {
        if (start.prepare)
            start.prepare(
                extra_backend_modules(fs::u8path(pio::self_path()).parent_path().u8string(), start.pack_dirs));
        register_backends(start.pack_dirs, explicit_module);
        return {};
    }
    Guard guard(start);
    register_backends(start.pack_dirs, explicit_module, &guard);
    return guard.warnings;
}

} // namespace bmoe::frontend
