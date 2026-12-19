#pragma once

#include <linux/input.h>

namespace openstation {

// Android 9 boots into safe mode when WindowManagerService.detectSafeMode() finds MENU, S,
// DPAD_CENTER or VOLUME_DOWN held while system_server starts. openstationd starts before
// system_server and owns a virtual remote (uinput), so it must never synthesise these keys until
// sys.boot_completed=1: e.g. a power-on volume change sent as a burst of KEY_VOLUMEDOWN presses
// put stations into safe mode on every boot.
//
// Linux codes as mapped by /vendor/usr/keylayout/Generic.kl on the Station Max:
// 28 ENTER -> DPAD_CENTER, 353 SELECT -> DPAD_CENTER, 114 -> VOLUME_DOWN, 127/139 -> MENU, 31 -> S.
inline bool is_android_safe_mode_key(int linux_code) {
    switch (linux_code) {
        case KEY_ENTER:
        case KEY_SELECT:
        case KEY_KPENTER:
        case KEY_VOLUMEDOWN:
        case KEY_MENU:
        case KEY_COMPOSE:
        case KEY_S:
            return true;
        default:
            return false;
    }
}

inline bool synthetic_key_allowed(int linux_code, bool android_boot_completed) {
    return android_boot_completed || !is_android_safe_mode_key(linux_code);
}

}  // namespace openstation
