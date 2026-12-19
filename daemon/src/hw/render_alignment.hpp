#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace openstation {

// Keep changes in the software playback latency out of the acoustic filter.
// Only the reference is delayed. Mic audio is never held, muted or mixed
// with a previous frame. The synchronized ALSA path bypasses this class.
class RenderAlignment {
public:
    static constexpr int headroom_ms = 12;

    void reset() {
        pos_ = shift_ = valid_ = hop_ = live_ = 0;
        candidate_ = locked_ = -1;
        stable_ = 0;
    }

    int delay_ms() const { return locked_ >= 0 ? (locked_ + 8) / 16 : 0; }
    bool settled() const { return locked_ >= 0 && stable_ >= 10 && live_ > search_expiry; }
    int shift_ms() const { return (shift_ + 8) / 16; }

    void process(const float* mic, float* ref, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            if (std::abs(ref[i]) > 4.0f) live_ = 16 * 2500;
            if (!live_) {
                if (valid_) reset();
                continue;
            }
            --live_;
            const int p = pos_ & mask;
            render_[p] = ref[i];
            capture_[pos_ & 511] = mic[i];
            ref[i] = valid_ >= shift_ ? render_[(pos_-shift_) & mask] : 0.0f;
            pos_ = (pos_+1) & mask;
            valid_ = std::min(valid_ + 1, mask);
            if (++hop_ == 320) {
                hop_ = 0;
                // Keep the delay across word and sentence pauses, but skip
                // the search once all candidate references are silent.
                if (live_ > search_expiry && valid_ >= window + 4) {
                    if (stable_ < 10) ++stable_;
                    estimate();
                } else {
                    candidate_ = -1;
                    stable_ = 0;
                }
            }
        }
    }

private:
    static constexpr int mask = 8191;
    static constexpr int window = 480; // 30 ms, updated every 20 ms
    // A cold AAudio/VQE path measured 214 ms on a rev35f Max. Leave
    // room for an additional HAL burst and for the analysis window.
    static constexpr int max_lag = 16 * 320;
    static constexpr int search_expiry = 16 * 2500 - max_lag - window - 160;
    static_assert(max_lag + window + 4 <= mask);
    static constexpr int bins = window/4;

    // A pre-emphasized signal gives sharper peaks on vowels. Use absolute
    // normalized correlation because some output routes invert polarity.
    float fine_score(int lag) const {
        float dot = 0, xx = 0, yy = 0;
        for (int i = pos_ - window; i < pos_; ++i) {
            const float x = capture_[i & 511] - 0.9f*capture_[(i-1) & 511];
            const float y = render_[(i-lag) & mask] - 0.9f*render_[(i-lag-1) & mask];
            dot += x*y;
            xx += x*x;
            yy += y*y;
        }
        if (xx < 9*window || yy < 100*window) return 0;
        return std::abs(dot) / std::sqrt(xx*yy);
    }

    void estimate() {
        // Most frames only need one comparison. Do not chase pitch peaks
        // while the existing path still explains the microphone.
        if (locked_ >= 0 && fine_score(locked_) > 0.38f) {
            candidate_ = -1;
            return;
        }
        const int distance = std::min(valid_ - window - 4, max_lag) / 4;
        std::array<float, bins> x;
        std::array<float, bins + max_lag/4> y;
        auto decimate = [&](const auto& data, int index, int wrap) {
            float result = 0;
            for (int j = 0; j < 4; ++j)
                result += data[(index+j) & wrap] - 0.9f*data[(index+j-4) & wrap];
            return result * 0.25f;
        };
        float xx = 0;
        for (int i = 0; i < bins; ++i) {
            x[i] = decimate(capture_, pos_ - window + 4*i, 511);
            xx += x[i]*x[i];
        }
        if (xx < bins*9) { candidate_ = -1; return; }
        for (int i = 0; i < bins + distance; ++i)
            y[i] = decimate(render_, pos_ - window + 4*(i - distance), mask);
        float best = 0, other = 0;
        int lag = -1;
        // Each candidate shares all but one sample with the preceding
        // window. Accumulate in double to avoid drift across loud-to-quiet
        // transitions. This leaves only the dot product in the inner loop.
        double yy = 0;
        for (int j = 0; j < bins; ++j) yy += double(y[distance+j])*y[distance+j];
        for (int d = 0; d <= distance; ++d) {
            const float* v = y.data() + distance - d;
            if (d) yy += double(v[0])*v[0] - double(v[bins])*v[bins];
            if (yy < bins*100) continue;
            float xy = 0;
            for (int j = 0; j < bins; ++j) xy += x[j]*v[j];
            const float score = (xy*xy)/(xx*static_cast<float>(yy));
            if (score > best) {
                if (4*d-lag > 32) other = best;
                best = score;
                lag = 4*d;
            } else if (4*d-lag > 32) {
                other = std::max(other, score);
            }
        }
        // Reject unrelated voices, silence and ambiguous periodic sounds.
        if (best < 0.25f || other > best*0.94f) { candidate_ = -1; return; }
        float peak = 0;
        int chosen = lag;
        for (int d = std::max(0, lag-4); d <= std::min(4*distance, lag+4); ++d) {
            const float s = fine_score(d);
            if (s > peak) { peak = s; chosen = d; }
        }
        if (peak < 0.44f || (locked_ >= 0 && std::abs(chosen - locked_) < 32)) {
            candidate_ = -1;
            return;
        }
        if (candidate_ >= 0 && std::abs(chosen - candidate_) <= 4) {
            locked_ = chosen;
            stable_ = 0;
            shift_ = std::max(0, chosen - 16*headroom_ms);
            candidate_ = -1;
        } else {
            candidate_ = chosen;
        }
    }

    std::array<float, mask+1> render_{};
    std::array<float, 512> capture_{};
    int pos_ = 0, valid_ = 0, hop_ = 0, live_ = 0;
    int shift_ = 0, candidate_ = -1, locked_ = -1, stable_ = 0;
};

} // namespace openstation
