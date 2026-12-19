#pragma once

#include "hw/hardvol_curves.hpp"
#include "plugins/plugin_manager.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace openstation {

// "Плавная громкость": the bottom of the volume slider becomes very quiet and rises smoothly to
// the stock curve. The plugin only owns the settings; the daemon applies them through
// set_quiet_low_end() + compute_amp_curve() and re-applies the current volume via the host hook.
struct VolumeCurveHost {
    std::function<void(const QuietLowEnd&)> apply_curve;  // store + re-apply the current volume now
    std::function<int()> current_pct;                     // current volume percent (for runtime info)
};

struct VolumeCurvePreset {
    const char* id;
    const char* label;
    int floor_db;
    int blend_pct;
};

class VolumeCurvePlugin : public INativePlugin {
public:
    static constexpr const char* kId = "volume_curve";
    static constexpr int kDefaultFloorDb = -24;
    static constexpr int kDefaultBlendPct = 50;

    explicit VolumeCurvePlugin(VolumeCurveHost host = {});
    void set_host(VolumeCurveHost host);

    std::string id() const override { return kId; }
    bool default_enabled() const override { return false; }
    json::Value manifest_json() const override;

    bool on_init(const std::map<std::string, json::Value>& settings, bool enabled) override;
    bool on_set_enabled(bool enabled, std::string& out_error) override;
    bool on_settings_changed(std::map<std::string, json::Value>& io_settings,
                             std::string& out_error) override;
    json::Value on_action(const std::string& action_id,
                          const json::Value& args,
                          std::map<std::string, json::Value>& io_settings) override;
    json::Value on_tool(const std::string& tool_name,
                        const json::Value& args,
                        std::map<std::string, json::Value>& io_settings) override;
    json::Value get_runtime_json() const override;

    static const VolumeCurvePreset* find_preset(const std::string& id);
    // Settings map -> clamped curve (missing keys fall back to the defaults).
    static QuietLowEnd parse_settings(const std::map<std::string, json::Value>& settings, bool enabled);
    static std::map<std::string, json::Value> to_settings(const QuietLowEnd& q);

private:
    void push_locked();

    mutable std::mutex mu_;
    VolumeCurveHost host_;
    QuietLowEnd cfg_;
};

}  // namespace openstation
