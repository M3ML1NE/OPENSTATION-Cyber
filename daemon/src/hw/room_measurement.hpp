#pragma once
#include "utils/json_min.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

namespace openstation {
// 40 ms bins, integer cycles. Keep only the energy of the three known tones.
// Two repetitions distinguish a repeatable bass tail from speech or a door slam.
class RoomMeasurement {
public:
    static constexpr int rate = 16000, window = 640, windows = 100;
    using Bands = std::array<double, 3>;
    static constexpr Bands hz{100., 225., 1000.};
    static constexpr double tau = 6.283185307179586;
    static std::vector<int16_t> signal() {
        std::vector<int16_t> samples(70 * window, 0);
        for (int start : {10, 40}) {
            for (int n = 0; n < 15 * window; ++n) {
                const double ramp = std::min({1., n / 240., (15 * window - 1 - n) / 240.});
                double value = 0;
                for (auto f : hz) value += std::sin(tau * f * n / rate);
                samples[start * window + n] = static_cast<int16_t>(value * 900. * ramp);
            }
        }
        return samples;
    }

    bool begin(int64_t now) {
        std::lock_guard<std::mutex> lk(mu_);
        if ((running_ && now < started_ + 6500) || (started_ >= 0 && now < started_ + 5000)) return false;
        running_ = true;
        started_ = now;
        count_ = 0;
        clipped_ = 0;
        first_ = second_ = {};
        state_ = "measuring";
        for (int i = 0; i < 3; ++i) coeff_[i] = 2 * std::cos(tau * hz[i] / rate);
        return true;
    }

    bool active() {
        std::lock_guard<std::mutex> lk(mu_);
        return running_;
    }

    void cancel() {
        std::lock_guard<std::mutex> lk(mu_);
        if (running_) finish("cancelled");
    }

    // True means keep these frames out of the voice and network paths.
    bool feed(const float* pcm, size_t frames, int64_t now) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_) return false;
        if (now >= started_ + 6500) { finish("timeout"); return false; }
        for (size_t n = 0; n < frames; ++n) {
            if (!std::isfinite(pcm[n]) || std::abs(pcm[n]) >= 32000) ++clipped_;
            for (int b = 0; b < 3; ++b) {
                const double v = pcm[n] + coeff_[b] * first_[b] - second_[b];
                second_[b] = first_[b];
                first_[b] = v;
            }
            if (++count_ % window) continue;
            for (int b = 0; b < 3; ++b) {
                const double x = first_[b], y = second_[b];
                energy_[count_ / window - 1][b] = std::max(0., x*x + y*y - coeff_[b]*x*y) * 4 / (window*window);
            }
            first_ = second_ = {};
            if (count_ == windows * window) { analyze(); break; }
        }
        return true;
    }

    json::Value status(int64_t now) {
        std::lock_guard<std::mutex> lk(mu_);
        if (running_ && now >= started_ + 6500) finish("timeout");
        auto out = json::Value::make_obj();
        out["state"] = json::Value::make_str(state_);
        if (running_) out["progress"] = json::Value::make_int(count_ / window);
        if (state_ == "ready") {
            out["roomLowDb"] = json::Value::make_num(cut_[0]);
            out["roomMidDb"] = json::Value::make_num(cut_[1]);
        }
        return out;
    }

private:
    void finish(const char* state) {
        state_ = state;
        running_ = false;
        energy_ = {};
        first_ = second_ = {};
    }

    double mean(int b, int start, int len) const {
        double sum = 0;
        for (int i = start; i < start + len; ++i) sum += energy_[i][b];
        return sum / len;
    }
    void analyze() {
        if (clipped_ >= 4) return finish("clipping");
        // Align to the reference burst, allowing up to 1 s of device latency.
        int start = 10;
        double best = -1;
        for (int i = 8; i <= 35; ++i) {
            double score = mean(2,i,15) + mean(2,i+30,15);
            if (score > best) { best = score; start = i; }
        }
        double tails[2][3]{};
        for (int b = 0; b < 3; ++b) {
            const double noise = std::max(1., mean(b,0,7));
            const double a = mean(b,start+3,9), c = mean(b,start+33,9);
            if (std::min(a,c) < 225) return finish("weak");
            if (std::min(a,c) < 32*noise || std::max(a,c) > 2.5*std::min(a,c)) return finish("noisy");
            for (int k = 0; k < 2; ++k) {
                const int onset = start + 30*k;
                const double level = k ? c : a;
                if (mean(b,onset+24,4) > level * 0.08) return finish("noisy");
                const double tail = std::max(0., mean(b,onset+17,3) - noise);
                tails[k][b] = 10*std::log10(std::max(0.0001, tail / level));
            }
            if (std::max(tails[0][b],tails[1][b]) > -24 &&
                std::abs(tails[0][b] - tails[1][b]) > 6) return finish("noisy");
        }
        for (int b = 0; b < 2; ++b) {
            const double tail = std::min(tails[0][b], tails[1][b]);
            const double reference = std::max({-24., tails[0][2]+4, tails[1][2]+4});
            // Only cut persistent peaks, never boost a room null.
            cut_[b] = -0.5 * std::round(std::clamp((tail-reference)*0.5, 0., 6.));
        }
        finish("ready");
    }

    std::mutex mu_;
    bool running_ = false;
    int64_t started_ = -1;
    int count_ = 0, clipped_ = 0;
    std::string state_ = "idle";
    Bands first_{}, second_{}, coeff_{}, cut_{};
    std::array<Bands,windows> energy_{};
};
} // namespace openstation
