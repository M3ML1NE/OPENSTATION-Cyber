#pragma once

#include <algorithm>

namespace openstation {

// Policy for smooth AAudio/ALSA TTS playback draining and warm stream keepalive.
// Phase 1 (0..kTailDrainMs): hardware AudioFlinger/ALSA FIFO still plays the last
// real audio frames; keep playing_active = true while feeding silence so requestStop
// never truncates spoken phrase endings.
// Phase 2 (kTailDrainMs..kWarmKeepaliveMs): real speech finished; mark playing_active = false
// so follow-up listening opens promptly, while feeding silence to hold the stream open
// across transient WebSocket/proxy jitter without cold HAL reopen clicks or word swallowing.
enum class PlaybackGapAction {
    DrainTail,
    WarmIdle,
    CloseStream,
};

struct PlaybackKeepaliveTracker {
    static constexpr int kStreamWarmupMs = 25;
    static constexpr int kTailDrainMs = 200;
    static constexpr int kWarmKeepaliveMs = 600;

    int empty_ms = 0;
    bool tail_reported_done = false;

    void on_real_audio() {
        empty_ms = 0;
        tail_reported_done = false;
    }

    PlaybackGapAction on_empty_step(int step_ms) {
        empty_ms += std::max(1, step_ms);
        if (empty_ms <= kTailDrainMs) {
            return PlaybackGapAction::DrainTail;
        }
        if (empty_ms <= kWarmKeepaliveMs) {
            return PlaybackGapAction::WarmIdle;
        }
        return PlaybackGapAction::CloseStream;
    }

    bool consume_tail_done_edge() {
        if (empty_ms > kTailDrainMs && !tail_reported_done) {
            tail_reported_done = true;
            return true;
        }
        return false;
    }
};

} // namespace openstation
