#include "hw/alsa_mixer.hpp"
#include "config.hpp"
#include "hw/alsa_card_discovery.hpp"
#include "hw/misc_repair.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#include <unistd.h>

namespace openstation {

namespace {
bool write_sysfs(const char* path, const char* val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return false;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return n > 0;
}

int read_hardware_revision() {
#if defined(__ANDROID__)
    char buf[PROP_VALUE_MAX] {};
    if (__system_property_get("ro.boot.hardware.revision", buf) > 0) {
        return std::atoi(buf);
    }
#endif
    return 0;
}
} // namespace

AlsaMixer::~AlsaMixer() {
    close();
}

void AlsaMixer::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    card_index_ = -1;
    hw_card_present_ = false;
}

bool AlsaMixer::init(int card) {
    const int rev = read_hardware_revision();
    const auto probe = hw::probe_live_asound();

    int target_card = card;
    std::string found_id;
    bool found_hw = false;
    if (card < 0) {
        if (probe.hw_card) {
            target_card = probe.hw_card->index;
            found_id = probe.hw_card->id;
            found_hw = true;
        }
    } else {
        target_card = card;
        for (const auto& c : probe.cards) {
            if (c.index == card) {
                found_id = c.id;
                found_hw = !hw::is_loopback_card_id(c.id) && !hw::is_loopback_card_id(c.name);
                break;
            }
        }
        if (probe.cards.empty()) {
            found_hw = true; // /proc/asound/cards unreadable fallback
        }
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    hw_revision_ = rev;
    cards_summary_ = probe.cards_summary;
    card_id_ = found_id;
    hw_card_present_ = false;
    card_index_ = -1;
    codec_family_ = "unknown";

    if (target_card < 0 || !found_hw) {
        if (probe.cards.empty()) {
            LOGW("AlsaMixer", "No ALSA sound cards registered in /proc/asound/cards (hw_revision=%d)", hw_revision_);
        } else {
            LOGW("AlsaMixer", "No AMLAUGESOUND hardware card found (cards=%s, hw_revision=%d); refusing virtual Loopback card",
                 cards_summary_.c_str(), hw_revision_);
        }
        return false;
    }

    char dev[64];
    snprintf(dev, sizeof(dev), "/dev/snd/controlC%d", target_card);
    fd_ = open(dev, O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        LOGE("AlsaMixer", "Failed to open %s (%s): %s", dev, found_id.c_str(), strerror(errno));
        return false;
    }
    if (!refresh_controls()) {
        LOGE("AlsaMixer", "Failed to enumerate mixer controls on %s", dev);
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    card_index_ = target_card;
    hw_card_present_ = true;
    // Bound chips are stronger evidence than aliases exposed by mixed vendor kernels.
    const auto amps = hw::detail::scan_i2c_audio(hw::MiscPaths{});
    if (amps.tas_bound && !amps.sy_bound &&
        (controls_.count("Tweeters DSP Playback Volume") || controls_.count("Woofer DSP Playback Volume"))) {
        codec_family_ = "ti_tas5825";
    } else if (controls_.count("Woofer Master Playback Volume") || controls_.count("Tweeters Master Playback Volume")) {
        codec_family_ = "sy6045s";
    } else if (controls_.count("Tweeters DSP Playback Volume") || controls_.count("Woofer DSP Playback Volume") ||
               controls_.count("Headphone HPA Volume")) {
        codec_family_ = "ti_tas5825";
    }
    LOGI("AlsaMixer", "Opened %s (id=%s, %zu controls, codec=%s, cards=%s, hw_revision=%d)",
         dev, found_id.empty() ? "?" : found_id.c_str(), controls_.size(),
         codec_family_.c_str(), cards_summary_.c_str(), hw_revision_);
    return true;
}

bool AlsaMixer::is_open() const {
    std::lock_guard<std::mutex> lk(mu_);
    return fd_ >= 0 && hw_card_present_;
}

bool AlsaMixer::hw_card_present() const {
    std::lock_guard<std::mutex> lk(mu_);
    return hw_card_present_;
}

int AlsaMixer::card_index() const {
    std::lock_guard<std::mutex> lk(mu_);
    return card_index_;
}

int AlsaMixer::hw_revision() const {
    std::lock_guard<std::mutex> lk(mu_);
    return hw_revision_;
}

std::string AlsaMixer::card_id() const {
    std::lock_guard<std::mutex> lk(mu_);
    return card_id_;
}

std::string AlsaMixer::cards_summary() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cards_summary_;
}

std::string AlsaMixer::codec_family() const {
    std::lock_guard<std::mutex> lk(mu_);
    return codec_family_;
}

bool AlsaMixer::refresh_controls() {
    controls_.clear();
    struct snd_ctl_elem_list elist {};
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_LIST, &elist) < 0) {
        return false;
    }
    if (elist.count == 0) return true;
    std::vector<struct snd_ctl_elem_id> ids(elist.count);
    elist.offset = 0;
    elist.space = elist.count;
    elist.pids = ids.data();
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_LIST, &elist) < 0) {
        return false;
    }

    for (unsigned int i = 0; i < elist.used; ++i) {
        struct snd_ctl_elem_info info {};
        info.id = ids[i];
        if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) continue;

        MixerControlMeta meta;
        meta.numid = info.id.numid;
        meta.name = reinterpret_cast<const char*>(info.id.name);
        meta.type = info.type;
        meta.count = info.count;
        if (info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
            meta.min_val = info.value.integer.min;
            meta.max_val = info.value.integer.max;
        } else if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) {
            meta.min_val = 0;
            meta.max_val = 1;
        } else if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
            unsigned int items = info.value.enumerated.items;
            meta.min_val = 0;
            meta.max_val = items > 0 ? static_cast<long>(items - 1) : 0;
            for (unsigned int e = 0; e < items; ++e) {
                info.value.enumerated.item = e;
                if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0) {
                    meta.enum_names.emplace_back(info.value.enumerated.name);
                } else {
                    meta.enum_names.emplace_back("");
                }
            }
        }
        controls_[meta.name] = std::move(meta);
    }
    return true;
}

bool AlsaMixer::get_int(const std::string& name, long& out, int idx) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end()) return false;
    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    if (idx < 0 || static_cast<unsigned int>(idx) >= it->second.count || idx >= 128) return false;
    out = val.value.integer.value[idx];
    return true;
}

bool AlsaMixer::set_int(const std::string& name, long value, int idx) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end()) return false;
    long lo = std::min(it->second.min_val, it->second.max_val);
    long hi = std::max(it->second.min_val, it->second.max_val);
    if (value < lo) value = lo;
    if (value > hi) value = hi;

    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    if (idx < 0) {
        for (unsigned int i = 0; i < it->second.count && i < 128; ++i) {
            val.value.integer.value[i] = value;
        }
    } else {
        if (static_cast<unsigned int>(idx) >= it->second.count || idx >= 128) return false;
        val.value.integer.value[idx] = value;
    }
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0) {
        LOGW("AlsaMixer", "Failed to set %s=%ld: %s", name.c_str(), value, strerror(errno));
        return false;
    }
    return true;
}

bool AlsaMixer::get_bool(const std::string& name, bool& out) {
    long v = 0;
    if (!get_int(name, v, 0)) return false;
    out = (v != 0);
    return true;
}

bool AlsaMixer::set_bool(const std::string& name, bool value) {
    return set_int(name, value ? 1 : 0, -1);
}

bool AlsaMixer::get_enum(const std::string& name, std::string& out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end() || it->second.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) return false;
    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    unsigned int idx = val.value.enumerated.item[0];
    if (idx < it->second.enum_names.size()) {
        out = it->second.enum_names[idx];
        return true;
    }
    return false;
}

bool AlsaMixer::set_enum_idx(const std::string& name, unsigned int idx) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end() || it->second.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) return false;
    if (idx >= it->second.enum_names.size()) return false;
    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    val.value.enumerated.item[0] = idx;
    return ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) == 0;
}

bool AlsaMixer::set_enum(const std::string& name, const std::string& choice) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end() || it->second.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) return false;
    for (unsigned int i = 0; i < it->second.enum_names.size(); ++i) {
        if (it->second.enum_names[i] == choice) {
            struct snd_ctl_elem_value val {};
            val.id.numid = it->second.numid;
            val.value.enumerated.item[0] = i;
            return ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) == 0;
        }
    }
    return false;
}

bool AlsaMixer::apply_output_route(const std::string& route, bool hp_plugged, bool muted) {
    if (!is_open()) return false;
    const bool hdmi_on = route == "hdmi" || (AudioConfig::hdmi_max && route == "both");
    bool spk_on = true;
    bool hp_on = false;
    if (route == "speakers") {
        spk_on = true;
        hp_on = false;
    } else if (route == "headphones") {
        spk_on = false;
        hp_on = true;
    } else if (route == "both") {
        spk_on = true;
        hp_on = !hdmi_on;
    } else if (hdmi_on) {
        spk_on = false;
        hp_on = false;
    } else {
        // "auto": follow physical 3.5mm jack switch
        spk_on = !hp_plugged;
        hp_on = hp_plugged;
    }

    // STBY Switch On = standby/muted, Off = active
    bool ok = true;
    bool cur_b = false;
    if (get_bool("Woofer STBY Switch", cur_b)) ok &= set_bool("Woofer STBY Switch", !spk_on);
    if (get_bool("Tweeters STBY Switch", cur_b)) ok &= set_bool("Tweeters STBY Switch", !spk_on);
    if (get_bool("Woofer Master Playback Switch", cur_b)) ok &= set_bool("Woofer Master Playback Switch", spk_on && !muted);
    if (get_bool("Tweeters Master Playback Switch", cur_b)) ok &= set_bool("Tweeters Master Playback Switch", spk_on && !muted);
    if (get_bool("Headphone Headphone Switch", cur_b)) ok &= set_bool("Headphone Headphone Switch", hp_on && !muted);
    // Early TI PCM1774 boards (rev <= 2) invert mute polarity: 0 = unmuted, 1 = muted.
    bool hpa_mute_cur = false;
    if (get_bool("Headphone HPA Mute Switch", hpa_mute_cur)) {
        ok &= set_bool("Headphone HPA Mute Switch", !(hp_on && !muted));
    }

    // Some vendor builds expose an ALSA HDMI mute switch; others route HDMI
    // strictly through Android AudioPolicy. Never address by numeric index.
    bool hdmi_mute_cur = false;
    if (get_bool("Audio hdmi-out mute", hdmi_mute_cur)) {
        ok &= set_bool("Audio hdmi-out mute", !hdmi_on || muted);
    }
    const char* lb_src = loopback_source_for_revision(route == "hdmi", hw_revision());
    if (!set_enum("Loopback tmdin lb source", lb_src)) {
        LOGW("AlsaMixer", "Unable to select %s loopback reference", lb_src);
        ok = false;
    }

    LOGI("AlsaMixer", "Applied route '%s' (hp_plugged=%d, muted=%d -> spk=%d hp=%d hdmi=%d lb=%s ok=%d)",
         route.c_str(), hp_plugged ? 1 : 0, muted ? 1 : 0,
         spk_on ? 1 : 0, hp_on ? 1 : 0, hdmi_on ? 1 : 0, lb_src, ok ? 1 : 0);
    return ok;
}

bool AlsaMixer::reload_amp_defaults() {
    bool a = write_sysfs("/tmp/amp_woofer_default_settings", "1\n");
    bool b = write_sysfs("/tmp/amp_mihi_default_settings", "1\n");
    LOGI("AlsaMixer", "Reloaded SY6045S factory defaults: woofer=%d tweeters=%d", a ? 1 : 0, b ? 1 : 0);
    return a || b;
}

json::Value AlsaMixer::get_status_json() {
    using json::Value;
    Value obj = Value::make_obj();
    long v = 0;
    bool b = false;
    std::string e;

    obj["cardReady"] = Value::make_bool(is_open());
    obj["hwCardPresent"] = Value::make_bool(hw_card_present());
    obj["cardIndex"] = Value::make_int(card_index());
    obj["cardId"] = Value::make_str(card_id());
    obj["cardsSummary"] = Value::make_str(cards_summary());
    obj["codecFamily"] = Value::make_str(codec_family());
    obj["hwRevision"] = Value::make_int(hw_revision());
    if (get_int("Woofer Master Playback Volume", v) || get_int("Woofer DSP Playback Volume", v)) obj["wooferVolume"] = Value::make_int(v);
    if (get_int("Tweeters Master Playback Volume", v) || get_int("Tweeters DSP Playback Volume", v)) obj["tweetersVolume"] = Value::make_int(v);
    if (get_int("Headphone DAC Playback Volume", v) || get_int("Headphone HPA Volume", v)) obj["headphoneVolume"] = Value::make_int(v);
    if (get_bool("Woofer Master Playback Switch", b)) obj["wooferSwitch"] = Value::make_bool(b);
    if (get_bool("Tweeters Master Playback Switch", b)) obj["tweetersSwitch"] = Value::make_bool(b);
    if (get_bool("Woofer STBY Switch", b)) obj["wooferStandby"] = Value::make_bool(b);
    if (get_bool("Tweeters STBY Switch", b)) obj["tweetersStandby"] = Value::make_bool(b);
    if (get_bool("Woofer EQ Switch", b)) obj["wooferEq"] = Value::make_bool(b);
    if (get_bool("Woofer DRC Switch", b)) obj["wooferDrc"] = Value::make_bool(b);
    if (get_bool("Tweeters EQ Switch", b)) obj["tweetersEq"] = Value::make_bool(b);
    if (get_bool("Tweeters DRC Switch", b)) obj["tweetersDrc"] = Value::make_bool(b);
    if (get_bool("Headphone Headphone Switch", b)) obj["headphoneSwitch"] = Value::make_bool(b);
    if (get_bool("Headphones Jack", b)) obj["headphonesJack"] = Value::make_bool(b);
    if (get_int("PDM HCIC shift gain (~ 6dB * value)", v)) obj["pdmGain"] = Value::make_int(v);
    if (get_enum("PDM Filter Mode", e)) obj["pdmFilter"] = Value::make_str(e);
    if (get_enum("Loopback Enable", e)) obj["loopbackEnable"] = Value::make_str(e);
    return obj;
}

} // namespace openstation
