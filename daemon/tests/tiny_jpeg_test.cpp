#include "utils/tiny_jpeg.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

void test_downscale_and_encode_1080p() {
    const int src_w = 1920;
    const int src_h = 1080;
    std::vector<uint8_t> rgba(static_cast<size_t>(src_w) * src_h * 4);
    for (int y = 0; y < src_h; ++y) {
        for (int x = 0; x < src_w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * src_w + x) * 4;
            rgba[idx + 0] = static_cast<uint8_t>((x * 255) / src_w);
            rgba[idx + 1] = static_cast<uint8_t>((y * 255) / src_h);
            rgba[idx + 2] = static_cast<uint8_t>(((x + y) & 0xFF));
            rgba[idx + 3] = 255;
        }
    }

    const int out_w = 640;
    const int out_h = 360;
    std::vector<uint8_t> rgb;
    assert(openstation::downsample_rgba_to_rgb(rgba.data(), src_w, src_h, out_w, out_h, rgb));
    assert(rgb.size() == static_cast<size_t>(out_w) * out_h * 3);

    std::vector<uint8_t> jpg;
    assert(openstation::encode_rgb_jpeg(rgb.data(), out_w, out_h, 72, jpg));
    assert(jpg.size() > 1000 && jpg.size() < 150000);
    // Valid JPEG SOI (FF D8) and EOI (FF D9).
    assert(jpg[0] == 0xFF && jpg[1] == 0xD8);
    assert(jpg[jpg.size() - 2] == 0xFF && jpg[jpg.size() - 1] == 0xD9);
}

void test_small_odd_dimensions() {
    const int w = 13;
    const int h = 9;
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4, 128);
    std::vector<uint8_t> rgb;
    assert(openstation::downsample_rgba_to_rgb(rgba.data(), w, h, w, h, rgb));
    assert(rgb.size() == static_cast<size_t>(w) * h * 3);

    std::vector<uint8_t> jpg;
    assert(openstation::encode_rgb_jpeg(rgb.data(), w, h, 80, jpg));
    assert(jpg.size() > 100);
    assert(jpg[0] == 0xFF && jpg[1] == 0xD8);
    assert(jpg[jpg.size() - 2] == 0xFF && jpg[jpg.size() - 1] == 0xD9);
}

void test_invalid_inputs_rejected() {
    std::vector<uint8_t> jpg;
    std::vector<uint8_t> rgb;
    uint8_t dummy[16] = {};
    assert(!openstation::encode_rgb_jpeg(nullptr, 16, 16, 75, jpg));
    assert(!openstation::encode_rgb_jpeg(dummy, 0, 16, 75, jpg));
    assert(!openstation::encode_rgb_jpeg(dummy, 16, 0, 75, jpg));
    assert(!openstation::downsample_rgba_to_rgb(nullptr, 10, 10, 8, 8, rgb));
    assert(!openstation::downsample_rgba_to_rgb(dummy, 10, 10, 0, 8, rgb));
}

} // namespace

int main() {
    test_downscale_and_encode_1080p();
    test_small_odd_dimensions();
    test_invalid_inputs_rejected();
    std::printf("tiny_jpeg_test: OK\n");
    return 0;
}
