#include "hw/webrtc_apm_filter.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

using namespace openstation;

static float compute_rms(const float* buf, size_t n) {
    double sq = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sq += static_cast<double>(buf[i]) * buf[i];
    }
    return n > 0 ? static_cast<float>(std::sqrt(sq / static_cast<double>(n))) : 0.0f;
}

int main() {
    // 1. Stationary noise suppression (NS2): suppresses constant deterministic white-ish noise.
    {
        WebRtcApmFilter ns;
        ns.configure(false, true, 1 /*kModerate*/, true);
        assert(!ns.aec3_enabled());
        assert(ns.ns_enabled());

        uint32_t rng = 0x12345678u;
        auto next_noise = [&]() -> float {
            rng = rng * 1664525u + 1013904223u;
            const int32_t s = static_cast<int32_t>(rng >> 16) - 32768;
            return static_cast<float>(s) * 0.04f; // ~750 RMS stationary broadband hiss
        };

        std::vector<float> frame(320);
        float initial_rms = 0.0f;
        float final_rms = 0.0f;
        for (int b = 0; b < 60; ++b) {
            for (size_t i = 0; i < frame.size(); ++i) frame[i] = next_noise();
            if (b == 0) initial_rms = compute_rms(frame.data(), frame.size());
            ns.process(frame.data(), nullptr, frame.size(), 0);
            if (b >= 50) final_rms += compute_rms(frame.data(), frame.size()) / 10.0f;
        }
        std::fprintf(stderr,"Noise suppression: %.2f dB\n", 20 * std::log10(initial_rms / final_rms));
        assert(initial_rms > 300.0f);
        assert(final_rms < initial_rms * 0.45f);
    }

    // 2. EchoCanceller3 (AEC3) with 4ms delayed far-end reference + NS2.
    {
        WebRtcApmFilter aec;
        aec.configure(true, true, 1, true);
        assert(aec.aec3_enabled());
        assert(aec.ns_enabled());

        constexpr size_t kTotal = 16000 * 2; // 2.0 seconds @ 16 kHz
        std::vector<float> ref(kTotal, 0.0f);
        std::vector<float> mic(kTotal, 0.0f);

        uint32_t rng = 0x9E3779B9u;
        for (size_t i = 0; i < kTotal; ++i) {
            rng = rng * 1664525u + 1013904223u;
            const float n = static_cast<float>(static_cast<int32_t>(rng >> 16) - 32768) * 0.25f;
            const float t = static_cast<float>(i) / 16000.0f;
            ref[i] = n + 4000.0f * std::sin(2.0f * 3.1415926f * 310.0f * t);
        }
        // Echo path: 64 samples delay (4ms) + reflection tap, attenuation ~0.35.
        for (size_t i = 80; i < kTotal; ++i) {
            mic[i] = 0.35f * ref[i - 64] + 0.10f * ref[i - 72];
        }

        float pre_rms_tail = compute_rms(mic.data() + 16000, 16000);
        for (size_t off = 0; off < kTotal; off += 320) {
            aec.process(mic.data() + off, ref.data() + off, 320, 4);
        }
        float post_rms_tail = compute_rms(mic.data() + 16000 + 3200, 16000 - 3200);
        assert(post_rms_tail < pre_rms_tail * 0.20f);
        std::fprintf(stderr, "Synthetic echo attenuation: %.2f dB, linear ERLE: %.2f dB, delay=%d ms\n",
                     20 * std::log10(pre_rms_tail / post_rms_tail), aec.last_erle_db(), aec.delay_ms());
        assert(aec.healthy() && aec.reference_active());
        // ERLE is the adaptive linear filter's estimate, excluding suppression.
        // Allow its estimator time to settle on a stable reference.
        for (int repeat = 0; repeat < 3; ++repeat) {
            std::fill_n(mic.data(), 80, 0.0f);
            for (size_t i = 80; i < kTotal; ++i)
                mic[i] = 0.35f * ref[i - 64] + 0.10f * ref[i - 72];
            aec.process(mic.data(), ref.data(), kTotal, 4);
        }
        std::fprintf(stderr, "Converged linear ERLE: %.2f dB\n", aec.last_erle_db());
        // FullBandErleEstimator caps the linear estimate around 10 dB.
        assert(aec.last_erle_db() > 9.0f && aec.last_erle_db() < 11.0f);
        assert(post_rms_tail < pre_rms_tail * 0.0631f); // >= 24 dB total, including the residual suppressor
    }

    // 3. Unaligned chunk lengths (e.g. 100 samples) preserve length safely without NaN.
    {
        WebRtcApmFilter f;
        f.configure(true, true, 1, true);
        std::vector<float> buf(100, 200.0f);
        std::vector<float> r(100, 100.0f);
        f.process(buf.data(), r.data(), buf.size(), 6);
        f.process(buf.data(), r.data(), buf.size(), 6);
        for (float v : buf) assert(std::isfinite(v));
    }

    // 4. Irregular ALSA periods produce exactly the same stream with a
    // single fixed frame of delay, not periodic zero gaps in the audio.
    {
        constexpr size_t n = 16000;
        std::vector<float> mic(n), ref(n);
        for (size_t i = 0; i < n; ++i) {
            ref[i] = 3300 * std::sin(i * 0.27);
            mic[i] = 750 * std::cos(i * 0.11) + 0.2f * ref[i];
        }
        auto split = mic;
        WebRtcApmFilter a, b;
        a.configure(true, true, 1, false);
        b.configure(true, true, 1, false);
        a.process(mic.data(), ref.data(), n, 20);
        size_t pos = 0;
        const size_t pieces[] = {17, 341, 320, 1, 142, 633, 33, 99};
        for (size_t i = 0; pos < n; ++i) {
            const size_t count = std::min(n-pos, pieces[i % 8]);
            b.process(split.data()+pos, ref.data()+pos, count, 20);
            pos += count;
        }
        for (size_t i = 0; i < n; ++i) {
            const float expected = i < 160 ? 0.0f : mic[i-160];
            assert(std::fabs(split[i]-expected) < 0.01f);
        }
        b.reset();
        assert(!b.reference_active() && !b.last_erle_db());
        b.process(split.data(), ref.data(), 71);
        b.configure(false, false, 1, false);
        std::vector<float> untouched(320, 321.0f);
        b.process(untouched.data(), nullptr, untouched.size());
        for (float v : untouched) assert(v == 321.0f);
        b.configure(true, false, 1, false);
        std::vector<float> quiet(320, 0.0f);
        b.process(quiet.data(), nullptr, quiet.size());
        assert(b.healthy() && !b.reference_active());
        for (float v : quiet) assert(std::fabs(v) < 1.0f);
    }

    return 0;
}
