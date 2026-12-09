// Writing a file whole or not at all: through a temporary file beside it and a rename, so a crash
// or a full disk mid-write leaves the previous file, never half of one. Every file this server
// keeps or writes for another program goes through here.
#pragma once

#include <string>

namespace bmoe::server {

// Write `text` to `path` through a temporary file and a rename, making missing folders. A link is
// written through to its target, and a file replaced keeps its permissions. `owner_only`:
// the file is created readable and writable by this user alone before any byte is written. False
// with the reason.
bool write_file_atomic(const std::string & path, const std::string & text, bool owner_only, std::string & err);

} // namespace bmoe::server
