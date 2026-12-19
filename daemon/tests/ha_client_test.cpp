#include "net/ha_client.hpp"

#include <cassert>
#include <string>

int main() {
    using namespace openstation;

    // 1. Unconfigured Home Assistant returns structured not_configured
    {
        HomeAssistantConfig cfg;
        auto r = ha_fetch_states_with(cfg, [](const HttpClientRequest&) -> HttpClientResponse {
            assert(false && "HTTP should not run when unconfigured");
            return {};
        });
        assert(!r.body.get("ok")->as_bool(true));
        assert(r.body.get("error")->as_str() == "not_configured");
    }

    // 2. Cyrillic case-insensitive entity search + WebUI vs Assistant domain filtering
    {
        const std::string raw = R"JSON([
            {"entity_id":"light.gostinaya_main","state":"on","attributes":{"friendly_name":"Люстра в Гостиной","brightness":128,"area":"Гостиная"}},
            {"entity_id":"sensor.bedroom_temp","state":"23.4","attributes":{"friendly_name":"Температура Спальня","device_class":"temperature","unit_of_measurement":"°C"}},
            {"entity_id":"sensor.kitchen_power","state":"410","attributes":{"friendly_name":"Мощность Чайник","device_class":"power","unit_of_measurement":"W"}},
            {"entity_id":"automation.night_mode","state":"on","attributes":{"friendly_name":"Ночной режим"}},
            {"entity_id":"person.admin","state":"home","attributes":{"friendly_name":"Admin"}}
        ])JSON";

        HomeAssistantConfig cfg{"http://192.168.1.10:8123/", "tok_123"};
        auto mock_ok = [&](const HttpClientRequest& req) -> HttpClientResponse {
            assert(req.url == "http://192.168.1.10:8123/api/states");
            assert(req.max_redirects == 0);
            assert(req.headers.at("Authorization") == "Bearer tok_123");
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = raw;
            return resp;
        };

        // WebUI mode keeps original UI subset (no automation, no power sensor, no person)
        auto ui_res = ha_fetch_states_with(cfg, mock_ok, "", "", /*for_assistant=*/false, 0);
        assert(ui_res.http_status == 200);
        assert(ui_res.body.get("ok")->as_bool(false));
        assert(ui_res.body.get("entities")->arr_val.size() == 2);
        assert(ui_res.body.get("entities")->arr_val[0].get("brightness_pct")->as_int() == 50);

        // Assistant mode includes automation + power sensor and filters by Russian Cyrillic query
        auto asst_all = ha_fetch_states_with(cfg, mock_ok, "", "", /*for_assistant=*/true, 60);
        assert(asst_all.body.get("entities")->arr_val.size() == 4);

        auto asst_ru = ha_fetch_states_with(cfg, mock_ok, "", "люстра", /*for_assistant=*/true, 60);
        assert(asst_ru.body.get("entities")->arr_val.size() == 1);
        assert(asst_ru.body.get("entities")->arr_val[0].get("entity_id")->as_str() == "light.gostinaya_main");
    }

    // 3. Service validation & POST payload construction
    {
        HomeAssistantConfig cfg{"http://ha.local:8123", "tok_xyz"};
        auto bad_dom = ha_call_service_with(
            cfg, [](const HttpClientRequest&) -> HttpClientResponse { return {}; },
            "shell_command", "run", "shell_command.evil", nullptr, true);
        assert(bad_dom.http_status == 400);

        json::Value extra = json::Value::make_obj();
        extra["brightness_pct"] = json::Value::make_int(75);
        std::string captured_url, captured_body;
        auto res = ha_call_service_with(
            cfg,
            [&](const HttpClientRequest& req) -> HttpClientResponse {
                captured_url = req.url;
                captured_body = req.body;
                HttpClientResponse r;
                r.ok = true;
                r.status_code = 200;
                return r;
            },
            "light", "turn_on", "light.gostinaya_main", &extra, true);
        assert(res.http_status == 200);
        assert(res.body.get("ok")->as_bool(false));
        assert(captured_url == "http://ha.local:8123/api/services/light/turn_on");
        json::Value parsed;
        assert(json::Parser::parse(captured_body, parsed));
        assert(parsed.get("entity_id")->as_str() == "light.gostinaya_main");
        assert(parsed.get("brightness_pct")->as_int() == 75);
    }

    return 0;
}
