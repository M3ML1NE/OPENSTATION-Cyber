#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "hw/remote_keys.hpp"

namespace openstation {

enum class HwEventType {
    RotaryUp,
    RotaryDown,
    MuteToggle,
    HwMuteOn,
    HwMuteOff,
    MuteOn,
    MuteOff,
    MuteSyncOn,
    MuteSyncOff,
    ActionShort,
    ActionLong,
    JackPlugged,
    JackUnplugged,
    BluetoothToggle,
    HomePress,
    RemoteAssistantDown,
    RemoteAssistant,
    RemoteAssistantDouble,
    RemoteAssistantLong,
    RemoteAssistantRelease,
    RemoteLeftLong,
    RemoteRightLong,
    RemoteBackLong,
    RemotePlayDouble,
    RemotePower,
    RemoteCecPower
};

class InputMonitor {
public:
    using Callback = std::function<void(HwEventType)>;

    InputMonitor() = default;
    ~InputMonitor();

    bool start(Callback cb);
    void stop();

    void set_remote_assistant_double_enabled(bool en) { remote_assistant_double_.store(en); }
    bool headphone_plugged() const { return hp_plugged_.load(); }

private:
    enum class DevRole { Keypad, Rotary, HeadphoneJack, RemoteControl };
    struct WatchedFd {
        int fd = -1;
        DevRole role = DevRole::RemoteControl;
        std::string name;
        std::string path;
        RemoteAssistantPress assistant_press{};
        RemoteKeyGestureTracker assistant_gesture{};
        RemoteKeyGestureTracker left_gesture{};
        RemoteKeyGestureTracker right_gesture{};
        RemoteKeyGestureTracker back_gesture{};
        RemoteKeyGestureTracker play_gesture{};
    };

    void scan_devices();
    void poll_loop();

    Callback cb_;
    std::vector<WatchedFd> fds_;
    std::atomic<bool> running_{false};
    std::atomic<int> hw_mute_sw_{-1};
    int hw_mute_switch() const { return hw_mute_sw_.load(); }
    std::atomic<bool> hp_plugged_{false};
    std::atomic<bool> mute_latched_{false};
    std::atomic<bool> has_initial_mute_state_{false};
    std::atomic<bool> remote_assistant_double_{true};
    std::thread worker_;
};

} // namespace openstation
