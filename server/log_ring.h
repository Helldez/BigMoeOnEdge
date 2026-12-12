// The engine's last lines, kept in memory for GET /api/log: what a UI shows as the engine log and
// hands to a report. Memory only, so a long-running server costs no write to storage; a crash loses
// them, which is why the Android app also keeps the server's stderr in a file of its own.
#pragma once

#include <cstddef>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace bmoe::server {

// Enough for a whole load and plan with room to spare (a load logs a few hundred lines), small
// enough to send in one response.
inline constexpr size_t k_log_ring_lines = 4000;

class LogRing {
public:
    explicit LogRing(size_t max_lines = k_log_ring_lines) : max_(max_lines) {}

    void push(std::string line) {
        std::lock_guard<std::mutex> lk(m_);
        lines_.push_back(std::move(line));
        while (lines_.size() > max_)
            lines_.pop_front();
    }

    // The last `n` lines, oldest first.
    std::vector<std::string> tail(size_t n) const {
        std::lock_guard<std::mutex> lk(m_);
        const size_t from = lines_.size() > n ? lines_.size() - n : 0;
        return {lines_.begin() + (std::ptrdiff_t) from, lines_.end()};
    }

private:
    const size_t max_;
    mutable std::mutex m_;
    std::deque<std::string> lines_;
};

} // namespace bmoe::server
