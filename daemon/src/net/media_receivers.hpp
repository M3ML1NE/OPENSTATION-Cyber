#pragma once

#include "utils/json_min.hpp"
#include "web/http_ws_server.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace openstation {

struct MediaReceiverSpec {
    const char* id;
    const char* root;
    const char* control;
    const char* asset;
    size_t size;
    const char* sha256;
};

class MediaReceiverManager {
public:
    explicit MediaReceiverManager(const std::atomic<bool>& shutdown);
    ~MediaReceiverManager();

    json::Value get_all_status();
    HttpResponse handle_post(const HttpRequest& req, const std::function<void()>& on_spotify_started);
    void sync_dns_and_runtime();
    void join();

private:
    const MediaReceiverSpec* find_spec(const std::string& id) const;
    json::Value receiver_status_locked(const MediaReceiverSpec& receiver) const;
    const char* install_receiver(const MediaReceiverSpec& receiver) const;

    const std::atomic<bool>& shutdown_;
    std::mutex mu_;
    std::string installing_receiver_;
    std::string busy_receiver_;
    bool spotify_runtime_synced_ = false;
    std::map<std::string, std::string> errors_;
    std::thread job_;
};

} // namespace openstation
