// What came of the last load that did not end with the model open, for a person who did not see it
// happen: a load that failed, and one the engine itself ended (a crash in a driver, the system ending
// the process for memory). The second leaves no running server to say so; what says it is a small
// file written when a load is admitted and taken away when the load ends in any way the server sees
// (open, failed, stopped). A server that starts and finds the file still saying "loading" knows the
// last load ended the process before it ended itself.
//
// One write when a load begins and one when it ends: never a turn's. Kept until the next load begins
// or a person dismisses it (GET /api/info `last_load`, POST /api/last-load/dismiss).
#pragma once

#include "json_util.h"

#include <mutex>
#include <string>

namespace bmoe::server {

class LoadNotice {
public:
    // What a notice says happened.
    static constexpr const char * k_failed = "failed";             // the load ended with an error
    static constexpr const char * k_ended_engine = "ended_engine"; // the process ended during the load

    // Keep the record in `path` from now on, starting from what an earlier process left there: a load
    // it never saw end is one that ended it. Called once, at start, before any load; until then, and
    // in a server given no data folder, the record is kept in memory only. Returns the notice now in
    // force (null for none).
    json keep_in(std::string path, long long now);

    // A load was admitted for `model_path`: the earlier notice is no longer the latest word.
    void begun(const std::string & model_path, long long now);
    // The load ended with the model open, or stopped by a person: nothing to tell.
    void ended_quietly();
    // The load ended with `message`, kept with the model's path in it replaced by the file's name.
    void failed(const std::string & model_path, const std::string & message, long long now);
    // A person read it.
    void dismiss();

    // For a handler of the signals that ask the process to stop (SIGTERM, SIGINT): a stop someone
    // asked for is a load stopped, not one that ended the engine, so the record of a load under way is
    // taken away and the next start says nothing. Async-signal-safe; a no-op where no such signal is
    // sent (Windows) and when no load is under way.
    static void forget_loading_on_stop();

    // `{model, outcome, message, at}` (`model` the file name, `at` unix seconds), or null: none, or a
    // load under way.
    json current() const;

private:
    void write_locked();

    mutable std::mutex m_;
    std::string path_;
    // The record as kept: `{model, path, outcome, message, at}`, `outcome` "loading" while a load
    // runs; null for none.
    json record_ = nullptr;
};

} // namespace bmoe::server
