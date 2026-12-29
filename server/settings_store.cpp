#include "settings_store.h"
#include "param_keys.h"

#include "atomic_file.h"
#include "bmoe/probe.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

constexpr int k_settings_version = 2;

void read_param_map(const json & obj,
                    std::map<std::string, std::string> & dst,
                    std::vector<std::string> & warnings,
                    bool skip_model) {
    if (!obj.is_object()) return;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (skip_model && it.key() == param_key::model) continue;
        const ParamDesc * d = find_param(it.key());
        std::string s, err;
        RunConfig scratch;
        if (!d) {
            warnings.push_back("dropping saved setting '" + it.key() + "': this build has no such parameter");
        } else if (!value_to_param_string(it.value(), s) || !d->set(scratch, s, err)) {
            warnings.push_back("dropping saved setting '" + it.key() + "': " + (err.empty() ? "wrong type" : err));
        } else {
            dst[it.key()] = s;
        }
    }
}

json serialize_param_map(const std::map<std::string, std::string> & src) {
    json values = json::object();
    for (const auto & kv : src)
        if (const ParamDesc * d = find_param(kv.first)) values[kv.first] = param_string_to_value(*d, kv.second);
    return values;
}

} // namespace

SettingsStore::SettingsStore(RunConfig defaults, std::string path, ModelKeyFn key_fn)
    : defaults_(std::move(defaults)), path_(std::move(path)), key_fn_(std::move(key_fn)) {}

std::string SettingsStore::active_model_locked() const {
    const auto it = launch_.find(param_key::model);
    return it != launch_.end() ? it->second : selected_model_;
}

std::string SettingsStore::key_for_locked(const std::string & model_path) const {
    if (model_path.empty()) return "";
    if (key_fn_) return key_fn_(model_path);
    const fs::path p = fs::u8path(model_path);
    std::error_code ec;
    const uint64_t size = fs::is_regular_file(p, ec) ? (uint64_t) fs::file_size(p, ec) : 0;
    const auto mt = (!ec && size > 0) ? fs::last_write_time(p, ec) : fs::file_time_type{};
    const long long mtime = (!ec && size > 0) ? (long long) mt.time_since_epoch().count() : 0;
    if (!ec && size > 0) {
        const auto it = fingerprints_.find(model_path);
        if (it != fingerprints_.end() && it->second.size == size && it->second.mtime == mtime) return it->second.key;
        const std::string fp = model_fingerprint(model_path.c_str());
        if (!fp.empty()) {
            const std::string key = "fp:" + fp;
            fingerprints_[model_path] = {size, mtime, key};
            return key;
        }
    }
    return "path:" + p.lexically_normal().generic_u8string();
}

std::string SettingsStore::model_key(const std::string & model_path) const {
    std::lock_guard<std::mutex> lk(m_);
    return key_for_locked(model_path);
}

const std::map<std::string, std::string> * SettingsStore::active_user_map_locked() const {
    const std::string active = active_model_locked();
    // dt:srv.layers.model-profile
    if (active.empty()) return &user_;
    const auto it = models_.find(key_for_locked(active));
    return it != models_.end() ? &it->second.values : nullptr;
}

std::map<std::string, std::string> & SettingsStore::mutable_active_user_map_locked(const std::string & active_model) {
    if (active_model.empty()) return user_;
    ModelProfile & prof = models_[key_for_locked(active_model)];
    prof.name = fs::u8path(active_model).filename().u8string();
    return prof.values;
}

void SettingsStore::prune_profile_locked(const std::string & key) {
    const auto it = models_.find(key);
    if (it != models_.end() && it->second.values.empty() && !it->second.auto_plan.has_value()) models_.erase(it);
}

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
    const int version = doc.value("version", 1);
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

    if (version < k_settings_version) {
        // Migrate v1 flat values into the saved model's profile (or unselected defaults if none).
        std::map<std::string, std::string> legacy;
        read_param_map(values, legacy, warnings, /*skip_model*/ false);
        const auto m_it = legacy.find(param_key::model);
        if (m_it != legacy.end()) {
            selected_model_ = m_it->second;
            legacy.erase(m_it);
        }
        if (!selected_model_.empty() && !legacy.empty()) {
            ModelProfile & prof = models_[key_for_locked(selected_model_)];
            prof.name = fs::u8path(selected_model_).filename().u8string();
            prof.values = std::move(legacy);
        } else {
            user_ = std::move(legacy);
        }
        return warnings;
    }

    if (doc.contains("model") && doc["model"].is_string()) selected_model_ = doc["model"].get<std::string>();
    read_param_map(values, user_, warnings, /*skip_model*/ true);
    if (doc.contains("models")) {
        const json & models = doc["models"];
        if (!models.is_object()) {
            warnings.push_back("dropping saved model profiles: not an object");
        } else {
            for (auto it = models.begin(); it != models.end(); ++it) {
                if (!it.value().is_object()) {
                    warnings.push_back("dropping saved model profile '" + it.key() + "': not an object");
                    continue;
                }
                ModelProfile prof;
                if (it.value().contains("name") && it.value()["name"].is_string())
                    prof.name = it.value()["name"].get<std::string>();
                if (it.value().contains("auto_plan") && it.value()["auto_plan"].is_boolean())
                    prof.auto_plan = it.value()["auto_plan"].get<bool>();
                if (it.value().contains("values"))
                    read_param_map(it.value()["values"], prof.values, warnings, /*skip_model*/ true);
                if (!prof.values.empty() || prof.auto_plan.has_value()) models_[it.key()] = std::move(prof);
            }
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

    // Switch the active model first so any other keys in the same request apply to the new model's profile.
    if (std::find(reset.begin(), reset.end(), param_key::model) != reset.end()) {
        selected_model_.clear();
        launch_.erase(param_key::model);
    }
    if (values.contains(param_key::model)) {
        const ParamDesc * d = find_param(param_key::model);
        std::string s, err;
        RunConfig scratch;
        if (!d) {
            rejected[param_key::model] = "no such parameter";
        } else if (!value_to_param_string(values[param_key::model], s)) {
            rejected[param_key::model] = "expects a boolean, a number or a string";
        } else if (!d->set(scratch, s, err)) {
            rejected[param_key::model] = err;
        } else {
            selected_model_ = s;
            launch_.erase(param_key::model);
        }
    }

    const std::string active = active_model_locked();
    const std::string active_key = active.empty() ? "" : key_for_locked(active);
    for (const std::string & k : reset) {
        if (k == param_key::model) continue;
        launch_.erase(k);
        if (active.empty()) {
            user_.erase(k);
        } else if (const auto it = models_.find(active_key); it != models_.end()) {
            it->second.values.erase(k);
        }
    }
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (it.key() == param_key::model) continue;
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
        mutable_active_user_map_locked(active)[it.key()] = s;
        launch_.erase(it.key());
    }
    if (!active_key.empty()) prune_profile_locked(active_key);
    save_locked();
    return rejected;
}

json SettingsStore::restore_model(const std::string & model_path,
                                  const json & values,
                                  const std::function<bool(const std::string &)> & settable,
                                  std::optional<bool> auto_plan_opt) {
    json rejected = json::object();
    std::lock_guard<std::mutex> lk(m_);
    if (!launch_.count(param_key::model)) selected_model_ = model_path;
    const std::string key = key_for_locked(model_path);
    ModelProfile & prof = models_[key];
    prof.name = fs::u8path(model_path).filename().u8string();
    for (auto it = prof.values.begin(); it != prof.values.end();)
        it = settable(it->first) ? prof.values.erase(it) : std::next(it);
    if (values.is_object()) {
        for (auto it = values.begin(); it != values.end(); ++it) {
            if (!settable(it.key())) continue;
            const ParamDesc * d = find_param(it.key());
            std::string s, err;
            RunConfig scratch;
            if (!d) {
                rejected[it.key()] = "no such parameter";
            } else if (!value_to_param_string(it.value(), s)) {
                rejected[it.key()] = "expects a boolean, a number or a string";
            } else if (!d->set(scratch, s, err)) {
                rejected[it.key()] = err;
            } else {
                prof.values[it.key()] = s;
            }
        }
    }
    if (auto_plan_opt.has_value() && !launch_auto_plan_set_) prof.auto_plan = *auto_plan_opt;
    prune_profile_locked(key);
    save_locked();
    return rejected;
}

bool SettingsStore::forget_missing_model(const std::function<bool(const std::string &)> & exists) {
    std::lock_guard<std::mutex> lk(m_);
    if (launch_.count(param_key::model)) return false;
    // dt:srv.forget-missing
    if (selected_model_.empty() || exists(selected_model_)) return false;
    selected_model_.clear();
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
    if (!selected_model_.empty()) c.model_path = selected_model_;
    std::string err;
    for (const auto & kv : values)
        if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    if (const auto * u = active_user_map_locked())
        for (const auto & kv : *u)
            if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    for (const auto & kv : launch_)
        if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    return c;
}

RunConfig SettingsStore::operator_config_locked() const {
    RunConfig c = defaults_;
    if (!selected_model_.empty()) c.model_path = selected_model_;
    std::string err;
    if (const auto * u = active_user_map_locked())
        for (const auto & kv : *u)
            if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    for (const auto & kv : launch_)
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
    if (!selected_model_.empty()) c.model_path = selected_model_;
    std::string err;
    for (const auto & kv : plan_)
        if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    if (const auto * u = active_user_map_locked())
        for (const auto & kv : *u)
            if (const ParamDesc * d = find_param(kv.first)) d->set(c, kv.second, err);
    for (const auto & kv : launch_)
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
    const auto * u = active_user_map_locked();
    // dt:srv.api-think
    if (!launch_.count("think") && (!u || !u->count("think"))) c.think = true;
    return c;
}

std::vector<std::string> SettingsStore::operator_keys() const {
    std::lock_guard<std::mutex> lk(m_);
    std::set<std::string> keys;
    for (const auto & kv : launch_)
        keys.insert(kv.first);
    if (const auto * u = active_user_map_locked())
        for (const auto & kv : *u)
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
    const std::string active = active_model_locked();
    if (!active.empty()) {
        const auto it = models_.find(key_for_locked(active));
        if (it != models_.end() && it->second.auto_plan.has_value()) return *it->second.auto_plan;
    }
    return auto_plan_set_ ? auto_plan_ : fallback;
}

void SettingsStore::set_auto_plan(bool on) {
    std::lock_guard<std::mutex> lk(m_);
    launch_auto_plan_set_ = false;
    const std::string active = active_model_locked();
    if (!active.empty()) {
        ModelProfile & prof = models_[key_for_locked(active)];
        prof.name = fs::u8path(active).filename().u8string();
        prof.auto_plan = on;
    } else {
        auto_plan_set_ = true;
        auto_plan_ = on;
    }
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
    json doc = {{"version", k_settings_version}, {"values", serialize_param_map(user_)}};
    if (!selected_model_.empty()) doc["model"] = selected_model_;
    if (auto_plan_set_) doc["auto_plan"] = auto_plan_;
    if (!models_.empty()) {
        json models = json::object();
        for (const auto & [k, prof] : models_) {
            if (prof.values.empty() && !prof.auto_plan.has_value()) continue;
            json p = {{"values", serialize_param_map(prof.values)}};
            if (!prof.name.empty()) p["name"] = prof.name;
            if (prof.auto_plan.has_value()) p["auto_plan"] = *prof.auto_plan;
            models[k] = std::move(p);
        }
        if (!models.empty()) doc["models"] = std::move(models);
    }
    if (!folders_.models_dir.empty() || !folders_.scan_dirs.empty())
        doc["model_folders"] = {{"models_dir", folders_.models_dir}, {"scan_dirs", folders_.scan_dirs}};
    if (!recent_.empty()) doc["recent_models"] = recent_;

    // Best effort, like every save here: a file that cannot be written keeps the previous one.
    std::string err;
    write_file_atomic(path_, doc.dump(2) + "\n", false, err);
}

} // namespace bmoe::server
