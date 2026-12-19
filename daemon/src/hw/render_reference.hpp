#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace openstation {

// 48 -> 16 kHz, symmetric Blackman-windowed sinc, fc 6.95 kHz.
// The old three-sample average folded speaker treble into the speech band.
// Identical group delay for both sides of the synchronous ALSA capture.
class SpeechDecimator {
public:
    void reset() { *this = {}; }

    bool push(float x, float& y) {
        history_[pos_] = history_[pos_ + kTaps] = x;
        if (++pos_ == kTaps) pos_ = 0;
        if (++phase_ < 3) return false;
        phase_ = 0;
        const float* p = history_.data() + pos_;
        y = weights_[20] * p[20];
        for (size_t j = 0; j < 20; ++j)
            y += weights_[j] * (p[j] + p[40 - j]);
        return true;
    }

private:
    static constexpr size_t kTaps = 41;
    static constexpr float weights_[21] = {
        -0.0000196694f, -0.0001392419f, -0.0002123045f, 0.0001621069f, 0.0010803662f,
         0.0016926004f,  0.0005004839f, -0.0029483805f,-0.0062574496f,-0.0048311693f,
         0.0038697140f,  0.0153418170f,  0.0181514884f, 0.0024342280f,-0.0278093060f,
        -0.0497717275f, -0.0327397745f,  0.0391292332f, 0.1486666626f, 0.2489284064f,
         0.2895438324f
    };
    std::array<float, 2 * kTaps> history_{};
    size_t pos_ = 0;
    unsigned phase_ = 0;
};

// One writer (playback thread), one reader (mic clock). Only frames accepted
// by the device enter this queue, including partial writes and silence. Keep
// the sequence intact across HAL bursts; AEC3 estimates the acoustic delay.
class RenderReference {
public:
    // Called on the playback thread each time a fresh output device opens.
    void begin(uint64_t epoch) {
        decimator_.reset();
        std::lock_guard<std::mutex> lock(mu_);
        epoch_ = epoch;
        clear_locked();
    }

    // Stereo s16 at 48 kHz. A null pointer represents actual written silence.
    void write(const int16_t* stereo, size_t frames, int64_t now_ms) {
        std::array<float, 512> block;
        while (frames) {
            const size_t take = std::min(frames, block.size() * 3);
            size_t n = 0;
            for (size_t i = 0; i < take; ++i) {
                const float sample = stereo ? 0.5f * (stereo[2*i] + stereo[2*i + 1]) : 0.0f;
                if (decimator_.push(sample, block[n])) ++n;
            }
            if (stereo) stereo += take * 2;
            frames -= take;
            if (!n) continue;
            std::lock_guard<std::mutex> lock(mu_);
            if (now_ms - last_write_ms_ > kMaxAgeMs) clear_locked();
            last_write_ms_ = now_ms;
            const size_t tail = (head_ + queued_) % kSize;
            const size_t first = std::min(n, kSize - tail);
            std::copy_n(block.data(), first, fifo_.data() + tail);
            std::copy_n(block.data() + first, n - first, fifo_.data());
            queued_ += n;
            if (queued_ > kSize) {
                head_ = (head_ + queued_ - kSize) % kSize;
                queued_ = kSize;
            }
        }
    }

    // Never block waiting for a full period or repeat the last frame.
    size_t read(float* dst, size_t count, uint64_t epoch, int64_t now_ms) {
        std::lock_guard<std::mutex> lock(mu_);
        if (epoch_ != epoch || now_ms - last_write_ms_ > kMaxAgeMs) clear_locked();
        const size_t n = std::min(count, queued_);
        const size_t first = std::min(n, kSize - head_);
        std::copy_n(fifo_.data() + head_, first, dst);
        std::copy_n(fifo_.data(), n - first, dst + first);
        std::fill(dst + n, dst + count, 0.0f);
        head_ = (head_ + n) % kSize;
        queued_ -= n;
        return n;
    }

    void discard() {
        std::lock_guard<std::mutex> lock(mu_);
        clear_locked();
    }

private:
    static constexpr int64_t kMaxAgeMs = 240;
    static constexpr size_t kSize = 16 * kMaxAgeMs;
    void clear_locked() { head_ = queued_ = 0; }
    SpeechDecimator decimator_;
    std::mutex mu_;
    std::array<float, kSize> fifo_{};
    size_t head_ = 0, queued_ = 0;
    uint64_t epoch_ = 0;
    int64_t last_write_ms_ = 0;
};

} // namespace openstation
