#pragma once

#include "assistant/dictation_policy.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

struct DictationCallbacks {
    std::function<void(const json::Value& evt)> send_event;  // to the keyboard (UDP 8085)
    std::function<void(bool listening)> set_listening;        // LED face/ring + music duck
    std::function<void()> play_start_chime;
    std::function<void()> play_error_chime;
    std::function<bool()> mic_muted;
    std::function<void()> before_start;  // stop the assistant so the microphone is ours
    std::function<bool()> is_stt_ready;
    std::function<bool(const std::vector<int16_t>& pcm, std::string& out_text, std::string& out_err)> transcribe_audio;
};

// Keyboard dictation: captures 16 kHz mono microphone audio and transcribes via Gemini cloud STT.
class DictationManager {
public:
    DictationManager() = default;
    ~DictationManager();
    DictationManager(const DictationManager&) = delete;
    DictationManager& operator=(const DictationManager&) = delete;

    void start(DictationCallbacks cb);
    void stop();

    bool begin(const std::string& session, std::string& error);
    // Ends the session now and waits for its final text. False when the session is unknown.
    bool finish(const std::string& session, std::string& final_text, int timeout_ms = 6000);
    void cancel(const std::string& session);

    // 16 kHz mono microphone frames; only consumed while a session is recording.
    void feed(const int16_t* pcm, size_t count, float rms, float noise_rms);
    bool capturing() const { return capturing_.load(std::memory_order_relaxed); }

    void set_keyboard_shown(bool shown);
    bool keyboard_shown() const { return keyboard_shown_.load(); }

    json::Value status_json(const std::string& filter_session = "");

private:
    void worker();
    void run_session(const std::string& session);
    void publish_done(const std::string& session, const std::string& text);
    void emit(const std::string& session, const char* state, const std::string& text = "",
              const char* reason = nullptr, float level = -1.0f, const std::string& error = "");

    DictationCallbacks cb_;

    std::mutex mu_;
    std::condition_variable cv_;       // worker wake-ups: new session, audio, finish/cancel
    std::condition_variable done_cv_;  // finish() waiting for the final text
    std::thread thread_;
    bool running_ = false;
    std::string pending_session_;
    std::string active_session_;
    bool finish_requested_ = false;
    bool cancel_requested_ = false;
    std::vector<int16_t> pcm_;
    std::string done_session_;
    std::string done_text_;
    std::string last_error_;
    std::string live_session_;
    std::string live_state_ = "idle";
    std::string live_text_;
    std::string live_reason_;
    std::string live_error_;
    float live_level_ = 0.0f;

    std::atomic<bool> capturing_{false};
    std::atomic<bool> keyboard_shown_{false};
    std::atomic<int64_t> last_voice_ms_{0};
    std::atomic<float> level_{0.0f};
    std::atomic<uint64_t> sessions_{0};
};

}  // namespace openstation
