#include "hw/room_measurement.hpp"
#include <cassert>
#include <cstdio>

using namespace openstation;
static json::Value trial(double tail, int latency, const std::string& scenario) {
    RoomMeasurement m;
    assert(m.begin(100));
    assert(!m.begin(101));
    const auto signal = RoomMeasurement::signal();
    constexpr int w = RoomMeasurement::window;
    std::vector<float> mic(100*w, 0);
    for (size_t i = 0; i < signal.size(); ++i)
        mic[latency+i] = signal[i] * (scenario == "weak" ? .001f : 1.f);
    for (int start : {25,55}) {
        if (scenario == "inconsistent" && start == 55) continue;
        for (int i = 0; i < w*6; ++i) {
            mic[latency + start*w+i] += 900.*tail*std::exp(-i/(w*4.))*
                std::sin(RoomMeasurement::tau*100*i/16000);
        }
    }
    if (scenario == "noise") {
        for (int i=0; i<7*w; ++i) mic[i] = 200*std::sin(RoomMeasurement::tau*225*i/16000);
    }
    if (scenario == "clipped") std::fill_n(mic.begin(), 30, 32767);
    for (size_t i=0; i<mic.size(); i+=317)
        assert(m.feed(mic.data()+i, std::min<size_t>(317, mic.size()-i), 100+i/16));
    assert(!m.feed(mic.data(), 16, 4200));
    return m.status(4200);
}
int main() {
    for (int delay : {0, 170, 7000, 16000}) {
        auto flat = trial(0, delay, "");
        assert(flat["state"].as_str() == "ready");
        assert(flat["roomLowDb"].as_double() == 0.);
        auto res = trial(.65, delay, "");
        assert(res["state"].as_str() == "ready");
        assert(res["roomLowDb"].as_double() == -3.);
        assert(res["roomMidDb"].as_double() == 0.);
    }
    assert(trial(0,0,"weak")["state"].as_str() == "weak");
    assert(trial(0,0,"noise")["state"].as_str() == "noisy");
    assert(trial(.65,0,"inconsistent")["state"].as_str() == "noisy");
    assert(trial(0,0,"clipped")["state"].as_str() == "clipping");
    RoomMeasurement m;
    assert(m.begin(0));
    m.cancel();
    assert(m.status(100)["state"].as_str() == "cancelled");
    assert(m.begin(5000));
    assert(m.status(12000)["state"].as_str() == "timeout");
    puts("ROOM_MEASUREMENT_OK");
}
