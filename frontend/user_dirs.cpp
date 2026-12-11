// The one place a front-end reads where a person's folders are: the known folders on Windows, and
// on POSIX the environment entries that name them (HOME, XDG_DATA_HOME, XDG_CONFIG_HOME).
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

std::string records_dir(const std::string & data_dir) {
    return data_dir.empty() ? std::string() : (fs::u8path(data_dir) / "routing").u8string();
}

} // namespace bmoe::frontend
