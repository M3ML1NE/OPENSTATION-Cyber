#include "hw/safe_mode_keys.hpp"

#include <cassert>

int main() {
    using namespace openstation;

    // Keys Android's detectSafeMode() looks at (through the Station Max key layout).
    assert(is_android_safe_mode_key(KEY_VOLUMEDOWN));
    assert(is_android_safe_mode_key(KEY_ENTER));   // Generic.kl: key 28 DPAD_CENTER
    assert(is_android_safe_mode_key(KEY_SELECT));  // key 353 DPAD_CENTER
    assert(is_android_safe_mode_key(KEY_MENU));
    assert(is_android_safe_mode_key(KEY_S));

    // Harmless keys.
    assert(!is_android_safe_mode_key(KEY_VOLUMEUP));
    assert(!is_android_safe_mode_key(KEY_WAKEUP));
    assert(!is_android_safe_mode_key(KEY_SLEEP));
    assert(!is_android_safe_mode_key(KEY_HOMEPAGE));
    assert(!is_android_safe_mode_key(KEY_PLAYPAUSE));

    // While Android boots only the dangerous keys are held back; afterwards everything goes through.
    assert(!synthetic_key_allowed(KEY_VOLUMEDOWN, false));
    assert(!synthetic_key_allowed(KEY_ENTER, false));
    assert(synthetic_key_allowed(KEY_VOLUMEUP, false));
    assert(synthetic_key_allowed(KEY_WAKEUP, false));
    assert(synthetic_key_allowed(KEY_VOLUMEDOWN, true));
    assert(synthetic_key_allowed(KEY_ENTER, true));
    return 0;
}
