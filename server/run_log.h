// The runs this server made, newest first: which model, how it was set up and what it measured.
// What a person reads beside a plan ("last time, with these settings, it answered at ..."), and loads
// again as it was (POST /api/runs/load). Kept in the data folder (runs.json), so the list outlives the
// process: an app that ends its engine when it goes to the background, or one the system ends, would
// otherwise show an empty list after every restart. Written when a run begins and when what it
// measured changes (at most once a finished turn, and only when it is read): never a token's.
#pragma once

#include "json_util.h"

#include <deque>
#include <mutex>
#include <string>

namespace bmoe::server {

class RunLog {
public:
    static constexpr size_t k_max = 12;

    // Keep the runs in `path` from now on, starting from what an earlier process kept there (entries
    // this build cannot read are dropped). Called once, at start, before any run; until then, and in a
    // server given no data folder, the runs are kept in memory only.
    void keep_in(std::string path);

    // A load began: `entry` is its `model` (file name), `path`, `started` (unix seconds), `auto`
    // (planned at load), `sentence` (the plan's), `predicted_tok_s` (0: not priced), `priced_tok_s`
    // and `regime` (what the model list prices it at, estimate_model), `changed` (the settings the
    // person set, `[{key, label, value_text}]`), and what loading it again takes: `settings` (the
    // operator's values, by key, as the parameter table reads them) and `plan` (the plan it opened on,
    // plan_record; absent for none). Returns the run's id.
    std::string begin(json entry);

    // The newest run's last finished turn (EngineHost::last_turn), where it is the run of `path`.
    // Kept when it changed what the run measured.
    void measured(const std::string & path, const json & last_turn);

    // What this machine answered at against what the model list priced it at: the median of measured
    // over `priced_tok_s` across the runs that have both, those of `regime` (a model held whole, one streamed)
    // where there are any, else every run. 0 when nothing was measured. A turn too short to time
    // well is not counted, and the factor is bounded: one odd turn does not reprice every model.
    double calibration(const std::string & regime) const;

    // Every run, newest first, as a client reads it: without the path, the settings and the plan (a
    // client on the network reads names only, and what a load takes is the server's to read).
    json list() const;

    // The run `id` as kept, path, settings and plan included; null for none.
    json find(const std::string & id) const;

private:
    void save_locked() const;

    mutable std::mutex m_;
    std::string path_;
    std::deque<json> runs_;
    long long next_id_ = 1;
};

} // namespace bmoe::server
