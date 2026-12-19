#pragma once

#include "zigbee/zigbee_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <string>

namespace openstation::zigbee {

// Keep MQTT parsing independent of the radio and the daemon configuration lock.
template <typename Controller>
void handle_mqtt_command(const std::string& topic, const std::string& payload, Controller& controller) {
    if (topic.rfind("zigbee/", 0) != 0) return;
    const auto slash = topic.find('/', 7);
    if (slash == std::string::npos || slash == 7) return;
    const auto ieee = topic.substr(7, slash - 7);
    const auto command = topic.substr(slash + 1);
    auto mode = [&](const std::string& s) {
        if (s == "off" || s == "OFF") controller.control_device(ieee, "hvac_mode", 0);
        else if (s == "auto") controller.control_device(ieee, "hvac_mode", 1);
        else if (s == "cool") controller.control_device(ieee, "hvac_mode", 3);
        else if (s == "heat") controller.control_device(ieee, "hvac_mode", 4);
    };
    auto temperature = [&](double value) {
        if (value >= 5.0 && value <= 45.0)
            controller.control_device(ieee, "target_temp", static_cast<int>(value * 10.0 + 0.5));
    };
    auto number = [&]() {
        char* end = nullptr;
        const double value = std::strtod(payload.c_str(), &end);
        if (end != payload.c_str() && end == payload.c_str() + payload.size()) temperature(value);
    };
    auto state = [&](const std::string& s) {
        if (s == "ON" || s == "on") controller.control_device(ieee, "on");
        else if (s == "OFF" || s == "off") controller.control_device(ieee, "off");
        else if (s == "TOGGLE" || s == "toggle") controller.control_device(ieee, "toggle");
        else return false;
        return true;
    };

    if (command == "set_mode") return mode(payload);
    if (command == "set_temp") return number();
    if (command != "set") return;
    json::Value v;
    if (!json::Parser::parse(payload, v) || !v.is_obj()) {
        if (state(payload)) return;
        if (payload == "heat" || payload == "auto" || payload == "cool") return mode(payload);
        return number();
    }
    if (auto* st = v.get("state"); st && st->is_str()) state(st->as_str());
    if (auto* br = v.get("brightness"); br && br->is_num())
        controller.control_device(ieee, "brightness", std::clamp(br->as_int(), 0, 254) * 100 / 254);
    if (auto* ct = v.get("color_temp"); ct && ct->is_num())
        controller.control_device(ieee, "color_temp", ct->as_int());
    const auto* target = v.get("target_temperature");
    if (!target) target = v.get("temperature");
    if (target && target->is_num()) temperature(target->as_double());
    if (auto* mv = v.get("hvac_mode"); mv && mv->is_str()) mode(mv->as_str());
}

inline int pairing_seconds(const std::string& payload) {
    if (payload == "ON" || payload == "on" || payload == "true" || payload == "1") return 60;
    if (payload == "OFF" || payload == "off" || payload == "false" || payload == "0") return 0;
    if (payload.empty() || payload.size() > 3 || payload.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    const int seconds = std::atoi(payload.c_str());
    return seconds > 0 && seconds <= 254 ? seconds : -1;
}

using Topics = std::map<std::string, std::string>;

// Entries record successful sends, including deletions. Force a fresh snapshot
// after reconnect even if the outage fell between two snapshots.
class RetainedTopics {
    std::string host_;
    int port_ = 0;
    Topics sent_;
public:
    template <typename Publisher>
    void sync(const std::string& host, int port, const Topics& desired, bool reconnect, Publisher publish) {
        if (host != host_ || port != port_) {
            sent_.clear();
            host_ = host;
            port_ = port;
        }
        for (auto it = sent_.begin(); it != sent_.end();) {
            if (!desired.count(it->first) && publish(it->first, std::string{})) {
                it = sent_.erase(it);
            } else {
                if (reconnect) it->second.clear();
                ++it;
            }
        }
        for (const auto& [topic, value] : desired) {
            const auto it = sent_.find(topic);
            if (it != sent_.end() && it->second == value) continue;
            if (publish(topic, value)) sent_[topic] = value;
        }
    }
};

inline Topics mirror_names(const std::vector<ZigbeeDevice>& devices) {
    Topics names;
    for (const auto& dev : devices) {
        if (dev.name.empty() || dev.name == "bridge" || dev.name.find_first_of("/+#") != std::string::npos ||
            dev.name.find('\0') != std::string::npos) continue;
        auto [it, unique] = names.emplace(dev.name, ieee_to_hex(dev.ieee));
        if (!unique) it->second.clear();
    }
    return names;
}

inline std::string mirror_command(const std::string& topic, const std::vector<ZigbeeDevice>& devices) {
    if (topic.rfind("zigbee2mqtt/", 0) != 0) return {};
    const auto slash = topic.find('/', 12);
    if (slash == std::string::npos) return {};
    const auto names = mirror_names(devices);
    const auto found = names.find(topic.substr(12, slash - 12));
    if (found == names.end() || found->second.empty()) return {};
    return "zigbee/" + found->second + topic.substr(slash);
}

struct ButtonTrigger {
    const char* action;
    const char* type;
};

inline constexpr ButtonTrigger kButtonTriggers[] = {
    {"single", "button_short_press"}, {"double", "button_double_press"},
    {"triple", "button_triple_press"}, {"quadruple", "button_quadruple_press"},
    {"quintuple", "button_quintuple_press"}, {"many", "button_multi_press"},
    {"hold", "button_long_press"}, {"release", "button_long_release"}
};

inline bool is_mqtt_button(const ZigbeeDevice& dev) {
    return dev.category == "button" && is_aqara_t1_button(dev.model);
}

inline json::Value button_device(const ZigbeeDevice& dev, const std::string& id) {
    using json::Value;
    auto info = Value::make_obj();
    info["identifiers"] = Value::make_arr();
    info["identifiers"].push(Value::make_str(id));
    info["name"] = Value::make_str(dev.name.empty() ? dev.model : dev.name);
    info["model"] = Value::make_str(dev.model);
    if (!dev.manufacturer.empty()) info["manufacturer"] = Value::make_str(dev.manufacturer);
    return info;
}

// Keep transient button presses out of retained snapshots, including reconnects.
inline json::Value device_state(const ZigbeeDevice& dev) {
    using json::Value;
    auto st = Value::make_obj();
    if (dev.has_on) st["state"] = Value::make_str(dev.on_state ? "ON" : "OFF");
    if (dev.has_brightness) st["brightness"] = Value::make_int(std::clamp(dev.brightness_pct * 254 / 100, 0, 254));
    if (dev.has_color_temp) st["color_temp"] = Value::make_int(dev.color_temp_mireds);
    if (dev.has_temp) st["temperature"] = Value::make_num(dev.temperature_c);
    if (dev.has_target_temp) st["target_temperature"] = Value::make_num(dev.target_temp_c);
    if (dev.has_hvac_mode) st["hvac_mode"] = Value::make_str(dev.hvac_mode);
    if (dev.has_humidity) st["humidity"] = Value::make_num(dev.humidity_pct);
    if (dev.has_battery) st["battery"] = Value::make_int(dev.battery_pct);
    if (dev.has_contact) st["contact"] = Value::make_bool(dev.contact);
    if (dev.has_occupancy) st["occupancy"] = Value::make_bool(dev.occupancy);
    if (dev.has_power) st["power"] = Value::make_num(dev.power_w);
    st["linkquality"] = Value::make_int(dev.lqi);
    return st;
}

// Radio and MQTT run on separate workers. Never do socket I/O in push(), and
// never coalesce two consecutive identical presses into a single state update.
class ButtonEvents {
    using Clock = std::chrono::steady_clock;
    struct Press {
        uint64_t ieee;
        std::string action;
        Clock::time_point received;
    };
    std::mutex mu_;
    std::deque<Press> queue_;
public:
    bool push(const ZigbeeDevice& dev) {
        if (!is_mqtt_button(dev) ||
            std::find(dev.reported.begin(), dev.reported.end(), "action") == dev.reported.end()) return false;
        for (const auto& trigger : kButtonTriggers) {
            if (dev.last_action != trigger.action) continue;
            std::lock_guard<std::mutex> lock(mu_);
            if (queue_.size() >= 64) queue_.pop_front();
            queue_.push_back({dev.ieee, dev.last_action, Clock::now()});
            return true;
        }
        return false;
    }

    // The publisher must send with retain=false. Discard in-flight events on
    // connection change, failure or a stalled broker instead of replaying them.
    template <typename Publisher>
    void flush(const MqttConfig& cfg, const std::vector<ZigbeeDevice>& devices, bool reconnected, Publisher publish) {
        std::deque<Press> batch;
        {
            std::lock_guard<std::mutex> lock(mu_);
            batch.swap(queue_);
        }
        if (reconnected || batch.empty()) return;
        const auto names = cfg.zigbee_mirror ? mirror_names(devices) : Topics{};
        for (const auto& press : batch) {
            if (Clock::now() - press.received > std::chrono::seconds(5)) continue;
            const auto dev = std::find_if(devices.begin(), devices.end(),
                [&](const auto& d) { return d.ieee == press.ieee; });
            if (dev == devices.end() || !is_mqtt_button(*dev)) continue;
            const auto ieee = ieee_to_hex(press.ieee);
            const auto prefix = cfg.base_topic + "/zigbee/" + ieee;
            auto state = device_state(*dev);
            state["action"] = json::Value::make_str(press.action);
            const auto payload = state.dump(-1);
            if (!publish(prefix + "/action", press.action) || !publish(prefix + "/state", payload)) return;
            if (auto it = names.find(dev->name); it != names.end() && it->second == ieee) {
                const auto mirror = "zigbee2mqtt/" + dev->name;
                if (!publish(mirror + "/action", press.action) || !publish(mirror, payload)) return;
            }
        }
    }
};

inline Topics make_topics(const MqttConfig& cfg, const std::vector<ZigbeeDevice>& devices, bool pairing) {
    using json::Value;
    const auto& base_topic = cfg.base_topic;
    const bool disc = cfg.discovery;
    Topics result;
    if (cfg.zigbee_pairing) {
        const std::string prefix = base_topic + "/zigbee/permit_join";
        result[prefix + "/state"] = pairing ? "ON" : "OFF";
        if (disc) {
            Value sw = Value::make_obj();
            sw["name"] = Value::make_str("Поиск устройств Zigbee");
            sw["uniq_id"] = Value::make_str("openstation_zb_permit_join");
            sw["stat_t"] = Value::make_str(prefix + "/state");
            sw["cmd_t"] = Value::make_str(prefix + "/set");
            sw["avty_t"] = Value::make_str(base_topic + "/availability");
            result["homeassistant/switch/openstation_zb_permit_join/config"] = sw.dump(-1);
        }
    }
    const auto names = cfg.zigbee_mirror ? mirror_names(devices) : Topics{};
    for (const auto& dev : devices) {
        const auto ieee_hex = ieee_to_hex(dev.ieee);
        std::string state_topic = base_topic + "/zigbee/" + ieee_hex + "/state";
        result[state_topic] = device_state(dev).dump(-1);
        if (auto it = names.find(dev.name); it != names.end() && it->second == ieee_hex)
            result["zigbee2mqtt/" + dev.name] = result[state_topic];

        if (disc) {
            std::string comp = (dev.category == "thermostat" || dev.has_target_temp) ? "climate"
                             : (dev.category == "light") ? "light"
                             : (dev.category == "switch" || dev.category == "plug") ? "switch"
                             : (dev.category == "motion" || dev.category == "contact") ? "binary_sensor"
                             : "sensor";
            Value cfg_j = Value::make_obj();
            cfg_j["name"] = Value::make_str(dev.name);
            cfg_j["uniq_id"] = Value::make_str("openstation_zb_" + ieee_hex);
            if (is_mqtt_button(dev)) {
                // Upgrade the pre-existing generic sensor in place. It remains
                // diagnostic only, never the source of a button automation.
                const auto id = "openstation_zb_" + ieee_hex;
                cfg_j["device"] = button_device(dev, id);
                cfg_j["name"] = Value::make_str("Link quality");
                cfg_j["entity_category"] = Value::make_str("diagnostic");
                cfg_j["stat_t"] = Value::make_str(state_topic);
                cfg_j["val_tpl"] = Value::make_str("{{ value_json.linkquality }}");
                for (const auto& trigger : kButtonTriggers) {
                    auto event = Value::make_obj();
                    event["automation_type"] = Value::make_str("trigger");
                    event["type"] = Value::make_str(trigger.type);
                    event["subtype"] = Value::make_str("button_1");
                    event["topic"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/action");
                    event["payload"] = Value::make_str(trigger.action);
                    event["device"] = cfg_j["device"];
                    result["homeassistant/device_automation/" + id + "/action_" + trigger.action + "/config"] = event.dump(-1);
                }
            } else if (comp == "climate") {
                cfg_j["mode_stat_t"] = Value::make_str(state_topic);
                cfg_j["mode_stat_tpl"] = Value::make_str("{{ 'off' if value_json.state == 'OFF' else value_json.hvac_mode | default(none) }}");
                cfg_j["mode_cmd_t"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/set_mode");
                cfg_j["temp_stat_t"] = Value::make_str(state_topic);
                cfg_j["temp_stat_tpl"] = Value::make_str("{{ value_json.target_temperature | default(none) }}");
                cfg_j["temp_cmd_t"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/set_temp");
                cfg_j["curr_temp_t"] = Value::make_str(state_topic);
                cfg_j["curr_temp_tpl"] = Value::make_str("{{ value_json.temperature }}");
                cfg_j["min_temp"] = Value::make_num(5.0);
                const bool yndx = zigbee::is_yndx_00518_device(dev.model, dev.manufacturer, dev.name);
                cfg_j["max_temp"] = Value::make_num(yndx ? 30.0 : 40.0);
                cfg_j["temp_step"] = Value::make_num(0.5);
                Value modes = Value::make_arr();
                modes.push(Value::make_str("off"));
                modes.push(Value::make_str("heat"));
                modes.push(Value::make_str("auto"));
                cfg_j["modes"] = std::move(modes);
            } else {
                cfg_j["stat_t"] = Value::make_str(state_topic);
                if (comp == "light" || comp == "switch") {
                    cfg_j["cmd_t"] = Value::make_str(base_topic + "/zigbee/" + ieee_hex + "/set");
                    if (comp == "light") {
                        cfg_j["schema"] = Value::make_str("json");
                        cfg_j["brightness"] = Value::make_bool(dev.has_brightness);
                        cfg_j["brightness_scale"] = Value::make_int(254);
                    } else {
                        cfg_j["val_tpl"] = Value::make_str("{{ value_json.state }}");
                    }
                } else if (comp == "sensor" && dev.has_temp) {
                    cfg_j["dev_cla"] = Value::make_str("temperature");
                    cfg_j["unit_of_meas"] = Value::make_str("°C");
                    cfg_j["val_tpl"] = Value::make_str("{{ value_json.temperature }}");
                } else if (comp == "sensor" && dev.has_humidity) {
                    cfg_j["dev_cla"] = Value::make_str("humidity");
                    cfg_j["unit_of_meas"] = Value::make_str("%");
                    cfg_j["val_tpl"] = Value::make_str("{{ value_json.humidity }}");
                } else if (dev.has_contact) {
                    cfg_j["dev_cla"] = Value::make_str("door");
                    cfg_j["val_tpl"] = Value::make_str("{{ 'OFF' if value_json.contact else 'ON' }}");
                } else if (dev.has_occupancy) {
                    cfg_j["dev_cla"] = Value::make_str("motion");
                    cfg_j["val_tpl"] = Value::make_str("{{ 'ON' if value_json.occupancy else 'OFF' }}");
                }
            }
            cfg_j["avty_t"] = Value::make_str(base_topic + "/availability");
            result["homeassistant/" + comp + "/openstation_zb_" + ieee_hex + "/config"] = cfg_j.dump(-1);
            if (dev.has_battery) {
                Value bj = Value::make_obj();
                bj["name"] = Value::make_str(dev.name + " Battery");
                if (cfg_j.get("device")) bj["device"] = cfg_j["device"];
                bj["uniq_id"] = Value::make_str("openstation_zb_" + ieee_hex + "_bat");
                bj["stat_t"] = Value::make_str(state_topic);
                bj["dev_cla"] = Value::make_str("battery");
                bj["unit_of_meas"] = Value::make_str("%");
                bj["val_tpl"] = Value::make_str("{{ value_json.battery }}");
                bj["avty_t"] = Value::make_str(base_topic + "/availability");
                result["homeassistant/sensor/openstation_zb_" + ieee_hex + "_bat/config"] = bj.dump(-1);
            }
        }
    }
    return result;
}

} // namespace openstation::zigbee
