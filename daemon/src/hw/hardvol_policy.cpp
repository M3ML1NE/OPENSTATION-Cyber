#include "hw/hardvol_policy.hpp"

#include "hw/alsa_card_discovery.hpp"
#include "hw/hwcomposer_patch.hpp"
#include "hw/rtw_sdio_heal.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <mbedtls/sha256.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <net/if.h>
#include <sys/klog.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace openstation {

MiscRepairUiState g_misc_repair_state;

namespace {

// Serializes everything that may pulse /vendor/bin/wifi_power or reload Wi-Fi modules
// (misc diagnosis with power-up, wireless repair, RTL8822ES self-heal) across daemon threads.
std::mutex g_wireless_hw_mu;

constexpr const char* kRtwHealStatePath = "/data/local/openstation/.rtw_heal_state";

std::string read_text_head(const char* path, size_t max_bytes = 4096) {
    std::string out;
    if (FILE* f = fopen(path, "rb")) {
        char buf[1024];
        size_t n = 0;
        while (out.size() < max_bytes && (n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        fclose(f);
    }
    return out;
}

std::string read_kernel_log() {
    int size = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, nullptr, 0);
    if (size <= 0 || size > (16 << 20)) size = 1 << 20;
    std::string buf(static_cast<size_t>(size), '\0');
    const int n = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, buf.data(), size);
    if (n <= 0) return {};
    buf.resize(static_cast<size_t>(n));
    return buf;
}

double kernel_uptime_s() {
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

bool kernel_module_loaded(const std::string& name) {
    const std::string mods = "\n" + read_text_head("/proc/modules", 256 * 1024);
    return mods.find("\n" + name + " ") != std::string::npos;
}

std::string current_boot_id() {
    std::string id = read_text_head("/proc/sys/kernel/random/boot_id", 128);
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' ')) id.pop_back();
    return id;
}

// Survives openstationd restarts (OTA, crash) within one boot so stale log lines never re-trigger.
void load_rtw_heal_state(const std::string& boot_id, int& heals, double& healed_at) {
    heals = 0;
    healed_at = -1.0;
    char id[128] = {0};
    int h = 0;
    double at = -1.0;
    const std::string raw = read_text_head(kRtwHealStatePath, 256);
    if (!boot_id.empty() && std::sscanf(raw.c_str(), "%127s %d %lf", id, &h, &at) == 3 && boot_id == id) {
        heals = h;
        healed_at = at;
    }
}

void save_rtw_heal_state(const std::string& boot_id, int heals, double healed_at) {
    if (boot_id.empty()) return;
    char line[256];
    std::snprintf(line, sizeof(line), "%s %d %.3f\n", boot_id.c_str(), heals, healed_at);
    write_text_file_atomic(kRtwHealStatePath, line);
}

hw::RtwHealInputs probe_rtw_state() {
    hw::RtwHealInputs in;
    in.realtek_chip = (hw::detail::scan_buses_once(hw::MiscPaths{}) == hw::WirelessChip::Realtek);
    in.driver_loaded = kernel_module_loaded("88x2es");
    struct stat st {};
    in.wlan0_present = (::stat("/sys/class/net/wlan0", &st) == 0);
    if (in.wlan0_present) {
        const unsigned long flags = std::strtoul(read_text_head("/sys/class/net/wlan0/flags", 64).c_str(), nullptr, 16);
        in.wlan0_up = (flags & IFF_UP) != 0;
    }
    in.last_surprise_ts = hw::last_rtw_surprise_removal_ts(read_kernel_log());
    return in;
}

// RTL8822ES (00053 Realtek) watchdog: if 88x2es lost its SDIO chip during boot (bSurpriseRemoved),
// do the verified clean reload. Polls for a few minutes after start; no-op on Intel/Unisoc boards.
void watch_realtek_sdio_health() {
    if (hw::detail::scan_buses_once(hw::MiscPaths{}) != hw::WirelessChip::Realtek) return;

    const std::string boot_id = current_boot_id();
    int heals = 0;
    double healed_at = -1.0;
    load_rtw_heal_state(boot_id, heals, healed_at);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(4);
    while (!g_stop.load() && std::chrono::steady_clock::now() < deadline && heals < hw::kRtwMaxHealsPerBoot) {
        if (!file_exists_plain("/data/local/openstation/ota_apply.sh")) {
            hw::RtwHealInputs in = probe_rtw_state();
            in.heals_done = heals;
            in.healed_at_ts = healed_at;
            if (hw::rtw_sdio_needs_heal(in)) {
                std::lock_guard<std::mutex> lk(g_wireless_hw_mu);
                ++heals;
                healed_at = kernel_uptime_s();
                save_rtw_heal_state(boot_id, heals, healed_at);
                LOGW("Hardware",
                     "RTL8822ES lost its SDIO chip (bSurpriseRemoved at %.1fs, wlan0=%d up=%d); clean reload #%d",
                     in.last_surprise_ts, in.wlan0_present ? 1 : 0, in.wlan0_up ? 1 : 0, heals);
                const ShellResult sr = run_shell_with_timeout(hw::realtek_clean_reload_sh(), 45, 1024);
                LOGI("Hardware", "RTL8822ES clean reload finished (rc=%d, out=%s)",
                     sr.exit_code, trim_ws_copy(sr.output).c_str());
            }
        }
        for (int i = 0; i < 20 && !g_stop.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
}

}  // namespace

void repair_wireless_hardware_if_needed() {
    std::lock_guard<std::mutex> hw_lk(g_wireless_hw_mu);
    auto path_exists = [](const char* p) {
        struct stat st {};
        return ::stat(p, &st) == 0;
    };
    auto svc_state = [](const char* name) {
        char buf[PROP_VALUE_MAX] = {0};
        __system_property_get(name, buf);
        std::string s(buf);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        return s;
    };

    const auto chip = hw::detect_wireless_chip(hw::MiscPaths{}, /*try_wifi_power=*/true);
    if (chip == hw::WirelessChip::Unknown) return;

    const bool had_wlan0 = path_exists("/sys/class/net/wlan0");
    const bool had_hci0 = path_exists("/sys/class/bluetooth/hci0");
    const bool had_tty_bt0 = path_exists("/dev/ttyBT0");
    const bool had_tty_s1 = path_exists("/dev/ttyS1");
    const bool had_btlinux = (svc_state("init.svc.btlinux-1.0") == "running");
    const bool had_vendor_bt = (svc_state("init.svc.vendor.bluetooth-1-0") == "running");

    if (chip == hw::WirelessChip::Intel) {
        if (had_wlan0 && had_hci0 && had_btlinux && !had_vendor_bt) return;

        LOGW("Hardware", "Repairing Intel wireless stack (wlan0=%d hci0=%d btlinux=%d vendor_bt=%d)",
             had_wlan0 ? 1 : 0, had_hci0 ? 1 : 0, had_btlinux ? 1 : 0, had_vendor_bt ? 1 : 0);

        const char* repair_sh =
            "if [ \"$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\\r\\n')\" = \"running\" ]; then stop vendor.bluetooth-1-0 2>/dev/null || true; fi; "
            "for g in 482 493; do "
            "  [ -d /sys/class/gpio/gpio$g ] || echo $g > /sys/class/gpio/export 2>/dev/null || true; "
            "  [ -w /sys/class/gpio/gpio$g/direction ] && echo high > /sys/class/gpio/gpio$g/direction 2>/dev/null || true; "
            "done; "
            "for m in /vendor/lib/modules/btintel.ko /vendor/lib/modules/btusb.ko "
            "  /vendor/lib/backported_iwlwifi/compat.ko /vendor/lib/backported_iwlwifi/cfg80211.ko "
            "  /vendor/lib/backported_iwlwifi/mac80211.ko /vendor/lib/backported_iwlwifi/iwlwifi.ko "
            "  /vendor/lib/backported_iwlwifi/iwlmvm.ko; do "
            "  b=$(basename \"$m\" .ko); "
            "  [ -f \"$m\" ] && ! grep -q \"^${b} \" /proc/modules 2>/dev/null && insmod \"$m\" 2>/dev/null || true; "
            "done; "
            "i=0; while [ $i -lt 20 ] && { [ ! -e /sys/class/bluetooth/hci0 ] || [ ! -d /sys/class/net/wlan0 ]; }; do i=$((i+1)); sleep 0.1; done; "
            "if [ \"$(getprop init.svc.btlinux-1.0 | tr -d '\\r\\n')\" != \"running\" ]; then start btlinux-1.0 2>/dev/null || true; fi";

        int status = std::system(repair_sh);
        (void)status;

        if (!had_wlan0 && path_exists("/sys/class/net/wlan0")) {
            std::system("/system/bin/svc wifi disable >/dev/null 2>&1; sleep 0.6; /system/bin/svc wifi enable >/dev/null 2>&1");
            LOGI("Hardware", "Intel wlan0 restored and Wi-Fi service refreshed");
        }
        if ((!had_btlinux || had_vendor_bt || !had_hci0) && path_exists("/sys/class/bluetooth/hci0")) {
            std::system("/system/bin/svc bluetooth disable >/dev/null 2>&1; sleep 0.6; /system/bin/svc bluetooth enable >/dev/null 2>&1");
            LOGI("Hardware", "Intel BT HAL (btlinux-1.0) restored and Bluetooth service refreshed");
        }
        return;
    }

    if (chip == hw::WirelessChip::Realtek) {
        if (had_wlan0 && !had_btlinux && had_vendor_bt && had_tty_s1) return;

        LOGW("Hardware", "Repairing Realtek RTL8822ES wireless stack (wlan0=%d ttyS1=%d btlinux=%d vendor_bt=%d)",
             had_wlan0 ? 1 : 0, had_tty_s1 ? 1 : 0, had_btlinux ? 1 : 0, had_vendor_bt ? 1 : 0);

        // RTL8822ES needs a clean off->on reset before insmod 88x2es.ko if wlan0 failed to probe,
        // and must NEVER receive a redundant wifi_power 1 pulse while wlan0/88x2es is already active.
        // After the pulse the SDIO card must re-enumerate and settle before 88x2es probes it,
        // otherwise the driver loses the chip (bSurpriseRemoved) and wlan0 stays dead.
        std::string repair_sh =
            "if [ \"$(getprop init.svc.btlinux-1.0 | tr -d '\\r\\n')\" = \"running\" ]; then stop btlinux-1.0 2>/dev/null || true; fi; ";
        if (!had_wlan0) {
            repair_sh +=
                "if grep -q '^88x2es ' /proc/modules 2>/dev/null; then rmmod 88x2es 2>/dev/null || true; sleep 1; fi; "
                "if [ -x /vendor/bin/wifi_power ] && ! grep -q '^88x2es ' /proc/modules 2>/dev/null; then "
                "/vendor/bin/wifi_power 0 >/dev/null 2>&1 || true; sleep 1; /vendor/bin/wifi_power 1 >/dev/null 2>&1 || true; " +
                hw::realtek_wait_sdio_sh() + "fi; "
                "for m in /vendor/lib/modules/cfg80211.ko /vendor/lib/modules/mac80211.ko /vendor/lib/modules/88x2es.ko; do "
                "  b=$(basename \"$m\" .ko); "
                "  [ -f \"$m\" ] && ! grep -q \"^${b} \" /proc/modules 2>/dev/null && insmod \"$m\" 2>/dev/null || true; "
                "done; "
                "i=0; while [ $i -lt 20 ] && [ ! -d /sys/class/net/wlan0 ]; do i=$((i+1)); sleep 0.1; done; ";
        }
        repair_sh +=
            "[ -e /dev/ttyS1 ] && chown bluetooth:bluetooth /dev/ttyS1 2>/dev/null && chmod 0660 /dev/ttyS1 2>/dev/null || true; "
            "if [ \"$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\\r\\n')\" != \"running\" ]; then start vendor.bluetooth-1-0 2>/dev/null || true; fi";

        int status = std::system(repair_sh.c_str());
        (void)status;

        if (!had_wlan0 && path_exists("/sys/class/net/wlan0")) {
            std::system("/system/bin/svc wifi disable >/dev/null 2>&1; sleep 0.6; /system/bin/svc wifi enable >/dev/null 2>&1");
            LOGI("Hardware", "Realtek wlan0 restored and Wi-Fi service refreshed");
        }
        if ((had_btlinux || !had_vendor_bt) && path_exists("/dev/ttyS1")) {
            std::system("/system/bin/svc bluetooth disable >/dev/null 2>&1; sleep 0.6; /system/bin/svc bluetooth enable >/dev/null 2>&1");
            LOGI("Hardware", "Realtek BT HAL (vendor.bluetooth-1-0) restored and Bluetooth service refreshed");
        }
        return;
    }

    if (chip == hw::WirelessChip::Unisoc) {
        if (had_wlan0 && had_tty_bt0 && !had_btlinux && had_vendor_bt) return;

        LOGW("Hardware", "Repairing Unisoc UWE5621 wireless stack (wlan0=%d ttyBT0=%d btlinux=%d vendor_bt=%d)",
             had_wlan0 ? 1 : 0, had_tty_bt0 ? 1 : 0, had_btlinux ? 1 : 0, had_vendor_bt ? 1 : 0);

        const char* repair_sh =
            "if [ \"$(getprop init.svc.btlinux-1.0 | tr -d '\\r\\n')\" = \"running\" ]; then stop btlinux-1.0 2>/dev/null || true; fi; "
            "[ -x /vendor/bin/wifi_power ] && /vendor/bin/wifi_power 1 >/dev/null 2>&1 || true; "
            "for m in /vendor/lib/modules/cfg80211.ko /vendor/lib/modules/mac80211.ko "
            "  /vendor/lib/modules/uwe5621_bsp_sdio.ko /vendor/lib/modules/sprdwl_ng.ko /vendor/lib/modules/sprdbt_tty.ko; do "
            "  b=$(basename \"$m\" .ko); "
            "  [ -f \"$m\" ] && ! grep -q \"^${b} \" /proc/modules 2>/dev/null && insmod \"$m\" 2>/dev/null || true; "
            "done; "
            "i=0; while [ $i -lt 15 ] && { [ ! -d /sys/class/net/wlan0 ] || [ ! -e /dev/ttyBT0 ]; }; do i=$((i+1)); sleep 0.1; done; "
            "chown bluetooth:bluetooth /dev/ttyBT0 /dev/ttyBT1 /sys/class/rfkill/rfkill1/state /sys/class/rfkill/rfkill1/type /proc/bluetooth/sleep/btwrite 2>/dev/null || true; "
            "if [ \"$(getprop init.svc.vendor.bluetooth-1-0 | tr -d '\\r\\n')\" != \"running\" ]; then start vendor.bluetooth-1-0 2>/dev/null || true; fi";

        int status = std::system(repair_sh);
        (void)status;

        if (!had_wlan0 && path_exists("/sys/class/net/wlan0")) {
            std::system("/system/bin/svc wifi disable >/dev/null 2>&1; sleep 0.6; /system/bin/svc wifi enable >/dev/null 2>&1");
            LOGI("Hardware", "Unisoc wlan0 restored and Wi-Fi service refreshed");
        }
        if ((had_btlinux || !had_tty_bt0 || !had_vendor_bt) && path_exists("/dev/ttyBT0")) {
            std::system("/system/bin/svc bluetooth disable >/dev/null 2>&1; sleep 0.6; /system/bin/svc bluetooth enable >/dev/null 2>&1");
            LOGI("Hardware", "Unisoc BT HAL (vendor.bluetooth-1-0) restored and Bluetooth service refreshed");
        }
    }
}

hw::MiscRepairReport refresh_misc_repair_status(bool allow_power_up) {
    hw::MiscRepairReport rep;
    {
        std::lock_guard<std::mutex> hw_lk(g_wireless_hw_mu);
        rep = hw::diagnose_misc_status(hw::MiscPaths{}, allow_power_up);
    }
    std::lock_guard<std::mutex> lk(g_misc_repair_state.mu);
    if (!g_misc_repair_state.flashing) {
        g_misc_repair_state.report = rep;
        g_misc_repair_state.initialized = true;
    }
    return g_misc_repair_state.report;
}

json::Value build_misc_repair_json(int64_t uptime_sec) {
    using json::Value;
    hw::MiscRepairReport rep;
    bool init = false;
    bool dismissed = false;
    bool flashing = false;
    std::string flash_status;
    std::string flash_error;
    {
        std::lock_guard<std::mutex> lk(g_misc_repair_state.mu);
        rep = g_misc_repair_state.report;
        init = g_misc_repair_state.initialized;
        dismissed = g_misc_repair_state.dismissed;
        flashing = g_misc_repair_state.flashing;
        flash_status = g_misc_repair_state.flash_status;
        flash_error = g_misc_repair_state.flash_error;
    }
    const bool show_popup =
        init && rep.needs_repair && !dismissed && !flashing &&
        (flash_status != "flashed_rebooting") &&
        (uptime_sec >= 12) &&
        (rep.chip == hw::WirelessChip::Unknown ||
         rep.reboot_suppressed_by_guard ||
         !rep.wifi_ok || !rep.bt_ok || !rep.dt_matches);
    Value mr = Value::make_obj();
    mr["initialized"] = Value::make_bool(init);
    mr["wifiOk"] = Value::make_bool(rep.wifi_ok);
    mr["btOk"] = Value::make_bool(rep.bt_ok);
    mr["dtMatches"] = Value::make_bool(rep.dt_matches);
    mr["needsRepair"] = Value::make_bool(rep.needs_repair);
    mr["showPopup"] = Value::make_bool(show_popup);
    mr["dismissed"] = Value::make_bool(dismissed);
    mr["flashing"] = Value::make_bool(flashing);
    mr["chip"] = Value::make_str(hw::chip_name(rep.chip));
    mr["currentDtId"] = Value::make_str(rep.current_dt_id);
    mr["loadedDtId"] = Value::make_str(rep.loaded_dt_id);
    mr["tiAudio"] = Value::make_bool(rep.ti_audio);
    mr["targetDtId"] = Value::make_str(rep.target_dt_id);
    mr["currentRevision"] = Value::make_str(rep.current_revision);
    mr["recommendedRevision"] = Value::make_str(rep.recommended_revision);
    mr["currentMiscRevision"] = Value::make_str(rep.current_misc_revision);
    mr["miscKind"] = Value::make_str(rep.misc_kind);
    mr["miscReadable"] = Value::make_bool(rep.misc_readable);
    mr["restoreDtId"] = Value::make_str(rep.restore_dt_id);
    mr["restoreRevision"] = Value::make_str(hw::revision_id_for_target(hw::saved_misc_target(rep.restore_dt_id)));
    mr["restoreFromImage"] = Value::make_bool(rep.restore_from_image);
    mr["legacySerial"] = Value::make_str(rep.legacy_misc_serial);
    mr["blockDevice"] = Value::make_str(rep.block_device);
    mr["flashStatus"] = Value::make_str(flash_status);
    mr["flashError"] = Value::make_str(flash_error);
    mr["detail"] = Value::make_str(rep.detail);
    return mr;
}

void startup_misc_and_wireless_hardware() {
    for (int wait_i = 0; wait_i < 90 && !g_stop.load(); ++wait_i) {
        const bool ota_busy = file_exists_plain("/data/local/openstation/ota_apply.sh");
        char boot[PROP_VALUE_MAX] {};
        __system_property_get("sys.boot_completed", boot);
        if (!ota_busy && strcmp(boot, "1") == 0) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    for (int settle_i = 0; settle_i < 10 && !g_stop.load(); ++settle_i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (g_stop.load()) return;

    refresh_misc_repair_status(/*allow_power_up=*/true);
    repair_wireless_hardware_if_needed();
    auto rep = refresh_misc_repair_status(/*allow_power_up=*/false);
    if (rep.needs_repair) {
        LOGW("Hardware",
             "Wireless hardware check flagged mismatch/failure (wifi=%d bt=%d dt_match=%d chip=%s cur_dt=%s rec_rev=%s); auto-flash disabled, awaiting UI/manual action if needed",
             rep.wifi_ok ? 1 : 0, rep.bt_ok ? 1 : 0, rep.dt_matches ? 1 : 0,
             hw::chip_name(rep.chip), rep.current_dt_id.c_str(), rep.recommended_revision.c_str());
    }

    watch_realtek_sdio_health();
}

bool repair_jtag_audio_conflict_if_needed() {
    const auto misc_jtag = hw::ensure_misc_jtag_disabled(hw::MiscPaths{});
    if (misc_jtag.wrote_flash) {
        LOGI("Audio", "Persistent misc jtag=disable fix applied: %s", misc_jtag.detail.c_str());
    } else if (misc_jtag.action == hw::MiscRepairAction::Failed) {
        LOGW("Audio", "Persistent misc jtag=disable check failed: %s", misc_jtag.detail.c_str());
    }

    auto path_exists = [](const char* p) {
        struct stat st {};
        return ::lstat(p, &st) == 0;
    };

    const bool jtag_bound = path_exists("/sys/bus/platform/drivers/jtag/jtag");
    const auto initial_probe = hw::probe_live_asound();
    const bool had_hw_card = initial_probe.has_hw_card();
    const bool sy_2a_unbound = path_exists("/sys/bus/i2c/devices/2-002a") &&
                               !path_exists("/sys/bus/i2c/devices/2-002a/driver");
    const bool sy_2b_unbound = path_exists("/sys/bus/i2c/devices/2-002b") &&
                               !path_exists("/sys/bus/i2c/devices/2-002b/driver");

    if (!jtag_bound && (had_hw_card || (!sy_2a_unbound && !sy_2b_unbound))) {
        return false;
    }

    if (jtag_bound && had_hw_card && !sy_2a_unbound && !sy_2b_unbound) {
        auto sr = run_shell_with_timeout(
            "printf 'jtag' > /sys/bus/platform/drivers/jtag/unbind 2>/dev/null || true",
            5, 256);
        (void)sr;
        LOGI("Audio", "Released platform/jtag GPIO claim while AMLAUGESOUND is already active");
        return true;
    }

    LOGW("Audio",
         "Detected audio/jtag GPIO conflict requiring runtime recovery (jtag_bound=%d hw_card=%d 2a_unbound=%d 2b_unbound=%d cards=%s)",
         jtag_bound ? 1 : 0, had_hw_card ? 1 : 0, sy_2a_unbound ? 1 : 0, sy_2b_unbound ? 1 : 0,
         initial_probe.cards_summary.c_str());

    std::string cmd = jtag_bound ? R"SH(
aloop_removed=0
if grep -q '^snd_aloop ' /proc/modules 2>/dev/null; then
    stop audioserver 2>/dev/null || true
    stop vendor.audio-hal-2-0 2>/dev/null || true
    sleep 0.3
    if rmmod snd_aloop 2>/dev/null; then
        aloop_removed=1
    fi
fi
if [ -e /sys/bus/platform/drivers/jtag/jtag ] && [ -w /sys/bus/platform/drivers/jtag/unbind ]; then
    printf 'jtag' > /sys/bus/platform/drivers/jtag/unbind 2>/dev/null || true
    sleep 0.1
fi
)SH" : "aloop_removed=0\n";

    cmd += R"SH(
for dev in 2-002a 2-002b; do
    if [ -e "/sys/bus/i2c/devices/$dev" ] && [ ! -e "/sys/bus/i2c/devices/$dev/driver" ] && [ -w /sys/bus/i2c/drivers/sy6045s/bind ]; then
        printf '%s' "$dev" > /sys/bus/i2c/drivers/sy6045s/bind 2>/dev/null || true
    fi
done
hw_found=0
i=0
while [ $i -lt 30 ]; do
    if grep -q "AUGESOUND" /proc/asound/cards 2>/dev/null; then
        hw_found=1
        break
    fi
    i=$((i + 1))
    sleep 0.1
done
if [ "$aloop_removed" -eq 1 ] && [ -f /vendor/lib/modules/snd-aloop.ko ] && ! grep -q '^snd_aloop ' /proc/modules 2>/dev/null; then
    insmod /vendor/lib/modules/snd-aloop.ko 2>/dev/null || true
fi
if [ "$hw_found" -eq 1 ]; then
    [ -x /vendor/bin/amplifiers_fw.sh ] && /vendor/bin/amplifiers_fw.sh >/dev/null 2>&1 || true
fi
if [ "$aloop_removed" -eq 1 ] || [ "$hw_found" -eq 1 ]; then
    stop audioserver 2>/dev/null || true
    stop vendor.audio-hal-2-0 2>/dev/null || true
    sleep 0.3
    start vendor.audio-hal-2-0 2>/dev/null || true
    start audioserver 2>/dev/null || true
    i=0
    while [ $i -lt 15 ]; do
        h=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
        a=$(getprop init.svc.audioserver 2>/dev/null | tr -d '\r\n')
        [ "$h" = "running" ] && [ "$a" = "running" ] && break
        i=$((i + 1))
        sleep 1
    done
fi
echo "aloop_removed=$aloop_removed hw_found=$hw_found"
)SH";

    auto sr = run_shell_with_timeout(cmd, 25, 1024);
    const auto after_probe = hw::probe_live_asound();
    LOGI("Audio", "Runtime jtag/sy6045s recovery done (%s): cards %s -> %s",
         trim_ws_copy(sr.output).c_str(),
         initial_probe.cards_summary.c_str(),
         after_probe.cards_summary.c_str());
    return after_probe.has_hw_card();
}

namespace {

constexpr const char* kDeviceVolumeTablesPath = "/vendor/etc/device_volume_tables.xml";

std::string read_small_vendor_file(const std::string& p) {
    std::string cur;
    if (FILE* f = fopen(p.c_str(), "rb")) {
        char buf[1024];
        size_t n = 0;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            cur.append(buf, n);
            if (cur.size() >= 64 * 1024) break;
        }
        fclose(f);
    }
    return cur;
}

} // namespace

bool android_flat_volume_curve_active() {
    return is_openstation_flat_volume_tables(read_small_vendor_file(kDeviceVolumeTablesPath));
}

bool ensure_hardvol_passthrough_active(AlsaMixer& mixer) {
    const std::string fam = mixer.codec_family();
    long chk = 0;
    const bool is_sy = (fam == "sy6045s") || mixer.get_int("Woofer Master Playback Volume", chk);
    const bool is_ti = !is_sy && (fam == "ti_tas5825" ||
                                  mixer.get_int("Tweeters DSP Playback Volume", chk) ||
                                  mixer.get_int("Woofer DSP Playback Volume", chk));
    if (!is_sy && !is_ti) {
        return false;
    }

    const char* xml_name = is_ti ? "hardvol_ti.xml" : "hardvol_sy.xml";
    const std::string xml_path = std::string("/vendor/etc/") + xml_name;
    std::string cur = read_small_vendor_file(xml_path);
    if (cur.empty()) {
        return false;
    }
    const bool need_hardvol = (cur.find("OPENSTATION_PASSTHROUGH") == std::string::npos);

    std::string cur_vol_tables = read_small_vendor_file(kDeviceVolumeTablesPath);
    const bool need_flat_vol = !cur_vol_tables.empty() && !is_openstation_flat_volume_tables(cur_vol_tables);

    if (!need_hardvol && !need_flat_vol) {
        return false;
    }

    LOGI("Audio", "Migrating audio XML policies (hardvol=%d -> %s, flat_vol=%d) so audio-hal/AudioFlinger never attenuate %s curve...",
         need_hardvol ? 1 : 0, xml_path.c_str(), need_flat_vol ? 1 : 0, is_ti ? "TAS5825M" : "SY6045S");
    const std::string cmd = std::string("XML_NAME=\"") + xml_name + "\" NEED_HARDVOL=" +
                            (need_hardvol ? "1" : "0") + " NEED_FLAT_VOL=" +
                            (need_flat_vol ? "1" : "0") + "\n" + R"SH(
XML_PATH="/vendor/etc/$XML_NAME"
BACKUP_PATH="/data/local/openstation/backup/$XML_NAME"
PASS_TMP="/data/local/openstation/hardvol_passthrough.xml"
VOL_PATH="/vendor/etc/device_volume_tables.xml"
VOL_BACKUP="/data/local/openstation/backup/device_volume_tables.xml"
VOL_TMP="/data/local/openstation/device_volume_tables_flat.xml"
mkdir -p /data/local/openstation/backup
if [ "$NEED_HARDVOL" -eq 1 ]; then
    if [ -f "$XML_PATH" ] && ! grep -q "OPENSTATION_" "$XML_PATH" 2>/dev/null; then
        if [ ! -f "$BACKUP_PATH" ] || grep -q "OPENSTATION_" "$BACKUP_PATH" 2>/dev/null; then
            cp -f "$XML_PATH" "$BACKUP_PATH" 2>/dev/null || true
            chmod 644 "$BACKUP_PATH" 2>/dev/null || true
        fi
    fi
    cat <<'EOF' > "$PASS_TMP"
<?xml version="1.0" encoding="UTF-8"?>
<!-- OPENSTATION_PASSTHROUGH: OpenStation Max daemon drives SY6045S/TAS5825M/ES8156 curve + trims -->
<hardvol>
</hardvol>
EOF
    chmod 644 "$PASS_TMP" 2>/dev/null || true
fi
if [ "$NEED_FLAT_VOL" -eq 1 ]; then
    if [ -f "$VOL_PATH" ] && ! grep -q "OPENSTATION_" "$VOL_PATH" 2>/dev/null; then
        if [ ! -f "$VOL_BACKUP" ] || grep -q "OPENSTATION_" "$VOL_BACKUP" 2>/dev/null; then
            cp -f "$VOL_PATH" "$VOL_BACKUP" 2>/dev/null || true
            chmod 644 "$VOL_BACKUP" 2>/dev/null || true
        fi
    fi
    cat <<'EOF' > "$VOL_TMP"
)SH" + openstation_flat_volume_tables_xml() + R"SH(EOF
    chmod 644 "$VOL_TMP" 2>/dev/null || true
fi

applied=0
if mount -o rw,remount /vendor 2>/dev/null || mount -o remount,rw /vendor 2>/dev/null; then
    if [ "$NEED_HARDVOL" -eq 1 ] && cp -f "$PASS_TMP" "${XML_PATH}.tmp" 2>/dev/null; then
        chown 0:0 "${XML_PATH}.tmp" 2>/dev/null || true
        chmod 644 "${XML_PATH}.tmp" 2>/dev/null || true
        mv -f "${XML_PATH}.tmp" "$XML_PATH" 2>/dev/null || true
        chcon u:object_r:vendor_configs_file:s0 "$XML_PATH" 2>/dev/null || true
        restorecon "$XML_PATH" 2>/dev/null || true
    fi
    if [ "$NEED_FLAT_VOL" -eq 1 ] && cp -f "$VOL_TMP" "${VOL_PATH}.tmp" 2>/dev/null; then
        chown 0:0 "${VOL_PATH}.tmp" 2>/dev/null || true
        chmod 644 "${VOL_PATH}.tmp" 2>/dev/null || true
        mv -f "${VOL_PATH}.tmp" "$VOL_PATH" 2>/dev/null || true
        chcon u:object_r:vendor_configs_file:s0 "$VOL_PATH" 2>/dev/null || true
        restorecon "$VOL_PATH" 2>/dev/null || true
    fi
    sync
    mount -o ro,remount /vendor 2>/dev/null || mount -o remount,ro /vendor 2>/dev/null || true
fi

hv_done=0; fv_done=0; hv_bind=0
if [ "$NEED_HARDVOL" -eq 1 ] && grep -q "OPENSTATION_PASSTHROUGH" "$XML_PATH" 2>/dev/null; then hv_done=1; fi
if [ "$NEED_FLAT_VOL" -eq 1 ] && grep -q "OPENSTATION_FLAT_VOLUME_CURVE" "$VOL_PATH" 2>/dev/null; then fv_done=1; fi
if [ "$NEED_HARDVOL" -eq 1 ] && [ "$hv_done" -eq 0 ]; then
    mount -o bind "$PASS_TMP" "$XML_PATH" 2>/dev/null || true
    if grep -q "OPENSTATION_PASSTHROUGH" "$XML_PATH" 2>/dev/null; then hv_done=1; hv_bind=1; fi
fi
# The flat volume curve is deliberately never bind-mounted: a bind mount does not survive reboot,
# so a read-only /vendor would force an audioserver restart on every boot. Without it the daemon
# keeps the SY6045S AudioFlinger compensation (see sy6045s_channel_reg_for_volume_tables).
if [ "$hv_done" -eq 1 ] || [ "$fv_done" -eq 1 ]; then
    applied=1
fi

if [ "$applied" -ne 0 ]; then
    h_st=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
    a_st=$(getprop init.svc.audioserver 2>/dev/null | tr -d '\r\n')
    if [ -n "$h_st" ] || [ -n "$a_st" ]; then
        stop audioserver 2>/dev/null || true
        stop vendor.audio-hal-2-0 2>/dev/null || true
        w=0
        while [ $w -lt 4 ]; do
            [ -z "$(pidof audioserver android.hardware.audio@2.0-service 2>/dev/null)" ] && break
            w=$((w+1))
            sleep 0.5
        done
        killall -9 audioserver android.hardware.audio@2.0-service 2>/dev/null || true
        sleep 0.5
        start vendor.audio-hal-2-0 2>/dev/null || true
        i=0
        while [ $i -lt 12 ]; do
            h=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
            [ "$h" = "running" ] && break
            i=$((i+1))
            sleep 0.5
        done
        start audioserver 2>/dev/null || true
        i=0
        while [ $i -lt 16 ]; do
            h=$(getprop init.svc.vendor.audio-hal-2-0 2>/dev/null | tr -d '\r\n')
            a=$(getprop init.svc.audioserver 2>/dev/null | tr -d '\r\n')
            [ "$h" = "running" ] && [ "$a" = "running" ] && break
            i=$((i+1))
            sleep 0.5
        done
    fi
    echo "PASSTHROUGH_OK:hv=$hv_done,hv_bind=$hv_bind,flat_vol=$fv_done"
else
    echo "PASSTHROUGH_FAIL"
fi
)SH";
    ShellResult sr = run_shell_with_timeout(cmd, 25, 2048);
    if (sr.output.find("PASSTHROUGH_OK:") != std::string::npos) {
        LOGI("Audio", "Audio XML policy migration applied (%s)", sr.output.c_str());
        return true;
    }
    LOGW("Audio", "Audio XML policy migration failed (rc=%d, out=%s)", sr.exit_code, sr.output.c_str());
    return false;
}

namespace {

std::string hwc_sha256_hex(const uint8_t* data, size_t len) {
    unsigned char digest[32] = {};
    if (!data || len == 0 || mbedtls_sha256(data, len, digest, 0) != 0) return {};
    static const char* kHex = "0123456789abcdef";
    std::string out(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[digest[i] & 0xF];
    }
    return out;
}

bool read_vendor_bin_bounded(const char* path, size_t max_bytes, std::vector<uint8_t>& out) {
    out.clear();
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[16384];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (out.size() + n > max_bytes) {
            fclose(f);
            out.clear();
            return false;
        }
        out.insert(out.end(), buf, buf + n);
    }
    fclose(f);
    return !out.empty();
}

bool write_bin_atomic(const char* path, const std::vector<uint8_t>& data, mode_t mode) {
    std::string tmp = std::string(path) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    size_t off = 0;
    while (off < data.size()) {
        size_t n = fwrite(data.data() + off, 1, data.size() - off, f);
        if (n == 0) {
            fclose(f);
            unlink(tmp.c_str());
            return false;
        }
        off += n;
    }
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    chmod(tmp.c_str(), mode);
    if (rename(tmp.c_str(), path) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    chmod(path, mode);
    return true;
}

}  // namespace

bool ensure_hwcomposer_video_scaling_fix_active() {
    std::vector<uint8_t> data;
    if (!read_vendor_bin_bounded(hw::kHwc64Path, 2 * 1024 * 1024, data)) {
        return false;
    }
    const std::string cur_sha = hwc_sha256_hex(data.data(), data.size());
    if (cur_sha.empty()) return false;

    std::vector<uint8_t> patched = data;
    const hw::HwcPatchStatus st = hw::apply_hwcomposer_video_scaling_patch(patched, cur_sha);
    if (st == hw::HwcPatchStatus::AlreadyPatched) {
        return false;
    }
    if (st != hw::HwcPatchStatus::PatchedOk) {
        LOGI("Video", "Skipping HWC scaling patch (%s size=%zu sha=%.12s)",
             hw::kHwc64Path, data.size(), cur_sha.c_str());
        return false;
    }

    const std::string post_sha = hwc_sha256_hex(patched.data(), patched.size());
    if (post_sha != hw::kHwc64PatchedSha256) {
        LOGW("Video", "HWC post-patch SHA-256 mismatch (got %.12s); aborting", post_sha.c_str());
        return false;
    }

    mkdir("/data/local/openstation", 0755);
    mkdir("/data/local/openstation/backup", 0755);
    std::vector<uint8_t> existing_bak;
    if (!read_vendor_bin_bounded(hw::kHwc64BackupPath, 2 * 1024 * 1024, existing_bak) ||
        hwc_sha256_hex(existing_bak.data(), existing_bak.size()) != hw::kHwc64StockSha256) {
        if (!write_bin_atomic(hw::kHwc64BackupPath, data, 0644)) {
            LOGW("Video", "Failed saving stock HWC backup to %s", hw::kHwc64BackupPath);
        }
    }

    if (!write_bin_atomic(hw::kHwc64PatchedStagingPath, patched, 0644)) {
        LOGW("Video", "Failed writing staged HWC patch to %s", hw::kHwc64PatchedStagingPath);
        return false;
    }

    const bool ota_busy = file_exists_plain("/data/local/openstation/ota_apply.sh");
    const std::string cmd =
        std::string("RESTART_HWC=") + (hw::should_restart_hwcomposer_after_patch(true, ota_busy) ? "1" : "0") +
        "\nTGT=\"" + hw::kHwc64Path + "\"\nPATCH_TMP=\"" + hw::kHwc64PatchedStagingPath + "\"\nEXP_SHA=\"" +
        hw::kHwc64PatchedSha256 + "\"\n" + R"SH(
file_sha() { sha256sum "$1" 2>/dev/null | cut -d' ' -f1 | tr 'A-Z' 'a-z'; }
persist_ok=0; bind_ok=0
if mount -o rw,remount /vendor 2>/dev/null || mount -o remount,rw /vendor 2>/dev/null; then
    if cp -f "$PATCH_TMP" "${TGT}.tmp" 2>/dev/null; then
        chown 0:0 "${TGT}.tmp" 2>/dev/null || true
        chmod 644 "${TGT}.tmp" 2>/dev/null || true
        chcon u:object_r:vendor_file:s0 "${TGT}.tmp" 2>/dev/null || true
        mv -f "${TGT}.tmp" "$TGT" 2>/dev/null || rm -f "${TGT}.tmp" 2>/dev/null || true
        chown 0:0 "$TGT" 2>/dev/null || true
        chmod 644 "$TGT" 2>/dev/null || true
        chcon u:object_r:vendor_file:s0 "$TGT" 2>/dev/null || true
        restorecon "$TGT" 2>/dev/null || true
    fi
    sync
    mount -o ro,remount /vendor 2>/dev/null || mount -o remount,ro /vendor 2>/dev/null || true
    if [ "$(file_sha "$TGT")" = "$EXP_SHA" ]; then
        persist_ok=1
    fi
fi
if [ "$persist_ok" -eq 0 ]; then
    mount -o bind "$PATCH_TMP" "$TGT" 2>/dev/null || true
    chcon u:object_r:vendor_file:s0 "$TGT" 2>/dev/null || true
    if [ "$(file_sha "$TGT")" = "$EXP_SHA" ]; then
        bind_ok=1
    fi
else
    rm -f "$PATCH_TMP" 2>/dev/null || true
fi
restarted=0
if [ "$persist_ok" -eq 1 ] || [ "$bind_ok" -eq 1 ]; then
    if [ "$RESTART_HWC" -eq 1 ]; then
        h_pid=$(pidof android.hardware.graphics.composer@2.2-service 2>/dev/null)
        h_svc=$(getprop init.svc.vendor.hwcomposer-2-2 2>/dev/null | tr -d '\r\n')
        if [ -n "$h_pid" ] || [ "$h_svc" = "running" ]; then
            setprop ctl.restart vendor.hwcomposer-2-2 2>/dev/null || {
                stop vendor.hwcomposer-2-2 2>/dev/null || true
                sleep 0.3
                start vendor.hwcomposer-2-2 2>/dev/null || true
            }
            restarted=1
        fi
    fi
    echo "HWC_PATCH_OK:persist=$persist_ok,bind=$bind_ok,restarted=$restarted"
else
    echo "HWC_PATCH_FAIL"
fi
)SH";

    ShellResult sr = run_shell_with_timeout(cmd, 20, 1024);
    if (sr.output.find("HWC_PATCH_OK:") != std::string::npos) {
        LOGI("Video", "Applied HWC /dev/amvideo aspect scaling fix (%s)", trim_ws_copy(sr.output).c_str());
        return true;
    }
    LOGW("Video", "HWC scaling fix failed (rc=%d, out=%s)", sr.exit_code, trim_ws_copy(sr.output).c_str());
    return false;
}

namespace {
std::mutex g_quiet_mu;
QuietLowEnd g_quiet;
}  // namespace

void set_quiet_low_end(const QuietLowEnd& q) {
    std::lock_guard<std::mutex> lk(g_quiet_mu);
    g_quiet = clamp_quiet_low_end(q);
}

QuietLowEnd get_quiet_low_end() {
    std::lock_guard<std::mutex> lk(g_quiet_mu);
    return g_quiet;
}

int sy6045s_channel_reg_for_pct(int base_reg, int pct) {
    const int extra = quiet_low_end_extra_steps(pct, get_quiet_low_end());
    return std::clamp(base_reg + quiet_channel_share_steps(extra, /*split_to_channels=*/true), 0, 255);
}

void compute_amp_curve(int pct, const AudioConfig& acfg, int& out_woo, int& out_twe, int& out_hp,
                       bool split_to_channels) {
    const int extra = quiet_low_end_extra_steps(pct, get_quiet_low_end());
    compute_amp_curve_regs(pct, acfg.woofer_trim, acfg.tweeters_trim, acfg.headphone_trim,
                           out_woo, out_twe, out_hp,
                           quiet_master_share_steps(extra, split_to_channels), extra);
}

bool read_android_setting_from_xml(const std::string& xml, const std::string& key, int& out_val) {
    if (xml.empty()) return false;
    std::string pat1 = "name=\"" + key + "\"";
    std::string pat2 = "name='" + key + "'";
    size_t pos = xml.find(pat1);
    if (pos == std::string::npos) pos = xml.find(pat2);
    if (pos == std::string::npos) return false;
    size_t tag_start = xml.rfind('<', pos);
    size_t tag_end = xml.find('>', pos);
    if (tag_start == std::string::npos || tag_end == std::string::npos || tag_end <= tag_start) return false;
    std::string tag = xml.substr(tag_start, tag_end - tag_start + 1);
    size_t vp = tag.find("value=\"");
    char quote = '"';
    if (vp == std::string::npos) {
        vp = tag.find("value='");
        quote = '\'';
    }
    if (vp == std::string::npos) return false;
    vp += 7;
    size_t ve = tag.find(quote, vp);
    if (ve == std::string::npos || ve == vp) return false;
    std::string raw = tag.substr(vp, ve - vp);
    char* endp = nullptr;
    long v = std::strtol(raw.c_str(), &endp, 10);
    if (!endp || *endp != '\0') return false;
    out_val = static_cast<int>(v);
    return true;
}

void probe_android_stream_music(const std::string& route, bool hp_plugged, int& out_pct, int& out_max) {
    int max_steps = 15;
    char prop_steps[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.config.media_vol_steps", prop_steps) > 0) {
        int v = std::atoi(prop_steps);
        if (v >= 1 && v <= 200) max_steps = v;
    }
    out_max = max_steps;
    out_pct = 10;

    std::vector<const char*> keys;
    // `volume_music` is where Android actually persists STREAM_MUSIC on this
    // device (its output is not indexed as "speaker"), while per-device keys
    // like volume_music_speaker can hold a stale value and must not win.
    if (route == "hdmi") {
        keys = {"volume_music_hdmi", "volume_music", "volume_music_speaker"};
    } else if (route == "headphones" || (route == "auto" && hp_plugged)) {
        keys = {"volume_music_headset", "volume_music_headphone", "volume_music", "volume_music_speaker"};
    } else {
        keys = {"volume_music", "volume_music_speaker", "volume_music_headset"};
    }

    char boot_prop[PROP_VALUE_MAX] = {};
    bool boot_done = (__system_property_get("sys.boot_completed", boot_prop) > 0 && strcmp(boot_prop, "1") == 0);
    if (boot_done) {
        for (const char* k : keys) {
            std::string cmd = std::string("/system/bin/settings get system ") + k + " 2>/dev/null";
            ShellResult sr = run_shell_with_timeout(cmd, 2, 128);
            std::string val = trim_ws_copy(sr.output);
            if (!sr.timed_out && sr.exit_code == 0 && !val.empty() && val != "null") {
                char* endp = nullptr;
                long cur = std::strtol(val.c_str(), &endp, 10);
                if (endp && *endp == '\0' && cur >= 0) {
                    out_pct = (cur <= 0)
                                  ? 0
                                  : std::clamp(static_cast<int>(std::lround(cur * 100.0 / out_max)), 1, 100);
                    return;
                }
            }
        }
    }

    std::string xml;
    if (FILE* f = fopen("/data/system/users/0/settings_system.xml", "rb")) {
        char buf[4096];
        size_t n = 0;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            xml.append(buf, n);
            if (xml.size() >= 256 * 1024) break;
        }
        fclose(f);
    }
    if (!xml.empty()) {
        for (const char* k : keys) {
            int cur = -1;
            if (read_android_setting_from_xml(xml, k, cur) && cur >= 0) {
                out_pct = (cur <= 0)
                              ? 0
                              : std::clamp(static_cast<int>(std::lround(cur * 100.0 / out_max)), 1, 100);
                return;
            }
        }
    }
}

} // namespace openstation
