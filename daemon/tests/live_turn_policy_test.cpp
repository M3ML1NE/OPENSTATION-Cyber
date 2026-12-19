#include "assistant/live_turn_policy.hpp"

#include <cassert>
#include <cstdint>
#include <vector>

int main() {
    using namespace openstation;

    // Quiet speech / whisper must still advance last voice activity in a quiet room
    // (fixed from the overly high 650 RMS threshold).
    assert(should_update_live_voice_ms(120.0f, 45.0f, false) == true);
    assert(should_update_live_voice_ms(80.0f, 45.0f, false) == false);

    // Higher ambient room noise raises the adaptive threshold above 550.
    assert(should_update_live_voice_ms(400.0f, 300.0f, false) == false);
    assert(should_update_live_voice_ms(560.0f, 300.0f, false) == true);

    // Assistant playback never refreshes user speech activity.
    assert(should_update_live_voice_ms(5000.0f, 45.0f, true) == false);

    // audioStreamEnd gates: require active listening, unsent audio, no playback,
    // fresh speech activity after the last audioStreamEnd and after the model's
    // last audio, and a silence timeout that leads the server VAD by 500 ms
    // (floor 600 ms, silence clamped to [600, 2000] ms).
    assert(should_send_audio_stream_end(false, true, false, 2000, 1000, 0, 3000, 900) == false);
    assert(should_send_audio_stream_end(true, false, false, 2000, 1000, 0, 3000, 900) == false);
    assert(should_send_audio_stream_end(true, true, true, 2000, 1000, 0, 3000, 900) == false);
    assert(should_send_audio_stream_end(true, true, false, 1000, 1000, 0, 3000, 900) == false);
    // User spoke after the model's last audio: end leads the 900 ms server VAD at 600 ms.
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 1500, 2599, 900) == false);
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 1500, 2600, 900) == true);
    // Only noise after the reply (activity not newer than the model audio): never send.
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 2000, 9000, 900) == false);
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 2500, 9000, 900) == false);
    assert(should_send_audio_stream_end(true, true, false, 3000, 1000, 2500, 9000, 900) == true);
    // Silence clamping: 200 -> 600 ms floor, 5000 -> 2000 ms (end at 1500 ms).
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 0, 2599, 200) == false);
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 0, 2600, 200) == true);
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 0, 3499, 5000) == false);
    assert(should_send_audio_stream_end(true, true, false, 2000, 1000, 0, 3500, 5000) == true);

    // Natural pauses shorter than the configured duration stay in one
    // Gemini turn, with a separate transport margin on the server.
    assert(!should_send_audio_stream_end(true,true,false,2000,1000,1500,2750,900,true));
    assert(!should_send_audio_stream_end(true,true,false,2000,1000,1500,2899,900,true));
    assert(should_send_audio_stream_end(true,true,false,2000,1000,1500,2900,900,true));
    assert(!should_send_audio_stream_end(true,true,true,2000,1000,1500,4000,900,true));
    assert(gemini_server_pause_ms(900) == 1250);
    assert(gemini_server_pause_ms(3000) == 3000);
    assert(awaiting_live_answer(1000,0,6000));
    assert(!awaiting_live_answer(1000,1000,6000));
    assert(!awaiting_live_answer(1000,0,9001));
    std::vector<int16_t> continuation(6000, 0);
    continuation.back() = 92;
    keep_continuation_prefix(continuation,true);
    assert(continuation.size() == 3520 && continuation.back() == 92);
    keep_continuation_prefix(continuation,false);
    assert(continuation.empty());

    FollowUpOnset early;
    int16_t block[320]{};
    std::vector<int16_t> spoken;
    auto feed = [&](int start, int count, float rms, bool eligible, bool echo) {
        for (int i = 0; i < count; ++i) {
            block[0] = static_cast<int16_t>(start + i * 20);
            early.observe(block,320,rms,25,start + i * 20,eligible,echo);
        }
    };
    feed(1000,35,180,true,true);
    assert(!early.take(spoken,1700)); // echo only
    feed(2000,35,290,false,false);
    assert(!early.take(spoken,2700)); // active FIFO
    feed(3000,30,30,true,false);
    feed(3600,1,1600,true,false);
    assert(!early.take(spoken,3620)); // tap
    feed(4000,4,125,true,false);
    feed(4080,31,20,true,false);
    assert(early.take(spoken,4700));
    assert(spoken.size() == 11200 && spoken.front() == 4000 && spoken[10880] == 4680);
    assert(!early.take(spoken,4701)); // consume once
    feed(4700,15,28,true,false);
    feed(5000,3,155,true,false);
    spoken.clear();
    assert(early.take(spoken,5060));
    assert(spoken.size() == 18 * 320 && spoken[0] == 4700);
    feed(5100,8,145,true,false);
    feed(5260,1,150,false,false);
    assert(!early.take(spoken,5280)); // inter-chunk gap
    feed(6000,6,150,true,false);
    assert(!early.take(spoken,6400)); // no replay after a stall
    feed(7000,6,150,true,false);
    early.clear();
    assert(!early.take(spoken,7120)); // mute
    feed(8000,6,150,true,false);
    feed(8400,5,20,true,false);
    assert(!early.take(spoken,8500)); // discontinuity

    // Upstream logical reply guard also protects gaps with no physical audio.
    assert(!is_playback_or_reply_guard_active(false, false));
    assert(is_playback_or_reply_guard_active(true, false));
    assert(is_playback_or_reply_guard_active(false, true));
    assert(is_playback_or_reply_guard_active(true, true));

    // Stock spotter health: 5s failover to Sherpa KWS + automatic recovery when FIFO writes resume.
    StockSpotterHealth health;
    assert(!health.healthy && !health.fallback_to_kws);
    assert(health.record_unavailable(1000) == false);
    assert(!health.fallback_to_kws);
    assert(health.record_unavailable(5999) == false);
    assert(!health.fallback_to_kws);
    assert(health.record_unavailable(6000) == true);
    assert(health.fallback_to_kws);
    assert(health.record_unavailable(7000) == false);
    assert(health.record_write_ok() == true);
    assert(health.healthy && !health.fallback_to_kws);
    assert(health.record_write_ok() == false);

    // Recovery resets unhealthy timer cleanly for any later outage.
    assert(health.record_unavailable(10000) == false);
    assert(health.record_write_ok() == false);
    assert(health.record_unavailable(10500) == false);
    assert(health.record_unavailable(15499) == false);
    assert(health.record_unavailable(15500) == true);
    assert(health.fallback_to_kws);
    health.reset();
    assert(!health.healthy && !health.fallback_to_kws && health.unhealthy_since_ms == 0);

    // Safe Echo Guard default: blocks mic during playback even on VQE input when free_barge_in=false
    // so speaker self-echo never self-interrupts; wake-word / button interruption remains active.
    BargeInGate barge;
    assert(barge.feed(50.0f, 40.0f, false, true, true, true) == BargeInGate::Result::Pass);
    // Without VQE input, echo guard drops audio during playback even for loud spikes.
    for (int i = 0; i < 8; ++i) {
        assert(barge.feed(3000.0f, 50.0f, true, false, true, true) == BargeInGate::Result::Drop);
    }
    // With VQE input, low residual echo is dropped; sustained speech frames trigger barge-in.
    assert(barge.feed(120.0f, 80.0f, true, true, true, true) == BargeInGate::Result::Drop);
    for (int i = 0; i < BargeInGate::kTriggerFrames - 1; ++i) {
        assert(barge.feed(900.0f, 80.0f, true, true, true, true) == BargeInGate::Result::Drop);
    }
    assert(barge.feed(900.0f, 80.0f, true, true, true, true) == BargeInGate::Result::TriggerBargeIn);
    // Subsequent playback frames stay unlocked until playback ends.
    assert(barge.feed(100.0f, 80.0f, true, true, true, true) == BargeInGate::Result::Pass);
    assert(barge.feed(100.0f, 80.0f, false, true, true, true) == BargeInGate::Result::Pass);
    assert(!barge.latched);
    // Voice barge-in disabled: mic stays blocked during playback and never triggers.
    for (int i = 0; i < BargeInGate::kTriggerFrames + 3; ++i) {
        assert(barge.feed(3000.0f, 80.0f, true, true, true, false) == BargeInGate::Result::Drop);
    }
    assert(!barge.latched);
    assert(barge.feed(100.0f, 80.0f, false, true, true, false) == BargeInGate::Result::Pass);

    // Off/commands must still block the provider when echo protection is disabled.
    for (bool vqe : {false, true}) {
        for (int i = 0; i < BargeInGate::kTriggerFrames + 3; ++i) {
            assert(barge.feed(3000, 80, true, vqe, false, false) == BargeInGate::Result::Drop);
        }
        assert(!barge.latched);
        assert(barge.feed(3000, 80, false, vqe, false, false) == BargeInGate::Result::Pass);
    }
    // Full mode still triggers a local cancellation with echo protection disabled.
    for (int i = 0; i < BargeInGate::kTriggerFrames - 1; ++i) {
        assert(barge.feed(3000, 80, true, true, false, true, true) == BargeInGate::Result::Drop);
    }
    assert(barge.feed(3000, 80, true, true, false, true, true) == BargeInGate::Result::TriggerBargeIn);
    // Changing to off mid-playback clears the latch immediately.
    assert(barge.feed(3000, 80, true, true, false, false) == BargeInGate::Result::Drop);
    assert(!barge.latched);

    // Losing the cleaned input while latched must require fresh evidence on return.
    for (int i = 0; i < BargeInGate::kTriggerFrames; ++i)
        barge.feed(3000, 80, true, true, true, true);
    assert(barge.latched);
    assert(barge.feed(3000, 80, true, false, true, true) == BargeInGate::Result::Drop);
    assert(!barge.latched && !barge.frame_candidate);
    assert(barge.feed(3000, 80, true, true, true, true) == BargeInGate::Result::Drop);
    assert(barge.frame_candidate && barge.speech_frames == 1);
    assert(barge.feed(3000, 80, true, true, true, true, true) == BargeInGate::Result::Drop);
    assert(!barge.frame_candidate && barge.frame_echo_rejected);
    assert(barge.speech_frames == 0);

    // Echo level predictor: a residual of the station's own voice is a fixed fraction of what
    // is played, so it is "explained" and must not count as near-end speech.
    EchoTracker echo;
    assert(!echo.observe(500.0f) && echo.predicted() == 0.0f);   // nothing played: nothing to predict
    const std::vector<int16_t> loud_ref(EchoTracker::kRefFrameSamples, 1000);   // one 20 ms frame, rms 1000
    const std::vector<int16_t> silence(EchoTracker::kRefFrameSamples, 0);
    auto echo_frame = [&](float mic) {
        echo.feed_reference(loud_ref.data(), loud_ref.size());
        return echo.observe(mic);
    };
    // The echo is characterised for 500 ms before any verdict is trusted (never a trigger meanwhile).
    for (int i = 0; i < EchoTracker::kLearnFrames - 1; ++i) {
        assert(echo_frame(150.0f));   // echo at 0.15 of the reference
    }
    assert(echo_frame(150.0f));       // learned now; still the echo
    assert(echo.gain > 0.149f && echo.gain < 0.151f && echo.predicted() > 149.0f && echo.predicted() < 151.0f);
    // A microphone at twice the predicted echo is near-end speech.
    assert(!echo_frame(310.0f));
    assert(echo_frame(250.0f));
    // A pause inside the reply (microphone at the noise floor) is no echo to learn from: the
    // gain must not collapse to it, otherwise the next syllable looks like near-end speech.
    const float g_pause = echo.gain;
    echo.feed_reference(loud_ref.data(), loud_ref.size());
    assert(echo.observe(8.0f, 20.0f));
    assert(echo.gain == g_pause);
    assert(echo_frame(150.0f));
    // The gain follows the true echo down at once and creeps up slowly (user talking is no echo).
    for (int i = 0; i < 5; ++i) assert(echo_frame(100.0f));
    assert(echo.gain > 0.099f && echo.gain < 0.101f);
    const float g0 = echo.gain;
    for (int i = 0; i < 50; ++i) assert(!echo_frame(400.0f));  // 4x the echo: speech for a whole second
    assert(echo.gain > g0 && echo.gain < g0 * 1.15f);
    // After the last played frame the echo is still fading: 200 ms of "echo", then no verdict.
    echo.feed_reference(silence.data(), silence.size());
    int tail_frames = 0;
    while (echo.observe(100.0f)) ++tail_frames;   // echo still fading after the last frame
    assert(tail_frames == EchoTracker::kTailFrames - 1);
    assert(echo.predicted() == 0.0f);             // nothing played for > 200 ms: no verdict
    // A silent reference is no echo source.
    echo.reset();
    echo.feed_reference(silence.data(), silence.size());
    echo.feed_reference(silence.data(), silence.size());
    assert(!echo.observe(900.0f));
    assert(echo.gain == 0.0f);
    // A perfectly cancelled loud reference must not turn the first real
    // word into 500 ms of echo calibration. Never infer a clean path from
    // digital zero, a quiet speaker, or an unverified alignment.
    EchoTracker clean_path;
    for (int i = 0; i < 50; ++i) {
        clean_path.feed_reference(loud_ref.data(), loud_ref.size());
        assert(clean_path.observe(8, 15, false));
    }
    assert(clean_path.learned == 0);
    for (int i = 0; i < 50; ++i) {
        clean_path.feed_reference(loud_ref.data(), loud_ref.size());
        assert(clean_path.observe(0, 15, true));
    }
    assert(clean_path.learned == 0);
    for (int i = 0; i < EchoTracker::kLearnFrames; ++i) {
        clean_path.feed_reference(loud_ref.data(), loud_ref.size());
        assert(clean_path.observe(8, 15, true));
    }
    assert(clean_path.learned == EchoTracker::kLearnFrames);
    clean_path.feed_reference(loud_ref.data(), loud_ref.size());
    assert(!clean_path.observe(150, 15, true));
    clean_path.reset();
    assert(clean_path.quiet_observations == 0 && clean_path.learned == 0);
    // VQE can leave no linearly correlated echo for the delay tracker.
    // Wait a full second and do not count digital zero or a stale reference.
    EchoTracker vqe;
    auto vqe_frame = [&](float level) {
        vqe.feed_reference(loud_ref.data(), loud_ref.size());
        return vqe.observe(level,15,false,true);
    };
    for (int i=0; i<80; ++i) assert(vqe_frame(0));
    assert(!vqe.learned && !vqe.quiet_observations);
    for (int i=0; i<30; ++i) assert(vqe_frame(7));
    for (int i=0; i<12; ++i) vqe.observe(7,15,false,true);
    assert(!vqe.quiet_observations);
    for (int i=0; i<EchoTracker::kVqeQuietFrames-1; ++i) assert(vqe_frame(7));
    assert(!vqe.learned);
    assert(vqe_frame(7) && vqe.learned==EchoTracker::kLearnFrames);
    assert(!vqe_frame(145));
    vqe.reset();
    assert(vqe_frame(140));
    for (int i=0; i<80; ++i) assert(vqe_frame(7));
    assert(vqe.learned==1 && vqe_frame(145));

    // The gate ignores frames the predictor explains as echo, even when they are loud.
    BargeInGate barge2;
    for (int i = 0; i < BargeInGate::kTriggerFrames + 5; ++i) {
        assert(barge2.feed(3000.0f, 80.0f, true, true, true, true, /*echo_explained=*/true) == BargeInGate::Result::Drop);
    }
    assert(!barge2.latched);
    for (int i = 0; i < 4; ++i) assert(barge2.feed(900.0f, 80.0f, true, true, true, true) == BargeInGate::Result::Drop);
    assert(barge2.feed(3000.0f, 80.0f, true, true, true, true, true) == BargeInGate::Result::Drop); // decrements: 4 -> 3
    for (int i = 0; i < BargeInGate::kTriggerFrames - 4; ++i) assert(barge2.feed(900.0f, 80.0f, true, true, true, true) == BargeInGate::Result::Drop);
    assert(barge2.speech_frames == BargeInGate::kTriggerFrames - 1);
    assert(barge2.feed(900.0f, 80.0f, true, true, true, true) == BargeInGate::Result::TriggerBargeIn);

    // Regression: recorded user raw=170..280, gain-capped RMS=275, noise=63.
    // The old fixed post-AGC threshold of 383 never admitted this command.
    BargeInGate quiet_command;
    for (int i = 0; i < BargeInGate::kTriggerFrames - 1; ++i)
        assert(quiet_command.feed(275, 63, true, true, true, true, false, 170, 63) == BargeInGate::Result::Drop);
    assert(quiet_command.feed(275, 63, true, true, true, true, false, 170, 63) == BargeInGate::Result::TriggerBargeIn);
    quiet_command.reset();
    for (int i = 0; i < 500; ++i) {
        assert(quiet_command.feed(350, 63, true, true, true, true, true, 212, 63) == BargeInGate::Result::Drop);
        assert(quiet_command.feed(275, 63, true, true, true, true, false, 80, 63) == BargeInGate::Result::Drop);
    }

    // Regression from station trace: AAudio reference arrives in bursts; age 2..4
    // used to force echo=true regardless of mic level, preventing every command.
    EchoTracker burst_echo;
    for (int i = 0; i < 40; ++i) {
        burst_echo.feed_reference(loud_ref.data(), loud_ref.size());
        assert(burst_echo.observe(150, 40));
    }
    BargeInGate burst_gate;
    for (int i = 0; i < BargeInGate::kTriggerFrames; ++i) {
        if (i % 4 == 0) burst_echo.feed_reference(loud_ref.data(), loud_ref.size());
        bool explained = burst_echo.observe(400, 40);
        assert(!explained);
        auto r = burst_gate.feed(600, 40, true, true, true, true, explained, 400, 40);
        assert(r == (i == BargeInGate::kTriggerFrames - 1
            ? BargeInGate::Result::TriggerBargeIn : BargeInGate::Result::Drop));
    }
    burst_gate.reset();
    for (int i = 0; i < 100; ++i) {
        if (i % 4 == 0) burst_echo.feed_reference(loud_ref.data(), loud_ref.size());
        bool explained = burst_echo.observe(150, 40);
        assert(explained);
        assert(burst_gate.feed(250, 40, true, true, true, true, explained, 150, 40) == BargeInGate::Result::Drop);
    }

    // A complete command recorded before TLS finished remains newer than the
    // pre-connect boundary; a post-connect reset would reject it as stale.
    const int64_t connect_started = 10000;
    assert(wake_preroll_samples(450, 64000, 64000) == 24000);
    assert(wake_preroll_samples(450, 64000, 56000) == 32000);
    assert(wake_preroll_samples(450, 64000, 1) == 48000);
    assert(wake_preroll_samples(1800, 64000, 0) == 28800);
    assert(wake_preroll_samples(450, 64000, 64001) == 24000);
    const int64_t input_boundary = connect_started - wake_capture_preroll_ms(450);
    assert(should_send_audio_stream_end(true, true, false, 10500, input_boundary, 0, 13000, 1500));
    assert(!should_send_audio_stream_end(true, true, false, 10500, 13000 - 450, 0, 13000, 1500));
    assert(is_voice_stop_keyword("Стоп"));
    assert(is_voice_stop_keyword("ЗАМОЛЧИ"));
    assert(is_voice_stop_keyword("хватит"));
    assert(!is_voice_stop_keyword("стопка"));
    assert(!is_voice_stop_keyword("алиса"));

    // AI mic mute guard: block spontaneous mute on unrelated chatter, allow explicit request or unmute.
    assert(should_allow_ai_mic_mute(false, "", ""));
    assert(!should_allow_ai_mic_mute(true, "", ""));
    assert(!should_allow_ai_mic_mute(true, "хватит говорить", "включи микроволновку"));
    assert(should_allow_ai_mic_mute(true, "Выключи МИКРОФОН пожалуйста", ""));
    assert(should_allow_ai_mic_mute(true, "", "mute the mic"));

    // Wake-word interruption requires VQE audio during Speaking/Thinking,
    // without depending on an idle-mic silence window.
    assert(!should_allow_wake_interrupt(false, true));
    assert(!should_allow_wake_interrupt(true, false));
    assert(should_allow_wake_interrupt(true, true));

    return 0;
}
