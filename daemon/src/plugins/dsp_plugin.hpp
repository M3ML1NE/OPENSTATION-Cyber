#pragma once

#include "plugins/plugin_manager.hpp"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace openstation {

// Hardware abstraction for SY6045S dual amplifier I2C / sysfs register access.
class ISy6045sBus {
public:
    virtual ~ISy6045sBus() = default;
    virtual bool supported() const = 0;
    virtual bool probe(std::map<std::pair<int, int>, std::string>& out_regs) = 0;
    virtual bool write_updates(const std::vector<std::tuple<int, int, std::string>>& writes,
                               const std::map<std::pair<int, int>, std::string>& restore_ctrl,
                               std::string& out_error) = 0;
};

struct DspHostCallbacks {
    std::function<bool()> playback_active;
    std::function<bool()> use_ti;
    std::function<void(json::Value&)> describe_mix;
    std::function<bool(const json::Value& payload)> send_launcher_dsp;
    std::function<bool(const char* ctrl_name, bool& out_val)> mixer_get_bool;
    std::function<bool(const char* ctrl_name, bool val)> mixer_set_bool;
    std::function<void(bool woofer_eq, bool tweeters_eq, bool woofer_drc, bool tweeters_drc)> on_hw_switches_changed;
};

struct DspSettings {
    std::string preset = "studio"; // music, cinema, speech, studio, bass_punch, club, vocal_clarity, night, stock, custom
    double pre_gain_db = 0.0;      // -6.0 .. +6.0
    int subsonic_hz = 45;          // 25 .. 90
    double sub_bass_db = 0.0;      // -6.0 .. +8.0
    double warmth_db = 0.0;        // -6.0 .. +6.0
    double presence_db = 0.5;      // -6.0 .. +6.0
    double treble_air_db = 2.5;    // -6.0 .. +6.0
    bool auto_bass = true;
    bool normalize_mix = false;
    double room_low_db = 0.0;
    double room_mid_db = 0.0;
    int loudness_pct = 20;         // 0 .. 100
    int comp_amount_pct = 25;      // 0 .. 100
    double limiter_ceiling_db = -0.5; // -6.0 .. 0.0
    bool notch_120 = true;
    bool phase_apf = true;
    bool hw_dsp = true;
    bool hw_eq_switch = true;
    bool hw_limiter = true;

    void clamp();
    static bool is_valid_preset(const std::string& p);
    static void apply_preset_defaults(const std::string& preset, DspSettings& s);
    static DspSettings from_map(const std::map<std::string, json::Value>& m);
    std::map<std::string, json::Value> to_map() const;
    json::Value to_json() const;
};

struct DspResponseCurve {
    std::vector<double> freqs_hz;
    std::vector<double> hw_woofer_db;
    std::vector<double> hw_tweeter_db;
    std::vector<double> sw_db;
    std::vector<double> total_db;

    json::Value to_json() const;
};

class DspPlugin : public INativePlugin {
public:
    explicit DspPlugin(DspHostCallbacks host = {}, std::shared_ptr<ISy6045sBus> bus = nullptr);

    void set_host_callbacks(DspHostCallbacks host);

    std::string id() const override { return "dsp"; }
    bool default_enabled() const override { return true; }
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
    void sync_runtime() override;
    void flush_when_idle();

    // Pure math helpers exposed for deterministic testing.
    static std::string encode_biquad_q4_26(double b0, double b1, double b2,
                                           double a0, double a1, double a2);
    static std::string make_highpass_biquad(double hz, double q);
    static std::string make_shelf_biquad(double hz, double q, double gain_db, bool high_shelf);
    static std::string make_peaking_biquad(double hz, double q, double gain_db);
    static double eval_biquad_db(const std::string& hex20, double hz);
    static DspResponseCurve compute_response_curve(const DspSettings& s, bool enabled);
    static json::Value build_android_dsp_payload(const DspSettings& s, bool enabled);
    static std::vector<std::tuple<int, int, std::string>> build_sy6045s_registers(const DspSettings& s, bool enabled);

private:
    bool apply_all_locked(std::string& out_hw_status, std::string& out_error);
    void read_mixer_state_locked();
    DspSettings effective_settings_locked() const;
    bool ti_locked() const { return host_.use_ti && host_.use_ti(); }
    json::Value build_runtime_json_locked() const;

    mutable std::mutex mu_;
    DspHostCallbacks host_;
    std::shared_ptr<ISy6045sBus> bus_;
    bool enabled_ = true;
    DspSettings cfg_;
    DspSettings applied_hw_;
    bool applied_known_ = false;
    bool pending_hw_ = false;

    bool hw_supported_ = false;
    bool hw_verified_ = false;
    bool hw_active_ = false;
    bool launcher_synced_ = false;
    bool woofer_drc_actual_ = true;
    bool tweeters_drc_actual_ = true;
    bool woofer_eq_actual_ = true;
    bool tweeters_eq_actual_ = true;
    std::string hw_status_ = "init";
    std::string hw_error_;
};

} // namespace openstation
