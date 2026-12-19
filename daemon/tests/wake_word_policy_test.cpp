#include "assistant/wake_word_policy.hpp"
#include "config.hpp"

#include <cassert>
#include <cmath>
#include <vector>

int main() {
    using namespace openstation;

    // Station 172.20.102.20: kwsKeywords "Алекса", saved model id алекса / name
    // Алекса, user turned it off. Sherpa must not listen for that name.
    SavedModel alexa{"\xD0\xB0\xD0\xBB\xD0\xB5\xD0\xBA\xD1\x81\xD0\xB0",
                     "\xD0\x90\xD0\xBB\xD0\xB5\xD0\xBA\xD1\x81\xD0\xB0", false};
    TrainedWakeChoice station;
    station.models.push_back(alexa);
    const std::string station_kw = "\xD0\x90\xD0\xBB\xD0\xB5\xD0\xBA\xD1\x81\xD0\xB0";
    assert(filter_sherpa_keywords(station_kw, station.models).empty());
    assert(!sherpa_kws_enabled(true, true, false, station_kw, station));
    assert(normalize_wake_key("ALEXA") == normalize_wake_key(station_kw));
    assert(normalize_wake_key("\xD0\x90\xD0\x9B\xD0\x95\xD0\x9A\xD0\xA1\xD0\x90") ==
           normalize_wake_key(station_kw));
    assert(normalize_wake_key("\xD0\x90\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0") !=
           normalize_wake_key(station_kw));

    // Turning the saved word on still does not give it to Sherpa.
    station.models[0].enabled = true;
    assert(filter_sherpa_keywords(station_kw, station.models).empty());
    assert(trained_model_enabled(station, station_kw));
    assert(!sherpa_kws_enabled(true, true, false, station_kw, station));

    // Mixed list: another explicit keyword with no model stays.
    station.models[0].enabled = false;
    const std::string mixed = station_kw + ", \xD0\x94\xD0\xB6\xD0\xB0\xD1\x80\xD0\xB2\xD0\xB8\xD1\x81";
    assert(filter_sherpa_keywords(mixed, station.models) == "\xD0\x94\xD0\xB6\xD0\xB0\xD1\x80\xD0\xB2\xD0\xB8\xD1\x81");
    assert(sherpa_kws_enabled(true, true, false, mixed, station));

    // Empty package: do not strip, do not mute.
    const TrainedWakeChoice empty{};
    assert(filter_sherpa_keywords(station_kw, empty.models) == station_kw);
    assert(sherpa_kws_enabled(true, true, false, station_kw, empty));
    assert(!sherpa_kws_enabled(true, false, false, station_kw, empty));
    assert(!sherpa_kws_enabled(false, true, false, station_kw, empty));
    assert(!sherpa_kws_enabled(true, true, true, station_kw, empty));

    // Toggle without restart: a new settings stamp must be noticed.
    assert(trained_choice_stamp_changed(0, 1));
    assert(!trained_choice_stamp_changed(5, 5));

    // Start-log labels are fixed tokens. A word after wakeword: is not printed.
    assert(std::string(open_origin_name(origin_from_manual_reason("button"))) == "action");
    assert(std::string(open_origin_name(origin_from_manual_reason("webui"))) == "api");
    assert(std::string(open_origin_name(origin_from_manual_reason("launcher"))) == "api");
    assert(std::string(open_origin_name(origin_from_manual_reason("assist_button"))) == "api");
    assert(std::string(open_origin_name(origin_from_manual_reason("wakeword:secret"))) == "trained");
    assert(std::string(open_origin_name(origin_from_manual_reason("user said something"))) == "other");
    assert(std::string(open_origin_name(OpenOrigin::Sherpa)) == "sherpa");
    assert(std::string(open_origin_name(OpenOrigin::Remote)) == "remote");
    assert(std::string(open_origin_name(OpenOrigin::Stock)) == "stock");
    assert(std::string(speak_route("gemini", "gemini")) == "gemini-live");
    assert(std::string(speak_route("gemini", "")) == "gemini-live");
    assert(std::string(speak_route("gemini", "wyoming")) == "gemini-text-wyoming");
    assert(std::string(speak_route("omniroute", "gemini")) == "omniroute-wyoming");
    assert(std::string(speak_route("omniroute", "wyoming")) == "omniroute-wyoming");
    assert(std::string(speak_route("openai", "wyoming")) == "unchanged");
    assert(std::string(speak_route("wyoming", "wyoming")) == "unchanged");
    assert(!play_live_model_audio(speak_route("gemini", "wyoming")));
    assert(play_live_model_audio(speak_route("gemini", "gemini")));
    assert(synthesize_final_text("gemini-text-wyoming"));
    assert(!synthesize_final_text("gemini-live"));
    assert(!tts_error_switches_provider());
    assert(std::string(normalize_assistant_mode("omniroute")) == "omniroute");
    assert(std::string(normalize_assistant_mode("gemini")) == "gemini");
    assert(std::string(normalize_assistant_mode("nope")) == "gemini");
    assert(std::string(normalize_gemini_tts("wyoming")) == "wyoming");
    assert(std::string(normalize_gemini_tts("live")) == "gemini");
    assert(std::string(normalize_gemini_tts("wyoming")) == "wyoming");
    assert(std::string(normalize_assistant_mode("omniroute")) == "omniroute");

    // Trained hit keeps the command pre-roll. Manual does not.
    assert(route_assistant_trigger(false, "wakeword:алекса") == TriggerRoute::TrainedWake);
    assert(route_keeps_command_preroll(TriggerRoute::TrainedWake));
    assert(trained_wake_keyword("wakeword:алекса") == "алекса");
    assert(route_assistant_trigger(false, "webui") == TriggerRoute::Manual);
    assert(!route_keeps_command_preroll(TriggerRoute::Manual));
    assert(route_assistant_trigger(false, "wakeword:") == TriggerRoute::Manual);
    assert(route_assistant_trigger(true, "stock") == TriggerRoute::StockWake);
    assert(route_keeps_command_preroll(TriggerRoute::StockWake));

    // FIN on the PCM tap must drop the client; a full send buffer must not.
    assert(pcm_tap_peer_gone(0, 0, 11, 11));
    assert(pcm_tap_peer_gone(-1, 104, 11, 11));
    assert(!pcm_tap_peer_gone(-1, 11, 11, 11));
    assert(!pcm_tap_peer_gone(1280, 0, 11, 11));

    // 1. RMS/peak helper scales [-1, 1] floats to int16 magnitude.
    std::vector<float> win(512, 0.01f); // ~327.68 RMS
    float rms = 0.0f;
    float peak = 0.0f;
    compute_window_rms_and_peak_i16(win.data(), win.size(), rms, peak);
    assert(std::fabs(rms - 327.68f) < 0.5f);
    assert(std::fabs(peak - 327.68f) < 0.5f);

    // 2. Stationary room hum with normal ~3.8x crest factor peaks must still bypass Silero VAD.
    WakeIdleGate gate;
    for (int i = 0; i < 40; ++i) {
        bool bypass = gate.should_bypass_vad(160.0f, 610.0f, 160.0f, 80, false, false, 0, false);
        assert(bypass);
    }

    // 3. Soft whisper / speech onset wakes VAD immediately and keeps hold_wins active.
    bool woke = !gate.should_bypass_vad(235.0f, 520.0f, 160.0f, 80, false, false, 0, false);
    assert(woke);
    assert(gate.hold_wins == WakeIdleGate::kDefaultWakeHoldWins);

    // Brief inter-syllable dip must NOT immediately bypass VAD while hold_wins > 0.
    assert(!gate.should_bypass_vad(155.0f, 380.0f, 160.0f, 80, false, false, 0, false));

    // After hold expires back in silence, bypass resumes cleanly.
    for (int i = 0; i < WakeIdleGate::kDefaultWakeHoldWins; ++i) {
        (void)gate.should_bypass_vad(155.0f, 380.0f, 160.0f, 80, false, false, 0, false);
    }
    assert(gate.should_bypass_vad(155.0f, 380.0f, 160.0f, 80, false, false, 0, false));

    // 4. Higher steady noise floor (like 265..780 after AGC) must NOT trigger fallback KWS forever.
    WakeIdleGate noisy;
    for (int i = 0; i < 120; ++i) {
        (void)noisy.should_bypass_vad(700.0f, 1500.0f, 700.0f, 80, false, false, 0, false);
    }
    assert(noisy.fallback_energy_rms(80, 700.0f) > 780.0f);

    return 0;
}
