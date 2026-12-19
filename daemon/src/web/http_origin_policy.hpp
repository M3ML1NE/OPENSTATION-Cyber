#pragma once

#include <cctype>
#include <string_view>

namespace openstation {

// Allows native/CLI requests without an Origin header, and permits browser requests whose
// Origin scheme + host[:port] matches the HTTP Host header (case-insensitive).
inline bool is_allowed_same_origin(std::string_view origin, std::string_view host) {
    while (!origin.empty() && (origin.front() == ' ' || origin.front() == '\t')) origin.remove_prefix(1);
    while (!origin.empty() && (origin.back() == ' ' || origin.back() == '\t' || origin.back() == '/')) {
        origin.remove_suffix(1);
    }
    if (origin.empty()) return true;

    while (!host.empty() && (host.front() == ' ' || host.front() == '\t')) host.remove_prefix(1);
    while (!host.empty() && (host.back() == ' ' || host.back() == '\t')) host.remove_suffix(1);
    if (host.empty()) return false;

    auto ci_eq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };

    std::string_view authority;
    if (origin.size() > 7 && ci_eq(origin.substr(0, 7), "http://")) {
        authority = origin.substr(7);
    } else if (origin.size() > 8 && ci_eq(origin.substr(0, 8), "https://")) {
        authority = origin.substr(8);
    } else {
        return false;
    }
    const size_t slash = authority.find('/');
    if (slash != std::string_view::npos) authority = authority.substr(0, slash);
    if (authority.empty()) return false;

    return ci_eq(authority, host);
}

} // namespace openstation
