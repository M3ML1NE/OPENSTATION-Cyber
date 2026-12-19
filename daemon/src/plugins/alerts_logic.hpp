#pragma once

// Pure alert logic: settings, radar-map parser, weather/marine thresholds,
// priorities and announcement policy. Header-only for daemon unit tests.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "utils/json_min.hpp"
#include "utils/text.hpp"

namespace openstation {
namespace alerts {

struct Settings {
    bool enabled = true;
    int poll_sec = 45; // 20..300
    bool bpla = true;
    bool rocket = true;
    bool wind = true;
    bool sea_storm = true;
    bool voice = true;
    bool chime = true;
    bool led = true;
    bool announce_clear = true;
    int repeat_min = 5;
    int wind_threshold_ms = 14;
    double wave_threshold_m = 1.5;
    std::string scope = "city"; // city|region
    std::string city;
    std::string region;
    double lat = 0.0;
    double lon = 0.0;
    int radius_km = 55;
    std::string mchs_rss_url;
    std::string webhook_token;
};

// ASCII + Russian lower-case with ё folded to е, so "Ростов"/"ростов" and "Орёл"/"Орел" match.
inline std::string lower_utf8(const std::string& s) { return ascii_and_ru_lower(s); }

inline Settings settings_from_json(const json::Value& o, const Settings& def = Settings{}) {
    Settings s = def;
    if (!o.is_obj()) return s;
    auto b = [&](const char* k, bool d) {
        const auto* v = o.get(k);
        return v ? v->as_bool(d) : d;
    };
    auto i = [&](const char* k, int d) {
        const auto* v = o.get(k);
        return v ? v->as_int(d) : d;
    };
    auto d = [&](const char* k, double dv) {
        const auto* v = o.get(k);
        return v ? v->as_double(dv) : dv;
    };
    auto str = [&](const char* k, const std::string& dv) {
        const auto* v = o.get(k);
        return v ? v->as_str(dv) : dv;
    };
    s.enabled = b("enabled", s.enabled);
    s.poll_sec = std::clamp(i("pollSec", s.poll_sec), 20, 300);
    s.bpla = b("bpla", s.bpla);
    s.rocket = b("rocket", s.rocket);
    s.wind = b("wind", s.wind);
    s.sea_storm = b("sea_storm", s.sea_storm);
    s.voice = b("voice", s.voice);
    s.chime = b("chime", s.chime);
    s.led = b("led", s.led);
    s.announce_clear = b("announce_clear", s.announce_clear);
    s.repeat_min = std::clamp(i("repeatMin", s.repeat_min), 1, 60);
    s.wind_threshold_ms = std::clamp(i("windThresholdMs", s.wind_threshold_ms), 3, 60);
    s.wave_threshold_m = std::clamp(d("waveThresholdM", s.wave_threshold_m), 0.2, 15.0);
    const std::string scope = str("scope", s.scope);
    s.scope = (scope == "region") ? "region" : "city";
    // Bounded: these strings end up in spoken announcements and request URLs.
    s.city = utf8_prefix(str("city", s.city), 128);
    s.region = utf8_prefix(str("region", s.region), 128);
    s.lat = d("lat", s.lat);
    s.lon = d("lon", s.lon);
    s.radius_km = std::clamp(i("radiusKm", s.radius_km), 5, 500);
    s.mchs_rss_url = utf8_prefix(str("mchsRssUrl", s.mchs_rss_url), 512);
    s.webhook_token = utf8_prefix(str("webhookToken", s.webhook_token), 128);
    return s;
}

inline json::Value settings_to_json(const Settings& s) {
    using json::Value;
    Value o = Value::make_obj();
    o["enabled"] = Value::make_bool(s.enabled);
    o["pollSec"] = Value::make_int(s.poll_sec);
    o["bpla"] = Value::make_bool(s.bpla);
    o["rocket"] = Value::make_bool(s.rocket);
    o["wind"] = Value::make_bool(s.wind);
    o["sea_storm"] = Value::make_bool(s.sea_storm);
    o["voice"] = Value::make_bool(s.voice);
    o["chime"] = Value::make_bool(s.chime);
    o["led"] = Value::make_bool(s.led);
    o["announce_clear"] = Value::make_bool(s.announce_clear);
    o["repeatMin"] = Value::make_int(s.repeat_min);
    o["windThresholdMs"] = Value::make_int(s.wind_threshold_ms);
    o["waveThresholdM"] = Value::make_num(s.wave_threshold_m);
    o["scope"] = Value::make_str(s.scope);
    o["city"] = Value::make_str(s.city);
    o["region"] = Value::make_str(s.region);
    o["lat"] = Value::make_num(s.lat);
    o["lon"] = Value::make_num(s.lon);
    o["radiusKm"] = Value::make_int(s.radius_km);
    o["mchsRssUrl"] = Value::make_str(s.mchs_rss_url);
    o["webhookToken"] = Value::make_str(s.webhook_token);
    return o;
}

struct Eval {
    std::string kind; // "" | bpla | rocket | wind | sea_storm
    std::string place;
    std::string detail;
    int priority = 0;
};

inline int priority_of(const std::string& kind) {
    if (kind == "rocket") return 4;
    if (kind == "bpla") return 3;
    if (kind == "sea_storm") return 2;
    if (kind == "wind") return 1;
    return 0;
}

inline double haversine_km(double lat1, double lon1, double lat2, double lon2) {
    constexpr double kR = 6371.0;
    constexpr double kPi = 3.14159265358979323846;
    const double p1 = lat1 * kPi / 180.0;
    const double p2 = lat2 * kPi / 180.0;
    const double dp = (lat2 - lat1) * kPi / 180.0;
    const double dl = (lon2 - lon1) * kPi / 180.0;
    const double a = std::sin(dp / 2) * std::sin(dp / 2) + std::cos(p1) * std::cos(p2) * std::sin(dl / 2) * std::sin(dl / 2);
    return 2.0 * kR * std::asin(std::min(1.0, std::sqrt(a)));
}

inline bool has_flag(const json::Value& o, const char* key) {
    if (!o.is_obj()) return false;
    const auto* v = o.get(key);
    return v && v->as_bool(false);
}

inline Eval eval_flags(const json::Value& o, const std::string& place, const Settings& s) {
    Eval e;
    e.place = place;
    const bool rocket = has_flag(o, "rocket") || has_flag(o, "rocket_level") || has_flag(o, "rocketOnRegion");
    const bool bpla = has_flag(o, "bpla") || has_flag(o, "bplaLaunchAnim") || has_flag(o, "fpv");
    if (rocket && s.rocket) {
        e.kind = "rocket";
    } else if (bpla && s.bpla) {
        e.kind = "bpla";
    }
    e.priority = priority_of(e.kind);
    if (const auto* st = o.get("source_text"); st && st->is_str() && st->as_str().size() < 600) {
        e.detail = st->as_str();
    }
    return e;
}

// Comparable form of a place name: lower-case (ё = е), punctuation/hyphens/quotes become
// spaces, spaces collapsed, a leading "г."/"город" dropped. "г. Ростов-на-Дону" -> "ростов на дону".
inline std::string place_key(const std::string& raw) {
    std::string low = lower_utf8(raw);
    std::string spaced;
    spaced.reserve(low.size());
    for (size_t i = 0; i < low.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(low[i]);
        // « and » are C2 AB / C2 BB in UTF-8.
        if (c == 0xC2 && i + 1 < low.size() &&
            (static_cast<unsigned char>(low[i + 1]) == 0xAB || static_cast<unsigned char>(low[i + 1]) == 0xBB)) {
            spaced.push_back(' ');
            ++i;
            continue;
        }
        if (c == '-' || c == '.' || c == ',' || c == ':' || c == ';' || c == '(' || c == ')' || c == '"' ||
            c == '\'' || c == '<' || c == '>' || c == '/' || c == '!' || c == '?' || c == '\t' || c == '\n' ||
            c == '\r') {
            spaced.push_back(' ');
        } else {
            spaced.push_back(static_cast<char>(c));
        }
    }
    std::string out;
    out.reserve(spaced.size());
    bool prev_space = true;
    for (char c : spaced) {
        if (c == ' ') {
            if (!prev_space) out.push_back(' ');
            prev_space = true;
        } else {
            out.push_back(c);
            prev_space = false;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    for (const char* pre : {"город ", "гор ", "г "}) {
        const std::string p(pre);
        if (out.size() > p.size() && out.compare(0, p.size(), p) == 0) {
            out.erase(0, p.size());
            break;
        }
    }
    return out;
}

// Same settlement: exact match of the comparable names. Substring matching used to make
// "Ростов-на-Дону" pick up alarms for "Ростов" (Ярославская обл.) and similar pairs.
inline bool same_place(const std::string& a, const std::string& b) {
    const std::string ka = place_key(a);
    return !ka.empty() && ka == place_key(b);
}

// `needle` is mentioned in `haystack` starting at a word boundary; the end stays open for
// Russian declension ("отбой в Воронеже" mentions "Воронеж", "Новошахтинск" does not mention
// "Шахтинск").
inline bool place_matches(const std::string& haystack, const std::string& needle) {
    const std::string n = place_key(needle);
    if (n.empty()) return false;
    const std::string h = place_key(haystack);
    for (size_t pos = h.find(n); pos != std::string::npos; pos = h.find(n, pos + 1)) {
        if (pos == 0 || h[pos - 1] == ' ') return true;
    }
    return false;
}

inline Eval evaluate_radar(const json::Value& state, const Settings& s) {
    Eval best;
    if (!state.is_obj()) return best;
    // Never alert nationwide: require an explicit city or region.
    if (s.scope == "region" && s.region.empty()) return best;
    if (s.scope != "region" && s.city.empty()) return best;
    const std::string place = (s.scope == "region" && !s.region.empty()) ? s.region : s.city;

    if (s.scope == "region" && !s.region.empty()) {
        if (const auto* regions = state.get("regions"); regions && regions->is_obj()) {
            for (const auto& kv : regions->obj_val) {
                if (!place_matches(kv.first, s.region) && !place_matches(s.region, kv.first)) continue;
                Eval e = eval_flags(kv.second, kv.first, s);
                if (e.priority > best.priority) best = e;
            }
        }
        // Fall back to aggregating city flags for the region.
        if (best.priority == 0) {
            if (const auto* cities = state.get("cities"); cities && cities->is_arr()) {
                for (const auto& c : cities->arr_val) {
                    const auto* region = c.get("region");
                    if (!region || !region->is_str() || !place_matches(region->as_str(), s.region)) continue;
                    Eval e = eval_flags(c, c.get("name") ? c.get("name")->as_str() : s.region, s);
                    if (e.priority > best.priority) best = e;
                }
            }
        }
        return best;
    }

    if (!s.city.empty()) {
        if (const auto* cities = state.get("cities"); cities && cities->is_arr()) {
            for (const auto& c : cities->arr_val) {
                const auto* name = c.get("name");
                if (!name || !name->is_str()) continue;
                if (!same_place(name->as_str(), s.city)) continue;
                Eval e = eval_flags(c, name->as_str(), s);
                if (e.priority > best.priority) best = e;
            }
        }
        if (best.priority == 0 && s.lat != 0.0 && s.lon != 0.0) {
            // Nearest active city within radiusKm.
            double best_dist = 1e9;
            if (const auto* cities = state.get("cities"); cities && cities->is_arr()) {
                for (const auto& c : cities->arr_val) {
                    Eval e = eval_flags(c, c.get("name") ? c.get("name")->as_str() : s.city, s);
                    if (e.priority == 0) continue;
                    const double lat = c.get("lat") ? c.get("lat")->as_double(0.0) : 0.0;
                    const double lon = c.get("lon") ? c.get("lon")->as_double(0.0) : 0.0;
                    if (lat == 0.0 && lon == 0.0) continue;
                    const double dist = haversine_km(s.lat, s.lon, lat, lon);
                    if (dist <= static_cast<double>(s.radius_km) && dist < best_dist) {
                        best_dist = dist;
                        best = e;
                    }
                }
            }
        }
        return best;
    }

    // No city configured: nothing to evaluate (auto-location runs before this call).
    return best;
}

inline bool has_recent_otboy(const json::Value& state, const std::string& place, int64_t now_s,
                             int64_t window_sec = 30 * 60) {
    if (!state.is_obj() || place.empty()) return false;
    const auto* msgs = state.get("recent_messages");
    if (!msgs || !msgs->is_arr()) return false;
    for (const auto& m : msgs->arr_val) {
        const auto* text = m.get("text");
        const auto* ts = m.get("ts");
        if (!text || !text->is_str()) continue;
        const int64_t t = ts ? ts->as_i64(0) : 0;
        if (t > 0 && now_s > 0 && now_s - t > window_sec) continue;
        const std::string low = lower_utf8(text->as_str());
        if (low.find("отбой") == std::string::npos) continue;
        if (place_matches(text->as_str(), place)) return true;
    }
    return false;
}

inline Eval evaluate_wind(const json::Value& forecast, const Settings& s) {
    Eval e;
    if (!s.wind || !forecast.is_obj()) return e;
    const auto* hourly = forecast.get("hourly");
    if (!hourly || !hourly->is_obj()) return e;
    const auto* speeds = hourly->get("wind_speed_10m");
    if (!speeds || !speeds->is_arr()) return e;
    double peak = 0.0;
    int idx = 0;
    for (const auto& v : speeds->arr_val) {
        if (idx++ >= 6) break;
        if (v.is_num()) peak = std::max(peak, v.as_double(0.0));
    }
    if (peak >= static_cast<double>(s.wind_threshold_ms)) {
        e.kind = "wind";
        e.priority = priority_of(e.kind);
        e.place = s.city;
        e.detail = "Порывы до " + std::to_string(static_cast<int>(std::lround(peak))) + " м/с";
    }
    return e;
}

inline Eval evaluate_marine(const json::Value& marine, const Settings& s) {
    Eval e;
    if (!s.sea_storm || !marine.is_obj()) return e;
    const auto* hourly = marine.get("hourly");
    if (!hourly || !hourly->is_obj()) return e;
    const auto* waves = hourly->get("wave_height");
    if (!waves || !waves->is_arr()) return e;
    double peak = 0.0;
    int idx = 0;
    for (const auto& v : waves->arr_val) {
        if (idx++ >= 12) break;
        if (v.is_num()) peak = std::max(peak, v.as_double(0.0));
    }
    if (peak >= s.wave_threshold_m) {
        e.kind = "sea_storm";
        e.priority = priority_of(e.kind);
        e.place = s.city;
        // One decimal ("1,8 м"): the old int cast turned 1.8 m into "1 м".
        const long tenths = std::lround(peak * 10.0);
        e.detail = "Волна до " + std::to_string(tenths / 10) +
                   (tenths % 10 ? "," + std::to_string(tenths % 10) : std::string()) + " м";
    }
    return e;
}

inline std::string announcement_text(const std::string& kind, const std::string& place) {
    const std::string where = place.empty() ? "вашем районе" : ("районе " + place);
    if (kind == "rocket") return "Внимание! Ракетная опасность в " + where + ". Немедленно пройдите в укрытие.";
    if (kind == "bpla") return "Внимание! Опасность беспилотников в " + where + ". Пройдите в укрытие.";
    if (kind == "sea_storm") return "Внимание! Шторм на море в " + where + ". Не выходите на воду.";
    if (kind == "wind") return "Внимание! Сильный ветер в " + where + ". Будьте осторожны.";
    if (kind == "clear") return "Отбой опасности в " + where + ".";
    return "";
}

// Returns true when a new announcement should be spoken.
inline bool should_alert(const std::string& prev_kind, const std::string& new_kind, const std::string& acked_kind,
                         int64_t last_announce_s, int64_t now_s, int repeat_min) {
    if (new_kind.empty()) return false;
    const int np = priority_of(new_kind);
    const int pp = priority_of(prev_kind);
    if (np > pp) return true;                 // escalation
    if (new_kind != prev_kind) return true;   // type change at same/lower priority
    if (acked_kind == new_kind) return false; // user acknowledged this exact alarm
    if (last_announce_s <= 0) return true;
    return (now_s - last_announce_s) >= static_cast<int64_t>(repeat_min) * 60;
}

// "Отбой" must be in the same RSS item as the place: a feed with an all-clear for one town
// and a fresh alert for ours must not cancel our alarm.
inline bool rss_has_otboy(const std::string& xml, const std::string& place) {
    if (xml.empty() || place.empty()) return false;
    const std::string low = lower_utf8(xml);
    auto item_matches = [&](size_t a, size_t b) {
        const std::string item = low.substr(a, b - a);
        return item.find("отбой") != std::string::npos && place_matches(item, place);
    };
    size_t pos = 0;
    bool any_item = false;
    while (true) {
        const size_t a = low.find("<item", pos);
        if (a == std::string::npos) break;
        any_item = true;
        size_t b = low.find("</item>", a);
        if (b == std::string::npos) b = low.size();
        if (item_matches(a, b)) return true;
        pos = b;
    }
    // Feeds without <item> (plain text / Atom <entry>): fall back to the whole document.
    if (!any_item) {
        pos = 0;
        bool any_entry = false;
        while (true) {
            const size_t a = low.find("<entry", pos);
            if (a == std::string::npos) break;
            any_entry = true;
            size_t b = low.find("</entry>", a);
            if (b == std::string::npos) b = low.size();
            if (item_matches(a, b)) return true;
            pos = b;
        }
        if (!any_entry) return item_matches(0, low.size());
    }
    return false;
}

inline std::vector<std::string> rss_titles(const std::string& xml, size_t max_items = 8) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (out.size() < max_items) {
        const size_t a = xml.find("<title>", pos);
        if (a == std::string::npos) break;
        const size_t b = xml.find("</title>", a);
        if (b == std::string::npos) break;
        std::string t = xml.substr(a + 7, b - (a + 7));
        // Strip CDATA and trim.
        if (t.rfind("<![CDATA[", 0) == 0) t = t.substr(9);
        if (t.size() >= 3 && t.substr(t.size() - 3) == "]]>") t.resize(t.size() - 3);
        if (!t.empty()) out.push_back(t);
        pos = b + 8;
    }
    return out;
}

} // namespace alerts
} // namespace openstation
