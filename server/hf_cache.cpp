#include "hf_cache.h"

#include "fs_util.h"

#include <algorithm>
#include <fstream>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

constexpr const char * k_repo_prefix = "models--";
constexpr const char * k_separator = "--";
constexpr const char * k_snapshots = "snapshots";
constexpr const char * k_blobs = "blobs";

bool is_repo_name(const std::string & name) {
    const std::string prefix = k_repo_prefix;
    return name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0;
}

// The names of the folders directly in `dir`, sorted; a link to a folder is not one.
std::vector<std::string> folders_in(const fs::path & dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if (!it->is_symlink(e) && it->is_directory(e)) out.push_back(it->path().filename().u8string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

void add_snapshots(const fs::path & repo, const std::string & prefix, std::vector<std::string> & out) {
    std::string main;
    std::ifstream(repo / "refs" / "main") >> main;
    std::vector<std::string> commits = folders_in(repo / k_snapshots);
    std::stable_partition(commits.begin(), commits.end(), [&](const std::string & c) { return c == main; });
    for (const std::string & c : commits) {
        out.push_back(prefix + c);
        for (const std::string & sub : folders_in(repo / k_snapshots / fs::u8path(c)))
            out.push_back(prefix + c + "/" + sub);
    }
}

} // namespace

HfCacheRepo hf_cache_repo(const fs::path & path) {
    fs::path dir;
    std::string repo;
    for (const fs::path & part : path.lexically_normal()) {
        const std::string name = part.u8string();
        if (!repo.empty() && name == k_snapshots) {
            std::string id = repo.substr(std::string(k_repo_prefix).size());
            const std::string sep = k_separator;
            for (size_t at; (at = id.find(sep)) != std::string::npos;)
                id.replace(at, sep.size(), "/");
            return {id, dir};
        }
        dir /= part;
        repo = is_repo_name(name) ? name : "";
    }
    return {};
}

std::string hf_cached_repo_id(const fs::path & file) {
    std::error_code ec;
    const fs::path folder = fs::weakly_canonical(file.parent_path(), ec);
    return ec ? "" : hf_cache_repo(folder / file.filename()).id;
}

std::vector<std::string> hf_snapshot_folders(const fs::path & dir) {
    std::vector<std::string> out;
    // Where the folder really is: a person may have added a link to it under another name.
    std::error_code ec;
    fs::path base = fs::weakly_canonical(dir, ec);
    if (ec) return out;
    if (!base.has_filename()) base = base.parent_path(); // a trailing separator
    const std::string slash = "/";
    if (base.filename().u8string() == k_snapshots && is_repo_name(base.parent_path().filename().u8string())) {
        add_snapshots(base.parent_path(), "", out);
    } else if (is_repo_name(base.filename().u8string())) {
        add_snapshots(base, k_snapshots + slash, out);
    } else {
        for (const std::string & name : folders_in(base))
            if (is_repo_name(name)) add_snapshots(base / fs::u8path(name), name + slash + k_snapshots + slash, out);
    }
    return out;
}

bool hf_cache_blob(const fs::path & link, const fs::path & target) {
    const HfCacheRepo repo = hf_cache_repo(link);
    return !repo.id.empty() &&
           (is_under_folder(target, repo.dir / k_blobs) || is_under_folder(target, repo.dir.parent_path() / k_blobs));
}

} // namespace bmoe::server
