// The models on disk, the curated catalog, and downloads between the two.
//
// The catalog is data (catalog/models.json), not code: which models are offered changes far more
// often than how they are fetched. Downloads run the system `curl` (present on Windows 10+, macOS
// and every Linux distribution this targets) rather than linking a TLS stack into the server: it
// resumes with -C -, follows the Hugging Face redirects, and keeps certificates the OS's business.
#pragma once

#include "http_fetch.h"

#include "event_bus.h"
#include "json_util.h"
#include "model_files.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace bmoe::server {

struct CatalogFile {
    std::string name;
    std::string url;
    uint64_t bytes = 0;
    // 64 lowercase hex digits, or "" when the catalog names none. A download is checked against it
    // before its `.part` becomes the file, so a swapped or corrupted transfer is an error there,
    // not a load failure later.
    std::string sha256;
    // Not the model's own: a file downloaded beside it (its projector). Without it the model still loads.
    bool beside = false;
};

struct CatalogEntry {
    std::string id, title, quant, blurb;
    std::vector<CatalogFile> files; // the model's, then those beside it
    // How many are the model's.
    int shards() const {
        int n = 0;
        for (const CatalogFile & f : files)
            n += f.beside ? 0 : 1;
        return n;
    }
};

class ModelLibrary {
public:
    // `models_dir` is where downloads land. `scan_dirs` are other directories whose models are
    // listed beside it and loaded in place, never written (a phone's adb-pushed and shared-storage
    // folders): the host app knows where they are, the server says what they hold.
    // `added_path` is where entries added at run time (a model picked from a repository,
    // hf_repo.h) are kept between runs, beside the settings; "" keeps none. `hf_endpoint` is the
    // server's repository endpoint: the one place a file may be fetched over plain http, when the
    // operator named an http mirror (download_policy.h: curl_protocols).
    ModelLibrary(std::string models_dir,
                 std::vector<std::string> scan_dirs,
                 std::string catalog_path,
                 std::string added_path,
                 std::string hf_endpoint,
                 EventBus & bus);
    ~ModelLibrary();

    // Problems found reading the catalog, for the start-up log. Empty when it loaded cleanly.
    const std::vector<std::string> & warnings() const { return warnings_; }
    // Copies, not references: the folders can change while the server runs (set_folders).
    std::string models_dir() const;
    // Every folder this library lists models from: the models folder first, then the scan dirs.
    std::vector<std::string> model_roots() const;

    // Make `models_dir` the folder downloads land in and `scan_dirs` the other folders listed, as a
    // person chose them while the server runs. Every path must be absolute; the models folder is
    // created when missing and must take a file, each scan folder must exist. Refused, with nothing
    // changed, while a download runs: its files are being written to the folder it started in.
    // Partial downloads and models stay where they are; the old folder is no longer listed unless
    // it is among `scan_dirs`. status 0 when applied.
    struct FolderRefusal {
        int status = 0; // 400: a path is not usable; 409: a download runs
        std::string error;
    };
    FolderRefusal set_folders(std::string models_dir, std::vector<std::string> scan_dirs);

    // The /api/models object: local files and the catalog with each entry's status.
    json list();

    // What a gguf is, from its headers alone (no tensor bytes): its architecture, whether it
    // carries routed experts in a layout this engine streams (docs/which-models-stream.md), and
    // what it is for (model_files.h: file_role_name). "" and false when unreadable.
    struct ModelFacts {
        std::string arch;
        bool streamable = false;
        bool own_head = false; // carries a trained prediction head, so MTP needs no file beside it
        std::string role;
        std::string name; // `general.name`, the base model (model_files.h: companion_fits)
    };
    ModelFacts probe(const std::string & path);

    // The file of `kind` a load of the model at `path` uses where the person named `named` ("" none),
    // from the headers of the two files and of the model's folder (model_files.h: companion_used); ""
    // when none is. `named` as it is where the model's own header cannot be read.
    std::string companion_used(CompanionKind kind, const std::string & path, const std::string & named = "");
    // Whether the draft file `file` is another model's than the one at `path` (model_files.h: draft_of_another).
    bool draft_of_another(const std::string & path, const std::string & file);
    // Every file that fits the model at `path` (model_files.h: companion_fits): its folder's first, then
    // those of the folders models are listed from. What a form offers.
    std::vector<ParamFile> companions_of(const std::string & path);

    // Add (or replace, by id) an entry the server built, and keep it. "" when kept; otherwise
    // why it was not.
    std::string add_entry(const CatalogEntry & e);
    // Forget an added entry. Files on disk stay. False when there is no such added entry.
    bool remove_entry(const std::string & id);
    // The entry, when the catalog or the added ones have it.
    bool entry(const std::string & id, CatalogEntry & out) const;

    // Why a download did not start, as the HTTP status that says so; status 0 once started (or
    // already running).
    struct DownloadRefusal {
        int status = 0; // 404: no such entry; 507: the disk cannot take what is left to download
        std::string error;
    };
    DownloadRefusal start_download(const std::string & id);
    // Stop a running download. Its partial files stay, so the next start resumes them.
    bool cancel_download(const std::string & id);
    // Delete the partial files (`.part`) of entry `id` in the models folder: the one way to give a
    // stopped download's bytes back. Only names the entry lists, only in the models folder (never a
    // scan directory), and never while it downloads. status 0 when done, with the bytes freed.
    DownloadRefusal delete_partial(const std::string & id, uint64_t & freed);
    // Delete a model, named as the listing names it (`folder/name` or `name`; model_delete.h) under
    // `root`: "" for the models folder, else the listing's `dir` of a folder among `deletable`
    // (the caller's say: the folders the person added, never those the launch named). Every file of
    // a split set, never the model `loaded` (the session's file, "" when none), never a file a
    // running download is writing. status 0 when done, with the bytes freed.
    DownloadRefusal delete_model(const std::string & rel,
                                 const std::string & root,
                                 const std::vector<std::string> & deletable,
                                 const std::string & loaded,
                                 uint64_t & freed);

private:
    struct Job {
        std::string dir; // the models folder when the download started: where its files go
        std::thread thread;
        std::atomic<bool> cancel{false};
        std::atomic<bool> finished{false};
        TransferStop stop; // the running curl, ended at once by a cancel
    };

    void run_download(const CatalogEntry & e, Job & job);
    // Check a complete `.part` against the digest its catalog file names, and make it the file.
    // False once the failure (or a cancel) is published; a part whose digest is wrong is deleted,
    // since resuming it can only reproduce the same bytes.
    bool finish_file(const CatalogEntry & e, const CatalogFile & f, Job & job, uint64_t done, uint64_t total);
    void publish(const std::string & id,
                 const std::string & file,
                 uint64_t received,
                 uint64_t total,
                 const char * state,
                 const std::string & error);
    const CatalogEntry * find(const std::string & id) const;
    bool entry_on_disk(const CatalogEntry & e, const std::string & dir) const;
    // What entry `e` already has in models folder `dir`: complete files plus the bytes of each
    // `.part`, and whether any `.part` is there - what a resume would continue from.
    struct OnDisk {
        uint64_t received = 0;
        uint64_t still_needed = 0;
        bool partial = false;
    };
    OnDisk on_disk(const CatalogEntry & e, const std::string & dir) const;
    // The job of `id` runs: its entry's files are being written. Called with m_ held.
    bool running_locked(const std::string & id) const;
    // Wait `d`, waking early when the job is cancelled. False when it was.
    static bool wait_unless_cancelled(Job & job, std::chrono::milliseconds d);
    // One job at a time writes a file: held by the job that claimed it, waited for by any other whose
    // entry names it too. Not held only once the waiting job is cancelled.
    class FileClaim {
    public:
        FileClaim(ModelLibrary & lib, const std::string & name, Job & job);
        ~FileClaim();
        FileClaim(const FileClaim &) = delete;
        FileClaim & operator=(const FileClaim &) = delete;
        bool held() const { return held_; }

    private:
        ModelLibrary & lib_;
        std::string name_;
        bool held_ = false;
    };
    std::set<std::string> writing_; // guarded by m_
    // The first of `names` a running download writes, "" for none. Called with m_ held.
    std::string running_file_locked(const std::vector<std::string> & names) const;

    // One directory's models, and those of the folders directly inside it (model_files.h:
    // scan_model_files), as /api/models `local` entries, appended to `out`.
    void list_dir(const std::string & dir, json & out);

    void save_added();
    // The folders, guarded on their own: a listing reads them while a download holds m_.
    mutable std::mutex dirs_m_;
    std::string dir_;
    std::vector<std::string> scan_dirs_;
    std::string added_path_;
    std::string hf_endpoint_;
    std::vector<CatalogEntry> added_;
    EventBus & bus_;
    std::vector<CatalogEntry> catalog_;
    std::vector<std::string> warnings_;

    mutable std::mutex m_;
    std::map<std::string, std::unique_ptr<Job>> jobs_;
    // A reading kept with the files it read (model_set_stamp): every shard of a split set, since
    // the reading takes each one's header, so a shard that lands after it was taken retakes it.
    struct FactsCacheEntry {
        std::vector<FileStamp> stamp;
        ModelFacts facts;
    };
    std::map<std::string, FactsCacheEntry> facts_cache_;
    // A file's header facts, read once per state of the file on disk.
    GgufHeaderFacts header(const std::string & path);
    // The other gguf files of the folder of the model at `path`, with their headers.
    std::vector<CompanionFile> beside(const std::string & path);
    std::map<std::string, std::pair<FileStamp, GgufHeaderFacts>> headers_;
    // The file beside the model that its catalog entry downloaded with it, "" without one.
    std::string downloaded_with(const std::string & path) const;
    // Whether `file` fits the model at `path`: companion_fits on the headers, and for an adapter that
    // passes, the weights it changes against the model's (probe_lora_fits), read once per state of both.
    bool fits(CompanionKind kind, const std::string & path, const std::string & file);
    struct AdapterCheck {
        std::vector<FileStamp> model;
        FileStamp file;
        bool fits = false;
    };
    std::map<std::pair<std::string, std::string>, AdapterCheck> adapter_checks_;
};

} // namespace bmoe::server
