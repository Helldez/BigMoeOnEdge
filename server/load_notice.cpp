#include "load_notice.h"

#include "atomic_file.h"
#include "bmoe/log.h"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

constexpr const char * k_loading = "loading";
constexpr int k_version = 1;

json make_record(const std::string & model_path, const char * outcome, const std::string & message, long long at) {
    return json{{"version", k_version}, {"model", fs::u8path(model_path).filename().u8string()},
                {"path", model_path},   {"outcome", outcome},
                {"message", message},   {"at", at}};
}

// A record this build reads: every field of the kind it is written with. Any other (a damaged file, a
// later build's) says nothing.
bool well_formed(const json & r) {
    if (!r.is_object()) return false;
    const auto text = [&](const char * k) { return r.contains(k) && r[k].is_string(); };
    return r.contains("version") && r["version"].is_number_integer() && r["version"].get<int>() == k_version &&
           text("model") && text("path") && text("outcome") && text("message") && r.contains("at") &&
           r["at"].is_number_integer();
}

// The record's file while it says "loading", for forget_loading_on_stop, which runs in a signal
// handler: the path is copied before the flag is raised, and the handler reads both and unlinks only.
char g_loading_path[4096];
std::atomic<bool> g_loading{false};
static_assert(std::atomic<bool>::is_always_lock_free, "read from a signal handler");

void mark_loading(const std::string & path) {
    if (path.empty() || path.size() >= sizeof g_loading_path) return;
    std::memcpy(g_loading_path, path.c_str(), path.size() + 1);
    g_loading.store(true);
}

} // namespace

void LoadNotice::forget_loading_on_stop() {
#ifndef _WIN32
    if (g_loading.load()) ::unlink(g_loading_path);
#endif
}

json LoadNotice::keep_in(std::string path, long long now) {
    {
        std::lock_guard<std::mutex> lk(m_);
        path_ = std::move(path);
        if (path_.empty()) return nullptr;
        std::ifstream in(fs::u8path(path_), std::ios::binary);
        if (!in) return nullptr;
        try {
            json doc = json::parse(in);
            if (well_formed(doc)) record_ = std::move(doc);
        } catch (const std::exception &) {
            // A record that does not parse says nothing: it is dropped below.
        }
        // Closed before the record is written or removed below: Windows removes no file still open.
        in.close();
        // dt:srv.load-notice.recover
        if (record_.is_object() && record_.value("outcome", "") == k_loading) {
            record_["outcome"] = k_ended_engine;
            record_["message"] = "the engine stopped while the model was loading";
            record_["ended_seen"] = now;
            log_printf(LogLevel::Warn, "the last load (%s) did not finish: the engine stopped while it loaded",
                       record_.value("model", "").c_str());
        }
        write_locked();
    }
    return current();
}

void LoadNotice::begun(const std::string & model_path, long long now) {
    std::lock_guard<std::mutex> lk(m_);
    record_ = make_record(model_path, k_loading, "", now);
    write_locked();
    mark_loading(path_);
}

void LoadNotice::ended_quietly() {
    std::lock_guard<std::mutex> lk(m_);
    g_loading.store(false);
    if (record_.is_null()) return;
    record_ = nullptr;
    write_locked();
}

void LoadNotice::failed(const std::string & model_path, const std::string & message, long long now) {
    // The notice is read over the network: the engine's message names the file by its path, which
    // only the server's log keeps. The file's name stands in for it.
    std::string said = message;
    if (!model_path.empty()) {
        const std::string name = fs::u8path(model_path).filename().u8string();
        for (size_t at = said.find(model_path); at != std::string::npos; at = said.find(model_path, at + name.size()))
            said.replace(at, model_path.size(), name);
    }
    std::lock_guard<std::mutex> lk(m_);
    g_loading.store(false);
    record_ = make_record(model_path, k_failed, said, now);
    write_locked();
}

void LoadNotice::dismiss() {
    std::lock_guard<std::mutex> lk(m_);
    // A load under way is not the person's to dismiss: only what came of one that ended.
    if (!record_.is_object() || record_.value("outcome", "") == k_loading) return;
    record_ = nullptr;
    write_locked();
}

json LoadNotice::current() const {
    std::lock_guard<std::mutex> lk(m_);
    if (!record_.is_object() || record_.value("outcome", "") == k_loading) return nullptr;
    // The path stays here: a client on the network reads names only.
    return json{{"model", record_.value("model", "")},
                {"outcome", record_.value("outcome", "")},
                {"message", record_.value("message", "")},
                {"at", record_.value("at", 0LL)}};
}

void LoadNotice::write_locked() {
    if (path_.empty()) return;
    std::error_code ec;
    if (record_.is_null()) {
        fs::remove(fs::u8path(path_), ec);
        return;
    }
    std::string err;
    if (!write_file_atomic(path_, record_.dump(), false, err))
        log_printf(LogLevel::Warn, "the last load's record could not be kept: %s", err.c_str());
}

} // namespace bmoe::server
