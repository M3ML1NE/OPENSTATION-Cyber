#include "plugins/alerts_plugin.hpp"

#include "net/http_client.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>

namespace openstation {
using json::Value;

namespace {

using json::Value;

constexpr const char* kRadarUrl = "https://radar-map.ru/api/state";
constexpr const char* kForecastUrl = "https://api.open-meteo.com/v1/forecast";
constexpr const char* kMarineUrl = "https://marine-api.open-meteo.com/v1/marine";
constexpr const char* kGeocodeUrl = "https://geocoding-api.open-meteo.com/v1/search";

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
int64_t now_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool constant_time_equals(const std::string& a, const std::string& b) {
    unsigned char diff = static_cast<unsigned char>(a.size() != b.size());
    const size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned char>(x ^ y);
    }
    return diff == 0;
}

std::string query_value(const std::string& query, const std::string& key) {
    const std::string pat = key + "=";
    size_t pos = query.find(pat);
    if (pos == std::string::npos) return "";
    pos += pat.size();
    size_t end = query.find('&', pos);
    return query.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
}

} // namespace

AlertsPlugin::~AlertsPlugin() { stop_worker(); }

json::Value AlertsPlugin::manifest_json() const {
    Value m = Value::make_obj();
    m["schemaVersion"] = Value::make_int(2);
    m["apiVersion"] = Value::make_int(3);
    m["id"] = Value::make_str("alerts");
    m["name"] = Value::make_str("Оповещения 24/7");
    m["version"] = Value::make_str("1.0.0");
    m["author"] = Value::make_str("OpenStation");
    m["category"] = Value::make_str("Безопасность");
    m["icon"] = Value::make_str("/sprites/plugin.svg");
    m["uiMode"] = Value::make_str("alerts");
    m["builtin"] = Value::make_bool(true);
    m["description"] = Value::make_str(
        "БПЛА, ракеты, сильный ветер и шторм: radar-map, open-meteo, RSS МЧС, строгая озвучка, LED и webhook.");
    m["assistantHint"] = Value::make_str("Спроси «какая сейчас тревога» — плагин проверит обстановку.");

    Value perms = Value::make_arr();
    for (const char* p : {plugin_perm::kAssistantAnnounce, plugin_perm::kLedAnimation, plugin_perm::kLedIndicator,
                          plugin_perm::kStorageKv, plugin_perm::kNetOutbound, plugin_perm::kNetLocal,
                          plugin_perm::kHttpRoute}) {
        perms.push(Value::make_str(p));
    }
    m["permissions"] = std::move(perms);

    auto opt = [](const char* key, const char* label, const char* type, const Value& def) {
        Value o = Value::make_obj();
        o["key"] = Value::make_str(key);
        o["label"] = Value::make_str(label);
        o["type"] = Value::make_str(type);
        o["default"] = def;
        return o;
    };
    Value schema = Value::make_arr();
    schema.push(opt("enabled", "Мониторинг включён", "bool", Value::make_bool(true)));
    schema.push(opt("pollSec", "Интервал опроса, сек", "number", Value::make_int(45)));
    schema.push(opt("scope", "Область: city или region", "text", Value::make_str("city")));
    schema.push(opt("city", "Город", "text", Value::make_str("")));
    schema.push(opt("region", "Регион", "text", Value::make_str("")));
    schema.push(opt("bpla", "БПЛА", "bool", Value::make_bool(true)));
    schema.push(opt("rocket", "Ракеты", "bool", Value::make_bool(true)));
    schema.push(opt("wind", "Сильный ветер", "bool", Value::make_bool(true)));
    schema.push(opt("sea_storm", "Шторм на море", "bool", Value::make_bool(true)));
    schema.push(opt("voice", "Голосовое оповещение", "bool", Value::make_bool(true)));
    schema.push(opt("chime", "Сирена перед оповещением", "bool", Value::make_bool(true)));
    schema.push(opt("led", "LED-анимации и индикация", "bool", Value::make_bool(true)));
    schema.push(opt("announce_clear", "Озвучивать отбой", "bool", Value::make_bool(true)));
    schema.push(opt("repeatMin", "Повтор, мин", "number", Value::make_int(5)));
    schema.push(opt("windThresholdMs", "Порог ветра, м/с", "number", Value::make_int(14)));
    schema.push(opt("waveThresholdM", "Порог волны, м", "number", Value::make_num(1.5)));
    schema.push(opt("radiusKm", "Радиус поиска, км", "number", Value::make_int(55)));
    schema.push(opt("mchsRssUrl", "RSS МЧС (best-effort)", "text", Value::make_str("")));
    schema.push(opt("webhookToken", "Токен webhook", "secret", Value::make_str("")));
    m["settingsSchema"] = std::move(schema);

    auto action = [](const char* id, const char* label) {
        Value a = Value::make_obj();
        a["id"] = Value::make_str(id);
        a["label"] = Value::make_str(label);
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        a["runner"] = std::move(r);
        return a;
    };
    Value acts = Value::make_arr();
    acts.push(action("check", "Проверить сейчас"));
    acts.push(action("ack", "Подтвердить (тише)"));
    acts.push(action("reset", "Сбросить тревогу"));
    acts.push(action("test_bpla", "Тест БПЛА"));
    acts.push(action("test_rocket", "Тест ракеты"));
    acts.push(action("test_wind", "Тест ветра"));
    acts.push(action("test_storm", "Тест шторма"));
    m["actions"] = std::move(acts);

    auto prop = [](const char* type, const char* desc) {
        Value p = Value::make_obj();
        p["type"] = Value::make_str(type);
        p["description"] = Value::make_str(desc);
        return p;
    };
    Value tools = Value::make_arr();
    {
        Value t = Value::make_obj();
        t["name"] = Value::make_str("check_safety_alerts");
        t["description"] = Value::make_str("Проверить текущий статус тревог (БПЛА, ракеты, ветер, шторм).");
        t["parameters"] = Value::make_obj();
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        t["runner"] = std::move(r);
        tools.push(std::move(t));
    }
    {
        Value t = Value::make_obj();
        t["name"] = Value::make_str("show_alert_visual");
        t["description"] = Value::make_str("Показать LED-анимацию тревоги: bpla, rocket, wind, sea_storm, clear.");
        Value params = Value::make_obj();
        params["kind"] = prop("STRING", "bpla | rocket | wind | sea_storm | clear");
        t["parameters"] = std::move(params);
        Value req = Value::make_arr();
        req.push(Value::make_str("kind"));
        t["required"] = std::move(req);
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        t["runner"] = std::move(r);
        tools.push(std::move(t));
    }
    m["tools"] = std::move(tools);
    return m;
}

bool AlertsPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        s_ = alerts::settings_from_json(Value::make_obj());
        Value obj = Value::make_obj();
        for (const auto& kv : settings) obj[kv.first] = kv.second;
        s_ = alerts::settings_from_json(obj, s_);
        enabled_ = enabled;
    }
    if (host_.register_http && !webhook_registered_) {
        webhook_registered_ = host_.register_http(
            "POST", "/api/plugins/alerts/webhook", [this](const HttpRequest& req) { return webhook(req); });
        if (webhook_registered_) LOGI("Alerts", "Webhook registered at /api/plugins/alerts/webhook");
    }
    if (enabled) start_worker();
    std::string log_city, log_scope;
    int log_poll = 45;
    {
        std::lock_guard<std::mutex> lk(mu_);
        log_city = s_.city;
        log_scope = s_.scope;
        log_poll = s_.poll_sec;
    }
    LOGI("Alerts", "Init: enabled=%d city=%s scope=%s poll=%ds", enabled ? 1 : 0, log_city.c_str(), log_scope.c_str(),
         log_poll);
    return true;
}

void AlertsPlugin::start_worker() {
    if (worker_.joinable()) return;
    stop_.store(false);
    // Give the daemon ~3s to finish starting the assistant before the first poll.
    if (last_poll_ms_.load() == 0) {
        int poll = 45;
        {
            std::lock_guard<std::mutex> lk(mu_);
            poll = s_.poll_sec;
        }
        const int64_t offset = static_cast<int64_t>(std::max(0, poll - 3)) * 1000;
        last_poll_ms_.store(now_ms() - offset);
    }
    worker_ = std::thread(&AlertsPlugin::worker_loop, this);
}

void AlertsPlugin::stop_worker() {
    stop_.store(true);
    if (worker_.joinable()) worker_.join();
}

void AlertsPlugin::worker_loop() {
    while (!stop_.load()) {
        int poll = 45;
        {
            std::lock_guard<std::mutex> lk(mu_);
            poll = s_.poll_sec;
        }
        const int64_t now = now_ms();
        if (last_poll_ms_.load() == 0 || now - last_poll_ms_.load() >= static_cast<int64_t>(poll) * 1000) {
            last_poll_ms_.store(now);
            poll_once();
        }
        for (int i = 0; i < 10 && !stop_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

bool AlertsPlugin::fetch_json(const std::string& url, json::Value& out, std::string& status, size_t max_bytes) {
    status = "нет связи";
    if (!host_.http) {
        status = "host http недоступен";
        return false;
    }
    HttpClientRequest req;
    req.url = url;
    req.timeout_ms = 9000;
    req.max_body_bytes = max_bytes;
    HttpClientResponse r = host_.http(req);
    if (!r.ok || r.status_code < 200 || r.status_code >= 300) {
        status = r.error.empty() ? ("HTTP " + std::to_string(r.status_code)) : r.error;
        return false;
    }
    json::Value parsed;
    if (!json::Parser::parse(r.body, parsed)) {
        status = "ошибка JSON";
        return false;
    }
    out = std::move(parsed);
    status = "ok";
    return true;
}

void AlertsPlugin::poll_once() {
    alerts::Settings s;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!enabled_ || !s_.enabled) return;
        s = s_;
    }

    // Auto-locate once when no city is configured.
    if (s.city.empty() && host_.location) {
        const json::Value loc = host_.location();
        std::string city;
        std::string region;
        double lat = 0.0, lon = 0.0;
        if (const auto* v = loc.get("city"); v && v->is_str()) city = v->as_str();
        if (city.empty()) {
            if (const auto* v = loc.get("resolvedCity"); v && v->is_str()) city = v->as_str();
        }
        if (const auto* v = loc.get("region"); v && v->is_str()) region = v->as_str();
        if (const auto* v = loc.get("lat"); v && v->is_num()) lat = v->as_double(0.0);
        if (const auto* v = loc.get("lon"); v && v->is_num()) lon = v->as_double(0.0);
        if (!city.empty()) {
            std::lock_guard<std::mutex> lk(mu_);
            if (s_.city.empty()) {
                s_.city = city;
                if (s_.region.empty() && !region.empty()) s_.region = region;
                if (s_.lat == 0.0 && s_.lon == 0.0 && lat != 0.0 && lon != 0.0) {
                    s_.lat = lat;
                    s_.lon = lon;
                }
            }
            s = s_;
        }
    }

    bool geocode_due = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // A failing geocoder must not be hammered on every poll: retry at most every 30 min.
        if (s.lat == 0.0 && s.lon == 0.0 && !s.city.empty() && now_s() - last_geocode_s_ >= 30 * 60) {
            last_geocode_s_ = now_s();
            geocode_due = true;
        }
    }
    if (geocode_due) {
        json::Value geo;
        std::string status;
        const std::string url = std::string(kGeocodeUrl) + "?count=1&language=ru&format=json&name=" + url_encode(s.city);
        if (fetch_json(url, geo, status, 64 * 1024)) {
            if (const auto* results = geo.get("results"); results && results->is_arr() && !results->arr_val.empty()) {
                const auto& it = results->arr_val.front();
                const double lat = it.get("latitude") ? it.get("latitude")->as_double(0.0) : 0.0;
                const double lon = it.get("longitude") ? it.get("longitude")->as_double(0.0) : 0.0;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (s_.lat == 0.0 && s_.lon == 0.0) {
                        s_.lat = lat;
                        s_.lon = lon;
                    }
                    s = s_;
                }
            }
        }
    }

    alerts::Eval radar_eval;
    json::Value radar_state;
    std::string radar_status;
    const bool radar_ok = fetch_json(kRadarUrl, radar_state, radar_status);
    if (radar_ok) {
        radar_eval = alerts::evaluate_radar(radar_state, s);
        // Take coordinates from the matched city when geocoding was not possible.
        if ((s.lat == 0.0 || s.lon == 0.0) && !s.city.empty()) {
            if (const auto* cities = radar_state.get("cities"); cities && cities->is_arr()) {
                for (const auto& c : cities->arr_val) {
                    const auto* name = c.get("name");
                    if (!name || !name->is_str()) continue;
                    if (!alerts::same_place(name->as_str(), s.city)) continue;
                    const double lat = c.get("lat") ? c.get("lat")->as_double(0.0) : 0.0;
                    const double lon = c.get("lon") ? c.get("lon")->as_double(0.0) : 0.0;
                    if (lat != 0.0 || lon != 0.0) {
                        std::lock_guard<std::mutex> lk(mu_);
                        s_.lat = lat;
                        s_.lon = lon;
                        s = s_;
                    }
                    break;
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        radar_status_ = radar_status;
    }

    alerts::Eval wind_eval;
    bool weather_ok = false;
    std::string weather_status = "-";
    if (s.wind && !s.city.empty() && s.lat != 0.0 && s.lon != 0.0) {
        json::Value forecast;
        const std::string url = std::string(kForecastUrl) + "?latitude=" + std::to_string(s.lat) +
                                "&longitude=" + std::to_string(s.lon) +
                                "&hourly=wind_speed_10m&wind_speed_unit=ms&forecast_hours=6&timezone=auto";
        weather_ok = fetch_json(url, forecast, weather_status, 256 * 1024);
        if (weather_ok) wind_eval = alerts::evaluate_wind(forecast, s);
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        weather_status_ = weather_status;
    }

    alerts::Eval sea_eval;
    bool marine_ok = false;
    std::string marine_status = "-";
    if (s.sea_storm && !s.city.empty() && s.lat != 0.0 && s.lon != 0.0) {
        json::Value marine;
        const std::string url = std::string(kMarineUrl) + "?latitude=" + std::to_string(s.lat) +
                                "&longitude=" + std::to_string(s.lon) + "&hourly=wave_height&forecast_hours=12";
        marine_ok = fetch_json(url, marine, marine_status, 256 * 1024);
        if (marine_ok) sea_eval = alerts::evaluate_marine(marine, s);
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        marine_status_ = marine_status;
    }

    alerts::Eval best;
    std::string best_source;
    if (radar_eval.priority > best.priority) {
        best = radar_eval;
        best_source = "radar";
    }
    if (sea_eval.priority > best.priority) {
        best = sea_eval;
        best_source = "marine";
    }
    if (wind_eval.priority > best.priority) {
        best = wind_eval;
        best_source = "weather";
    }

    if (!best.kind.empty()) {
        apply_alarm(best.kind, best.place.empty() ? s.city : best.place, best.detail, false, best_source);
        return;
    }

    std::string current;
    std::string current_source;
    {
        std::lock_guard<std::mutex> lk(mu_);
        current = active_kind_;
        current_source = active_source_;
    }
    if (current.empty()) return;

    // An explicit all-clear for an air-raid alarm: radar-map message or the MCHS RSS feed.
    if (current == "bpla" || current == "rocket") {
        bool otboy = alerts::has_recent_otboy(radar_state, s.scope == "region" ? s.region : s.city, now_s());
        if (!otboy && !s.mchs_rss_url.empty() && host_.http) {
            HttpClientRequest req;
            req.url = s.mchs_rss_url;
            req.timeout_ms = 7000;
            req.max_body_bytes = 128 * 1024;
            HttpClientResponse r = host_.http(req);
            if (r.ok) otboy = alerts::rss_has_otboy(r.body, s.city);
        }
        if (otboy) {
            clear_alarm(true, "отбой по данным источника");
            return;
        }
    }

    // The source that raised the alarm answered and no longer reports it: clear after a few
    // consecutive clean polls (weather/sea alarms never get an "отбой" message). Network
    // errors keep the alarm; webhook alarms are cleared by the webhook or the user.
    const bool source_ok = (current_source == "radar" && radar_ok) ||
                           (current_source == "weather" && weather_ok) ||
                           (current_source == "marine" && marine_ok);
    if (!source_ok) return;
    const int needed = (current_source == "radar") ? 3 : 2;
    int clean = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        clean = ++clean_polls_;
    }
    if (clean >= needed) clear_alarm(true, "угроза снята по данным источника");
}

void AlertsPlugin::apply_alarm(const std::string& kind, const std::string& place, const std::string& detail,
                               bool force, const std::string& source) {
    const int64_t now = now_s();
    alerts::Settings s;
    std::string prev;
    std::string acked;
    int64_t last = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        s = s_;
        prev = active_kind_;
        acked = acked_kind_;
        last = last_announce_s_;
    }
    if (!force && !alerts::should_alert(prev, kind, acked, last, now, s.repeat_min)) {
        std::lock_guard<std::mutex> lk(mu_);
        active_detail_ = detail;
        if (kind == active_kind_) {
            active_source_ = source;
            clean_polls_ = 0;
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (kind != active_kind_) acked_kind_.clear();
        active_kind_ = kind;
        active_source_ = source;
        clean_polls_ = 0;
        active_place_ = place;
        active_detail_ = detail;
        last_announce_s_ = now;
        last_event_ = alerts::announcement_text(kind, place);
    }
    LOGI("Alerts", "ALARM %s (%s) %s", kind.c_str(), place.c_str(), detail.c_str());
    if (s.chime && host_.play_chime) host_.play_chime();
    if (s.led) {
        if (host_.led_animation) host_.led_animation(kind, 8000);
        if (host_.led_indicator) host_.led_indicator(kind);
    }
    if (s.voice && host_.announce) host_.announce(alerts::announcement_text(kind, place), "alert");
}

void AlertsPlugin::clear_alarm(bool announce, const std::string& reason) {
    alerts::Settings s;
    std::string place;
    {
        std::lock_guard<std::mutex> lk(mu_);
        s = s_;
        place = active_place_;
        active_kind_.clear();
        active_place_.clear();
        active_detail_.clear();
        acked_kind_.clear();
        active_source_.clear();
        clean_polls_ = 0;
        last_announce_s_ = 0;
        last_event_ = "Отбой: " + reason;
    }
    LOGI("Alerts", "Alarm cleared: %s", reason.c_str());
    if (s.led) {
        if (host_.led_animation) host_.led_animation("clear", 6000);
        if (host_.led_indicator) host_.led_indicator("");
    }
    if (announce && s.announce_clear && s.voice && host_.announce) {
        host_.announce(alerts::announcement_text("clear", place), "announcement");
    }
}

void AlertsPlugin::run_test(const std::string& kind) {
    alerts::Settings s;
    {
        std::lock_guard<std::mutex> lk(mu_);
        s = s_;
        last_event_ = "Тест: " + kind;
    }
    LOGI("Alerts", "Test %s", kind.c_str());
    if (s.chime && host_.play_chime) host_.play_chime();
    if (s.led && host_.led_animation) host_.led_animation(kind, 6000);
    if (s.voice && host_.announce) {
        host_.announce("Это проверка оповещения. " + alerts::announcement_text(kind, s.city), "alert");
    }
}

json::Value AlertsPlugin::alarm_json_locked() const {
    Value a = Value::make_obj();
    const int64_t now = now_s();
    a["active"] = Value::make_bool(!active_kind_.empty());
    a["kind"] = Value::make_str(active_kind_);
    a["place"] = Value::make_str(active_place_);
    a["detail"] = Value::make_str(active_detail_);
    a["acked"] = Value::make_bool(!active_kind_.empty() && acked_kind_ == active_kind_);
    a["priority"] = Value::make_int(alerts::priority_of(active_kind_));
    a["title"] = Value::make_str((active_kind_ == "rocket")   ? "РАКЕТНАЯ ОПАСНОСТЬ"
                                 : (active_kind_ == "bpla")   ? "ОПАСНОСТЬ БПЛА"
                                 : (active_kind_ == "wind")   ? "СИЛЬНЫЙ ВЕТЕР"
                                 : (active_kind_ == "sea_storm") ? "ШТОРМ НА МОРЕ"
                                                               : "");
    a["lastAnnounceSec"] = Value::make_int(last_announce_s_ > 0 ? (now - last_announce_s_) : 0);
    return a;
}

json::Value AlertsPlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    Value rt = Value::make_obj();
    rt["enabled"] = Value::make_bool(enabled_);
    Value st = alerts::settings_to_json(s_);
    // Never expose the webhook secret through GET /api/plugins.
    st["webhookToken"] = Value::make_str(s_.webhook_token.empty() ? "" : "••••");
    rt["settings"] = std::move(st);
    rt["alarm"] = alarm_json_locked();
    rt["city"] = Value::make_str(s_.city);
    rt["region"] = Value::make_str(s_.region);
    rt["lat"] = Value::make_num(s_.lat);
    rt["lon"] = Value::make_num(s_.lon);
    rt["radarStatus"] = Value::make_str(radar_status_);
    rt["weatherStatus"] = Value::make_str(weather_status_);
    rt["marineStatus"] = Value::make_str(marine_status_);
    rt["lastPollSec"] = Value::make_int(last_poll_ms_.load() > 0 ? (now_ms() - last_poll_ms_.load()) / 1000 : 0);
    rt["lastEvent"] = Value::make_str(last_event_);
    rt["webhook"] = Value::make_bool(webhook_registered_);
    return rt;
}

bool AlertsPlugin::on_set_enabled(bool enabled, std::string& out_error) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled_ = enabled;
    }
    if (enabled) {
        last_poll_ms_.store(0);
        start_worker();
        return true;
    }
    stop_worker();
    if (host_.led_indicator) host_.led_indicator("");
    {
        std::lock_guard<std::mutex> lk(mu_);
        active_kind_.clear();
        active_place_.clear();
        active_detail_.clear();
        acked_kind_.clear();
        active_source_.clear();
        clean_polls_ = 0;
    }
    LOGI("Alerts", "Monitoring disabled; LED indicator cleared");
    out_error.clear();
    return true;
}

bool AlertsPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings, std::string& out_error) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        Value obj = Value::make_obj();
        for (const auto& kv : io_settings) obj[kv.first] = kv.second;
        s_ = alerts::settings_from_json(obj, s_);
        Value norm = alerts::settings_to_json(s_);
        for (const auto& kv : norm.obj_val) io_settings[kv.first] = kv.second;
    }
    last_poll_ms_.store(0);
    return true;
}

json::Value AlertsPlugin::on_action(const std::string& action_id, const json::Value& args,
                                    std::map<std::string, json::Value>& settings) {
    (void)settings;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    if (action_id == "check") {
        last_poll_ms_.store(0);
        out["polling"] = Value::make_bool(true);
        std::lock_guard<std::mutex> lk(mu_);
        out["alarm"] = alarm_json_locked();
        out["city"] = Value::make_str(s_.city);
        out["radarStatus"] = Value::make_str(radar_status_);
        return out;
    }
    if (action_id == "ack") {
        {
            std::lock_guard<std::mutex> lk(mu_);
            acked_kind_ = active_kind_;
        }
        if (host_.led_indicator) host_.led_indicator("");
        out["acked"] = Value::make_bool(true);
        return out;
    }
    if (action_id == "reset") {
        clear_alarm(false, "сброс пользователем");
        out["reset"] = Value::make_bool(true);
        return out;
    }
    auto test = [&](const char* kind) {
        run_test(kind);
        out["test"] = Value::make_str(kind);
        return out;
    };
    if (action_id == "test_bpla") return test("bpla");
    if (action_id == "test_rocket") return test("rocket");
    if (action_id == "test_wind") return test("wind");
    if (action_id == "test_storm") return test("sea_storm");
    if (action_id == "locate") {
        json::Value geo;
        std::string status;
        std::string city;
        {
            std::lock_guard<std::mutex> lk(mu_);
            city = s_.city;
        }
        if (city.empty()) {
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str("city is empty");
            return out;
        }
        const std::string url = std::string(kGeocodeUrl) + "?count=1&language=ru&format=json&name=" + url_encode(city);
        if (!fetch_json(url, geo, status, 64 * 1024)) {
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str(status);
            return out;
        }
        if (const auto* results = geo.get("results"); results && results->is_arr() && !results->arr_val.empty()) {
            const auto& it = results->arr_val.front();
            const double lat = it.get("latitude") ? it.get("latitude")->as_double(0.0) : 0.0;
            const double lon = it.get("longitude") ? it.get("longitude")->as_double(0.0) : 0.0;
            {
                std::lock_guard<std::mutex> lk(mu_);
                s_.lat = lat;
                s_.lon = lon;
            }
            out["lat"] = Value::make_num(lat);
            out["lon"] = Value::make_num(lon);
        }
        return out;
    }
    out["ok"] = Value::make_bool(false);
    out["error"] = Value::make_str("unknown action: " + action_id);
    return out;
}

json::Value AlertsPlugin::on_tool(const std::string& tool_name, const json::Value& args,
                                  std::map<std::string, json::Value>& settings) {
    if (tool_name == "check_safety_alerts") {
        std::lock_guard<std::mutex> lk(mu_);
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["alarm"] = alarm_json_locked();
        out["city"] = Value::make_str(s_.city);
        out["radarStatus"] = Value::make_str(radar_status_);
        out["weatherStatus"] = Value::make_str(weather_status_);
        return out;
    }
    if (tool_name == "show_alert_visual") {
        std::string kind = args.get("kind") ? args.get("kind")->as_str() : "";
        static const char* const kValid[] = {"bpla", "rocket", "wind", "sea_storm", "clear"};
        bool valid = false;
        for (const auto* k : kValid) valid = valid || kind == k;
        Value out = Value::make_obj();
        if (!valid) {
            out["ok"] = Value::make_bool(false);
            out["error"] = Value::make_str("invalid kind");
            return out;
        }
        // Show only: the persistent ring indicator belongs to real alarms (cleared by
        // "отбой"/reset), a model tool call must not leave it lit with no alarm behind it.
        const bool ok = host_.led_animation && host_.led_animation(kind, 6000);
        out["ok"] = Value::make_bool(ok);
        return out;
    }
    (void)settings;
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(false);
    out["error"] = Value::make_str("unknown tool: " + tool_name);
    return out;
}

void AlertsPlugin::on_tick(int64_t now_ms_value) {
    (void)now_ms_value; // polling lives on the plugin's own thread
}

HttpResponse AlertsPlugin::webhook(const HttpRequest& req) {
    alerts::Settings s;
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        s = s_;
        enabled = enabled_;
    }
    // The route exists for the daemon's lifetime; a disabled plugin must not raise alarms.
    // (settings.enabled only switches polling of radar/weather; the webhook is its own source.)
    if (!enabled) {
        return HttpResponse::json("{\"ok\":false,\"error\":\"alerts monitoring is disabled\"}", 409);
    }
    // Without a token anyone on the LAN could make the speaker announce a missile alarm.
    if (s.webhook_token.empty()) {
        return HttpResponse::json("{\"ok\":false,\"error\":\"set webhookToken in the plugin settings first\"}", 403);
    }
    {
        std::string given = query_value(req.query, "token");
        if (given.empty()) {
            json::Value body;
            if (json::Parser::parse(req.body, body)) {
                if (const auto* t = body.get("token"); t && t->is_str()) given = t->as_str();
            }
        }
        if (!constant_time_equals(given, s.webhook_token)) {
            return HttpResponse::json("{\"ok\":false,\"error\":\"invalid token\"}", 403);
        }
    }
    json::Value body;
    if (!json::Parser::parse(req.body, body) || !body.is_obj()) {
        return HttpResponse::json("{\"ok\":false,\"error\":\"invalid json\"}", 400);
    }
    const std::string type = body.get("type") ? body.get("type")->as_str("") : "";
    const std::string text = body.get("text") ? body.get("text")->as_str("") : "";
    std::string place = body.get("place") ? body.get("place")->as_str("") : "";
    if (place.empty()) {
        std::lock_guard<std::mutex> lk(mu_);
        place = s_.city;
    }
    if (type == "ack") {
        {
            std::lock_guard<std::mutex> lk(mu_);
            acked_kind_ = active_kind_;
        }
        if (host_.led_indicator) host_.led_indicator("");
        return HttpResponse::json("{\"ok\":true,\"ack\":true}");
    }
    if (type == "clear" || type == "reset") {
        clear_alarm(type == "clear", "webhook");
        return HttpResponse::json("{\"ok\":true,\"cleared\":true}");
    }
    static const char* const kKinds[] = {"bpla", "rocket", "wind", "sea_storm"};
    bool valid = false;
    for (const auto* k : kKinds) valid = valid || type == k;
    if (!valid) {
        return HttpResponse::json("{\"ok\":false,\"error\":\"type must be bpla|rocket|wind|sea_storm|ack|clear\"}", 400);
    }
    apply_alarm(type, place, text.empty() ? "webhook" : text, true, "webhook");
    Value resp = Value::make_obj();
    resp["ok"] = Value::make_bool(true);
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp["alarm"] = alarm_json_locked();
    }
    return HttpResponse::json(resp.dump(-1));
}

} // namespace openstation
