#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace openstation {

// Downscales RGBA8888 pixel buffer to packed RGB888 using area/box averaging.
inline bool downsample_rgba_to_rgb(const uint8_t* rgba,
                                   int src_w,
                                   int src_h,
                                   int dst_w,
                                   int dst_h,
                                   std::vector<uint8_t>& out_rgb) {
    if (!rgba || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return false;
    out_rgb.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 3u);
    for (int dy = 0; dy < dst_h; ++dy) {
        int y0 = (dy * src_h) / dst_h;
        int y1 = std::max(y0 + 1, ((dy + 1) * src_h) / dst_h);
        y1 = std::min(y1, src_h);
        for (int dx = 0; dx < dst_w; ++dx) {
            int x0 = (dx * src_w) / dst_w;
            int x1 = std::max(x0 + 1, ((dx + 1) * src_w) / dst_w);
            x1 = std::min(x1, src_w);
            uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const uint8_t* row = rgba + static_cast<size_t>(sy) * static_cast<size_t>(src_w) * 4u;
                for (int sx = x0; sx < x1; ++sx) {
                    const size_t idx = static_cast<size_t>(sx) * 4u;
                    sr += row[idx + 0];
                    sg += row[idx + 1];
                    sb += row[idx + 2];
                    ++cnt;
                }
            }
            const size_t out_idx = (static_cast<size_t>(dy) * static_cast<size_t>(dst_w) + static_cast<size_t>(dx)) * 3u;
            if (cnt == 0) cnt = 1;
            out_rgb[out_idx + 0] = static_cast<uint8_t>(sr / cnt);
            out_rgb[out_idx + 1] = static_cast<uint8_t>(sg / cnt);
            out_rgb[out_idx + 2] = static_cast<uint8_t>(sb / cnt);
        }
    }
    return true;
}

namespace tiny_jpeg_detail {

struct BitWriter {
    std::vector<uint8_t> out;
    uint32_t bit_buf = 0;
    int bit_cnt = 0;

    void write_u8(uint8_t b) { out.push_back(b); }
    void write_u16(uint16_t v) {
        out.push_back(static_cast<uint8_t>(v >> 8));
        out.push_back(static_cast<uint8_t>(v & 0xFF));
    }
    void put_bits(uint32_t bits, int n) {
        bit_buf = (bit_buf << n) | (bits & ((1u << n) - 1u));
        bit_cnt += n;
        while (bit_cnt >= 8) {
            bit_cnt -= 8;
            const uint8_t byte = static_cast<uint8_t>((bit_buf >> bit_cnt) & 0xFFu);
            out.push_back(byte);
            if (byte == 0xFF) out.push_back(0x00);
        }
    }
    void flush_bits() {
        if (bit_cnt > 0) {
            put_bits((1u << (8 - bit_cnt)) - 1u, 8 - bit_cnt);
        }
    }
};

struct HuffEntry {
    uint16_t code;
    uint8_t len;
};

inline void build_huff_table(const uint8_t* bits16, const uint8_t* vals, HuffEntry* out_lut, int lut_size) {
    for (int i = 0; i < lut_size; ++i) out_lut[i] = {0, 0};
    uint16_t code = 0;
    int k = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int j = 0; j < bits16[len - 1]; ++j) {
            uint8_t sym = vals[k++];
            if (sym < lut_size) {
                out_lut[sym] = {code, static_cast<uint8_t>(len)};
            }
            ++code;
        }
        code <<= 1;
    }
}

inline void fdct_8x8(float* d) {
    for (int i = 0; i < 8; ++i) {
        float* row = d + i * 8;
        float t0 = row[0] + row[7], t7 = row[0] - row[7];
        float t1 = row[1] + row[6], t6 = row[1] - row[6];
        float t2 = row[2] + row[5], t5 = row[2] - row[5];
        float t3 = row[3] + row[4], t4 = row[3] - row[4];

        float t10 = t0 + t3, t13 = t0 - t3;
        float t11 = t1 + t2, t12 = t1 - t2;

        row[0] = t10 + t11;
        row[4] = t10 - t11;
        float z1 = (t12 + t13) * 0.707106781f;
        row[2] = t13 + z1;
        row[6] = t13 - z1;

        t10 = t4 + t5;
        t11 = t5 + t6;
        t12 = t6 + t7;
        float z5 = (t10 - t12) * 0.382683433f;
        float z2 = 0.541196100f * t10 + z5;
        float z4 = 1.306562965f * t12 + z5;
        float z3 = t11 * 0.707106781f;
        float z11 = t7 + z3, z13 = t7 - z3;
        row[5] = z13 + z2;
        row[3] = z13 - z2;
        row[1] = z11 + z4;
        row[7] = z11 - z4;
    }
    for (int i = 0; i < 8; ++i) {
        float* c = d + i;
        float t0 = c[0] + c[56], t7 = c[0] - c[56];
        float t1 = c[8] + c[48], t6 = c[8] - c[48];
        float t2 = c[16] + c[40], t5 = c[16] - c[40];
        float t3 = c[24] + c[32], t4 = c[24] - c[32];

        float t10 = t0 + t3, t13 = t0 - t3;
        float t11 = t1 + t2, t12 = t1 - t2;

        c[0] = t10 + t11;
        c[32] = t10 - t11;
        float z1 = (t12 + t13) * 0.707106781f;
        c[16] = t13 + z1;
        c[48] = t13 - z1;

        t10 = t4 + t5;
        t11 = t5 + t6;
        t12 = t6 + t7;
        float z5 = (t10 - t12) * 0.382683433f;
        float z2 = 0.541196100f * t10 + z5;
        float z4 = 1.306562965f * t12 + z5;
        float z3 = t11 * 0.707106781f;
        float z11 = t7 + z3, z13 = t7 - z3;
        c[40] = z13 + z2;
        c[24] = z13 - z2;
        c[8] = z11 + z4;
        c[56] = z11 - z4;
    }
}

inline int vli_cat(int v) {
    int av = v < 0 ? -v : v;
    int b = 0;
    while (av > 0) { ++b; av >>= 1; }
    return b;
}

inline void encode_block(BitWriter& bw,
                         float* block,
                         const float* fdtbl,
                         int& prev_dc,
                         const HuffEntry* dc_ht,
                         const HuffEntry* ac_ht) {
    static const uint8_t kZigZag[64] = {
         0,  1,  8, 16,  9,  2,  3, 10,
        17, 24, 32, 25, 18, 11,  4,  5,
        12, 19, 26, 33, 40, 48, 41, 34,
        27, 20, 13,  6,  7, 14, 21, 28,
        35, 42, 49, 56, 57, 50, 43, 36,
        29, 22, 15, 23, 30, 37, 44, 51,
        58, 59, 52, 45, 38, 31, 39, 46,
        53, 60, 61, 54, 47, 55, 62, 63
    };

    fdct_8x8(block);
    int q[64];
    for (int i = 0; i < 64; ++i) {
        q[i] = static_cast<int>(std::lround(block[i] * fdtbl[i]));
    }

    int dc = q[0];
    int diff = dc - prev_dc;
    prev_dc = dc;
    if (diff == 0) {
        bw.put_bits(dc_ht[0].code, dc_ht[0].len);
    } else {
        int cat = vli_cat(diff);
        bw.put_bits(dc_ht[cat].code, dc_ht[cat].len);
        uint32_t bits = diff < 0 ? static_cast<uint32_t>(diff - 1) : static_cast<uint32_t>(diff);
        bw.put_bits(bits, cat);
    }

    int last_nz = 63;
    while (last_nz > 0 && q[kZigZag[last_nz]] == 0) --last_nz;
    if (last_nz == 0) {
        bw.put_bits(ac_ht[0x00].code, ac_ht[0x00].len);
        return;
    }

    int zeros = 0;
    for (int i = 1; i <= last_nz; ++i) {
        int val = q[kZigZag[i]];
        if (val == 0) {
            ++zeros;
            if (zeros == 16) {
                bw.put_bits(ac_ht[0xF0].code, ac_ht[0xF0].len);
                zeros = 0;
            }
        } else {
            int cat = vli_cat(val);
            uint8_t sym = static_cast<uint8_t>((zeros << 4) | cat);
            bw.put_bits(ac_ht[sym].code, ac_ht[sym].len);
            uint32_t bits = val < 0 ? static_cast<uint32_t>(val - 1) : static_cast<uint32_t>(val);
            bw.put_bits(bits, cat);
            zeros = 0;
        }
    }
    if (last_nz != 63) {
        bw.put_bits(ac_ht[0x00].code, ac_ht[0x00].len);
    }
}

} // namespace tiny_jpeg_detail

// Encodes packed RGB888 buffer (width * height * 3) as a standard Baseline DCT YCbCr 4:4:4 JPEG.
inline bool encode_rgb_jpeg(const uint8_t* rgb,
                            int width,
                            int height,
                            int quality,
                            std::vector<uint8_t>& out_jpeg) {
    using namespace tiny_jpeg_detail;
    if (!rgb || width <= 0 || height <= 0) return false;

    quality = std::clamp(quality, 15, 98);
    const int scale = (quality < 50) ? (5000 / quality) : (200 - quality * 2);

    static const uint8_t kStdY[64] = {
        16, 11, 10, 16, 24,  40,  51,  61,
        12, 12, 14, 19, 26,  58,  60,  55,
        14, 13, 16, 24, 40,  57,  69,  56,
        14, 17, 22, 29, 51,  87,  80,  62,
        18, 22, 37, 56, 68, 109, 103,  77,
        24, 35, 55, 64, 81, 104, 113,  92,
        49, 64, 78, 87,103, 121, 120, 101,
        72, 92, 95, 98,112, 100, 103,  99
    };
    static const uint8_t kStdC[64] = {
        17, 18, 24, 47, 99, 99, 99, 99,
        18, 21, 26, 66, 99, 99, 99, 99,
        24, 26, 56, 99, 99, 99, 99, 99,
        47, 66, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99
    };
    static const uint8_t kZigZag[64] = {
         0,  1,  8, 16,  9,  2,  3, 10,
        17, 24, 32, 25, 18, 11,  4,  5,
        12, 19, 26, 33, 40, 48, 41, 34,
        27, 20, 13,  6,  7, 14, 21, 28,
        35, 42, 49, 56, 57, 50, 43, 36,
        29, 22, 15, 23, 30, 37, 44, 51,
        58, 59, 52, 45, 38, 31, 39, 46,
        53, 60, 61, 54, 47, 55, 62, 63
    };
    static const float kAansf[8] = {
        1.0f, 1.387039845f, 1.306562965f, 1.175875602f,
        1.0f, 0.785694958f, 0.541196100f, 0.275899379f
    };

    uint8_t qt_y[64], qt_c[64];
    float fdt_y[64], fdt_c[64];
    for (int i = 0; i < 64; ++i) {
        int qy = std::clamp((kStdY[i] * scale + 50) / 100, 1, 255);
        int qc = std::clamp((kStdC[i] * scale + 50) / 100, 1, 255);
        qt_y[i] = static_cast<uint8_t>(qy);
        qt_c[i] = static_cast<uint8_t>(qc);
        const int r = i >> 3, c = i & 7;
        const float denom = 8.0f * kAansf[r] * kAansf[c];
        fdt_y[i] = 1.0f / (denom * static_cast<float>(qy));
        fdt_c[i] = 1.0f / (denom * static_cast<float>(qc));
    }

    static const uint8_t kDcYBits[16] = {0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0};
    static const uint8_t kDcYVals[12] = {0,1,2,3,4,5,6,7,8,9,10,11};
    static const uint8_t kAcYBits[16] = {0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125};
    static const uint8_t kAcYVals[162] = {
        0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
        0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
        0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
        0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
        0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
        0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
        0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
        0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
        0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
        0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
        0xf9,0xfa
    };
    static const uint8_t kDcCBits[16] = {0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0};
    static const uint8_t kDcCVals[12] = {0,1,2,3,4,5,6,7,8,9,10,11};
    static const uint8_t kAcCBits[16] = {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119};
    static const uint8_t kAcCVals[162] = {
        0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
        0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
        0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
        0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
        0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
        0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
        0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
        0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
        0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
        0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
        0xf9,0xfa
    };

    HuffEntry dc_y[16], dc_c[16], ac_y[256], ac_c[256];
    build_huff_table(kDcYBits, kDcYVals, dc_y, 16);
    build_huff_table(kDcCBits, kDcCVals, dc_c, 16);
    build_huff_table(kAcYBits, kAcYVals, ac_y, 256);
    build_huff_table(kAcCBits, kAcCVals, ac_c, 256);

    BitWriter bw;
    bw.out.reserve(static_cast<size_t>(width) * static_cast<size_t>(height) / 4u + 1024u);

    // SOI + APP0 (JFIF)
    bw.write_u16(0xFFD8);
    bw.write_u16(0xFFE0);
    bw.write_u16(16);
    bw.write_u8('J'); bw.write_u8('F'); bw.write_u8('I'); bw.write_u8('F'); bw.write_u8(0);
    bw.write_u8(1); bw.write_u8(1); bw.write_u8(0);
    bw.write_u16(1); bw.write_u16(1);
    bw.write_u8(0); bw.write_u8(0);

    // DQT
    bw.write_u16(0xFFDB);
    bw.write_u16(132);
    bw.write_u8(0);
    for (int i = 0; i < 64; ++i) bw.write_u8(qt_y[kZigZag[i]]);
    bw.write_u8(1);
    for (int i = 0; i < 64; ++i) bw.write_u8(qt_c[kZigZag[i]]);

    // SOF0 (Baseline 4:4:4)
    bw.write_u16(0xFFC0);
    bw.write_u16(17);
    bw.write_u8(8);
    bw.write_u16(static_cast<uint16_t>(height));
    bw.write_u16(static_cast<uint16_t>(width));
    bw.write_u8(3);
    bw.write_u8(1); bw.write_u8(0x11); bw.write_u8(0);
    bw.write_u8(2); bw.write_u8(0x11); bw.write_u8(1);
    bw.write_u8(3); bw.write_u8(0x11); bw.write_u8(1);

    // DHT
    auto write_dht = [&](uint8_t cls_id, const uint8_t* bits, const uint8_t* vals, int nvals) {
        bw.write_u16(0xFFC4);
        bw.write_u16(static_cast<uint16_t>(3 + 16 + nvals));
        bw.write_u8(cls_id);
        for (int i = 0; i < 16; ++i) bw.write_u8(bits[i]);
        for (int i = 0; i < nvals; ++i) bw.write_u8(vals[i]);
    };
    write_dht(0x00, kDcYBits, kDcYVals, 12);
    write_dht(0x10, kAcYBits, kAcYVals, 162);
    write_dht(0x01, kDcCBits, kDcCVals, 12);
    write_dht(0x11, kAcCBits, kAcCVals, 162);

    // SOS
    bw.write_u16(0xFFDA);
    bw.write_u16(12);
    bw.write_u8(3);
    bw.write_u8(1); bw.write_u8(0x00);
    bw.write_u8(2); bw.write_u8(0x11);
    bw.write_u8(3); bw.write_u8(0x11);
    bw.write_u8(0); bw.write_u8(63); bw.write_u8(0);

    int prev_y = 0, prev_cb = 0, prev_cr = 0;
    float by[64], bcb[64], bcr[64];
    for (int my = 0; my < height; my += 8) {
        for (int mx = 0; mx < width; mx += 8) {
            for (int r = 0; r < 8; ++r) {
                int py = std::min(my + r, height - 1);
                const uint8_t* row = rgb + static_cast<size_t>(py) * static_cast<size_t>(width) * 3u;
                for (int c = 0; c < 8; ++c) {
                    int px = std::min(mx + c, width - 1);
                    const float R = static_cast<float>(row[px * 3 + 0]);
                    const float G = static_cast<float>(row[px * 3 + 1]);
                    const float B = static_cast<float>(row[px * 3 + 2]);
                    const int idx = r * 8 + c;
                    by[idx]  =  0.2990f * R + 0.5870f * G + 0.1140f * B - 128.0f;
                    bcb[idx] = -0.1687f * R - 0.3313f * G + 0.5000f * B;
                    bcr[idx] =  0.5000f * R - 0.4187f * G - 0.0813f * B;
                }
            }
            encode_block(bw, by,  fdt_y, prev_y,  dc_y, ac_y);
            encode_block(bw, bcb, fdt_c, prev_cb, dc_c, ac_c);
            encode_block(bw, bcr, fdt_c, prev_cr, dc_c, ac_c);
        }
    }
    bw.flush_bits();
    bw.write_u16(0xFFD9);
    out_jpeg = std::move(bw.out);
    return out_jpeg.size() > 32;
}

} // namespace openstation
