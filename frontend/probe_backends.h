// What every front-end does the same way about a backend module whose load may never return
// (#862): it is loaded in a child of this process first, the child that does not finish is killed
// and its module is left out, and the verdict is remembered so a normal start pays nothing. No
// engine in it — the module list and the loading are core's (bmoe/probe.h), the deciding and the
// remembering are a front-end's, because they are about running this program again.
#pragma once

#include <string>
#include <vector>

namespace bmoe::frontend {

// What happened to one module when a front-end asked about it.
enum class ModuleVerdict {
    Untested, // never asked; the module loads as it always did
    Loaded,   // finished loading in a child: load it in this process too
    TimedOut, // did not finish in the child within the bound: leave it out, say so
    Failed,   // the child ended by itself before finishing (a crash in its init): leave it out
};

// The bound a module's load is given in the child, in seconds. It has to separate a slow load —
// a driver compiling its kernels on first use, which the child's load warms for the next — from
// one that never returns (#862's shapes: a silent stall, a tight loop). Generous, because
// exceeding it is visible and retryable, never silent.
inline constexpr double kBackendLoadBoundS = 120.0;

// The modules that would load beside the executable (core's list, bmoe/probe.h) without the CPU
// ones: the CPU backend is linked in on the platforms that load the rest as modules, and where
// it is not, a CPU module's variants are chosen by the score they export rather than left to a
// bound. GPU modules are what can stop inside a driver.
std::vector<std::string> probe_candidates(const std::vector<std::string> & extra_dirs);

// One module's verdict, from the record if there is one and from a fresh child probe if the
// record does not cover this file. `extra_dirs` are the front-end's backend folders, as
// register_backends takes them; `data_dir` is where the record is kept. Says what it did through
// the log (the engine's port, bmoe/log.h) so the start's own words tell the story: the probe, its
// outcome, and a module left out with why and for how to try again.
ModuleVerdict
verdict_for(const std::string & module_path, const std::string & data_dir, const std::vector<std::string> & extra_dirs);

// The paths whose verdicts verdict_for() would answer from the record — the load marker a
// previous start left behind turns into a fresh ask, because a start stopped while loading a
// module says the record may have been written by a load that never saw the module finish.
void forget_record_for(const std::string & module_path, const std::string & data_dir);

} // namespace bmoe::frontend
