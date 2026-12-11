// Small file helpers the server's files share, each written once.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace bmoe::server {

// The size of `p`, or 0 when it cannot be read (a file not there yet reads as empty).
inline uint64_t file_size_or_zero(const std::filesystem::path & p) {
    std::error_code ec;
    const auto n = std::filesystem::file_size(p, ec);
    return ec ? 0 : (uint64_t) n;
}

// The whole of `p`, bytes as stored, into `out`. False when it cannot be opened.
inline bool read_file_bytes(const std::filesystem::path & p, std::string & out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

} // namespace bmoe::server
