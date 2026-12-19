#pragma once
#include <algorithm>
#include <cstddef>

namespace openstation {
// Target post-AGC RMS for VQE / AAudio voice capture (~ -21..-18 dBFS for clean cloud ASR
// and wake detection without overdriving idle room hiss).
inline float vqe_target_rms(float sensitivity) {
    return 1600.0f + 1200.0f * std::clamp(sensitivity, 0.1f, 1.0f);
}
// Balanced software headroom for far-field speech while keeping idle noise low like v2.0.3.
inline float vqe_max_speech_gain(float sensitivity) {
    return 1.80f + 2.80f * std::clamp(sensitivity, 0.1f, 1.0f);
}
inline float vqe_idle_gain_cap(float sensitivity) {
    return std::max(1.02f, 1.02f + 0.43f * std::clamp(sensitivity, 0.1f, 1.0f));
}
inline float vqe_speech_trigger(float floor, float sensitivity) {
    return floor * (1.28f - std::clamp(sensitivity, 0.1f, 1.0f) * 0.12f) + 6.0f;
}

// A missed VAD frame can contain a whole quiet syllable. Before raising
// the VQE noise estimate on a jump, require a sustained lower envelope.
// Track only two minima, never delay or gate the audio itself.
struct VqeFloorGuard {
    static constexpr size_t kWindow = 480 * 16; // 16 kHz, independent of HAL read size
    size_t samples = 0;
    float minimum = 0.0f, previous = 0.0f;

    float observe(float rms, float floor, float sensitivity, size_t count, bool eligible) {
        if (!eligible || rms <= vqe_speech_trigger(floor, sensitivity)) {
            *this = {};
            return rms;
        }
        minimum = samples ? std::min(minimum, rms) : rms;
        samples += count;
        if (samples >= kWindow) {
            previous = minimum;
            samples = 0;
        }
        if (!previous) return floor;
        // A fan fluctuates slightly around its minimum. Bound the influence
        // of a louder word superimposed on that steady background.
        return std::min(rms, 1.15f * std::min(previous, minimum));
    }
};

inline float dialogue_activity_threshold(float processed_noise) {
    return std::max(85.0f, processed_noise * 1.45f + 8.0f);
}
inline float vqe_raw_activity_threshold(float raw_noise) {
    return std::max(44.0f, raw_noise * 1.65f + 10.0f);
}
} // namespace openstation
