#include "modules/audio_processing/aec3/echo_canceller3.h"

namespace openstation {
namespace {

class StationEchoFactory final : public webrtc::EchoControlFactory {
public:
    explicit StationEchoFactory(bool export_linear) : export_linear_(export_linear) {}

    std::unique_ptr<webrtc::EchoControl> Create(int rate, int render_channels, int mic_channels) override {
        auto cfg = webrtc::EchoCanceller3::CreateDefaultConfig(render_channels, mic_channels);
        // APM allocates the output buffer. AEC3 must separately enable the
        // matching framer so that NS can use the linear estimate.
        cfg.filter.export_linear_aec_output = export_linear_;

        // A short spoken reply often ends before the default 2.5 s startup
        // phase does. Keep the 4 ms blocks but converge earlier on a new path.
        cfg.filter.initial_state_seconds = 0.6f;
        cfg.filter.config_change_duration_blocks = 75;
        cfg.delay.delay_selection_thresholds = {4, 12};
        cfg.render_levels.active_render_limit = 50.0f;
        cfg.render_levels.poor_excitation_render_limit = 80.0f;

        // Preserve the onset and upper harmonics of a second voice. These
        // parameters only relax the residual mask in near-end mode.
        auto& dominant = cfg.suppressor.dominant_nearend_detection;
        dominant.enr_threshold = 0.75f;
        dominant.snr_threshold = 10.0f;
        dominant.trigger_threshold = 4;
        dominant.hold_duration = 65;
        cfg.erle.max_l = 10.0f;
        cfg.erle.max_h = 3.0f;
        auto& near = cfg.suppressor.nearend_tuning;
        near.mask_lf = {1.29f, 1.3f, 0.3f};
        near.mask_hf = {0.75f, 1.1f, 0.3f};
        near.max_inc_factor = 2.5f;
        webrtc::EchoCanceller3Config::Validate(&cfg);
        return std::make_unique<webrtc::EchoCanceller3>(cfg, rate, render_channels, mic_channels);
    }

private:
    const bool export_linear_;
};

} // namespace

std::unique_ptr<webrtc::EchoControlFactory> make_station_echo_control(bool export_linear) {
    return std::make_unique<StationEchoFactory>(export_linear);
}
} // namespace openstation
