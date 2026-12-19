#include "../src/plugins/alerts_logic.hpp"

#include <cassert>
#include <cstdio>
#include <string>

namespace {
openstation::json::Value parse(const char* raw) {
    openstation::json::Value v;
    const bool ok = openstation::json::Parser::parse(raw, v);
    assert(ok);
    return v;
}
} // namespace

int main() {
    using namespace openstation;
    using namespace openstation::alerts;

    // --- Settings clamps and round-trip ---
    Settings def;
    json::Value raw = parse(R"JSON({
      "pollSec": 5, "windThresholdMs": 999, "waveThresholdM": 99,
      "repeatMin": 0, "radiusKm": 9999, "scope": "region",
      "city": "Воронеж", "region": "Воронежская область",
      "bpla": false, "webhookToken": "secret"
    })JSON");
    Settings s = settings_from_json(raw, def);
    assert(s.poll_sec == 20);
    assert(s.wind_threshold_ms == 60);
    assert(s.wave_threshold_m == 15.0);
    assert(s.repeat_min == 1);
    assert(s.radius_km == 500);
    assert(s.scope == "region");
    assert(!s.bpla);
    assert(s.webhook_token == "secret");
    json::Value rt = settings_to_json(s);
    assert(rt.get("pollSec")->as_int() == 20);
    assert(settings_from_json(rt).city == "Воронеж");

    // --- radar-map fixture ---
    json::Value state = parse(R"JSON({
      "regions": {
        "Воронежская область": {"bpla": false, "rocket": false, "source_text": "спокойно"},
        "Белгородская область": {"bpla": false, "rocket": true, "source_text": "ракетная опасность"}
      },
      "cities": [
        {"name": "Воронеж", "region": "Воронежская область", "lat": 51.66, "lon": 39.20, "bpla": true, "rocket": false, "source_text": "БПЛА в Воронеже"},
        {"name": "Россошь", "region": "Воронежская область", "lat": 50.20, "lon": 39.57, "bpla": true, "rocket": true, "source_text": "ракета"},
        {"name": "Белгород", "region": "Белгородская область", "lat": 50.60, "lon": 36.59, "bpla": false, "rocket": true},
        {"name": "Москва", "region": "Москва", "lat": 55.75, "lon": 37.62, "bpla": false, "rocket": false}
      ],
      "recent_messages": [
        {"text": "Воронеж - отбой опасности по БПЛА", "ts": 1796760000},
        {"text": "Белгород - ракетная опасность", "ts": 1796760001}
      ]
    })JSON");

    Settings city = def;
    city.scope = "city";
    city.city = "Воронеж";
    Eval e = evaluate_radar(state, city);
    assert(e.kind == "bpla");
    assert(e.priority == 3);
    assert(!e.detail.empty());

    city.city = "Россошь";
    e = evaluate_radar(state, city);
    assert(e.kind == "rocket");
    assert(e.priority == 4);
    assert(priority_of("rocket") > priority_of("bpla"));
    assert(priority_of("bpla") > priority_of("sea_storm"));
    assert(priority_of("sea_storm") > priority_of("wind"));

    // Nearby-city search within radiusKm.
    Settings near = def;
    near.city = "Неизвестный";
    near.lat = 51.60;
    near.lon = 39.25;
    near.radius_km = 30;
    e = evaluate_radar(state, near);
    assert(e.kind == "bpla"); // Воронеж, ~7 km away

    Settings near_far = near;
    near_far.radius_km = 5;
    e = evaluate_radar(state, near_far);
    assert(e.priority == 0); // no active city inside 5 km

    // Region scope aggregates cities.
    Settings region = def;
    region.scope = "region";
    region.region = "Воронежская область";
    e = evaluate_radar(state, region);
    assert(e.priority >= 3);

    // Never alert nationwide without an explicit city/region.
    Settings nowhere;
    assert(evaluate_radar(state, nowhere).priority == 0);

    // Features disabled in settings must not alert.
    Settings no_bpla = city;
    no_bpla.city = "Воронеж";
    no_bpla.bpla = false;
    e = evaluate_radar(state, no_bpla);
    assert(e.kind.empty());

    // --- Отбой ---
    assert(has_recent_otboy(state, "Воронеж", 1796760100));
    assert(!has_recent_otboy(state, "Москва", 1796760100));
    assert(!has_recent_otboy(state, "Воронеж", 1796760000 + 3 * 3600)); // stale window
    assert(rss_has_otboy("<item><title>Воронеж — отбой опасности</title></item>", "Воронеж"));
    assert(!rss_has_otboy("<item><title>Воронеж — опасность БПЛА</title></item>", "Воронеж"));
    auto titles = rss_titles("<rss><item><title>Раз</title></item><item><title><![CDATA[Два]]></title></item></rss>");
    assert(titles.size() == 2);
    assert(titles[0] == "Раз");
    assert(titles[1] == "Два");

    // --- Wind / marine thresholds ---
    Settings w = def;
    w.wind_threshold_ms = 14;
    json::Value forecast = parse(R"JSON({"hourly":{"wind_speed_10m":[3.0,5.0,20.0,21.0]}})JSON");
    Eval we = evaluate_wind(forecast, w);
    assert(we.kind == "wind");
    assert(we.priority == 1);
    json::Value calm = parse(R"JSON({"hourly":{"wind_speed_10m":[3.0,5.0,8.0]}})JSON");
    assert(evaluate_wind(calm, w).kind.empty());
    Settings no_wind = w;
    no_wind.wind = false;
    assert(evaluate_wind(forecast, no_wind).kind.empty());

    Settings m = def;
    m.wave_threshold_m = 1.5;
    json::Value marine = parse(R"JSON({"hourly":{"wave_height":[0.4,2.2,1.0]}})JSON");
    Eval me = evaluate_marine(marine, m);
    assert(me.kind == "sea_storm");
    assert(me.priority == 2);
    json::Value flat = parse(R"JSON({"hourly":{"wave_height":[0.2,0.4]}})JSON");
    assert(evaluate_marine(flat, m).kind.empty());
    assert(me.detail == "Волна до 2,2 м");
    json::Value two = parse(R"JSON({"hourly":{"wave_height":[2.0]}})JSON");
    assert(evaluate_marine(two, m).detail == "Волна до 2 м");

    // Case-insensitive place matching across the whole alphabet (С, Т, Ш are Р..Я).
    assert(place_matches("Севастополь", "севастополь"));
    assert(place_matches("г. Ростов-на-Дону", "ростов"));
    assert(place_matches("Орёл", "Орел"));
    // A mention starts at a word: declension is fine, a word inside another word is not.
    assert(place_matches("Отбой опасности в Воронеже", "Воронеж"));
    assert(place_matches("Отбой: «Белгород»", "белгород"));
    assert(!place_matches("Отбой: Новошахтинск", "Шахтинск"));
    // City scope compares whole names.
    assert(same_place("г. Воронеж", "воронеж"));
    assert(same_place("Ростов-на-Дону", "ростов на дону"));
    assert(same_place("Орёл", "ОРЕЛ"));
    assert(!same_place("Ростов", "Ростов-на-Дону"));
    assert(!same_place("Новгород", "Нижний Новгород"));
    assert(!same_place("", ""));
    {
        // Rocket alarm in "Ростов" (Ярославская обл.) must not trigger for "Ростов-на-Дону".
        json::Value st = parse(R"JSON({"cities":[{"name":"Ростов","region":"Ярославская область","rocket":true}]})JSON");
        Settings rnd = def;
        rnd.city = "Ростов-на-Дону";
        assert(evaluate_radar(st, rnd).priority == 0);
        Settings ros = def;
        ros.city = "ростов";
        assert(evaluate_radar(st, ros).kind == "rocket");
    }
    assert(lower_utf8("ШТОРМ") == "шторм");

    // "Отбой" must be in the same RSS item as our place.
    const std::string feed =
        "<rss><channel><item><title>Курск — отбой опасности</title></item>"
        "<item><title>Воронеж — опасность БПЛА</title></item></channel></rss>";
    assert(!rss_has_otboy(feed, "Воронеж"));
    assert(rss_has_otboy(feed, "Курск"));
    assert(rss_has_otboy("Воронеж: отбой", "воронеж"));

    // --- Announcement policy ---
    assert(should_alert("", "bpla", "", 0, 1000, 5));
    assert(!should_alert("bpla", "bpla", "", 1000, 1000 + 60, 5));
    assert(should_alert("bpla", "bpla", "", 1000, 1000 + 6 * 60, 5));
    assert(!should_alert("bpla", "bpla", "bpla", 1000, 1000 + 6 * 60, 5));
    assert(should_alert("wind", "bpla", "", 1000, 1000 + 10, 5)); // escalation
    assert(should_alert("bpla", "rocket", "", 1000, 1000 + 10, 5)); // escalation
    assert(!should_alert("bpla", "", "", 1000, 2000, 5)); // clear is handled separately

    // --- Announcement texts are strict and localized ---
    assert(announcement_text("bpla", "Воронеж").find("Воронеж") != std::string::npos);
    assert(announcement_text("rocket", "Воронеж").find("укрытие") != std::string::npos);
    assert(announcement_text("clear", "Воронеж").find("Отбой") != std::string::npos);
    assert(announcement_text("unknown", "X").empty());

    // Haversine sanity: Moscow -> Voronezh ~ 470 km.
    const double d = haversine_km(55.75, 37.62, 51.66, 39.20);
    assert(d > 400.0 && d < 550.0);

    std::printf("ALL_ALERTS_LOGIC_TESTS_PASSED\n");
    return 0;
}
