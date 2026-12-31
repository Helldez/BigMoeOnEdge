// Backend packs (docs/desktop-app.md, "Backend packs"): which of the feed's packs apply to this
// machine, where installed ones live, and which archives may be unpacked at all. Policy only: the
// library loader is a parameter and the archive is read from tar's own listing, so every rule is
// tested without a driver, a download or a tar (tests/feed_test.cpp).
#pragma once

#include "feed.h"
#include "installed_packs.h"
#include "json_util.h"

#include "bmoe/probe.h"

#include <functional>
#include <string>
#include <vector>

namespace bmoe::server {

// Whether the library named (a bare file name, as needs_any lists it) loads on this machine.
using LibraryProbe = std::function<bool(const std::string & name)>;

// A pack applies when one of the driver libraries it names loads here: the vendor's runtime is
// there to drive, so the backend has a device to offer. No library named, no answer: false.
bool pack_applies(const FeedPack & pack, const LibraryProbe & loads);

// The packs on this machine are every front-end's (frontend/installed_packs.h).
using frontend::backend_pack_dirs;
using frontend::installed_packs;
using frontend::InstalledPack;
using frontend::k_pack_marker;
using frontend::loadable_pack_dirs;
using frontend::pack_matches_engine;
using frontend::read_pack_marker;
using frontend::write_pack_marker;

// Why an archive entry named `name` may not be unpacked, or "" when it may: it must stay inside
// the folder it is unpacked into. Refused: an empty name, an absolute one (a leading separator, a
// drive or any ':'), a backslash (a separator on Windows, where tar would follow it), a NUL, and a
// `..` segment anywhere.
std::string archive_entry_refusal(const std::string & name);

// Why an archive may not be unpacked, from tar's two listings of it: `names` (tar -t, one entry a
// line) and `verbose` (tar -tv, the same entries in the same order). Every name passes
// archive_entry_refusal; every entry is a file, a folder or a symbolic link (no hard link, no
// device); and no entry lies under a link, which would write wherever the link points before
// anything could check it. "" when it may.
std::string archive_listing_refusal(const std::vector<std::string> & names, const std::vector<std::string> & verbose);

// Why a folder an archive was unpacked into may not be kept, or "" when it may: every symbolic link
// in it points inside it (relative, no way out through `..`), and nothing in it is anything but a
// file, a folder or such a link.
std::string unpacked_tree_refusal(const std::string & dir);

// GET /api/backends: {registered, graphics, target, feed, packs, installed, restart_required}.
// `graphics` is the local graphics cards the registered backends offer ({backend, description});
// `feed` is null when no verified feed has been read; each pack of this target says whether it
// applies here and whether it is installed (and at which release).
json backends_answer(const std::vector<std::string> & registered,
                     const std::vector<GraphicsDevice> & graphics,
                     const std::string & target,
                     const Feed * feed,
                     const std::vector<InstalledPack> & installed,
                     const LibraryProbe & loads,
                     bool restart_required,
                     const std::string & engine_version);

} // namespace bmoe::server
