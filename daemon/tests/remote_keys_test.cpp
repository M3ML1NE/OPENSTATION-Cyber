#include "hw/remote_keys.hpp"
#include <cassert>

int main() {
    using openstation::allow_remote_track_shortcut;
    assert(allow_remote_track_shortcut("  mCurrentFocus=Window{ad6d322 u0 com.openstation.launcher/.MainActivity}"));
    assert(allow_remote_track_shortcut("mCurrentFocus=null"));
    assert(!allow_remote_track_shortcut("mCurrentFocus=Window{123 u0 org.browser/.Browser}"));
    assert(!allow_remote_track_shortcut("mCurrentFocus=Window{123 u0 org.com.openstation.launcher/.Helper}"));
    assert(!allow_remote_track_shortcut(""));
    assert(openstation::is_remote_assistant_key("Yandex Remote", KEY_SEARCH));
    assert(openstation::is_remote_assistant_key("YNDX-0006", KEY_VOICECOMMAND));
    assert(!openstation::is_remote_assistant_key("Generic Remote", KEY_SEARCH));
    assert(!openstation::is_remote_assistant_key("Yandex Remote", KEY_RIGHT));
    using namespace std::chrono;
    using openstation::RemoteAssistantGesture;
    openstation::RemoteAssistantPress press;
    const auto t = openstation::RemoteAssistantPress::Clock::now();
    assert(press.event(1, t) == RemoteAssistantGesture::None);
    assert(press.pressed());
    assert(press.event(1, t + milliseconds(100)) == RemoteAssistantGesture::None);
    assert(press.event(2, t + milliseconds(200)) == RemoteAssistantGesture::None);
    assert(press.event(0, t + milliseconds(300)) == RemoteAssistantGesture::Short);
    assert(!press.pressed());
    assert(press.event(1, t) == RemoteAssistantGesture::None);
    assert(press.tick(t + milliseconds(800)) == RemoteAssistantGesture::Long);
    assert(press.long_active());
    assert(press.tick(t + milliseconds(900)) == RemoteAssistantGesture::None);
    assert(press.event(0, t + milliseconds(1000)) == RemoteAssistantGesture::None);
    assert(!press.long_active());
    assert(press.event(1, t) == RemoteAssistantGesture::None);
    assert(press.event(0, t + milliseconds(900)) == RemoteAssistantGesture::Long);
    assert(press.event(0, t + milliseconds(1000)) == RemoteAssistantGesture::None);

    // Multi-tap & long press tracker for blind remote bindings
    using openstation::RemoteGesture;
    openstation::RemoteKeyGestureTracker gk;
    // Single tap with double-click detection waits 340ms before emitting Short
    assert(gk.event(1, t, true) == RemoteGesture::None);
    assert(gk.event(0, t + milliseconds(90), true) == RemoteGesture::None);
    assert(gk.tick(t + milliseconds(250)) == RemoteGesture::None);
    assert(gk.tick(t + milliseconds(440)) == RemoteGesture::Short);

    // Double tap emits Double right on 2nd release
    assert(gk.event(1, t + seconds(1), true) == RemoteGesture::None);
    assert(gk.event(0, t + seconds(1) + milliseconds(80), true) == RemoteGesture::None);
    assert(gk.event(1, t + seconds(1) + milliseconds(200), true) == RemoteGesture::None);
    assert(gk.event(0, t + seconds(1) + milliseconds(280), true) == RemoteGesture::Double);
    assert(gk.tick(t + seconds(2)) == RemoteGesture::None);

    // Long press fires via tick at 650ms and suppresses release
    assert(gk.event(1, t + seconds(3), true) == RemoteGesture::None);
    assert(gk.event(2, t + seconds(3) + milliseconds(400), true) == RemoteGesture::None);
    assert(gk.tick(t + seconds(3) + milliseconds(650)) == RemoteGesture::Long);
    assert(gk.event(0, t + seconds(3) + milliseconds(900), true) == RemoteGesture::None);

    // Physical Mute latching switch: value=1 (latched IN) -> MuteOn, value=0 (popped OUT) -> MuteOff;
    // 5 rapid clicks (alternating 1/0 within 900ms, e.g. ~600ms hardware clicks) -> BluetoothToggle
    using openstation::MuteButtonTracker;
    static_assert(MuteButtonTracker::initial_muted(true, false));
    static_assert(MuteButtonTracker::initial_muted(true, true));
    static_assert(MuteButtonTracker::initial_muted(false, true));
    static_assert(!MuteButtonTracker::initial_muted(false, false));
    MuteButtonTracker mute;
    assert(mute.on_switch_event(0, t).mute == MuteButtonTracker::Action::None);
    mute.seed_state(false);
    assert(mute.on_switch_event(0, t).mute == MuteButtonTracker::Action::None);
    // Repeated same-state contact bounce within 40ms is ignored
    auto r1 = mute.on_switch_event(1, t);
    assert(r1.mute == MuteButtonTracker::Action::MuteOn && !r1.bluetooth_toggle);
    auto rb = mute.on_switch_event(1, t + milliseconds(15));
    assert(rb.mute == MuteButtonTracker::Action::None && !rb.bluetooth_toggle);
    // EV_KEY repeat (value=2) is ignored
    auto rr = mute.on_switch_event(2, t + milliseconds(100));
    assert(rr.mute == MuteButtonTracker::Action::None && !rr.bluetooth_toggle);
    // Popping switch OUT ~610ms later -> immediate MuteOff (2nd click of 5-tap sequence)
    auto r2 = mute.on_switch_event(0, t + milliseconds(610));
    assert(r2.mute == MuteButtonTracker::Action::MuteOff && !r2.bluetooth_toggle);
    // 3rd, 4th, 5th clicks at ~620ms intervals complete BluetoothToggle on tap 5 while syncing state
    auto r3 = mute.on_switch_event(1, t + milliseconds(1230));
    assert(r3.mute == MuteButtonTracker::Action::MuteOn && !r3.bluetooth_toggle);
    auto r4 = mute.on_switch_event(0, t + milliseconds(1850));
    assert(r4.mute == MuteButtonTracker::Action::MuteOff && !r4.bluetooth_toggle);
    auto r5 = mute.on_switch_event(1, t + milliseconds(2470));
    assert(r5.mute == MuteButtonTracker::Action::MuteOn && r5.bluetooth_toggle);
    // Slow press after >900ms restarts tap count
    auto r6 = mute.on_switch_event(0, t + seconds(4));
    assert(r6.mute == MuteButtonTracker::Action::MuteOff && !r6.bluetooth_toggle);

    // Power / sleep button state tracker (handles normal toggle, Android race on wake, bounce, and CEC echo)
    assert(openstation::is_remote_power_key(KEY_POWER));
    assert(openstation::is_remote_power_key(KEY_SLEEP));
    assert(openstation::is_remote_power_key(152));
    assert(!openstation::is_remote_power_key(KEY_HOMEPAGE));
    // Power-only input nodes must also get opened when their names are unfamiliar.
    for (int code : {KEY_POWER, KEY_SLEEP, KEY_POWER2, KEY_SUSPEND, 152}) {
        assert(openstation::is_remote_power_key(code));
        assert(openstation::has_remote_keys([code](int key) { return key == code; }));
    }
    assert(!openstation::has_remote_keys([](int key) { return key == KEY_A || key == 152; }));
    assert(openstation::is_cec_input("HDMI-CEC"));
    assert(openstation::is_cec_input("aml_cec"));
    assert(!openstation::is_cec_input("Yandex Remote"));

    using PowerTracker = openstation::RemotePowerStateTracker;
    PowerTracker pwr(true);
    assert(pwr.is_awake());
    // 1. Awake -> press Power -> EnterSleep
    assert(pwr.on_remote_power_press(false, 5000) == PowerTracker::Decision::EnterSleep);
    assert(!pwr.is_awake());
    // Bounce within 850ms is ignored
    assert(pwr.on_remote_power_press(false, 5400) == PowerTracker::Decision::Ignore);
    // Broadcast ACTION_SCREEN_OFF arrives at 5080
    pwr.on_screen_state_reported(false, 5080);
    assert(!pwr.is_awake());
    // 2. While asleep, Android wakes up from hardware KEY_POWER and fires ACTION_SCREEN_ON 40ms before InputMonitor
    pwr.on_screen_state_reported(true, 10000);
    assert(pwr.on_remote_power_press(false, 10040) == PowerTracker::Decision::CompleteWake);
    assert(pwr.is_awake());
    // Next Power press >850ms later sleeps cleanly again
    assert(pwr.on_remote_power_press(false, 12000) == PowerTracker::Decision::EnterSleep);
    // 3. Direct wake when screen_state still reports asleep
    assert(pwr.on_remote_power_press(false, 13000) == PowerTracker::Decision::CompleteWake);
    // 4. CEC echo suppression within 1600ms of daemon CEC standby/wake
    pwr.note_cec_power_tx(15000);
    assert(pwr.on_remote_power_press(true, 15500) == PowerTracker::Decision::Ignore);
    assert(pwr.on_remote_power_press(true, 17000) == PowerTracker::Decision::EnterSleep);
    // 5. While awake, if Android handles hardware KEY_POWER first and fires ACTION_SCREEN_OFF 40ms
    // before InputMonitor sees KEY_POWER, complete sleep instead of immediately waking HDMI back up.
    pwr.on_screen_state_reported(true, 20000);
    assert(pwr.is_awake());
    pwr.on_screen_state_reported(false, 22000);
    assert(pwr.on_remote_power_press(false, 22040) == PowerTracker::Decision::EnterSleep);
    assert(!pwr.is_awake());
    // Subsequent genuine press >850ms later wakes normally
    assert(pwr.on_remote_power_press(false, 23500) == PowerTracker::Decision::CompleteWake);
    return 0;
}
