// The per-token metrics records: one CSV per model loaded, written by the server from its own
// `state`, `token` and `done` events while a person has recording on, and listed, read and deleted
// over /api/metrics (docs/server-api.md). Every UI shows the same files: the phone apps wrote their
// own until the server did, and the desktop had none.
//
// A file is the unit a comparison is made of, so it starts when a model becomes ready and ends when
// it stops being ready. It has the shape the phones wrote and the engine's own --csv sink writes
// (docs/telemetry.md): a `#` preamble with what the session was opened with, one row per token, and
// a `# summary` line per answer. Off by default: a record is a write to storage per token.
#pragma once

#include "event_bus.h"
#include "json_util.h"

#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace bmoe::server {

// The token event's columns, in the engine sink's order where the two share a name, then the
// answer each row belongs to.
inline constexpr const char * k_record_columns[] = {
    "step",
    "steps",
    "wall_ms",
    "io_ms",
    "compute_ms",
    "mgmt_ms",
    "stall_ms",
    "flash_wait_ms",
    "read_mib",
    "cache_hit_pct",
    "cache_budget_mib",
    "rss_mib",
    "mem_available_mib",
    "majflt",
    "cpu_ms",
    "dense_resident_frac",
    "mtp_batch",
    "cpu_temp_c",
};

// True for a name this server gives a record (`bmoe-YYYYMMDD-HHMMSS[-N].csv`) and nothing else, so
// a name from a request never reaches outside the records folder.
bool is_record_name(const std::string & name);

class MetricsRecords {
public:
    // `dir` holds the records and `settings_path` whether recording is on. `config_values` gives the
    // configuration a new record states in its preamble (every parameter's value, by key).
    MetricsRecords(EventBus & bus, std::string dir, std::string settings_path, std::function<json()> config_values);
    ~MetricsRecords();
    MetricsRecords(const MetricsRecords &) = delete;
    MetricsRecords & operator=(const MetricsRecords &) = delete;

    bool recording() const;
    // Turn recording on or off, and keep the choice. On while a model is ready starts its record
    // now; off ends the one being written. False with the reason when the choice cannot be kept.
    bool set_recording(bool on, std::string & err);

    // {"recording": bool, "records": [{"name", "bytes", "modified", "current"}]}, newest first.
    json list() const;
    // The path of record `name`, or "" when there is none by that name.
    std::string path_of(const std::string & name) const;
    // Delete record `name`; the one being written is ended first. False when there is none.
    bool remove(const std::string & name);

    // One server event (EventBus::set_listener).
    void on_event(const std::string & event, const json & data);

private:
    void open_locked(const json & info);
    void close_locked();
    void write_locked(const std::string & line);

    EventBus & bus_;
    const std::string dir_, settings_path_;
    const std::function<json()> config_values_;

    mutable std::mutex m_;
    bool recording_ = false;
    bool ready_ = false;
    json ready_info_; // the state that made the model ready, for a record started later
    std::unique_ptr<std::ofstream> file_;
    std::string current_; // the name of the record being written
    bool header_written_ = false;
    int turn_ = 0;
};

} // namespace bmoe::server
