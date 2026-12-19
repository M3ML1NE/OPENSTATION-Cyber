#include "plugins/volume_curve_plugin.hpp"

#include <algorithm>
#include <cstdlib>
#include <cmath>

namespace openstation {

namespace {

constexpr VolumeCurvePreset kPresets[] = {
    {"soft", "Мягко", -12, 45},
    {"quiet", "Тихо", -24, 65},
    {"whisper", "Шёпот", -36, 75},
};

int setting_int(const std::map<std::string, json::Value>& m, const char* key, int def) {
    auto it = m.find(key);
    if (it == m.end()) return def;
    if (it->second.is_num()) return static_cast<int>(std::lround(it->second.as_double(def)));
    if (it->second.is_str()) {
        const std::string s = it->second.as_str();
        char* end = nullptr;
        const double d = std::strtod(s.c_str(), &end);
        if (end != s.c_str()) return static_cast<int>(std::lround(d));
    }
    return def;
}

}  // namespace

VolumeCurvePlugin::VolumeCurvePlugin(VolumeCurveHost host) : host_(std::move(host)) {
    cfg_.floor_db = kDefaultFloorDb;
    cfg_.blend_pct = kDefaultBlendPct;
}

void VolumeCurvePlugin::set_host(VolumeCurveHost host) {
    std::lock_guard<std::mutex> lk(mu_);
    host_ = std::move(host);
}

const VolumeCurvePreset* VolumeCurvePlugin::find_preset(const std::string& id) {
    for (const auto& p : kPresets) {
        if (id == p.id) return &p;
    }
    return nullptr;
}

QuietLowEnd VolumeCurvePlugin::parse_settings(const std::map<std::string, json::Value>& settings, bool enabled) {
    QuietLowEnd q;
    q.enabled = enabled;
    q.floor_db = setting_int(settings, "floorDb", kDefaultFloorDb);
    q.blend_pct = setting_int(settings, "blendPct", kDefaultBlendPct);
    if (q.floor_db > 0) q.floor_db = -q.floor_db;  // "24" typed without the minus sign means -24 dB
    return clamp_quiet_low_end(q);
}

std::map<std::string, json::Value> VolumeCurvePlugin::to_settings(const QuietLowEnd& q) {
    std::map<std::string, json::Value> m;
    m["floorDb"] = json::Value::make_int(q.floor_db);
    m["blendPct"] = json::Value::make_int(q.blend_pct);
    return m;
}

void VolumeCurvePlugin::push_locked() {
    // Called with mu_ held: copy what the host needs, then call it without our lock.
    const QuietLowEnd snap = cfg_;
    const auto apply = host_.apply_curve;
    mu_.unlock();
    if (apply) apply(snap);
    mu_.lock();
}

json::Value VolumeCurvePlugin::manifest_json() const {
    using json::Value;
    Value m = Value::make_obj();
    m["schemaVersion"] = Value::make_int(2);
    m["id"] = Value::make_str(kId);
    m["name"] = Value::make_str("Плавная громкость");
    m["version"] = Value::make_str("1.0.0");
    m["author"] = Value::make_str("OpenStation");
    m["category"] = Value::make_str("Аудио");
    m["icon"] = Value::make_str("/sprites/speaker.svg");
    m["builtin"] = Value::make_bool(true);
    m["description"] = Value::make_str(
        "Делает низ громкости по-настоящему тихим: на 1% станция еле слышна, дальше звук плавно "
        "нарастает и к выбранному проценту выходит на обычную громкость. Максимум не меняется.");

    Value ss = Value::make_arr();
    auto add_num = [&](const char* key, const char* label, int def, int mn, int mx) {
        Value f = Value::make_obj();
        f["key"] = Value::make_str(key);
        f["label"] = Value::make_str(label);
        f["type"] = Value::make_str("number");
        f["default"] = Value::make_int(def);
        f["min"] = Value::make_int(mn);
        f["max"] = Value::make_int(mx);
        ss.push(std::move(f));
    };
    add_num("floorDb", "Насколько тише на 1% (дБ, от -48 до -6)", kDefaultFloorDb, kQuietFloorDbMin, kQuietFloorDbMax);
    add_num("blendPct", "Обычная громкость начиная с (%)", kDefaultBlendPct, kQuietBlendPctMin, kQuietBlendPctMax);
    m["settingsSchema"] = std::move(ss);

    Value actions = Value::make_arr();
    for (const auto& p : kPresets) {
        Value a = Value::make_obj();
        a["id"] = Value::make_str(p.id);
        a["label"] = Value::make_str(p.label);
        Value r = Value::make_obj();
        r["type"] = Value::make_str("native");
        a["runner"] = std::move(r);
        actions.push(std::move(a));
    }
    m["actions"] = std::move(actions);
    m["tools"] = Value::make_arr();
    return m;
}

bool VolumeCurvePlugin::on_init(const std::map<std::string, json::Value>& settings, bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = parse_settings(settings, enabled);
    push_locked();
    return true;
}

bool VolumeCurvePlugin::on_set_enabled(bool enabled, std::string& /*out_error*/) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_.enabled = enabled;
    push_locked();
    return true;
}

bool VolumeCurvePlugin::on_settings_changed(std::map<std::string, json::Value>& io_settings,
                                            std::string& /*out_error*/) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = parse_settings(io_settings, cfg_.enabled);
    for (auto& kv : to_settings(cfg_)) io_settings[kv.first] = kv.second;  // store the clamped values
    push_locked();
    return true;
}

json::Value VolumeCurvePlugin::on_action(const std::string& action_id,
                                         const json::Value& /*args*/,
                                         std::map<std::string, json::Value>& io_settings) {
    using json::Value;
    Value res = Value::make_obj();
    const VolumeCurvePreset* p = find_preset(action_id);
    if (!p) {
        res["ok"] = Value::make_bool(false);
        res["error"] = Value::make_str("Неизвестное действие");
        return res;
    }
    std::lock_guard<std::mutex> lk(mu_);
    cfg_.floor_db = p->floor_db;
    cfg_.blend_pct = p->blend_pct;
    cfg_ = clamp_quiet_low_end(cfg_);
    for (auto& kv : to_settings(cfg_)) io_settings[kv.first] = kv.second;
    push_locked();
    res["ok"] = Value::make_bool(true);
    res["message"] = Value::make_str(std::string("Режим «") + p->label + "»: на 1% тише на " +
                                     std::to_string(-cfg_.floor_db) + " дБ, обычная громкость с " +
                                     std::to_string(cfg_.blend_pct) + "%");
    return res;
}

json::Value VolumeCurvePlugin::on_tool(const std::string& /*tool_name*/,
                                       const json::Value& /*args*/,
                                       std::map<std::string, json::Value>& /*io_settings*/) {
    json::Value res = json::Value::make_obj();
    res["ok"] = json::Value::make_bool(false);
    res["error"] = json::Value::make_str("Плагин не предоставляет голосовых инструментов");
    return res;
}

json::Value VolumeCurvePlugin::get_runtime_json() const {
    using json::Value;
    QuietLowEnd q;
    std::function<int()> cur;
    {
        std::lock_guard<std::mutex> lk(mu_);
        q = cfg_;
        cur = host_.current_pct;
    }
    Value rt = Value::make_obj();
    rt["active"] = Value::make_bool(q.enabled);
    rt["floorDb"] = Value::make_int(q.floor_db);
    rt["blendPct"] = Value::make_int(q.blend_pct);
    if (cur) {
        const int pct = std::clamp(cur(), 0, 100);
        rt["currentPct"] = Value::make_int(pct);
        rt["extraDbNow"] = Value::make_num(quiet_low_end_extra_steps(pct, q) * 0.5);
    }
    // Speaker level vs. full scale (balance trims not included), stock curve vs. with the plugin.
    Value preview = Value::make_arr();
    QuietLowEnd stock = q;
    stock.enabled = false;
    QuietLowEnd on = q;
    on.enabled = true;
    for (int pct : {1, 5, 10, 20, 35, 50, 70, 100}) {
        Value row = Value::make_obj();
        row["pct"] = Value::make_int(pct);
        row["stockDb"] = Value::make_num(speaker_level_db(pct, stock));
        row["pluginDb"] = Value::make_num(speaker_level_db(pct, on));
        preview.push(std::move(row));
    }
    rt["curve"] = std::move(preview);
    return rt;
}

}  // namespace openstation
