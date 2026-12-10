// See probe_backends.h for the boundary this file is on.
//
// The record is one JSON file in the data folder, read at start and rewritten at start: a module's
// identity is its file's size and change time, so a driver update — a file replaced — makes the
// entry stale and the module is asked again. The marker is a file with the module's name in it,
// written before this process loads a module and removed after it finished; a start that finds one
// was a start stopped while loading, and asks again whatever the record said.

#include "probe_backends.h"

#include "backend_env.h"

#include "bmoe/log.h"
#include "bmoe/probe.h"

#include "../core/src/io/platform_io.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

namespace bmoe::frontend {

namespace {

// The record's name in the data folder. `backends/` is the pack folders' own; this is a front-end's
// own file beside them.
fs::path record_path(const std::string & data_dir) {
    return fs::u8path(data_dir) / "backends" / "load-record.json";
}

// The marker for one module: <data>/backends/loading-<file>. Its presence is the only content that
// matters, so it is written empty and read for existence.
fs::path marker_path(const std::string & data_dir, const std::string & module_path) {
    const size_t slash = module_path.find_last_of("/\\");
    const std::string file = slash == std::string::npos ? module_path : module_path.substr(slash + 1);
    return fs::u8path(data_dir) / "backends" / ("loading-" + file);
}

// One entry of the record: enough of a file's identity that replacing it — a driver update — makes
// the entry stale. No absolute path: the record moves with a data folder, and a release unpacked
// beside another one is a different file even where the bytes are the same.
struct RecordEntry {
    std::string file;
    uintmax_t size = 0;
    std::int64_t mtime = 0;
    std::string verdict; // "loaded" | "timed-out" | "failed"
};

std::string to_text(ModuleVerdict v) {
    switch (v) {
    case ModuleVerdict::Loaded:
        return "loaded";
    case ModuleVerdict::TimedOut:
        return "timed-out";
    case ModuleVerdict::Failed:
        return "failed";
    case ModuleVerdict::Untested:
        return "";
    }
    return "";
}

// The record as one line per entry: `file\tsize\tmtime\tverdict`. Written to be read by this same
// code and by a person with a text editor, which a broken machine's owner may become.
std::map<std::string, RecordEntry> read_record(const std::string & data_dir) {
    std::map<std::string, RecordEntry> out;
    std::error_code ec;
    const fs::path p = record_path(data_dir);
    if (!fs::is_regular_file(p, ec)) return out;
    std::ifstream in(p, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        RecordEntry e;
        std::string size, mtime;
        if (std::getline(ls, e.file, '\t') && std::getline(ls, size, '\t') && std::getline(ls, mtime, '\t') &&
            std::getline(ls, e.verdict)) {
            e.size = (uintmax_t) strtoull(size.c_str(), nullptr, 10);
            e.mtime = (int64_t) strtoll(mtime.c_str(), nullptr, 10);
            out[e.file] = e;
        }
    }
    return out;
}

void write_record(const std::string & data_dir, const std::map<std::string, RecordEntry> & entries) {
    std::error_code ec;
    const fs::path p = record_path(data_dir);
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    for (const auto & [file, e] : entries)
        out << e.file << '\t' << e.size << '\t' << e.mtime << '\t' << e.verdict << '\n';
}

RecordEntry entry_of(const std::string & data_dir, const std::string & module_path, ModuleVerdict v) {
    RecordEntry e;
    const size_t slash = module_path.find_last_of("/\\");
    e.file = slash == std::string::npos ? module_path : module_path.substr(slash + 1);
    std::error_code ec;
    const fs::path p = fs::u8path(module_path);
    e.size = fs::file_size(p, ec);
    const fs::file_time_type t = fs::last_write_time(p, ec);
    if (!ec)
        e.mtime = (int64_t) t.time_since_epoch().count();
    else
        e.size = 0, e.mtime = 0; // the identity of a file that cannot be asked about is nothing
    e.verdict = to_text(v);
    return e;
}

bool entry_covers(const RecordEntry & e, const std::string & data_dir, const std::string & module_path) {
    std::error_code ec;
    const fs::path p = fs::u8path(module_path);
    const uintmax_t size = fs::file_size(p, ec);
    if (ec || size != e.size) return false;
    const fs::file_time_type t = fs::last_write_time(p, ec);
    if (ec || (int64_t) t.time_since_epoch().count() != e.mtime) return false;
    return e.file == p.filename().u8string();
}

// One module, loaded in a child of this process: the child runs the same executable with
// --probe-backends <path>, which loads the module and nothing else and answers on one line. The
// child that does not finish is the answer about the module — the rule the device probes already
// apply (server/http_server.cpp), because a module's init is where a driver can stop a process
// for as long as it lives (#862), and no thread it stopped can be taken back.
bool child_says_module_loads(const std::string & module_path, const std::vector<std::string> & extra_dirs) {
    std::string out;
    const pio::ChildResult r = pio::run_self({"--probe-backends", module_path}, kBackendLoadBoundS, &out);
    if (r.outcome == pio::ChildOutcome::TimedOut) return false;
    if (r.outcome != pio::ChildOutcome::Exited || r.code != 0) return false;
    // The child's last word: `loading <file> ... ok` on the one line it prints on success.
    return out.rfind("ok") != std::string::npos;
}

// One folder's module files with the facts a decision needs.
struct ModuleEntry {
    std::string file;
    int score = 0;
};

// How ggml names a backend module (ggml-backend-reg.cpp: backend_filename_prefix/extension),
// mirrored because it is a format, not an API: "cpu" for ggml-cpu-haswell.dll, "vulkan" for
// ggml-vulkan.dll, "" for a file that is no module of the kind.
#if defined(_WIN32)
inline constexpr const char * kModulePrefix = "ggml-";
inline constexpr const char * kModuleExtension = ".dll";
#else
inline constexpr const char * kModulePrefix = "libggml-";
inline constexpr const char * kModuleExtension = ".so";
#endif

std::string module_backend_name(const std::string & file) {
    const std::string prefix = kModulePrefix, ext = kModuleExtension;
    if (file.size() <= prefix.size() + ext.size() || file.compare(0, prefix.size(), prefix) != 0 ||
        file.compare(file.size() - ext.size(), ext.size(), ext) != 0)
        return "";
    const std::string rest = file.substr(prefix.size(), file.size() - prefix.size() - ext.size());
    const size_t dash = rest.find('-');
    return dash == std::string::npos ? rest : rest.substr(0, dash);
}

// One folder's module files with the facts a decision needs, read the way register_backends reads
// them: asked of the module, not of its name (pio::probe_module), so the base library a backend
// links against - no backend init of its own - is never a candidate.
std::vector<ModuleEntry> probed_modules_of(const std::string & dir) {
    std::vector<ModuleEntry> out;
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        const std::string file = it->path().filename().u8string();
        if (module_backend_name(file).empty()) continue;
        const pio::ModuleFacts facts = pio::probe_module((fs::u8path(dir) / fs::u8path(file)).u8string());
        if (!facts.loaded || !facts.backend_init) continue;
        out.push_back({file, facts.score});
    }
    std::sort(out.begin(), out.end(), [](const ModuleEntry & a, const ModuleEntry & b) { return a.file < b.file; });
    return out;
}

} // namespace

std::vector<std::string> probe_candidates(const std::vector<std::string> & extra_dirs) {
    // What register_backends would load, asked the same way it asks (bmoe/probe.h): the non-CPU
    // modules beside the executable - the ones whose init runs a driver's code, which is where a
    // load can stop - and then the packs' one module per backend. The CPU is left to ggml's own
    // choice: it is linked in on the platforms that load the rest as modules, and where it is a
    // module its variants are chosen by the score they export, a read that cannot stop.
    std::vector<std::string> out;
    const std::string self = pio::self_path();
    if (self.empty()) return out;
    const size_t slash = self.find_last_of("/\\");
    const std::string exe_dir = slash == std::string::npos ? std::string(".") : self.substr(0, slash);
    const std::vector<ModuleEntry> beside_exe = probed_modules_of(exe_dir);
    for (const ModuleEntry & e : beside_exe) {
        const std::string backend = module_backend_name(e.file);
        if (backend == "cpu" || backend.empty()) continue;
        out.push_back((fs::u8path(exe_dir) / fs::u8path(e.file)).u8string());
    }
    for (const std::string & m : extra_backend_modules(exe_dir, extra_dirs))
        out.push_back(m);
    return out;
}

void forget_record_for(const std::string & module_path, const std::string & data_dir) {
    std::error_code ec;
    fs::remove(marker_path(data_dir, module_path), ec);
    // The record is left alone: a marker means the record's own verdict for this file may have
    // been written by a start that never saw the module finish, and verdict_for asks again by
    // checking the marker before it reads the record. Removing the marker is what makes the next
    // start a normal one again.
}

ModuleVerdict verdict_for(const std::string & module_path,
                          const std::string & data_dir,
                          const std::vector<std::string> & extra_dirs) {
    std::error_code ec;
    // A start stopped while loading this module: ask again, whatever the record says.
    if (fs::exists(marker_path(data_dir, module_path), ec)) {
        log_printf(LogLevel::Warn, "a start stopped while loading %s: probing it again",
                   fs::u8path(module_path).filename().u8string().c_str());
        fs::remove(marker_path(data_dir, module_path), ec);
    } else {
        const auto record = read_record(data_dir);
        const auto it = record.find(fs::u8path(module_path).filename().u8string());
        if (it != record.end() && entry_covers(it->second, data_dir, module_path)) {
            if (it->second.verdict == "loaded") return ModuleVerdict::Loaded;
            if (it->second.verdict == "timed-out") return ModuleVerdict::TimedOut;
            if (it->second.verdict == "failed") return ModuleVerdict::Failed;
        }
    }
    // No record that covers this file: ask a child. What the child loads warms the driver's own
    // cache too, so a legitimately slow first load pays the bound once and is fast from the second.
    log_printf(LogLevel::Info, "probing backend module %s in a child process (bound %.0f s)",
               fs::u8path(module_path).filename().u8string().c_str(), kBackendLoadBoundS);
    const bool loads = child_says_module_loads(module_path, extra_dirs);
    const ModuleVerdict v = loads ? ModuleVerdict::Loaded : ModuleVerdict::TimedOut;
    auto record = read_record(data_dir);
    record[fs::u8path(module_path).filename().u8string()] = entry_of(data_dir, module_path, v);
    write_record(data_dir, record);
    return v;
}

} // namespace bmoe::frontend
