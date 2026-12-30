#include "model_library.h"

#include "download_policy.h"
#include "fs_util.h"
#include "hf_cache.h"
#include "model_delete.h"
#include "model_files.h"
#include "sha256.h"

#include "bmoe/probe.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

bool has_exact_size(const fs::path & p, uint64_t bytes) {
    std::error_code ec;
    return fs::is_regular_file(p, ec) && (bytes == 0 || file_size_or_zero(p) == bytes);
}

} // namespace

namespace {

std::string file_refusal(const CatalogFile & f, const std::string & endpoint) {
    return catalog_file_refusal(f.name, f.url, f.sha256, endpoint);
}

// One catalog document's entries, as catalog/models.json spells them; the added file uses the
// same shape, so one reader serves both. An entry with a file it cannot offer is skipped, with
// the reason in `warnings`.
std::vector<CatalogEntry>
read_catalog(std::istream & in, const std::string & endpoint, std::vector<std::string> & warnings) {
    std::vector<CatalogEntry> out;
    json doc;
    in >> doc;
    for (const json & m : doc.at("models")) {
        CatalogEntry e;
        e.id = m.at("id").get<std::string>();
        e.title = m.value("title", e.id);
        e.quant = m.value("quant", "");
        e.blurb = m.value("blurb", "");
        std::string refusal;
        for (const json & f : m.at("files")) {
            CatalogFile cf{f.at("name").get<std::string>(), f.at("url").get<std::string>(),
                           f.value("bytes", (uint64_t) 0), f.value("sha256", ""), f.value("beside", false)};
            for (char & c : cf.sha256)
                if (c >= 'A' && c <= 'F') c = (char) (c - 'A' + 'a');
            if (refusal.empty()) refusal = file_refusal(cf, endpoint);
            e.files.push_back(std::move(cf));
        }
        if (!refusal.empty()) {
            warnings.push_back("catalog entry " + e.id + " is skipped: " + refusal);
            continue;
        }
        if (!e.files.empty()) out.push_back(std::move(e));
    }
    return out;
}

json catalog_json(const std::vector<CatalogEntry> & entries) {
    json models = json::array();
    for (const CatalogEntry & e : entries) {
        json files = json::array();
        for (const CatalogFile & f : e.files) {
            json jf{{"name", f.name}, {"url", f.url}, {"bytes", f.bytes}};
            if (!f.sha256.empty()) jf["sha256"] = f.sha256;
            if (f.beside) jf["beside"] = true;
            files.push_back(std::move(jf));
        }
        models.push_back({{"id", e.id}, {"title", e.title}, {"quant", e.quant}, {"blurb", e.blurb}, {"files", files}});
    }
    return json{{"version", 1}, {"models", models}};
}

} // namespace

ModelLibrary::ModelLibrary(std::string models_dir,
                           std::vector<std::string> scan_dirs,
                           std::string catalog_path,
                           std::string added_path,
                           std::string hf_endpoint,
                           EventBus & bus)
    : dir_(std::move(models_dir)), added_path_(std::move(added_path)), hf_endpoint_(std::move(hf_endpoint)), bus_(bus) {
    scan_dirs_ = distinct_scan_dirs(dir_, std::move(scan_dirs));

    std::error_code ec;
    fs::create_directories(fs::u8path(dir_), ec);

    std::ifstream in(fs::u8path(catalog_path));
    if (!in) {
        warnings_.push_back("no model catalog at " + catalog_path + ": the Models page lists local files only");
        return;
    }
    try {
        catalog_ = read_catalog(in, hf_endpoint_, warnings_);
    } catch (const std::exception & ex) {
        warnings_.push_back("model catalog " + catalog_path + " is malformed: " + ex.what());
        catalog_.clear();
    }
    if (added_path_.empty()) return;
    std::ifstream added(fs::u8path(added_path_));
    if (!added) return; // nothing added yet
    try {
        added_ = read_catalog(added, hf_endpoint_, warnings_);
    } catch (const std::exception & ex) {
        warnings_.push_back("the added models file " + added_path_ + " is malformed and is ignored: " + ex.what());
        added_.clear();
    }
}

std::string ModelLibrary::models_dir() const {
    std::lock_guard<std::mutex> lk(dirs_m_);
    return dir_;
}

std::vector<std::string> ModelLibrary::model_roots() const {
    std::lock_guard<std::mutex> lk(dirs_m_);
    std::vector<std::string> r{dir_};
    r.insert(r.end(), scan_dirs_.begin(), scan_dirs_.end());
    return r;
}

ModelLibrary::FolderRefusal ModelLibrary::set_folders(std::string models_dir, std::vector<std::string> scan_dirs) {
    std::string dir;
    std::vector<std::string> scans;
    const std::string why = model_folders_refusal(models_dir, scan_dirs, dir, scans);
    if (!why.empty()) return {400, why};
    std::lock_guard<std::mutex> lk(m_);
    for (const auto & [id, job] : jobs_)
        if (!job->finished) return {409, "a download is running: cancel it or let it finish first"};
    std::lock_guard<std::mutex> dlk(dirs_m_);
    dir_ = std::move(dir);
    scan_dirs_ = std::move(scans);
    return {};
}

void ModelLibrary::save_added() {
    if (added_path_.empty()) return;
    std::error_code ec;
    fs::create_directories(fs::u8path(added_path_).parent_path(), ec);
    std::ofstream out(fs::u8path(added_path_), std::ios::trunc);
    out << catalog_json(added_).dump(2) << "\n";
}

std::string ModelLibrary::add_entry(const CatalogEntry & e) {
    if (e.id.empty() || e.files.empty()) return "an entry needs an id and at least one file";
    for (const CatalogFile & f : e.files) {
        const std::string why = file_refusal(f, hf_endpoint_);
        if (!why.empty()) return why;
    }
    std::lock_guard<std::mutex> lk(m_);
    for (const CatalogEntry & c : catalog_)
        if (c.id == e.id) return "the catalog already has " + e.id;
    for (CatalogEntry & a : added_)
        if (a.id == e.id) {
            a = e;
            save_added();
            return "";
        }
    added_.push_back(e);
    save_added();
    return "";
}

bool ModelLibrary::remove_entry(const std::string & id) {
    std::lock_guard<std::mutex> lk(m_);
    for (auto it = added_.begin(); it != added_.end(); ++it)
        if (it->id == id) {
            added_.erase(it);
            save_added();
            return true;
        }
    return false;
}

bool ModelLibrary::entry(const std::string & id, CatalogEntry & out) const {
    std::lock_guard<std::mutex> lk(m_);
    if (const CatalogEntry * e = find(id)) {
        out = *e;
        return true;
    }
    return false;
}

ModelLibrary::~ModelLibrary() {
    std::map<std::string, std::unique_ptr<Job>> jobs;
    {
        std::lock_guard<std::mutex> lk(m_);
        jobs.swap(jobs_);
    }
    for (auto & kv : jobs) {
        kv.second->cancel = true;
        kv.second->stop.stop();
        if (kv.second->thread.joinable()) kv.second->thread.join();
    }
}

ModelLibrary::ModelFacts ModelLibrary::probe(const std::string & path) {
    const std::vector<FileStamp> stamp = model_set_stamp(path);
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = facts_cache_.find(path);
        if (it != facts_cache_.end() && it->second.stamp == stamp) return it->second.facts;
    }
    // The planner's own reading of the file - the headers of every shard, no tensor bytes - so the
    // listing, the plan and the load agree on what a file is. Streamable means it declares routed
    // experts laid out the way the engine streams them; a dense model reads fine and is not.
    const ModelProfile m = probe_model(path.c_str());
    ModelFacts facts;
    facts.arch = m.arch;
    facts.streamable = m.ok && m.is_moe;
    const GgufHeaderFacts head = header(path);
    facts.own_head = head.n_nextn > 0;
    facts.role = file_role_name(file_role(head));
    facts.name = head.name;
    std::lock_guard<std::mutex> lk(m_);
    facts_cache_[path] = {stamp, facts};
    return facts;
}

GgufHeaderFacts ModelLibrary::header(const std::string & path) {
    const FileStamp stamp = file_stamp(path);
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = headers_.find(path);
        if (it != headers_.end() && it->second.first == stamp) return it->second.second;
    }
    const GgufHeaderFacts h = probe_gguf_header(path.c_str());
    std::lock_guard<std::mutex> lk(m_);
    headers_[path] = {stamp, h};
    return h;
}

// Headers only (no tensor bytes), of files that are not this model; the shards of a split model fall
// out at the role check.
std::vector<CompanionFile> ModelLibrary::beside(const std::string & path) {
    std::vector<CompanionFile> files;
    std::error_code ec;
    for (const fs::directory_entry & e : fs::directory_iterator(fs::u8path(path).parent_path(), ec)) {
        if (!e.is_regular_file(ec) || !is_gguf_name(e.path().filename().u8string())) continue;
        const std::string p = e.path().u8string();
        if (p != path) files.push_back({p, header(p), file_size_or_zero(e.path())});
    }
    return files;
}

std::string ModelLibrary::companion_used(CompanionKind kind, const std::string & path, const std::string & named) {
    const GgufHeaderFacts model = header(path);
    if (!model.ok || file_role(model) != FileRole::Model) return named;
    // Beyond its header, an adapter is asked of its weights (fits); a file that fails is not named.
    CompanionFile own;
    if (!named.empty() && (kind != CompanionKind::Adapter || fits(kind, path, named))) own = {named, header(named), 0};
    // Nothing named: the file downloaded with the model is the publisher's word that the two go together,
    // where several in the folder fit it.
    if (own.path.empty() && kind == CompanionKind::Projector) {
        const std::string with = downloaded_with(path);
        if (!with.empty()) own = {with, header(with), 0};
    }
    return bmoe::server::companion_used(kind, model, own, beside(path));
}

bool ModelLibrary::draft_of_another(const std::string & path, const std::string & file) {
    return bmoe::server::draft_of_another(header(path), header(file));
}

std::string ModelLibrary::downloaded_with(const std::string & path) const {
    const fs::path model = fs::u8path(path), dir = fs::u8path(models_dir());
    std::error_code ec;
    if (!fs::equivalent(model.parent_path(), dir, ec) || ec) return "";
    const std::string name = model.filename().u8string();
    std::lock_guard<std::mutex> lk(m_);
    for (const std::vector<CatalogEntry> * entries : {&added_, &catalog_})
        for (const CatalogEntry & e : *entries) {
            if (e.files.front().name != name) continue;
            for (const CatalogFile & f : e.files)
                if (f.beside && has_exact_size(dir / fs::u8path(f.name), f.bytes))
                    return (dir / fs::u8path(f.name)).u8string();
        }
    return "";
}

bool ModelLibrary::fits(CompanionKind kind, const std::string & path, const std::string & file) {
    if (!companion_fits(kind, header(path), header(file))) return false;
    if (kind != CompanionKind::Adapter) return true;
    AdapterCheck now{model_set_stamp(path), file_stamp(file), false};
    const std::pair<std::string, std::string> key{path, file};
    {
        std::lock_guard<std::mutex> lk(m_);
        const auto it = adapter_checks_.find(key);
        if (it != adapter_checks_.end() && it->second.model == now.model && it->second.file == now.file)
            return it->second.fits;
    }
    now.fits = probe_lora_fits(path.c_str(), file.c_str());
    std::lock_guard<std::mutex> lk(m_);
    adapter_checks_[key] = now;
    return now.fits;
}

std::vector<ParamFile> ModelLibrary::companions_of(const std::string & path) {
    std::vector<ParamFile> out;
    const GgufHeaderFacts model = header(path);
    if (!model.ok || file_role(model) != FileRole::Model) return out;
    std::set<std::string> seen;
    const auto add = [&](const std::string & file) {
        if (!seen.insert(fs::u8path(file).lexically_normal().generic_u8string()).second) return;
        for (const CompanionKind kind : k_companion_kinds)
            if (fits(kind, path, file)) out.push_back({kind, file});
    };
    for (const CompanionFile & f : beside(path))
        add(f.path);
    for (const std::string & root : model_roots())
        for (const ModelFiles & m : scan_model_files(root))
            add((fs::u8path(root) / fs::u8path(m.folder) / fs::u8path(m.first)).u8string());
    return out;
}

const CatalogEntry * ModelLibrary::find(const std::string & id) const {
    for (const CatalogEntry & e : catalog_)
        if (e.id == id) return &e;
    for (const CatalogEntry & e : added_)
        if (e.id == id) return &e;
    return nullptr;
}

bool ModelLibrary::entry_on_disk(const CatalogEntry & e, const std::string & dir) const {
    for (const CatalogFile & f : e.files)
        if (!has_exact_size(fs::u8path(dir) / fs::u8path(f.name), f.bytes)) return false;
    return true;
}

ModelLibrary::OnDisk ModelLibrary::on_disk(const CatalogEntry & e, const std::string & dir) const {
    OnDisk d;
    for (const CatalogFile & f : e.files) {
        const fs::path final_path = fs::u8path(dir) / fs::u8path(f.name);
        if (has_exact_size(final_path, f.bytes)) {
            d.received += f.bytes ? f.bytes : file_size_or_zero(final_path);
            continue;
        }
        std::string part;
        if (!partial_file_path(dir, f.name, part)) {
            d.still_needed += f.bytes;
            continue;
        }
        std::error_code ec;
        const fs::path p = fs::u8path(part);
        if (fs::is_regular_file(p, ec)) d.partial = true;
        const uint64_t have = file_size_or_zero(p);
        d.received += have;
        d.still_needed += bytes_still_needed(f.bytes, have);
    }
    return d;
}

bool ModelLibrary::running_locked(const std::string & id) const {
    auto job = jobs_.find(id);
    return job != jobs_.end() && !job->second->finished;
}

bool ModelLibrary::wait_unless_cancelled(Job & job, std::chrono::milliseconds d) {
    // Short naps, so a cancel during the wait between attempts is answered at once, not a minute on.
    constexpr auto k_cancel_poll = std::chrono::milliseconds(200);
    const auto until = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < until) {
        if (job.cancel) return false;
        std::this_thread::sleep_for(k_cancel_poll);
    }
    return !job.cancel;
}

ModelLibrary::FileClaim::FileClaim(ModelLibrary & lib, const std::string & name, Job & job) : lib_(lib), name_(name) {
    constexpr auto k_claim_poll = std::chrono::milliseconds(200);
    do {
        std::lock_guard<std::mutex> lk(lib_.m_);
        held_ = !job.cancel && lib_.writing_.insert(name_).second;
    } while (!held_ && wait_unless_cancelled(job, k_claim_poll));
}

ModelLibrary::FileClaim::~FileClaim() {
    if (!held_) return;
    std::lock_guard<std::mutex> lk(lib_.m_);
    lib_.writing_.erase(name_);
}

std::string ModelLibrary::running_file_locked(const std::vector<std::string> & names) const {
    for (const auto & [id, job] : jobs_) {
        const CatalogEntry * e = job->finished ? nullptr : find(id);
        if (!e) continue;
        for (const CatalogFile & f : e->files)
            if (std::find(names.begin(), names.end(), f.name) != names.end()) return f.name;
    }
    return "";
}

void ModelLibrary::list_dir(const std::string & dir, json & out) {
    const fs::path root = fs::u8path(dir);
    for (const ModelFiles & m : scan_model_files(dir)) {
        const fs::path base = m.folder.empty() ? root : root / fs::u8path(m.folder);
        uint64_t bytes = 0;
        json files = json::array();
        for (const std::string & f : m.files) {
            bytes += file_size_or_zero(base / fs::u8path(f));
            files.push_back((base / fs::u8path(f)).generic_u8string());
        }
        const fs::path first = base / fs::u8path(m.first);
        // Only the first shard carries the metadata; a set without it has no architecture to read.
        const bool has_first = !m.files.empty() && m.files.front() == m.first;
        const ModelFacts facts = has_first ? probe(first.u8string()) : ModelFacts{};
        // The projector beside it, by header: a model with one reads images once loaded.
        const std::string projector =
            has_first && facts.role == "model" ? companion_used(CompanionKind::Projector, first.u8string()) : "";
        out.push_back({{"name", m.first},
                       {"path", first.generic_u8string()},
                       {"dir", root.generic_u8string()},
                       {"folder", m.folder},
                       {"repo", hf_cached_repo_id(first)},
                       {"bytes", bytes},
                       {"shards", m.count},
                       {"files", files},
                       {"arch", facts.arch},
                       {"role", facts.role},
                       {"streamable", facts.streamable},
                       {"projector", projector.empty() ? "" : fs::u8path(projector).filename().u8string()},
                       {"complete", m.complete()}});
    }
}

json ModelLibrary::list() {
    // The models directory first, then each scan directory in the order given: the order a host
    // app ranks them in (a real filesystem before an emulated one).
    const std::vector<std::string> roots = model_roots();
    const std::string & dir = roots.front();
    json local = json::array();
    for (const std::string & d : roots)
        list_dir(d, local);
    // One row per file on disk: a scan directory inside the models directory, or a link to a model
    // listed from where it really is (a phone's models folder pointing into shared storage), would
    // otherwise list the same model twice. The first listing wins, which is the models directory's.
    {
        std::set<std::string> seen;
        json unique = json::array();
        for (json & m : local) {
            std::error_code ec;
            const fs::path real = fs::weakly_canonical(fs::u8path(m.value("path", "")), ec);
            const std::string key = ec ? m.value("path", "") : real.generic_u8string();
            if (seen.insert(key).second) unique.push_back(std::move(m));
        }
        local = std::move(unique);
    }
    // A companion file says which of the models listed it goes with: its name alone seldom does.
    for (json & c : local) {
        const std::string role = c.value("role", "");
        if (role.empty() || role == file_role_name(FileRole::Model) || role == file_role_name(FileRole::Other))
            continue;
        json models = json::array(), fit_only = json::array();
        for (const json & m : local) {
            if (m.value("role", "") != file_role_name(FileRole::Model)) continue;
            // The projector a load of the model uses, or a file of another kind that fits it. A projector
            // that only fits is no load's by itself (model_files.h: companion_for): said apart, as one
            // a person may choose.
            bool goes = !m.value("projector", "").empty() && m["projector"] == c["name"];
            for (const CompanionKind kind : k_companion_kinds)
                if (kind != CompanionKind::Projector)
                    goes = goes || fits(kind, m.value("path", ""), c.value("path", ""));
            if (goes)
                models.push_back(m.value("name", ""));
            else if (fits(CompanionKind::Projector, m.value("path", ""), c.value("path", "")))
                fit_only.push_back(m.value("name", ""));
        }
        c["goes_with"] = std::move(models);
        if (!fit_only.empty()) c["fits"] = std::move(fit_only);
    }

    json catalog = json::array();
    std::lock_guard<std::mutex> lk(m_);
    std::vector<std::pair<const CatalogEntry *, bool>> entries; // entry, added at run time
    for (const CatalogEntry & e : catalog_)
        entries.emplace_back(&e, false);
    for (const CatalogEntry & e : added_)
        entries.emplace_back(&e, true);
    for (const auto & [ep, added] : entries) {
        const CatalogEntry & e = *ep;
        uint64_t bytes = 0;
        for (const CatalogFile & f : e.files)
            bytes += f.bytes;
        const bool running = running_locked(e.id);
        const char * status = running ? "downloading" : entry_on_disk(e, dir) ? "on_disk" : "available";
        // What is already here, so a download stopped by a failure, a cancel or a restart of the
        // server (jobs live in memory; the `.part` files do not) still shows as one to resume.
        const OnDisk have = on_disk(e, dir);
        // Every file with its URL: a host that has no curl (a phone) downloads for itself, and the
        // catalog is still the one place the URLs are written. The digest goes with them, so that downloader checks
        // what it fetched as the server does.
        json files = json::array();
        for (const CatalogFile & f : e.files) {
            json jf{{"name", f.name}, {"bytes", f.bytes}, {"url", f.url}};
            if (!f.sha256.empty()) jf["sha256"] = f.sha256;
            if (f.beside) jf["beside"] = true;
            files.push_back(std::move(jf));
        }
        catalog.push_back({{"id", e.id},
                           {"title", e.title},
                           {"quant", e.quant},
                           {"file", e.files.front().name},
                           {"bytes", bytes},
                           {"files", files},
                           {"blurb", e.blurb},
                           {"status", status},
                           {"received", have.received},
                           {"partial", have.partial && std::string(status) == "available"},
                           {"added", added},
                           {"note", e.shards() > 1 ? std::to_string(e.shards()) + " shards" : ""}});
    }
    json scan = json::array();
    for (size_t i = 1; i < roots.size(); ++i)
        scan.push_back(fs::u8path(roots[i]).generic_u8string());
    return json{{"models_dir", fs::u8path(dir).generic_u8string()},
                {"scan_dirs", scan},
                {"local", local},
                {"catalog", catalog}};
}

void ModelLibrary::publish(const std::string & id,
                           const std::string & file,
                           uint64_t received,
                           uint64_t total,
                           const char * state,
                           const std::string & error) {
    bus_.publish(
        "download",
        json{{"id", id}, {"file", file}, {"received", received}, {"total", total}, {"state", state}, {"error", error}});
}

ModelLibrary::DownloadRefusal ModelLibrary::start_download(const std::string & id) {
    std::lock_guard<std::mutex> lk(m_);
    const CatalogEntry * e = find(id);
    if (!e) return {404, "no catalog entry '" + id + "'"};
    auto it = jobs_.find(id);
    if (it != jobs_.end()) {
        if (!it->second->finished) return {};
        if (it->second->thread.joinable()) it->second->thread.join();
        jobs_.erase(it);
    }
    // Before a byte moves, against what is left: a resume needs only the bytes its `.part` files
    // lack, and a full disk found halfway through a 47 GB transfer is hours lost to a curl write error.
    const std::string dir = models_dir();
    std::error_code ec;
    const fs::space_info space = fs::space(fs::u8path(dir), ec);
    const std::string refusal = free_space_refusal(on_disk(*e, dir).still_needed, ec ? 0 : (uint64_t) space.available);
    if (!refusal.empty()) return {507, refusal};
    auto job = std::make_unique<Job>();
    job->dir = dir;
    Job * j = job.get();
    const CatalogEntry entry = *e;
    job->thread = std::thread([this, entry, j] {
        run_download(entry, *j);
        j->finished = true;
    });
    jobs_[id] = std::move(job);
    return {};
}

ModelLibrary::DownloadRefusal ModelLibrary::delete_partial(const std::string & id, uint64_t & freed) {
    freed = 0;
    std::lock_guard<std::mutex> lk(m_);
    const CatalogEntry * e = find(id);
    if (!e) return {404, "no catalog entry '" + id + "'"};
    if (running_locked(id)) return {409, "the download is running: cancel it first"};
    // The names come from the entry, never from the request, and each resolves inside the models
    // folder (partial_file_path): a client can name an entry, not a file.
    std::vector<std::string> names;
    for (const CatalogFile & f : e->files)
        names.push_back(f.name);
    const std::string busy = running_file_locked(names);
    if (!busy.empty()) return {409, busy + " belongs to a download that is running: cancel it first"};
    std::string err;
    if (!delete_partial_files(models_dir(), names, freed, err)) return {500, err};
    return {};
}

ModelLibrary::DownloadRefusal ModelLibrary::delete_model(const std::string & rel,
                                                         const std::string & root,
                                                         const std::vector<std::string> & deletable,
                                                         const std::string & loaded,
                                                         uint64_t & freed) {
    freed = 0;
    ModelDeletion d;
    bool not_found = false;
    std::string err;
    const std::string models = models_dir();
    std::string dir = models;
    if (!root.empty()) {
        // The root is matched against the folders allowed, by identity, never used as the client
        // spelled it: a client names one of those folders, not a place on disk.
        dir.clear();
        for (const std::string & r : deletable) {
            std::error_code ec;
            if (fs::equivalent(fs::u8path(r), fs::u8path(root), ec) && !ec) {
                dir = r;
                break;
            }
        }
        if (dir.empty()) return {403, "models are deleted from the models folder or a folder added here"};
    }
    if (!find_model_to_delete(dir, rel, d, not_found, err)) return {not_found ? 404 : 400, err};
    if (deletion_touches(d, loaded)) return {409, rel + " is loaded: unload it first"};
    std::lock_guard<std::mutex> lk(m_);
    // A download writes its files at the top of the models folder, by the names its entry lists.
    if (d.folder.empty() && dir == models) {
        const std::string busy = running_file_locked(d.names);
        if (!busy.empty()) return {409, busy + " belongs to a download that is running: cancel it first"};
    }
    const bool ok = delete_model_files(dir, d, freed, err);
    for (const std::string & p : d.paths)
        facts_cache_.erase(p);
    if (!ok) return {500, err};
    return {};
}

bool ModelLibrary::cancel_download(const std::string & id) {
    std::lock_guard<std::mutex> lk(m_);
    auto it = jobs_.find(id);
    if (it == jobs_.end() || it->second->finished) return false;
    it->second->cancel = true;
    it->second->stop.stop();
    return true;
}

void ModelLibrary::run_download(const CatalogEntry & e, Job & job) {
    uint64_t total = 0;
    for (const CatalogFile & f : e.files)
        total += f.bytes;
    uint64_t done = 0;

    for (const CatalogFile & f : e.files) {
        // Two quantizations of one repository share its projector: the second download waits for the
        // first to finish with that file, then finds it here.
        const FileClaim claim(*this, f.name, job);
        if (!claim.held()) {
            publish(e.id, f.name, done, total, "cancelled", "");
            return;
        }
        std::string part_u8;
        if (!partial_file_path(job.dir, f.name, part_u8)) {
            publish(e.id, f.name, done, total, "error",
                    "the catalog names '" + f.name + "', which is not a plain file name");
            return;
        }
        const fs::path final_path = fs::u8path(job.dir) / fs::u8path(f.name);
        const fs::path part = fs::u8path(part_u8);
        if (has_exact_size(final_path, f.bytes)) {
            done += f.bytes;
            continue;
        }
        // A part that already holds every byte only lacks its rename; curl would answer a resume
        // past the end with an error.
        if (f.bytes > 0 && file_size_or_zero(part) == f.bytes) {
            if (!finish_file(e, f, job, done, total)) return;
            done += f.bytes;
            continue;
        }

        const std::string part_s = part.string();
        // Only https (or the http of the operator's --hf-endpoint mirror), redirects included, so no
        // hop downgrades the transfer; `--` ends the options, so no URL is read as one.
        const std::string protos = curl_protocols(f.url, hf_endpoint_);
        // A dropped line is retried here, each attempt resuming from the `.part` (-C -), so a long
        // download over flaky Wi-Fi finishes on its own instead of waiting for the user to press
        // Download again (download_policy.h says which failures and how long between them).
        for (int attempt = 1;; ++attempt) {
            const CurlDownload d = curl_download(
                f.url, protos, part_s, /*resume*/ true, /*give_up_stalled*/ false,
                [&](uint64_t on_disk) {
                    publish(e.id, f.name, done + on_disk, total, "running", "");
                    return true;
                },
                &job.stop);
            if (!d.started) {
                publish(e.id, f.name, done, total, "error", "could not start curl: is it installed and on PATH?");
                return;
            }
            const int rc = d.code;

            if (job.cancel) {
                publish(e.id, f.name, done + file_size_or_zero(part), total, "cancelled", "");
                return;
            }
            if (rc == 0) break;
            const std::string why = curl_failure(rc, d.output);
            if (!is_transient_curl_exit(rc) || attempt >= k_download_max_attempts) {
                publish(e.id, f.name, done + file_size_or_zero(part), total, "error",
                        why + (attempt > 1 ? " (after " + std::to_string(attempt) + " attempts)" : "") +
                            "; the partial file is kept");
                return;
            }
            // Still `running`: the job has not given up, and `error` says why it is waiting.
            const std::chrono::seconds wait = download_retry_delay(attempt);
            publish(e.id, f.name, done + file_size_or_zero(part), total, "running",
                    why + "; resuming in " + std::to_string(wait.count()) + " s (attempt " +
                        std::to_string(attempt + 1) + " of " + std::to_string(k_download_max_attempts) + ")");
            if (!wait_unless_cancelled(job, wait)) {
                publish(e.id, f.name, done + file_size_or_zero(part), total, "cancelled", "");
                return;
            }
        }
        if (f.bytes > 0 && file_size_or_zero(part) != f.bytes) {
            publish(e.id, f.name, done + file_size_or_zero(part), total, "error",
                    "downloaded size does not match the catalog; the partial file is kept");
            return;
        }
        if (!finish_file(e, f, job, done, total)) return;
        done += f.bytes;
    }
    publish(e.id, e.files.back().name, total, total, "done", "");
}

bool ModelLibrary::finish_file(
    const CatalogEntry & e, const CatalogFile & f, Job & job, uint64_t done, uint64_t total) {
    std::string part_u8;
    if (!partial_file_path(job.dir, f.name, part_u8)) return false; // run_download checked it already
    const fs::path part = fs::u8path(part_u8);
    const fs::path final_path = fs::u8path(job.dir) / fs::u8path(f.name);
    const uint64_t size = file_size_or_zero(part);
    if (!f.sha256.empty()) {
        // Reading tens of gigabytes back takes a while: the row says what it waits for, and a cancel
        // stops it (the part stays, complete, and the next start checks it again).
        publish(e.id, f.name, done + size, total, "running", "checking the file's SHA-256");
        std::string actual, err;
        const bool read = sha256_file(part_u8, actual, err, [&](uint64_t hashed) {
            publish(e.id, f.name, done + size, total, "running",
                    "checking the file's SHA-256 (" + gb_label(hashed) + " of " + gb_label(size) + ")");
            return !job.cancel.load();
        });
        if (job.cancel) {
            publish(e.id, f.name, done + size, total, "cancelled", "");
            return false;
        }
        if (!read) {
            publish(e.id, f.name, done + size, total, "error", err + "; the partial file is kept");
            return false;
        }
        const std::string refusal = digest_refusal(f.sha256, actual);
        if (!refusal.empty()) {
            std::error_code rm_ec;
            fs::remove(part, rm_ec);
            publish(e.id, f.name, done, total, "error", refusal + "; the download is deleted");
            return false;
        }
    }
    std::error_code ec;
    fs::rename(part, final_path, ec);
    if (ec) {
        publish(e.id, f.name, done, total, "error", "could not rename the finished file: " + ec.message());
        return false;
    }
    return true;
}

} // namespace bmoe::server
