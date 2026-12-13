// Small string helpers the server's files share, so each is written once and means the same thing
// everywhere: ASCII case folding and whitespace as <cctype> has it in the "C" locale.
#pragma once

#include <cctype>
#include <string>

namespace bmoe::server {

inline bool starts_with(const std::string & s, const std::string & prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

inline std::string lower(std::string s) {
    for (char & c : s)
        c = (char) std::tolower((unsigned char) c);
    return s;
}

// `s` without the whitespace (std::isspace) at either end.
inline std::string trim(const std::string & s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char) s[b]))
        ++b;
    while (e > b && std::isspace((unsigned char) s[e - 1]))
        --e;
    return s.substr(b, e - b);
}

} // namespace bmoe::server
