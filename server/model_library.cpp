#include "model_library.h"

#include "download_policy.h"
#include "model_delete.h"
#include "model_files.h"
#include "sha256.h"

#include "bmoe/probe.h"

// The server never starts a child in a directory of its own, and the header's detection of the
// chdir file action trusts any libc that is not glibc or Apple's to have it, which bionic does not
// (its _np spelling arrives with API 34). Off everywhere, so the one header compiles on every libc.
#define SUBPROCESS_HAVE_CWD 0
#include "sheredom/subprocess.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

uint64_t file_size_or_zero(const fs::path & p) {
    std::error_code ec;
    const auto n = fs::file_size(p, ec);
    return ec ? 0 : (uint64_t) n;
}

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
                           f.value("bytes", (uint64_t) 0), f.value("sha256", "")};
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
        {
            std::lock_guard<std::mutex> lk(kv.second->proc_m);
            if (kv.second->proc) subprocess_terminate(static_cast<subprocess_s *>(kv.second->proc));
        }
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
    const GgufHeaderFacts header = probe_gguf_header(path.c_str());
    facts.role = file_role_name(file_role(header));
    facts.name = header.name;
    std::lock_guard<std::mutex> lk(m_);
    facts_cache_[path] = {stamp, facts};
    return facts;
}

std::string ModelLibrary::projector_for(const std::string & path) {
    const GgufHeaderFacts model = probe_gguf_header(path.c_str());
    if (!model.ok || file_role(model) != FileRole::Model) return "";
    std::error_code ec;
    const fs::path folder = fs::u8path(path).parent_path();
    std::vector<CompanionFile> files;
    for (const fs::directory_entry & e : fs::directory_iterator(folder, ec)) {
        if (ec) break;
        if (!e.is_regular_file(ec) || e.path().extension() != ".gguf") continue;
        const std::string p = e.path().u8string();
        if (p == path) continue;
        // Headers only (no tensor bytes), of files that are not this model: cheap, and the shards
        // of a split model are not projectors and fall out at the role check.
        files.push_back({p, probe_gguf_header(p.c_str())});
    }
    return bmoe::server::projector_for(model, files);
}

std::string ModelLibrary::drafter_for(const std::string & path) {
    const GgufHeaderFacts model = probe_gguf_header(path.c_str());
    if (!model.ok || file_role(model) != FileRole::Model) return "";
    std::error_code ec;
    const fs::path folder = fs::u8path(path).parent_path();
    std::vector<CompanionFile> files;
    for (const fs::directory_entry & e : fs::directory_iterator(folder, ec)) {
        if (ec) break;
        if (!e.is_regular_file(ec) || e.path().extension() != ".gguf") continue;
        const std::string p = e.path().u8string();
        if (p == path) continue;
        // Headers only, as above.
        files.push_back({p, probe_gguf_header(p.c_str())});
    }
    return bmoe::server::drafter_for(model, files);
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

bool ModelLibrary::wait_unless_cancelled(Job & job, std::chrono::seconds d) {
    // Short naps, so a cancel during the wait between attempts is answered at once, not a minute on.
    constexpr auto kCancelPoll = std::chrono::milliseconds(200);
    const auto until = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < until) {
        if (job.cancel) return false;
        std::this_thread::sleep_for(kCancelPoll);
    }
    return !job.cancel;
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
        const std::string projector = has_first && facts.role == "model" ? projector_for(first.u8string()) : "";
        out.push_back({{"name", m.first},
                       {"path", first.generic_u8string()},
                       {"dir", root.generic_u8string()},
                       {"folder", m.folder},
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
                           {"note", e.files.size() > 1 ? std::to_string(e.files.size()) + " shards" : ""}});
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
    if (d.folder.empty() && dir == models)
        for (const auto & [id, job] : jobs_) {
            if (job->finished) continue;
            const CatalogEntry * e = find(id);
            if (!e) continue;
            for (const CatalogFile & f : e->files)
                for (const std::string & n : d.names)
                    if (f.name == n) return {409, n + " belongs to a download that is running: cancel it first"};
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
    std::lock_guard<std::mutex> plk(it->second->proc_m);
    if (it->second->proc) subprocess_terminate(static_cast<subprocess_s *>(it->second->proc));
    return true;
}

void ModelLibrary::run_download(const CatalogEntry & e, Job & job) {
    uint64_t total = 0;
    for (const CatalogFile & f : e.files)
        total += f.bytes;
    uint64_t done = 0;

    for (const CatalogFile & f : e.files) {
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
            const char * cmd[] = {"curl",        "-L",      "--fail",       "--retry",       "3",
                                  "-sS",         "--proto", protos.c_str(), "--proto-redir", protos.c_str(),
                                  "-C",          "-",       "-o",           part_s.c_str(),  "--",
                                  f.url.c_str(), nullptr};
            subprocess_s proc;
            const int opts = subprocess_option_search_user_path | subprocess_option_inherit_environment |
                             subprocess_option_no_window | subprocess_option_combined_stdout_stderr;
            if (subprocess_create(cmd, opts, &proc) != 0) {
                publish(e.id, f.name, done, total, "error", "could not start curl: is it installed and on PATH?");
                return;
            }
            {
                std::lock_guard<std::mutex> lk(job.proc_m);
                job.proc = &proc;
            }
            while (subprocess_alive(&proc)) {
                publish(e.id, f.name, done + file_size_or_zero(part), total, "running", "");
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            int rc = 0;
            subprocess_join(&proc, &rc);
            std::string output;
            if (FILE * out = subprocess_stdout(&proc)) {
                char buf[256];
                while (std::fgets(buf, sizeof(buf), out))
                    output += buf;
            }
            {
                std::lock_guard<std::mutex> lk(job.proc_m);
                job.proc = nullptr;
            }
            subprocess_destroy(&proc);

            if (job.cancel) {
                publish(e.id, f.name, done + file_size_or_zero(part), total, "cancelled", "");
                return;
            }
            if (rc == 0) break;
            while (!output.empty() && (output.back() == '\n' || output.back() == '\r'))
                output.pop_back();
            const std::string why = "curl exited with " + std::to_string(rc) + (output.empty() ? "" : ": " + output);
            if (!is_transient_curl_exit(rc) || attempt >= kDownloadMaxAttempts) {
                publish(e.id, f.name, done + file_size_or_zero(part), total, "error",
                        why + (attempt > 1 ? " (after " + std::to_string(attempt) + " attempts)" : "") +
                            "; the partial file is kept");
                return;
            }
            // Still `running`: the job has not given up, and `error` says why it is waiting.
            const std::chrono::seconds wait = download_retry_delay(attempt);
            publish(e.id, f.name, done + file_size_or_zero(part), total, "running",
                    why + "; resuming in " + std::to_string(wait.count()) + " s (attempt " +
                        std::to_string(attempt + 1) + " of " + std::to_string(kDownloadMaxAttempts) + ")");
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
