// Offline ARM regression test. Exercises the production capture path without
// opening the speaker, microphone, network or any station services.
#include "hw/audio_engine.hpp"
#include "assistant/live_turn_policy.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <ctime>

namespace openstation {
struct AudioCaptureFixture {
    AudioEngine engine;
    std::vector<float> delivered, raw, levels, floors;
    std::vector<bool> aligned;
    explicit AudioCaptureFixture(bool echo, bool noise) {
        engine.cfg_.aec_enable = echo;
        engine.cfg_.ns_enable = noise;
        engine.wav_ring_.resize(AudioEngine::kWavRingMax);
        engine.cap_warmup_frames_ = 8;
        engine.reset_capture_dsp();
        engine.render_reference_.begin(0);
        engine.pcm_cb_ = [this](const int16_t* p, size_t n, float, bool, float level, float noise) {
            aligned.push_back(engine.echo_reference_aligned());
            levels.push_back(level);
            floors.push_back(noise);
            delivered.insert(delivered.end(), p, p+n);
        };
    }

    void frame(const int16_t* mic, const int16_t* stereo, size_t count = 320, int ch = 1) {
        engine.active_channels_.store(ch);
        engine.playing_active_.store(stereo != nullptr);
        if (stereo) {
            const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            // Same samples, two non-integral HAL writes.
            engine.render_reference_.write(stereo, 251, time);
            engine.render_reference_.write(stereo + 502, count*3 - 251, time);
        }
        engine.process_frame(mic, count, ch, ch == 1 ? 16000 : 48000, ch == 1);
        raw.insert(raw.end(), engine.raw_batch_buf_.begin(), engine.raw_batch_buf_.end());
        assert(!engine.apm_errors_.load());
    }

    void check(int source, bool active) {
        assert(engine.aec_source_.load() == source);
        assert(engine.aec_active_.load() == active);
        if (!active) assert(engine.last_erle_db_.load() == 0.0f);
    }
};
} // namespace openstation

using namespace openstation;
constexpr int hz = 16000;
constexpr double pi = 3.141592653589793;

static double energy(const std::vector<float>& x, int start, int end) {
    double e = 0;
    for (int i = start; i < end; ++i) e += x[i] * x[i];
    return e;
}

static double reduction(const std::vector<float>& before, const std::vector<float>& after,
                        int start, int end) {
    return 10 * std::log10(energy(before, start, end) / std::max(1.0, energy(after, start, end)));
}

// Correlation after compensating the APM's fixed analysis/synthesis latency.
static double correlation(const std::vector<float>& x, const std::vector<float>& y,
                          int start, int end, int* aligned = nullptr) {
    // Estimate the fixed latency on a sparse subset, then score all samples.
    int best = 0;
    double score = -1;
    for (int lag = 0; lag <= 480; ++lag) {
        double xy = 0.0, yy = 0.0;
        for (int i = start; i < end; i += 13) {
            xy += x[i] * y[i+lag];
            yy += y[i+lag] * y[i+lag];
        }
        const double r = xy / std::sqrt(std::max(1.0, yy));
        if (r > score) { score = r; best = lag; }
    }
    if (aligned) *aligned = best;
    double xy = 0.0;
    for (int i = start; i < end; ++i) xy += x[i]*y[i+best];
    return xy / std::sqrt(std::max(1.0, energy(x, start, end)*energy(y, start+best, end+best)));
}

static void check_alignment() {
    // Whitened probes with non-round delays, opposite polarity and packets
    // of varying size. No sample of the microphone may be modified.
    RenderAlignment tracker;
    constexpr int n = 4*hz;
    std::vector<float> mic(n), reference(n), clean(n);
    uint32_t rng = 716;
    auto random_sample = [&] {
        rng = rng*1664525u + 1013904223u;
        return (int(rng >> 16) - 32768)*0.15f;
    };
    for (int i = 0; i < n; ++i) {
        reference[i] = clean[i] = random_sample();
        const int d = i < hz ? 1211 : i < 2*hz ? 2171 : 731;
        mic[i] = i < d ? 0 : -0.21f*reference[i-d] + 0.015f*random_sample();
    }
    const auto original = mic;
    for (int i = 0; i < n;) {
        const int count = std::min(n-i, 17 + (i*37)%389);
        tracker.process(mic.data()+i, reference.data()+i, count);
        i += count;
        if (i%hz > hz/4) {
            const int delay = i < hz ? 1211 : i < 2*hz ? 2171 : 731;
            assert(tracker.delay_ms() == (delay+8)/16);
            assert(reference[i-1] == clean[i-1-delay+16*RenderAlignment::headroom_ms]);
        }
    }
    assert(mic == original);
    // Real Max rev35f delays can approach the old 220 ms search limit.
    // Test a cold, late route through many ring wraps and a 300 ms tail.
    RenderAlignment late;
    constexpr int long_delay = 16*301 + 3;
    auto late_ref = clean;
    for (int i=0; i<n; ++i)
        mic[i] = i < long_delay ? 0 : -0.2f*clean[i-long_delay];
    late.process(mic.data(),late_ref.data(),n);
    assert(late.settled() && late.delay_ms()==301);
    assert(late_ref.back()==clean[n-1-long_delay+16*RenderAlignment::headroom_ms]);
    // Pause shorter than a sentence, reset on an explicit cancel and reject
    // a loud but unrelated voice. A delay lock cannot replay cancelled audio.
    std::vector<float> zeros(hz,0);
    tracker.process(zeros.data(), zeros.data(), zeros.size());
    assert(tracker.delay_ms() == 46);
    tracker.reset();
    for (int i = 0; i < n; ++i) mic[i] = random_sample();
    reference = clean;
    tracker.process(mic.data(), reference.data(), n);
    assert(tracker.delay_ms() == 0 && reference == clean);

    tracker.reset();
    for (int i = 0; i < n; ++i) {
        reference[i] = 4500*std::sin(2*pi*500*i/hz);
        mic[i] = i < 1200 ? 0 : 0.3f*reference[i-1200];
    }
    tracker.process(mic.data(), reference.data(), n);
    assert(tracker.shift_ms() == 0);
}

static void check_reference() {
    RenderReference ref;
    ref.begin(9);
    std::vector<int16_t> stereo(960*2, 2000);
    float out[320];
    ref.write(stereo.data(), 960, 1000);
    assert(ref.read(out, 320, 9, 1001) == 320);
    assert(std::abs(out[319] - 2000.0f) < 1.0f);
    assert(!ref.read(out, 320, 9, 1020));
    for (float v : out) assert(v == 0.0f);
    ref.write(stereo.data(), 960, 1100);
    assert(!ref.read(out, 320, 10, 1101)); // cancelled playback
    ref.begin(10);
    ref.write(stereo.data(), 960, 1200);
    assert(!ref.read(out, 320, 10, 1550)); // stalled capture
    for (int i = 0; i < 80; ++i) ref.write(stereo.data(), 960, 1600);
    int total = 0;
    while (ref.read(out, 320, 10, 1601)) total += 320;
    assert(total == 3840); // bounded backlog
    for (int freq : {1000, 12000}) {
        SpeechDecimator dec;
        double e = 0;
        for (int i = 0; i < 4800; ++i) {
            float y;
            if (dec.push(std::sin(2*pi*freq*i/48000), y) && i >= 480) e += y*y;
        }
        if (freq == 1000) assert(e > 700 && e < 740);
        else assert(e < 0.01); // 12 kHz must not fold back into speech at 4 kHz
    }
}

static void check_mono(int delay_ms) {
    constexpr int n = 7 * hz;
    const int delay = 16 * delay_ms;
    std::vector<int16_t> render(n * 6), mic(n);
    std::vector<float> far(n), near(n);
    uint32_t seed = 937;
    auto noise = [&] {
        seed = 1664525u * seed + 1013904223u;
        return (int(seed >> 16) - 32768) / 32768.0;
    };
    double f = 0;
    for (int i = 0; i < n; ++i) {
        const double t = double(i) / hz;
        f = 0.74*f + 0.26*noise();
        far[i] = 11000*f + 1850*std::sin(2*pi*310*t);
        for (int j = 0; j < 6; ++j) render[i*6+j] = int16_t(far[i]);
        const double a = 2*pi*(184*t + 1.8*std::sin(2*pi*2.7*t));
        if (i >= 4*hz && i < 6*hz)
            near[i] = (0.65 + 0.35*std::cos(2*pi*4.3*t)) *
                (1500*std::sin(a) + 850*std::sin(3*a) + 520*std::cos(5*a) + 300*std::cos(8*a));
        double echo = 0;
        if (i >= delay+800) echo = 0.25*far[i-delay] - 0.08*far[i-delay-93] + 0.04*far[i-delay-800];
        mic[i] = int16_t(echo + 60*noise() + near[i]);
    }
    AudioCaptureFixture bypass(false, false), enhanced(true, true), clean(false, false);
    std::vector<int16_t> reference(near.begin(), near.end());
    for (int i = 0; i < n; i += 320) {
        clean.frame(reference.data()+i, nullptr);
        bypass.frame(mic.data()+i, render.data()+6*i);
        enhanced.frame(mic.data()+i, render.data()+6*i);
    }
    assert(enhanced.delivered.size() == n);
    enhanced.check(1, true);
    const double raw = reduction(bypass.raw, enhanced.raw, 3*hz, 4*hz);
    const double out = reduction(bypass.delivered, enhanced.delivered, 3*hz, 4*hz);
    // Compare identical mic front ends: the fixed 100 Hz high-pass has
    // phase delay even on speech recorded in complete silence.
    const double corr = correlation(clean.raw, enhanced.delivered, 4*hz+3200, 6*hz-800);
    const double clean_corr = correlation(clean.raw, enhanced.raw, 4*hz+3200, 6*hz-800);
    std::fprintf(stderr, "Double-talk correlation vs filtered clean voice: %.3f\n", clean_corr);
    const double gain = -reduction(near, enhanced.raw, 4*hz+3200, 6*hz-800);
    std::fprintf(stderr,"AAudio %d ms: pre-AGC %.1f dB, output %.1f dB, double-talk corr %.3f, level %.1f dB\n",
                 delay_ms, raw, out, corr, gain);
    assert(raw > 20 && out > 20 && clean_corr > 0.89 && corr > 0.85 && gain > -4.0 && gain < 3.0);
    int16_t silence[320] = {};
    for (int i = 0; i < 30; ++i) enhanced.frame(silence, nullptr);
    enhanced.check(1, false);
    bypass.check(0, false);
}

static void check_noise() {
    AudioCaptureFixture bypass(false, false), enhanced(true, true);
    uint32_t seed = 96;
    std::vector<int16_t> mic(6*hz);
    for (int i = 0; i < 6*hz; ++i) {
        seed = 1664525u * seed + 1013904223u;
        mic[i] = int16_t((i < hz ? 0.05 : 1.0) * (400*std::sin(2*pi*125*i/hz) +
            180*std::cos(2*pi*250*i/hz) + 0.009*(int(seed >> 16)-32768)));
    }
    for (int i = 0; i < 6*hz; i += 320) {
        enhanced.frame(mic.data()+i, nullptr);
        bypass.frame(mic.data()+i, nullptr);
    }
    const double raw = reduction(bypass.raw, enhanced.raw, 5*hz, 6*hz);
    const double out = reduction(bypass.delivered, enhanced.delivered, 5*hz, 6*hz);
    std::fprintf(stderr, "Fan + broadband noise: pre-AGC %.1f dB, output %.1f dB\n", raw, out);
    assert(raw > 7 && out > 7);
    enhanced.check(1, false);
}

static void check_array() {
    AudioCaptureFixture a(true, true);
    std::vector<int16_t> raw(1024*16);
    uint32_t seed = 614;
    for (int i = 0; i < 150; ++i) {
        for (int j = 0; j < 1024; ++j) {
            seed = 1664525u * seed + 1013904223u;
            raw[16*j+8] = raw[16*j+9] = int16_t(seed >> 18);
        }
        a.frame(raw.data(), nullptr, 1024, 16);
    }
    a.check(2, true);
    assert(a.delivered.size() == 150*1024/3);
    float peak = 0;
    for (auto v : a.delivered) peak = std::max(peak, std::abs(v));
    const double rms = std::sqrt(energy(a.delivered, 0, a.delivered.size()) / a.delivered.size());
    std::fprintf(stderr, "Silent array with active loopback: peak %.1f, RMS %.2f\n", peak, rms);
    assert(peak == 0.0f && rms == 0.0);

    // Empty default loopback on a revision with actual playback on 10/11.
    AudioCaptureFixture secondary(true, true);
    for (int j = 0; j < 1024; ++j) {
        raw[16*j+10] = raw[16*j+11] = raw[16*j+8];
        raw[16*j+8] = raw[16*j+9] = 0;
    }
    secondary.frame(raw.data(), nullptr, 1024, 16);
    secondary.check(2, true);
    AudioConfig cfg;
    cfg.loopback_channel = 0; // misconfiguration must never use mic 0 as its own reference
    secondary.engine.update_config(cfg);
    secondary.frame(raw.data(), nullptr, 1024, 16);
    secondary.check(1, false);
    cfg.aec_enable = false;
    secondary.engine.update_config(cfg);
    secondary.frame(raw.data(), nullptr, 1024, 16);
    secondary.check(0, false);
    cfg.aec_enable = true;
    cfg.ns_enable = false;
    cfg.loopback_channel = 10;
    secondary.engine.update_config(cfg);
    secondary.frame(raw.data(), nullptr, 1024, 16);
    secondary.check(2, true);
}

// Optional additional speech fixtures. Input is mono 16 kHz s16le, at
// least 16 s of far-end audio and 10 s of separate near-end speech.
enum class Scene { Dialogue, Soft, Jump, Fan, Interrupted, Vqe, EchoOnly };

static void check_speech(const char* far_path, const char* near_path, Scene scene,
                         const char* label, bool save_pcm, bool regression) {
    constexpr int n = 16*hz;
    std::vector<int16_t> far(n), near(10*hz);
    auto read = [](const char* path, std::vector<int16_t>& data) {
        std::ifstream file(path, std::ios::binary);
        file.read(reinterpret_cast<char*>(data.data()), data.size()*sizeof(int16_t));
        assert(file.good());
    };
    read(far_path, far);
    read(near_path, near);
    std::vector<int16_t> stereo(6*n), mic(n), reference(n);
    const bool playback = scene != Scene::Fan;
    const bool echo_only = scene == Scene::EchoOnly;
    const bool jump = scene == Scene::Jump || echo_only;
    const float volume = scene == Scene::Dialogue ? 0.35f : 0.12f;
    uint32_t seed = 919;
    for (int i = 0; i < n; ++i) {
        if (!playback || (scene == Scene::Interrupted && (i % (2*hz)) > hz*1.6)) far[i] = 0;
        for (int j = 0; j < 6; ++j) stereo[i*6+j] = far[i];
        if (!echo_only && i >= 5*hz && i < 15*hz) reference[i] = int16_t(volume*near[i-5*hz]);
        seed = 1664525u * seed + 1013904223u;
        const double noise = 0.003*(int(seed >> 16)-32768) + 60*std::sin(2*pi*140*i/hz);
        // Change delay both during far-end-only speech and double talk.
        int delay = 1211;
        if (jump && i >= 3*hz && i < 9*hz) delay += 960;
        if (jump && i >= 9*hz) delay -= 480;
        const int at = i - delay;
        const double echo = scene != Scene::Vqe && at > 1340 ? 0.24*far[at] + 0.09*far[at-319] - 0.04*far[at-1339] : 0;
        const double noise_scale = !playback && i > hz ? 3.0 : 1.0;
        const double volume_step = echo_only && i >= 6*hz && i < 12*hz ? 1.65 : 1.0;
        mic[i] = int16_t(std::clamp(reference[i] + volume_step*echo + noise_scale*noise, -32768., 32767.));
    }
    AudioCaptureFixture bypass(false,false), enhanced(true,true), clean(false,false);
    for (int i = 0; i < n; i += 320) {
        clean.frame(reference.data()+i, nullptr);
        bypass.frame(mic.data()+i, playback ? stereo.data()+6*i : nullptr);
    }
    const auto start = std::clock();
    for (int i = 0; i < n; i += 320)
        enhanced.frame(mic.data()+i, playback ? stereo.data()+6*i : nullptr);
    const double cpu = 100.0 * (std::clock()-start) / CLOCKS_PER_SEC / 16.0;
    const double raw = reduction(bypass.raw, enhanced.raw, 2*hz, 5*hz);
    const double out = reduction(bypass.delivered, enhanced.delivered, 2*hz, 5*hz);
    const double before = correlation(clean.raw, bypass.raw, 5*hz, 15*hz);
    int lag = 0;
    const double after = correlation(clean.raw, enhanced.raw, 5*hz, 15*hz, &lag);
    const double level = echo_only ? 0 : -reduction(clean.raw, enhanced.raw, 5*hz, 15*hz);
    const double voice = echo_only ? 0 : level + 20*std::log10(std::max(after, 1e-6));
    const double opening = reduction(bypass.raw, enhanced.raw, hz/4, hz);
    const double step = reduction(bypass.raw, enhanced.raw, 3*hz, 3*hz+hz/2);
    std::fprintf(stderr,"%s: raw %.1f out %.1f opening %.1f step %.1f dB; corr %.3f -> %.3f; voice %.1f dB; lag %d; cpu %.2f%%\n",
                 label, raw, out, opening, step, before, after, voice, lag, cpu);
    if (playback) {
        EchoTracker echo;
        BargeInGate gate;
        int first = -1;
        for (int i = 0; i < n; i += 320) {
            echo.feed_reference(far.data()+i, 320);
            float rms = enhanced.levels[i/320], floor = enhanced.floors[i/320];
            const bool explained = echo.observe(rms, floor, enhanced.aligned[i/320], true);
            auto event = gate.feed(rms, floor, true, true, true, true, explained, rms, floor);
            if (event == BargeInGate::Result::TriggerBargeIn) { first = i/16 + 20; break; }
        }
        if (echo_only) {
            assert(first == -1);
            std::fprintf(stderr, "Echo only: no false interruptions in 16 s\n");
        } else {
            std::fprintf(stderr, "%s: barge-in at %d ms (near track starts at 5000 ms)\n", label, first);
            if (regression) assert(first >= 5200 && first <= 5600);
        }
    }
    if (save_pcm) {
        auto write = [&](const char* suffix, const std::vector<float>& data) {
            std::ofstream file(std::string(label)+suffix, std::ios::binary);
            file.write(reinterpret_cast<const char*>(data.data()), data.size()*sizeof(float));
            assert(file.good());
        };
        write("-in.f32", bypass.raw);
        write("-out.f32", enhanced.raw);
        write("-voice.f32", clean.raw);
        write("-agc.f32", enhanced.delivered);
    }
    // Absolute thresholds refer only to the paired Russian TTS test recordings.
    if (regression && !echo_only) {
        assert(lag == 224 && after > before && voice > -4.5);
        if (scene == Scene::Dialogue) assert(raw > 28 && out > 28 && after > 0.91);
        else if (scene == Scene::Fan) assert(raw > 16 && after > 0.87);
        else if (scene == Scene::Vqe) assert(raw > 20 && after > 0.95);
        else if (jump) assert(raw > 24 && after > 0.75);
        else assert(raw > 28 && after > 0.79);
    }
}

int main(int argc, char** argv) {
    check_alignment();
    check_reference();
    check_noise();
    check_mono(40);
    check_mono(115);
    check_array();
    if (argc >= 3) {
        const bool dump = argc == 4 && std::string(argv[3]) == "--dump";
        const bool regression = argc == 4 && std::string(argv[3]) == "--regression";
        check_speech(argv[1], argv[2], Scene::Dialogue, "dialogue", dump, regression);
        check_speech(argv[1], argv[2], Scene::Soft, "soft", dump, regression);
        check_speech(argv[1], argv[2], Scene::Jump, "jump", dump, regression);
        check_speech(argv[1], argv[2], Scene::Fan, "fan", dump, regression);
        check_speech(argv[1], argv[2], Scene::Interrupted, "interrupted", dump, regression);
        check_speech(argv[1], argv[2], Scene::Vqe, "vqe", false, regression);
        check_speech(argv[1], argv[2], Scene::EchoOnly, "echo-only", false, regression);
    }
}
