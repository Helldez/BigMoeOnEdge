#include "model_delete.h"

#include "download_policy.h"
#include "hf_cache.h"
#include "model_files.h"

#include <filesystem>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

// What a file of a set being deleted is renamed to first: not a gguf name, so no scan lists it.
constexpr const char * k_tombstone_suffix = ".deleting";

} // namespace

bool find_model_to_delete(
    const std::string & models_dir, const std::string & rel, ModelDeletion & out, bool & not_found, std::string & err) {
    out = {};
    not_found = false;
    const std::vector<ModelFiles> listed = scan_model_files(models_dir);
    for (const ModelFiles & m : listed) {
        // Matched against the listing, so `rel` is never a path here. The file there is a link, and
        // its bytes may be another commit's or another program's too: deleting it would free
        // nothing and leave the cache saying the model is there.
        if ((m.folder.empty() ? m.first : m.folder + "/" + m.first) != rel) continue;
        const std::string repo = hf_cached_repo_id(fs::u8path(models_dir) / fs::u8path(m.folder) / fs::u8path(m.first));
        if (repo.empty()) break;
        err = repo + " is in the Hugging Face cache, which other programs share: delete it with Hugging Face's own "
                     "tool (hf cache)";
        return false;
    }
    const size_t slash = rel.find('/');
    const std::string folder = slash == std::string::npos ? "" : rel.substr(0, slash);
    const std::string name = slash == std::string::npos ? rel : rel.substr(slash + 1);
    if (models_dir.empty() || !is_plain_file_name(name) ||
        (slash != std::string::npos && !is_plain_file_name(folder))) {
        err = "a model is named as the listing names it: its file, or its folder and file";
        return false;
    }
    for (const ModelFiles & m : listed) {
        if (m.folder != folder || m.first != name) continue;
        const fs::path base = folder.empty() ? fs::u8path(models_dir) : fs::u8path(models_dir) / fs::u8path(folder);
        out.folder = folder;
        for (const std::string & f : m.files) {
            out.names.push_back(f);
            out.paths.push_back((base / fs::u8path(f)).u8string());
        }
        return true;
    }
    not_found = true;
    err = "no model " + rel + " in the models folder";
    return false;
}

bool deletion_touches(const ModelDeletion & d, const std::string & loaded) {
    if (loaded.empty()) return false;
    for (const std::string & p : d.paths) {
        std::error_code ec;
        if (fs::equivalent(fs::u8path(p), fs::u8path(loaded), ec) && !ec) return true;
    }
    return false;
}

bool delete_model_files(const std::string & models_dir, const ModelDeletion & d, uint64_t & freed, std::string & err) {
    freed = 0;
    // Two steps, so a set is deleted whole or not at all: every file is first renamed out of the
    // set (a name the scan does not list), which is what fails where a file is held open (Windows),
    // and only once all have moved is anything removed. A rename that fails puts the ones before it
    // back.
    struct Moved {
        fs::path from, to;
        uint64_t bytes;
    };
    std::vector<Moved> moved;
    const auto undo = [&moved] {
        for (const Moved & m : moved) {
            std::error_code e;
            fs::rename(m.to, m.from, e);
        }
    };
    for (const std::string & p : d.paths) {
        const fs::path path = fs::u8path(p);
        std::error_code ec;
        // symlink_status: a link is moved and removed as the link, never followed.
        const fs::file_status st = fs::symlink_status(path, ec);
        if (ec || !fs::exists(st)) continue;
        if (fs::is_directory(st)) {
            undo();
            err = path.filename().u8string() + " is a directory, not a model file; nothing was deleted";
            return false;
        }
        std::error_code size_ec;
        const auto size = fs::is_regular_file(st) ? fs::file_size(path, size_ec) : 0;
        fs::path tomb = path;
        tomb += k_tombstone_suffix;
        fs::rename(path, tomb, ec);
        if (ec) {
            undo();
            err = "could not delete " + path.filename().u8string() + ": " + ec.message() + "; nothing was deleted";
            return false;
        }
        moved.push_back({path, tomb, size_ec ? 0 : (uint64_t) size});
    }
    std::vector<std::string> left;
    for (const Moved & m : moved) {
        std::error_code ec;
        if (fs::remove(m.to, ec) && !ec)
            freed += m.bytes;
        else
            left.push_back(m.to.filename().u8string());
    }
    if (!left.empty()) {
        err = "could not remove ";
        for (size_t i = 0; i < left.size(); ++i)
            err += (i ? ", " : "") + left[i];
        err += " from the models folder; delete them by hand";
        return false;
    }
    // The folder a split set was downloaded into goes with it, but only once nothing else is in
    // it: remove() refuses a folder that is not empty, which is the check.
    if (!d.folder.empty()) {
        std::error_code ec;
        const fs::path folder = fs::u8path(models_dir) / fs::u8path(d.folder);
        if (!fs::is_symlink(folder, ec)) fs::remove(folder, ec);
    }
    return true;
}

} // namespace bmoe::server
