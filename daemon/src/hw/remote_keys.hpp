#pragma once
#include <linux/input.h>
#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>

#ifndef KEY_POWER2
#define KEY_POWER2 356
#endif
#ifndef KEY_SUSPEND
#define KEY_SUSPEND 205
#endif

namespace openstation {
inline bool allow_remote_track_shortcut(const std::string& focus) {
    return focus.find(" com.openstation.launcher/") != std::string::npos ||
           focus.find("mCurrentFocus=null") != std::string::npos;
}

inline bool is_remote_assistant_key(const std::string& name, int code) {
    const bool yandex_remote = name.find("Yandex Remote") != std::string::npos ||
                               name.find("YNDX-0006") != std::string::npos;
    return yandex_remote && (code == KEY_SEARCH || code == KEY_VOICECOMMAND || code == KEY_ASSISTANT);
}

inline constexpr int kRemotePowerAlt = 152;  // Also KEY_SCREENLOCK on full keyboards.

inline bool is_remote_power_key(int code) {
    return code == KEY_POWER || code == KEY_POWER2 || code == KEY_SLEEP ||
           code == KEY_SUSPEND || code == kRemotePowerAlt;
}

template <typename HasKey>
bool has_remote_keys(HasKey has_key) {
    return has_key(KEY_HOMEPAGE) || has_key(KEY_POWER) || has_key(KEY_POWER2) ||
           has_key(KEY_SLEEP) || has_key(KEY_SUSPEND) ||
           (has_key(kRemotePowerAlt) && !has_key(KEY_A));
}

inline bool is_cec_input(const std::string& name) {
    constexpr char tag[] = "cec";
    return std::search(name.begin(), name.end(), tag, tag + 3,
                       [](unsigned char c, char expected) { return std::tolower(c) == expected; }) != name.end();
}

enum class RemoteAssistantGesture { None, Short, Long };

// Each input device owns its own state; repeats cannot trigger extra actions.
class RemoteAssistantPress {
public:
    using Clock = std::chrono::steady_clock;
    RemoteAssistantGesture event(int value, Clock::time_point now) {
        if (value == 1 && !down_) { down_ = true; long_fired_ = false; start_ = now; }
        if (value != 0 || !down_) return RemoteAssistantGesture::None;
        auto result = long_fired_ ? RemoteAssistantGesture::None :
            (now - start_ >= std::chrono::milliseconds(800) ? RemoteAssistantGesture::Long : RemoteAssistantGesture::Short);
        down_ = false;
        return result;
    }
    RemoteAssistantGesture tick(Clock::time_point now) {
        if (down_ && !long_fired_ && now - start_ >= std::chrono::milliseconds(800)) {
            long_fired_ = true;
            return RemoteAssistantGesture::Long;
        }
        return RemoteAssistantGesture::None;
    }
    bool long_active() const { return down_ && long_fired_; }
    bool pressed() const { return down_; }
private:
    bool down_ = false;
    bool long_fired_ = false;
    Clock::time_point start_{};
};

enum class RemoteGesture { None, Short, Double, Long };

// Reusable press/double-tap/long-hold detector for remote buttons (ignores EV_KEY repeats == 2).
class RemoteKeyGestureTracker {
public:
    using Clock = std::chrono::steady_clock;

    RemoteGesture event(int value,
                        Clock::time_point now,
                        bool detect_double,
                        int hold_ms = 650,
                        int double_ms = 340) {
        if (value == 1 && !down_) {
            down_ = true;
            long_fired_ = false;
            start_ = now;
            return RemoteGesture::None;
        }
        if (value != 0 || !down_) {
            return RemoteGesture::None;
        }
        down_ = false;
        if (long_fired_) {
            long_fired_ = false;
            pending_short_ = false;
            return RemoteGesture::None;
        }
        if (now - start_ >= std::chrono::milliseconds(hold_ms)) {
            pending_short_ = false;
            return RemoteGesture::Long;
        }
        if (!detect_double) {
            pending_short_ = false;
            return RemoteGesture::Short;
        }
        if (pending_short_ && (now - pending_short_tp_ <= std::chrono::milliseconds(double_ms))) {
            pending_short_ = false;
            return RemoteGesture::Double;
        }
        pending_short_ = true;
        pending_short_tp_ = now;
        return RemoteGesture::None;
    }

    RemoteGesture tick(Clock::time_point now, int hold_ms = 650, int double_ms = 340) {
        if (down_ && !long_fired_ && (now - start_ >= std::chrono::milliseconds(hold_ms))) {
            long_fired_ = true;
            pending_short_ = false;
            return RemoteGesture::Long;
        }
        if (!down_ && pending_short_ && (now - pending_short_tp_ >= std::chrono::milliseconds(double_ms))) {
            pending_short_ = false;
            return RemoteGesture::Short;
        }
        return RemoteGesture::None;
    }

    void reset() {
        down_ = false;
        long_fired_ = false;
        pending_short_ = false;
    }

    bool pressed() const { return down_; }
    bool long_active() const { return down_ && long_fired_; }

private:
    bool down_ = false;
    bool long_fired_ = false;
    Clock::time_point start_{};
    bool pending_short_ = false;
    Clock::time_point pending_short_tp_{};
};

// Hardware Mute latching switch (Yandex Station Max rear push-push button:
// EV_KEY KEY_MICMUTE sends value=1 when pushed IN and value=0 when popped OUT).
// Both transitions immediately sync software mute state with physical position;
// 5 rapid clicks (within multi_window_ms) also toggle Bluetooth A2DP pairing.
class MuteButtonTracker {
public:
    using Clock = std::chrono::steady_clock;
    enum class Action { None, MuteOn, MuteOff };
    struct Result {
        Action mute = Action::None;
        bool bluetooth_toggle = false;
    };

    // A released switch at startup is not an explicit request to enable capture.
    static constexpr bool initial_muted(bool saved_muted, bool latched_down) {
        return saved_muted || latched_down;
    }

    void seed_state(bool latched_down) {
        has_state_ = true;
        last_down_ = latched_down;
        has_edge_ = false;
        tap_count_ = 0;
    }

    Result on_switch_event(int value,
                           Clock::time_point now,
                           int debounce_ms = 40,
                           int bt_window_ms = 900) {
        Result res;
        if (value != 0 && value != 1) return res;
        const bool down = (value == 1);
        // Only a transition out of a known latched state may unmute.
        if (!down && (!has_state_ || !last_down_)) return res;
        if (has_state_ && down == last_down_ && has_edge_ &&
            (now - last_edge_tp_) < std::chrono::milliseconds(debounce_ms)) {
            return res;
        }
        if (has_edge_ && (now - last_edge_tp_) <= std::chrono::milliseconds(bt_window_ms)) {
            ++tap_count_;
        } else {
            tap_count_ = 1;
        }
        last_edge_tp_ = now;
        has_edge_ = true;
        has_state_ = true;
        last_down_ = down;
        res.mute = down ? Action::MuteOn : Action::MuteOff;
        if (tap_count_ >= 5) {
            tap_count_ = 0;
            res.bluetooth_toggle = true;
        }
        return res;
    }

private:
    bool has_state_ = false;
    bool last_down_ = false;
    bool has_edge_ = false;
    int tap_count_ = 0;
    Clock::time_point last_edge_tp_{};
};

// Coordinates physical remote Power / CEC Power presses with Android's Screen On/Off broadcasts
// so hardware KEY_POWER reliably toggles Awake <-> Sleep without waking-then-immediately-sleeping.
class RemotePowerStateTracker {
public:
    enum class Decision { Ignore, EnterSleep, CompleteWake };

    explicit RemotePowerStateTracker(bool initial_awake = true)
        : screen_awake_(initial_awake) {}

    bool is_awake() const { return screen_awake_; }

    void on_screen_state_reported(bool awake, int64_t now_ms) {
        if (!screen_awake_ && awake) {
            last_screen_on_ms_ = now_ms;
            last_screen_off_ms_ = 0;
        } else if (screen_awake_ && !awake) {
            last_screen_off_ms_ = now_ms;
            last_screen_on_ms_ = 0;
        }
        screen_awake_ = awake;
    }

    void note_other_wake(int64_t now_ms) {
        screen_awake_ = true;
        last_screen_on_ms_ = 0;
        last_screen_off_ms_ = 0;
        (void)now_ms;
    }

    void note_cec_power_tx(int64_t now_ms) {
        last_cec_tx_ms_ = now_ms;
    }

    Decision on_remote_power_press(bool from_cec, int64_t now_ms) {
        if (from_cec && last_cec_tx_ms_ > 0 && (now_ms - last_cec_tx_ms_) < 1600) {
            return Decision::Ignore;
        }
        if (last_toggle_ms_ > 0 && (now_ms - last_toggle_ms_) < 850) {
            return Decision::Ignore;
        }
        last_toggle_ms_ = now_ms;

        // If Android just went to sleep (< 900ms ago) from this same hardware KEY_POWER press
        // before InputMonitor saw it, complete sleep instead of immediately waking HDMI back up.
        if (!screen_awake_ &&
            last_screen_off_ms_ > 0 && (now_ms - last_screen_off_ms_) >= 0 && (now_ms - last_screen_off_ms_) < 900) {
            last_screen_off_ms_ = 0;
            return Decision::EnterSleep;
        }

        // If Android was asleep or literally just woke up (< 900ms ago) due to hardware KEY_POWER,
        // complete the wakeup path instead of toggling back to sleep.
        if (!screen_awake_ ||
            (last_screen_on_ms_ > 0 && (now_ms - last_screen_on_ms_) >= 0 && (now_ms - last_screen_on_ms_) < 900)) {
            screen_awake_ = true;
            last_screen_on_ms_ = 0;
            last_screen_off_ms_ = 0;
            return Decision::CompleteWake;
        }

        screen_awake_ = false;
        last_screen_on_ms_ = 0;
        last_screen_off_ms_ = 0;
        return Decision::EnterSleep;
    }

    void set_explicit_awake(bool awake, int64_t now_ms) {
        screen_awake_ = awake;
        last_toggle_ms_ = now_ms;
        last_screen_on_ms_ = 0;
        last_screen_off_ms_ = 0;
    }

private:
    bool screen_awake_ = true;
    int64_t last_toggle_ms_ = 0;
    int64_t last_screen_on_ms_ = 0;
    int64_t last_screen_off_ms_ = 0;
    int64_t last_cec_tx_ms_ = 0;
};

}
