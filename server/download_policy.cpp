#include "download_policy.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace bmoe::server {

bool is_transient_curl_exit(int rc) {
    switch (rc) {
    case 6:  // could not resolve host: the line is down, or DNS has not come back with it
    case 7:  // could not connect
    case 16: // HTTP/2 framing error
    case 18: // partial file: the body ended before the length it announced
    case 28: // operation timed out
    case 35: // TLS handshake failed
    case 52: // the server answered nothing
    case 55: // failure sending
    case 56: // failure receiving: the connection was reset mid-transfer
    case 92: // HTTP/2 stream error
        return true;
    default:
        return false;
    }
}

std::chrono::seconds download_retry_delay(int failed) {
    std::chrono::seconds d = k_download_retry_first_delay;
    for (int i = 1; i < failed && d < k_download_retry_max_delay; ++i)
        d *= 2;
    return d < k_download_retry_max_delay ? d : k_download_retry_max_delay;
}

uint64_t bytes_still_needed(uint64_t expected, uint64_t on_disk) {
    return expected > on_disk ? expected - on_disk : 0;
}

std::string gb_label(uint64_t bytes) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f GB", (double) bytes / 1e9);
    return buf;
}

std::string free_space_refusal(uint64_t needed, uint64_t available) {
    if (available == 0 || needed <= available) return "";
    return "needs " + gb_label(needed) + " more, only " + gb_label(available) + " free";
}

bool is_plain_file_name(const std::string & name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string::npos &&
           name.find('\0') == std::string::npos;
}

bool is_sha256_hex(const std::string & text) {
    if (text.size() != 64) return false;
    for (char c : text)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

std::string digest_refusal(const std::string & expected, const std::string & actual) {
    if (expected.empty() || actual == expected) return "";
    return "the file's SHA-256 is " + actual.substr(0, 12) + "..., the catalog names " + expected.substr(0, 12) +
           "...: it is not the file the catalog lists";
}

std::string curl_protocols(const std::string & url, const std::string & endpoint) {
    if (url.compare(0, 8, "https://") == 0) return "=https";
    // Under the endpoint means its host and a path: the '/' after it keeps "http://mirror.lan" from
    // vouching for "http://mirror.lan.example.com" or "http://mirror.lan@elsewhere".
    const bool http_endpoint = endpoint.size() > 7 && endpoint.compare(0, 7, "http://") == 0;
    if (http_endpoint && url.size() > endpoint.size() && url.compare(0, endpoint.size(), endpoint) == 0 &&
        url[endpoint.size()] == '/')
        return "=http,https";
    return "";
}

std::string catalog_file_refusal(const std::string & name,
                                 const std::string & url,
                                 const std::string & sha256,
                                 const std::string & endpoint) {
    if (!is_plain_file_name(name)) return "'" + name + "' is not a plain file name";
    if (curl_protocols(url, endpoint).empty())
        return name + ": the URL is not https (plain http only under the --hf-endpoint mirror)";
    if (!sha256.empty() && !is_sha256_hex(sha256)) return name + ": sha256 is not 64 lowercase hex digits";
    return "";
}

bool partial_file_path(const std::string & models_dir, const std::string & name, std::string & out) {
    if (models_dir.empty() || !is_plain_file_name(name)) return false;
    // A plain name joined to the folder cannot leave it; the check below holds that against a
    // filesystem that reads a name differently (a drive-relative one on Windows).
    const fs::path dir = fs::u8path(models_dir);
    const fs::path p = dir / fs::u8path(name + ".part");
    if (p.parent_path() != dir || p.filename().u8string() != name + ".part") return false;
    out = p.u8string();
    return true;
}

bool delete_partial_files(const std::string & models_dir,
                          const std::vector<std::string> & names,
                          uint64_t & freed,
                          std::string & err) {
    freed = 0;
    std::vector<fs::path> parts;
    for (const std::string & n : names) {
        std::string p;
        if (!partial_file_path(models_dir, n, p)) {
            err = "'" + n + "' is not a plain file name";
            return false;
        }
        parts.push_back(fs::u8path(p));
    }
    for (const fs::path & p : parts) {
        std::error_code ec;
        // symlink_status: a link named like a part is removed as the link, never followed.
        const fs::file_status st = fs::symlink_status(p, ec);
        if (ec || !fs::exists(st)) continue;
        if (fs::is_directory(st)) {
            err = p.filename().u8string() + " is a directory, not a partial download";
            return false;
        }
        std::error_code size_ec;
        const auto size = fs::is_regular_file(st) ? fs::file_size(p, size_ec) : 0;
        const uint64_t n = size_ec ? 0 : (uint64_t) size;
        if (!fs::remove(p, ec) || ec) {
            err = "could not delete " + p.filename().u8string() + (ec ? ": " + ec.message() : "");
            return false;
        }
        freed += n;
    }
    return true;
}

std::vector<std::string> distinct_scan_dirs(const std::string & models_dir, std::vector<std::string> scan_dirs) {
    std::set<fs::path> seen;
    const auto key = [](const std::string & d) {
        std::error_code ec;
        const fs::path p = fs::weakly_canonical(fs::u8path(d), ec);
        return ec ? fs::u8path(d) : p;
    };
    seen.insert(key(models_dir));
    std::vector<std::string> out;
    for (std::string & d : scan_dirs)
        if (!d.empty() && seen.insert(key(d)).second) out.push_back(std::move(d));
    return out;
}

std::string model_folders_refusal(const std::string & models_dir,
                                  const std::vector<std::string> & scan_dirs,
                                  std::string & out_dir,
                                  std::vector<std::string> & out_scans) {
    if (models_dir.empty() || !fs::u8path(models_dir).is_absolute())
        return "the models folder must be an absolute path";
    std::error_code ec;
    for (const std::string & d : scan_dirs)
        if (!d.empty() && !fs::u8path(d).is_absolute()) return "'" + d + "' is not an absolute path";
    const fs::path dir = fs::u8path(models_dir).lexically_normal();
    fs::create_directories(dir, ec);
    if (!fs::is_directory(dir, ec)) return "'" + models_dir + "' could not be created as a folder";
    for (const std::string & d : scan_dirs)
        if (!d.empty() && !fs::is_directory(fs::u8path(d), ec)) return "'" + d + "' is not a folder";
    // Downloads write here: find out now, not halfway through a transfer.
    const fs::path probe = dir / ".bmoe-write-test";
    bool ok = false;
    {
        std::ofstream f(probe, std::ios::trunc);
        ok = static_cast<bool>(f << "ok");
    }
    fs::remove(probe, ec);
    if (!ok) return "'" + models_dir + "' does not accept new files";
    out_dir = dir.u8string();
    out_scans = distinct_scan_dirs(out_dir, scan_dirs);
    return "";
}

} // namespace bmoe::server
