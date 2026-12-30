// How the gguf files of a directory become models: a split set (llama.cpp's gguf-split naming,
// "<stem>-00002-of-00005.gguf") is one model, listed by its first shard, which is the file the
// engine opens and resolves the rest from; and what a file is for (a model, or a file that only
// goes with one). Pure rules over names and header facts, so they are tested without a model;
// the functions that read a disk (scan_model_files, model_set_stamp) only list names and sizes.
#pragma once

#include "bmoe/params.h"
#include "bmoe/probe.h"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace bmoe::server {

// True for a file name ending in ".gguf", in any case.
bool is_gguf_name(const std::string & name);

struct ShardName {
    std::string stem; // the name before "-NNNNN-of-NNNNN.gguf"
    int index = 0;    // 1-based
    int count = 0;
};

// Parses "<stem>-<5 digits>-of-<5 digits>.gguf" (any case for "of" and the extension). False for
// any other name, and for an index or a count that cannot be a shard (0, or an index past the
// count), so a file that only looks like one is listed as a model of its own.
bool parse_shard_name(const std::string & name, ShardName & out);

// The name of shard `index` of `count` of `stem`, as gguf-split writes it.
std::string shard_file_name(const std::string & stem, int index, int count);

struct ModelFiles {
    std::string folder; // where in the scanned directory it is ('/' between folders), "" for the directory itself
    std::string first;  // the file a load opens: the name itself, or shard 1 of the set
    int count = 1;      // files the model is made of
    std::vector<std::string> files; // the ones present, in shard order
    bool complete() const { return (int) files.size() == count; }
};

// The models a directory's file names make, sorted by first file. Names that are not gguf files
// are ignored; a set missing shards is still one model, with fewer files than its count.
std::vector<ModelFiles> group_model_files(const std::vector<std::string> & names);

// The models in `dir` and in each folder directly inside it, which is where a split set downloaded
// as a repository's folder lands ("<dir>/<model>/<model>-00001-of-00003.gguf"). Exactly one level:
// a folder inside a subfolder is not entered, and neither is a link to a folder, so a link cannot
// make the scan loop or reach outside `dir` through a name inside it. The one layout read deeper is
// the Hugging Face cache's (hf_cache.h), whose snapshots are where its files have names. A model found in a subfolder
// carries its name in `folder`; every name is grouped within its own folder. Opening one is still
// confine_model_path's decision (access.h), which resolves links and refuses anything outside the
// roots whatever the listing showed.
std::vector<ModelFiles> scan_model_files(const std::string & dir);

// A file as it is on disk now: what a reading of its header kept for later must still match.
struct FileStamp {
    std::string name;    // the file name, no folder
    uint64_t size = 0;   // 0 when it cannot be read
    long long mtime = 0; // the filesystem's modification time, in its own ticks; 0 when unreadable
    bool operator==(const FileStamp & o) const { return name == o.name && size == o.size && mtime == o.mtime; }
    bool operator!=(const FileStamp & o) const { return !(*this == o); }
};
FileStamp file_stamp(const std::string & path);

// The files a reading of the model at `path` depends on, as they are now: the file itself, or, for
// the first shard of a split set, every shard of that set present beside it, grouped as the
// listing groups them (group_model_files). The engine's reading of a split model takes every
// shard's header, so a reading kept against the first file alone stays wrong after a later shard
// arrives, grows or is replaced, while the first file does not change; against this it does not.
std::vector<FileStamp> model_set_stamp(const std::string & path);

// What a gguf file is for, from its header: a model to chat with, or a file that only goes with
// one. Names (`mmproj-`, `mtp-`) are a convention and not the format, so they never decide this.
enum class FileRole { Unknown, Model, Projector, Draft, Adapter, Other };

// "model", "projector", "draft", "adapter", "other"; "" for Unknown (the header could not be read).
const char * file_role_name(FileRole r);

// The role the header facts give. A projector says so (`general.type` "mmproj", or llama.cpp's
// projector architecture); a draft reads another model's layers (`<arch>.target_layers`) or is
// nothing but prediction heads (every block counted in `<arch>.nextn_predict_layers`, or, in a
// file that is not a split's, no tensor below the first head block, since heads cut out of their
// model may keep its block count); an adapter
// says so (`general.type` "adapter"); a file
// that declares another type, or no transformer blocks at all, is no causal language model. A
// model that carries its own prediction head beside its blocks is a model.
FileRole file_role(const GgufHeaderFacts & h);

// The role a file NAME suggests, for ordering and grouping a listing whose headers have not been
// read (a repository's): "mmproj" anywhere, or a draft prefix. A hint only; file_role decides.
FileRole file_role_hint(const std::string & name);

// A file beside a model, with what its header says.
struct CompanionFile {
    std::string path;
    GgufHeaderFacts header;
    uint64_t bytes = 0;
};

// Whether a file goes with a model, read from both headers; no file name decides.
//
// A Projector writes what is as wide as the model reads (its `clip.vision.projection_dim` against the
// model's `<arch>.embedding_length`), the check the library makes when it loads the pair, and has an
// encoder for an input the engine reads (`reads_media`: images; an audio-only one would only cost its
// memory). A fit is what a person may choose; a load takes a projector by itself only where it also
// belongs to the model (companion_for).
//
// An Adapter is of the model's architecture. Which weights it changes is in its tensor list, not its
// header: the library asks that too (probe.h: probe_lora_fits).
//
// For a draft the name says nothing, since a drafter's `general.name` is whatever its conversion wrote ("Qwendflash"
// beside "Qwen3.6 35B A3B"). Either kind has the model's vocabulary (the same token count and the same hash of every
// token's text) and its hidden width. A Drafter is a model of its own that reads this one's layers
// (`<arch>.target_layers`), all of them layers the model has: the facts llama.cpp's speculative driver checks the pair
// by. A DraftHead is nothing but the prediction blocks of a model of the same architecture.
bool companion_fits(CompanionKind kind, const GgufHeaderFacts & model, const GgufHeaderFacts & file);

// Whether `file` is a draft, of either kind, that the headers prove was made for another model than `model`:
// another vocabulary or width, another architecture's head, a layer read past the model's blocks. False where
// either header cannot say (a missing file, a file that is no draft), so the load says what is wrong with it.
bool draft_of_another(const GgufHeaderFacts & model, const GgufHeaderFacts & file);

// The file of `folder` a load uses with nothing named, or "" when none does. A draft: the one that
// fits; several are the person's choice, and a model that carries its own head needs no head file. The
// plan weighs what is found beside the model's own head and no draft (docs/hardware-planning.md). A
// projector: one that fits and belongs to the model, which takes both facts at once, since many models
// share one width: its `general.name` is the model's (one_model_name), or the model is alone in its folder
// (every other model there is the same one, as several quantizations of it are). Among those, the
// smallest where they are one projector in several precisions (one name), the person's choice where they
// are different ones. One that only fits is never taken by itself. An adapter: never, since it changes
// the answers.
std::string companion_for(CompanionKind kind, const GgufHeaderFacts & model, const std::vector<CompanionFile> & folder);

// The file of `kind` a load uses where the person named `named` (its path empty: none): that one where
// it fits the model, else what companion_for finds. So a file named for one model never stops another
// from loading.
std::string companion_used(CompanionKind kind,
                           const GgufHeaderFacts & model,
                           const CompanionFile & named,
                           const std::vector<CompanionFile> & folder);

// `general.name` as compared above: lowercase letters and digits, nothing else ("Qwen3.6 35B A3B" and
// "Qwen3.6-35B-A3B" are one name).
std::string name_key(const std::string & name);

// Whether two `general.name` values name one model: the same letters and digits, or the words of one
// (runs of letters and digits, lowercase) starting the other where what the longer adds does not begin
// with a bare number. "gemma-4-26B-A4B-it" and "gemma-4-26B-A4B-it-qat" are one model, a tuning of it;
// "Qwen3" and "Qwen3.6 35B A3B" are not, the second's added "6" carrying the version on.
bool one_model_name(const std::string & a, const std::string & b);

} // namespace bmoe::server
