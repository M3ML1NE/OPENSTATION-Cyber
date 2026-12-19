cmake_minimum_required(VERSION 3.18)

# WebRTC Audio Processing v1.3 (EchoCanceller3 + NoiseSuppressor + HPF)
set(_w "${CMAKE_CURRENT_SOURCE_DIR}/webrtc")

set(_WEBRTC_SOURCES
    # api
    "${_w}/api/audio/audio_frame.cc"
    "${_w}/api/audio/channel_layout.cc"
    "${_w}/api/audio/echo_canceller3_config.cc"
    "${_w}/api/audio_codecs/audio_decoder.cc"
    "${_w}/api/audio_codecs/audio_encoder.cc"
    "${_w}/api/rtp_headers.cc"
    "${_w}/api/rtp_packet_info.cc"
    "${_w}/api/task_queue/task_queue_base.cc"
    "${_w}/api/units/data_rate.cc"
    "${_w}/api/units/data_size.cc"
    "${_w}/api/units/frequency.cc"
    "${_w}/api/units/time_delta.cc"
    "${_w}/api/units/timestamp.cc"
    "${_w}/api/video/color_space.cc"
    "${_w}/api/video/hdr_metadata.cc"
    "${_w}/api/video/video_content_type.cc"
    "${_w}/api/video/video_timing.cc"

    # rtc_base
    "${_w}/rtc_base/checks.cc"
    "${_w}/rtc_base/event.cc"
    "${_w}/rtc_base/event_tracer.cc"
    "${_w}/rtc_base/experiments/field_trial_parser.cc"
    "${_w}/rtc_base/logging.cc"
    "${_w}/rtc_base/memory/aligned_malloc.cc"
    "${_w}/rtc_base/platform_thread.cc"
    "${_w}/rtc_base/platform_thread_types.cc"
    "${_w}/rtc_base/race_checker.cc"
    "${_w}/rtc_base/string_encode.cc"
    "${_w}/rtc_base/string_to_number.cc"
    "${_w}/rtc_base/string_utils.cc"
    "${_w}/rtc_base/strings/string_builder.cc"
    "${_w}/rtc_base/synchronization/mutex.cc"
    "${_w}/rtc_base/synchronization/rw_lock_wrapper.cc"
    "${_w}/rtc_base/synchronization/yield.cc"
    "${_w}/rtc_base/synchronization/yield_policy.cc"
    "${_w}/rtc_base/system/file_wrapper.cc"
    "${_w}/rtc_base/time_utils.cc"
    "${_w}/rtc_base/zero_memory.cc"

    # system_wrappers
    "${_w}/system_wrappers/source/cpu_features.cc"
    "${_w}/system_wrappers/source/field_trial.cc"
    "${_w}/system_wrappers/source/metrics.cc"
    "${_w}/system_wrappers/source/sleep.cc"

    # common_audio
    "${_w}/common_audio/audio_converter.cc"
    "${_w}/common_audio/audio_util.cc"
    "${_w}/common_audio/channel_buffer.cc"
    "${_w}/common_audio/fir_filter_c.cc"
    "${_w}/common_audio/fir_filter_factory.cc"
    "${_w}/common_audio/real_fourier.cc"
    "${_w}/common_audio/real_fourier_ooura.cc"
    "${_w}/common_audio/resampler/push_resampler.cc"
    "${_w}/common_audio/resampler/push_sinc_resampler.cc"
    "${_w}/common_audio/resampler/resampler.cc"
    "${_w}/common_audio/resampler/sinc_resampler.cc"
    "${_w}/common_audio/resampler/sinusoidal_linear_chirp_source.cc"
    "${_w}/common_audio/ring_buffer.c"
    "${_w}/common_audio/signal_processing/auto_correlation.c"
    "${_w}/common_audio/signal_processing/auto_corr_to_refl_coef.c"
    "${_w}/common_audio/signal_processing/complex_bit_reverse.c"
    "${_w}/common_audio/signal_processing/complex_fft.c"
    "${_w}/common_audio/signal_processing/copy_set_operations.c"
    "${_w}/common_audio/signal_processing/cross_correlation.c"
    "${_w}/common_audio/signal_processing/division_operations.c"
    "${_w}/common_audio/signal_processing/dot_product_with_scale.cc"
    "${_w}/common_audio/signal_processing/downsample_fast.c"
    "${_w}/common_audio/signal_processing/energy.c"
    "${_w}/common_audio/signal_processing/filter_ar.c"
    "${_w}/common_audio/signal_processing/filter_ar_fast_q12.c"
    "${_w}/common_audio/signal_processing/filter_ma_fast_q12.c"
    "${_w}/common_audio/signal_processing/get_hanning_window.c"
    "${_w}/common_audio/signal_processing/get_scaling_square.c"
    "${_w}/common_audio/signal_processing/ilbc_specific_functions.c"
    "${_w}/common_audio/signal_processing/levinson_durbin.c"
    "${_w}/common_audio/signal_processing/lpc_to_refl_coef.c"
    "${_w}/common_audio/signal_processing/min_max_operations.c"
    "${_w}/common_audio/signal_processing/randomization_functions.c"
    "${_w}/common_audio/signal_processing/real_fft.c"
    "${_w}/common_audio/signal_processing/refl_coef_to_lpc.c"
    "${_w}/common_audio/signal_processing/resample.c"
    "${_w}/common_audio/signal_processing/resample_48khz.c"
    "${_w}/common_audio/signal_processing/resample_by_2.c"
    "${_w}/common_audio/signal_processing/resample_by_2_internal.c"
    "${_w}/common_audio/signal_processing/resample_fractional.c"
    "${_w}/common_audio/signal_processing/spl_init.c"
    "${_w}/common_audio/signal_processing/spl_inl.c"
    "${_w}/common_audio/signal_processing/spl_sqrt.c"
    "${_w}/common_audio/signal_processing/splitting_filter.c"
    "${_w}/common_audio/signal_processing/sqrt_of_one_minus_x_squared.c"
    "${_w}/common_audio/signal_processing/vector_scaling_operations.c"
    "${_w}/common_audio/smoothing_filter.cc"
    "${_w}/common_audio/third_party/ooura/fft_size_128/ooura_fft.cc"
    "${_w}/common_audio/third_party/ooura/fft_size_256/fft4g.cc"
    "${_w}/common_audio/third_party/spl_sqrt_floor/spl_sqrt_floor.c"
    "${_w}/common_audio/vad/vad.cc"
    "${_w}/common_audio/vad/vad_core.c"
    "${_w}/common_audio/vad/vad_filterbank.c"
    "${_w}/common_audio/vad/vad_gmm.c"
    "${_w}/common_audio/vad/vad_sp.c"
    "${_w}/common_audio/vad/webrtc_vad.c"
    "${_w}/common_audio/wav_file.cc"
    "${_w}/common_audio/wav_header.cc"
    "${_w}/common_audio/window_generator.cc"

    # isac vad + third_party fft/pffft/rnnoise
    "${_w}/modules/audio_coding/codecs/isac/main/source/filter_functions.c"
    "${_w}/modules/audio_coding/codecs/isac/main/source/isac_vad.c"
    "${_w}/modules/audio_coding/codecs/isac/main/source/pitch_estimator.c"
    "${_w}/modules/audio_coding/codecs/isac/main/source/pitch_filter.c"
    "${_w}/modules/third_party/fft/fft.c"
    "${_w}/third_party/pffft/src/pffft.c"
    "${_w}/third_party/rnnoise/src/rnn_vad_weights.cc"

    # modules/audio_processing (AEC3 + NS + HPF + AGC2 + APM core)
    "${_w}/modules/audio_processing/aec_dump/null_aec_dump_factory.cc"
    "${_w}/modules/audio_processing/aec3/adaptive_fir_filter.cc"
    "${_w}/modules/audio_processing/aec3/adaptive_fir_filter_erl.cc"
    "${_w}/modules/audio_processing/aec3/aec3_common.cc"
    "${_w}/modules/audio_processing/aec3/aec3_fft.cc"
    "${_w}/modules/audio_processing/aec3/aec_state.cc"
    "${_w}/modules/audio_processing/aec3/alignment_mixer.cc"
    "${_w}/modules/audio_processing/aec3/api_call_jitter_metrics.cc"
    "${_w}/modules/audio_processing/aec3/block_buffer.cc"
    "${_w}/modules/audio_processing/aec3/block_delay_buffer.cc"
    "${_w}/modules/audio_processing/aec3/block_framer.cc"
    "${_w}/modules/audio_processing/aec3/block_processor.cc"
    "${_w}/modules/audio_processing/aec3/block_processor_metrics.cc"
    "${_w}/modules/audio_processing/aec3/clockdrift_detector.cc"
    "${_w}/modules/audio_processing/aec3/coarse_filter_update_gain.cc"
    "${_w}/modules/audio_processing/aec3/comfort_noise_generator.cc"
    "${_w}/modules/audio_processing/aec3/decimator.cc"
    "${_w}/modules/audio_processing/aec3/dominant_nearend_detector.cc"
    "${_w}/modules/audio_processing/aec3/downsampled_render_buffer.cc"
    "${_w}/modules/audio_processing/aec3/echo_audibility.cc"
    "${_w}/modules/audio_processing/aec3/echo_canceller3.cc"
    "${_w}/modules/audio_processing/aec3/echo_path_delay_estimator.cc"
    "${_w}/modules/audio_processing/aec3/echo_path_variability.cc"
    "${_w}/modules/audio_processing/aec3/echo_remover.cc"
    "${_w}/modules/audio_processing/aec3/echo_remover_metrics.cc"
    "${_w}/modules/audio_processing/aec3/erle_estimator.cc"
    "${_w}/modules/audio_processing/aec3/erl_estimator.cc"
    "${_w}/modules/audio_processing/aec3/fft_buffer.cc"
    "${_w}/modules/audio_processing/aec3/filter_analyzer.cc"
    "${_w}/modules/audio_processing/aec3/frame_blocker.cc"
    "${_w}/modules/audio_processing/aec3/fullband_erle_estimator.cc"
    "${_w}/modules/audio_processing/aec3/matched_filter.cc"
    "${_w}/modules/audio_processing/aec3/matched_filter_lag_aggregator.cc"
    "${_w}/modules/audio_processing/aec3/moving_average.cc"
    "${_w}/modules/audio_processing/aec3/refined_filter_update_gain.cc"
    "${_w}/modules/audio_processing/aec3/render_buffer.cc"
    "${_w}/modules/audio_processing/aec3/render_delay_buffer.cc"
    "${_w}/modules/audio_processing/aec3/render_delay_controller.cc"
    "${_w}/modules/audio_processing/aec3/render_delay_controller_metrics.cc"
    "${_w}/modules/audio_processing/aec3/render_signal_analyzer.cc"
    "${_w}/modules/audio_processing/aec3/residual_echo_estimator.cc"
    "${_w}/modules/audio_processing/aec3/reverb_decay_estimator.cc"
    "${_w}/modules/audio_processing/aec3/reverb_frequency_response.cc"
    "${_w}/modules/audio_processing/aec3/reverb_model.cc"
    "${_w}/modules/audio_processing/aec3/reverb_model_estimator.cc"
    "${_w}/modules/audio_processing/aec3/signal_dependent_erle_estimator.cc"
    "${_w}/modules/audio_processing/aec3/spectrum_buffer.cc"
    "${_w}/modules/audio_processing/aec3/stationarity_estimator.cc"
    "${_w}/modules/audio_processing/aec3/subband_erle_estimator.cc"
    "${_w}/modules/audio_processing/aec3/subband_nearend_detector.cc"
    "${_w}/modules/audio_processing/aec3/subtractor.cc"
    "${_w}/modules/audio_processing/aec3/subtractor_output.cc"
    "${_w}/modules/audio_processing/aec3/subtractor_output_analyzer.cc"
    "${_w}/modules/audio_processing/aec3/suppression_filter.cc"
    "${_w}/modules/audio_processing/aec3/suppression_gain.cc"
    "${_w}/modules/audio_processing/aec3/transparent_mode.cc"
    "${_w}/modules/audio_processing/aecm/aecm_core.cc"
    "${_w}/modules/audio_processing/aecm/aecm_core_c.cc"
    "${_w}/modules/audio_processing/aecm/echo_control_mobile.cc"
    "${_w}/modules/audio_processing/agc/agc.cc"
    "${_w}/modules/audio_processing/agc/agc_manager_direct.cc"
    "${_w}/modules/audio_processing/agc/legacy/analog_agc.cc"
    "${_w}/modules/audio_processing/agc/legacy/digital_agc.cc"
    "${_w}/modules/audio_processing/agc/loudness_histogram.cc"
    "${_w}/modules/audio_processing/agc/utility.cc"
    "${_w}/modules/audio_processing/agc2/adaptive_agc.cc"
    "${_w}/modules/audio_processing/agc2/adaptive_digital_gain_applier.cc"
    "${_w}/modules/audio_processing/agc2/adaptive_mode_level_estimator.cc"
    "${_w}/modules/audio_processing/agc2/adaptive_mode_level_estimator_agc.cc"
    "${_w}/modules/audio_processing/agc2/agc2_testing_common.cc"
    "${_w}/modules/audio_processing/agc2/biquad_filter.cc"
    "${_w}/modules/audio_processing/agc2/compute_interpolated_gain_curve.cc"
    "${_w}/modules/audio_processing/agc2/down_sampler.cc"
    "${_w}/modules/audio_processing/agc2/fixed_digital_level_estimator.cc"
    "${_w}/modules/audio_processing/agc2/gain_applier.cc"
    "${_w}/modules/audio_processing/agc2/interpolated_gain_curve.cc"
    "${_w}/modules/audio_processing/agc2/limiter.cc"
    "${_w}/modules/audio_processing/agc2/limiter_db_gain_curve.cc"
    "${_w}/modules/audio_processing/agc2/noise_level_estimator.cc"
    "${_w}/modules/audio_processing/agc2/noise_spectrum_estimator.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/auto_correlation.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/common.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/features_extraction.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/lp_residual.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/pitch_search.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/pitch_search_internal.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/rnn.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/spectral_features.cc"
    "${_w}/modules/audio_processing/agc2/rnn_vad/spectral_features_internal.cc"
    "${_w}/modules/audio_processing/agc2/saturation_protector.cc"
    "${_w}/modules/audio_processing/agc2/signal_classifier.cc"
    "${_w}/modules/audio_processing/agc2/vad_with_level.cc"
    "${_w}/modules/audio_processing/agc2/vector_float_frame.cc"
    "${_w}/modules/audio_processing/audio_buffer.cc"
    "${_w}/modules/audio_processing/audio_processing_builder_impl.cc"
    "${_w}/modules/audio_processing/audio_processing_impl.cc"
    "${_w}/modules/audio_processing/echo_control_mobile_impl.cc"
    "${_w}/modules/audio_processing/echo_detector/circular_buffer.cc"
    "${_w}/modules/audio_processing/echo_detector/mean_variance_estimator.cc"
    "${_w}/modules/audio_processing/echo_detector/moving_max.cc"
    "${_w}/modules/audio_processing/echo_detector/normalized_covariance_estimator.cc"
    "${_w}/modules/audio_processing/gain_control_impl.cc"
    "${_w}/modules/audio_processing/gain_controller2.cc"
    "${_w}/modules/audio_processing/high_pass_filter.cc"
    "${_w}/modules/audio_processing/include/aec_dump.cc"
    "${_w}/modules/audio_processing/include/audio_frame_proxies.cc"
    "${_w}/modules/audio_processing/include/audio_processing.cc"
    "${_w}/modules/audio_processing/include/audio_processing_statistics.cc"
    "${_w}/modules/audio_processing/include/config.cc"
    "${_w}/modules/audio_processing/level_estimator.cc"
    "${_w}/modules/audio_processing/logging/apm_data_dumper.cc"
    "${_w}/modules/audio_processing/ns/fast_math.cc"
    "${_w}/modules/audio_processing/ns/histograms.cc"
    "${_w}/modules/audio_processing/ns/noise_estimator.cc"
    "${_w}/modules/audio_processing/ns/noise_suppressor.cc"
    "${_w}/modules/audio_processing/ns/ns_fft.cc"
    "${_w}/modules/audio_processing/ns/prior_signal_model.cc"
    "${_w}/modules/audio_processing/ns/prior_signal_model_estimator.cc"
    "${_w}/modules/audio_processing/ns/quantile_noise_estimator.cc"
    "${_w}/modules/audio_processing/ns/signal_model.cc"
    "${_w}/modules/audio_processing/ns/signal_model_estimator.cc"
    "${_w}/modules/audio_processing/ns/speech_probability_estimator.cc"
    "${_w}/modules/audio_processing/ns/suppression_params.cc"
    "${_w}/modules/audio_processing/ns/wiener_filter.cc"
    "${_w}/modules/audio_processing/optionally_built_submodule_creators.cc"
    "${_w}/modules/audio_processing/residual_echo_detector.cc"
    "${_w}/modules/audio_processing/rms_level.cc"
    "${_w}/modules/audio_processing/splitting_filter.cc"
    "${_w}/modules/audio_processing/three_band_filter_bank.cc"
    "${_w}/modules/audio_processing/transient/file_utils.cc"
    "${_w}/modules/audio_processing/transient/moving_moments.cc"
    "${_w}/modules/audio_processing/transient/transient_detector.cc"
    "${_w}/modules/audio_processing/transient/transient_suppressor_impl.cc"
    "${_w}/modules/audio_processing/transient/wpd_node.cc"
    "${_w}/modules/audio_processing/transient/wpd_tree.cc"
    "${_w}/modules/audio_processing/typing_detection.cc"
    "${_w}/modules/audio_processing/utility/cascaded_biquad_filter.cc"
    "${_w}/modules/audio_processing/utility/delay_estimator.cc"
    "${_w}/modules/audio_processing/utility/delay_estimator_wrapper.cc"
    "${_w}/modules/audio_processing/utility/pffft_wrapper.cc"
    "${_w}/modules/audio_processing/vad/gmm.cc"
    "${_w}/modules/audio_processing/vad/pitch_based_vad.cc"
    "${_w}/modules/audio_processing/vad/pitch_internal.cc"
    "${_w}/modules/audio_processing/vad/pole_zero_filter.cc"
    "${_w}/modules/audio_processing/vad/standalone_vad.cc"
    "${_w}/modules/audio_processing/vad/vad_audio_proc.cc"
    "${_w}/modules/audio_processing/vad/vad_circular_buffer.cc"
    "${_w}/modules/audio_processing/vad/voice_activity_detector.cc"
    "${_w}/modules/audio_processing/voice_detection.cc"
)

if(WIN32)
    list(APPEND _WEBRTC_SOURCES "${_w}/rtc_base/synchronization/rw_lock_win.cc")
else()
    list(APPEND _WEBRTC_SOURCES "${_w}/rtc_base/synchronization/rw_lock_posix.cc")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64|i[3-6]86")
    list(APPEND _WEBRTC_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/x86_simd_fallback.cc")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    list(APPEND _WEBRTC_SOURCES
        "${_w}/common_audio/fir_filter_neon.cc"
        "${_w}/common_audio/resampler/sinc_resampler_neon.cc"
        "${_w}/common_audio/signal_processing/cross_correlation_neon.c"
        "${_w}/common_audio/signal_processing/downsample_fast_neon.c"
        "${_w}/common_audio/signal_processing/min_max_operations_neon.c"
        "${_w}/common_audio/third_party/ooura/fft_size_128/ooura_fft_neon.cc"
        "${_w}/modules/audio_processing/aecm/aecm_core_neon.cc"
    )
endif()

add_library(webrtc_apm STATIC ${_WEBRTC_SOURCES})
target_include_directories(webrtc_apm PUBLIC "${_w}")
target_compile_definitions(webrtc_apm PRIVATE
    WEBRTC_LIBRARY_IMPL
    WEBRTC_APM_DEBUG_DUMP=0
    _GNU_SOURCE
    NDEBUG
)
if(ANDROID)
    target_compile_definitions(webrtc_apm PUBLIC WEBRTC_POSIX WEBRTC_LINUX WEBRTC_ANDROID)
elseif(WIN32)
    target_compile_definitions(webrtc_apm PUBLIC WEBRTC_WIN _WIN32 NOMINMAX _USE_MATH_DEFINES)
else()
    target_compile_definitions(webrtc_apm PUBLIC WEBRTC_POSIX WEBRTC_LINUX)
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    target_compile_definitions(webrtc_apm PUBLIC WEBRTC_ARCH_ARM64 WEBRTC_HAS_NEON)
endif()

target_compile_options(webrtc_apm PRIVATE -O2 -w -ffunction-sections -fdata-sections)
target_link_libraries(webrtc_apm PUBLIC
    absl::base
    absl::optional
    absl::strings
    absl::synchronization
    absl::variant
    absl::span
    absl::type_traits
)
if(ANDROID)
    target_link_libraries(webrtc_apm PRIVATE log m)
elseif(NOT WIN32)
    target_link_libraries(webrtc_apm PRIVATE m pthread)
endif()
