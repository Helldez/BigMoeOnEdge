#include "storage_memo.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace bmoe::server {

static bool file_stamp(const std::string & path, std::uintmax_t & size, std::int64_t & mtime) {
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::u8path(path);
    size = std::filesystem::file_size(p, ec);
    if (ec) return false;
    const auto t = std::filesystem::last_write_time(p, ec);
    if (ec) return false;
    mtime = (std::int64_t) t.time_since_epoch().count();
    return true;
}

bool StorageMemo::recall(const std::string & expert_file, StorageFacts & out) const {
    std::uintmax_t size = 0;
    std::int64_t mtime = 0;
    if (!file_stamp(expert_file, size, mtime)) return false;
    for (const Entry & e : entries) {
        if (e.path != expert_file || e.size != size || e.mtime != mtime) continue;
        out = e.facts;
        return true;
    }
    return false;
}

void StorageMemo::keep(const std::string & expert_file, const StorageFacts & facts) {
    if (facts.rate_curve.empty()) return;
    Entry e;
    if (!file_stamp(expert_file, e.size, e.mtime)) return;
    e.path = expert_file;
    e.facts = facts;
    entries.erase(
        std::remove_if(entries.begin(), entries.end(), [&](const Entry & old) { return old.path == expert_file; }),
        entries.end());
    entries.push_back(std::move(e));
}

} // namespace bmoe::server
