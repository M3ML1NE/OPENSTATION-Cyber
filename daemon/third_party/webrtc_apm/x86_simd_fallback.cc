// Host x86 link stand-ins. The vendored tree calls these from headers when
// WEBRTC_ARCH_X86_FAMILY is set, but does not ship the AVX2/SSE .cc files.
// ARM64 builds do not compile this file. Math matches the scalar paths.
#include "common_audio/resampler/sinc_resampler.h"
#include "modules/audio_processing/aec3/fft_data.h"
#include "modules/audio_processing/aec3/vector_math.h"

#include <cmath>

namespace webrtc {

float SincResampler::Convolve_SSE(const float* input_ptr,
                                  const float* k1,
                                  const float* k2,
                                  double kernel_interpolation_factor) {
  return Convolve_C(input_ptr, k1, k2, kernel_interpolation_factor);
}

float SincResampler::Convolve_AVX2(const float* input_ptr,
                                   const float* k1,
                                   const float* k2,
                                   double kernel_interpolation_factor) {
  return Convolve_C(input_ptr, k1, k2, kernel_interpolation_factor);
}

void FftData::SpectrumAVX2(rtc::ArrayView<float> power_spectrum) const {
  for (size_t k = 0; k < power_spectrum.size() && k < re.size(); ++k) {
    power_spectrum[k] = re[k] * re[k] + im[k] * im[k];
  }
}

namespace aec3 {

void VectorMath::SqrtAVX2(rtc::ArrayView<float> x) {
  for (float& v : x) v = sqrtf(v);
}

}  // namespace aec3
}  // namespace webrtc
