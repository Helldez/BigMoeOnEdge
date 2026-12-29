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
    case FileRole::Adapter:
        return "adapter";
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
constexpr const char * k_adapter_type = "adapter";
constexpr const char * k_model_type = "model";

// Name conventions for companion files, for ordering only (file_role_hint).
constexpr const char * k_projector_name_mark = "mmproj";
constexpr const char * k_adapter_name_word = "lora";
constexpr const char * k_draft_name_prefixes[] = {"mtp-", "dflash-", "draft-"};

} // namespace

FileRole file_role(const GgufHeaderFacts & h) {
    if (!h.ok) return FileRole::Unknown;
    if (h.type == k_projector_type || h.arch == k_projector_arch) return FileRole::Projector;
    if (h.type == k_adapter_type) return FileRole::Adapter;
    if (!h.type.empty() && h.type != k_model_type) return FileRole::Other;
    if (h.n_block <= 0) return FileRole::Other;
    if (h.reads_target || h.n_nextn >= h.n_block) return FileRole::Draft;
    // A split set's first file need not hold its lowest block, so only a whole file is read this way.
    const bool heads_only = h.n_nextn > 0 && h.split_count <= 1 && h.first_block >= h.n_block - h.n_nextn;
    return heads_only ? FileRole::Draft : FileRole::Model;
}

std::string name_key(const std::string & name) {
    std::string k;
    for (char c : name)
        if (std::isalnum((unsigned char) c)) k += (char) std::tolower((unsigned char) c);
    return k;
}

std::vector<std::string> name_words(const std::string & name) {
    std::vector<std::string> words(1);
    for (char c : name) {
        if (std::isalnum((unsigned char) c))
            words.back() += (char) std::tolower((unsigned char) c);
        else if (!words.back().empty())
            words.emplace_back();
    }
    if (words.back().empty()) words.pop_back();
    return words;
}

bool one_model_name(const std::string & a, const std::string & b) {
    const std::vector<std::string> x = name_words(a), y = name_words(b);
    if (x.empty() || y.empty()) return false;
    if (name_key(a) == name_key(b)) return true;
    const std::vector<std::string> & shorter = x.size() < y.size() ? x : y;
    const std::vector<std::string> & longer = x.size() < y.size() ? y : x;
    if (!std::equal(shorter.begin(), shorter.end(), longer.begin())) return false;
    // What the longer name adds is a variant of the model (a tuning, a quantization recipe), never a
    // number going on from the shorter one's last word: "Qwen3" names another model than "Qwen3.6".
    const std::string & added = longer[shorter.size()];
    return !std::all_of(added.begin(), added.end(), [](unsigned char c) { return std::isdigit(c); });
}

namespace {

// The weights a draft reads with the model's own: the same vocabulary at the same hidden width.
bool shares_vocabulary(const GgufHeaderFacts & model, const GgufHeaderFacts & draft) {
    return model.n_vocab > 0 && model.n_embd > 0 && draft.n_vocab == model.n_vocab &&
           draft.vocab_hash == model.vocab_hash && draft.n_embd == model.n_embd;
}

// What a projector writes is as wide as what the model reads: the pair's only contract, and what the
// library checks when it loads them. And it encodes an input the engine reads: one that does not would
// only cost its memory. Fitting is not belonging: models of one width are many (three families at 2048
// on one phone), so a fit lets a person choose the pair, and a load takes it alone only where the files
// also say the two are one model (projector_for).
bool projector_fits(const GgufHeaderFacts & model, const GgufHeaderFacts & file) {
    return file_role(file) == FileRole::Projector && file.reads_media && file.n_embd > 0 && file.n_embd == model.n_embd;
}

// Every other model in the folder is this one (other quantizations, other conversions of it): a folder
// of one model, where whatever projector sits beside it was put there for it.
bool alone_in_folder(const GgufHeaderFacts & model, const std::vector<CompanionFile> & folder) {
    for (const CompanionFile & f : folder)
        if (file_role(f.header) == FileRole::Model && !one_model_name(model.name, f.header.name)) return false;
    return true;
}

std::string projector_for(const GgufHeaderFacts & model, const std::vector<CompanionFile> & folder) {
    // The ones that name the model where any do; else, in a folder of this model alone, every one that fits.
    std::vector<const CompanionFile *> fit, named;
    for (const CompanionFile & f : folder) {
        if (!projector_fits(model, f.header)) continue;
        fit.push_back(&f);
        if (one_model_name(model.name, f.header.name)) named.push_back(&f);
    }
    const std::vector<const CompanionFile *> & pool = !named.empty()                   ? named
                                                      : alone_in_folder(model, folder) ? fit
                                                                                       : named;
    if (pool.empty()) return "";
    // One projector in several precisions (one name among them): the smallest. Different ones that all
    // belong: the person's choice.
    const CompanionFile * pick = pool.front();
    for (const CompanionFile * f : pool) {
        if (name_key(f->header.name) != name_key(pick->header.name)) return "";
        if (f->bytes < pick->bytes) pick = f;
    }
    return pick->path;
}

} // namespace

bool companion_fits(CompanionKind kind, const GgufHeaderFacts & model, const GgufHeaderFacts & file) {
    if (!file.ok || model.n_block <= 0) return false;
    const FileRole role = file_role(file);
    switch (kind) {
    case CompanionKind::Drafter:
        return role == FileRole::Draft && shares_vocabulary(model, file) && file.reads_target &&
               file.target_layer_max >= 0 && file.target_layer_max < model.n_block;
    case CompanionKind::DraftHead:
        return role == FileRole::Draft && shares_vocabulary(model, file) && !file.reads_target &&
               file.arch == model.arch;
    case CompanionKind::Projector:
        return projector_fits(model, file);
    case CompanionKind::Adapter:
        return role == FileRole::Adapter && file.arch == model.arch;
    case CompanionKind::None:
        break;
    }
    return false;
}

bool draft_of_another(const GgufHeaderFacts & model, const GgufHeaderFacts & file) {
    if (file_role(model) != FileRole::Model || file_role(file) != FileRole::Draft) return false;
    if (model.n_vocab <= 0 || file.n_vocab <= 0 || model.n_embd <= 0 || file.n_embd <= 0) return false;
    if (!shares_vocabulary(model, file)) return true;
    return file.reads_target ? file.target_layer_max >= model.n_block : file.arch != model.arch;
}

std::string
companion_for(CompanionKind kind, const GgufHeaderFacts & model, const std::vector<CompanionFile> & folder) {
    // dt:srv.load.companion
    if (kind == CompanionKind::Adapter) return "";
    if (kind == CompanionKind::Projector) return projector_for(model, folder);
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

std::string companion_used(CompanionKind kind,
                           const GgufHeaderFacts & model,
                           const CompanionFile & named,
                           const std::vector<CompanionFile> & folder) {
    // dt:srv.load.companion-named
    if (!named.path.empty() && companion_fits(kind, model, named.header)) return named.path;
    return companion_for(kind, model, folder);
}

FileRole file_role_hint(const std::string & name) {
    const size_t slash = name.find_last_of('/');
    const std::string base = lower(slash == std::string::npos ? name : name.substr(slash + 1));
    if (base.find(k_projector_name_mark) != std::string::npos) return FileRole::Projector;
    // A word of the name, not letters inside one ("Explorator").
    for (size_t at = base.find(k_adapter_name_word); at != std::string::npos;
         at = base.find(k_adapter_name_word, at + 1)) {
        const size_t end = at + std::char_traits<char>::length(k_adapter_name_word);
        const bool starts = at == 0 || !std::isalnum((unsigned char) base[at - 1]);
        if (starts && (end == base.size() || !std::isalnum((unsigned char) base[end]))) return FileRole::Adapter;
    }
    for (const char * p : k_draft_name_prefixes)
        if (base.compare(0, std::char_traits<char>::length(p), p) == 0) return FileRole::Draft;
    return FileRole::Model;
}

} // namespace bmoe::server
