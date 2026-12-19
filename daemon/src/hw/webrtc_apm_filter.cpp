#include "hw/webrtc_apm_filter.hpp"

#include "modules/audio_processing/include/audio_processing.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace openstation {

std::unique_ptr<webrtc::EchoControlFactory> make_station_echo_control(bool export_linear);

struct WebRtcApmFilter::Impl {
    rtc::scoped_refptr<webrtc::AudioProcessing> apm;
};

WebRtcApmFilter::WebRtcApmFilter() : impl_(std::make_unique<Impl>()) {}

WebRtcApmFilter::~WebRtcApmFilter() = default;

void WebRtcApmFilter::configure(bool enable_aec3, bool enable_ns, int ns_level, bool hpf) {
    ns_level = std::clamp(ns_level, 0, 3);
    if (!dirty_ && impl_->apm &&
        aec3_enabled_ == enable_aec3 &&
        ns_enabled_ == enable_ns &&
        ns_level_ == ns_level &&
        hpf_enabled_ == hpf) {
        return;
    }
    aec3_enabled_ = enable_aec3;
    ns_enabled_ = enable_ns;
    ns_level_ = ns_level;
    hpf_enabled_ = hpf;
    dirty_ = true;
    rebuild_locked();
}

void WebRtcApmFilter::rebuild_locked() {
    // APM always creates a controller if a factory is registered. Rebuild
    // on actual configuration changes so switching AEC off really bypasses it.
    webrtc::AudioProcessingBuilder builder;
    if (aec3_enabled_) builder.SetEchoControlFactory(make_station_echo_control(ns_enabled_));
    impl_->apm = builder.Create();
    clear_stream_state();
    if (!impl_->apm) { ++errors_; return; }

    webrtc::AudioProcessing::Config cfg;
    cfg.pipeline.maximum_internal_processing_rate = 32000;
    cfg.high_pass_filter.enabled = hpf_enabled_;
    cfg.high_pass_filter.apply_in_full_band = true;

    cfg.echo_canceller.enabled = aec3_enabled_;
    cfg.echo_canceller.mobile_mode = false; // Full EchoCanceller3 (AEC3)
    cfg.echo_canceller.enforce_high_pass_filtering = hpf_enabled_;
    // Otherwise the bundled APM silently falls back to estimating noise
    // from the uncorrected microphone (including the station's own speech).
    cfg.echo_canceller.export_linear_aec_output = aec3_enabled_ && ns_enabled_;

    cfg.noise_suppression.enabled = ns_enabled_;
    using NsLevel = webrtc::AudioProcessing::Config::NoiseSuppression::Level;
    switch (ns_level_) {
        case 0:  cfg.noise_suppression.level = NsLevel::kLow; break;
        case 2:  cfg.noise_suppression.level = NsLevel::kHigh; break;
        case 3:  cfg.noise_suppression.level = NsLevel::kVeryHigh; break;
        default: cfg.noise_suppression.level = NsLevel::kModerate; break;
    }
    cfg.noise_suppression.analyze_linear_aec_output_when_available = aec3_enabled_;

    // AEC3 computes its own residual estimate. The separate legacy
    // likelihood detector is a diagnostic only; no consumer reads it.
    cfg.residual_echo_detector.enabled = false;
    cfg.gain_controller1.enabled = false;
    cfg.gain_controller2.enabled = false;
    cfg.voice_detection.enabled = ns_enabled_;

    impl_->apm->ApplyConfig(cfg);
    initialize();
}

void WebRtcApmFilter::initialize() {
    webrtc::ProcessingConfig pcfg;
    const webrtc::StreamConfig sc(static_cast<int>(kSampleRateHz), 1);
    pcfg.streams[webrtc::ProcessingConfig::kInputStream] = sc;
    pcfg.streams[webrtc::ProcessingConfig::kOutputStream] = sc;
    pcfg.streams[webrtc::ProcessingConfig::kReverseInputStream] = sc;
    pcfg.streams[webrtc::ProcessingConfig::kReverseOutputStream] = sc;
    dirty_ = impl_->apm->Initialize(pcfg) != webrtc::AudioProcessing::kNoError;
    if (dirty_) ++errors_;
}

void WebRtcApmFilter::clear_stream_state() {
    pending_ = 0;
    buffered_ = false;
    output_.fill(0.0f);
    last_erle_db_ = 0.0f;
    render_tail_ = 0;
    silent_frames_ = 4;
    delay_ms_ = 0;
    voice_detected_ = false;
    errors_ = 0;
}

void WebRtcApmFilter::reset() {
    clear_stream_state();
    if (impl_->apm) initialize();
}

void WebRtcApmFilter::process_one_10ms(float* mic_160, const float* ref_160, int stream_delay_ms) {
    if (!impl_->apm || (!aec3_enabled_ && !ns_enabled_ && !hpf_enabled_)) return;

    constexpr float kToNorm = 1.0f / 32768.0f;
    constexpr float kToPcm = 32768.0f;

    float mic_norm[kFrameSamples];
    bool digital_silence = true;
    for (size_t i = 0; i < kFrameSamples; ++i) {
        const float v = mic_160[i];
        digital_silence &= (v == 0.0f);
        mic_norm[i] = std::clamp(v * kToNorm, -1.0f, 1.0f);
    }

    const webrtc::StreamConfig sc(static_cast<int>(kSampleRateHz), 1);
    double ref_sq = 0.0;
    if (aec3_enabled_) {
        float ref_norm[kFrameSamples];
        if (ref_160) {
            for (size_t i = 0; i < kFrameSamples; ++i) {
                const float r = ref_160[i];
                ref_sq += static_cast<double>(r) * r;
                ref_norm[i] = std::clamp(r * kToNorm, -1.0f, 1.0f);
            }
        } else {
            std::memset(ref_norm, 0, sizeof(ref_norm));
        }
        float ref_out[kFrameSamples];
        float* ref_in_ptr = ref_norm;
        float* ref_out_ptr = ref_out;
        if (impl_->apm->ProcessReverseStream(&ref_in_ptr, sc, sc, &ref_out_ptr) != 0 ||
            impl_->apm->set_stream_delay_ms(std::clamp(stream_delay_ms, 0, 500)) != 0) {
            ++errors_;
            return;
        }
    }

    float* mic_ptr = mic_norm;
    if (impl_->apm->ProcessStream(&mic_ptr, sc, sc, &mic_ptr) != 0) {
        ++errors_;
        return; // Preserve the unmodified mic on processing failure.
    }
    // Allow delayed speech to drain before suppressing synthesized comfort
    // noise on an exactly zero digital input. No amplitude gate on quiet speech.
    silent_frames_ = digital_silence ? std::min(silent_frames_ + 1, 4u) : 0;
    for (size_t i = 0; i < kFrameSamples; ++i)
        mic_160[i] = silent_frames_ == 4 ? 0.0f
            : std::clamp(mic_norm[i] * kToPcm, -32768.0f, 32767.0f);

    const auto stats = impl_->apm->GetStatistics();
    voice_detected_ |= stats.voice_detected.value_or(false);
    if (ref_sq > kFrameSamples * 25.0) render_tail_ = 35; // Room decay and device buffering.
    else if (render_tail_) --render_tail_;
    // The full-band input/output ratio also includes NS attenuation and
    // double-talk. Only report the echo estimator's own measurement.
    const double erle = stats.echo_return_loss_enhancement.value_or(0.0);
    last_erle_db_ = render_tail_ && std::isfinite(erle)
        ? static_cast<float>(std::clamp(erle, 0.0, 80.0)) : 0.0f;
    delay_ms_ = render_tail_ ? std::max(0, stats.delay_ms.value_or(0)) : 0;
}

void WebRtcApmFilter::process(float* mic, const float* ref, size_t count, int stream_delay_ms) {
    voice_detected_ = false;
    if (!mic || !count || (!aec3_enabled_ && !ns_enabled_ && !hpf_enabled_)) return;
    if (dirty_ || !impl_->apm) rebuild_locked();
    if (dirty_ || !impl_->apm) return;

    if (!buffered_ && count % kFrameSamples == 0) {
        for (size_t off = 0; off < count; off += kFrameSamples)
            process_one_10ms(mic + off, ref ? ref + off : nullptr, stream_delay_ms);
        return;
    }
    buffered_ = true;
    for (size_t pos = 0; pos < count;) {
        const size_t n = std::min(count - pos, kFrameSamples - pending_);
        std::copy_n(mic + pos, n, pending_mic_.data() + pending_);
        if (ref) std::copy_n(ref + pos, n, pending_ref_.data() + pending_);
        else std::fill_n(pending_ref_.data() + pending_, n, 0.0f);
        std::copy_n(output_.data() + pending_, n, mic + pos);
        pending_ += n;
        pos += n;
        if (pending_ == kFrameSamples) {
            process_one_10ms(pending_mic_.data(), pending_ref_.data(), stream_delay_ms);
            output_.swap(pending_mic_);
            pending_ = 0;
        }
    }
}

} // namespace openstation
