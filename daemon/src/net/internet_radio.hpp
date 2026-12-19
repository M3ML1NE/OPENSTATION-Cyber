#pragma once

#include "utils/json_min.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace openstation {

struct RadioStation {
    std::string id;
    std::string name;
    std::string genre;
    std::string url;
    std::string codec = "MP3";
    int bitrate = 0;
    std::string country;
    std::string aliases;
    bool custom = false;
    bool favorite = false;
    bool builtin = false;

    json::Value to_json() const;
};

class InternetRadio {
public:
    explicit InternetRadio(
        const std::atomic<bool>& shutdown,
        std::string storage_path = "/data/local/openstation/radio_stations.json");

    static bool is_valid_stream_url(const std::string& url);
    static std::string normalize_utf8(const std::string& raw);
    static std::vector<RadioStation> parse_radio_browser_json(const std::string& json_body, int limit = 20);

    std::vector<RadioStation> list_stations() const;
    std::optional<RadioStation> get_station(const std::string& id) const;
    std::optional<RadioStation> find_by_url(const std::string& url) const;
    std::optional<RadioStation> match_local_station(const std::string& query) const;
    std::optional<RadioStation> default_station() const;
    std::optional<RadioStation> adjacent_station(const std::string& current_id, int delta, bool favorites_only = false) const;

    bool add_custom_station(const std::string& name,
                            const std::string& url,
                            const std::string& genre,
                            std::string& out_id,
                            std::string& out_err,
                            bool favorite = true,
                            const std::string& codec = "",
                            int bitrate = 0);
    bool remove_station(const std::string& id, std::string& out_err);
    bool set_favorite(const std::string& id, bool fav, std::string& out_err);
    bool reset_defaults(std::string& out_err);

    void set_last_played(const RadioStation& station);
    std::optional<RadioStation> last_station() const;
    std::string last_station_id() const;

    std::vector<RadioStation> search_online(const std::string& query, const std::string& tag = "", int limit = 20) const;

    json::Value to_state_json() const;
    uint64_t revision() const;

private:
    bool load_locked();
    bool save_locked() const;
    std::vector<RadioStation> build_list_locked() const;
    std::string make_custom_id_locked() const;

    const std::atomic<bool>& shutdown_;
    std::string storage_path_;
    mutable std::mutex mu_;

    std::vector<RadioStation> custom_stations_;
    std::unordered_set<std::string> favorite_presets_;
    std::unordered_set<std::string> hidden_presets_;
    std::string last_station_id_;
    std::optional<RadioStation> last_station_;
    uint64_t next_custom_seq_ = 1;
    uint64_t revision_ = 1;
};

} // namespace openstation
