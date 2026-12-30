// What a model is before a byte of it is downloaded: its gguf header, read from where the file is
// kept through a range request, parsed by the planner's own model probe (the one reading the listing,
// the plan and the load all use), and set against this machine's memory and disk.
#pragma once

#include "header_facts.h"
#include "hf_repo.h"
#include "http_fetch.h"
#include "json_util.h"
#include "model_library.h"

#include "bmoe/model_profile.h"
#include "bmoe/probe.h"

#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace bmoe::server {

// The model loaded now, as the engine host knows it: its file name and what its plan's memory
// ledger holds (0 when it was loaded without a plan). Loading the inspected model unloads it, so
// the verdict gives that back (hf_repo.h: FitInputs). An empty name is no model loaded.
struct LoadedSession {
    std::string model;
    uint64_t held_bytes = 0;
};

// One file of a model as the check needs it: the name it has once downloaded, where its bytes are
// now, and how many they are (0 when not known).
// What the rules would make of a model on this machine (planner_adapter.h, estimate_model), for an
// inspection to carry as `estimate`; empty where there is no measured machine to price it on.
using ModelEstimate = std::function<json(const ModelProfile &)>;

struct RemoteFile {
    std::string name;
    std::string url;
    uint64_t bytes = 0;
    bool beside = false; // downloaded beside the model (its projector): counted on the disk, never read
};

// Headers already read, by the first file's URL (which names the repository, the commit and the file):
// a file at a commit never changes, so it is read once per run of the server.
class HeaderCache {
public:
    bool find(const std::string & key, RemoteHeader & out) const;
    void put(const std::string & key, const RemoteHeader & h);

private:
    mutable std::mutex m_;
    std::map<std::string, RemoteHeader> entries_;
};

// This machine now, as a check sets a model against it: what the process may hold, and the disk the
// download would land on.
struct MachineNow {
    HardwareProfile hw;
    uint64_t disk_free = 0;
};
MachineNow machine_now(const std::string & models_dir);

// Where read_remote_header keeps what it read of each model (the data folder's `model-facts`): not the
// header's bytes (megabytes, most of them the vocabulary) but what the probes made of them, a few
// kilobytes of JSON, so a model checked again after a restart is answered from here instead of the
// network. Named by the files' URLs and sizes, which a pinned commit keeps the same; read only by the
// engine version that wrote it, so a probe that learns a new fact reads the header again. Empty (the
// default) keeps nothing.
void keep_headers_in(const std::string & dir);

// The header of a model given as its files in shard order, fetched into `scratch_dir` (removed before
// this returns) and parsed by the planner's own probes. False with the reason when a file could not be
// fetched at all; a header that fetched and did not parse is `ok` false, not an error.
bool read_remote_header(HttpFetch & net,
                        const std::vector<RemoteFile> & files,
                        const std::string & token,
                        const std::string & scratch_dir,
                        RemoteHeader & out,
                        std::string & error);

// A model's check from its header: `model`, `machine`, `verdict` (with `runs_here` and `good_here`,
// model_pick.h) and, priced where the machine is measured, `estimate`, written into `out`.
void judge_remote_files(const RemoteHeader & h,
                        const std::vector<RemoteFile> & files,
                        const std::string & models_dir,
                        const LoadedSession & loaded,
                        const MachineNow & machine,
                        json & out,
                        const ModelEstimate & estimate = {},
                        bool bits_floor = true);

// The check itself, of a model given as its files in shard order, wherever they are kept: `model`
// (what the header says it is), `machine` (what this process may hold, free disk in `models_dir`,
// what is already there) and `verdict` (hf_repo.h: fit_verdict) are written into `out`, whose
// other keys are the caller's. The headers are fetched into `scratch_dir` and removed before this
// returns. False with the reason when a file could not be fetched at all; a header that fetched
// and did not parse is a fact in the answer, not an error.
bool inspect_remote_files(HttpFetch & net,
                          const std::vector<RemoteFile> & files,
                          const std::string & token,
                          const std::string & scratch_dir,
                          const std::string & models_dir,
                          const LoadedSession & loaded,
                          json & out,
                          std::string & error,
                          const ModelEstimate & estimate = {});

// The /api/models/inspect object for a catalog entry (model_library.h), shipped or added: its id,
// title, quant, size and file count, with the check's three objects. The entry's own URLs are the
// ones read, so a model is checked where its download would come from. No token goes with the
// request: an entry's URL may be on any host (url_entry.h), and a repository's token is for the
// repository alone.
bool inspect_catalog_entry(HttpFetch & net,
                           const CatalogEntry & entry,
                           const std::string & scratch_dir,
                           const std::string & models_dir,
                           const LoadedSession & loaded,
                           json & out,
                           std::string & error,
                           const ModelEstimate & estimate = {});

// The /api/hf/inspect object for `model` of `ref`: the model's facts (architecture, experts,
// bytes by group, whether it streams, what the file is for), the machine's (what this process may
// hold, free disk in `models_dir`, what is already there) and the verdict (hf_repo.h: fit_verdict),
// with `loaded` given back: inspect_remote_files over the repository's resolve URLs.
bool inspect_remote_model(HttpFetch & net,
                          const std::string & endpoint,
                          const HfRef & ref,
                          const HfModel & model,
                          const std::string & token,
                          const std::string & scratch_dir,
                          const std::string & models_dir,
                          const LoadedSession & loaded,
                          json & out,
                          std::string & error,
                          const ModelEstimate & estimate = {});

// A family of one repository (its variants ascending by size, at `ref`'s commit), checked as one model:
// one header read (the median variant's), each variant priced on it scaled to its size, the rule's pick
// (model_pick.h) confirmed on its own header. `out` is the picked variant's check as
// inspect_remote_model writes it, with `picked` (its catalog id, name, quant and size), `weighed` (the
// variants priced) and `headers_read`; `family_id` is the id the answer carries.
bool inspect_family(HttpFetch & net,
                    const std::string & endpoint,
                    const HfRef & ref,
                    const std::vector<HfModel> & variants,
                    const std::string & family_id,
                    const std::string & scratch_dir,
                    const std::string & models_dir,
                    const LoadedSession & loaded,
                    HeaderCache & cache,
                    json & out,
                    std::string & error,
                    const ModelEstimate & estimate = {});

// The split keys of a listing's lone files (hf_repo.h: hf_stand_in_candidates), each read from
// the first bytes of the file on `endpoint`; the files that declare a place in a split set. A file
// that cannot be fetched or does not parse is left out.
std::vector<HfSplitPart> read_split_parts(HttpFetch & net,
                                          const std::string & endpoint,
                                          const HfRef & ref,
                                          const std::vector<HfFile> & candidates,
                                          const std::string & token,
                                          const std::string & scratch_dir);

} // namespace bmoe::server
