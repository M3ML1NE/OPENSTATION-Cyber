#pragma once

// Host API v3 types shared by the plugin manager, the assistant and the two
// built-in plugins (live-personas, alerts). Kept in a small header so that the
// assistant can include the profile without pulling the whole plugin manager.

#include <functional>
#include <string>
#include <vector>

#include "net/http_client.hpp"
#include "utils/json_min.hpp"
#include "web/http_ws_server.hpp"

namespace openstation {

struct AssistantProfile {
    std::string id;
    std::string name;
    std::string voice_name;
    std::string system_prompt;
    double temperature = 0.8; // 0.3..1.4
    int follow_up_sec = 8;
    bool human_speech = true;
    bool affective_dialog = true;
    // Extra speech-recognition words (persona names, "смени персонажа", ...).
    std::vector<std::string> vocabulary;
};

struct PluginHost {
    // --- Assistant ---
    std::function<bool(const std::string& text, const std::string& mode)> announce; // alert|announcement|preview
    std::function<bool(const AssistantProfile& profile)> apply_assistant_profile;
    std::function<bool()> clear_assistant_profile;
    std::function<bool(const std::string& voice, const std::string& text)> preview_voice;
    std::function<bool(const std::string& greeting)> greet;
    std::function<json::Value()> assistant_state;

    // --- Sound / LED ---
    std::function<bool()> play_chime;
    std::function<bool(const std::string& kind, int duration_ms)> led_animation;
    std::function<bool(const std::string& kind)> led_indicator;
    // Persistent face on the screen (dialogs and the "face" mode); "" restores the stock face.
    std::function<bool(const std::string& style)> face_style;

    // --- Storage ---
    std::function<bool(const std::string& key, json::Value& out)> kv_get;
    std::function<bool(const std::string& key, const json::Value& value)> kv_set;

    // --- Network / location ---
    std::function<HttpClientResponse(const HttpClientRequest&)> http;
    std::function<json::Value()> location;

    // --- HTTP routes ---
    using HttpHandler = std::function<HttpResponse(const HttpRequest&)>;
    std::function<bool(const std::string& method, const std::string& path, HttpHandler)> register_http;

    // --- Events ---
    std::function<void(const std::string& event, const json::Value& payload)> emit_event;
    std::function<bool(const std::string& event, std::function<void(const json::Value&)>)> subscribe;

    std::function<std::string()> plugin_id;
};

namespace plugin_perm {
inline constexpr const char* kAssistantAnnounce = "assistant.announce";
inline constexpr const char* kAssistantProfile = "assistant.profile";
inline constexpr const char* kAssistantPreview = "assistant.preview";
inline constexpr const char* kLedAnimation = "led.animation";
inline constexpr const char* kLedIndicator = "led.indicator";
inline constexpr const char* kStorageKv = "storage.kv";
inline constexpr const char* kNetOutbound = "net.outbound";
inline constexpr const char* kNetLocal = "net.local";
inline constexpr const char* kHttpRoute = "http.route";
inline constexpr const char* kSystemShell = "system.shell";
} // namespace plugin_perm

} // namespace openstation
