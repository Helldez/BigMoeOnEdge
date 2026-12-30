// The storage measurements this server made, kept while it runs, so an auto load of a model it has
// measured already does not read the drive again. In memory only: a new server measures afresh.
#pragma once

#include "bmoe/hardware_profile.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bmoe::server {

// Not locked: its one owner reads and writes it under the lock that lets one measurement run at a
// time (App::measure_m).
class StorageMemo {
public:
    // The facts kept for `expert_file` (ModelProfile::expert_file, the file the probe reads), into
    // `out`. False when none are, or when the file's size or modification time changed since.
    bool recall(const std::string & expert_file, StorageFacts & out) const;

    // Keep what a probe of `expert_file` measured, in place of what was kept for it. Facts with no
    // rate in them (a probe that could not read) are not kept, so the next load tries again.
    void keep(const std::string & expert_file, const StorageFacts & facts);

private:
    struct Entry {
        std::string path;
        std::uintmax_t size = 0;
        std::int64_t mtime = 0;
        StorageFacts facts;
    };
    std::vector<Entry> entries;
};

} // namespace bmoe::server
