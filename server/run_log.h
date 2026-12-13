// The runs this server made, newest first: which model, how it was set up and what it measured.
// What a person reads beside a plan ("last time, with these settings, it answered at ..."). Kept in
// memory for the server's life: written nowhere, so a turn costs no write to storage.
#pragma once

#include "json_util.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <vector>
#include <mutex>
#include <string>

namespace bmoe::server {

class RunLog {
public:
    static constexpr size_t k_max = 12;

    // A load began: `entry` is its `model` (file name), `path`, `started` (unix seconds), `auto`
    // (planned at load), `sentence` (the plan's), `predicted_tok_s` (0: not priced), `priced_tok_s`
    // and `regime` (what the model list prices it at, estimate_model) and `changed`
    // (the settings the person set, `[{key, label, value_text}]`).
    void begin(json entry) {
        std::lock_guard<std::mutex> lk(m_);
        entry["measured_tok_s"] = 0.0;
        entry["tokens"] = 0;
        runs_.push_front(std::move(entry));
        while (runs_.size() > k_max)
            runs_.pop_back();
    }

    // The newest run's last finished turn (EngineHost::last_turn), where it is the run of `path`.
    void measured(const std::string & path, const json & last_turn) {
        if (last_turn.is_null() || !last_turn.is_object()) return;
        std::lock_guard<std::mutex> lk(m_);
        if (!last_turn.is_object() || runs_.empty() || runs_.front().value("path", "") != path) return;
        const double s = last_turn.value("s_per_token", 0.0);
        if (s > 0) runs_.front()["measured_tok_s"] = 1.0 / s;
        runs_.front()["tokens"] = last_turn.value("tokens", 0);
    }

    // What this machine answered at against what the model list priced it at: the median of measured
    // over `priced_tok_s` across the runs that have both, those of `regime` (a model held whole, one streamed)
    // where there are any, else every run. 0 when nothing was measured. A turn too short to time
    // well is not counted, and the factor is bounded: one odd turn does not reprice every model.
    double calibration(const std::string & regime) const {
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

    // Every run, newest first, without the path (a client on the network reads names only).
    json list() const {
        std::lock_guard<std::mutex> lk(m_);
        json out = json::array();
        for (const json & r : runs_) {
            json o = r;
            o.erase("path");
            out.push_back(std::move(o));
        }
        return out;
    }

private:
    mutable std::mutex m_;
    std::deque<json> runs_;
};

} // namespace bmoe::server
