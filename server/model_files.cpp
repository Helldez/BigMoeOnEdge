#include "model_files.h"

#include "hf_cache.h"
#include "text_util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>

namespace bmoe::server {

namespace {

bool ends_with_nocase(const std::string & s, const char * suffix) {
    const std::string suf(suffix);
    if (s.size() < suf.size()) return false;
    for (size_t i = 0; i < suf.size(); ++i)
        if (std::tolower((unsigned char) s[s.size() - suf.size() + i]) != suf[i]) return false;
    return true;
}

// Five decimal digits at `at`, as an int; -1 when they are not.
int five_digits(const std::string & s, size_t at) {
    if (at + 5 > s.size()) return -1;
    int v = 0;
    for (size_t i = at; i < at + 5; ++i) {
        if (!std::isdigit((unsigned char) s[i])) return -1;
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

} // namespace

bool is_gguf_name(const std::string & name) {
    return ends_with_nocase(name, ".gguf");
}

bool parse_shard_name(const std::string & name, ShardName & out) {
    // "-NNNNN-of-NNNNN.gguf" is 20 characters, after a stem of at least one.
    static constexpr size_t tail = 20;
    if (name.size() <= tail || !is_gguf_name(name)) return false;
    const size_t b = name.size() - tail;
    const auto at = [&](size_t i, char c) { return std::tolower((unsigned char) name[b + i]) == c; };
    if (!at(0, '-') || !at(6, '-') || !at(7, 'o') || !at(8, 'f') || !at(9, '-')) return false;
    const int index = five_digits(name, b + 1);
    const int count = five_digits(name, b + 10);
    if (index < 1 || count < 1 || index > count) return false;
    out.stem = name.substr(0, b);
    out.index = index;
    out.count = count;
    return true;
}

std::string shard_file_name(const std::string & stem, int index, int count) {
    char tail[32];
    std::snprintf(tail, sizeof(tail), "-%05d-of-%05d.gguf", index, count);
    return stem + tail;
}

std::vector<ModelFiles> group_model_files(const std::vector<std::string> & names) {
    struct Set {
        int count = 1;
        std::map<int, std::string> present;
    };
    // Keyed by the first file's name: a set and its shards meet under one key, and the listing
    // comes out sorted by what a person reads.
    std::map<std::string, Set> sets;
    for (const std::string & name : names) {
        if (!is_gguf_name(name)) continue;
        ShardName sh;
        if (parse_shard_name(name, sh)) {
            Set & s = sets[shard_file_name(sh.stem, 1, sh.count)];
            s.count = sh.count;
            s.present[sh.index] = name;
        } else {
            sets[name].present[1] = name;
        }
    }
    std::vector<ModelFiles> out;
    for (auto & kv : sets) {
        ModelFiles m;
        // The name on disk where shard 1 is there (its case may differ from the canonical one).
        const auto one = kv.second.present.find(1);
        m.first = one != kv.second.present.end() ? one->second : kv.first;
        m.count = kv.second.count;
        for (auto & f : kv.second.present)
            m.files.push_back(f.second);
        out.push_back(std::move(m));
    }
    return out;
}

namespace {

// The names of the regular files directly in `where`: what grouping into models starts from.
std::vector<std::string> file_names_in(const std::filesystem::path & where) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto & ent : std::filesystem::directory_iterator(where, ec))
        if (ent.is_regular_file(ec)) names.push_back(ent.path().filename().u8string());
    return names;
}

} // namespace

FileStamp file_stamp(const std::string & path) {
    const std::filesystem::path p = std::filesystem::u8path(path);
    std::error_code ec;
    FileStamp s;
    s.name = p.filename().u8string();
    const auto size = std::filesystem::file_size(p, ec);
    s.size = ec ? 0 : (uint64_t) size;
    const auto mtime = std::filesystem::last_write_time(p, ec);
    s.mtime = ec ? 0 : (long long) mtime.time_since_epoch().count();
    return s;
}

std::vector<FileStamp> model_set_stamp(const std::string & path) {
    namespace fs = std::filesystem;
    const fs::path p = fs::u8path(path);
    const std::string name = p.filename().u8string();
    for (const ModelFiles & m : group_model_files(file_names_in(p.parent_path()))) {
        if (m.first != name) continue;
        std::vector<FileStamp> out;
        for (const std::string & f : m.files)
            out.push_back(file_stamp((p.parent_path() / fs::u8path(f)).u8string()));
        return out;
    }
    // Not the first file of a model the folder makes (a lone shard, a missing file): itself alone.
    return {file_stamp(path)};
}

std::vector<ModelFiles> scan_model_files(const std::string & dir) {
    namespace fs = std::filesystem;
    std::vector<ModelFiles> out;
    const auto add_folder = [&out](const fs::path & where, const std::string & folder) {
        for (ModelFiles & m : group_model_files(file_names_in(where))) {
            m.folder = folder;
            out.push_back(std::move(m));
        }
    };
    const fs::path base = fs::u8path(dir);
    add_folder(base, "");
    std::vector<std::string> subs;
    std::error_code ec;
    for (const auto & ent : fs::directory_iterator(base, ec)) {
        // is_symlink first: is_directory follows a link, and a link is how a scan loops or leaves.
        std::error_code e;
        if (ent.is_symlink(e) || !ent.is_directory(e)) continue;
        subs.push_back(ent.path().filename().u8string());
    }
    std::sort(subs.begin(), subs.end());
    // A Hugging Face cache keeps its models deeper: its own folders are added to the ones directly
    // here, and one that is both (a commit, where `dir` is a repository's snapshots) is read once.
    for (std::string & folder : hf_snapshot_folders(base)) {
        const auto same = std::find(subs.begin(), subs.end(), folder);
        if (same != subs.end()) subs.erase(same);
        subs.push_back(std::move(folder));
    }
    for (const std::string & sub : subs)
        add_folder(base / fs::u8path(sub), sub);
    return out;
}

const char * file_role_name(FileRole r) {
    switch (r) {
    case FileRole::Model:
        return "model";
    case FileRole::Projector:
        return "projector";
    case FileRole::Draft:
        return "draft";
    case FileRole::Other:
        return "other";
    case FileRole::Unknown:
        break;
    }
    return "";
}

namespace {

// llama.cpp's multimodal projector files: `general.type` "mmproj" in every recent conversion, and
// the "clip" architecture, which is the projector format itself (older files carry no type).
constexpr const char * k_projector_type = "mmproj";
constexpr const char * k_projector_arch = "clip";
constexpr const char * k_model_type = "model";

// Name conventions for companion files, for ordering only (file_role_hint).
constexpr const char * k_projector_name_mark = "mmproj";
constexpr const char * k_draft_name_prefixes[] = {"mtp-", "dflash-", "draft-"};

} // namespace

FileRole file_role(const GgufHeaderFacts & h) {
    if (!h.ok) return FileRole::Unknown;
    if (h.type == k_projector_type || h.arch == k_projector_arch) return FileRole::Projector;
    if (!h.type.empty() && h.type != k_model_type) return FileRole::Other;
    if (h.n_block <= 0) return FileRole::Other;
    if (h.reads_target || h.n_nextn >= h.n_block) return FileRole::Draft;
    return FileRole::Model;
}

std::string name_key(const std::string & name) {
    std::string k;
    for (char c : name)
        if (std::isalnum((unsigned char) c)) k += (char) std::tolower((unsigned char) c);
    return k;
}

std::string projector_for(const GgufHeaderFacts & model, const std::vector<CompanionFile> & folder) {
    std::vector<const CompanionFile *> projectors;
    for (const CompanionFile & f : folder)
        if (file_role(f.header) == FileRole::Projector) projectors.push_back(&f);
    if (projectors.empty()) return "";
    const std::string want = name_key(model.name);
    // A projector whose header names a base model is that model's: when both sides carry a name
    // and the names differ, the two are never paired, however alone the projector is in the folder.
    // The folder's only projector goes with a model only where one of the two has no name to check.
    std::vector<const CompanionFile *> same, unnamed_side;
    for (const CompanionFile * p : projectors) {
        const std::string have = name_key(p->header.name);
        if (!want.empty() && !have.empty()) {
            if (have == want) same.push_back(p);
        } else {
            unnamed_side.push_back(p);
        }
    }
    if (same.size() == 1) return same.front()->path;
    if (same.size() > 1) return "";
    return unnamed_side.size() == 1 && projectors.size() == 1 ? unnamed_side.front()->path : "";
}

bool companion_fits(CompanionKind kind, const GgufHeaderFacts & model, const GgufHeaderFacts & file) {
    if (model.n_vocab <= 0 || model.n_embd <= 0 || model.n_block <= 0) return false;
    if (!file.ok || file_role(file) != FileRole::Draft) return false;
    if (file.n_vocab != model.n_vocab || file.vocab_hash != model.vocab_hash || file.n_embd != model.n_embd)
        return false;
    switch (kind) {
    case CompanionKind::Drafter:
        return file.reads_target && file.target_layer_max >= 0 && file.target_layer_max < model.n_block;
    case CompanionKind::DraftHead:
        return !file.reads_target && file.arch == model.arch;
    case CompanionKind::None:
        break;
    }
    return false;
}

std::string
companion_for(CompanionKind kind, const GgufHeaderFacts & model, const std::vector<CompanionFile> & folder) {
    // A model that carries its own head needs no file for it.
    if (kind == CompanionKind::DraftHead && model.n_nextn > 0) return "";
    const CompanionFile * pick = nullptr;
    for (const CompanionFile & f : folder) {
        if (!companion_fits(kind, model, f.header)) continue;
        if (pick) return ""; // two that fit: the person's choice
        pick = &f;
    }
    return pick ? pick->path : "";
}

FileRole file_role_hint(const std::string & name) {
    const size_t slash = name.find_last_of('/');
    const std::string base = lower(slash == std::string::npos ? name : name.substr(slash + 1));
    if (base.find(k_projector_name_mark) != std::string::npos) return FileRole::Projector;
    for (const char * p : k_draft_name_prefixes)
        if (base.compare(0, std::char_traits<char>::length(p), p) == 0) return FileRole::Draft;
    return FileRole::Model;
}

} // namespace bmoe::server
