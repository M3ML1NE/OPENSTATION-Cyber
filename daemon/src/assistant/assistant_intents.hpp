#pragma once

#include <string>
#include <string_view>

namespace openstation {

namespace detail {

inline std::string normalize_intent_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool prev_space = true;
    for (size_t i = 0; i < text.size();) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        // Collapse ASCII whitespace and punctuation used around standalone requests.
        if (c <= 0x20 || c == ',' || c == '.' || c == '!' || c == '?' ||
            c == ':' || c == ';' || c == '"' || c == '\'' || c == '-' || c == '_') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            ++i;
            continue;
        }
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
            prev_space = false;
            ++i;
            continue;
        }
        // UTF-8 Cyrillic uppercase (А-Я, Ё) and guillemets « ».
        if (i + 1 < text.size()) {
            unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            if (c == 0xC2 && (c1 == 0xAB || c1 == 0xBB)) {
                if (!prev_space) {
                    out.push_back(' ');
                    prev_space = true;
                }
                i += 2;
                continue;
            }
            if (c == 0xD0 && c1 >= 0x90 && c1 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c1 + 0x20));
                prev_space = false;
                i += 2;
                continue;
            }
            if (c == 0xD0 && c1 >= 0xA0 && c1 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c1 - 0x20));
                prev_space = false;
                i += 2;
                continue;
            }
            if (c == 0xD0 && c1 == 0x81) {
                // Fold Ё -> е for tolerant matching.
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
                prev_space = false;
                i += 2;
                continue;
            }
            if (c == 0xD1 && c1 == 0x91) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5));
                prev_space = false;
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<char>(c));
        prev_space = false;
        ++i;
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

} // namespace detail

// Checks if a music search query refers to the user's liked/favorites collection ("Избранное" / "Мне нравится").
inline bool is_liked_music_query(std::string_view query,
                                 std::string_view track_title = {},
                                 std::string_view artist = {}) {
    if (!detail::normalize_intent_text(artist).empty()) return false;
    std::string nq = detail::normalize_intent_text(query);
    if (nq.empty()) nq = detail::normalize_intent_text(track_title);
    if (nq.empty()) return false;

    auto strip_prefix = [](std::string_view s, std::string_view pfx) -> std::string_view {
        if (s.size() > pfx.size() && s.substr(0, pfx.size()) == pfx) {
            return s.substr(pfx.size());
        }
        return s;
    };
    std::string_view sv(nq);
    sv = strip_prefix(sv, "включи ");
    sv = strip_prefix(sv, "поставь ");
    sv = strip_prefix(sv, "мой ");
    sv = strip_prefix(sv, "мои ");
    sv = strip_prefix(sv, "моя ");
    sv = strip_prefix(sv, "раздел ");
    sv = strip_prefix(sv, "плейлист ");

    return sv == "избранное" || sv == "избранные" || sv == "избранные треки" ||
           sv == "избранные песни" || sv == "избранная музыка" ||
           sv == "мне нравится" || sv == "треки мне нравится" ||
           sv == "любимое" || sv == "любимые" || sv == "любимые треки" ||
           sv == "любимые песни" || sv == "любимая музыка" ||
           sv == "лайки" || sv == "лайкнутые" || sv == "лайкнутые треки" ||
           sv == "liked" || sv == "liked tracks" || sv == "liked songs" ||
           sv == "favorites" || sv == "favourites" ||
           nq == "мои любимые" || nq == "мои любимые треки" || nq == "мои любимые песни" ||
           nq == "мои лайки" || nq == "мои мне нравится";
}

// Input is already lower-cased by the transcript handler. Match only short,
// unambiguous requests; named devices must continue through the normal path.
inline bool is_assistant_stop_request(const std::string& text) {
    std::string normalized;
    for (unsigned char ch : text) {
        if (ch == ',' || ch == '.' || ch == '!' || ch == '?' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!normalized.empty() && normalized.back() != ' ') normalized += ' ';
        } else {
            normalized += static_cast<char>(ch);
        }
    }
    if (!normalized.empty() && normalized.back() == ' ') normalized.pop_back();
    return normalized == "выключись" || normalized == "алиса выключись" ||
           normalized == "выключись пожалуйста" || normalized == "алиса выключись пожалуйста" ||
           normalized == "пожалуйста выключись" || normalized == "алиса пожалуйста выключись";
}

inline bool block_power_tool_for_stop(bool stop_requested, const std::string& tool) {
    return stop_requested && (tool == "tv_hdmi_cec" || tool == "remote_control" || tool == "device_power");
}

inline std::string normalize_device_power_action(const std::string& raw) {
    if (raw == "wake" || raw == "wakeup" || raw == "wake_screen" || raw == "screen_on") {
        return "screen_wake";
    }
    if (raw == "sleep" || raw == "sleep_screen" || raw == "screen_off") {
        return "screen_sleep";
    }
    if (raw == "restart" || raw == "restart_daemon" || raw == "reboot_daemon" ||
        raw == "reload_daemon" || raw == "restart_service") {
        return "restart_daemon";
    }
    return raw;
}

} // namespace openstation
