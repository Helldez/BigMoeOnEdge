// A Hugging Face repository as a source of models: what a person typed, what the repository holds,
// and the catalog entry a chosen model becomes. Pure string and JSON rules, so they are tested
// without the network; the fetching is the caller's (http_fetch.h).
//
// The catalog stays the one place a download's URLs are written: a model picked here becomes a
// catalog entry built by the server from a repository id and file names it validated, so the
// download path (the server's curl, or a phone's own downloader reading `files[].url`) does not
// change and never takes a URL from a client.
#pragma once

#include "json_util.h"
#include "model_library.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bmoe::server {

// Where a person said to look: a repository, a revision, and possibly one file in it.
struct HfRef {
    std::string repo;              // "owner/name"
    std::string revision = "main"; // a branch, tag or commit
    std::string file;              // a path inside the repository, when the text named one
};

// Reads "owner/name", or a huggingface.co / hf.co URL to a repository, a tree, a blob or a
// resolve link. Every character of the repository id, the revision and the path is checked,
// because they become a URL the server fetches and a file name it writes. False with the reason.
bool parse_hf_ref(const std::string & text, HfRef & out, std::string & error);

// One file of a repository's listing.
struct HfFile {
    std::string path; // inside the repository, with its folders
    uint64_t bytes = 0;
    std::string sha256; // the LFS object id, which is the file's SHA-256; "" when the listing has none
    // The name it is saved under, when not its own: a file standing in for a split set's missing
    // shard is saved as that shard (complete_split_sets), so the set loads as gguf-split wrote it.
    std::string save_as;
};

// The name a file of the listing is saved under: its `save_as`, else its base name.
std::string hf_file_name(const HfFile & f);

// One model a repository offers: a gguf, or a split set listed by its first shard.
struct HfModel {
    std::string name;          // the first file's path: what the model is called here and in the catalog id
    std::string quant;         // as the file name spells it ("Q4_K_M", "UD-IQ2_M"), "" when it does not
    std::vector<HfFile> files; // in shard order, the ones the listing has
    int count = 1;             // shards the set declares
    uint64_t bytes = 0;        // of the files present
    // What the file NAME suggests it is for (model_files.h: file_role_hint): the listing reads no
    // header, so this only orders and groups it. /api/hf/inspect reads the header and decides.
    std::string role = "model";
    // The projector downloaded with it, so it reads images (pair_projectors); an empty path without one.
    HfFile projector;
    bool complete() const { return (int) files.size() == count; }
};

// The models in a tree listing (the JSON array the `/api/models/<repo>/tree/<rev>` endpoint
// answers, recursive). Files that are not gguf are ignored; shards group as model_files.h groups
// a directory. Sorted by name, the files whose names suggest a model first and the companion
// files (projectors, draft heads) after them. False with the reason when the JSON is not a listing.
bool parse_hf_tree(const json & tree, std::vector<HfModel> & out, std::string & error);

// A split set's shard may live under another name in the same repository: one file shared by
// several sets (a table every quantization of a model reads), kept once, which the set loads once
// it is saved under the shard's name. The name cannot say so; the file's header can, with the keys
// gguf-split writes into every file of a set. So the lone files of a listing that has a set
// missing shards are candidates, read for their header (model_inspect.h: read_split_parts), and
// each file that declares itself file k of N completes the sets of N files missing file k.

// The lone files whose header is worth reading: the single-file models of `models`, when one of
// its split sets is missing a shard; none otherwise, so a complete listing costs no request. At
// most `max`, the listing's order.
std::vector<HfFile> hf_stand_in_candidates(const std::vector<HfModel> & models, size_t max);

// What a lone file's header says of its place in a split set (probe_gguf_header's split keys).
struct HfSplitPart {
    HfFile file;
    int split_no = -1; // 0-based, as the header has it
    int split_count = 0;
};

// Completes each split set missing shards with the parts that declare themselves those shards:
// one model per way of completing it (a set whose missing shard two files can be lists twice),
// named "<first shard>+<stand-in path>" and saved with each stand-in under the shard's name. A
// part used this way is a shard, not a model, so its own entry leaves the listing; a set no part
// completes stays as it was. At most `max_ways` models per set.
void complete_split_sets(std::vector<HfModel> & models, const std::vector<HfSplitPart> & parts, size_t max_ways);

// Gives each model of the listing the projector downloaded with it, chosen by what a listing shows:
// among the projectors in the model's folder or one above it, the one whose name holds the model's, then
// the nearest folder, then the smallest. The headers decide the pairing once both are here
// (model_files.h: companion_for). Every projector is saved under its repository's name as well, since
// repositories give theirs the same few names and one folder holds them all.
void pair_projectors(const HfRef & ref, std::vector<HfModel> & models);

// The quantization a gguf file name spells, or "".
std::string quant_from_name(const std::string & name);

// The listing's URL, and a file's resolve URL, on `endpoint` ("https://huggingface.co", or a
// mirror). The path's segments are the validated ones, so nothing is escaped.
std::string hf_tree_url(const std::string & endpoint, const HfRef & ref);
std::string hf_resolve_url(const std::string & endpoint, const HfRef & ref, const std::string & path);

// The catalog entry a model of a repository becomes: id "hf:<repo>/<first file>", one file per
// shard named by its base name, each with its resolve URL, size and (where the listing gave it) digest,
// then the projector where the model has one.
CatalogEntry hf_catalog_entry(const std::string & endpoint, const HfRef & ref, const HfModel & model);

// Whether a catalog id names an entry made here.
bool is_hf_catalog_id(const std::string & id);

// One repository a search found.
struct HfRepoHit {
    std::string id; // "owner/name"
    uint64_t downloads = 0;
    uint64_t likes = 0;
    std::string modified; // the site's lastModified, as given
    bool gated = false;   // a token is needed to read it
    // Asked for by hf_author_url only (absent from a search hit): the commit the repository is at,
    // which a discovered model's files are pinned to, and the task the repository says it is for.
    std::string sha;
    std::string pipeline_tag;
    // The model the repository's files are made from, "owner/name", read from its base_model tags
    // (the one it is a quantization of, when it says so); empty when it names none or several.
    std::string base_model;
};

// The search URL on `endpoint`: repositories with gguf files whose name matches `query`
// (percent-encoded here), the most downloaded first, at most `limit`. The fields a hit carries are
// asked for by name: the site's listing leaves `lastModified` and `gated` out unless they are.
std::string hf_search_url(const std::string & endpoint, const std::string & query, int limit);

// The listing URL of one publisher's repositories with gguf files, sorted by `sort` (a field the
// site sorts by: "downloads", "likes", "lastModified", "createdAt", "trendingScore"), the first
// first, at most `limit`, each with the fields a hit carries plus its commit and its task.
// `author` and `sort` are percent-encoded here, so a value from a data file cannot add a parameter.
std::string
hf_author_url(const std::string & endpoint, const std::string & author, const std::string & sort, int limit);

// The repositories a search listing holds (the JSON array `/api/models?search=` answers). An
// entry without an id is skipped. False with the reason when the JSON is not a listing.
bool parse_hf_search(const json & hits, std::vector<HfRepoHit> & out, std::string & error);

// The "owner/name" a repository's tags say it was made from (HfRepoHit::base_model).
std::string base_model_of(const json & tags);
// Every model a repository says it was made from (a fine-tune's, an adapter's, a merge's bases), its
// quantization left aside: none for a model trained by its own account from nothing.
std::vector<std::string> parents_of(const json & tags);
// A model's own page on the site, with its tags (what parents_of reads) and when it was created.
std::string hf_model_tags_url(const std::string & endpoint, const std::string & repo);

// What the numbers mean on this machine, in one sentence each, from facts alone: no platform,
// no name. `budget` is what this process may hold resident (0 when unknown), measured now.
//
// A model already loaded holds part of the machine, and loading another unloads it first, so the
// question "what happens if I load this" is asked of the budget with that part given back. The
// session's own account of what it holds is its plan's memory ledger; with one, the verdict is set
// against `budget + session_held` (no more than `memory_total`, where known) and says so. A session
// loaded without a plan has no account, and the verdict says the figure was measured with it loaded.
struct FitInputs {
    uint64_t file_bytes = 0;    // the whole model
    uint64_t present_bytes = 0; // already on disk, complete files only
    uint64_t beside_bytes = 0;  // still to download beside the model: its projector
    uint64_t disk_free = 0;     // in the models directory
    uint64_t dense_bytes = 0;   // everything but the experts
    // Of dense_bytes, the tables the graph only gathers rows from (model_probe: an embedding table
    // not tied to the head). The plan leaves them mapped, so they are not resident: a per-layer
    // table can be most of the dense bytes, and counting it refused models that run here.
    uint64_t mapped_bytes = 0;
    uint64_t token_cycle = 0; // the expert bytes one token touches
    uint64_t budget = 0;      // residency budget, 0 unknown
    bool readable = false;    // the header parsed
    bool is_moe = false;
    bool streamable = false;
    std::string refusal; // why a MoE is not streamed, when it is not
    // model_files.h: file_role_name of the header. Anything but "model" is a companion file or
    // no language model at all, which nothing here can run.
    std::string role = "model";
    uint64_t memory_total = 0; // the machine's, 0 unknown: a ceiling for the credited budget
    std::string session_model; // the model loaded now, "" when none
    uint64_t session_held = 0; // what its plan's ledger holds, 0 when it has no ledger
};
struct FitVerdict {
    bool downloadable = true; // false when the disk cannot take it, or the file is not a model
    std::string mode;         // "streams", "plain mmap", "not a model", "not readable"
    std::string disk;         // the disk sentence
    std::string memory;       // the memory sentence
    uint64_t budget = 0;      // the budget the memory sentence was set against
    // The answer in one code and one line, the line a UI shows as the verdict's headline and the
    // code what it colours by: "fits", "no_streaming", "will_not_fit", "no_disk", "companion", "not_a_model",
    // "unknown". Decided here from the facts above, so no client keeps a threshold of its own.
    std::string fit;
    std::string headline;
    // The same answer for a person who is not choosing an engine: one sentence with no engine
    // term in it, and the tone it is said in ("ok", "warn", "err", or "" where nothing is claimed),
    // which a UI maps to a colour and nothing else. A first run shows these two; the headline and
    // the memory sentence stay behind them, for whoever asks how it was checked.
    std::string summary;
    std::string tone;
};
FitVerdict fit_verdict(const FitInputs & in);

} // namespace bmoe::server
