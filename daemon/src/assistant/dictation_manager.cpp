#include "assistant/dictation_manager.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace openstation {
namespace {

int64_t mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The start chime (~180 ms) plus output latency must not reach the transcript.
constexpr size_t kChimeSkipSamples = 16000 * 280 / 1000;
constexpr size_t kMaxBufferedSamples = 16000 * 4;
constexpr size_t kMaxRecordedSamples = 16000 * 20;
constexpr size_t kMinSpeechSamples = 16000 / 4;

}  // namespace

DictationManager::~DictationManager() { stop(); }

void DictationManager::start(DictationCallbacks cb) {
    std::lock_guard<std::mutex> lk(mu_);
    if (running_) return;
    cb_ = std::move(cb);
    running_ = true;
    thread_ = std::thread([this] { worker(); });
}

void DictationManager::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) return;
        running_ = false;
        cancel_requested_ = true;
        pending_session_.clear();
    }
    cv_.notify_all();
    done_cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool DictationManager::begin(const std::string& session, std::string& error) {
    if (!dictation_session_id_ok(session)) {
        error = "Некорректный идентификатор сеанса";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) {
            error = "Диктовка недоступна";
            return false;
        }
    }
    if (cb_.mic_muted && cb_.mic_muted()) {
        error = "Микрофон выключен";
        return false;
    }
    if (cb_.is_stt_ready && !cb_.is_stt_ready()) {
        error = "Укажите Gemini API Key для голосовой диктовки";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) {
            error = "Диктовка недоступна";
            return false;
        }
        if (active_session_ == session || pending_session_ == session) return true;
        if (!active_session_.empty()) cancel_requested_ = true;
        pending_session_ = session;
        live_session_ = session;
        live_state_ = "starting";
        live_text_.clear();
        live_reason_.clear();
        live_error_.clear();
        live_level_ = 0.0f;
    }
    cv_.notify_all();
    return true;
}

bool DictationManager::finish(const std::string& session, std::string& final_text, int timeout_ms) {
    final_text.clear();
    std::unique_lock<std::mutex> lk(mu_);
    if (pending_session_ == session) {
        pending_session_.clear();
        return true;
    }
    if (active_session_ != session) {
        if (done_session_ == session) {
            final_text = done_text_;
            return true;
        }
        return false;
    }
    finish_requested_ = true;
    cv_.notify_all();
    done_cv_.wait_for(lk, std::chrono::milliseconds(std::max(500, timeout_ms)),
                      [&] { return !running_ || done_session_ == session; });
    if (done_session_ != session) return false;
    final_text = done_text_;
    return true;
}

void DictationManager::cancel(const std::string& session) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (pending_session_ == session) {
            pending_session_.clear();
            if (live_session_ == session) live_state_ = "cancelled";
        } else if (active_session_ == session) {
            cancel_requested_ = true;
            if (live_session_ == session) live_state_ = "cancelled";
        } else {
            return;
        }
    }
    cv_.notify_all();
}

void DictationManager::feed(const int16_t* pcm, size_t count, float rms, float noise_rms) {
    if (!pcm || count == 0 || !capturing_.load(std::memory_order_relaxed)) return;
    if (dictation_voice_frame(rms, noise_rms)) last_voice_ms_.store(mono_ms(), std::memory_order_relaxed);
    const float target = dictation_level(rms, noise_rms);
    const float cur = level_.load(std::memory_order_relaxed);
    level_.store(target > cur ? target : cur * 0.82f + target * 0.18f, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!capturing_.load(std::memory_order_relaxed)) return;
        if (pcm_.size() + count > kMaxBufferedSamples) {
            const size_t overflow = std::min(pcm_.size(), pcm_.size() + count - kMaxBufferedSamples);
            pcm_.erase(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(overflow));
        }
        pcm_.insert(pcm_.end(), pcm, pcm + count);
        if (pcm_.size() < 1600) return;
    }
    cv_.notify_all();
}

void DictationManager::set_keyboard_shown(bool shown) {
    keyboard_shown_.store(shown);
}

json::Value DictationManager::status_json(const std::string& filter_session) {
    json::Value o = json::Value::make_obj();
    {
        std::lock_guard<std::mutex> lk(mu_);
        o["running"] = json::Value::make_bool(running_);
        o["active"] = json::Value::make_bool(!active_session_.empty() || !pending_session_.empty());
        o["lastError"] = json::Value::make_str(last_error_);
        if (filter_session.empty() || filter_session == live_session_) {
            o["session"] = json::Value::make_str(live_session_);
            o["state"] = json::Value::make_str(live_state_);
            o["text"] = json::Value::make_str(live_text_);
            o["level"] = json::Value::make_num(std::round(live_level_ * 100.0f) / 100.0);
            o["reason"] = json::Value::make_str(live_reason_);
            o["error"] = json::Value::make_str(live_error_);
        } else if (filter_session == done_session_) {
            o["session"] = json::Value::make_str(done_session_);
            o["state"] = json::Value::make_str("final");
            o["text"] = json::Value::make_str(done_text_);
            o["level"] = json::Value::make_num(0.0);
            o["reason"] = json::Value::make_str("done");
            o["error"] = json::Value::make_str("");
        } else {
            o["session"] = json::Value::make_str(filter_session);
            o["state"] = json::Value::make_str("unknown");
            o["text"] = json::Value::make_str("");
            o["level"] = json::Value::make_num(0.0);
            o["reason"] = json::Value::make_str("");
            o["error"] = json::Value::make_str("");
        }
    }
    o["recording"] = json::Value::make_bool(capturing_.load());
    o["keyboardShown"] = json::Value::make_bool(keyboard_shown_.load());
    o["modelLoading"] = json::Value::make_bool(false);
    o["modelReady"] = json::Value::make_bool(!cb_.is_stt_ready || cb_.is_stt_ready());
    o["sessions"] = json::Value::make_int(static_cast<int64_t>(sessions_.load()));
    return o;
}

void DictationManager::worker() {
    for (;;) {
        std::string session;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return !running_ || !pending_session_.empty(); });
            if (!running_) return;
            session = pending_session_;
            pending_session_.clear();
            active_session_ = session;
            finish_requested_ = false;
            cancel_requested_ = false;
            pcm_.clear();
        }
        run_session(session);
        {
            std::lock_guard<std::mutex> lk(mu_);
            active_session_.clear();
            pcm_.clear();
        }
    }
}

void DictationManager::publish_done(const std::string& session, const std::string& text) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        done_session_ = session;
        done_text_ = text;
    }
    done_cv_.notify_all();
}

void DictationManager::emit(const std::string& session, const char* state, const std::string& text,
                            const char* reason, float level, const std::string& error) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        live_session_ = session;
        live_state_ = state ? state : "";
        if (!text.empty() || (state && (std::strcmp(state, "final") == 0 || std::strcmp(state, "listening") == 0))) {
            live_text_ = text;
        }
        live_reason_ = reason ? reason : "";
        live_error_ = error;
        live_level_ = (level >= 0.0f) ? level : 0.0f;
    }
    if (!cb_.send_event) return;
    json::Value e = json::Value::make_obj();
    e["cmd"] = json::Value::make_str("dictation");
    e["session"] = json::Value::make_str(session);
    e["state"] = json::Value::make_str(state);
    if (!text.empty() || std::strcmp(state, "final") == 0 || std::strcmp(state, "listening") == 0) {
        e["text"] = json::Value::make_str(text);
    }
    if (reason && *reason) e["reason"] = json::Value::make_str(reason);
    if (level >= 0.0f) e["level"] = json::Value::make_num(std::round(level * 100.0f) / 100.0);
    if (!error.empty()) e["error"] = json::Value::make_str(error);
    cb_.send_event(e);
}

void DictationManager::run_session(const std::string& session) {
    sessions_.fetch_add(1);
    if (!cb_.transcribe_audio) {
        emit(session, "error", "", nullptr, -1.0f, "Голосовая диктовка не настроена");
        if (cb_.play_error_chime) cb_.play_error_chime();
        publish_done(session, "");
        return;
    }

    bool gave_up = false;
    bool finished_early = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_ || cancel_requested_ || finish_requested_) {
            gave_up = true;
            finished_early = running_ && finish_requested_ && !cancel_requested_;
        } else {
            pcm_.clear();
            last_error_.clear();
        }
    }
    if (gave_up) {
        if (finished_early) emit(session, "final", "", "user");
        publish_done(session, "");
        return;
    }

    if (cb_.before_start) cb_.before_start();
    if (cb_.set_listening) cb_.set_listening(true);
    if (cb_.play_start_chime) cb_.play_start_chime();
    const int64_t t0 = mono_ms();
    last_voice_ms_.store(0);
    level_.store(0.0f);
    capturing_.store(true);
    emit(session, "listening", "", nullptr, 0.0f);
    LOGI("Dictation", "Session %s recording (cloud Gemini STT)", session.c_str());

    std::vector<int16_t> recorded;
    recorded.reserve(16000 * 6);
    float sent_level = 0.0f;
    int64_t last_emit_ms = t0;
    size_t skip = kChimeSkipSamples;
    std::vector<int16_t> chunk;
    DictationEnd end = DictationEnd::None;
    bool cancelled = false;
    bool finished = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait_for(lk, std::chrono::milliseconds(100), [&] {
                return !running_ || cancel_requested_ || finish_requested_ || pcm_.size() >= 1600;
            });
            if (!running_ || cancel_requested_) cancelled = true;
            else if (finish_requested_) finished = true;
            chunk.swap(pcm_);
            pcm_.clear();
        }
        if (cancelled) break;
        if (skip > 0 && !chunk.empty()) {
            const size_t d = std::min(skip, chunk.size());
            chunk.erase(chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(d));
            skip -= d;
        }
        if (!chunk.empty() && recorded.size() < kMaxRecordedSamples) {
            const size_t room = kMaxRecordedSamples - recorded.size();
            const size_t take = std::min(chunk.size(), room);
            recorded.insert(recorded.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(take));
        }
        chunk.clear();
        if (finished || recorded.size() >= kMaxRecordedSamples) {
            if (recorded.size() >= kMaxRecordedSamples) end = DictationEnd::MaxLength;
            break;
        }

        const int64_t now = mono_ms();
        const int64_t lv = last_voice_ms_.load(std::memory_order_relaxed);
        const bool had_voice = (lv > t0);
        DictationProgress p;
        p.elapsed_sec = static_cast<double>(now - t0) / 1000.0;
        p.since_voice_sec = lv > 0 ? static_cast<double>(now - lv) / 1000.0 : p.elapsed_sec;
        p.since_text_change_sec = p.since_voice_sec;
        p.has_text = had_voice;
        end = dictation_should_end(p);
        if (end != DictationEnd::None) break;

        const float lvl = level_.load(std::memory_order_relaxed);
        if (std::fabs(lvl - sent_level) >= 0.04f || now - last_emit_ms >= 350) {
            emit(session, "listening", "", nullptr, lvl);
            sent_level = lvl;
            last_emit_ms = now;
        }
    }
    capturing_.store(false);
    {
        std::lock_guard<std::mutex> lk(mu_);
        pcm_.clear();
    }
    if (cb_.set_listening) cb_.set_listening(false);

    if (cancelled) {
        LOGI("Dictation", "Session %s cancelled", session.c_str());
        publish_done(session, "");
        return;
    }

    std::string final_text;
    std::string err;
    if (recorded.size() >= kMinSpeechSamples && (last_voice_ms_.load(std::memory_order_relaxed) > 0 || finished)) {
        std::string raw_text;
        if (!cb_.transcribe_audio(recorded, raw_text, err)) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                last_error_ = err;
            }
            emit(session, "error", "", nullptr, -1.0f, err);
            if (cb_.play_error_chime) cb_.play_error_chime();
            publish_done(session, "");
            return;
        }
        final_text = dictation_clean_text(raw_text);
    }

    const char* reason = finished ? "user" : dictation_end_reason(end);
    emit(session, "final", final_text, reason);
    publish_done(session, final_text);
    LOGI("Dictation", "Session %s done (%s, %zu bytes, %.1f s)", session.c_str(), reason, final_text.size(),
         static_cast<double>(mono_ms() - t0) / 1000.0);
}

}  // namespace openstation
