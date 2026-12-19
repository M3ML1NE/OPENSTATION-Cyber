#pragma once

#include "hw/voice_gain_policy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace openstation {

// Computes RMS and peak magnitude (in int16 scale 0..32768) for a normalized [-1, 1] window.
inline void compute_window_rms_and_peak_i16(const float* samples, size_t count,
                                            float& out_rms_i16, float& out_peak_i16) {
    if (!samples || count == 0) {
        out_rms_i16 = 0.0f;
        out_peak_i16 = 0.0f;
        return;
    }
    double sum_sq = 0.0;
    float max_abs = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const float v = samples[i];
        sum_sq += static_cast<double>(v) * v;
        const float av = std::fabs(v);
        if (av > max_abs) max_abs = av;
    }
    out_rms_i16 = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(count))) * 32768.0f;
    out_peak_i16 = max_abs * 32768.0f;
}

// Adaptive idle energy gate that skips continuous Silero VAD ONNX inference on flat room hum,
// while waking immediately on whispers or speech and holding VAD active across inter-syllable gaps.
struct WakeIdleGate {
    static constexpr int kDefaultWakeHoldWins = 22; // ~700 ms @ 32 ms/window

    float stationary_rms = 0.0f;
    bool initialized = false;
    int hold_wins = 0;

    void reset() {
        stationary_rms = 0.0f;
        initialized = false;
        hold_wins = 0;
    }

    float rms_wake_threshold(int mic_sensitivity, float audio_noise_rms) const {
        const float sens_norm = std::clamp(mic_sensitivity, 10, 100) / 100.0f;
        const float ref_rms = initialized
            ? std::clamp(stationary_rms, 25.0f, 800.0f)
            : std::clamp(audio_noise_rms, 25.0f, 800.0f);
        // High sensitivity wakes on +12%..+16% above stationary floor; lower sensitivity needs +24%.
        const float ratio = 1.25f - sens_norm * 0.12f;
        const float margin = 16.0f - sens_norm * 6.0f;
        return std::max(40.0f, ref_rms * ratio + margin);
    }

    float fallback_energy_rms(int mic_sensitivity, float audio_noise_rms) const {
        const float wake_thr = rms_wake_threshold(mic_sensitivity, audio_noise_rms);
        return std::max(380.0f, std::max(dialogue_activity_threshold(audio_noise_rms), wake_thr) * 1.30f);
    }

    bool should_bypass_vad(float rms_i16, float peak_i16,
                           float audio_noise_rms, int mic_sensitivity,
                           bool speaker_playing, bool kws_active,
                           int hangover_wins, bool command_open) {
        if (speaker_playing) {
            hold_wins = 0;
            return false;
        }

        if (!initialized) {
            stationary_rms = std::clamp(std::min(rms_i16, std::max(audio_noise_rms, rms_i16)), 25.0f, 800.0f);
            initialized = true;
        } else if (!kws_active && !command_open) {
            if (rms_i16 < stationary_rms) {
                stationary_rms = stationary_rms * 0.88f + rms_i16 * 0.12f;
            } else if (rms_i16 <= stationary_rms * 1.65f + 15.0f) {
                stationary_rms = stationary_rms * 0.992f + rms_i16 * 0.008f;
            }
            stationary_rms = std::clamp(stationary_rms, 20.0f, 900.0f);
        }

        if (kws_active || hangover_wins > 0 || command_open) {
            hold_wins = kDefaultWakeHoldWins;
            return false;
        }

        const float wake_thr = rms_wake_threshold(mic_sensitivity, audio_noise_rms);
        // 512-sample stationary room noise commonly hits ~3.7-4.0x RMS peaks (Gaussian tail);
        // use 4.4x wake_thr so stationary hiss stays bypassed while soft whispers/plosives wake VAD.
        const float peak_thr = std::max(210.0f, wake_thr * 4.4f);
        if (rms_i16 > wake_thr || peak_i16 > peak_thr) {
            hold_wins = kDefaultWakeHoldWins;
            return false;
        }

        if (hold_wins > 0) {
            --hold_wins;
            return false;
        }
        return true;
    }
};

// SavedModel is one enrolled word that has model.json. enabled is the user's
// toggle. A disabled saved word must not be handed back to Sherpa.
struct SavedModel {
    std::string id;
    std::string name;
    bool enabled = false;
};

struct TrainedWakeChoice {
    std::vector<SavedModel> models;
};

inline void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// normalize_wake_key folds case and a pure-Latin spelling ("Alexa") onto the
// same key as the enrolled id ("алекса"). "Алиса" stays distinct from "Алекса".
inline std::string normalize_wake_key(std::string_view raw) {
    std::string letters;
    bool any_cyr = false;
    for (size_t i = 0; i < raw.size();) {
        const uint8_t b0 = static_cast<uint8_t>(raw[i]);
        uint32_t cp = b0;
        size_t n = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < raw.size()) {
            cp = ((b0 & 0x1F) << 6) | (static_cast<uint8_t>(raw[i + 1]) & 0x3F);
            n = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < raw.size()) {
            cp = ((b0 & 0x0F) << 12) | ((static_cast<uint8_t>(raw[i + 1]) & 0x3F) << 6) |
                 (static_cast<uint8_t>(raw[i + 2]) & 0x3F);
            n = 3;
        }
        i += n;
        if (cp >= 'A' && cp <= 'Z') cp = cp - 'A' + 'a';
        else if (cp >= 0x0410 && cp <= 0x042F) { cp += 0x20; any_cyr = true; }
        else if (cp >= 0x0430 && cp <= 0x044F) any_cyr = true;
        else if (cp == 0x0401 || cp == 0x0451) { cp = 0x0435; any_cyr = true; } // ё → е
        if ((cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') ||
            (cp >= 0x0430 && cp <= 0x044F) || cp == 0x0451) {
            append_utf8_cp(letters, cp);
        }
    }
    if (any_cyr || letters.empty()) return letters;
    std::string cyr;
    for (char c : letters) {
        switch (c) {
            case 'a': cyr += "\xD0\xB0"; break;
            case 'b': cyr += "\xD0\xB1"; break;
            case 'c': cyr += "\xD0\xBA"; break;
            case 'd': cyr += "\xD0\xB4"; break;
            case 'e': cyr += "\xD0\xB5"; break;
            case 'f': cyr += "\xD1\x84"; break;
            case 'g': cyr += "\xD0\xB3"; break;
            case 'h': cyr += "\xD1\x85"; break;
            case 'i': cyr += "\xD0\xB8"; break;
            case 'j': cyr += "\xD0\xB4\xD0\xB6"; break;
            case 'k': cyr += "\xD0\xBA"; break;
            case 'l': cyr += "\xD0\xBB"; break;
            case 'm': cyr += "\xD0\xBC"; break;
            case 'n': cyr += "\xD0\xBD"; break;
            case 'o': cyr += "\xD0\xBE"; break;
            case 'p': cyr += "\xD0\xBF"; break;
            case 'q': cyr += "\xD0\xBA"; break;
            case 'r': cyr += "\xD1\x80"; break;
            case 's': cyr += "\xD1\x81"; break;
            case 't': cyr += "\xD1\x82"; break;
            case 'u': cyr += "\xD1\x83"; break;
            case 'v': cyr += "\xD0\xB2"; break;
            case 'w': cyr += "\xD0\xB2"; break;
            case 'x': cyr += "\xD0\xBA\xD1\x81"; break;
            case 'y': cyr += "\xD0\xB8"; break;
            case 'z': cyr += "\xD0\xB7"; break;
            default: break;
        }
    }
    return cyr;
}

inline bool saved_model_matches(std::string_view keyword, const SavedModel& m) {
    const std::string key = normalize_wake_key(keyword);
    if (key.empty()) return false;
    if (key == normalize_wake_key(m.id)) return true;
    return !m.name.empty() && key == normalize_wake_key(m.name);
}

inline bool keyword_has_saved_model(std::string_view keyword, const std::vector<SavedModel>& models) {
    for (const SavedModel& m : models) {
        if (saved_model_matches(keyword, m)) return true;
    }
    return false;
}

// filter_sherpa_keywords drops every Sherpa entry that names a saved model,
// enabled or not. Other entries stay. An empty model list leaves the list as-is.
inline std::string filter_sherpa_keywords(std::string_view raw, const std::vector<SavedModel>& models) {
    if (models.empty()) return std::string(raw);
    std::string out;
    std::string cur;
    auto flush = [&] {
        const std::string trimmed = [&] {
            size_t a = 0, b = cur.size();
            while (a < b && (cur[a] == ' ' || cur[a] == '\t')) ++a;
            while (b > a && (cur[b - 1] == ' ' || cur[b - 1] == '\t')) --b;
            return cur.substr(a, b - a);
        }();
        cur.clear();
        if (trimmed.empty()) return;
        std::string_view piece = trimmed;
        const size_t at = piece.find('@');
        const std::string_view label = at == std::string_view::npos ? piece : piece.substr(at + 1);
        const std::string_view phrase = at == std::string_view::npos ? piece : piece.substr(0, at);
        if (keyword_has_saved_model(label, models) || keyword_has_saved_model(phrase, models)) return;
        if (!out.empty()) out.push_back('\n');
        out.append(trimmed);
    };
    for (char ch : raw) {
        if (ch == '\n' || ch == '\r' || ch == '/' || ch == ';' || ch == ',') flush();
        else cur.push_back(ch);
    }
    flush();
    return out;
}

inline bool trained_model_enabled(const TrainedWakeChoice& c, std::string_view keyword) {
    for (const SavedModel& m : c.models) {
        if (m.enabled && saved_model_matches(keyword, m)) return true;
    }
    return false;
}

// sherpa_kws_enabled is on only for keywords that are not a saved model.
// Station case: kwsKeywords "Алекса", model "алекса" disabled → nothing left, Sherpa off.
// "Джарвис" with no model stays. Empty package does not strip.
inline bool sherpa_kws_enabled(bool voice_enabled, bool wake_word_enabled, bool stock_active,
                               std::string_view keywords, const TrainedWakeChoice& trained) {
    if (!voice_enabled || !wake_word_enabled || stock_active) return false;
    return !filter_sherpa_keywords(keywords, trained.models).empty();
}

// A settings or words-dir stamp change means the toggle must be applied
// without restarting openstationd.
inline bool trained_choice_stamp_changed(int64_t prev, int64_t now) {
    return prev != now;
}

// Fixed open labels for the start log. Never returns any part of an arbitrary reason.
enum class OpenOrigin { Sherpa, Trained, Stock, Action, Remote, Api, Text, Other };

inline const char* open_origin_name(OpenOrigin o) {
    switch (o) {
        case OpenOrigin::Sherpa: return "sherpa";
        case OpenOrigin::Trained: return "trained";
        case OpenOrigin::Stock: return "stock";
        case OpenOrigin::Action: return "action";
        case OpenOrigin::Remote: return "remote";
        case OpenOrigin::Api: return "api";
        case OpenOrigin::Text: return "text";
        case OpenOrigin::Other: return "other";
    }
    return "other";
}

// Manual HTTP/button reasons only. Unknown text collapses to other.
inline OpenOrigin origin_from_manual_reason(std::string_view reason) {
    if (reason == "button") return OpenOrigin::Action;
    if (reason.size() > 9 && reason.substr(0, 9) == "wakeword:") return OpenOrigin::Trained;
    if (reason == "webui" || reason == "launcher" || reason == "assist_button" || reason == "test_chime") {
        return OpenOrigin::Api;
    }
    return OpenOrigin::Other;
}

enum class TriggerRoute { Manual, StockWake, TrainedWake };

// route_assistant_trigger: "wakeword:<word>" is the trained daemon's hit.
// It must take the WakeWord session path so the pre-roll (the command already
// in the mic buffer) is kept. A bare package or "wakeword:" with no word is not that.
inline TriggerRoute route_assistant_trigger(bool wake_flag, std::string_view reason) {
    constexpr std::string_view kPrefix = "wakeword:";
    if (reason.size() > kPrefix.size() && reason.substr(0, kPrefix.size()) == kPrefix) {
        return TriggerRoute::TrainedWake;
    }
    if (wake_flag) return TriggerRoute::StockWake;
    return TriggerRoute::Manual;
}

// Only the wake paths snap pre-roll. Manual drops it, which cuts the command
// spoken in the same breath as a trained hit.
inline bool route_keeps_command_preroll(TriggerRoute route) {
    return route == TriggerRoute::TrainedWake || route == TriggerRoute::StockWake;
}

inline std::string trained_wake_keyword(std::string_view reason) {
    constexpr std::string_view kPrefix = "wakeword:";
    if (reason.size() <= kPrefix.size() || reason.substr(0, kPrefix.size()) != kPrefix) return {};
    return std::string(reason.substr(kPrefix.size()));
}

// pcm_tap_peer_gone: a tap client that sent FIN stays CLOSE_WAIT if nobody
// recv()s. send() can still succeed, so the slot is never freed and the
// listen backlog (station: rx_queue on :9851, dial timeout) fills.
// gemini: answer text is always Gemini. wyoming speaks only the finished reply.
// omniroute always uses Wyoming and must not read or write this selector.
inline const char* speak_route(std::string_view mode, std::string_view gemini_tts_provider) {
    if (mode == "omniroute") return "omniroute-wyoming";
    if (mode == "gemini" && gemini_tts_provider == "wyoming") return "gemini-text-wyoming";
    if (mode == "gemini") return "gemini-live";
    return "unchanged";
}

inline bool play_live_model_audio(std::string_view route) {
    return route != "gemini-text-wyoming" && route != "omniroute-wyoming";
}

inline bool synthesize_final_text(std::string_view route) {
    return route == "gemini-text-wyoming" || route == "omniroute-wyoming";
}

inline bool tts_error_switches_provider() { return false; }

inline bool pcm_tap_peer_gone(long n, int err, int eagain, int ewouldblock) {
    if (n == 0) return true;
    if (n < 0 && err != eagain && err != ewouldblock) return true;
    return false;
}

// Silero VAD ring buffer length handed to sherpa-onnx (seconds of 16 kHz audio).
inline float wake_vad_buffer_seconds(bool quick_commands) {
    return quick_commands ? 20.0f : 6.0f;
}

// Consecutive voiced VAD windows after which the detector is reset: ~70% of its buffer, so a
// never-ending "speech" (TV, music) cannot make sherpa-onnx grow the buffer without bound.
inline size_t wake_vad_reset_windows(bool quick_commands, size_t window_samples) {
    const double samples = wake_vad_buffer_seconds(quick_commands) * 16000.0 * 0.7;
    const size_t win = window_samples == 0 ? 1 : window_samples;
    return static_cast<size_t>(samples) / win;
}

// A rolling history of 32 ms energy/VAD decisions. No additional PCM.
struct WakeAddressHistory {
    enum class Decision { Accept, NoSpeech, Mention };
    struct Frame { float level; bool audible, voiced, sibilant; };
    static constexpr int capacity = 96;
    std::array<Frame,capacity> frames{};
    int head = 0, count = 0;

    void reset() { head = count = 0; }
    static bool has_sibilance(const float* pcm, size_t count) {
        size_t crossings = 0;
        for (size_t i = 1; i < count; ++i)
            crossings += (pcm[i] < 0.f) != (pcm[i-1] < 0.f);
        return crossings * 3 > count;
    }
    void push(float rms, float floor, bool voiced, bool sibilant = false) {
        frames[head] = {rms, rms >= std::max(32.f, floor * 1.65f), voiced, sibilant};
        head = (head + 1) % capacity;
        count = std::min(capacity, count + 1);
    }
    const Frame& ago(int index) const {
        return frames[(head + capacity - 1 - index) % capacity];
    }
    // Transport commands have no wake name. Require a short isolated speech
    // burst even over music. Each frame is 32 ms, and one encoder chunk can
    // defer the hit by ~640 ms. Do not treat continuous vocals as commands.
    bool isolated_music_word(bool next) const {
        // The music bed can remain well above the room noise floor in a
        // pause. Require foreground energy within 23 dB of the voice peak.
        float peak = 0;
        for (int i = 0; i < std::min(count, 40); ++i) peak = std::max(peak, ago(i).level);
        const auto foreground = [peak](const Frame& f) {
            return f.audible && f.level >= .07f * peak;
        };
        int begin = 0;
        while (begin < count && !foreground(ago(begin))) ++begin;
        if (begin < 3 || begin > 30 || begin == count) return false;
        int voiced = 0, gap = 0;
        const int max_frames = next ? 35 : 17;
        for (int i = begin; i < count; ++i) {
            const auto& f = ago(i);
            if (!foreground(f)) {
                if (++gap < 5) continue;
                if (voiced < 3) return false;
                // Both forms of "следующая" start with /s/. A vowel lasting
                // >=96 ms before that consonant suggests a connected phrase.
                // A band-limited microphone may miss /s/ altogether.
                const int onset = i - gap;
                if (next && onset - begin >= 6) {
                    for (int j = 0; j < 6; ++j) {
                        const auto& frame = ago(onset - j);
                        if (foreground(frame) && frame.sibilant) return j < 3;
                    }
                }
                return true;
            } else {
                if (i - begin >= max_frames) return false;
                gap = 0;
                voiced += f.voiced;
            }
        }
        return false;
    }

    Decision check(int start_ago_ms, bool playback) const {
        int audible = 0, voiced = 0;
        const int span = std::clamp(start_ago_ms / 32 + 3, 38, capacity);
        float peak = 0;
        for (int i=0; i<std::min(span,count); ++i) {
            const auto& f = ago(i);
            audible += f.audible;
            voiced += f.voiced && f.audible;
            peak = std::max(peak, f.level);
        }
        // Never accept a click or pure energy fallback as an idle name.
        // Over music the hardware VQE can confuse VAD, so use energy only.
        if (audible < 3 || (!playback && voiced < 2)) return Decision::NoSpeech;
        if (playback || start_ago_ms < 0 || start_ago_ms > 2000) return Decision::Accept;
        // Look immediately BEFORE the first keyword token, allowing 96 ms
        // of alignment uncertainty. A pause or clear foreground onset
        // separates an address from background conversation.
        int speech = 0, gap = 0;
        float preceding = 0;
        const int begin = start_ago_ms / 32 + 3;
        for (int i=begin; i<std::min(count,begin+21); ++i) {
            const auto& f = ago(i);
            if (!f.audible) {
                if (++gap >= 7) break;
            } else {
                gap = 0;
                speech += f.voiced;
                preceding = std::max(preceding, f.level);
            }
        }
        if (speech >= 6 && peak < 2.5f * preceding) return Decision::Mention;
        return Decision::Accept;
    }
};

inline float wake_threshold(float configured, int sensitivity) {
    const float sens = std::clamp(sensitivity, 10, 100) / 100.f;
    return std::clamp(configured * (.95f - sens * .35f), .09f, .35f);
}
inline bool use_idle_calibration(bool guard, float threshold, float score) {
    return guard && std::abs(threshold - .20f) < 1e-4f && std::abs(score - 1.5f) < 1e-4f;
}

} // namespace openstation
