#pragma once

#include "utils/json_min.hpp"
#include "web/http_ws_server.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace openstation {

class SoundCloudMusic {
public:
    explicit SoundCloudMusic(const std::atomic<bool>& shutdown);

    HttpResponse handle(const HttpRequest& request);
    HttpResponse voice_command(const json::Value& args);
    json::Value music_command(const std::string& action, const json::Value& args, const std::atomic<bool>* abort = nullptr);
    bool is_logged_in();

private:
    using Clock = std::chrono::steady_clock;

    HttpResponse get_status();
    HttpResponse post_auth(const json::Value& input);
    HttpResponse post_browse(const json::Value& input);
    HttpResponse post_like(const json::Value& input);
    HttpResponse get_resolve(const std::string& track_id);
    HttpResponse post_command(const json::Value& input);

    bool ensure_client_id(bool force_refresh = false);
    bool refresh_profile(std::string& err_out);
    int api_get(const std::string& url_or_path, json::Value& out, bool send_oauth = true,
                const std::string* override_oauth = nullptr);
    int api_method(const std::string& method, const std::string& url_or_path,
                   const std::string& body, json::Value& out, bool send_oauth = true,
                   const std::string* override_oauth = nullptr);
    void append_hydrated_tracks(const json::Value* arr, json::Value& items,
                                bool unwrap_track_field, bool default_liked = false);
    bool resolve_track_stream(const std::string& track_id, json::Value& out, int* http_status_out = nullptr);
    bool load_state();
    bool save_state() const;

    const std::atomic<bool>& shutdown_;
    mutable std::mutex refresh_mu_;
    mutable std::mutex mu_;
    std::string client_id_;
    Clock::time_point client_id_until_{};
    std::string oauth_token_;
    int64_t user_id_ = 0;
    std::string username_;
    std::string full_name_;
    std::string avatar_url_;
    std::string last_error_;
};

} // namespace openstation
