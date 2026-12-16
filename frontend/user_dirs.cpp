// The one place a front-end reads where a person's folders are: the known folders on Windows, and
// on POSIX the environment entries that name them (HOME, XDG_DATA_HOME, XDG_CONFIG_HOME). The Hugging
// Face cache is named by its own entries everywhere (HF_HUB_CACHE, HF_HOME, XDG_CACHE_HOME).
#include "user_dirs.h"

#include <cstdlib>
#include <filesystem>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace fs = std::filesystem;

namespace bmoe::frontend {

namespace {

#if defined(_WIN32)
// A known folder of the signed-in user, UTF-8, or "" when the system names none.
std::string known_folder(REFKNOWNFOLDERID id) {
    PWSTR w = nullptr;
    std::string path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &w)) && w) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            path.resize((size_t) n - 1);
            WideCharToMultiByte(CP_UTF8, 0, w, -1, path.data(), n, nullptr, nullptr);
        }
    }
    CoTaskMemFree(w);
    return path;
}
#endif

// An environment entry that names a folder, UTF-8, with a leading ~ as the home folder; "" when unset.
std::string env_dir(const char * name, const std::string & home) {
#if defined(_WIN32)
    const wchar_t * w = _wgetenv(fs::path(name).c_str());
    const std::string v = w ? fs::path(w).u8string() : "";
#else
    const char * e = std::getenv(name);
    const std::string v = e ? e : "";
#endif
    const bool tilde = v == "~" || v.compare(0, 2, "~/") == 0 || v.compare(0, 2, "~\\") == 0;
    return tilde ? home + v.substr(1) : v;
}

} // namespace

std::string default_data_dir() {
#if defined(_WIN32)
    return (fs::u8path(known_folder(FOLDERID_LocalAppData)) / "BigMoeOnEdge").u8string();
#elif defined(__APPLE__)
    const char * home = std::getenv("HOME");
    return (fs::path(home ? home : ".") / "Library" / "Application Support" / "BigMoeOnEdge").u8string();
#else
    const char * xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && *xdg) return (fs::path(xdg) / "bigmoeonedge").u8string();
    const char * home = std::getenv("HOME");
    return (fs::path(home ? home : ".") / ".local" / "share" / "bigmoeonedge").u8string();
#endif
}

std::string user_config_dir() {
#if defined(_WIN32)
    return known_folder(FOLDERID_LocalAppData);
#elif defined(__APPLE__)
    const char * home = std::getenv("HOME");
    if (!home || !*home) return "";
    return (fs::path(home) / "Library").u8string();
#else
    const char * xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return xdg;
    const char * home = std::getenv("HOME");
    if (!home || !*home) return "";
    return (fs::path(home) / ".config").u8string();
#endif
}

std::string home_dir() {
#if defined(_WIN32)
    return known_folder(FOLDERID_Profile);
#elif defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    return "";
#else
    const char * home = std::getenv("HOME");
    return home ? home : "";
#endif
}

std::string hf_hub_dir() {
    const std::string home = home_dir();
    if (home.empty()) return "";
    const std::string hub = env_dir("HF_HUB_CACHE", home);
    if (!hub.empty()) return hub;
    const std::string hf = env_dir("HF_HOME", home);
    if (!hf.empty()) return (fs::u8path(hf) / "hub").u8string();
    const std::string xdg = env_dir("XDG_CACHE_HOME", home);
    const fs::path cache = xdg.empty() ? fs::u8path(home) / ".cache" : fs::u8path(xdg);
    return (cache / "huggingface" / "hub").u8string();
}

std::string records_dir(const std::string & data_dir) {
    return data_dir.empty() ? std::string() : (fs::u8path(data_dir) / "routing").u8string();
}

} // namespace bmoe::frontend
