#include "plugins/dsp_plugin.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <thread>
#include <unistd.h>

#ifdef __linux__
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <sys/ioctl.h>
#endif

namespace openstation {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFs = 48000.0;
constexpr int kAmpTweeters = 0x2a;
constexpr int kAmpWoofer = 0x2b;
constexpr char kI2cDevPath[] = "/dev/i2c-2";
constexpr char kIdentityHex[] = "0000000000000000000000000000000004000000";
// Calibrated Yandex Station Max SY6045S compensation filters (from YAPANEL / stock acoustic measurements).
constexpr char kWooferNotch120Hex[] = "fc084d6307f7723203f9604df8088dce03fe5250";
constexpr char kTweetersPhaseApfHex[] = "fc301e9907ceb8ec04000000f831471403cfe167";
constexpr char kTweetersAir3dBHex[] = "ff4ac43000b31a5e01128c92fdb80d6e05378772";

std::string sysfs_settings_path(int amp) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "/sys/bus/i2c/drivers/sy6045s/2-%04x/settings", amp);
    return buf;
}

class LinuxSy6045sBus final : public ISy6045sBus {
public:
    bool supported() const override {
        return ::access(kI2cDevPath, R_OK | W_OK) == 0 &&
               ::access(sysfs_settings_path(kAmpTweeters).c_str(), W_OK) == 0 &&
               ::access(sysfs_settings_path(kAmpWoofer).c_str(), W_OK) == 0;
    }

    bool probe(std::map<std::pair<int, int>, std::string>& out_regs) override {
        out_regs.clear();
        if (!supported()) return false;
#ifdef __linux__
        int fd = ::open(kI2cDevPath, O_RDWR | O_CLOEXEC);
        if (fd < 0) return false;
        bool ok = read_snapshot_fd(fd, out_regs);
        ::close(fd);
        return ok;
#else
        return false;
#endif
    }

    bool write_updates(const std::vector<std::tuple<int, int, std::string>>& writes,
                       const std::map<std::pair<int, int>, std::string>& restore_ctrl,
                       std::string& out_error) override {
        out_error.clear();
        if (!supported()) {
            out_error = "SY6045S amplifiers unavailable on this board";
            return false;
        }
#ifdef __linux__
        int fd = ::open(kI2cDevPath, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            out_error = "Cannot open /dev/i2c-2";
            return false;
        }

        if (writes.empty()) {
            ::close(fd);
            return true;
        }
        bool need_tw = false;
        bool need_wo = false;
        for (const auto& w : writes) {
            if (std::get<0>(w) == kAmpTweeters) need_tw = true;
            else if (std::get<0>(w) == kAmpWoofer) need_wo = true;
        }

        // Mute only the amplifier(s) being updated: let SY6045S soft-mute (0x06=08) ramp down
        // before powering down / unlocking EQ RAM (0x22=30, 0x03=5f), then settle before unmuting.
        auto sysfs_cmd = [](int amp, int reg, const std::string& hex) -> bool {
            FILE* f = std::fopen(sysfs_settings_path(amp).c_str(), "w");
            if (!f) return false;
            std::fprintf(f, "w %02X %02X", amp * 2, reg);
            for (size_t i = 0; i + 1 < hex.size(); i += 2) {
                std::fprintf(f, " %.2s", hex.c_str() + i);
            }
            std::fputc('\n', f);
            return std::fclose(f) == 0;
        };

        auto amp_active = [&](int amp) {
            return (amp == kAmpTweeters && need_tw) || (amp == kAmpWoofer && need_wo);
        };
        bool ok = true;
        for (int amp : {kAmpTweeters, kAmpWoofer}) {
            if (!amp_active(amp)) continue;
            if (!sysfs_cmd(amp, 0x06, "08")) {
                ok = false;
                break;
            }
        }
        if (ok) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            for (int amp : {kAmpTweeters, kAmpWoofer}) {
                if (!amp_active(amp)) continue;
                if (!sysfs_cmd(amp, 0x22, "30") || !sysfs_cmd(amp, 0x03, "5f")) {
                    ok = false;
                    break;
                }
            }
        }
        if (ok) {
            for (const auto& w : writes) {
                if (!sysfs_cmd(std::get<0>(w), std::get<1>(w), std::get<2>(w))) {
                    ok = false;
                    break;
                }
            }
        }
        auto restore_reg = [&](int amp, int reg) {
            auto it = restore_ctrl.find({amp, reg});
            return (it != restore_ctrl.end() && it->second.size() == 2)
                       ? it->second
                       : (reg == 0x03 ? "5e" : "00");
        };
        for (int amp : {kAmpTweeters, kAmpWoofer}) {
            if (!amp_active(amp)) continue;
            for (int reg : {0x03, 0x22}) {
                if (!sysfs_cmd(amp, reg, restore_reg(amp, reg))) ok = false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
        for (int amp : {kAmpTweeters, kAmpWoofer}) {
            if (!amp_active(amp)) continue;
            if (!sysfs_cmd(amp, 0x06, restore_reg(amp, 0x06))) ok = false;
        }

        std::map<std::pair<int, int>, std::string> after;
        const bool snap_ok = read_snapshot_fd(fd, after);
        ::close(fd);

        if (!ok || !snap_ok) {
            out_error = "I2C/sysfs write error on SY6045S";
            return false;
        }
        for (const auto& w : writes) {
            auto it = after.find({std::get<0>(w), std::get<1>(w)});
            if (it == after.end() || it->second != std::get<2>(w)) {
                out_error = "SY6045S register readback mismatch";
                return false;
            }
        }
        return true;
#else
        (void)writes;
        (void)restore_ctrl;
        out_error = "I2C supported only on Linux";
        return false;
#endif
    }

private:
#ifdef __linux__
    static std::string read_reg_fd(int fd, int amp, int reg, size_t len) {
        uint8_t idx = static_cast<uint8_t>(reg);
        uint8_t data[24]{};
        if (len > sizeof(data)) return {};
        struct i2c_msg msgs[2]{
            {static_cast<uint16_t>(amp), 0, 1, &idx},
            {static_cast<uint16_t>(amp), I2C_M_RD, static_cast<uint16_t>(len), data},
        };
        struct i2c_rdwr_ioctl_data op{msgs, 2};
        if (::ioctl(fd, I2C_RDWR, &op) != 2) return {};
        std::string hex;
        hex.reserve(len * 2);
        for (size_t i = 0; i < len; ++i) {
            char b[3];
            std::snprintf(b, sizeof(b), "%02x", data[i]);
            hex += b;
        }
        return hex;
    }

    static bool read_snapshot_fd(int fd, std::map<std::pair<int, int>, std::string>& out) {
        out.clear();
        for (int amp : {kAmpTweeters, kAmpWoofer}) {
            for (int reg : {0x03, 0x06, 0x22}) {
                std::string v = read_reg_fd(fd, amp, reg, 1);
                if (v.size() != 2) return false;
                out[{amp, reg}] = std::move(v);
            }
            for (int reg = 0x38; reg <= 0x40; ++reg) {
                std::string v = read_reg_fd(fd, amp, reg, 20);
                if (v.size() != 40) return false;
                out[{amp, reg}] = std::move(v);
            }
        }
        return true;
    }
#endif
};

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

double biquad_response_db(double b0, double b1, double b2,
                          double a0, double a1, double a2,
                          double hz) {
    if (std::abs(a0) < 1e-12) return 0.0;
    const double w = 2.0 * kPi * hz / kFs;
    const double cw = std::cos(w);
    const double sw = std::sin(w);
    const double c2w = std::cos(2.0 * w);
    const double s2w = std::sin(2.0 * w);

    const double nb0 = b0 / a0, nb1 = b1 / a0, nb2 = b2 / a0;
    const double na1 = a1 / a0, na2 = a2 / a0;

    const double num_r = nb0 + nb1 * cw + nb2 * c2w;
    const double num_i = -(nb1 * sw + nb2 * s2w);
    const double den_r = 1.0 + na1 * cw + na2 * c2w;
    const double den_i = -(na1 * sw + na2 * s2w);

    const double num_mag2 = num_r * num_r + num_i * num_i;
    const double den_mag2 = std::max(1e-12, den_r * den_r + den_i * den_i);
    const double mag = std::sqrt(std::max(1e-12, num_mag2 / den_mag2));
    return 20.0 * std::log10(std::max(mag, 1e-4));
}

double peaking_response_db(double fc, double q, double gain_db, double hz) {
    if (std::abs(gain_db) < 0.02) return 0.0;
    const double w = 2.0 * kPi * fc / kFs;
    const double a = std::pow(10.0, gain_db / 40.0);
    const double alpha = std::sin(w) / (2.0 * std::max(0.25, q));
    const double c = std::cos(w);
    return biquad_response_db(1.0 + alpha * a, -2.0 * c, 1.0 - alpha * a,
                              1.0 + alpha / a, -2.0 * c, 1.0 - alpha / a, hz);
}

std::array<double, 6> compute_post_eq_gains(const DspSettings& s, bool enabled) {
    if (!enabled || s.preset == "stock") {
        return {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    }
    const double loud = std::clamp(s.loudness_pct, 0, 100) / 100.0;
    // When hardware SY6045S is active and enabled, subBass/trebleAir are partly rendered on the amp chips;
    // Android PostEq contributes residual loudness contour, warmth (110/320 Hz), presence (1.8 kHz),
    // and mirrors bass/treble gently when hw_dsp is off so DSP stays audible even over headphones/HDMI.
    const double sw_bass_share = s.hw_dsp ? 0.35 : 0.90;
    const double sw_air_share = s.hw_dsp ? 0.30 : 0.85;
    const double subsonic_trim = (s.subsonic_hz > 52)
                                     ? -std::clamp((s.subsonic_hz - 52) * 0.14, 0.0, 5.5)
                                     : 0.0;

    const double g40 = std::clamp(s.sub_bass_db * sw_bass_share + loud * 2.8 + subsonic_trim, -12.0, 12.0);
    const double g110 = std::clamp(s.sub_bass_db * 0.25 + s.warmth_db * 0.85 + loud * 1.6 + s.room_low_db, -12.0, 12.0);
    const double g320 = std::clamp(s.warmth_db * 0.65 - loud * 0.6 + s.room_mid_db, -12.0, 12.0);
    const double g1800 = std::clamp(s.presence_db * 0.95, -12.0, 12.0);
    const double g6500 = std::clamp(s.presence_db * 0.45 + s.treble_air_db * (sw_air_share * 0.55) + loud * 1.4, -12.0, 12.0);
    const double g13500 = std::clamp(s.treble_air_db * sw_air_share + loud * 2.4, -12.0, 12.0);
    return {g40, g110, g320, g1800, g6500, g13500};
}

} // namespace

void DspSettings::clamp() {
    if (!is_valid_preset(preset)) preset = "studio";
    if (!std::isfinite(pre_gain_db)) pre_gain_db = 0.0;
    if (!std::isfinite(sub_bass_db)) sub_bass_db = 0.0;
    if (!std::isfinite(warmth_db)) warmth_db = 0.0;
    if (!std::isfinite(presence_db)) presence_db = 0.5;
    if (!std::isfinite(treble_air_db)) treble_air_db = 2.5;
    if (!std::isfinite(limiter_ceiling_db)) limiter_ceiling_db = -0.5;

    pre_gain_db = std::clamp(pre_gain_db, -6.0, 6.0);
    subsonic_hz = std::clamp(subsonic_hz, 25, 90);
    sub_bass_db = std::clamp(sub_bass_db, -6.0, 8.0);
    warmth_db = std::clamp(warmth_db, -6.0, 6.0);
    presence_db = std::clamp(presence_db, -6.0, 6.0);
    treble_air_db = std::clamp(treble_air_db, -6.0, 6.0);
    room_low_db = std::isfinite(room_low_db) ? std::clamp(room_low_db, -3.0, 0.0) : 0.0;
    room_mid_db = std::isfinite(room_mid_db) ? std::clamp(room_mid_db, -3.0, 0.0) : 0.0;
    loudness_pct = std::clamp(loudness_pct, 0, 100);
    comp_amount_pct = std::clamp(comp_amount_pct, 0, 100);
    limiter_ceiling_db = std::clamp(limiter_ceiling_db, -6.0, 0.0);
}

bool DspSettings::is_valid_preset(const std::string& p) {
    return p == "music" || p == "cinema" || p == "speech" ||
           p == "studio" || p == "bass_punch" || p == "club" ||
           p == "vocal_clarity" || p == "night" || p == "stock" || p == "custom";
}

void DspSettings::apply_preset_defaults(const std::string& preset_name, DspSettings& s) {
    const bool keep_eq_sw = s.hw_eq_switch;
    const bool keep_lim = s.hw_limiter;
    if (preset_name == "custom") {
        s.preset = preset_name;
    } else if (preset_name == "music" || preset_name == "cinema" || preset_name == "speech") {
        // Preserve room correction and user switches across listening modes.
        const bool speech = preset_name == "speech";
        const bool cinema = preset_name == "cinema";
        s.preset = preset_name;
        s.pre_gain_db = speech ? -1.0 : -2.0;
        s.subsonic_hz = speech ? 65 : 45;
        s.sub_bass_db = speech ? -3.0 : cinema ? 2.5 : 1.0;
        s.warmth_db = speech ? -1.5 : cinema ? -0.5 : 0.5;
        s.presence_db = speech ? 3.0 : cinema ? 2.0 : 0.5;
        s.treble_air_db = speech ? 0.0 : cinema ? 1.0 : 1.5;
        s.loudness_pct = speech ? 0 : 15;
        s.comp_amount_pct = speech ? 60 : cinema ? 42 : 18;
        s.limiter_ceiling_db = -1.0;
        s.notch_120 = true;
        s.phase_apf = true;
        s.hw_dsp = true;
    } else if (preset_name == "bass_punch") {
        s.preset = "bass_punch";
        s.pre_gain_db = -1.0;
        s.subsonic_hz = 40;
        s.sub_bass_db = 3.5;
        s.warmth_db = 1.0;
        s.presence_db = 0.5;
        s.treble_air_db = 2.0;
        s.loudness_pct = 40;
        s.comp_amount_pct = 45;
        s.limiter_ceiling_db = -1.0;
        s.notch_120 = true;
        s.phase_apf = true;
        s.hw_dsp = true;
    } else if (preset_name == "club") {
        s.preset = "club";
        s.pre_gain_db = -1.5;
        s.subsonic_hz = 38;
        s.sub_bass_db = 6.0;
        s.warmth_db = 1.5;
        s.presence_db = 1.5;
        s.treble_air_db = 3.0;
        s.loudness_pct = 70;
        s.comp_amount_pct = 65;
        s.limiter_ceiling_db = -1.5;
        s.notch_120 = true;
        s.phase_apf = true;
        s.hw_dsp = true;
    } else if (preset_name == "vocal_clarity") {
        s.preset = "vocal_clarity";
        s.pre_gain_db = 0.0;
        s.subsonic_hz = 55;
        s.sub_bass_db = -1.0;
        s.warmth_db = -1.0;
        s.presence_db = 3.5;
        s.treble_air_db = 1.5;
        s.loudness_pct = 10;
        s.comp_amount_pct = 50;
        s.limiter_ceiling_db = -0.5;
        s.notch_120 = true;
        s.phase_apf = true;
        s.hw_dsp = true;
    } else if (preset_name == "night") {
        s.preset = "night";
        s.pre_gain_db = 1.0;
        s.subsonic_hz = 68;
        s.sub_bass_db = -2.0;
        s.warmth_db = 0.0;
        s.presence_db = 1.5;
        s.treble_air_db = -2.0;
        s.loudness_pct = 15;
        s.comp_amount_pct = 85;
        s.limiter_ceiling_db = -3.0;
        s.notch_120 = true;
        s.phase_apf = true;
        s.hw_dsp = true;
    } else if (preset_name == "stock") {
        s.preset = "stock";
        s.pre_gain_db = 0.0;
        s.subsonic_hz = 45;
        s.sub_bass_db = 0.0;
        s.warmth_db = 0.0;
        s.presence_db = 0.0;
        s.treble_air_db = 0.0;
        s.loudness_pct = 0;
        s.comp_amount_pct = 0;
        s.limiter_ceiling_db = -0.2;
        s.notch_120 = false;
        s.phase_apf = false;
        s.hw_dsp = false;
    } else {
        s.preset = "studio";
        s.pre_gain_db = 0.0;
        s.subsonic_hz = 45;
        s.sub_bass_db = 0.0;
        s.warmth_db = 0.0;
        s.presence_db = 0.5;
        s.treble_air_db = 2.5;
        s.loudness_pct = 20;
        s.comp_amount_pct = 25;
        s.limiter_ceiling_db = -0.5;
        s.notch_120 = true;
        s.phase_apf = true;
        s.hw_dsp = true;
    }
    s.hw_eq_switch = keep_eq_sw;
    s.hw_limiter = keep_lim;
    s.clamp();
}

DspSettings DspSettings::from_map(const std::map<std::string, json::Value>& m) {
    DspSettings s;
    auto get_num = [&](const char* k, double& dst) {
        auto it = m.find(k);
        if (it != m.end() && it->second.is_num()) dst = it->second.as_double(dst);
    };
    auto get_int = [&](const char* k, int& dst) {
        auto it = m.find(k);
        if (it != m.end() && it->second.is_num()) dst = it->second.as_int(dst);
    };
    auto get_bool = [&](const char* k, bool& dst) {
        auto it = m.find(k);
        if (it != m.end() && it->second.is_bool()) dst = it->second.as_bool(dst);
    };
    if (auto it = m.find("preset"); it != m.end() && it->second.is_str()) {
        std::string p = lower_ascii(it->second.as_str());
        if (is_valid_preset(p)) s.preset = p;
    }
    get_num("preGainDb", s.pre_gain_db);
    get_int("subsonicHz", s.subsonic_hz);
    get_num("subBassDb", s.sub_bass_db);
    get_num("warmthDb", s.warmth_db);
    get_num("presenceDb", s.presence_db);
    get_num("trebleAirDb", s.treble_air_db);
    get_bool("autoBass", s.auto_bass);
    get_bool("normalizeMix", s.normalize_mix);
    get_num("roomLowDb", s.room_low_db);
    get_num("roomMidDb", s.room_mid_db);
    get_int("loudnessPct", s.loudness_pct);
    get_int("compAmountPct", s.comp_amount_pct);
    get_num("limiterCeilingDb", s.limiter_ceiling_db);
    get_bool("notch120", s.notch_120);
    get_bool("phaseApf", s.phase_apf);
    get_bool("hwDsp", s.hw_dsp);
    get_bool("hwEqSwitch", s.hw_eq_switch);
    get_bool("hwLimiter", s.hw_limiter);
    s.clamp();
    return s;
}

std::map<std::string, json::Value> DspSettings::to_map() const {
    using json::Value;
    return {
        {"preset", Value::make_str(preset)},
        {"preGainDb", Value::make_num(pre_gain_db)},
        {"subsonicHz", Value::make_int(subsonic_hz)},
        {"subBassDb", Value::make_num(sub_bass_db)},
        {"warmthDb", Value::make_num(warmth_db)},
        {"presenceDb", Value::make_num(presence_db)},
        {"trebleAirDb", Value::make_num(treble_air_db)},
        {"autoBass", Value::make_bool(auto_bass)},
        {"normalizeMix", Value::make_bool(normalize_mix)},
        {"roomLowDb", Value::make_num(room_low_db)},
        {"roomMidDb", Value::make_num(room_mid_db)},
        {"loudnessPct", Value::make_int(loudness_pct)},
        {"compAmountPct", Value::make_int(comp_amount_pct)},
        {"limiterCeilingDb", Value::make_num(limiter_ceiling_db)},
        {"notch120", Value::make_bool(notch_120)},
        {"phaseApf", Value::make_bool(phase_apf)},
        {"hwDsp", Value::make_bool(hw_dsp)},
        {"hwEqSwitch", Value::make_bool(hw_eq_switch)},
        {"hwLimiter", Value::make_bool(hw_limiter)},
    };
}

json::Value DspSettings::to_json() const {
    json::Value o = json::Value::make_obj();
    for (const auto& kv : to_map()) o[kv.first] = kv.second;
    return o;
}

json::Value DspResponseCurve::to_json() const {
    using json::Value;
    auto arr = [](const std::vector<double>& v) {
        Value a = Value::make_arr();
        for (double x : v) a.push(Value::make_num(std::round(x * 100.0) / 100.0));
        return a;
    };
    Value o = Value::make_obj();
    o["freqsHz"] = arr(freqs_hz);
    o["hwWooferDb"] = arr(hw_woofer_db);
    o["hwTweeterDb"] = arr(hw_tweeter_db);
    o["swDb"] = arr(sw_db);
    o["totalDb"] = arr(total_db);
    return o;
}

DspPlugin::DspPlugin(DspHostCallbacks host, std::shared_ptr<ISy6045sBus> bus)
    : host_(std::move(host)),
      bus_(bus ? std::move(bus) : std::make_shared<LinuxSy6045sBus>()) {}

void DspPlugin::set_host_callbacks(DspHostCallbacks host) {
    std::lock_guard<std::mutex> lk(mu_);
    host_ = std::move(host);
}

json::Value DspPlugin::manifest_json() const {
    using json::Value;
    Value m = Value::make_obj();
    m["schemaVersion"] = Value::make_int(2);
    m["id"] = Value::make_str("dsp");
    m["name"] = Value::make_str("DSP Audio Studio");
    m["version"] = Value::make_str("2.0.0");
    m["author"] = Value::make_str("OpenStation");
    m["category"] = Value::make_str("Аудио");
    m["icon"] = Value::make_str("/sprites/dsp.svg");
    m["uiMode"] = Value::make_str("dsp");
    m["builtin"] = Value::make_bool(true);
    m["description"] = Value::make_str(
        "Многоступенчатый аудиопроцессор: глобальный DynamicsProcessing (3-полосный компрессор, "
        "тонкомпенсация, пост-EQ, брикволл-лимитер) + аппаратный IIR-тракт SY6045S (сабсоник, 120 Гц режекция, фаза, воздух ВЧ).");
    m["assistantHint"] = Value::make_str(
        "Когда пользователь просит настроить DSP, компрессор, ночной/клубный/студийный профиль, "
        "сабсоник-фильтр, бас или лимитер динамиков — вызывай plugin_dsp.");

    // Declarative schema (used for validation & fallback renderers).
    Value ss = Value::make_arr();
    auto add_field = [&](const char* k, const char* lbl, const char* type, Value def) {
        Value f = Value::make_obj();
        f["key"] = Value::make_str(k);
        f["label"] = Value::make_str(lbl);
        f["type"] = Value::make_str(type);
        f["default"] = std::move(def);
        ss.push(std::move(f));
    };
    {
        Value f = Value::make_obj();
        f["key"] = Value::make_str("preset");
        f["label"] = Value::make_str("Профиль DSP");
        f["type"] = Value::make_str("select");
        f["default"] = Value::make_str("studio");
        Value opts = Value::make_arr();
        for (const char* p : {"music", "cinema", "speech", "studio", "bass_punch", "club", "vocal_clarity", "night", "stock", "custom"}) {
            opts.push(Value::make_str(p));
        }
        f["options"] = std::move(opts);
        ss.push(std::move(f));
    }
    add_field("preGainDb", "Входной уровень (дБ)", "number", Value::make_num(0.0));
    add_field("subsonicHz", "Сабсоник ФВЧ (Гц)", "number", Value::make_int(45));
    add_field("subBassDb", "Глубина баса (дБ)", "number", Value::make_num(0.0));
    add_field("warmthDb", "Теплота 110-320 Гц (дБ)", "number", Value::make_num(0.0));
    add_field("presenceDb", "Разборчивость 1.8 кГц (дБ)", "number", Value::make_num(0.5));
    add_field("trebleAirDb", "Воздух ВЧ 13.5 кГц (дБ)", "number", Value::make_num(2.5));
    add_field("autoBass", "Бас на малой громкости", "bool", Value::make_bool(true));
    add_field("normalizeMix", "Выравнивание громкости приложений", "bool", Value::make_bool(false));
    add_field("roomLowDb", "Коррекция до 110 Гц", "number", Value::make_num(0));
    add_field("roomMidDb", "Коррекция до 320 Гц", "number", Value::make_num(0));
    add_field("loudnessPct", "Тонкомпенсация (%)", "number", Value::make_int(20));
    add_field("compAmountPct", "Компрессор (%)", "number", Value::make_int(25));
    add_field("limiterCeilingDb", "Порог лимитера (дБ)", "number", Value::make_num(-0.5));
    add_field("notch120", "Режекция 120 Гц", "bool", Value::make_bool(true));
    add_field("phaseApf", "Фазовая коррекция 260 Гц", "bool", Value::make_bool(true));
    add_field("hwDsp", "Аппаратный SY6045S Biquad DSP", "bool", Value::make_bool(true));
    add_field("hwEqSwitch", "Аппаратный EQ усилителей", "bool", Value::make_bool(true));
    add_field("hwLimiter", "Защитный лимитер DRC", "bool", Value::make_bool(true));
    m["settingsSchema"] = std::move(ss);

    Value actions = Value::make_arr();
    auto add_act = [&](const char* id, const char* lbl) {
        Value a = Value::make_obj();
        a["id"] = Value::make_str(id);
        a["label"] = Value::make_str(lbl);
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        a["runner"] = std::move(r);
        actions.push(std::move(a));
    };
    add_act("set_preset", "Применить профиль DSP");
    add_act("reset_studio", "Сбросить в Studio Hi-Fi");
    add_act("verify_hw", "Проверить регистры SY6045S");
    m["actions"] = std::move(actions);

    Value tools = Value::make_arr();
    {
        Value t = Value::make_obj();
        t["name"] = Value::make_str("plugin_dsp");
        t["description"] = Value::make_str(
            "Управление встроенным DSP-процессором звука (профили music/cinema/speech/studio/bass_punch/club/vocal_clarity/night/stock, "
            "бас, воздух ВЧ, компрессор, сабсоник и аппаратный SY6045S).");
        Value params = Value::make_obj();
        params["preset"] = Value::make_obj();
        params["preset"]["type"] = Value::make_str("STRING");
        params["preset"]["description"] = Value::make_str("music, cinema, speech, studio, bass_punch, club, vocal_clarity, night, stock или custom");
        params["sub_bass_db"] = Value::make_obj();
        params["sub_bass_db"]["type"] = Value::make_str("NUMBER");
        params["sub_bass_db"]["description"] = Value::make_str("Бас в дБ (-6..+8)");
        params["treble_air_db"] = Value::make_obj();
        params["treble_air_db"]["type"] = Value::make_str("NUMBER");
        params["treble_air_db"]["description"] = Value::make_str("Воздух ВЧ в дБ (-6..+6)");
        params["comp_amount_pct"] = Value::make_obj();
        params["comp_amount_pct"]["type"] = Value::make_str("INTEGER");
        params["comp_amount_pct"]["description"] = Value::make_str("Уровень многополосной компрессии 0..100%");
        params["loudness_pct"] = Value::make_obj();
        params["loudness_pct"]["type"] = Value::make_str("INTEGER");
        params["loudness_pct"]["description"] = Value::make_str("Тонкомпенсация 0..100%");
        params["hw_dsp"] = Value::make_obj();
        params["hw_dsp"]["type"] = Value::make_str("BOOLEAN");
        params["hw_dsp"]["description"] = Value::make_str("Включить/выключить аппаратный DSP усилителей SY6045S");
        t["parameters"] = std::move(params);
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        t["runner"] = std::move(r);
        tools.push(std::move(t));
    }
    m["tools"] = std::move(tools);
    return m;
}

std::string DspPlugin::encode_biquad_q4_26(double b0, double b1, double b2,
                                           double a0, double a1, double a2) {
    if (std::abs(a0) < 1e-12) return kIdentityHex;
    const double vals[5] = {-a2 / a0, -a1 / a0, b2 / a0, b1 / a0, b0 / a0};
    std::string out;
    out.reserve(40);
    for (double v : vals) {
        const double clamped = std::clamp(v, -7.9999, 7.9999);
        const int32_t fixed_s = static_cast<int32_t>(std::llround(clamped * static_cast<double>(1 << 26)));
        const uint32_t word = static_cast<uint32_t>(fixed_s);
        char hex[9];
        std::snprintf(hex, sizeof(hex), "%08x", word);
        out += hex;
    }
    return out;
}

std::string DspPlugin::make_highpass_biquad(double hz, double q) {
    const double f = std::clamp(hz, 20.0, 2000.0);
    const double w = 2.0 * kPi * f / kFs;
    const double a = std::sin(w) / (2.0 * std::max(0.2, q));
    const double c = std::cos(w);
    return encode_biquad_q4_26((1.0 + c) / 2.0, -(1.0 + c), (1.0 + c) / 2.0,
                               1.0 + a, -2.0 * c, 1.0 - a);
}

std::string DspPlugin::make_shelf_biquad(double hz, double q, double gain_db, bool high_shelf) {
    const double f = std::clamp(hz, 20.0, 20000.0);
    const double w = 2.0 * kPi * f / kFs;
    const double A = std::pow(10.0, std::clamp(gain_db, -18.0, 18.0) / 40.0);
    const double c = std::cos(w);
    const double b = std::sqrt(A) * std::sin(w) / std::max(0.2, q);
    const double p = A + 1.0;
    const double m = A - 1.0;
    if (high_shelf) {
        return encode_biquad_q4_26(
            A * (p + m * c + b), -2.0 * A * (m + p * c), A * (p + m * c - b),
            p - m * c + b, 2.0 * (m - p * c), p - m * c - b);
    }
    return encode_biquad_q4_26(
        A * (p - m * c + b), 2.0 * A * (m - p * c), A * (p - m * c - b),
        p + m * c + b, -2.0 * (m + p * c), p + m * c - b);
}

std::string DspPlugin::make_peaking_biquad(double hz, double q, double gain_db) {
    const double f = std::clamp(hz, 20.0, 20000.0);
    const double w = 2.0 * kPi * f / kFs;
    const double A = std::pow(10.0, std::clamp(gain_db, -18.0, 18.0) / 40.0);
    const double alpha = std::sin(w) / (2.0 * std::max(0.25, q));
    const double c = std::cos(w);
    return encode_biquad_q4_26(1.0 + alpha * A, -2.0 * c, 1.0 - alpha * A,
                               1.0 + alpha / A, -2.0 * c, 1.0 - alpha / A);
}

double DspPlugin::eval_biquad_db(const std::string& hex20, double hz) {
    if (hex20.size() != 40) return 0.0;
    std::array<double, 5> c{};
    for (size_t i = 0; i < 5; ++i) {
        const unsigned long w = std::strtoul(hex20.substr(i * 8, 8).c_str(), nullptr, 16);
        const int32_t signed_w = static_cast<int32_t>(static_cast<uint32_t>(w));
        c[i] = static_cast<double>(signed_w) / static_cast<double>(1 << 26);
    }
    // Coefficient slot order is {-a2, -a1, b2, b1, b0} with a0 = 1.
    return biquad_response_db(c[4], c[3], c[2], 1.0, -c[1], -c[0], hz);
}

std::vector<std::tuple<int, int, std::string>> DspPlugin::build_sy6045s_registers(const DspSettings& s,
                                                                                  bool enabled) {
    std::vector<std::tuple<int, int, std::string>> writes;
    const bool active = enabled && s.hw_dsp && s.preset != "stock";
    if (!active) {
        writes.emplace_back(kAmpWoofer, 0x3a, kIdentityHex);
        writes.emplace_back(kAmpWoofer, 0x3b, kIdentityHex);
        writes.emplace_back(kAmpWoofer, 0x3c, kIdentityHex);
        writes.emplace_back(kAmpWoofer, 0x3d, kIdentityHex);
        writes.emplace_back(kAmpTweeters, 0x38, kIdentityHex);
        writes.emplace_back(kAmpTweeters, 0x3c, kIdentityHex);
        return writes;
    }

    writes.emplace_back(kAmpWoofer, 0x3a, s.notch_120 ? kWooferNotch120Hex : kIdentityHex);
    const bool subsonic_active = (s.subsonic_hz > 25);
    writes.emplace_back(kAmpWoofer, 0x3b, subsonic_active ? make_highpass_biquad(s.subsonic_hz, 0.5412) : kIdentityHex);
    writes.emplace_back(kAmpWoofer, 0x3c, subsonic_active ? make_highpass_biquad(s.subsonic_hz, 1.3065) : kIdentityHex);
    const double hw_bass = std::clamp(s.sub_bass_db * 0.75, -6.0, 6.5);
    writes.emplace_back(kAmpWoofer, 0x3d, std::abs(hw_bass) > 0.1 ? make_shelf_biquad(60.0, 0.85, hw_bass, false) : kIdentityHex);

    writes.emplace_back(kAmpTweeters, 0x38, s.phase_apf ? kTweetersPhaseApfHex : kIdentityHex);
    const double hw_air = std::clamp(s.treble_air_db * 0.80, -6.0, 6.0);
    std::string air_hex = kIdentityHex;
    if (std::abs(hw_air) > 0.1) {
        air_hex = (std::abs(hw_air - 2.0) < 0.12 && std::abs(s.treble_air_db - 2.5) < 0.12 && s.preset == "studio")
                      ? kTweetersAir3dBHex
                      : make_shelf_biquad(13500.0, 0.70, hw_air, true);
    }
    writes.emplace_back(kAmpTweeters, 0x3c, air_hex);
    return writes;
}

DspResponseCurve DspPlugin::compute_response_curve(const DspSettings& s, bool enabled) {
    DspResponseCurve curve;
    const auto regs = build_sy6045s_registers(s, enabled);
    const auto post_gains = compute_post_eq_gains(s, enabled);
    static constexpr double kPostFreqs[6] = {40.0, 110.0, 320.0, 1800.0, 6500.0, 13500.0};
    static constexpr double kPostQs[6] = {0.85, 1.0, 1.0, 1.1, 1.0, 0.8};
    const double input_gain = (enabled && s.preset != "stock") ? s.pre_gain_db : 0.0;

    curve.freqs_hz.reserve(60);
    curve.hw_woofer_db.reserve(60);
    curve.hw_tweeter_db.reserve(60);
    curve.sw_db.reserve(60);
    curve.total_db.reserve(60);

    for (int i = 0; i < 60; ++i) {
        const double hz = 20.0 * std::pow(1000.0, static_cast<double>(i) / 59.0);
        double hw_w = 0.0;
        double hw_t = 0.0;
        for (const auto& r : regs) {
            if (std::get<0>(r) == kAmpWoofer) hw_w += eval_biquad_db(std::get<2>(r), hz);
            else hw_t += eval_biquad_db(std::get<2>(r), hz);
        }
        double sw = input_gain;
        for (size_t b = 0; b < 6; ++b) {
            sw += peaking_response_db(kPostFreqs[b], kPostQs[b], post_gains[b], hz);
        }
        const double blend = std::clamp(std::log10(hz / 300.0), 0.0, 1.0);
        const double hw_sys = hw_w * (1.0 - blend) + hw_t * blend;
        curve.freqs_hz.push_back(hz);
        curve.hw_woofer_db.push_back(std::clamp(hw_w, -24.0, 14.0));
        curve.hw_tweeter_db.push_back(std::clamp(hw_t, -24.0, 14.0));
        curve.sw_db.push_back(std::clamp(sw, -16.0, 14.0));
        curve.total_db.push_back(std::clamp(hw_sys + sw, -24.0, 16.0));
    }
    return curve;
}

json::Value DspPlugin::build_android_dsp_payload(const DspSettings& s, bool enabled) {
    using json::Value;
    const bool active = enabled && s.preset != "stock";
    Value cmd = Value::make_obj();
    cmd["cmd"] = Value::make_str("dsp");
    cmd["enabled"] = Value::make_bool(active);
    cmd["preset"] = Value::make_str(s.preset);
    cmd["autoBass"] = Value::make_bool(active && s.auto_bass);
    cmd["normalizeMix"] = Value::make_bool(active && s.normalize_mix);
    cmd["preGainDb"] = Value::make_num(active ? s.pre_gain_db : 0.0);

    const auto post = compute_post_eq_gains(s, active);
    static constexpr double kPostFreqs[6] = {40.0, 110.0, 320.0, 1800.0, 6500.0, 13500.0};
    Value peq = Value::make_arr();
    for (size_t i = 0; i < 6; ++i) {
        Value b = Value::make_obj();
        b["cutoffHz"] = Value::make_num(kPostFreqs[i]);
        b["gainDb"] = Value::make_num(post[i]);
        peq.push(std::move(b));
    }
    cmd["postEqBands"] = std::move(peq);

    const double comp = active ? (std::clamp(s.comp_amount_pct, 0, 100) / 100.0) : 0.0;
    const bool mbc_en = active && (comp > 0.01);
    cmd["mbcEnabled"] = Value::make_bool(mbc_en);
    Value mbc = Value::make_arr();
    struct MbcSpec { double cutoff; double ratio_scale; double thresh_base; double thresh_span; double atk; double rel; double post; };
    const MbcSpec specs[3] = {
        {240.0, 3.2, -14.0, 13.0, 6.0, 110.0, comp * 1.4},
        {3200.0, 2.4, -16.0, 12.0, 4.0, 120.0, comp * 1.2},
        {22000.0, 2.2, -16.0, 11.0, 3.0, 90.0, comp * 0.8},
    };
    for (const auto& sp : specs) {
        Value b = Value::make_obj();
        b["enabled"] = Value::make_bool(mbc_en);
        b["cutoffHz"] = Value::make_num(sp.cutoff);
        b["attackMs"] = Value::make_num(sp.atk);
        b["releaseMs"] = Value::make_num(sp.rel);
        b["ratio"] = Value::make_num(1.0 + comp * sp.ratio_scale);
        b["thresholdDb"] = Value::make_num(sp.thresh_base - comp * sp.thresh_span);
        b["kneeWidthDb"] = Value::make_num(6.0);
        b["preGainDb"] = Value::make_num(0.0);
        b["postGainDb"] = Value::make_num(sp.post);
        mbc.push(std::move(b));
    }
    cmd["mbcBands"] = std::move(mbc);

    Value lim = Value::make_obj();
    lim["enabled"] = Value::make_bool(true);
    lim["attackMs"] = Value::make_num(1.5);
    lim["releaseMs"] = Value::make_num(80.0);
    lim["ratio"] = Value::make_num(active ? 10.0 : 4.0);
    lim["thresholdDb"] = Value::make_num(active ? s.limiter_ceiling_db : -0.2);
    lim["postGainDb"] = Value::make_num(0.0);
    cmd["limiter"] = std::move(lim);
    return cmd;
}

bool DspPlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    enabled_ = enabled;
    cfg_ = DspSettings::from_map(settings);
    std::string st, err;
    apply_all_locked(st, err);
    return true;
}

bool DspPlugin::on_set_enabled(bool enabled, std::string& out_error) {
    std::lock_guard<std::mutex> lk(mu_);
    enabled_ = enabled;
    std::string st;
    if (!apply_all_locked(st, out_error) && enabled) {
        // Software DSP still runs cleanly even if SY6045S I2C probe wasn't ready or non-Max hardware.
        return true;
    }
    return true;
}

bool DspPlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                    std::string& out_error) {
    std::lock_guard<std::mutex> lk(mu_);
    const std::string prev_preset = cfg_.preset;
    DspSettings next = DspSettings::from_map(io_settings);

    const bool preset_changed = (next.preset != prev_preset);
    const bool audio_params_same_as_prev =
        std::abs(next.pre_gain_db - cfg_.pre_gain_db) < 1e-4 &&
        next.subsonic_hz == cfg_.subsonic_hz &&
        std::abs(next.sub_bass_db - cfg_.sub_bass_db) < 1e-4 &&
        std::abs(next.warmth_db - cfg_.warmth_db) < 1e-4 &&
        std::abs(next.presence_db - cfg_.presence_db) < 1e-4 &&
        std::abs(next.treble_air_db - cfg_.treble_air_db) < 1e-4 &&
        next.loudness_pct == cfg_.loudness_pct &&
        next.comp_amount_pct == cfg_.comp_amount_pct &&
        std::abs(next.limiter_ceiling_db - cfg_.limiter_ceiling_db) < 1e-4 &&
        next.notch_120 == cfg_.notch_120 &&
        next.phase_apf == cfg_.phase_apf &&
        next.hw_dsp == cfg_.hw_dsp;

    if (preset_changed && next.preset != "custom" && audio_params_same_as_prev) {
        DspSettings::apply_preset_defaults(next.preset, next);
    } else if (!preset_changed && !audio_params_same_as_prev && next.preset != "stock") {
        next.preset = "custom";
    }
    next.clamp();
    cfg_ = next;
    io_settings = cfg_.to_map();
    std::string st;
    apply_all_locked(st, out_error);
    return true;
}

void DspPlugin::read_mixer_state_locked() {
    if (host_.mixer_get_bool) {
        bool v = true;
        if (host_.mixer_get_bool("Woofer DRC Switch", v)) woofer_drc_actual_ = v;
        if (host_.mixer_get_bool("Tweeters DRC Switch", v)) tweeters_drc_actual_ = v;
        if (host_.mixer_get_bool("Woofer EQ Switch", v)) woofer_eq_actual_ = v;
        if (host_.mixer_get_bool("Tweeters EQ Switch", v)) tweeters_eq_actual_ = v;
    }
}

bool DspPlugin::apply_all_locked(std::string& out_hw_status, std::string& out_error) {
    out_error.clear();
    hw_error_.clear();

    const bool ti = ti_locked();
    hw_supported_ = !ti && bus_ && bus_->supported();
    // Never reprogram the SY6045S while audio is playing: its write protocol mutes the amp.
    // Replace any earlier pending curve with the most recent request.
    pending_hw_ = hw_supported_ && host_.playback_active && host_.playback_active() &&
        (!applied_known_ || build_sy6045s_registers(cfg_, enabled_) != build_sy6045s_registers(applied_hw_, true));
    if (host_.send_launcher_dsp) {
        launcher_synced_ = host_.send_launcher_dsp(build_android_dsp_payload(effective_settings_locked(), enabled_));
    } else {
        launcher_synced_ = false;
    }

    if (ti) {
        hw_active_ = hw_verified_ = applied_known_ = false;
        out_hw_status = hw_status_ = "ti_software";
        return true;
    }

    // 2. ALSA hardware switches on SY6045S: write only when the switch state actually differs
    // so dragging SW EQ/MBC sliders or clicking presets never toggles the amp filter relays/clicks.
    const bool want_hw_eq = enabled_ ? cfg_.hw_eq_switch : true;
    const bool want_hw_drc = enabled_ ? cfg_.hw_limiter : true;
    if (host_.mixer_set_bool) {
        auto set_switch_if_changed = [&](const char* ctrl, bool want) {
            bool cur = want;
            const bool known = host_.mixer_get_bool && host_.mixer_get_bool(ctrl, cur);
            if (!known || cur != want) {
                host_.mixer_set_bool(ctrl, want);
            }
        };
        set_switch_if_changed("Woofer EQ Switch", want_hw_eq);
        set_switch_if_changed("Tweeters EQ Switch", want_hw_eq);
        set_switch_if_changed("Woofer DRC Switch", want_hw_drc);
        set_switch_if_changed("Tweeters DRC Switch", want_hw_drc);
    }
    if (host_.on_hw_switches_changed) {
        host_.on_hw_switches_changed(want_hw_eq, want_hw_eq, want_hw_drc, want_hw_drc);
    }
    read_mixer_state_locked();

    // 3. Hardware I2C biquads on SY6045S (2-002a Tweeters + 2-002b Woofer)
    if (pending_hw_) {
        hw_verified_ = false;
        out_hw_status = hw_status_ = "pending_idle";
        return true;
    }
    if (!hw_supported_) {
        hw_verified_ = false;
        hw_active_ = false;
        hw_status_ = "sw_only";
        out_hw_status = hw_status_;
        return true;
    }

    std::map<std::pair<int, int>, std::string> before;
    if (!bus_->probe(before)) {
        applied_known_ = false;
        hw_verified_ = false;
        hw_active_ = false;
        hw_status_ = "i2c_probe_failed";
        hw_error_ = "Не удалось прочитать регистры SY6045S по I2C";
        out_error = hw_error_;
        out_hw_status = hw_status_;
        return false;
    }

    auto ready_ctrl = [&](int amp) -> bool {
        auto it3 = before.find({amp, 0x03});
        auto it6 = before.find({amp, 0x06});
        auto it22 = before.find({amp, 0x22});
        if (it3 == before.end() || it6 == before.end() || it22 == before.end()) return false;
        // Normal playback: reg22="00"; idle standby SPK OFF: reg22="10".
        return it3->second == "5e" && it6->second == "00" &&
               (it22->second == "00" || it22->second == "10");
    };
    if (!ready_ctrl(kAmpTweeters) || !ready_ctrl(kAmpWoofer)) {
        hw_verified_ = false;
        hw_status_ = "amp_busy";
        hw_error_ = "Усилители SY6045S заняты другим процессом";
        out_error = hw_error_;
        out_hw_status = hw_status_;
        return false;
    }

    const auto desired = build_sy6045s_registers(cfg_, enabled_);
    std::vector<std::tuple<int, int, std::string>> changed_writes;
    for (const auto& w : desired) {
        auto it = before.find({std::get<0>(w), std::get<1>(w)});
        if (it == before.end() || it->second != std::get<2>(w)) {
            changed_writes.push_back(w);
        }
    }

    const bool want_hw_biquads = enabled_ && cfg_.hw_dsp && cfg_.preset != "stock";
    if (!changed_writes.empty()) {
        std::map<std::pair<int, int>, std::string> restore_ctrl;
        for (int amp : {kAmpTweeters, kAmpWoofer}) {
            for (int reg : {0x03, 0x06, 0x22}) {
                restore_ctrl[{amp, reg}] = before[{amp, reg}];
            }
        }
        std::string werr;
        if (!bus_->write_updates(changed_writes, restore_ctrl, werr)) {
            applied_known_ = false;
            hw_verified_ = false;
            hw_active_ = false;
            hw_status_ = "write_failed";
            hw_error_ = werr;
            out_error = werr;
            out_hw_status = hw_status_;
            LOGW("DSP", "SY6045S hardware DSP write failed: %s", werr.c_str());
            return false;
        }
    }

    applied_hw_ = cfg_;
    applied_hw_.hw_dsp = want_hw_biquads;
    applied_known_ = true;
    hw_verified_ = true;
    hw_active_ = want_hw_biquads;
    hw_status_ = want_hw_biquads ? "active" : "bypass";
    out_hw_status = hw_status_;
    return true;
}

DspSettings DspPlugin::effective_settings_locked() const {
    auto s = cfg_;
    if (!hw_supported_ || pending_hw_) {
        s.hw_dsp = false;
        if (pending_hw_ && applied_known_ && applied_hw_.hw_dsp) {
            // Approximate the difference against shelves still active in the amplifier.
            s.sub_bass_db -= 0.75 * applied_hw_.sub_bass_db;
            s.treble_air_db -= 0.80 * applied_hw_.treble_air_db;
        }
    }
    return s;
}

void DspPlugin::flush_when_idle() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!pending_hw_ || (host_.playback_active && host_.playback_active())) return;
    std::string status, err;
    apply_all_locked(status, err);
}

void DspPlugin::sync_runtime() {
    std::lock_guard<std::mutex> lk(mu_);
    if (host_.send_launcher_dsp) {
        launcher_synced_ = host_.send_launcher_dsp(build_android_dsp_payload(effective_settings_locked(), enabled_));
    }
    if (!ti_locked()) read_mixer_state_locked();
}

json::Value DspPlugin::on_action(const std::string& action_id,
                                 const json::Value& args,
                                 std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    std::lock_guard<std::mutex> lk(mu_);
    Value res = Value::make_obj();

    if (action_id == "set_preset") {
        std::string p = args.get("preset") && args.get("preset")->is_str()
                            ? lower_ascii(args.get("preset")->as_str())
                            : "studio";
        if (!DspSettings::is_valid_preset(p)) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Неизвестный профиль DSP");
            return res;
        }
        DspSettings::apply_preset_defaults(p, cfg_);
        io_settings = cfg_.to_map();
        std::string st, err;
        apply_all_locked(st, err);
        res["ok"] = Value::make_bool(true);
        res["preset"] = Value::make_str(cfg_.preset);
        res["settings"] = cfg_.to_json();
        res["runtime"] = build_runtime_json_locked();
        return res;
    }

    if (action_id == "reset_studio") {
        cfg_ = DspSettings{};
        cfg_.hw_eq_switch = true;
        cfg_.hw_limiter = true;
        DspSettings::apply_preset_defaults("studio", cfg_);
        io_settings = cfg_.to_map();
        std::string st, err;
        apply_all_locked(st, err);
        res["ok"] = Value::make_bool(true);
        res["settings"] = cfg_.to_json();
        res["runtime"] = build_runtime_json_locked();
        return res;
    }

    if (action_id == "verify_hw") {
        if (pending_hw_) {
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Поставьте воспроизведение на паузу и дождитесь обновления фильтров");
            return res;
        }
        hw_supported_ = !ti_locked() && bus_ && bus_->supported();
        if (!hw_supported_) {
            hw_verified_ = false;
            hw_status_ = ti_locked() ? "ti_software" : "sw_only";
            res["ok"] = Value::make_bool(true);
            res["hwSupported"] = Value::make_bool(false);
            res["hwVerified"] = Value::make_bool(false);
            res["hwStatus"] = Value::make_str(hw_status_);
            res["runtime"] = build_runtime_json_locked();
            return res;
        }
        std::map<std::pair<int, int>, std::string> regs;
        if (!bus_->probe(regs)) {
            hw_verified_ = false;
            hw_status_ = "i2c_probe_failed";
            res["ok"] = Value::make_bool(false);
            res["error"] = Value::make_str("Ошибка чтения I2C регистров SY6045S");
            return res;
        }
        const auto desired = build_sy6045s_registers(cfg_, enabled_);
        bool match = true;
        for (const auto& w : desired) {
            auto it = regs.find({std::get<0>(w), std::get<1>(w)});
            if (it == regs.end() || it->second != std::get<2>(w)) {
                match = false;
                break;
            }
        }
        hw_verified_ = match;
        hw_active_ = enabled_ && cfg_.hw_dsp && cfg_.preset != "stock" && match;
        hw_status_ = match ? (hw_active_ ? "active" : "bypass") : "mismatch";
        read_mixer_state_locked();
        res["ok"] = Value::make_bool(true);
        res["hwSupported"] = Value::make_bool(true);
        res["hwVerified"] = Value::make_bool(match);
        res["hwStatus"] = Value::make_str(hw_status_);
        res["runtime"] = build_runtime_json_locked();
        return res;
    }

    res["ok"] = Value::make_bool(false);
    res["error"] = Value::make_str("Unknown DSP action: " + action_id);
    return res;
}

json::Value DspPlugin::on_tool(const std::string& tool_name,
                               const json::Value& args,
                               std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    if (tool_name != "plugin_dsp") {
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["error"] = Value::make_str("Unknown DSP tool");
        return err;
    }

    std::lock_guard<std::mutex> lk(mu_);
    bool preset_given = false;
    bool custom_touched = false;

    if (const auto* pv = args.get("preset"); pv && pv->is_str()) {
        const std::string p = lower_ascii(pv->as_str());
        if (!DspSettings::is_valid_preset(p)) {
            Value err = Value::make_obj();
            err["ok"] = Value::make_bool(false);
            err["error"] = Value::make_str("Недопустимый профиль (music/cinema/speech/studio/bass_punch/club/vocal_clarity/night/stock)");
            return err;
        }
        if (p != "custom") {
            DspSettings::apply_preset_defaults(p, cfg_);
        } else {
            cfg_.preset = "custom";
        }
        preset_given = true;
    }
    if (const auto* v = args.get("sub_bass_db"); v && v->is_num()) {
        cfg_.sub_bass_db = v->as_double(cfg_.sub_bass_db);
        custom_touched = true;
    }
    if (const auto* v = args.get("treble_air_db"); v && v->is_num()) {
        cfg_.treble_air_db = v->as_double(cfg_.treble_air_db);
        custom_touched = true;
    }
    if (const auto* v = args.get("comp_amount_pct"); v && v->is_num()) {
        cfg_.comp_amount_pct = v->as_int(cfg_.comp_amount_pct);
        custom_touched = true;
    }
    if (const auto* v = args.get("loudness_pct"); v && v->is_num()) {
        cfg_.loudness_pct = v->as_int(cfg_.loudness_pct);
        custom_touched = true;
    }
    if (const auto* v = args.get("hw_dsp"); v && v->is_bool()) {
        cfg_.hw_dsp = v->as_bool(cfg_.hw_dsp);
        custom_touched = true;
    }
    if (custom_touched && !preset_given && cfg_.preset != "stock") {
        cfg_.preset = "custom";
    }
    cfg_.clamp();
    io_settings = cfg_.to_map();

    std::string st, err;
    apply_all_locked(st, err);

    Value res = Value::make_obj();
    res["ok"] = Value::make_bool(true);
    res["preset"] = Value::make_str(cfg_.preset);
    res["hwStatus"] = Value::make_str(hw_status_);
    res["hwVerified"] = Value::make_bool(hw_verified_);
    res["settings"] = cfg_.to_json();
    res["stopSession"] = Value::make_bool(true);
    return res;
}

json::Value DspPlugin::build_runtime_json_locked() const {
    using json::Value;
    Value rt = Value::make_obj();
    rt["enabled"] = Value::make_bool(enabled_);
    rt["preset"] = Value::make_str(cfg_.preset);
    rt["androidBackend"] = Value::make_str(launcher_synced_ ? "DynamicsProcessing (API 28)" : "Ожидание синхронизации");
    if (host_.describe_mix) host_.describe_mix(rt);
    rt["pendingHw"] = Value::make_bool(pending_hw_);
    rt["ti"] = Value::make_bool(ti_locked());
    rt["hwSupported"] = Value::make_bool(hw_supported_);
    rt["hwVerified"] = Value::make_bool(hw_verified_);
    rt["hwActive"] = Value::make_bool(hw_active_);
    rt["hwStatus"] = Value::make_str(hw_status_);
    if (!hw_error_.empty()) rt["hwError"] = Value::make_str(hw_error_);
    rt["wooferDrc"] = Value::make_bool(woofer_drc_actual_);
    rt["tweetersDrc"] = Value::make_bool(tweeters_drc_actual_);
    rt["wooferEq"] = Value::make_bool(woofer_eq_actual_);
    rt["tweetersEq"] = Value::make_bool(tweeters_eq_actual_);
    rt["androidPayload"] = build_android_dsp_payload(effective_settings_locked(), enabled_);
    rt["curve"] = compute_response_curve(effective_settings_locked(), enabled_).to_json();
    return rt;
}

json::Value DspPlugin::get_runtime_json() const {
    std::lock_guard<std::mutex> lk(mu_);
    return build_runtime_json_locked();
}

} // namespace openstation
