#include "net/internet_radio.hpp"
#include "utils/text.hpp"

#include "net/http_client.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace openstation {
namespace {

using json::Value;

struct PresetDef {
    const char* id;
    const char* name;
    const char* genre;
    const char* url;
    const char* codec;
    int bitrate;
    const char* aliases;
};

// Curated starter catalog verified directly against live streams.
constexpr PresetDef kBuiltinPresets[] = {
    {"ru_europa_plus", "Европа Плюс", "Поп", "http://ep256.hostingradio.ru:8052/europaplus256.mp3", "MP3", 256,
     "europa plus европа плюс еу pop"},
    {"ru_rusradio", "Русское Радио", "Поп", "https://rusradio.hostingradio.ru/rusradio128.mp3", "MP3", 128,
     "russkoe radio русское радио поп"},
    {"ru_hit_fm", "Хит FM", "Поп", "https://hitfm.hostingradio.ru/hitfm128.mp3", "MP3", 128,
     "hit fm хит фм"},
    {"ru_marusya", "Маруся ФМ", "Поп", "https://listen.vdfm.ru:8000/marusya", "MP3", 128,
     "marusya fm маруся фм"},
    {"ru_vanya", "Радио Ваня", "Поп", "https://icecast-radiovanya.cdnvideo.ru/radiovanya", "AAC+", 64,
     "radio vanya радио ваня"},
    {"ru_record", "Radio Record", "Электроника", "https://radiorecord.hostingradio.ru/rr_main96.aacp", "AAC", 96,
     "radio record рекорд радио рекорд электроника dance"},
    {"ru_dfm_dance", "DFM Russian Dance", "Электроника", "https://dfm-dfmrusdance.hostingradio.ru/dfmrusdance96.aacp", "AAC+", 96,
     "dfm дфм танцевальная электроника клубная"},
    {"ru_dfm_90", "DFM Дискач 90-х", "Ретро", "https://dfm-disc90.hostingradio.ru/disc9096.aacp", "AAC+", 96,
     "dfm дискотека 90 дискач девяностые"},
    {"ru_mixadance", "Mixadance FM", "Электроника", "https://stream.mixadance.fm/mixadance", "MP3", 192,
     "mixadance миксаденс house club"},
    {"ru_nashe", "Наше Радио", "Рок", "http://nashe1.hostingradio.ru/nashe-128.mp3", "MP3", 128,
     "nashe radio наше радио русский рок rock"},
    {"ru_rus_rock", "Русский Рок", "Рок", "http://rock.volna.top/RusRock", "MP3", 128,
     "russian rock русский рок альтернатива"},
    {"ru_monte_carlo", "Радио Монте-Карло", "Чилл", "https://mc-mcgold.hostingradio.ru/mcgold96.aacp", "AAC+", 96,
     "monte carlo монте карло lounge лаунж"},
    {"ru_relax_chill", "Relax FM Chillout", "Чилл", "https://pub0101.101.ru/stream/trust/mp3/128/24", "MP3", 128,
     "relax fm chillout релакс фм чиллаут спокойная"},
    {"ru_relax_jazz", "Relax FM Smooth Jazz", "Джаз", "https://pub0201.101.ru/stream/trust/mp3/128/31", "MP3", 128,
     "relax jazz релакс джаз smooth"},
    {"ru_retro_fm", "Ретро ФМ", "Ретро", "http://retroserver.streamr.ru:8043/retro128", "MP3", 128,
     "retro fm ретро фм хиты 80 90"},
    {"ru_radio7", "Радио 7 на семи холмах", "Ретро", "http://radio7server.streamr.ru:8040/radio7256.mp3", "MP3", 256,
     "radio 7 радио 7 на семи холмах"},
    {"ru_chanson", "Шансон Радио", "Шансон", "http://chanson.hostingradio.ru:8041/chanson128.mp3", "MP3", 128,
     "chanson шансон"},
    {"ru_dorognoe", "Дорожное радио", "Шансон", "http://dorognoe.hostingradio.ru:8000/dorognoe", "MP3", 128,
     "dorognoe дорожное радио в дорогу"},
    {"ru_mayak", "Радио Маяк", "Новости", "http://icecast.vgtrk.cdnvideo.ru/mayakfm_mp3_192kbps", "MP3", 192,
     "mayak радио маяк разговорное"},
    {"ru_vesti_fm", "Вести FM", "Новости", "https://icecast-vgtrk.cdnvideo.ru/vestifm_mp3_192kbps", "MP3", 192,
     "vesti fm вести фм новости"},
    {"ru_humor_fm", "Юмор FM", "Новости", "http://pub0101.101.ru:8000/stream/air/aac/64/102", "AAC", 64,
     "humor юмор фм комедия"},
    {"world_lofi", "Lofi 24/7", "Чилл", "http://usa9.fastcast4u.com/proxy/jamz?mp=/1", "MP3", 128,
     "lofi lo-fi лоуфай учеба сон фоновая"},
    {"world_paradise", "Radio Paradise", "Рок", "http://stream-uk1.radioparadise.com/mp3-192", "MP3", 192,
     "radio paradise инди альтернатива"},
    {"world_classic_vinyl", "Classic Vinyl HD", "Джаз", "https://icecast.walmradio.com:8443/classic", "MP3", 320,
     "classic vinyl винил классика ретро джаз"},
};

std::string str_field(const Value& obj, const char* key) {
    const auto* v = obj.get(key);
    return (v && v->is_str()) ? v->as_str() : "";
}

std::string trim_copy(std::string s) {
    auto is_ws = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && is_ws(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && is_ws(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string strip_filler_words(const std::string& norm) {
    static const char* kFillers[] = {"радиостанция", "радио", "волну", "волна", "radio", "fm", "фм", "онлайн", "stream"};
    std::string out;
    size_t i = 0;
    while (i < norm.size()) {
        while (i < norm.size() && norm[i] == ' ') ++i;
        if (i >= norm.size()) break;
        size_t j = i;
        while (j < norm.size() && norm[j] != ' ') ++j;
        std::string tok = norm.substr(i, j - i);
        bool skip = false;
        for (const char* f : kFillers) {
            if (tok == f) {
                skip = true;
                break;
            }
        }
        if (!skip) {
            if (!out.empty()) out.push_back(' ');
            out += tok;
        }
        i = j;
    }
    return out;
}

std::string map_radio_browser_genre(const std::string& raw_tags) {
    const std::string low = InternetRadio::normalize_utf8(raw_tags);
    if (low.find("rock") != std::string::npos || low.find("рок") != std::string::npos || low.find("metal") != std::string::npos) {
        return "Рок";
    }
    if (low.find("jazz") != std::string::npos || low.find("джаз") != std::string::npos || low.find("blues") != std::string::npos) {
        return "Джаз";
    }
    if (low.find("chill") != std::string::npos || low.find("ambient") != std::string::npos ||
        low.find("lounge") != std::string::npos || low.find("lofi") != std::string::npos) {
        return "Чилл";
    }
    if (low.find("dance") != std::string::npos || low.find("trance") != std::string::npos ||
        low.find("house") != std::string::npos || low.find("electro") != std::string::npos ||
        low.find("dnb") != std::string::npos) {
        return "Электроника";
    }
    if (low.find("retro") != std::string::npos || low.find("80") != std::string::npos ||
        low.find("90") != std::string::npos || low.find("oldies") != std::string::npos) {
        return "Ретро";
    }
    if (low.find("news") != std::string::npos || low.find("talk") != std::string::npos ||
        low.find("новости") != std::string::npos) {
        return "Новости";
    }
    if (low.find("chanson") != std::string::npos || low.find("шансон") != std::string::npos) {
        return "Шансон";
    }
    if (low.find("classic") != std::string::npos || low.find("классик") != std::string::npos) {
        return "Классика";
    }
    return "Мир";
}

bool write_file_atomic(const std::string& path, const std::string& content) {
    const std::string tmp = path + ".tmp." + std::to_string(static_cast<long>(getpid()));
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < content.size()) {
        const ssize_t n = write(fd, content.data() + sent, content.size() - sent);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp.c_str());
        return false;
    }
    if (close(fd) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::string read_file_bounded(const std::string& path, size_t max_bytes = 512 * 1024) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return {};
    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<size_t>(st.st_size) > max_bytes) {
        close(fd);
        return {};
    }
    std::string data(static_cast<size_t>(st.st_size), '\0');
    size_t got = 0;
    while (got < data.size()) {
        const ssize_t n = read(fd, &data[got], data.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    close(fd);
    data.resize(got);
    return data;
}

RadioStation station_from_json(const Value& o) {
    RadioStation st;
    st.id = str_field(o, "id");
    st.name = str_field(o, "name");
    st.genre = str_field(o, "genre");
    st.url = str_field(o, "url");
    st.codec = str_field(o, "codec");
    if (st.codec.empty()) st.codec = "MP3";
    if (const auto* b = o.get("bitrate")) st.bitrate = b->as_int(0);
    st.country = str_field(o, "country");
    st.aliases = str_field(o, "aliases");
    if (const auto* f = o.get("favorite")) st.favorite = f->as_bool(false);
    if (const auto* c = o.get("custom")) st.custom = c->as_bool(false);
    if (const auto* bi = o.get("builtin")) st.builtin = bi->as_bool(false);
    return st;
}

} // namespace

Value RadioStation::to_json() const {
    Value o = Value::make_obj();
    o["id"] = Value::make_str(id);
    o["name"] = Value::make_str(name);
    o["genre"] = Value::make_str(genre);
    o["url"] = Value::make_str(url);
    o["codec"] = Value::make_str(codec);
    o["bitrate"] = Value::make_int(bitrate);
    if (!country.empty()) o["country"] = Value::make_str(country);
    o["custom"] = Value::make_bool(custom);
    o["favorite"] = Value::make_bool(favorite);
    o["builtin"] = Value::make_bool(builtin);
    return o;
}

bool InternetRadio::is_valid_stream_url(const std::string& raw) {
    if (raw.empty() || raw.size() > 512) return false;
    const bool is_http = raw.rfind("http://", 0) == 0;
    const bool is_https = raw.rfind("https://", 0) == 0;
    if (!is_http && !is_https) return false;
    for (unsigned char c : raw) {
        if (c <= 0x20 || c == 0x7F || c == '"' || c == '<' || c == '>') return false;
    }
    const size_t scheme_len = is_https ? 8 : 7;
    if (raw.size() <= scheme_len) return false;
    const size_t slash = raw.find('/', scheme_len);
    const std::string authority = (slash == std::string::npos)
        ? raw.substr(scheme_len)
        : raw.substr(scheme_len, slash - scheme_len);
    if (authority.empty() || authority.front() == ':' || authority.find('@') != std::string::npos) {
        return false;
    }
    return true;
}

std::string InternetRadio::normalize_utf8(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_space = true;
    for (size_t i = 0; i < raw.size();) {
        const unsigned char b0 = static_cast<unsigned char>(raw[i]);
        if (b0 < 0x80) {
            if (std::isalnum(b0)) {
                out.push_back(static_cast<char>(std::tolower(b0)));
                prev_space = false;
            } else if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            ++i;
            continue;
        }
        if (i + 1 < raw.size() && (b0 == 0xD0 || b0 == 0xD1)) {
            const unsigned char b1 = static_cast<unsigned char>(raw[i + 1]);
            // UTF-8 Cyrillic: D0 81 (Ё), D1 91 (ё), D0 90..AF (А..Я), D0 B0..BF / D1 80..8F (а..я)
            if (b0 == 0xD0 && b1 == 0x81) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5)); // ё -> е
                prev_space = false;
            } else if (b0 == 0xD1 && b1 == 0x91) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(0xB5)); // ё -> е
                prev_space = false;
            } else if (b0 == 0xD0 && b1 >= 0x90 && b1 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(b1 + 0x20));
                prev_space = false;
            } else if (b0 == 0xD0 && b1 >= 0xA0 && b1 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(b1 - 0x20));
                prev_space = false;
            } else {
                out.push_back(static_cast<char>(b0));
                out.push_back(static_cast<char>(b1));
                prev_space = false;
            }
            i += 2;
            continue;
        }
        // Other UTF-8 multi-byte sequence: pass through unchanged.
        size_t seq_len = 1;
        if ((b0 & 0xE0) == 0xC0) seq_len = 2;
        else if ((b0 & 0xF0) == 0xE0) seq_len = 3;
        else if ((b0 & 0xF8) == 0xF0) seq_len = 4;
        for (size_t k = 0; k < seq_len && (i + k) < raw.size(); ++k) {
            out.push_back(raw[i + k]);
        }
        prev_space = false;
        i += seq_len;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::vector<RadioStation> InternetRadio::parse_radio_browser_json(const std::string& json_body, int limit) {
    std::vector<RadioStation> out;
    if (limit <= 0) return out;
    Value root;
    if (!json::Parser::parse(json_body, root) || !root.is_arr()) return out;

    std::unordered_set<std::string> seen_urls;
    for (const auto& item : root.arr_val) {
        if (!item.is_obj()) continue;
        if (const auto* ok = item.get("lastcheckok"); ok && ok->is_num() && ok->as_int(1) == 0) {
            continue;
        }
        std::string nm = trim_copy(str_field(item, "name"));
        std::string url = trim_copy(str_field(item, "url_resolved"));
        if (url.empty()) url = trim_copy(str_field(item, "url"));
        if (nm.empty() || !is_valid_stream_url(url)) continue;
        if (!seen_urls.insert(url).second) continue;

        RadioStation st;
        const std::string uuid = trim_copy(str_field(item, "stationuuid"));
        st.id = uuid.empty() ? ("rb_" + std::to_string(out.size() + 1)) : ("rb_" + uuid.substr(0, std::min<size_t>(16, uuid.size())));
        nm = utf8_prefix(nm, 96);
        st.name = std::move(nm);
        const std::string tags = str_field(item, "tags");
        st.genre = map_radio_browser_genre(tags);
        st.url = std::move(url);
        st.codec = trim_copy(str_field(item, "codec"));
        if (st.codec.empty()) st.codec = "STREAM";
        if (const auto* br = item.get("bitrate")) st.bitrate = std::max(0, br->as_int(0));
        st.country = trim_copy(str_field(item, "countrycode"));
        st.aliases = tags;
        st.custom = false;
        st.favorite = false;
        st.builtin = false;
        out.push_back(std::move(st));
        if (static_cast<int>(out.size()) >= limit) break;
    }
    return out;
}

InternetRadio::InternetRadio(const std::atomic<bool>& shutdown, std::string storage_path)
    : shutdown_(shutdown), storage_path_(std::move(storage_path)) {
    std::lock_guard<std::mutex> lk(mu_);
    load_locked();
}

bool InternetRadio::load_locked() {
    const std::string raw = read_file_bounded(storage_path_);
    if (raw.empty()) return false;
    Value root;
    if (!json::Parser::parse(raw, root) || !root.is_obj()) return false;

    custom_stations_.clear();
    favorite_presets_.clear();
    hidden_presets_.clear();
    last_station_id_ = trim_copy(str_field(root, "lastStationId"));
    if (const auto* ls = root.get("lastStation"); ls && ls->is_obj()) {
        RadioStation st = station_from_json(*ls);
        // A built-in station saved before its stream moved keeps the dead URL on disk: take the
        // current one from the catalog (favorites are stored by id and need nothing).
        for (const auto& p : kBuiltinPresets) {
            if (st.id == p.id) {
                st.url = p.url;
                st.codec = p.codec;
                st.bitrate = p.bitrate;
                break;
            }
        }
        if (!st.name.empty() && is_valid_stream_url(st.url)) {
            last_station_ = std::move(st);
        }
    }
    if (const auto* favs = root.get("favorites"); favs && favs->is_arr()) {
        for (const auto& f : favs->arr_val) {
            if (f.is_str() && !f.as_str().empty()) favorite_presets_.insert(f.as_str());
        }
    }
    if (const auto* hid = root.get("hiddenPresets"); hid && hid->is_arr()) {
        for (const auto& h : hid->arr_val) {
            if (h.is_str() && !h.as_str().empty()) hidden_presets_.insert(h.as_str());
        }
    }
    if (const auto* seq = root.get("nextSeq"); seq && seq->is_num()) {
        next_custom_seq_ = static_cast<uint64_t>(std::max<int64_t>(1, seq->as_i64(1)));
    }
    if (const auto* cs = root.get("customStations"); cs && cs->is_arr()) {
        for (const auto& item : cs->arr_val) {
            if (!item.is_obj()) continue;
            RadioStation st = station_from_json(item);
            if (st.id.empty() || st.name.empty() || !is_valid_stream_url(st.url)) continue;
            st.custom = true;
            st.builtin = false;
            custom_stations_.push_back(std::move(st));
        }
    }
    return true;
}

bool InternetRadio::save_locked() const {
    Value root = Value::make_obj();
    root["lastStationId"] = Value::make_str(last_station_id_);
    root["nextSeq"] = Value::make_int(static_cast<int64_t>(next_custom_seq_));
    if (last_station_.has_value()) {
        root["lastStation"] = last_station_->to_json();
    }
    Value favs = Value::make_arr();
    for (const auto& f : favorite_presets_) favs.push(Value::make_str(f));
    root["favorites"] = std::move(favs);

    Value hid = Value::make_arr();
    for (const auto& h : hidden_presets_) hid.push(Value::make_str(h));
    root["hiddenPresets"] = std::move(hid);

    Value cs = Value::make_arr();
    for (const auto& st : custom_stations_) cs.push(st.to_json());
    root["customStations"] = std::move(cs);

    return write_file_atomic(storage_path_, root.dump(2) + "\n");
}

std::vector<RadioStation> InternetRadio::build_list_locked() const {
    std::vector<RadioStation> out;
    out.reserve(custom_stations_.size() + sizeof(kBuiltinPresets) / sizeof(kBuiltinPresets[0]));

    for (const auto& st : custom_stations_) {
        out.push_back(st);
    }
    for (const auto& p : kBuiltinPresets) {
        if (hidden_presets_.count(p.id)) continue;
        RadioStation st;
        st.id = p.id;
        st.name = p.name;
        st.genre = p.genre;
        st.url = p.url;
        st.codec = p.codec;
        st.bitrate = p.bitrate;
        st.aliases = p.aliases;
        st.custom = false;
        st.builtin = true;
        st.favorite = favorite_presets_.count(p.id) > 0;
        out.push_back(std::move(st));
    }

    // Keep favorites cleanly surfaced first while preserving relative order inside each group.
    std::stable_sort(out.begin(), out.end(), [](const RadioStation& a, const RadioStation& b) {
        if (a.favorite != b.favorite) return a.favorite > b.favorite;
        return a.custom > b.custom;
    });
    return out;
}

std::string InternetRadio::make_custom_id_locked() const {
    return "custom_" + std::to_string(next_custom_seq_);
}

std::vector<RadioStation> InternetRadio::list_stations() const {
    std::lock_guard<std::mutex> lk(mu_);
    return build_list_locked();
}

std::optional<RadioStation> InternetRadio::get_station(const std::string& id) const {
    if (id.empty()) return std::nullopt;
    std::lock_guard<std::mutex> lk(mu_);
    const auto all = build_list_locked();
    for (const auto& st : all) {
        if (st.id == id) return st;
    }
    if (last_station_.has_value() && last_station_->id == id) {
        return last_station_;
    }
    return std::nullopt;
}

std::optional<RadioStation> InternetRadio::find_by_url(const std::string& url) const {
    if (url.empty()) return std::nullopt;
    std::lock_guard<std::mutex> lk(mu_);
    const auto all = build_list_locked();
    for (const auto& st : all) {
        if (st.url == url) return st;
    }
    return std::nullopt;
}

std::optional<RadioStation> InternetRadio::match_local_station(const std::string& query) const {
    const std::string q_norm = normalize_utf8(query);
    if (q_norm.empty()) return std::nullopt;
    const std::string q_core = strip_filler_words(q_norm);

    std::lock_guard<std::mutex> lk(mu_);
    const auto all = build_list_locked();
    int best_score = 0;
    std::optional<RadioStation> best;

    for (const auto& st : all) {
        const std::string nm_norm = normalize_utf8(st.name);
        const std::string nm_core = strip_filler_words(nm_norm);
        const std::string genre_norm = normalize_utf8(st.genre);
        const std::string alias_norm = normalize_utf8(st.aliases);

        int score = 0;
        if (st.id == query || nm_norm == q_norm) {
            score = 1000;
        } else if (!q_core.empty() && !nm_core.empty() && nm_core == q_core) {
            score = 920;
        } else if (nm_norm.find(q_norm) != std::string::npos) {
            score = 800;
        } else if (!q_core.empty() && nm_norm.find(q_core) != std::string::npos) {
            score = 720;
        } else if (!q_core.empty() && alias_norm.find(q_core) != std::string::npos) {
            score = 620;
        } else if (alias_norm.find(q_norm) != std::string::npos) {
            score = 560;
        } else if (genre_norm == q_norm || (!q_core.empty() && genre_norm == q_core)) {
            score = 480;
        } else if (!q_core.empty() && genre_norm.find(q_core) != std::string::npos) {
            score = 400;
        }
        if (score > 0 && st.favorite) score += 25;
        if (score > 0 && st.custom) score += 10;

        if (score > best_score) {
            best_score = score;
            best = st;
        }
    }
    return best;
}

std::optional<RadioStation> InternetRadio::default_station() const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto all = build_list_locked();
    if (!last_station_id_.empty()) {
        for (const auto& st : all) {
            if (st.id == last_station_id_) return st;
        }
    }
    if (last_station_.has_value() && is_valid_stream_url(last_station_->url)) {
        return last_station_;
    }
    if (!all.empty()) return all.front();
    return std::nullopt;
}

std::optional<RadioStation> InternetRadio::adjacent_station(const std::string& current_id,
                                                            int delta,
                                                            bool favorites_only) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<RadioStation> pool;
    const auto all = build_list_locked();
    for (const auto& st : all) {
        if (!favorites_only || st.favorite) pool.push_back(st);
    }
    if (pool.empty()) pool = all;
    if (pool.empty()) return std::nullopt;

    const std::string ref_id = !current_id.empty() ? current_id : last_station_id_;
    int idx = -1;
    for (size_t i = 0; i < pool.size(); ++i) {
        if (pool[i].id == ref_id) {
            idx = static_cast<int>(i);
            break;
        }
    }
    const int n = static_cast<int>(pool.size());
    const int step = (delta >= 0) ? 1 : -1;
    const int next_idx = (idx < 0)
        ? ((step > 0) ? 0 : (n - 1))
        : ((idx + step + n) % n);
    return pool[static_cast<size_t>(next_idx)];
}

bool InternetRadio::add_custom_station(const std::string& name,
                                         const std::string& url,
                                         const std::string& genre,
                                         std::string& out_id,
                                         std::string& out_err,
                                         bool favorite,
                                         const std::string& codec,
                                         int bitrate) {
    const std::string clean_name = trim_copy(name);
    const std::string clean_url = trim_copy(url);
    std::string clean_genre = trim_copy(genre);
    if (clean_name.empty()) {
        out_err = "Укажите название радиостанции";
        return false;
    }
    if (clean_name.size() > 96) {
        out_err = "Название слишком длинное (макс. 96 символов)";
        return false;
    }
    if (!is_valid_stream_url(clean_url)) {
        out_err = "Некорректный URL потока (нужен http:// или https://)";
        return false;
    }
    if (clean_genre.empty()) clean_genre = "Свои";
    clean_genre = utf8_prefix(clean_genre, 40);

    std::lock_guard<std::mutex> lk(mu_);
    // Avoid duplicates by URL: if matching built-in preset exists, just mark favorite.
    for (const auto& p : kBuiltinPresets) {
        if (clean_url == p.url) {
            hidden_presets_.erase(p.id);
            if (favorite) favorite_presets_.insert(p.id);
            out_id = p.id;
            if (!save_locked()) {
                out_err = "Не удалось сохранить список станций";
                return false;
            }
            ++revision_;
            return true;
        }
    }
    for (auto& existing : custom_stations_) {
        if (existing.url == clean_url) {
            existing.name = clean_name;
            existing.genre = clean_genre;
            if (favorite) existing.favorite = true;
            if (!codec.empty()) existing.codec = codec;
            if (bitrate > 0) existing.bitrate = bitrate;
            out_id = existing.id;
            if (!save_locked()) {
                out_err = "Не удалось сохранить список станций";
                return false;
            }
            ++revision_;
            return true;
        }
    }
    if (custom_stations_.size() >= 120) {
        out_err = "Достигнут лимит пользовательских станций (120)";
        return false;
    }

    RadioStation st;
    st.id = make_custom_id_locked();
    ++next_custom_seq_;
    st.name = clean_name;
    st.genre = clean_genre;
    st.url = clean_url;
    st.codec = codec.empty() ? "STREAM" : codec;
    st.bitrate = std::max(0, bitrate);
    st.custom = true;
    st.favorite = favorite;
    st.builtin = false;
    out_id = st.id;
    custom_stations_.push_back(std::move(st));
    if (!save_locked()) {
        out_err = "Не удалось сохранить файл станций";
        return false;
    }
    ++revision_;
    return true;
}

bool InternetRadio::remove_station(const std::string& id, std::string& out_err) {
    if (id.empty()) {
        out_err = "Не указан id станции";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = custom_stations_.begin(); it != custom_stations_.end(); ++it) {
        if (it->id == id) {
            custom_stations_.erase(it);
            if (last_station_id_ == id) last_station_id_.clear();
            if (!save_locked()) {
                out_err = "Не удалось сохранить изменения";
                return false;
            }
            ++revision_;
            return true;
        }
    }
    for (const auto& p : kBuiltinPresets) {
        if (id == p.id) {
            hidden_presets_.insert(p.id);
            favorite_presets_.erase(p.id);
            if (last_station_id_ == id) last_station_id_.clear();
            if (!save_locked()) {
                out_err = "Не удалось сохранить изменения";
                return false;
            }
            ++revision_;
            return true;
        }
    }
    out_err = "Станция не найдена";
    return false;
}

bool InternetRadio::set_favorite(const std::string& id, bool fav, std::string& out_err) {
    if (id.empty()) {
        out_err = "Не указан id станции";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& st : custom_stations_) {
        if (st.id == id) {
            st.favorite = fav;
            if (!save_locked()) {
                out_err = "Не удалось сохранить избранное";
                return false;
            }
            ++revision_;
            return true;
        }
    }
    for (const auto& p : kBuiltinPresets) {
        if (id == p.id) {
            if (fav) {
                hidden_presets_.erase(p.id);
                favorite_presets_.insert(p.id);
            } else {
                favorite_presets_.erase(p.id);
            }
            if (!save_locked()) {
                out_err = "Не удалось сохранить избранное";
                return false;
            }
            ++revision_;
            return true;
        }
    }
    out_err = "Станция не найдена";
    return false;
}

bool InternetRadio::reset_defaults(std::string& out_err) {
    std::lock_guard<std::mutex> lk(mu_);
    hidden_presets_.clear();
    if (!save_locked()) {
        out_err = "Не удалось восстановить встроенные станции";
        return false;
    }
    ++revision_;
    return true;
}

void InternetRadio::set_last_played(const RadioStation& station) {
    std::lock_guard<std::mutex> lk(mu_);
    last_station_id_ = station.id;
    last_station_ = station;
    ++revision_;
    save_locked();
}

std::optional<RadioStation> InternetRadio::last_station() const {
    std::lock_guard<std::mutex> lk(mu_);
    return last_station_;
}

std::string InternetRadio::last_station_id() const {
    std::lock_guard<std::mutex> lk(mu_);
    return last_station_id_;
}

std::vector<RadioStation> InternetRadio::search_online(const std::string& query, const std::string& tag, int limit) const {
    const int capped = std::clamp(limit, 1, 40);
    const std::string q_clean = trim_copy(query);
    const std::string t_clean = trim_copy(tag);

    // nl1/at1/fi1 no longer resolve. de1/de2 sit on hosting that some ISPs throttle: a TLS
    // connection freezes after ~20 KB, so one 40-station answer (~50 KB) never completed and the
    // search came back empty after a 6 s timeout per mirror. Pages of 10 stations (~12 KB) over
    // separate connections always fit; the mirror that answered is tried first next time.
    static const char* kMirrors[] = {
        "https://de1.api.radio-browser.info",
        "https://de2.api.radio-browser.info",
        "https://all.api.radio-browser.info",
    };
    constexpr int kMirrorCount = static_cast<int>(sizeof(kMirrors) / sizeof(kMirrors[0]));
    constexpr int kPage = 10;
    static std::atomic<int> s_good_mirror{0};

    auto make_path = [&](bool tag_retry, int offset) {
        const std::string common = "limit=" + std::to_string(kPage) + "&offset=" + std::to_string(offset) +
                                   "&order=clickcount&reverse=true&hidebroken=true";
        if (tag_retry) {
            return "/json/stations/search?" + common + "&tag=" + url_encode(normalize_utf8(q_clean));
        }
        if (q_clean.empty() && t_clean.empty()) {
            return "/json/stations/bycountrycodeexact/RU?" + common;
        }
        std::string path = "/json/stations/search?" + common;
        if (!q_clean.empty()) path += "&name=" + url_encode(q_clean);
        if (!t_clean.empty()) path += "&tag=" + url_encode(t_clean);
        return path;
    };
    // Returns the number of raw items on the page, or -1 when the request failed.
    auto fetch_page = [&](const char* base, const std::string& path, std::vector<RadioStation>& out,
                          std::unordered_set<std::string>& seen) -> int {
        HttpClientRequest req;
        req.method = "GET";
        req.url = std::string(base) + path;
        req.headers["User-Agent"] = "OpenStationMax/1.6";
        req.headers["Accept"] = "application/json";
        req.timeout_ms = 5000;
        req.max_body_bytes = 128 * 1024;
        req.abort_req = &shutdown_;
        const HttpClientResponse resp = http_perform(req);
        if (!resp.ok || resp.status_code != 200 || resp.body.empty()) return -1;
        Value root;
        if (!json::Parser::parse(resp.body, root) || !root.is_arr()) return -1;
        for (auto& st : parse_radio_browser_json(resp.body, kPage)) {
            if (static_cast<int>(out.size()) >= capped) break;
            if (seen.insert(st.url).second) out.push_back(std::move(st));
        }
        return static_cast<int>(root.arr_val.size());
    };

    const int first = std::clamp(s_good_mirror.load(), 0, kMirrorCount - 1);
    for (int k = 0; k < kMirrorCount && !shutdown_.load(); ++k) {
        const int mi = (first + k) % kMirrorCount;
        std::vector<RadioStation> out;
        std::unordered_set<std::string> seen;
        bool answered = false;
        // Pass 1 retries a name search that found nothing as a tag search ("джаз" -> tag).
        for (int pass = 0; pass < 2 && !shutdown_.load(); ++pass) {
            if (pass == 1 && (!out.empty() || q_clean.empty() || !t_clean.empty())) break;
            for (int offset = 0; offset < capped * 2 && static_cast<int>(out.size()) < capped; offset += kPage) {
                if (shutdown_.load()) break;
                const int items = fetch_page(kMirrors[mi], make_path(pass == 1, offset), out, seen);
                if (items < 0) break;  // this page failed: keep what the earlier pages gave
                answered = true;
                if (items < kPage) break;  // last page
            }
        }
        if (answered) {
            s_good_mirror.store(mi);
            for (size_t i = 0; i < out.size(); ++i) {
                if (out[i].id.rfind("rb_", 0) == 0 && out[i].id.size() <= 5) out[i].id = "rb_" + std::to_string(i + 1);
            }
            return out;
        }
    }
    return {};
}

Value InternetRadio::to_state_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto list = build_list_locked();
    Value out = Value::make_obj();
    out["lastStationId"] = Value::make_str(last_station_id_);
    if (last_station_.has_value()) {
        out["lastStation"] = last_station_->to_json();
    }
    int fav_count = 0;
    Value arr = Value::make_arr();
    for (const auto& st : list) {
        if (st.favorite) ++fav_count;
        arr.push(st.to_json());
    }
    out["favoritesCount"] = Value::make_int(fav_count);
    out["hiddenPresetsCount"] = Value::make_int(static_cast<int64_t>(hidden_presets_.size()));
    out["revision"] = Value::make_int(static_cast<int64_t>(revision_));
    out["stations"] = std::move(arr);
    return out;
}

uint64_t InternetRadio::revision() const {
    std::lock_guard<std::mutex> lk(mu_);
    return revision_;
}

} // namespace openstation
