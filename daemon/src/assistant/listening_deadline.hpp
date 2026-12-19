#pragma once
#include <algorithm>
#include <chrono>

namespace openstation {
// Manual-turn input has no transcript until the utterance is committed. Keep
// the window anchored to the end of playback, not each energy spike. Speech
// already in progress may finish, but even continuous noise has a hard limit.
inline bool openai_listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                             std::chrono::steady_clock::duration elapsed,
                                             int follow_up_sec, bool had_interaction,
                                             bool speech_pending) {
    const int wait = had_interaction ? std::max(1, follow_up_sec) : std::max(8, follow_up_sec);
    return idle >= std::chrono::seconds(wait) ||
           (!speech_pending && elapsed >= std::chrono::seconds(wait)) ||
           elapsed >= std::chrono::seconds(std::max(30, wait));
}

// Noise can keep the local energy detector active indefinitely. Bound the
// unconfirmed interval, while a recognized word starts a fresh interval.
inline bool listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                       std::chrono::steady_clock::duration unconfirmed,
                                       int follow_up_sec, bool had_interaction,
                                       bool user_speaking = false) {
    const int wait_sec = had_interaction ? std::max(1, follow_up_sec) : std::max(8, follow_up_sec);
    // Once a dialogue has started, bounded speech/reply grace prevents sleeping mid-sentence before
    // server inputTranscription catches up, while stationary noise remains capped.
    int unconfirmed_sec = had_interaction ? std::max(6, wait_sec + 2)
                                          : std::max(12, wait_sec * 2);
    if (user_speaking) {
        unconfirmed_sec = std::max(unconfirmed_sec, had_interaction ? 18 : 24);
    }
    return idle >= std::chrono::seconds(wait_sec) ||
           unconfirmed >= std::chrono::seconds(unconfirmed_sec);
}

// Speech window policy (3.5s base, extending up to 5.5s when voice/prefix is active).
inline bool speech_window_expired(int64_t elapsed_ms,
                                  int64_t since_last_speech_ms,
                                  bool has_pending_speech,
                                  int64_t base_ms = 3500,
                                  int64_t max_ms = 5500,
                                  int64_t grace_ms = 1200) {
    if (elapsed_ms >= max_ms) return true;
    if (elapsed_ms < base_ms) return false;
    return !has_pending_speech && (since_last_speech_ms < 0 || since_last_speech_ms >= grace_ms);
}

// Extends idle deadline smoothly (+1500 ms, e.g. 4s -> 5.5s) while recent voice activity
// falls within grace_ms, without changing base deadline behavior when quiet.
inline bool listening_deadline_expired_with_speech_grace(
    std::chrono::steady_clock::duration idle,
    std::chrono::steady_clock::duration unconfirmed,
    int follow_up_sec,
    bool had_interaction,
    bool user_speaking,
    int64_t since_recent_voice_ms,
    int64_t extra_grace_ms = 1500) {
    if (follow_up_sec > 0 && since_recent_voice_ms >= 0 && since_recent_voice_ms <= 1500) {
        const auto granted = std::chrono::milliseconds(std::clamp<int64_t>(extra_grace_ms, 0, 2000));
        idle = (idle > granted) ? (idle - granted) : std::chrono::steady_clock::duration::zero();
    }
    return listening_deadline_expired(idle, unconfirmed, follow_up_sec, had_interaction, user_speaking);
}
}
