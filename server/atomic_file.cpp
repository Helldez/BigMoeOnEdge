#include "atomic_file.h"

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace bmoe::server {

bool write_file_atomic(const std::string & path, const std::string & text, bool owner_only, std::string & err) {
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.parent_path() / (p.filename().u8string() + ".tmp");
    fs::remove(tmp, ec);
    if (owner_only) {
        // Created empty and narrowed before the secret is written, so there is no moment the bytes
        // sit in a file another user may read.
        { std::ofstream create(tmp, std::ios::binary | std::ios::trunc); }
        fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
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
