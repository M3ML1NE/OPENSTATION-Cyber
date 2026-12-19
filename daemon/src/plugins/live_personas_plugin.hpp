#pragma once

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "plugins/live_personas_data.hpp"
#include "plugins/plugin_manager.hpp"

namespace openstation {

// Built-in native plugin: live Gemini personas (voice + character + LED face + memory).
class LivePersonasPlugin final : public INativePlugin {
public:
    std::string id() const override { return "live-personas"; }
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
    void load_custom_from(const json::Value& arr);
    void persist_custom();
    std::vector<personas::Persona> all_locked() const;
    const personas::Persona* find_active_locked() const;
    const personas::Persona* find_locked(const std::string& query) const;
    void build_profile_locked(const personas::Persona& p, AssistantProfile& out) const;
    json::Value apply_active(std::map<std::string, json::Value>& settings, bool greet, bool visuals);
    json::Value set_face(const std::string& style);
    json::Value select_persona(const std::string& query,
                               bool apply_visuals,
                               bool do_greet,
                               std::map<std::string, json::Value>& settings);
    std::string memory_text_locked() const;
    void on_transcript(const json::Value& payload);

    PluginHost host_;
    mutable std::mutex mu_;
    bool enabled_ = false;
    bool human_speech_ = true;
    bool affective_ = true;
    bool session_memory_ = true;
    bool keep_wake_ = true;
    int follow_up_ = 8;
    std::string active_id_ = "alice_live";
    std::vector<personas::Persona> custom_;
    std::deque<std::pair<int64_t, std::string>> memory_; // ts_ms, "user: ..." / "model: ..."
    bool memory_dirty_ = false;
    std::string face_override_;              // face chosen by voice/tool for the active persona          // memory changed since the profile was last applied
    int64_t last_memory_push_ms_ = 0;   // steady clock
};

} // namespace openstation
