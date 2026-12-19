#include "load_notice.h"

#include "atomic_file.h"
#include "bmoe/log.h"

#include <filesystem>
#include <fstream>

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

} // namespace

json LoadNotice::keep_in(std::string path, long long now) {
    {
        std::lock_guard<std::mutex> lk(m_);
        path_ = std::move(path);
        if (path_.empty()) return nullptr;
        std::ifstream in(fs::u8path(path_), std::ios::binary);
        if (!in) return nullptr;
        try {
            json doc = json::parse(in);
            if (doc.is_object() && doc.value("version", 0) == k_version && doc.contains("outcome")) record_ = doc;
        } catch (const std::exception &) {
            // A record that does not parse says nothing: it is dropped below.
        }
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
}

void LoadNotice::ended_quietly() {
    std::lock_guard<std::mutex> lk(m_);
    if (record_.is_null()) return;
    record_ = nullptr;
    write_locked();
}

void LoadNotice::failed(const std::string & model_path, const std::string & message, long long now) {
    std::lock_guard<std::mutex> lk(m_);
    record_ = make_record(model_path, k_failed, message, now);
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
