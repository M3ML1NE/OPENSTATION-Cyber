#pragma once

// RTL8822ES (YNDX-00053, Realtek) SDIO self-heal helpers.
//
// Field report (2026-12): on a 00053 Realtek board the 88x2es driver probed the chip during boot and
// then lost it ("RTW: ERROR sdio_io: bSurpriseRemoved ... I/O FAIL!" flooding dmesg), leaving wlan0
// DOWN until the next reboot. A clean reload fixed it by hand:
// rmmod -> wifi_power 0/1 -> wait for the SDIO card to re-enumerate and settle -> insmod.
// The cause is loading 88x2es right after a power-up pulse, before the card has settled.
// These helpers decide when to heal and build the shell sequences shared by
// the daemon and multiwifi.sh.

#include <cstdlib>
#include <string>

namespace openstation::hw {

inline constexpr const char* kRtwSurpriseRemovedMarker = "bSurpriseRemoved";
inline constexpr int kRtwMaxHealsPerBoot = 2;

/**
 * Kernel timestamp (seconds since boot) of the last bSurpriseRemoved line in `klog`. Returns -1
 * when there is none. A matching line without a "[ seconds]" prefix returns 0 (present, time unknown).
 */
inline double last_rtw_surprise_removal_ts(const std::string& klog) {
    const size_t pos = klog.rfind(kRtwSurpriseRemovedMarker);
    if (pos == std::string::npos) return -1.0;
    const size_t nl = klog.rfind('\n', pos);
    const size_t line_start = (nl == std::string::npos) ? 0 : nl + 1;
    // klogctl lines on the station look like "<3>[   28.889025@3] RTW: ..." (Amlogic kernels append
    // "@<cpu>"); toybox dmesg prints "[   28.889025] RTW: ...".
    const size_t lb = klog.find('[', line_start);
    if (lb == std::string::npos || lb > pos) return 0.0;
    const char* p = klog.c_str() + lb + 1;
    char* end = nullptr;
    const double ts = std::strtod(p, &end);
    if (end == p || end == nullptr || (*end != ']' && *end != '@')) return 0.0;
    return ts < 0.0 ? 0.0 : ts;
}

struct RtwHealInputs {
    bool realtek_chip = false;       // SDIO 024c:a822 enumerated
    bool driver_loaded = false;      // 88x2es in /proc/modules
    bool wlan0_present = false;
    bool wlan0_up = false;           // IFF_UP set on wlan0
    double last_surprise_ts = -1.0;  // last_rtw_surprise_removal_ts() of the current kernel log
    double healed_at_ts = -1.0;      // kernel uptime of our last clean reload this boot (-1 = never)
    int heals_done = 0;              // clean reloads already done this boot
};

/** True when 88x2es lost its chip after our last reload (or ever, if we never reloaded). */
inline bool rtw_sdio_needs_heal(const RtwHealInputs& in, int max_heals = kRtwMaxHealsPerBoot) {
    if (!in.realtek_chip || !in.driver_loaded) return false;
    if (in.heals_done >= max_heals) return false;
    if (in.wlan0_present && in.wlan0_up) return false;  // working, or Android already brought it up
    if (in.last_surprise_ts < 0.0) return false;          // no evidence that the chip was lost
    if (in.healed_at_ts >= 0.0 && in.last_surprise_ts <= in.healed_at_ts) return false;  // stale lines
    return true;
}

/**
 * Shell fragment: wait up to `max_wait_tenths` x 0.1 s for SDIO 024c:a822 to (re-)enumerate after
 * a wifi_power pulse, then let the card settle `settle_s` seconds before anything probes it.
 */
inline std::string realtek_wait_sdio_sh(int max_wait_tenths = 60, int settle_s = 3) {
    return "rt_n=0; while [ $rt_n -lt " + std::to_string(max_wait_tenths) + " ]; do "
           "rt_ok=0; for rt_d in /sys/bus/sdio/devices/*; do "
           "[ \"$(cat \"$rt_d/vendor\" 2>/dev/null)\" = 0x024c ] && "
           "[ \"$(cat \"$rt_d/device\" 2>/dev/null)\" = 0xa822 ] && rt_ok=1; done; "
           "[ \"$rt_ok\" = 1 ] && break; rt_n=$((rt_n+1)); sleep 0.1; done; "
           "sleep " + std::to_string(settle_s) + "; ";
}

/**
 * Full clean reload of the RTL8822ES stack (the sequence verified by hand on a 00053 board).
 * Keeps the user's Wi-Fi/Bluetooth on/off choice. Never cuts power under a loaded 88x2es: if rmmod
 * fails it gives up and prints RTW_HEAL_RMMOD_FAILED. Prints RTW_HEAL_OK when wlan0 comes back.
 */
inline std::string realtek_clean_reload_sh() {
    std::string s;
    s += "WON=$(settings get global wifi_on 2>/dev/null | tr -d '\\r\\n '); ";
    s += "BON=$(settings get global bluetooth_on 2>/dev/null | tr -d '\\r\\n '); ";
    s += "[ \"$WON\" = 0 ] || svc wifi disable 2>/dev/null; ";
    s += "[ \"$BON\" = 1 ] && svc bluetooth disable 2>/dev/null; ";
    s += "sleep 1; ";
    s += "if grep -q '^88x2es ' /proc/modules 2>/dev/null; then rmmod 88x2es 2>/dev/null; sleep 1; fi; ";
    s += "if grep -q '^88x2es ' /proc/modules 2>/dev/null; then "
         "[ \"$WON\" = 0 ] || svc wifi enable 2>/dev/null; "
         "[ \"$BON\" = 1 ] && svc bluetooth enable 2>/dev/null; "
         "echo RTW_HEAL_RMMOD_FAILED; exit 0; fi; ";
    s += "stop vendor.bluetooth-1-0 2>/dev/null; ";
    s += "/vendor/bin/wifi_power 0 >/dev/null 2>&1; sleep 1; /vendor/bin/wifi_power 1 >/dev/null 2>&1; ";
    s += realtek_wait_sdio_sh();
    s += "for m in /vendor/lib/modules/cfg80211.ko /vendor/lib/modules/mac80211.ko /vendor/lib/modules/88x2es.ko; do "
         "b=$(basename \"$m\" .ko); "
         "[ -f \"$m\" ] && ! grep -q \"^${b} \" /proc/modules 2>/dev/null && insmod \"$m\" 2>/dev/null; done; ";
    s += "i=0; while [ $i -lt 50 ] && [ ! -d /sys/class/net/wlan0 ]; do i=$((i+1)); sleep 0.1; done; ";
    s += "[ -e /dev/ttyS1 ] && chown bluetooth:bluetooth /dev/ttyS1 2>/dev/null && chmod 0660 /dev/ttyS1 2>/dev/null; ";
    s += "start vendor.bluetooth-1-0 2>/dev/null; ";
    s += "[ \"$WON\" = 0 ] || svc wifi enable 2>/dev/null; ";
    s += "[ \"$BON\" = 1 ] && { sleep 1; svc bluetooth enable 2>/dev/null; }; ";
    s += "if [ -d /sys/class/net/wlan0 ]; then echo RTW_HEAL_OK; else echo RTW_HEAL_NO_WLAN0; fi";
    return s;
}

}  // namespace openstation::hw
