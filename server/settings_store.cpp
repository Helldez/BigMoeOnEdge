#include "settings_store.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace bmoe::server {

SettingsStore::SettingsStore(RunConfig defaults, std::string path)
    : defaults_(std::move(defaults)), path_(std::move(path)) {}

std::vector<std::string> SettingsStore::load() {
    std::vector<std::string> warnings;
    std::ifstream in(fs::u8path(path_));
    if (!in) return warnings; // first start
    json doc;
    try {
        in >> doc;
    } catch (const std::exception & e) {
        warnings.push_back("settings file " + path_ + " is not valid JSON (" + e.what() + "); starting from defaults");
        return warnings;
    }
    const json values = doc.value("values", json::object());
    std::lock_guard<std::mutex> lk(m_);
    if (doc.contains("auto_plan") && doc["auto_plan"].is_boolean()) {
        auto_plan_set_ = true;
        auto_plan_ = doc["auto_plan"].get<bool>();
    }
    if (doc.contains("model_folders")) {
        const json & f = doc["model_folders"];
        if (!f.is_object()) {
            warnings.push_back("dropping saved model folders: not an object");
        } else {
            if (f.contains("models_dir") && f["models_dir"].is_string())
                folders_.models_dir = f["models_dir"].get<std::string>();
            if (f.contains("scan_dirs") && f["scan_dirs"].is_array())
                for (const json & d : f["scan_dirs"])
                    if (d.is_string()) folders_.scan_dirs.push_back(d.get<std::string>());
        }
    }
    if (doc.contains("recent_models") && doc["recent_models"].is_array())
        for (const json & r : doc["recent_models"])
            if (r.is_string() && recent_.size() < k_recent_models) recent_.push_back(r.get<std::string>());
    for (auto it = values.begin(); it != values.end(); ++it) {
        const ParamDesc * d = find_param(it.key());
        std::string s, err;
        RunConfig scratch;
        if (!d) {
            warnings.push_back("dropping saved setting '" + it.key() + "': this build has no such parameter");
        } else if (!value_to_param_string(it.value(), s) || !d->set(scratch, s, err)) {
            warnings.push_back("dropping saved setting '" + it.key() + "': " + (err.empty() ? "wrong type" : err));
        } else {
            user_[it.key()] = s;
        }
    }
    return warnings;
}

void SettingsStore::set_launch_values(std::map<std::string, std::string> values) {
    std::lock_guard<std::mutex> lk(m_);
    launch_ = std::move(values);
}

json SettingsStore::apply(const json & values, const std::vector<std::string> & reset) {
    json rejected = json::object();
    std::lock_guard<std::mutex> lk(m_);
    for (const std::string & k : reset) {
        user_.erase(k);
        launch_.erase(k);
    }
    for (auto it = values.begin(); it != values.end(); ++it) {
        const ParamDesc * d = find_param(it.key());
        if (!d) {
            rejected[it.key()] = "no such parameter";
            continue;
        }
        std::string s, err;
        RunConfig scratch;
        if (!value_to_param_string(it.value(), s)) {
            rejected[it.key()] = "expects a boolean, a number or a string";
            continue;
        }
        if (!d->set(scratch, s, err)) {
            rejected[it.key()] = err;
            continue;
        }
        user_[it.key()] = s;
        launch_.erase(it.key());
    }
    save_locked();
    return rejected;
}

bool SettingsStore::forget_missing_model(const std::function<bool(const std::string &)> & exists) {
    std::lock_guard<std::mutex> lk(m_);
    if (launch_.count("model")) return false;
    const auto it = user_.find("model");
    // dt:srv.forget-missing
    if (it == user_.end() || it->second.empty() || exists(it->second)) return false;
    user_.erase(it);
    save_locked();
    return true;
}

void SettingsStore::apply_plan(std::map<std::string, std::string> values, json decisions, std::string model) {
    std::lock_guard<std::mutex> lk(m_);
    plan_ = std::move(values);
    decisions_ = std::move(decisions);
    plan_model_ = std::move(model);
}

void SettingsStore::clear_plan() {
    std::lock_guard<std::mutex> lk(m_);
    plan_.clear();
    decisions_ = nullptr;
    plan_model_.clear();
}

RunConfig SettingsStore::config_with_plan(const std::map<std::string, std::string> & values) const {
    std::lock_guard<std::mutex> lk(m_);
    RunConfig c = defaults_;
    std::string err;
    for (const auto * layer : {&values, &user_, &launch_})
        for (const auto & kv : *layer)
            if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    return c;
}

RunConfig SettingsStore::operator_config_locked() const {
    RunConfig c = defaults_;
    std::string err;
    for (const auto * layer : {&user_, &launch_})
        for (const auto & kv : *layer)
            if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    return c;
}

bool SettingsStore::plan_in_force_locked(const RunConfig & operator_config) const {
    return !plan_.empty() && operator_config.model_path == plan_model_;
}

RunConfig SettingsStore::build_locked() const {
    RunConfig c = operator_config_locked();
    // dt:srv.layers
    if (!plan_in_force_locked(c)) return c;
    c = defaults_;
    std::string err;
    for (const auto * layer : {&plan_, &user_, &launch_})
        for (const auto & kv : *layer)
            if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    return c;
}

RunConfig SettingsStore::config() const {
    std::lock_guard<std::mutex> lk(m_);
    return build_locked();
}

RunConfig SettingsStore::planning_config() const {
    std::lock_guard<std::mutex> lk(m_);
    return operator_config_locked();
}

RunConfig SettingsStore::api_config() const {
    std::lock_guard<std::mutex> lk(m_);
    RunConfig c = build_locked();
    // dt:srv.api-think
    if (!launch_.count("think") && !user_.count("think")) c.think = true;
    return c;
}

std::vector<std::string> SettingsStore::operator_keys() const {
    std::lock_guard<std::mutex> lk(m_);
    std::set<std::string> keys;
    for (const auto & kv : launch_)
        keys.insert(kv.first);
    for (const auto & kv : user_)
        keys.insert(kv.first);
    return {keys.begin(), keys.end()};
}

std::vector<std::string> SettingsStore::launch_keys() const {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<std::string> keys;
    for (const auto & kv : launch_)
        keys.push_back(kv.first);
    return keys;
}

bool SettingsStore::auto_plan(bool fallback) const {
    std::lock_guard<std::mutex> lk(m_);
    if (launch_auto_plan_set_) return launch_auto_plan_;
    return auto_plan_set_ ? auto_plan_ : fallback;
}

void SettingsStore::set_auto_plan(bool on) {
    std::lock_guard<std::mutex> lk(m_);
    auto_plan_set_ = true;
    auto_plan_ = on;
    launch_auto_plan_set_ = false;
    save_locked();
}

void SettingsStore::set_launch_auto_plan(bool on) {
    std::lock_guard<std::mutex> lk(m_);
    launch_auto_plan_set_ = true;
    launch_auto_plan_ = on;
}

SettingsStore::ModelFolders SettingsStore::model_folders() const {
    std::lock_guard<std::mutex> lk(m_);
    return folders_;
}

void SettingsStore::set_model_folders(ModelFolders f) {
    std::lock_guard<std::mutex> lk(m_);
    folders_ = std::move(f);
    save_locked();
}

std::vector<std::string> SettingsStore::recent_models() const {
    std::lock_guard<std::mutex> lk(m_);
    return recent_;
}

void SettingsStore::note_loaded(const std::string & model_path) {
    if (model_path.empty()) return;
    std::lock_guard<std::mutex> lk(m_);
    if (!recent_.empty() && recent_.front() == model_path) return; // a reload writes nothing
    recent_.erase(std::remove(recent_.begin(), recent_.end(), model_path), recent_.end());
    recent_.insert(recent_.begin(), model_path);
    if (recent_.size() > k_recent_models) recent_.resize(k_recent_models);
    save_locked();
}

json SettingsStore::plan_decisions() const {
    std::lock_guard<std::mutex> lk(m_);
    return plan_in_force_locked(operator_config_locked()) ? decisions_ : json(nullptr);
}

void SettingsStore::save_locked() const {
    json values = json::object();
    for (const auto & kv : user_)
        if (const ParamDesc * d = find_param(kv.first)) values[kv.first] = param_string_to_value(*d, kv.second);
    json doc = {{"version", 1}, {"values", values}};
    if (auto_plan_set_) doc["auto_plan"] = auto_plan_;
    if (!folders_.models_dir.empty() || !folders_.scan_dirs.empty())
        doc["model_folders"] = {{"models_dir", folders_.models_dir}, {"scan_dirs", folders_.scan_dirs}};
    if (!recent_.empty()) doc["recent_models"] = recent_;

    // Write-then-rename, so a crash mid-write leaves the previous file rather than half of one.
    std::error_code ec;
    const fs::path p = fs::u8path(path_);
    fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << doc.dump(2) << "\n";
    }
    fs::rename(tmp, p, ec);
}

} // namespace bmoe::server
