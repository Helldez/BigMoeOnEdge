#include "run_log.h"

#include "atomic_file.h"
#include "bmoe/log.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

constexpr int k_version = 1;

} // namespace

void RunLog::keep_in(std::string path) {
    std::lock_guard<std::mutex> lk(m_);
    path_ = std::move(path);
    if (path_.empty()) return;
    std::ifstream in(fs::u8path(path_), std::ios::binary);
    if (!in) return;
    try {
        const json doc = json::parse(in);
        if (!doc.is_object() || doc.value("version", 0) != k_version || !doc.contains("runs") ||
            !doc["runs"].is_array())
            return;
        runs_.clear();
        for (const json & r : doc["runs"]) {
            // An entry without an id or a model is not one a person could pick or load again.
            if (!r.is_object() || !r.contains("id") || !r["id"].is_string() || r.value("model", "").empty()) continue;
            runs_.push_back(r);
            if (runs_.size() == k_max) break;
        }
        next_id_ = std::max<long long>(1, doc.value("next_id", 1LL));
    } catch (const std::exception &) {
        // A list that does not parse is a list not kept: the next run writes it again.
    }
}

std::string RunLog::begin(json entry) {
    std::lock_guard<std::mutex> lk(m_);
    const std::string id = std::to_string(next_id_++);
    entry["id"] = id;
    entry["measured_tok_s"] = 0.0;
    entry["tokens"] = 0;
    runs_.push_front(std::move(entry));
    while (runs_.size() > k_max)
        runs_.pop_back();
    save_locked();
    return id;
}

void RunLog::measured(const std::string & path, const json & last_turn) {
    if (last_turn.is_null() || !last_turn.is_object()) return;
    std::lock_guard<std::mutex> lk(m_);
    if (runs_.empty() || runs_.front().value("path", "") != path) return;
    json & r = runs_.front();
    const double s = last_turn.value("s_per_token", 0.0);
    const double tok_s = s > 0 ? 1.0 / s : r.value("measured_tok_s", 0.0);
    const int tokens = last_turn.value("tokens", 0);
    // dt:srv.runs.measured-write
    if (tok_s == r.value("measured_tok_s", 0.0) && tokens == r.value("tokens", 0)) return;
    r["measured_tok_s"] = tok_s;
    r["tokens"] = tokens;
    save_locked();
}

double RunLog::calibration(const std::string & regime) const {
    constexpr int k_min_tokens = 32;
    constexpr double k_low = 0.25, k_high = 4.0;
    std::lock_guard<std::mutex> lk(m_);
    std::vector<double> same, all;
    for (const json & r : runs_) {
        const double p = r.value("priced_tok_s", 0.0), m = r.value("measured_tok_s", 0.0);
        if (p <= 0 || m <= 0 || r.value("tokens", 0) < k_min_tokens) continue;
        all.push_back(m / p);
        if (!regime.empty() && r.value("regime", "") == regime) same.push_back(m / p);
    }
    std::vector<double> & v = same.empty() ? all : same;
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    const double mid = n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    return std::clamp(mid, k_low, k_high);
}

json RunLog::list() const {
    std::lock_guard<std::mutex> lk(m_);
    json out = json::array();
    for (const json & r : runs_) {
        json o = r;
        o.erase("path");
        o.erase("settings");
        o.erase("plan");
        out.push_back(std::move(o));
    }
    return out;
}

json RunLog::find(const std::string & id) const {
    std::lock_guard<std::mutex> lk(m_);
    for (const json & r : runs_)
        if (r.value("id", "") == id) return r;
    return nullptr;
}

void RunLog::save_locked() const {
    if (path_.empty()) return;
    json runs = json::array();
    for (const json & r : runs_)
        runs.push_back(r);
    std::string err;
    if (!write_file_atomic(path_, json{{"version", k_version}, {"next_id", next_id_}, {"runs", runs}}.dump(), false,
                           err))
        log_printf(LogLevel::Warn, "the runs could not be kept: %s", err.c_str());
}

} // namespace bmoe::server
