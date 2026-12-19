#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace openstation {

// SY6045S Ch1/Ch2 default is 159 (0.0 dB, 0.5 dB/step). The stock YAOSX
// device_volume_tables.xml ends SPEAKER_VOLUME_CURVE_DEFAULT at 100,-425, i.e. AudioFlinger
// attenuates Speaker streams by -4.25 dB even at max index; +4.0 dB (167) recovers that.
// Once OpenStation's flat 0 dB curve is installed that attenuation is gone, so the channels
// must stay at unity or the +4 dB would push full-scale content into digital clipping.
constexpr int kSy6045sChannelUnityReg = 159;
constexpr int kSy6045sAfCompChannelReg = 167;
constexpr int kTas5825mAnalogUnityReg = 31;
constexpr int kTas5825mDigitalUnityReg = 207;

inline int sy6045s_channel_reg_for_volume_tables(bool flat_curve_active) {
    return flat_curve_active ? kSy6045sChannelUnityReg : kSy6045sAfCompChannelReg;
}

inline int interpolate_piecewise(int pct, const int pts[][2], size_t n) {
    if (pct <= pts[0][0]) return pts[0][1];
    if (pct >= pts[n - 1][0]) return pts[n - 1][1];
    for (size_t i = 0; i + 1 < n; ++i) {
        int x0 = pts[i][0], y0 = pts[i][1];
        int x1 = pts[i + 1][0], y1 = pts[i + 1][1];
        if (pct >= x0 && pct <= x1) {
            int dx = x1 - x0;
            if (dx <= 0) return y1;
            double t = static_cast<double>(pct - x0) / static_cast<double>(dx);
            return static_cast<int>(std::lround(y0 + t * (y1 - y0)));
        }
    }
    return pts[n - 1][1];
}

// Perceptual 0.5 dB-step master register curve calibrated for smooth indoor control past 10%
// while keeping night-friendly 1% (-65.5 dB) and full 100% (0.0 dB) headroom.
inline int curve_base_speaker_reg(int pct) {
    static constexpr int kCurve[][2] = {
        {0, 3}, {1, 124}, {2, 134}, {5, 152}, {10, 173},
        {20, 185}, {35, 200}, {50, 215}, {70, 232}, {85, 244}, {100, 255}
    };
    return interpolate_piecewise(std::clamp(pct, 0, 100), kCurve, sizeof(kCurve) / sizeof(kCurve[0]));
}

inline int curve_base_headphone_reg(int pct) {
    static constexpr int kCurve[][2] = {
        {0, 0}, {1, 86}, {5, 104}, {10, 118}, {20, 134},
        {35, 150}, {50, 166}, {70, 181}, {85, 189}, {100, 196}
    };
    return interpolate_piecewise(std::clamp(pct, 0, 100), kCurve, sizeof(kCurve) / sizeof(kCurve[0]));
}

inline void compute_amp_curve_regs(int pct, int woofer_trim, int tweeters_trim, int headphone_trim,
                                   int& out_woo, int& out_twe, int& out_hp,
                                   int extra_spk_steps = 0, int extra_hp_steps = 0) {
    int p = std::clamp(pct, 0, 100);
    if (p <= 0) {
        out_woo = 3;
        out_twe = 3;
        out_hp = 0;
        return;
    }
    int base_spk = curve_base_speaker_reg(p) + std::min(0, extra_spk_steps);
    int base_hp = curve_base_headphone_reg(p) + std::min(0, extra_hp_steps);
    out_woo = std::clamp(base_spk + std::clamp(woofer_trim, -40, 40), 3, 255);
    out_twe = std::clamp(base_spk + std::clamp(tweeters_trim, -40, 40), 3, 255);
    out_hp = std::clamp(base_hp + std::clamp(headphone_trim, -40, 40), 1, 255);
}

// ---- "Плавная громкость" plugin (`volume_curve`): quiet low end ----
// The stock curve jumps from mute straight to -65.5 dB at 1% (SY6045S master: -127.5 dB + 0.5 dB/step),
// which users find loud at the bottom of the slider. The plugin adds extra attenuation that is
// strongest at 1% and fades out smoothly (quadratic ease) until `blend_pct`, where the stock curve
// takes over again, so the whole slider stays monotonic with no steps or jumps.
constexpr int kQuietFloorDbMin = -48;
constexpr int kQuietFloorDbMax = -6;
constexpr int kQuietBlendPctMin = 15;
constexpr int kQuietBlendPctMax = 100;

struct QuietLowEnd {
    bool enabled = false;
    int floor_db = -24;   // extra dB at 1% (kQuietFloorDbMin..kQuietFloorDbMax)
    int blend_pct = 50;   // stock curve again from this percent on
};

inline QuietLowEnd clamp_quiet_low_end(QuietLowEnd q) {
    q.floor_db = std::clamp(q.floor_db, kQuietFloorDbMin, kQuietFloorDbMax);
    q.blend_pct = std::clamp(q.blend_pct, kQuietBlendPctMin, kQuietBlendPctMax);
    return q;
}

/** Extra attenuation in 0.5 dB register steps (<= 0) for `pct`; 0 when disabled, muted or past the blend. */
inline int quiet_low_end_extra_steps(int pct, const QuietLowEnd& raw) {
    if (!raw.enabled || pct <= 0) return 0;
    const QuietLowEnd q = clamp_quiet_low_end(raw);
    if (pct >= q.blend_pct) return 0;
    const double t = static_cast<double>(q.blend_pct - pct) / static_cast<double>(q.blend_pct - 1);
    return static_cast<int>(std::lround(static_cast<double>(q.floor_db) * 2.0 * t * t));
}

// On SY6045S the extra attenuation is split between the master and the Ch1/Ch2 channel volume, two
// independent attenuators in the amp, so the quiet end does not depend on the master stage alone.
// TI TAS5825M boards and headphones take all of it on their single volume control.
inline int quiet_master_share_steps(int extra_steps, bool split_to_channels) {
    return split_to_channels ? extra_steps / 2 : extra_steps;
}
inline int quiet_channel_share_steps(int extra_steps, bool split_to_channels) {
    return split_to_channels ? extra_steps - extra_steps / 2 : 0;
}

/** Speaker level at `pct` relative to full scale in dB (stock curve + quiet low end, no trims). */
inline double speaker_level_db(int pct, const QuietLowEnd& q) {
    if (pct <= 0) return -127.5;
    return (curve_base_speaker_reg(pct) - 255) * 0.5 + quiet_low_end_extra_steps(pct, q) * 0.5;
}

inline bool is_openstation_flat_volume_tables(const std::string& xml) {
    return xml.find("OPENSTATION_FLAT_VOLUME_CURVE") != std::string::npos;
}

inline const char* openstation_flat_volume_tables_xml() {
    return R"(<?xml version="1.0" encoding="UTF-8"?>
<!-- OPENSTATION_FLAT_VOLUME_CURVE: prevent Android AudioFlinger double-attenuation on top of hardware amp curve -->
<volumes>
    <reference name="SPEAKER_VOLUME_CURVE_WITH_EQ_HEADROOM">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="SPEAKER_VOLUME_CURVE_DEFAULT">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="HEADSET_VOLUME_CURVE_WITH_EQ_HEADROOM">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
    <reference name="HEADSET_VOLUME_CURVE_DEFAULT">
        <point>1,0</point>
        <point>100,0</point>
    </reference>
</volumes>
)";
}

} // namespace openstation
