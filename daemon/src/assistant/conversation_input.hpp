#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace openstation {

// Only after the output FIFO has drained, on hardware echo-cancelled
// capture. Never interrupt a running reply with this audio. The session
// worker may consume it once, after TurnDone and the normal echo tail.
class FollowUpOnset {
    static constexpr size_t kCapacity = 800 * 16;
    // Soft onsets can precede three clearly voiced frames by over
    // 300 ms. Retain the onset only if speech is later confirmed.
    static constexpr size_t kLead = 420 * 16;
    std::vector<int16_t> pcm_;
    size_t voiced_ = 0;
    bool confirmed_ = false;
    int64_t last_ms_ = 0;
public:
    void clear() {
        pcm_.clear();
        voiced_ = 0;
        confirmed_ = false;
        last_ms_ = 0;
    }

    void observe(const int16_t* data, size_t count, float raw_rms, float noise,
                 int64_t now_ms, bool eligible, bool echo) {
        if (!eligible || echo || !data || !count || count > kCapacity ||
            raw_rms < 0 || !std::isfinite(raw_rms) || !std::isfinite(noise)) {
            clear();
            return;
        }
        if (now_ms - last_ms_ > 120 || now_ms < last_ms_) clear();
        last_ms_ = now_ms;
        if (pcm_.empty()) pcm_.reserve(kCapacity);
        const size_t limit = confirmed_ ? kCapacity : kLead;
        if (pcm_.size() + count > limit) {
            const size_t drop = std::min(pcm_.size(), pcm_.size() + count - limit);
            pcm_.erase(pcm_.begin(), pcm_.begin() + drop);
        }
        pcm_.insert(pcm_.end(), data, data + count);
        if (raw_rms > std::max(48.f, noise * 2.2f + 8.f)) {
            voiced_ = std::min<size_t>(16 * 60, voiced_ + count);
            if (voiced_ >= 16 * 60) confirmed_ = true;
        } else {
            voiced_ = 0;
        }
    }

    bool take(std::vector<int16_t>& out, int64_t now_ms) {
        const bool ok = confirmed_ && now_ms >= last_ms_ && now_ms - last_ms_ <= 150;
        if (ok) out.insert(out.end(), pcm_.begin(), pcm_.end());
        clear();
        return ok;
    }
};

// Let the local silence preference describe the actual pause. Give the
// server a margin for the client end marker to arrive over the network.
inline int gemini_pause_ms(int configured_ms) {
    return std::clamp(configured_ms, 600, 2650);
}
inline int gemini_server_pause_ms(int configured_ms) {
    return gemini_pause_ms(configured_ms) + 350;
}

inline void keep_continuation_prefix(std::vector<int16_t>& pcm, bool allow) {
    const size_t lead = allow ? 220 * 16 : 0;
    if (pcm.size() > lead) pcm.erase(pcm.begin(), pcm.end() - lead);
}

inline bool awaiting_live_answer(int64_t closed_ms, int64_t model_ms, int64_t now_ms) {
    return closed_ms > 0 && model_ms < closed_ms && now_ms >= closed_ms &&
           now_ms - closed_ms <= 8000;
}
} // namespace openstation
