// The Hugging Face cache, as huggingface_hub (and every tool that downloads through it) lays it out:
//
//   <hub>/models--<owner>--<name>/refs/main                  the commit `main` was at
//                                /snapshots/<commit>/x.gguf  the file by its name, a link to
//                                /blobs/<hash>               its bytes, or a link on to
//   <hub>/blobs/<xx>/<hash>                                  the bytes, where repositories share them
//
// (Where links cannot be made, as on most Windows machines, a snapshot holds the files themselves.)
// The layout's rules, once: where its models are for the folder scan (model_files.h), where a link
// in it may lead for the confinement (access.h), and that its files are never deleted one by one
// (model_delete.h). Where the cache is on this machine is frontend/user_dirs.h's answer.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace bmoe::server {

// The repository a path inside a snapshot belongs to, read from the path alone: its id
// ("unsloth/Qwen3-GGUF") and its folder in the cache. An empty id for any other path.
struct HfCacheRepo {
    std::string id;
    std::filesystem::path dir;
};
HfCacheRepo hf_cache_repo(const std::filesystem::path & path);

// The id of the repository `file` is cached from, "" when it is not in the cache: hf_cache_repo() of
// where its folder really is, whatever link it was reached through. The file's own link is not
// followed, since it leads to a blob, which has no name.
std::string hf_cached_repo_id(const std::filesystem::path & file);

// The folders inside `dir` that hold a cached repository's files, relative to `dir` with '/', where
// `dir` is the cache itself, one repository's folder or its `snapshots`: each commit's folder and the
// ones directly inside it (a quantization's split set). The commit `main` is at comes first, so a
// file two commits share is listed from that one. Empty when `dir` is none of these. A folder that
// is a link is not entered, as in the scan this serves.
std::vector<std::string> hf_snapshot_folders(const std::filesystem::path & dir);

// Whether `target`, a canonical path, is where the cache that `link` is in keeps its bytes: the
// repository's own blobs or the ones its cache shares. `link` is the canonical folder plus the name.
bool hf_cache_blob(const std::filesystem::path & link, const std::filesystem::path & target);

} // namespace bmoe::server
