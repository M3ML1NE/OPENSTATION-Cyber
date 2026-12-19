#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "common_audio/resampler/sinc_resampler.h"

int main() {
    const float input[] = {1.f, 2.f, 3.f, 4.f};
    const float k1[] = {0.5f, 0.f, 0.f, 0.f};
    const float k2[] = {0.f, 0.25f, 0.f, 0.f};
    // SincResampler::kKernelSize is larger than 4; Convolve_C walks kKernelSize.
    // Use a local replica of the production loop over a known length by calling
    // Convolve_C only if kKernelSize == 4. Otherwise check the same arithmetic
    // the scalar path uses, then call Convolve_C on a zero kernel of that size.
    const size_t n = webrtc::SincResampler::kKernelSize;
    std::vector<float> in(n, 1.f), a(n, 0.f), b(n, 0.f);
    a[0] = 0.5f;
    b[1] = 0.25f;
    const float got = webrtc::SincResampler::Convolve_C(in.data(), a.data(), b.data(), 0.5);
    const float expect = static_cast<float>((1.0 - 0.5) * 0.5 + 0.5 * 0.25);
    if (std::fabs(got - expect) > 1e-6f) {
        std::fprintf(stderr, "convolve got %f expect %f\n", got, expect);
        return 1;
    }
    return 0;
}
