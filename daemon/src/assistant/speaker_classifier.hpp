#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

namespace openstation {

enum class SpeakerCategory {
    Unknown = 0,
    Male = 1,
    Female = 2,
    Child = 3
};

struct SpeakerProfileSnapshot {
    SpeakerCategory category = SpeakerCategory::Unknown;
    float pitch_hz = 0.0f;
    float confidence = 0.0f;
    int voiced_frames = 0;
    int64_t updated_ms = 0;
};

inline const char* speaker_category_key(SpeakerCategory c) {
    switch (c) {
        case SpeakerCategory::Male:   return "male";
        case SpeakerCategory::Female: return "female";
        case SpeakerCategory::Child:  return "child";
        default:                      return "unknown";
    }
}

inline const char* speaker_category_ru(SpeakerCategory c) {
    switch (c) {
        case SpeakerCategory::Male:   return "мужской";
        case SpeakerCategory::Female: return "женский";
        case SpeakerCategory::Child:  return "детский";
        default:                      return "не определён";
    }
}

// Lightweight local 16 kHz mono acoustic speaker classifier (Male / Female / Child).
// Uses YIN pitch (F0) over voiced vowel frames with unvoiced/noise rejection and
// automatic utterance window reset across silence gaps so different speakers in the
// same room do not blend together. No audio is persisted or sent off-device.
class SpeakerClassifier {
public:
    static constexpr int kSampleRate = 16000;
    static constexpr int kWin = 280;
    static constexpr int kTauMin = 34;   // ~470 Hz
    static constexpr int kTauMax = 205;  // ~78 Hz
    static constexpr int kFrameTotal = kWin + kTauMax + 1; // 486 samples (~30 ms)
    static constexpr int kHop = 160;     // 10 ms step
    static constexpr size_t kMinVoicedFrames = 6;
    static constexpr size_t kMaxWindowFrames = 40;
    static constexpr int64_t kUtteranceGapMs = 1500;

    SpeakerClassifier() { reset(); }

    void reset() {
        buf_fill_ = 0;
        ring_head_ = 0;
        samples_since_hop_ = 0;
        last_voiced_ms_ = 0;
        pitches_.clear();
        clarities_.clear();
        snapshot_ = SpeakerProfileSnapshot{};
    }

    void observe(const int16_t* samples, size_t count, float noise_rms, int64_t now_ms) {
        if (!samples || count == 0) return;
        for (size_t i = 0; i < count; ++i) {
            const float s = static_cast<float>(samples[i]);
            if (buf_fill_ < static_cast<size_t>(kFrameTotal)) {
                ring_[buf_fill_++] = s;
            } else {
                ring_[ring_head_] = s;
                if (++ring_head_ >= static_cast<size_t>(kFrameTotal)) ring_head_ = 0;
            }
            ++samples_since_hop_;
            if (buf_fill_ == static_cast<size_t>(kFrameTotal) && samples_since_hop_ >= static_cast<size_t>(kHop)) {
                samples_since_hop_ = 0;
                analyze_frame(noise_rms, now_ms);
            }
        }
    }

    SpeakerProfileSnapshot snapshot() const { return snapshot_; }

    static SpeakerCategory classify_pitch(float f0_hz, SpeakerCategory prev = SpeakerCategory::Unknown) {
        if (f0_hz < 78.0f || f0_hz > 460.0f) return SpeakerCategory::Unknown;
        // Small hysteresis avoids flapping right on boundary pitch (~162 Hz / ~262 Hz).
        const float male_female_edge = (prev == SpeakerCategory::Male) ? 167.0f
                                     : (prev == SpeakerCategory::Female ? 157.0f : 162.0f);
        const float female_child_edge = (prev == SpeakerCategory::Child) ? 257.0f
                                      : (prev == SpeakerCategory::Female ? 267.0f : 262.0f);
        if (f0_hz < male_female_edge) return SpeakerCategory::Male;
        if (f0_hz < female_child_edge) return SpeakerCategory::Female;
        return SpeakerCategory::Child;
    }

private:
    void analyze_frame(float noise_rms, int64_t now_ms) {
        std::array<float, kFrameTotal> w{};
        double sum = 0.0;
        for (size_t i = 0; i < static_cast<size_t>(kFrameTotal); ++i) {
            const float v = ring_[(ring_head_ + i) % static_cast<size_t>(kFrameTotal)];
            w[i] = v;
            sum += v;
        }
        const float mean = static_cast<float>(sum / static_cast<double>(kFrameTotal));

        double energy = 0.0;
        int zc = 0;
        for (size_t i = 0; i < static_cast<size_t>(kFrameTotal); ++i) {
            w[i] -= mean;
        }
        for (int i = 0; i < kWin; ++i) {
            const float v = w[static_cast<size_t>(i)];
            energy += static_cast<double>(v) * static_cast<double>(v);
            if (i > 0) {
                const float pv = w[static_cast<size_t>(i - 1)];
                if ((v >= 0.0f && pv < 0.0f) || (v < 0.0f && pv >= 0.0f)) ++zc;
            }
        }
        const float rms = static_cast<float>(std::sqrt(energy / static_cast<double>(kWin)));
        const float rms_gate = std::max(140.0f, noise_rms * 1.8f);
        if (rms < rms_gate) return;

        const float zcr = static_cast<float>(zc) / static_cast<float>(kWin - 1);
        if (zcr > 0.34f) return; // Unvoiced fricative or white noise

        std::array<float, kTauMax + 1> cmnd{};
        cmnd[0] = 1.0f;
        float running_sum = 0.0f;
        for (int tau = 1; tau <= kTauMax; ++tau) {
            float diff_sum = 0.0f;
            for (int j = 0; j < kWin; ++j) {
                const float df = w[static_cast<size_t>(j)] - w[static_cast<size_t>(j + tau)];
                diff_sum += df * df;
            }
            running_sum += diff_sum;
            cmnd[static_cast<size_t>(tau)] = (running_sum > 1e-6f)
                ? (diff_sum * static_cast<float>(tau) / running_sum)
                : 1.0f;
        }

        int best_tau = -1;
        for (int tau = kTauMin; tau < kTauMax; ++tau) {
            if (cmnd[static_cast<size_t>(tau)] < 0.16f) {
                while (tau + 1 <= kTauMax && cmnd[static_cast<size_t>(tau + 1)] < cmnd[static_cast<size_t>(tau)]) {
                    ++tau;
                }
                best_tau = tau;
                break;
            }
        }
        if (best_tau < 0) {
            int min_tau = kTauMin;
            for (int tau = kTauMin + 1; tau <= kTauMax; ++tau) {
                if (cmnd[static_cast<size_t>(tau)] < cmnd[static_cast<size_t>(min_tau)]) min_tau = tau;
            }
            if (cmnd[static_cast<size_t>(min_tau)] >= 0.24f) return;
            const bool is_local_min =
                (min_tau == kTauMin || cmnd[static_cast<size_t>(min_tau)] <= cmnd[static_cast<size_t>(min_tau - 1)]) &&
                (min_tau == kTauMax || cmnd[static_cast<size_t>(min_tau)] <= cmnd[static_cast<size_t>(min_tau + 1)]);
            if (!is_local_min) return;
            best_tau = min_tau;
        }

        float tau_refined = static_cast<float>(best_tau);
        if (best_tau > kTauMin && best_tau < kTauMax) {
            const float s0 = cmnd[static_cast<size_t>(best_tau - 1)];
            const float s1 = cmnd[static_cast<size_t>(best_tau)];
            const float s2 = cmnd[static_cast<size_t>(best_tau + 1)];
            const float denom = s0 - 2.0f * s1 + s2;
            if (denom > 1e-6f) {
                const float shift = std::clamp(0.5f * (s0 - s2) / denom, -0.5f, 0.5f);
                tau_refined += shift;
            }
        }
        const float f0 = static_cast<float>(kSampleRate) / tau_refined;
        if (f0 < 78.0f || f0 > 460.0f) return;

        if (last_voiced_ms_ > 0 && now_ms > last_voiced_ms_ && (now_ms - last_voiced_ms_) > kUtteranceGapMs) {
            pitches_.clear();
            clarities_.clear();
        }
        last_voiced_ms_ = now_ms;

        pitches_.push_back(f0);
        clarities_.push_back(std::clamp(1.0f - cmnd[static_cast<size_t>(best_tau)], 0.0f, 1.0f));
        while (pitches_.size() > kMaxWindowFrames) {
            pitches_.pop_front();
            clarities_.pop_front();
        }

        if (pitches_.size() < kMinVoicedFrames) return;

        std::vector<float> sorted(pitches_.begin(), pitches_.end());
        std::sort(sorted.begin(), sorted.end());
        const size_t n = sorted.size();
        const float med_f0 = (n & 1u) ? sorted[n / 2] : 0.5f * (sorted[n / 2 - 1] + sorted[n / 2]);
        const SpeakerCategory cat = classify_pitch(med_f0, snapshot_.category);
        if (cat == SpeakerCategory::Unknown) return;

        int agree = 0;
        for (float p : pitches_) {
            if (classify_pitch(p, cat) == cat) ++agree;
        }
        const float agree_ratio = static_cast<float>(agree) / static_cast<float>(n);

        float sum_clarity = 0.0f;
        for (float c : clarities_) sum_clarity += c;
        const float mean_clarity = sum_clarity / static_cast<float>(clarities_.size());
        const float len_factor = std::min(1.0f, static_cast<float>(n) / 16.0f);
        const float conf = std::clamp(0.45f * agree_ratio + 0.35f * mean_clarity + 0.20f * len_factor, 0.0f, 0.99f);

        snapshot_.category = cat;
        snapshot_.pitch_hz = med_f0;
        snapshot_.confidence = conf;
        snapshot_.voiced_frames = static_cast<int>(n);
        snapshot_.updated_ms = now_ms;
    }

    std::array<float, kFrameTotal> ring_{};
    size_t buf_fill_ = 0;
    size_t ring_head_ = 0;
    size_t samples_since_hop_ = 0;
    int64_t last_voiced_ms_ = 0;
    std::deque<float> pitches_;
    std::deque<float> clarities_;
    SpeakerProfileSnapshot snapshot_{};
};

} // namespace openstation
