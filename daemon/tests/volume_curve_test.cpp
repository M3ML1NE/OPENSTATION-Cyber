#include "hw/hardvol_curves.hpp"
#include "plugins/volume_curve_plugin.hpp"

#include <cassert>
#include <cmath>
#include <map>
#include <string>

int main() {
    using namespace openstation;

    QuietLowEnd q;
    q.enabled = true;
    q.floor_db = -24;
    q.blend_pct = 50;

    // 1. Full extra attenuation at 1%, none from the blend point on, none when disabled / muted.
    assert(quiet_low_end_extra_steps(1, q) == -48);
    assert(quiet_low_end_extra_steps(50, q) == 0);
    assert(quiet_low_end_extra_steps(100, q) == 0);
    assert(quiet_low_end_extra_steps(0, q) == 0);
    QuietLowEnd off = q;
    off.enabled = false;
    for (int p = 0; p <= 100; ++p) assert(quiet_low_end_extra_steps(p, off) == 0);

    // 2. Smooth fade: extra attenuation shrinks monotonically, and the total curve still rises
    //    strictly from 1% to 100% (no step down anywhere on the slider).
    for (int p = 2; p <= 100; ++p) {
        assert(quiet_low_end_extra_steps(p, q) >= quiet_low_end_extra_steps(p - 1, q));
        assert(speaker_level_db(p, q) >= speaker_level_db(p - 1, q));
    }
    for (const char* id : {"soft", "quiet", "whisper"}) {
        const VolumeCurvePreset* pr = VolumeCurvePlugin::find_preset(id);
        assert(pr);
        QuietLowEnd pq;
        pq.enabled = true;
        pq.floor_db = pr->floor_db;
        pq.blend_pct = pr->blend_pct;
        assert(quiet_low_end_extra_steps(1, pq) == pr->floor_db * 2);
        for (int p = 2; p <= 100; ++p) assert(speaker_level_db(p, pq) >= speaker_level_db(p - 1, pq));
        // Top of the slider is untouched.
        assert(speaker_level_db(100, pq) == 0.0);
    }
    assert(VolumeCurvePlugin::find_preset("nope") == nullptr);

    // 3. Default "quiet": 1% goes from -65.5 dB (stock) to -89.5 dB; 35% is only slightly quieter.
    assert(std::fabs(speaker_level_db(1, off) - (-65.5)) < 1e-9);
    assert(std::fabs(speaker_level_db(1, q) - (-89.5)) < 1e-9);
    assert(speaker_level_db(35, q) < speaker_level_db(35, off));
    assert(speaker_level_db(35, off) - speaker_level_db(35, q) < 3.0);

    // 4. Clamping of user input.
    QuietLowEnd wild;
    wild.enabled = true;
    wild.floor_db = -200;
    wild.blend_pct = 5;
    const QuietLowEnd c = clamp_quiet_low_end(wild);
    assert(c.floor_db == kQuietFloorDbMin && c.blend_pct == kQuietBlendPctMin);
    assert(quiet_low_end_extra_steps(1, wild) == kQuietFloorDbMin * 2);

    // 5. Split between SY6045S master and channel volume adds back up; TI/headphones take it all.
    for (int e : {0, -1, -7, -48, -96}) {
        assert(quiet_master_share_steps(e, true) + quiet_channel_share_steps(e, true) == e);
        assert(quiet_master_share_steps(e, false) == e && quiet_channel_share_steps(e, false) == 0);
    }

    // 6. Register math: extra steps land on master + headphone, trims still apply, floor kept.
    int woo = 0, twe = 0, hp = 0;
    compute_amp_curve_regs(1, 0, 0, 0, woo, twe, hp, quiet_master_share_steps(-48, true), -48);
    assert(woo == 124 - 24 && twe == 124 - 24 && hp == 86 - 48);
    compute_amp_curve_regs(1, -40, -40, -40, woo, twe, hp, -96, -96);
    assert(woo == 3 && hp == 1);  // master and headphone never below their floors while unmuted
    compute_amp_curve_regs(0, 0, 0, 0, woo, twe, hp, -96, -96);
    assert(woo == 3 && hp == 0);  // mute path unchanged

    // 7. Settings parsing: defaults, clamping, "24" without a minus sign, string numbers.
    std::map<std::string, json::Value> s;
    QuietLowEnd d = VolumeCurvePlugin::parse_settings(s, true);
    assert(d.enabled && d.floor_db == VolumeCurvePlugin::kDefaultFloorDb && d.blend_pct == VolumeCurvePlugin::kDefaultBlendPct);
    s["floorDb"] = json::Value::make_int(30);
    s["blendPct"] = json::Value::make_str("70");
    d = VolumeCurvePlugin::parse_settings(s, false);
    assert(!d.enabled && d.floor_db == -30 && d.blend_pct == 70);
    s["floorDb"] = json::Value::make_num(-100.0);
    s["blendPct"] = json::Value::make_int(200);
    d = VolumeCurvePlugin::parse_settings(s, true);
    assert(d.floor_db == kQuietFloorDbMin && d.blend_pct == kQuietBlendPctMax);

    // 8. Plugin lifecycle: init pushes the curve to the host; actions apply presets and persist them.
    QuietLowEnd pushed;
    int pushes = 0;
    VolumeCurveHost host;
    host.apply_curve = [&](const QuietLowEnd& v) { pushed = v; ++pushes; };
    host.current_pct = []() { return 1; };
    VolumeCurvePlugin plugin(host);
    assert(!plugin.default_enabled());
    std::map<std::string, json::Value> st;
    assert(plugin.on_init(st, false) && pushes == 1 && !pushed.enabled);
    std::string err;
    assert(plugin.on_set_enabled(true, err) && pushed.enabled);
    json::Value res = plugin.on_action("whisper", json::Value::make_obj(), st);
    assert(res.get("ok")->as_bool(false));
    assert(pushed.floor_db == -36 && pushed.blend_pct == 75);
    assert(st["floorDb"].as_int() == -36 && st["blendPct"].as_int() == 75);
    res = plugin.on_action("bogus", json::Value::make_obj(), st);
    assert(!res.get("ok")->as_bool(true));
    st["floorDb"] = json::Value::make_int(-200);
    assert(plugin.on_settings_changed(st, err));
    assert(st["floorDb"].as_int() == kQuietFloorDbMin && pushed.floor_db == kQuietFloorDbMin);
    const json::Value rt = plugin.get_runtime_json();
    assert(rt.get("active")->as_bool(false));
    assert(std::fabs(rt.get("extraDbNow")->as_double(0) - kQuietFloorDbMin) < 1e-9);
    const json::Value m = plugin.manifest_json();
    assert(m.get("id")->as_str() == "volume_curve");
    assert(m.get("settingsSchema") && m.get("actions"));

    return 0;
}
