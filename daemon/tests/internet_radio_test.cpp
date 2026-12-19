#include "net/internet_radio.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

using namespace openstation;

namespace openstation {
bool ensure_sntp_time(int, bool) { return false; }
} // namespace openstation

int main() {
    std::atomic<bool> stop{false};
    const char* tmp_dir = getenv("TMPDIR");
    std::string dir = (tmp_dir && *tmp_dir) ? tmp_dir : (access("/tmp", W_OK) == 0 ? "/tmp" : "/data/local/tmp");
    std::string tmpl_str = dir + "/openstation_radio_test_XXXXXX";
    const int fd = mkstemp(&tmpl_str[0]);
    assert(fd >= 0);
    close(fd);
    const char* tmpl = tmpl_str.c_str();
    unlink(tmpl);

    // URL validation
    assert(InternetRadio::is_valid_stream_url("https://rusradio.hostingradio.ru/rusradio96.aacp"));
    assert(InternetRadio::is_valid_stream_url("http://ep256.hostingradio.ru:8052/europaplus256.mp3"));
    assert(!InternetRadio::is_valid_stream_url(""));
    assert(!InternetRadio::is_valid_stream_url("ftp://example.com/radio.mp3"));
    assert(!InternetRadio::is_valid_stream_url("javascript:alert(1)"));
    assert(!InternetRadio::is_valid_stream_url("http://host with space/stream"));
    assert(!InternetRadio::is_valid_stream_url("http://user:pass@host/stream"));
    assert(!InternetRadio::is_valid_stream_url("http://:8000/stream"));

    // UTF-8 normalization (Cyrillic + ё/Ё -> е + case fold)
    assert(InternetRadio::normalize_utf8("Ретро ФМ! Ёжик") == "ретро фм ежик");
    assert(InternetRadio::normalize_utf8("Europa Plus 256k") == "europa plus 256k");

    // Radio-Browser JSON parsing + broken/duplicate filtering
    const std::string rb_json = R"([
        {"stationuuid":"11111111-2222-3333-4444","name":"Test Jazz FM","url_resolved":"https://example.org/jazz.mp3","codec":"MP3","bitrate":192,"tags":"smooth jazz,chillout","countrycode":"DE","lastcheckok":1},
        {"stationuuid":"dup","name":"Duplicate URL","url_resolved":"https://example.org/jazz.mp3","codec":"MP3","bitrate":128,"lastcheckok":1},
        {"stationuuid":"bad1","name":"Broken Radio","url_resolved":"https://example.org/dead.mp3","codec":"MP3","bitrate":128,"lastcheckok":0},
        {"stationuuid":"bad2","name":"Bad Scheme","url":"ftp://example.org/bad","codec":"MP3","bitrate":128,"lastcheckok":1}
    ])";
    const auto parsed = InternetRadio::parse_radio_browser_json(rb_json, 10);
    assert(parsed.size() == 1);
    assert(parsed[0].name == "Test Jazz FM");
    assert(parsed[0].genre == "Джаз");
    assert(parsed[0].bitrate == 192);

    // Local catalog, fuzzy match, favorites, custom persistence, adjacent wrap
    {
        InternetRadio radio(stop, tmpl);
        const auto list = radio.list_stations();
        assert(!list.empty());

        const auto mayak = radio.match_local_station("радио Маяк");
        assert(mayak.has_value() && mayak->id == "ru_mayak");

        const auto eur = radio.match_local_station("Европа Плюс");
        assert(eur.has_value() && eur->id == "ru_europa_plus");

        const auto jazz = radio.match_local_station("джаз");
        assert(jazz.has_value() && jazz->genre == "Джаз");

        std::string custom_id, err;
        assert(!radio.add_custom_station("", "http://example.com/s.mp3", "Рок", custom_id, err));
        assert(!radio.add_custom_station("My Stream", "ftp://bad", "Рок", custom_id, err));
        assert(radio.add_custom_station("Домашнее Радио", "http://192.168.1.50:8000/stream", "Чилл", custom_id, err, true, "MP3", 320));
        assert(!custom_id.empty());

        const auto custom_match = radio.match_local_station("домашнее");
        assert(custom_match.has_value() && custom_match->id == custom_id && custom_match->favorite);

        assert(radio.set_favorite("ru_mayak", true, err));
        radio.set_last_played(*mayak);

        const auto next1 = radio.adjacent_station("ru_mayak", +1, false);
        assert(next1.has_value() && next1->id != "ru_mayak");
        const auto prev1 = radio.adjacent_station(next1->id, -1, false);
        assert(prev1.has_value() && prev1->id == "ru_mayak");
    }

    // Reload from disk verifies persistence
    {
        InternetRadio reloaded(stop, tmpl);
        assert(reloaded.last_station_id() == "ru_mayak");
        const auto custom_match = reloaded.match_local_station("домашнее");
        assert(custom_match.has_value() && custom_match->custom && custom_match->favorite);
        const auto mayak = reloaded.get_station("ru_mayak");
        assert(mayak.has_value() && mayak->favorite);

        std::string err;
        assert(reloaded.remove_station(custom_match->id, err));
        assert(!reloaded.match_local_station("домашнее").has_value());

        assert(reloaded.remove_station("ru_europa_plus", err));
        assert(!reloaded.get_station("ru_europa_plus").has_value());
        assert(reloaded.reset_defaults(err));
        assert(reloaded.get_station("ru_europa_plus").has_value());
    }

    unlink(tmpl);
    return 0;
}
