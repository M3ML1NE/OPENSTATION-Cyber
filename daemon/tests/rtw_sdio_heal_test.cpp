#include "hw/rtw_sdio_heal.hpp"

#include <cassert>
#include <string>

int main() {
    using namespace openstation::hw;

    // 1. Timestamp of the LAST bSurpriseRemoved line (dmesg and raw klogctl "<3>" formats).
    const std::string dmesg =
        "[   10.100000] RTW: module init start\n"
        "[   28.889025] RTW: ERROR sdio_io: bSurpriseRemoved, skip read 0x00042, 8 bytes\n"
        "[   28.889027] RTW: ERROR _halmac_sdio_reg_read_n: I/O FAIL!\n"
        "[   39.177350] RTW: ERROR sdio_io: bSurpriseRemoved, skip read 0x10080, 4 bytes\n"
        "[   39.177355] RTW: ERROR _halmac_sdio_reg_read_32: I/O FAIL!\n";
    assert(last_rtw_surprise_removal_ts(dmesg) > 39.17 && last_rtw_surprise_removal_ts(dmesg) < 39.18);
    assert(last_rtw_surprise_removal_ts("<3>[ 1653.5] RTW: ERROR sdio_io: bSurpriseRemoved, skip\n") > 1653.4);
    // Raw klogctl format on the station's Amlogic kernel: "[ seconds@cpu]".
    const std::string amlogic =
        "<6>[ 1599.320441@3] unifykey: name_store() 1298, name key_bl\n"
        "<3>[   28.889025@1] RTW: ERROR sdio_io: bSurpriseRemoved, skip read 0x00042, 8 bytes\n";
    assert(last_rtw_surprise_removal_ts(amlogic) > 28.88 && last_rtw_surprise_removal_ts(amlogic) < 28.89);
    assert(last_rtw_surprise_removal_ts("[    5.0] RTW: rtw_ndev_notifier_call(wlan0) state:4\n") < 0.0);
    assert(last_rtw_surprise_removal_ts("") < 0.0);
    // Present without a parsable timestamp -> 0 (counts as evidence, time unknown).
    assert(last_rtw_surprise_removal_ts("RTW: ERROR sdio_io: bSurpriseRemoved\n") == 0.0);
    assert(last_rtw_surprise_removal_ts("[ garbage] bSurpriseRemoved\n") == 0.0);
    // First line of the buffer (no preceding newline).
    assert(last_rtw_surprise_removal_ts("[   7.25] bSurpriseRemoved") > 7.2);

    // 2. Heal decision: the field case (Realtek, 88x2es loaded, wlan0 DOWN, chip lost at 28.9 s).
    RtwHealInputs dead;
    dead.realtek_chip = true;
    dead.driver_loaded = true;
    dead.wlan0_present = true;
    dead.wlan0_up = false;
    dead.last_surprise_ts = 28.889;
    assert(rtw_sdio_needs_heal(dead));

    // wlan0 missing entirely while the driver is loaded and the chip was lost -> heal too.
    RtwHealInputs no_iface = dead;
    no_iface.wlan0_present = false;
    assert(rtw_sdio_needs_heal(no_iface));

    // Healthy / not applicable.
    RtwHealInputs up = dead;
    up.wlan0_up = true;
    assert(!rtw_sdio_needs_heal(up));
    RtwHealInputs intel = dead;
    intel.realtek_chip = false;
    assert(!rtw_sdio_needs_heal(intel));
    RtwHealInputs unloaded = dead;
    unloaded.driver_loaded = false;
    assert(!rtw_sdio_needs_heal(unloaded));
    RtwHealInputs no_evidence = dead;
    no_evidence.last_surprise_ts = -1.0;
    assert(!rtw_sdio_needs_heal(no_evidence));  // e.g. the user switched Wi-Fi off

    // After our reload at 40 s, the old 28.9 s lines are stale; only a NEW loss re-triggers.
    RtwHealInputs after = dead;
    after.heals_done = 1;
    after.healed_at_ts = 40.0;
    assert(!rtw_sdio_needs_heal(after));
    after.last_surprise_ts = 75.5;
    assert(rtw_sdio_needs_heal(after));
    RtwHealInputs unknown_time = after;
    unknown_time.last_surprise_ts = 0.0;
    assert(!rtw_sdio_needs_heal(unknown_time));

    // Bounded: never more than kRtwMaxHealsPerBoot reloads per boot.
    after.heals_done = kRtwMaxHealsPerBoot;
    assert(!rtw_sdio_needs_heal(after));

    // 3. Shell sequences: power pulse only after a successful rmmod, wait for SDIO 024c:a822 and
    //    settle BEFORE insmod, and keep the user's Wi-Fi/BT choice.
    const std::string wait = realtek_wait_sdio_sh();
    assert(wait.find("0x024c") != std::string::npos && wait.find("0xa822") != std::string::npos);
    assert(wait.find("sleep 3") != std::string::npos);  // same 3 s settle as the verified manual reload

    const std::string sh = realtek_clean_reload_sh();
    const size_t rmmod = sh.find("rmmod 88x2es");
    const size_t bail = sh.find("RTW_HEAL_RMMOD_FAILED");
    const size_t off = sh.find("wifi_power 0");
    const size_t on = sh.find("wifi_power 1");
    const size_t waitp = sh.find("0xa822");
    const size_t insmod = sh.find("insmod");
    assert(rmmod != std::string::npos && bail != std::string::npos && off != std::string::npos);
    assert(rmmod < bail && bail < off && off < on && on < waitp && waitp < insmod);
    assert(sh.find("[ \"$WON\" = 0 ] || svc wifi disable") != std::string::npos);
    assert(sh.find("[ \"$WON\" = 0 ] || svc wifi enable") != std::string::npos);
    assert(sh.find("start vendor.bluetooth-1-0") > sh.find("stop vendor.bluetooth-1-0"));
    assert(sh.find("RTW_HEAL_OK") != std::string::npos);

    return 0;
}
