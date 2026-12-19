#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstddef>

#include "common_audio/resampler/sinc_resampler.h"

namespace {

class ConstantInput : public webrtc::SincResamplerCallback {
 public:
  void Run(size_t frames, float* destination) override {
    for (size_t i = 0; i < frames; ++i) destination[i] = 1.f;
  }
};

}  // namespace

int main() {
  ConstantInput input;
  webrtc::SincResampler resampler(16000.0 / 48000.0,
                                  webrtc::SincResampler::kDefaultRequestSize,
                                  &input);
  float out[128];
  resampler.Resample(128, out);
  for (float sample : out) {
    assert(std::isfinite(sample));
    assert(sample > 0.5f && sample < 1.5f);
  }
  return 0;
}
