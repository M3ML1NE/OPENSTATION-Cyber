#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "plugins/alerts_logic.hpp"
#include "plugins/plugin_manager.hpp"

namespace openstation {

// Built-in native plugin: 24/7 safety alerts (BPLA / rockets / wind / sea storm).
class AlertsPlugin final : public INativePlugin {
public:
    AlertsPlugin() = default;
    ~AlertsPlugin() override;

    std::string id() const override { return "alerts"; }
    bool default_enabled() const override { return false; }
    json::Value manifest_json() const override;

    void attach_host(PluginHost host) override { host_ = std::move(host); }
    bool on_init(const std::map<std::string, json::Value>& settings, bool enabled) override;
    bool on_set_enabled(bool enabled, std::string& out_error) override;
    bool on_settings_changed(std::map<std::string, json::Value>& io_settings, std::string& out_error) override;
    json::Value on_action(const std::string& action_id,
                          const json::Value& args,
                          std::map<std::string, json::Value>& io_settings) override;
    json::Value on_tool(const std::string& tool_name,
                        const json::Value& args,
                        std::map<std::string, json::Value>& io_settings) override;
    json::Value get_runtime_json() const override;
    void on_tick(int64_t now_ms) override;

private:
    void start_worker();
    void stop_worker();
    void worker_loop();
    void poll_once();
    bool fetch_json(const std::string& url, json::Value& out, std::string& status, size_t max_bytes = 1024 * 1024);
    // source: "radar" | "weather" | "marine" | "webhook" (who raised it, and so who may clear it).
    void apply_alarm(const std::string& kind, const std::string& place, const std::string& detail, bool force,
                     const std::string& source);
    void clear_alarm(bool announce, const std::string& reason);
    // Test buttons: chime, short animation and a spoken "this is a test", no alarm state.
    void run_test(const std::string& kind);
    json::Value alarm_json_locked() const;
    HttpResponse webhook(const HttpRequest& req);

    PluginHost host_;
    mutable std::mutex mu_;
    alerts::Settings s_;
    bool enabled_ = false;

    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<int64_t> last_poll_ms_{0};

    std::string active_kind_;
    std::string active_place_;
    std::string active_detail_;
    std::string acked_kind_;
    std::string active_source_;
    int clean_polls_ = 0;      // consecutive successful polls of active_source_ without the threat
    int64_t last_announce_s_ = 0;
    int64_t last_geocode_s_ = 0;

    std::string radar_status_ = "не опрошен";
    std::string weather_status_ = "не опрошен";
    std::string marine_status_ = "не опрошен";
    std::string last_event_;
    bool webhook_registered_ = false;
};

} // namespace openstation
