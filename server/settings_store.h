// The server's configuration, in layers.
//
//   server defaults  <  plan  <  user  <  launch flags
//
// Each layer holds parameter values as the strings the parameter table reads, keyed by parameter
// key, and the config is rebuilt by applying them in that order onto the defaults. Keeping the
// layers apart instead of one mutable RunConfig is what lets the UI say where a value came from,
// lets an improved default reach a user who never touched that knob, and gives the planner its
// pinned set: the launch and user layers are the operator's, and a plan never overrides them.
//
// Only the user layer is persisted (settings.json in the data directory). Launch flags hold for
// the process that was given them, over a value saved by an earlier run: a model or context typed
// at start is the one that loads. Setting the same key from the UI moves it to the user layer.
#pragma once

#include "json_util.h"

#include "bmoe/config.h"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace bmoe::server {

class SettingsStore {
public:
    SettingsStore(RunConfig defaults, std::string path);

    // Read settings.json. Keys this build does not know, and values that no longer parse, are
    // dropped and described in the returned warnings rather than failing the start.
    std::vector<std::string> load();

    void set_launch_values(std::map<std::string, std::string> values);

    // Set `values` in the user layer and remove `reset` from every operator layer. Returns
    // {key: reason} for values that did not parse; those are left out. Persists.
    json apply(const json & values, const std::vector<std::string> & reset);

    // Replace the plan layer and remember the decisions behind it. `model` is the file the plan was
    // made for: its values (layer counts, tensor overrides, a device split, a cache budget) are
    // placement for that file on this machine, so the layer is in force only while the other layers
    // name that same model, and a load of another model, Auto on or off, never opens with them (#718).
    void apply_plan(std::map<std::string, std::string> values, json decisions, std::string model);
    // Drop the plan layer: a plan that could not be made leaves no earlier plan in force.
    void clear_plan();

    // What config() would build with `values` as the plan layer: the settings a load of another plan
    // runs, before that plan is applied.
    RunConfig config_with_plan(const std::map<std::string, std::string> & values) const;

    // The model the user layer names is what a load opens and what a Plan page measures for while
    // nothing is loaded. One whose file is gone - deleted through the server, or removed from
    // outside it - names neither, and a page offering to measure the machine "for" it describes a
    // model that is not there. Drops it from the user layer when `exists` says the file is gone, and
    // says whether it did. A model the server was LAUNCHED with is the operator's word for this run
    // and is never dropped: the load then says the file is missing.
    bool forget_missing_model(const std::function<bool(const std::string &)> & exists);

    RunConfig config() const;
    // The configuration with the plan layer left out (defaults < user < launch): what a plan is
    // made from and measured against. A plan made from the config that holds the previous plan
    // would see its own earlier choices as already there, leave them out of its values, and
    // apply_plan would then drop them along with the layer it replaces.
    RunConfig planning_config() const;
    // The configuration an API request starts from. A client that says nothing about thinking gets
    // it on, the model's own behaviour and what a llama.cpp server answers, unless the person set
    // `think`: the off default is for the apps' conversations, which do not come through the API
    // routes, and an agent that never asks would otherwise lose its reasoning (#448).
    RunConfig api_config() const;
    const RunConfig & defaults() const { return defaults_; }
    std::vector<std::string> operator_keys() const; // launch + user: what a plan must not touch
    // The keys the server was launched with. A client's "reset everything I set" leaves them: they
    // are the operator's choice for this run, not a value saved from a form.
    std::vector<std::string> launch_keys() const;
    json plan_decisions() const; // null where no plan layer is in force

    // Whether every load plans first. A server setting, not an engine parameter, so it lives beside
    // the values rather than in the table. `fallback` is the answer until someone sets it. Layered as
    // the values are: what the server was launched with (--auto, --no-auto) holds for this run over
    // the saved choice and is never saved; a person's choice is saved and replaces it.
    bool auto_plan(bool fallback) const;
    void set_auto_plan(bool on); // persists, and drops the launch layer's
    void set_launch_auto_plan(bool on);

    // The folders a person chose for models: where downloads land ("" for the server's default,
    // <data dir>/models) and the other folders listed beside it. Server settings like auto_plan;
    // what the server was launched with (--models-dir, --scan-dir) is added over them at start.
    struct ModelFolders {
        std::string models_dir;
        std::vector<std::string> scan_dirs;
    };
    ModelFolders model_folders() const;
    void set_model_folders(ModelFolders f); // persists

    // The models loaded here, newest first, at most k_recent_models: what a model list shows first
    // when it is folded. One small write a load, never a turn's.
    static constexpr size_t k_recent_models = 6;
    std::vector<std::string> recent_models() const;
    void note_loaded(const std::string & model_path); // persists

private:
    RunConfig build_locked() const;
    // defaults < user < launch: the configuration with no plan layer.
    RunConfig operator_config_locked() const;
    bool plan_in_force_locked(const RunConfig & operator_config) const;
    void save_locked() const;

    mutable std::mutex m_;
    const RunConfig defaults_;
    const std::string path_;
    std::map<std::string, std::string> plan_, launch_, user_;
    json decisions_ = nullptr;
    std::string plan_model_; // the model the plan layer was made for
    bool auto_plan_set_ = false;
    bool auto_plan_ = false;
    bool launch_auto_plan_set_ = false;
    bool launch_auto_plan_ = false;
    ModelFolders folders_;
    std::vector<std::string> recent_;
};

} // namespace bmoe::server
