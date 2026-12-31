#include "installed_packs.h"

#include "bmoe/version.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace bmoe::frontend {

bool is_pack_id(const std::string & id) {
    if (id.empty() || id.size() > 32 || id[0] == '-') return false;
    for (const char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

std::string backends_root(const std::string & data_dir) {
    return (fs::u8path(data_dir) / "backends").u8string();
}

std::vector<std::string> backend_pack_dirs(const std::string & backends_root) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(backends_root), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string();
        if (name.empty() || name[0] == '.') continue;
        std::error_code tec;
        // A link to a folder elsewhere is not a pack this server installed.
        if (!it->is_directory(tec) || it->is_symlink(tec)) continue;
        out.push_back(it->path().u8string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool read_pack_marker(const std::string & pack_dir, InstalledPack & out) {
    std::ifstream in(fs::u8path(pack_dir) / k_pack_marker, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    try {
        const json j = json::parse(ss.str());
        if (!j.is_object() || !j.contains("id") || !j["id"].is_string()) return false;
        out.id = j["id"].get<std::string>();
        out.version = j.value("version", "");
        out.sha256 = j.value("sha256", "");
    } catch (const std::exception &) {
        return false;
    }
    return is_pack_id(out.id);
}

bool write_pack_marker(const std::string & pack_dir, const InstalledPack & pack, std::string & err) {
    std::ofstream out(fs::u8path(pack_dir) / k_pack_marker, std::ios::binary | std::ios::trunc);
    out << json{{"id", pack.id}, {"version", pack.version}, {"sha256", pack.sha256}}.dump(2) << "\n";
    if (!out) {
        err = "could not write the pack's " + std::string(k_pack_marker);
        return false;
    }
    return true;
}

std::vector<InstalledPack> installed_packs(const std::string & backends_root) {
    std::vector<InstalledPack> out;
    for (const std::string & dir : backend_pack_dirs(backends_root)) {
        InstalledPack p;
        // The folder is named after the pack it holds; a marker that says otherwise is not believed.
        if (read_pack_marker(dir, p) && p.id == fs::u8path(dir).filename().u8string()) out.push_back(p);
    }
    return out;
}

bool pack_matches_engine(const std::string & pack_version, const std::string & engine_version) {
    return !pack_version.empty() && pack_version == engine_version;
}

std::vector<std::string> loadable_pack_dirs(const std::string & backends_root,
                                            const std::string & engine_version,
                                            std::vector<std::string> * skipped) {
    std::vector<std::string> out;
    for (const std::string & dir : backend_pack_dirs(backends_root)) {
        InstalledPack p;
        if (read_pack_marker(dir, p) && !pack_matches_engine(p.version, engine_version)) {
            if (skipped)
                skipped->push_back(fs::u8path(dir).filename().u8string() + " (" +
                                   (p.version.empty() ? "no release named" : p.version) + ")");
            continue;
        }
        out.push_back(dir);
    }
    return out;
}

std::vector<std::string> packs_to_load(const std::string & data_dir) {
    if (data_dir.empty()) return {};
    std::vector<std::string> other_release;
    std::vector<std::string> dirs = loadable_pack_dirs(backends_root(data_dir), version(), &other_release);
    for (const std::string & p : other_release)
        std::fprintf(stderr,
                     "warning: backend pack %s is not this release's (%s) and is not loaded: install it again "
                     "from Settings\n",
                     p.c_str(), version());
    return dirs;
}

void prepare_backend_modules(const std::vector<std::string> & module_paths) {
#if defined(_WIN32)
    // Loaded with its own folder searched for what it links (the vendor runtime the pack carries),
    // and kept loaded: ggml's own load of the same path then finds it in the process.
    for (const std::string & p : module_paths) {
        const fs::path path = fs::u8path(p);
        std::fprintf(stderr, "bmoe: preloading backend pack module %s ...\n", path.filename().u8string().c_str());
        std::fflush(stderr);
        LoadLibraryExW(path.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
#else
    (void) module_paths;
#endif
}

} // namespace bmoe::frontend
