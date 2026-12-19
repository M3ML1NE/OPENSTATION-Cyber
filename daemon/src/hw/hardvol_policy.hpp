#pragma once

#include "config.hpp"
#include "hw/alsa_mixer.hpp"
#include "hw/hardvol_curves.hpp"
#include "hw/misc_repair.hpp"
#include "utils/json_min.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace openstation {

struct MiscRepairUiState {
    std::mutex mu;
    hw::MiscRepairReport report;
    bool initialized = false;
    bool dismissed = false;
    bool flashing = false;
    std::string flash_status;
    std::string flash_error;
};

extern MiscRepairUiState g_misc_repair_state;

void repair_wireless_hardware_if_needed();
bool repair_jtag_audio_conflict_if_needed();
hw::MiscRepairReport refresh_misc_repair_status(bool allow_power_up);
json::Value build_misc_repair_json(int64_t uptime_sec);
void startup_misc_and_wireless_hardware();

bool ensure_hardvol_passthrough_active(AlsaMixer& mixer);
bool ensure_hwcomposer_video_scaling_fix_active();
// True when /vendor/etc/device_volume_tables.xml carries OpenStation's flat 0 dB curve.
bool android_flat_volume_curve_active();
// Quiet low end of the volume curve ("Плавная громкость" plugin); thread-safe.
void set_quiet_low_end(const QuietLowEnd& q);
QuietLowEnd get_quiet_low_end();
// SY6045S Ch1/Ch2 register for `pct`: `base_reg` plus the channel share of the quiet low end.
int sy6045s_channel_reg_for_pct(int base_reg, int pct);
// Master/DSP and headphone registers for `pct` (trims + quiet low end). `split_to_channels`: SY6045S
// boards put half of the quiet low end on the Ch1/Ch2 volume (see sy6045s_channel_reg_for_pct).
void compute_amp_curve(int pct, const AudioConfig& acfg, int& out_woo, int& out_twe, int& out_hp,
                       bool split_to_channels);
bool read_android_setting_from_xml(const std::string& xml, const std::string& key, int& out_val);
void probe_android_stream_music(const std::string& route, bool hp_plugged, int& out_pct, int& out_max);

} // namespace openstation
