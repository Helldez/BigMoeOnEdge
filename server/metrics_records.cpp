#include "metrics_records.h"

#include "atomic_file.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <regex>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

// A CSV cell from an event's value: whole numbers bare, others to four places, strings as they are
// (a space would split a preamble pair, so it becomes `_`), and nothing where the event has none.
std::string cell(const json & v) {
    if (v.is_null()) return "";
    if (v.is_boolean()) return v.get<bool>() ? "1" : "0";
    if (v.is_number_integer()) return v.dump();
    if (v.is_number()) {
        const double d = v.get<double>();
        if (!std::isfinite(d)) return "";
        char buf[48];
        if (d == std::floor(d) && std::fabs(d) < 1e15)
            std::snprintf(buf, sizeof buf, "%lld", (long long) d);
        else
            std::snprintf(buf, sizeof buf, "%.4f", d);
        return buf;
    }
    if (v.is_string()) {
        std::string s = v.get<std::string>();
        std::replace(s.begin(), s.end(), ' ', '_');
        return s;
    }
    std::string s = v.dump();
    std::replace(s.begin(), s.end(), ' ', '_');
    return s;
}

double num(const json & o, const char * k, double fallback) {
    const auto it = o.find(k);
    return it != o.end() && it->is_number() ? it->get<double>() : fallback;
}

std::string stamp(std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tm);
    return buf;
}

} // namespace

bool is_record_name(const std::string & name) {
    static const std::regex re(R"(bmoe-\d{8}-\d{6}(-\d{1,3})?\.csv)");
    return std::regex_match(name, re);
}

MetricsRecords::MetricsRecords(EventBus & bus,
                               std::string dir,
                               std::string settings_path,
                               std::function<json()> config_values)
    : bus_(bus), dir_(std::move(dir)), settings_path_(std::move(settings_path)),
      config_values_(std::move(config_values)) {
    std::ifstream in(fs::u8path(settings_path_));
    if (in) {
        const json j = json::parse(in, nullptr, false);
        if (j.is_object() && j.contains("recording") && j["recording"].is_boolean())
            recording_ = j["recording"].get<bool>();
    }
    bus_.set_listener([this](const std::string & event, const json & data) { on_event(event, data); });
}

MetricsRecords::~MetricsRecords() {
    bus_.set_listener(nullptr);
    std::lock_guard<std::mutex> lk(m_);
    close_locked();
}

bool MetricsRecords::recording() const {
    std::lock_guard<std::mutex> lk(m_);
    return recording_;
}

bool MetricsRecords::set_recording(bool on, std::string & err) {
    if (!write_file_atomic(settings_path_, json{{"recording", on}}.dump(2) + "\n", false, err)) return false;
    std::lock_guard<std::mutex> lk(m_);
    recording_ = on;
    if (!on)
        close_locked();
    else if (ready_ && !file_)
        open_locked(ready_info_);
    return true;
}

json MetricsRecords::list() const {
    struct Entry {
        std::string name;
        std::uintmax_t bytes;
        long long modified;
    };
    std::vector<Entry> found;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(dir_), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        if (!is_record_name(name) || !it->is_regular_file(ec)) continue;
        const auto size = it->file_size(ec);
        const auto when = it->last_write_time(ec);
        // A file clock's epoch is the implementation's: measured against now, it is the same on all.
        const auto age = fs::file_time_type::clock::now() - when;
        const long long modified =
            (long long) std::time(nullptr) - std::chrono::duration_cast<std::chrono::seconds>(age).count();
        found.push_back({name, ec ? 0 : size, modified});
    }
    // The name is the start time, and a count after it for a second record in the same second: newest
    // first is the times in reverse, then the counts.
    const auto order = [](const std::string & name) {
        const std::string stem = name.substr(0, name.size() - 4); // without ".csv"
        const size_t cut = std::string("bmoe-YYYYMMDD-HHMMSS").size();
        return std::make_pair(stem.substr(0, cut), stem.size() > cut ? std::stoi(stem.substr(cut + 1)) : 0);
    };
    std::sort(found.begin(), found.end(),
              [&](const Entry & a, const Entry & b) { return order(a.name) > order(b.name); });
    std::lock_guard<std::mutex> lk(m_);
    json records = json::array();
    for (const Entry & e : found)
        records.push_back(
            {{"name", e.name}, {"bytes", e.bytes}, {"modified", e.modified}, {"current", file_ && e.name == current_}});
    return json{{"recording", recording_}, {"records", records}};
}

std::string MetricsRecords::path_of(const std::string & name) const {
    if (!is_record_name(name)) return "";
    const fs::path p = fs::u8path(dir_) / fs::u8path(name);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return "";
    std::lock_guard<std::mutex> lk(m_);
    if (file_ && name == current_) file_->flush(); // a download reads the rows written so far
    return p.u8string();
}

bool MetricsRecords::remove(const std::string & name) {
    if (!is_record_name(name)) return false;
    std::lock_guard<std::mutex> lk(m_);
    if (file_ && name == current_) close_locked();
    std::error_code ec;
    return fs::remove(fs::u8path(dir_) / fs::u8path(name), ec);
}

void MetricsRecords::on_event(const std::string & event, const json & data) {
    if (event != "state" && event != "token" && event != "done") return;
    std::lock_guard<std::mutex> lk(m_);
    if (event == "state") {
        const bool ready = data.value("state", "") == "ready";
        // Ready again after anything else is a new load, even of the same file: a new record.
        if (ready && !ready_) {
            ready_info_ = data;
            if (recording_) open_locked(data);
        } else if (!ready && ready_) {
            close_locked();
        }
        ready_ = ready;
        return;
    }
    if (!file_) return;
    if (event == "token") {
        if (!header_written_) {
            std::string head;
            for (const char * c : k_record_columns)
                head.append(c).push_back(',');
            write_locked(head + "turn\n");
            header_written_ = true;
            turn_++;
        } else if (data.value("step", 0) == 1) {
            turn_++;
        }
        std::string row;
        for (const char * c : k_record_columns) {
            const auto it = data.find(c);
            row += it != data.end() ? cell(*it) : "";
            row.push_back(',');
        }
        write_locked(row + std::to_string(turn_) + "\n");
        return;
    }
    // done: one line per answer, then the rows reach the file.
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  "# summary turn=%d tokens=%lld tok/s=%.3f prefill_s=%.3f n_prompt=%lld n_past=%lld "
                  "cache_hit_pct=%.1f read_mib=%.1f majflt_tok=%.2f cpu_s_tok=%.4f%s\n",
                  turn_, (long long) num(data, "tokens", 0), num(data, "tok_s", 0), num(data, "prefill_s", 0),
                  (long long) num(data, "n_prompt", 0), (long long) num(data, "n_past", 0),
                  num(data, "cache_hit_pct", -1), num(data, "read_mib", 0), num(data, "majflt_tok", 0),
                  num(data, "cpu_s_tok", 0), data.value("cancelled", false) ? " cancelled=1" : "");
    write_locked(buf);
    file_->flush();
}

void MetricsRecords::open_locked(const json & info) {
    close_locked();
    std::error_code ec;
    fs::create_directories(fs::u8path(dir_), ec);
    const std::string base = "bmoe-" + stamp(std::time(nullptr));
    std::string name = base + ".csv";
    for (int i = 1; fs::exists(fs::u8path(dir_) / fs::u8path(name), ec) && i < 1000; ++i)
        name = base + "-" + std::to_string(i) + ".csv";
    auto f = std::make_unique<std::ofstream>(fs::u8path(dir_) / fs::u8path(name), std::ios::binary);
    if (!*f) return; // nothing recorded; the list shows no current record
    file_ = std::move(f);
    current_ = name;
    header_written_ = false;
    turn_ = 0;
    // The first line is what the server said about the session; the second every configuration
    // value, under the parameter's key with `_` for `-`, so a file states what it was run with
    // and the parameter table can explain it.
    std::string head = "# bmoe_metrics v=server engine=" + cell(info.value("version", json("")));
    const json & m = info.contains("model") && info["model"].is_object() ? info["model"] : json::object();
    if (!m.empty()) {
        for (const char * k :
             {"name", "arch", "n_ctx", "n_expert_used", "streaming", "compute_threads", "busy_threads"}) {
            if (!m.contains(k)) continue;
            head += std::string(" ") + (std::string(k) == "name" ? "model" : k) + "=" + cell(m[k]);
        }
    }
    write_locked(head + "\n");
    const json values = config_values_ ? config_values_() : json::object();
    if (values.is_object() && !values.empty()) {
        std::string line = "#";
        for (auto it = values.begin(); it != values.end(); ++it) {
            if (it.key() == "model" || it.value().is_null()) continue;
            std::string key = it.key();
            std::replace(key.begin(), key.end(), '-', '_');
            line += " " + key + "=" + cell(it.value());
        }
        write_locked(line + "\n");
    }
}

void MetricsRecords::close_locked() {
    file_.reset(); // closes it

    current_.clear();
}

void MetricsRecords::write_locked(const std::string & line) {
    if (file_) *file_ << line;
}

} // namespace bmoe::server
