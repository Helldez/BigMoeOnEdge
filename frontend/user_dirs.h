// What every front-end (bmoe-cli, bmoe-server, the desktop app) asks the operating system the same way:
// where a person's data, configuration and home folders are. One answer, so the folder one of them keeps a model's
// measurements in is the folder the others read them from (bmoe/model_records.h). No engine in it.
#pragma once

#include <string>

namespace bmoe::frontend {

// Per-user data directory for settings, downloaded models and each model's measurements (created on
// first use): %LOCALAPPDATA%\BigMoeOnEdge, ~/Library/Application Support/BigMoeOnEdge, or
// $XDG_DATA_HOME/bigmoeonedge (~/.local/share/bigmoeonedge).
std::string default_data_dir();

// Where this person's configuration files go ($XDG_CONFIG_HOME or ~/.config on Linux, ~/Library on
// macOS, the local application data folder on Windows), or "" when there is none: where an init
// system reads a per-user service from.
std::string user_config_dir();

// The signed-in user's home folder, or "" when there is none (a phone app's sandbox has no such
// thing a person edits): where the settings files of other programs live.
std::string home_dir();

// Where each model's measurements are kept inside a data directory (bmoe/model_records.h).
std::string records_dir(const std::string & data_dir);

} // namespace bmoe::frontend
