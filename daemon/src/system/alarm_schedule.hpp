#pragma once

#include "config.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace openstation {

// Alarm clock scheduling (pure). An alarm minute must not be lost when the checking loop stalls
// or the daemon restarts around it (an OTA restart takes up to ~90 s), and it must not ring twice
// when a restarted daemon looks back over minutes the previous instance already handled.

inline constexpr int64_t kAlarmCatchUpMinutes = 5;

// First epoch-minute to examine on this tick: everything after the last examined minute, but
// never further back than the catch-up window (also on the first tick after start).
inline int64_t alarm_scan_from(int64_t last_checked_minute, int64_t now_minute,
                               int64_t catch_up = kAlarmCatchUpMinutes) {
    const int64_t floor_minute = now_minute - catch_up;
    if (last_checked_minute < 0) return floor_minute;
    return std::max(last_checked_minute + 1, floor_minute);
}

inline bool alarm_is_one_shot(const AlarmEntry& a) {
    return std::none_of(a.days.begin(), a.days.end(), [](bool b) { return b; });
}

// Does `a` ring at local time `lt` (tm_wday: Sun=0)?
inline bool alarm_matches(const AlarmEntry& a, const struct tm& lt) {
    if (!a.enabled) return false;
    char hhmm[8];
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", lt.tm_hour, lt.tm_min);
    if (a.time != hhmm) return false;
    const int dow = (lt.tm_wday + 6) % 7;  // Mon=0..Sun=6
    return alarm_is_one_shot(a) || a.days[static_cast<size_t>(dow)];
}

struct AlarmFired {
    int id = 0;
    int64_t minute = 0;  // epoch minute the alarm was due
};

inline bool alarm_already_fired(const std::vector<AlarmFired>& fired, int id, int64_t minute) {
    return std::any_of(fired.begin(), fired.end(),
                       [&](const AlarmFired& f) { return f.id == id && f.minute == minute; });
}

// Keeps only records that can still matter for the catch-up window.
inline void alarm_prune_fired(std::vector<AlarmFired>& fired, int64_t now_minute,
                              int64_t catch_up = kAlarmCatchUpMinutes) {
    fired.erase(std::remove_if(fired.begin(), fired.end(),
                               [&](const AlarmFired& f) { return f.minute < now_minute - catch_up - 1; }),
                fired.end());
}

inline std::string alarm_fired_serialize(const std::vector<AlarmFired>& fired) {
    std::string out;
    for (const auto& f : fired) out += std::to_string(f.id) + " " + std::to_string(f.minute) + "\n";
    return out;
}

inline std::string alarm_fired_read(const char* path) {
    std::string text;
    if (FILE* f = std::fopen(path, "r")) {
        char buf[512];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < 4096) text.append(buf, n);
        std::fclose(f);
    }
    return text;
}

inline std::vector<AlarmFired> alarm_fired_parse(const std::string& text) {
    std::vector<AlarmFired> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        long long id = 0, minute = 0;
        if (std::sscanf(line.c_str(), "%lld %lld", &id, &minute) == 2 && minute > 0) {
            out.push_back({static_cast<int>(id), static_cast<int64_t>(minute)});
        }
        pos = end + 1;
    }
    return out;
}

inline std::string alarm_trim_copy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

inline std::string alarm_utf8_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c));
            ++i;
            continue;
        }
        if (i + 1 < s.size()) {
            const unsigned char c2 = static_cast<unsigned char>(s[i + 1]);
            if (c == 0xD0 && c2 >= 0x90 && c2 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c2 + 0x20));
                i += 2;
                continue;
            }
            if (c == 0xD0 && c2 >= 0xA0 && c2 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c2 - 0x20));
                i += 2;
                continue;
            }
            if (c == 0xD0 && c2 == 0x81) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(0x91));
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<char>(c));
        ++i;
    }
    return out;
}

enum class AlarmMusicKind { Chime, MyWave, CalmWave, Liked, Radio, MusicQuery };

struct AlarmMusicPlan {
    AlarmMusicKind kind = AlarmMusicKind::Chime;
    std::string query;
};

inline AlarmMusicPlan classify_alarm_music(const AlarmEntry& a) {
    const std::string q = alarm_trim_copy(a.music_query);
    if (q.empty()) {
        if (a.sound == "calm") return {AlarmMusicKind::CalmWave, ""};
        if (a.sound == "wave") return {AlarmMusicKind::MyWave, ""};
        return {AlarmMusicKind::Chime, ""};
    }
    const std::string low = alarm_utf8_lower(q);
    if (low.find("спокойн") != std::string::npos ||
        (low.find("релакс") != std::string::npos && low.find("волн") != std::string::npos) ||
        low == "calm" || low == "calm wave") {
        return {AlarmMusicKind::CalmWave, ""};
    }
    if (low.find("моя волн") != std::string::npos || low.find("мою волн") != std::string::npos ||
        low == "wave" || low == "my wave") {
        return {AlarmMusicKind::MyWave, ""};
    }
    if (low.find("любим") != std::string::npos || low.find("избран") != std::string::npos ||
        low.find("мне нравит") != std::string::npos) {
        return {AlarmMusicKind::Liked, ""};
    }
    auto strip_radio_prefix = [&](const std::string& orig, const std::string& orig_low) -> std::string {
        static constexpr const char* kPrefixes[] = {
            "радиостанцию ", "радиостанция ", "радио ", "radio "
        };
        for (const char* p : kPrefixes) {
            const size_t len = std::char_traits<char>::length(p);
            if (orig_low.rfind(p, 0) == 0 && orig.size() > len) {
                std::string tail = alarm_trim_copy(orig.substr(len));
                if (!tail.empty()) return tail;
            }
        }
        return orig;
    };
    if (low.rfind("радио", 0) == 0 || low.rfind("radio", 0) == 0 ||
        low.find(" fm") != std::string::npos || low.find(" фм") != std::string::npos ||
        low.find(" радио") != std::string::npos) {
        return {AlarmMusicKind::Radio, strip_radio_prefix(q, low)};
    }
    return {AlarmMusicKind::MusicQuery, q};
}

inline std::array<bool, 7> parse_alarm_days_csv(const std::string& csv) {
    std::array<bool, 7> days{};
    size_t pos = 0;
    while (pos < csv.size()) {
        size_t comma = csv.find(',', pos);
        if (comma == std::string::npos) comma = csv.size();
        std::string tok = alarm_utf8_lower(alarm_trim_copy(csv.substr(pos, comma - pos)));
        if (tok == "1" || tok == "mon" || tok == "пн") days[0] = true;
        else if (tok == "2" || tok == "tue" || tok == "вт") days[1] = true;
        else if (tok == "3" || tok == "wed" || tok == "ср") days[2] = true;
        else if (tok == "4" || tok == "thu" || tok == "чт") days[3] = true;
        else if (tok == "5" || tok == "fri" || tok == "пт") days[4] = true;
        else if (tok == "6" || tok == "sat" || tok == "сб") days[5] = true;
        else if (tok == "7" || tok == "0" || tok == "sun" || tok == "вс") days[6] = true;
        else if (tok == "daily" || tok == "ежедневно") days.fill(true);
        else if (tok == "weekdays" || tok == "будни") {
            for (int d = 0; d < 5; ++d) days[d] = true;
        } else if (tok == "weekend" || tok == "выходные") {
            days[5] = true;
            days[6] = true;
        }
        pos = comma + 1;
    }
    return days;
}

inline bool upsert_alarm(std::vector<AlarmEntry>& alarms,
                         int hour,
                         int minute,
                         const std::string& label,
                         const std::string& music_query,
                         const std::array<bool, 7>& days,
                         bool morning,
                         AlarmEntry& out_saved,
                         bool& out_replaced) {
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
    char hhmm[8];
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", hour, minute);

    AlarmEntry next;
    next.time = hhmm;
    next.days = days;
    next.label = alarm_trim_copy(label);
    next.music_query = alarm_trim_copy(music_query);
    next.enabled = true;
    next.morning = morning;
    if (!next.music_query.empty()) {
        const auto plan = classify_alarm_music(next);
        if (plan.kind == AlarmMusicKind::CalmWave) {
            next.sound = "calm";
            next.music_query.clear();
        } else if (plan.kind == AlarmMusicKind::MyWave) {
            next.sound = "wave";
            next.music_query.clear();
        } else {
            next.sound = "music";
        }
    } else {
        next.sound = "chime";
    }

    out_replaced = false;
    for (auto& existing : alarms) {
        if (existing.time == next.time && existing.days == next.days) {
            next.id = existing.id;
            existing = next;
            out_saved = existing;
            out_replaced = true;
            return true;
        }
    }
    if (alarms.size() >= 20) return false;
    int max_id = 0;
    for (const auto& a : alarms) max_id = std::max(max_id, a.id);
    next.id = max_id + 1;
    alarms.push_back(next);
    out_saved = alarms.back();
    return true;
}

inline int cancel_matching_alarms(std::vector<AlarmEntry>& alarms, const std::string& target) {
    const std::string q = alarm_trim_copy(target);
    const std::string low = alarm_utf8_lower(q);
    if (low == "all" || low == "все" || low == "все будильники") {
        const int n = static_cast<int>(alarms.size());
        alarms.clear();
        return n;
    }
    if (low.empty() || low == "будильник" || low == "alarm") {
        for (size_t i = 0; i < alarms.size(); ++i) {
            if (alarms[i].enabled) {
                alarms.erase(alarms.begin() + static_cast<ptrdiff_t>(i));
                return 1;
            }
        }
        return 0;
    }
    // Try numeric id match.
    bool digits = !low.empty();
    for (char c : low) {
        if (c < '0' || c > '9') { digits = false; break; }
    }
    std::string norm_time;
    if (q.size() == 4 || q.size() == 5) {
        size_t colon = q.find(':');
        if (colon == 1 || colon == 2) {
            int h = std::atoi(q.substr(0, colon).c_str());
            int m = std::atoi(q.substr(colon + 1).c_str());
            if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
                norm_time = buf;
            }
        }
    }
    int removed = 0;
    for (auto it = alarms.begin(); it != alarms.end();) {
        bool match = false;
        if (digits && it->id == std::atoi(low.c_str())) match = true;
        else if (!norm_time.empty() && it->time == norm_time) match = true;
        else if (alarm_utf8_lower(it->label).find(low) != std::string::npos) match = true;
        else if (!it->music_query.empty() && alarm_utf8_lower(it->music_query).find(low) != std::string::npos) match = true;
        if (match) {
            it = alarms.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

}  // namespace openstation
