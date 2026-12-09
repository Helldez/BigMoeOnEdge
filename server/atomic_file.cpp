#include "atomic_file.h"

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace bmoe::server {

bool write_file_atomic(const std::string & path, const std::string & text, bool owner_only, std::string & err) {
    std::error_code ec;
    fs::path p = fs::u8path(path);
    // A link is written through, not replaced: a settings file kept elsewhere and linked here (a
    // dotfiles checkout) stays where it lives, and the link stays a link.
    if (fs::is_symlink(p, ec)) {
        const fs::path target = fs::canonical(p, ec);
        if (ec) {
            err = "could not follow the link " + p.u8string() + ": " + ec.message();
            return false;
        }
        p = target;
    }
    fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.parent_path() / (p.filename().u8string() + ".tmp");
    fs::remove(tmp, ec);
    // A file being replaced keeps its permissions: one only its owner may read stays so. A new file
    // gets the default, or owner-only when asked.
    const fs::file_status before = fs::status(p, ec);
    const bool replacing = !ec && fs::is_regular_file(before);
    if (owner_only || replacing) {
        // Created empty and narrowed before any byte is written, so there is no moment the bytes
        // sit in a file another user may read.
        { std::ofstream create(tmp, std::ios::binary | std::ios::trunc); }
        const fs::perms keep =
            owner_only ? fs::perms::owner_read | fs::perms::owner_write : before.permissions() & fs::perms::mask;
        fs::permissions(tmp, keep, fs::perm_options::replace, ec);
    }
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << text;
        f.flush();
        if (!f) {
            err = "could not write " + tmp.u8string();
            return false;
        }
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        err = "could not replace " + p.u8string() + ": " + ec.message();
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

} // namespace bmoe::server
