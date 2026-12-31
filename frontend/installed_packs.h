// The backend packs a person installed (docs/desktop-app.md, "Backend packs"): where they live in the
// data folder, which of them this release may load, and what a module needs before its load. The
// server installs them; every front-end loads the same ones, so a card's backend added in the app
// is there for bmoe-cli too.
#pragma once

#include <string>
#include <vector>

namespace bmoe::frontend {

// A pack id as it becomes a folder name: lowercase letters, digits and '-', not starting with
// '-', at most 32 characters.
bool is_pack_id(const std::string & id);

// The folder packs are installed under, for a data folder.
std::string backends_root(const std::string & data_dir);

// The folders under `backends_root` the engine loads backend modules from: one per installed pack,
// by name, sorted. A name starting with '.' is an install in flight or one being replaced, never
// loaded.
std::vector<std::string> backend_pack_dirs(const std::string & backends_root);

// What an installed pack says of itself, kept beside its files as pack.json.
struct InstalledPack {
    std::string id;
    std::string version; // the release it came from
    std::string sha256;  // of the archive it was unpacked from
};

inline constexpr const char * k_pack_marker = "pack.json";

bool read_pack_marker(const std::string & pack_dir, InstalledPack & out);
bool write_pack_marker(const std::string & pack_dir, const InstalledPack & pack, std::string & err);

// Every installed pack under `backends_root`, by its marker (a folder without one is not counted).
std::vector<InstalledPack> installed_packs(const std::string & backends_root);

// Whether a pack whose marker says `pack_version` may be loaded by an engine of `engine_version`:
// only the release it was built for. A backend module is compiled against one ggml, and ggml's own
// check of a module does not see everything that changes between two of them (an operation renumbered
// under an unchanged module version, as one llama.cpp bump did): a module of another release can
// load, and then compute the wrong thing or end the process at its first graph.
bool pack_matches_engine(const std::string & pack_version, const std::string & engine_version);

// backend_pack_dirs, less the packs this engine may not load: a folder whose marker names another
// release is left out, and said in `skipped` as "<id> (<its release>)". A folder with no marker is
// not an install of this server (a pack extracted there by hand) and is loaded as it was: nothing
// says what it was built for. A pack skipped here stays on disk and stays listed, so the next
// install replaces it.
std::vector<std::string> loadable_pack_dirs(const std::string & backends_root,
                                            const std::string & engine_version,
                                            std::vector<std::string> * skipped = nullptr);

// loadable_pack_dirs of a data folder for this engine, each pack left out said on stderr.
std::vector<std::string> packs_to_load(const std::string & data_dir);

// Readies the backend modules about to be loaded from folders other than the executable's (the
// packs, docs/backends.md), so the libraries each carries beside itself are found. On Windows a
// module loaded by its path looks for its own dependencies in the program's folder and the
// system's, not its own: each is loaded first with its folder searched. Elsewhere a module finds
// them through its run path, and this does nothing.
void prepare_backend_modules(const std::vector<std::string> & module_paths);

} // namespace bmoe::frontend
