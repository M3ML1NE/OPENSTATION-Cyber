#pragma once

#include "hw/voice_gain_policy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace openstation {

// Keyboard dictation (OpenStation IME microphone key): pure end-of-utterance and level helpers.

struct DictationTiming {
    double max_wait_for_speech_sec = 7.0;  // nothing recognised yet -> give up
    double silence_after_text_sec = 1.8;   // words stopped changing and the room is quiet -> done
    double stable_text_sec = 4.0;          // words stopped changing but noise keeps the level up
    double max_session_sec = 30.0;         // hard limit (TV speech in the room never pauses)
};

enum class DictationEnd { None, NoSpeech, Silence, MaxLength };

struct DictationProgress {
    double elapsed_sec = 0.0;            // since recording started
    double since_text_change_sec = 0.0;  // since the recognised text last changed
    double since_voice_sec = 0.0;        // since the last frame above the speech threshold
    bool has_text = false;
};

inline DictationEnd dictation_should_end(const DictationProgress& p, const DictationTiming& t = {}) {
    if (p.elapsed_sec >= t.max_session_sec) return DictationEnd::MaxLength;
    if (!p.has_text) {
        // Someone may be mid-word with nothing decoded yet: wait for a short pause first,
        // but never longer than a few extra seconds.
        if (p.elapsed_sec >= t.max_wait_for_speech_sec && p.since_voice_sec >= 1.0) return DictationEnd::NoSpeech;
        if (p.elapsed_sec >= t.max_wait_for_speech_sec + 3.0) return DictationEnd::NoSpeech;
        return DictationEnd::None;
    }
    if (p.since_text_change_sec >= t.silence_after_text_sec &&
        p.since_voice_sec >= t.silence_after_text_sec * 0.6) {
        return DictationEnd::Silence;
    }
    // TV or music in the room can keep the level up forever; long-stable text also ends.
    if (p.since_text_change_sec >= t.stable_text_sec) return DictationEnd::Silence;
    return DictationEnd::None;
}

inline const char* dictation_end_reason(DictationEnd e) {
    switch (e) {
        case DictationEnd::NoSpeech: return "no_speech";
        case DictationEnd::Silence: return "silence";
        case DictationEnd::MaxLength: return "max_length";
        case DictationEnd::None:
        default: return "";
    }
}

inline bool dictation_voice_frame(float rms, float noise_rms) {
    return rms >= dialogue_activity_threshold(noise_rms);
}

// 0..1 microphone level for the keyboard's level bar: dB above the tracked noise floor.
inline float dictation_level(float rms, float noise_rms) {
    const float floor = std::max(noise_rms, 40.0f);
    const float db = 20.0f * std::log10(std::max(rms, 1.0f) / floor);
    return std::clamp((db - 3.0f) / 24.0f, 0.0f, 1.0f);
}

// Recogniser output -> keyboard text: trims and collapses runs of spaces (the transducer emits
// word-piece separators that can leave doubled or edge spaces).
inline std::string dictation_clean_text(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool pending_space = false;
    for (char ch : raw) {
        const bool space = (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r');
        if (space) {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space) out.push_back(' ');
        pending_space = false;
        out.push_back(ch);
    }
    return out;
}

// Session ids come from the keyboard; keep them short and printable so they are safe to echo
// back in JSON and logs.
inline bool dictation_session_id_ok(const std::string& s) {
    if (s.empty() || s.size() > 48) return false;
    for (char ch : s) {
        const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        ch == '-' || ch == '_';
        if (!ok) return false;
    }
    return true;
}

}  // namespace openstation
