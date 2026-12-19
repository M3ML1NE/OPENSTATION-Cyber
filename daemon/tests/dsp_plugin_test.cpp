#include "../src/plugins/dsp_plugin.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

std::string mkdtemp_dsp_dir() {
    std::string tmpl = "/data/local/tmp/dsp_plugin_test_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* res = ::mkdtemp(buf.data());
    if (!res) {
        tmpl = "/tmp/dsp_plugin_test_XXXXXX";
        buf.assign(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        res = ::mkdtemp(buf.data());
    }
    assert(res != nullptr);
    return std::string(res);
}

} // namespace

namespace openstation {
bool ensure_sntp_time(int, bool) { return false; }
} // namespace openstation

namespace {

constexpr char kIdentityHex[] = "0000000000000000000000000000000004000000";

class MockSy6045sBus final : public openstation::ISy6045sBus {
public:
    MockSy6045sBus() {
        for (int amp : {0x2a, 0x2b}) {
            regs[{amp, 0x03}] = "5e";
            regs[{amp, 0x06}] = "00";
            regs[{amp, 0x22}] = "10"; // idle standby (SPK OFF)
            for (int r = 0x38; r <= 0x40; ++r) {
                regs[{amp, r}] = kIdentityHex;
            }
        }
    }

    bool supported() const override { return hw_present; }

    bool probe(std::map<std::pair<int, int>, std::string>& out_regs) override {
        if (!hw_present || fail_probe) return false;
        out_regs = regs;
        return true;
    }

    bool write_updates(const std::vector<std::tuple<int, int, std::string>>& writes,
                       const std::map<std::pair<int, int>, std::string>& restore_ctrl,
                       std::string& out_error) override {
        if (fail_write) {
            out_error = "Simulated I2C write failure";
            return false;
        }
        ++write_calls;
        last_restore_ctrl = restore_ctrl;
        for (const auto& w : writes) {
            regs[{std::get<0>(w), std::get<1>(w)}] = std::get<2>(w);
        }
        for (const auto& kv : restore_ctrl) {
            regs[kv.first] = kv.second;
        }
        return true;
    }

    bool hw_present = true;
    bool fail_probe = false;
    bool fail_write = false;
    int write_calls = 0;
    std::map<std::pair<int, int>, std::string> regs;
    std::map<std::pair<int, int>, std::string> last_restore_ctrl;
};

} // namespace

int main() {
    using namespace openstation;

    // 1. IIR biquad Q4.26 synthesis & magnitude response accuracy
    {
        const double id_20 = DspPlugin::eval_biquad_db(kIdentityHex, 20.0);
        const double id_1k = DspPlugin::eval_biquad_db(kIdentityHex, 1000.0);
        assert(std::abs(id_20) < 0.001);
        assert(std::abs(id_1k) < 0.001);

        const std::string hp50 = DspPlugin::make_highpass_biquad(50.0, 0.7071);
        assert(hp50.size() == 40);
        assert(std::abs(DspPlugin::eval_biquad_db(hp50, 50.0) - (-3.01)) < 0.25);
        assert(DspPlugin::eval_biquad_db(hp50, 15.0) < -18.0);
        assert(std::abs(DspPlugin::eval_biquad_db(hp50, 500.0)) < 0.15);

        const std::string ls = DspPlugin::make_shelf_biquad(60.0, 0.85, 6.0, false);
        assert(std::abs(DspPlugin::eval_biquad_db(ls, 20.0) - 6.0) < 0.45);
        assert(std::abs(DspPlugin::eval_biquad_db(ls, 2000.0)) < 0.15);
    }

    // 2. Settings clamping (NaN / extremes) & presets
    {
        DspSettings s;
        s.preset = "invalid_name";
        s.pre_gain_db = std::numeric_limits<double>::quiet_NaN();
        s.subsonic_hz = 1000;
        s.sub_bass_db = 99.0;
        s.limiter_ceiling_db = 12.0;
        s.clamp();
        assert(s.preset == "studio");
        assert(s.pre_gain_db == 0.0);
        assert(s.subsonic_hz == 90);
        assert(s.sub_bass_db == 8.0);
        assert(s.limiter_ceiling_db == 0.0);

        DspSettings night;
        DspSettings::apply_preset_defaults("night", night);
        assert(night.preset == "night");
        assert(night.comp_amount_pct == 85);
        assert(night.subsonic_hz == 68);
        assert(night.limiter_ceiling_db == -3.0);

        const auto curve_off = DspPlugin::compute_response_curve(night, false);
        assert(curve_off.total_db.size() == 60);
        for (double v : curve_off.total_db) {
            assert(std::abs(v) < 0.001);
        }
    }

    // 3. Hardware SY6045S idle reg22=0x10 handling, standby restoration, toggle bypass, and Android payload sync
    {
        auto mock_bus = std::make_shared<MockSy6045sBus>();
        std::vector<json::Value> launcher_cmds;
        std::map<std::string, bool> mixer_state{
            {"Woofer EQ Switch", true},
            {"Tweeters EQ Switch", true},
            {"Woofer DRC Switch", true},
            {"Tweeters DRC Switch", true},
        };

        int mixer_set_calls = 0;
        bool playing = false, ti = false;
        DspHostCallbacks host;
        host.playback_active = [&]() { return playing; };
        host.use_ti = [&]() { return ti; };
        host.send_launcher_dsp = [&](const json::Value& cmd) -> bool {
            launcher_cmds.push_back(cmd);
            return true;
        };
        host.mixer_get_bool = [&](const char* k, bool& out) -> bool {
            auto it = mixer_state.find(k);
            if (it == mixer_state.end()) return false;
            out = it->second;
            return true;
        };
        host.mixer_set_bool = [&](const char* k, bool v) -> bool {
            ++mixer_set_calls;
            mixer_state[k] = v;
            return true;
        };

        auto dsp = std::make_shared<DspPlugin>(host, mock_bus);
        PluginManager pm;
        assert(pm.register_native_plugin(dsp));

        const std::string root = mkdtemp_dsp_dir();
        assert(pm.init(root, {}));

        // Idle standby reg22="10" MUST succeed (v1.6.38 bug fix) and preserve "10"
        assert(mock_bus->write_calls == 1);
        assert((mock_bus->regs[{0x2b, 0x22}] == "10"));
        assert((mock_bus->regs[{0x2a, 0x22}] == "10"));
        assert(!launcher_cmds.empty());
        assert(launcher_cmds.back()["cmd"].as_str() == "dsp");
        assert(launcher_cmds.back()["enabled"].as_bool(false));

        auto pjson = pm.get_plugin_json("dsp");
        assert(pjson["runtime"]["hwSupported"].as_bool(false));
        assert(pjson["runtime"]["hwVerified"].as_bool(false));
        assert(pjson["runtime"]["hwActive"].as_bool(false));
        assert(pjson["runtime"]["curve"]["totalDb"].arr_val.size() == 60);

        // Apply club preset via action -> persists preset defaults and updates HW + Android payload
        json::Value act_args = json::Value::make_obj();
        act_args["preset"] = json::Value::make_str("club");
        auto ares = pm.run_action("dsp", "set_preset", act_args);
        assert(ares["ok"].as_bool(false));
        assert(ares["preset"].as_str() == "club");
        assert(pm.get_plugin_json("dsp")["settings"]["preset"].as_str() == "club");
        assert(pm.get_plugin_json("dsp")["settings"]["subBassDb"].as_double(0.0) == 6.0);

        // Custom slider change automatically switches preset to "custom"
        std::string err;
        json::Value upd = json::Value::make_obj();
        upd["warmthDb"] = json::Value::make_num(2.5);
        assert(pm.update_settings("dsp", upd, err));
        assert(pm.get_plugin_json("dsp")["settings"]["preset"].as_str() == "custom");

        // Disable plugin -> bypasses Android DSP AND restores SY6045S identity registers cleanly
        assert(pm.set_enabled("dsp", false, err));
        assert(!launcher_cmds.back()["enabled"].as_bool(true));
        for (int r : {0x3a, 0x3b, 0x3c, 0x3d}) {
            assert((mock_bus->regs[{0x2b, r}] == kIdentityHex));
        }
        assert((mock_bus->regs[{0x2a, 0x38}] == kIdentityHex));
        assert((mock_bus->regs[{0x2a, 0x3c}] == kIdentityHex));
        assert(mixer_state["Woofer DRC Switch"]);
        assert(mixer_state["Tweeters DRC Switch"]);

        // Re-enable + HW write failure still keeps SW payload intact and reports error status safely
        assert(pm.set_enabled("dsp", true, err));
        mock_bus->fail_write = true;
        json::Value bass_upd = json::Value::make_obj();
        bass_upd["subBassDb"] = json::Value::make_num(5.0);
        assert(pm.update_settings("dsp", bass_upd, err));
        assert(pm.get_plugin_json("dsp")["runtime"]["hwVerified"].as_bool(true) == false);
        assert(!pm.get_plugin_json("dsp")["runtime"]["hwError"].as_str().empty());
        assert(launcher_cmds.back()["enabled"].as_bool(false));

        // Voice assistant tool sets night preset safely
        mock_bus->fail_write = false;
        json::Value tool_args = json::Value::make_obj();
        tool_args["preset"] = json::Value::make_str("night");
        auto tres = pm.execute_tool("plugin_dsp", tool_args);
        assert(tres["ok"].as_bool(false));
        assert(tres["preset"].as_str() == "night");
        assert(launcher_cmds.back()["mbcEnabled"].as_bool(false));
        assert(launcher_cmds.back()["limiter"]["thresholdDb"].as_double(0.0) == -3.0);

        // 4. Changing SW-only parameters must never rewrite mixer switches or I2C registers (no pops/clicks)
        const int mixer_before_sw = mixer_set_calls;
        const int i2c_before_sw = mock_bus->write_calls;
        json::Value sw_upd = json::Value::make_obj();
        sw_upd["presenceDb"] = json::Value::make_num(3.5);
        sw_upd["warmthDb"] = json::Value::make_num(1.5);
        sw_upd["preGainDb"] = json::Value::make_num(1.0);
        sw_upd["loudnessPct"] = json::Value::make_int(45);
        sw_upd["compAmountPct"] = json::Value::make_int(60);
        sw_upd["limiterCeilingDb"] = json::Value::make_num(-1.5);
        assert(pm.update_settings("dsp", sw_upd, err));
        assert(mixer_set_calls == mixer_before_sw);
        assert(mock_bus->write_calls == i2c_before_sw);

        // Changing trebleAirDb (HW tweeter shelf) still never touches ALSA mixer switches
        json::Value air_upd = json::Value::make_obj();
        air_upd["trebleAirDb"] = json::Value::make_num(1.5);
        assert(pm.update_settings("dsp", air_upd, err));
        assert(mixer_set_calls == mixer_before_sw);
        assert(mock_bus->write_calls == i2c_before_sw + 1);

        const int before_music = mock_bus->write_calls;
        playing = true;
        for (auto profile : {"music", "cinema", "speech"}) {
            act_args["preset"] = json::Value::make_str(profile);
            assert(pm.run_action("dsp", "set_preset", act_args)["ok"].as_bool());
            assert(launcher_cmds.back()["preset"].as_str() == profile);
            assert(pm.get_plugin_json("dsp")["runtime"]["pendingHw"].as_bool());
            dsp->flush_when_idle();
            assert(mock_bus->write_calls == before_music);
        }
        playing = false;
        dsp->flush_when_idle();
        dsp->flush_when_idle();
        assert(mock_bus->write_calls == before_music + 1);
        assert(!pm.get_plugin_json("dsp")["runtime"]["pendingHw"].as_bool());
        json::Value room = json::Value::make_obj();
        room["roomLowDb"] = json::Value::make_num(-20);
        room["roomMidDb"] = json::Value::make_num(12);
        room["normalizeMix"] = json::Value::make_bool(true);
        assert(pm.update_settings("dsp", room, err));
        assert(launcher_cmds.back()["normalizeMix"].as_bool());
        auto restored = pm.get_plugin_json("dsp")["settings"];
        assert(restored["roomLowDb"].as_double() == -3.);
        assert(restored["roomMidDb"].as_double() == 0.);
        assert(restored["preset"].as_str() == "speech");
        ti = true;
        const int mixer_before_ti = mixer_set_calls;
        act_args["preset"] = json::Value::make_str("music");
        assert(pm.run_action("dsp", "set_preset", act_args)["ok"].as_bool());
        assert(pm.get_plugin_json("dsp")["runtime"]["ti"].as_bool());
        assert(launcher_cmds.back()["enabled"].as_bool());
        assert(mock_bus->write_calls == before_music + 1 && mixer_set_calls == mixer_before_ti);
        assert(pm.get_plugin_json("dsp")["settings"]["roomLowDb"].as_double() == -3.);
    }

    std::printf("ALL_DSP_PLUGIN_TESTS_PASSED\n");
    return 0;
}
