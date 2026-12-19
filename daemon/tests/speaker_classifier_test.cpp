#include "assistant/speaker_classifier.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

std::vector<int16_t> synth_voice(float f0_hz, float duration_sec, float amp = 4000.0f, float dc_offset = 0.0f) {
    const size_t n = static_cast<size_t>(duration_sec * 16000.0f);
    std::vector<int16_t> out(n);
    constexpr float kTwoPi = 6.283185307179586f;
    for (size_t i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / 16000.0f;
        // Simulate glottal harmonics (f0 + 2*f0 + 3*f0 + 4*f0)
        const float sig = 0.55f * std::sin(kTwoPi * f0_hz * t) +
                          0.28f * std::sin(kTwoPi * 2.0f * f0_hz * t + 0.3f) +
                          0.18f * std::sin(kTwoPi * 3.0f * f0_hz * t + 0.7f) +
                          0.10f * std::sin(kTwoPi * 4.0f * f0_hz * t + 1.1f);
        float v = dc_offset + amp * sig;
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32768.0f) v = -32768.0f;
        out[i] = static_cast<int16_t>(v);
    }
    return out;
}

std::vector<int16_t> synth_white_noise(float duration_sec, float amp = 2500.0f) {
    const size_t n = static_cast<size_t>(duration_sec * 16000.0f);
    std::vector<int16_t> out(n);
    uint32_t state = 0x12345678u;
    for (size_t i = 0; i < n; ++i) {
        state = state * 1664525u + 1013904223u;
        const float u = static_cast<float>(static_cast<int32_t>(state >> 16) - 32768) / 32768.0f;
        out[i] = static_cast<int16_t>(u * amp);
    }
    return out;
}

void feed_chunks(openstation::SpeakerClassifier& clf, const std::vector<int16_t>& pcm,
                 float noise_rms, int64_t t0_ms) {
    for (size_t off = 0; off < pcm.size(); off += 320) {
        const size_t n = std::min<size_t>(320, pcm.size() - off);
        const int64_t t = t0_ms + static_cast<int64_t>(off / 16);
        clf.observe(pcm.data() + off, n, noise_rms, t);
    }
}

} // namespace

int main() {
    using namespace openstation;

    // 1. Silence and unvoiced white noise must remain Unknown
    {
        SpeakerClassifier clf;
        std::vector<int16_t> silence(4800, 0);
        feed_chunks(clf, silence, 50.0f, 1000);
        assert(clf.snapshot().category == SpeakerCategory::Unknown);

        auto noise = synth_white_noise(0.5f, 2000.0f);
        feed_chunks(clf, noise, 80.0f, 2000);
        assert(clf.snapshot().category == SpeakerCategory::Unknown);
    }

    // 2. Adult male voice (~115 Hz with harmonics + DC bias) -> Male
    {
        SpeakerClassifier clf;
        auto male = synth_voice(115.0f, 0.35f, 3500.0f, 400.0f);
        feed_chunks(clf, male, 60.0f, 1000);
        auto snap = clf.snapshot();
        assert(snap.category == SpeakerCategory::Male);
        assert(std::fabs(snap.pitch_hz - 115.0f) < 6.0f);
        assert(snap.confidence >= 0.70f);
        assert(snap.voiced_frames >= 6);
    }

    // 3. Adult female voice (~210 Hz with strong harmonics -> must NOT halve to 105 Hz!)
    {
        SpeakerClassifier clf;
        auto female = synth_voice(210.0f, 0.35f, 3500.0f);
        feed_chunks(clf, female, 60.0f, 1000);
        auto snap = clf.snapshot();
        assert(snap.category == SpeakerCategory::Female);
        assert(std::fabs(snap.pitch_hz - 210.0f) < 8.0f);
        assert(snap.confidence >= 0.70f);
    }

    // 4. Child voice (~315 Hz) -> Child
    {
        SpeakerClassifier clf;
        auto child = synth_voice(315.0f, 0.35f, 3500.0f);
        feed_chunks(clf, child, 60.0f, 1000);
        auto snap = clf.snapshot();
        assert(snap.category == SpeakerCategory::Child);
        assert(std::fabs(snap.pitch_hz - 315.0f) < 10.0f);
        assert(snap.confidence >= 0.70f);
    }

    // 5. Speaker switch across >1.5s silence gap: Dad (112 Hz) -> pause -> Child (320 Hz)
    {
        SpeakerClassifier clf;
        auto dad = synth_voice(112.0f, 0.35f, 3500.0f);
        feed_chunks(clf, dad, 60.0f, 1000);
        assert(clf.snapshot().category == SpeakerCategory::Male);

        auto kid = synth_voice(320.0f, 0.35f, 3500.0f);
        feed_chunks(clf, kid, 60.0f, 4000); // 2.65s gap clears prior utterance window
        auto snap = clf.snapshot();
        assert(snap.category == SpeakerCategory::Child);
        assert(std::fabs(snap.pitch_hz - 320.0f) < 10.0f);
    }

    // 6. Quiet floor rejection: RMS below noise gate must be ignored even if pitched
    {
        SpeakerClassifier clf;
        auto quiet = synth_voice(120.0f, 0.35f, 80.0f);
        feed_chunks(clf, quiet, 200.0f, 1000);
        assert(clf.snapshot().category == SpeakerCategory::Unknown);
    }

    std::printf("SPEAKER_CLASSIFIER_TEST_OK\n");
    return 0;
}
