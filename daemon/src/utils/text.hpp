#pragma once

#include <cctype>
#include <string>

namespace openstation {

inline std::string ascii_and_ru_lower(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(in[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(std::tolower(c)));
        } else if (c == 0xD0 && i + 1 < in.size()) {
            unsigned char n = static_cast<unsigned char>(in[i + 1]);
            if (n == 0x81) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5)); // Ё -> е
            } else if (n >= 0x90 && n <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(n + 0x20)); // А..П -> а..п
            } else if (n >= 0xA0 && n <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(n - 0x20)); // Р..Я -> р..я
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(n));
            }
            ++i;
        } else if (c == 0xD1 && i + 1 < in.size()) {
            unsigned char n = static_cast<unsigned char>(in[i + 1]);
            if (n == 0x91) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5)); // ё -> е
            } else {
                out.push_back(static_cast<char>(c));
                out.push_back(static_cast<char>(n));
            }
            ++i;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// Longest prefix of at most max_bytes that does not split a UTF-8 sequence. Text sent to
// Gemini Live must stay valid UTF-8: a broken byte makes the server close with 1007.
inline std::string utf8_prefix(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

// Length of the valid UTF-8 sequence starting at s[i] (RFC 3629: no overlongs, no surrogates,
// nothing above U+10FFFF), or 0 when the bytes there are not valid UTF-8.
inline size_t utf8_valid_seq_len(const std::string& s, size_t i) {
    const auto b = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const size_t n = s.size();
    const unsigned char c = b(i);
    if (c < 0x80) return 1;
    auto cont = [&](size_t k) { return k < n && (b(k) & 0xC0) == 0x80; };
    if (c >= 0xC2 && c <= 0xDF) return cont(i + 1) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (!cont(i + 1) || !cont(i + 2)) return 0;
        const unsigned char c1 = b(i + 1);
        if (c == 0xE0 && c1 < 0xA0) return 0;  // overlong
        if (c == 0xED && c1 > 0x9F) return 0;  // UTF-16 surrogate
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (!cont(i + 1) || !cont(i + 2) || !cont(i + 3)) return 0;
        const unsigned char c1 = b(i + 1);
        if (c == 0xF0 && c1 < 0x90) return 0;  // overlong
        if (c == 0xF4 && c1 > 0x8F) return 0;  // above U+10FFFF
        return 4;
    }
    return 0;
}

inline bool utf8_is_valid(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const size_t n = utf8_valid_seq_len(s, i);
        if (n == 0) return false;
        i += n;
    }
    return true;
}

// Replaces every invalid byte with U+FFFD so the text is safe for WebSocket text frames
// (RFC 6455 requires valid UTF-8; Gemini closes the session with 1007 otherwise).
inline std::string utf8_sanitize(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const size_t n = utf8_valid_seq_len(s, i);
        if (n == 0) {
            out += "\xEF\xBF\xBD";
            ++i;
        } else {
            out.append(s, i, n);
            i += n;
        }
    }
    return out;
}

// Longest suffix of at most max_bytes that starts on a UTF-8 character boundary.
inline std::string utf8_suffix(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t start = s.size() - max_bytes;
    while (start < s.size() && (static_cast<unsigned char>(s[start]) & 0xC0) == 0x80) ++start;
    return s.substr(start);
}

} // namespace openstation
