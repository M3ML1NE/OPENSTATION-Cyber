#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/system_properties.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr const char* kSpiSetAnimMode =
    "/sys/devices/platform/soc/ffd00000.cbus/ffd15000.spi/spi_master/spi32766/spi32766.0/lp_common/set_animation_mode";
constexpr const char* kSpiPowerSaving =
    "/sys/devices/platform/soc/ffd00000.cbus/ffd15000.spi/spi_master/spi32766/spi32766.0/lp_common/power_saving_mode";
constexpr const char* kHandoffFlag = "/dev/.openstation_boot_handoff";

volatile sig_atomic_t g_stop = 0;

void on_sig(int) {
    g_stop = 1;
}

struct FbDev {
    int fd = -1;
    std::string dev_path;
    std::string bl_path;
    uint32_t xres = 0;
    uint32_t yres = 0;
    uint32_t bpp = 24;
    uint32_t line_length = 0;
    uint32_t red_off = 16;
    uint32_t green_off = 8;
    uint32_t blue_off = 0;
    int max_bl = 255;
    std::vector<uint8_t> buf;
    std::vector<uint8_t> prev;
    bool has_prev = false;
};

struct Rgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

struct RgbF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

bool read_trimmed(const std::string& p, std::string& out) {
    int fd = open(p.c_str(), O_RDONLY);
    if (fd < 0) return false;
    char tmp[128];
    ssize_t n = read(fd, tmp, sizeof(tmp) - 1);
    close(fd);
    if (n <= 0) return false;
    tmp[n] = '\0';
    out = tmp;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
        out.pop_back();
    }
    return true;
}

void write_sysfs(const char* path, const char* val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return;
    size_t len = std::strlen(val);
    (void)write(fd, val, len);
    close(fd);
}

void write_bl(const std::string& bl_path, int value, int max_val) {
    if (bl_path.empty()) return;
    std::string p = bl_path + "/brightness";
    int fd = open(p.c_str(), O_WRONLY);
    if (fd < 0) return;
    int clamped = std::clamp(value, 0, std::max(1, max_val));
    char tmp[24];
    int len = snprintf(tmp, sizeof(tmp), "%d\n", clamped);
    (void)write(fd, tmp, static_cast<size_t>(len));
    close(fd);
}

bool try_open_fb(const std::string& dev_path, bool expect_matrix, FbDev& out) {
    int fd = open(dev_path.c_str(), O_RDWR);
    if (fd < 0) return false;

    fb_var_screeninfo vi{};
    fb_fix_screeninfo fi{};
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vi) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fi) != 0) {
        close(fd);
        return false;
    }

    const uint32_t xres = vi.xres > 0 ? vi.xres : 24;
    const uint32_t yres = vi.yres > 0 ? vi.yres : 1;
    // Reject mismatched geometry (never paint the 25x16 matrix on 24x1 ring or vice versa).
    if (expect_matrix && yres < 8) {
        close(fd);
        return false;
    }
    if (!expect_matrix && yres > 2) {
        close(fd);
        return false;
    }

    ioctl(fd, FBIOBLANK, 0);

    out.fd = fd;
    out.dev_path = dev_path;
    auto slash = dev_path.find_last_of('/');
    std::string base = (slash != std::string::npos) ? dev_path.substr(slash + 1) : (expect_matrix ? "fb5" : "fb4");
    out.bl_path = "/sys/class/backlight/" + base;
    out.xres = xres;
    out.yres = yres;
    out.bpp = vi.bits_per_pixel > 0 ? vi.bits_per_pixel : 24;
    out.line_length = fi.line_length > 0 ? fi.line_length : (out.xres * std::max<uint32_t>(2u, out.bpp / 8));
    out.red_off = vi.red.offset;
    out.green_off = vi.green.offset;
    out.blue_off = vi.blue.offset;
    std::string max_s;
    if (read_trimmed(out.bl_path + "/max_brightness", max_s)) {
        out.max_bl = std::max(1, atoi(max_s.c_str()));
    }
    out.buf.assign(static_cast<size_t>(out.line_length) * out.yres, 0);
    out.prev.clear();
    out.has_prev = false;
    return true;
}

bool open_fb_by_name(const char* preferred_name, const char* fallback_dev, bool expect_matrix, FbDev& out) {
    DIR* dir = opendir("/sys/class/graphics");
    if (dir) {
        std::string matched;
        while (struct dirent* ent = readdir(dir)) {
            if (std::strncmp(ent->d_name, "fb", 2) != 0) continue;
            std::string name;
            std::string np = std::string("/sys/class/graphics/") + ent->d_name + "/name";
            if (read_trimmed(np, name) && name.find(preferred_name) != std::string::npos) {
                matched = std::string("/dev/graphics/") + ent->d_name;
                break;
            }
        }
        closedir(dir);
        if (!matched.empty() && try_open_fb(matched, expect_matrix, out)) {
            return true;
        }
    }
    return fallback_dev && try_open_fb(fallback_dev, expect_matrix, out);
}

void set_px(FbDev& d, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b) {
    if (x >= d.xres || y >= d.yres) return;
    if (d.bpp == 16) {
        size_t off = static_cast<size_t>(y) * d.line_length + static_cast<size_t>(x) * 2u;
        if (off + 2 > d.buf.size()) return;
        uint16_t px = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        d.buf[off] = static_cast<uint8_t>(px & 0xFF);
        d.buf[off + 1] = static_cast<uint8_t>((px >> 8) & 0xFF);
        return;
    }
    if (d.bpp < 24) return;
    size_t bytes_pp = d.bpp / 8;
    size_t off = static_cast<size_t>(y) * d.line_length + static_cast<size_t>(x) * bytes_pp;
    if (off + bytes_pp > d.buf.size()) return;
    if (d.red_off == 16 && d.green_off == 8 && d.blue_off == 0) {
        d.buf[off] = b;
        d.buf[off + 1] = g;
        d.buf[off + 2] = r;
    } else if (d.red_off == 0 && d.green_off == 8 && d.blue_off == 16) {
        d.buf[off] = r;
        d.buf[off + 1] = g;
        d.buf[off + 2] = b;
    } else {
        d.buf[off + std::min<size_t>(2, d.red_off / 8)] = r;
        d.buf[off + std::min<size_t>(2, d.green_off / 8)] = g;
        d.buf[off + std::min<size_t>(2, d.blue_off / 8)] = b;
    }
    if (bytes_pp == 4) d.buf[off + 3] = 255;
}

void flush_fb(FbDev& d) {
    if (d.fd < 0 || d.buf.empty()) return;
    if (d.has_prev && d.prev.size() == d.buf.size() &&
        std::memcmp(d.buf.data(), d.prev.data(), d.buf.size()) == 0) {
        return;
    }
    ssize_t w = pwrite(d.fd, d.buf.data(), d.buf.size(), 0);
    if (w == static_cast<ssize_t>(d.buf.size())) {
        d.prev = d.buf;
        d.has_prev = true;
    }
}

Rgb lerp_rgb(Rgb a, Rgb b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return Rgb{
        static_cast<uint8_t>(std::lround(a.r + (b.r - a.r) * t)),
        static_cast<uint8_t>(std::lround(a.g + (b.g - a.g) * t)),
        static_cast<uint8_t>(std::lround(a.b + (b.b - a.b) * t)),
    };
}

float smoothstep(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct FloatCanvas {
    int w = 0;
    int h = 0;
    std::vector<RgbF> px;

    void resize(int nw, int nh) {
        w = nw;
        h = nh;
        px.assign(static_cast<size_t>(w) * static_cast<size_t>(h), RgbF{});
    }

    void add(int x, int y, Rgb c, float alpha) {
        if (x < 0 || x >= w || y < 0 || y >= h || alpha <= 0.0f) return;
        RgbF& dst = px[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
        dst.r += (c.r / 255.0f) * alpha;
        dst.g += (c.g / 255.0f) * alpha;
        dst.b += (c.b / 255.0f) * alpha;
    }

    void splat(float fx, float fy, float radius, Rgb c, float intensity) {
        if (intensity <= 0.005f || radius <= 0.1f) return;
        const int x0 = std::max(0, static_cast<int>(std::floor(fx - radius * 1.8f)));
        const int x1 = std::min(w - 1, static_cast<int>(std::ceil(fx + radius * 1.8f)));
        const int y0 = std::max(0, static_cast<int>(std::floor(fy - radius * 1.8f)));
        const int y1 = std::min(h - 1, static_cast<int>(std::ceil(fy + radius * 1.8f)));
        const float inv_2s2 = 1.0f / (radius * radius);
        for (int y = y0; y <= y1; ++y) {
            const float dy = static_cast<float>(y) - fy;
            for (int x = x0; x <= x1; ++x) {
                const float dx = static_cast<float>(x) - fx;
                const float wgt = std::exp(-(dx * dx + dy * dy) * inv_2s2);
                if (wgt > 0.015f) add(x, y, c, wgt * intensity);
            }
        }
    }

    void flush_to(FbDev& fb, float master_gain) const {
        auto to_u8 = [&](float v) -> uint8_t {
            float g = std::clamp(v * master_gain, 0.0f, 1.0f);
            // Gentle gamma compression so low-intensity halos remain silky on LED matrix.
            float shaped = std::pow(g, 1.45f);
            int val = static_cast<int>(std::lround(shaped * 255.0f));
            return static_cast<uint8_t>(std::clamp(val, 0, 255));
        };
        std::fill(fb.buf.begin(), fb.buf.end(), 0);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const RgbF& c = px[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
                if (c.r > 0.004f || c.g > 0.004f || c.b > 0.004f) {
                    set_px(fb, static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                           to_u8(c.r), to_u8(c.g), to_u8(c.b));
                }
            }
        }
        flush_fb(fb);
    }
};

struct Glyph5x7 {
    char ch;
    uint8_t cols[5];
};

constexpr Glyph5x7 kBannerFont[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00}},
    {'A', {0x7E,0x11,0x11,0x11,0x7E}},
    {'E', {0x7F,0x49,0x49,0x49,0x41}},
    {'I', {0x00,0x41,0x7F,0x41,0x00}},
    {'M', {0x7F,0x02,0x0C,0x02,0x7F}},
    {'N', {0x7F,0x04,0x08,0x10,0x7F}},
    {'O', {0x3E,0x41,0x41,0x41,0x3E}},
    {'P', {0x7F,0x09,0x09,0x09,0x06}},
    {'S', {0x46,0x49,0x49,0x49,0x31}},
    {'T', {0x01,0x01,0x7F,0x01,0x01}},
    {'X', {0x63,0x14,0x08,0x14,0x63}},
};

const uint8_t* glyph_for(char c) {
    for (const auto& g : kBannerFont) {
        if (g.ch == c) return g.cols;
    }
    return kBannerFont[0].cols;
}

bool handoff_requested() {
    if (access(kHandoffFlag, F_OK) == 0) return true;
    char prop[PROP_VALUE_MAX]{};
    if (__system_property_get("openstation.daemon.ready", prop) > 0 && prop[0] == '1') {
        return true;
    }
    return false;
}

bool android_boot_completed() {
    char prop[PROP_VALUE_MAX]{};
    return (__system_property_get("sys.boot_completed", prop) > 0 && prop[0] == '1');
}

} // namespace

int main() {
    std::signal(SIGTERM, on_sig);
    std::signal(SIGINT, on_sig);

    // Disable SPI MCU canned boot animation so we own fb4/fb5 cleanly
    write_sysfs(kSpiPowerSaving, "0\n");
    write_sysfs(kSpiSetAnimMode, "0\n");

    FbDev screen;
    FbDev ring;
    auto probe_start = std::chrono::steady_clock::now();
    while (!g_stop && !handoff_requested()) {
        if (screen.fd < 0) open_fb_by_name("YNDX LED screen", "/dev/graphics/fb5", true, screen);
        if (ring.fd < 0) open_fb_by_name("YNDX LED ring", "/dev/graphics/fb4", false, ring);
        if (screen.fd >= 0 && ring.fd >= 0) break;
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - probe_start).count() > 6.0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }

    if (screen.fd < 0 && ring.fd < 0) return 0;

    if (screen.fd >= 0) write_bl(screen.bl_path, std::min(screen.max_bl, 96), screen.max_bl);
    if (ring.fd >= 0) write_bl(ring.bl_path, std::min(ring.max_bl, 200), ring.max_bl);

    auto t0 = std::chrono::steady_clock::now();
    auto completed_at = std::chrono::steady_clock::time_point::min();
    bool exited_on_handoff = false;

    const Rgb c_cyan{0, 224, 255};
    const Rgb c_ice{238, 248, 255};
    const Rgb c_gold{236, 200, 128};
    const Rgb c_violet{132, 74, 245};

    FloatCanvas cv;

    while (!g_stop) {
        if (handoff_requested()) {
            exited_on_handoff = true;
            break;
        }
        auto now = std::chrono::steady_clock::now();
        double t = std::chrono::duration<double>(now - t0).count();

        float exit_fade = 1.0f;
        if (android_boot_completed()) {
            if (completed_at == std::chrono::steady_clock::time_point::min()) {
                completed_at = now;
            } else {
                double post = std::chrono::duration<double>(now - completed_at).count();
                if (post > 45.0) break;
                if (post > 44.5) exit_fade = std::max(0.0f, 1.0f - static_cast<float>((post - 44.5) / 0.5));
            }
        }
        if (t > 135.0) break;

        // 1. Animate 24-LED Top Ring (harmonic emerald/cyan/gold orbital fluid flow)
        if (ring.fd >= 0) {
            std::fill(ring.buf.begin(), ring.buf.end(), 0);
            uint32_t n = std::max<uint32_t>(1, ring.xres);
            float intro = smoothstep(static_cast<float>(t / 0.65)) * exit_fade;
            double head = t * 14.5;
            for (uint32_t i = 0; i < n; ++i) {
                double d1 = std::fmod(head - static_cast<double>(i) + 256.0, static_cast<double>(n));
                double d2 = std::fmod(head + n * 0.5 - static_cast<double>(i) + 256.0, static_cast<double>(n));
                float a1 = static_cast<float>(std::exp(-d1 * 0.40));
                float a2 = static_cast<float>(std::exp(-d2 * 0.46)) * 0.78f;
                float ambient = 0.08f + 0.05f * std::sin(static_cast<float>(t * 2.6 + i * 0.45));
                Rgb base = lerp_rgb(c_cyan, c_gold, a2 / std::max(0.01f, a1 + a2));
                base = lerp_rgb(c_violet, base, std::min(1.0f, 0.35f + a1 + a2));
                float gain = std::clamp((a1 + a2 + ambient) * intro, 0.0f, 1.0f);
                set_px(ring, i, 0,
                       static_cast<uint8_t>(std::lround(base.r * gain)),
                       static_cast<uint8_t>(std::lround(base.g * gain)),
                       static_cast<uint8_t>(std::lround(base.b * gain)));
            }
            flush_fb(ring);
        }

        // 2. Animate 25x16 Front LED Screen
        if (screen.fd >= 0) {
            int W = static_cast<int>(screen.xres);
            int H = static_cast<int>(screen.yres);
            cv.resize(W, H);
            float cx = (W - 1) * 0.5f;
            float cy = (H - 1) * 0.5f;
            float global_in = smoothstep(static_cast<float>(t / 0.45)) * exit_fade;

            if (t < 1.30) {
                // Stage A: Harmonic sonic bloom radiating from center + micro sparkles
                float prog = static_cast<float>(t / 1.30);
                float rad1 = static_cast<float>(t) * 14.0f;
                float rad2 = std::max(0.0f, static_cast<float>(t - 0.25)) * 12.0f;
                for (int y = 0; y < H; ++y) {
                    for (int x = 0; x < W; ++x) {
                        float dx = (x - cx) * 0.58f;
                        float dy = (y - cy);
                        float dist = std::sqrt(dx * dx + dy * dy);
                        float w1 = std::exp(-std::pow(dist - rad1, 2.0f) * 0.55f);
                        float w2 = (t > 0.25) ? std::exp(-std::pow(dist - rad2, 2.0f) * 0.65f) * 0.65f : 0.0f;
                        float core = std::exp(-dist * dist * 0.22f) * (1.0f - prog * 0.45f);
                        Rgb col = lerp_rgb(c_cyan, c_gold, std::min(1.0f, w2 + core * 0.8f));
                        cv.add(x, y, col, w1 * 0.92f + w2 * 0.72f + core * 0.85f);
                    }
                }
            } else {
                double p = t - 1.30;
                if (p < 3.1) {
                    // Stage B: "OS" center emblem + dual orbital spinner beads + progress ribbon
                    float emblem_in = smoothstep(static_cast<float>(p / 0.45));
                    float orbit_w = smoothstep(static_cast<float>(p / 0.35));
                    if (p > 2.65) {
                        float out_k = 1.0f - smoothstep(static_cast<float>((p - 2.65) / 0.45));
                        emblem_in *= out_k;
                        orbit_w *= out_k;
                    }

                    // Dual orbiting plasma beads gliding along smooth elliptical halo
                    double theta = p * 3.8;
                    for (int tail = 0; tail < 6; ++tail) {
                        float tf = 1.0f - tail / 6.0f;
                        double a1 = theta - tail * 0.19;
                        double a2 = a1 + 3.14159265;
                        float x1 = cx + static_cast<float>(std::cos(a1)) * (W * 0.38f);
                        float y1 = (cy - 0.6f) + static_cast<float>(std::sin(a1)) * (H * 0.34f);
                        float x2 = cx + static_cast<float>(std::cos(a2)) * (W * 0.38f);
                        float y2 = (cy - 0.6f) + static_cast<float>(std::sin(a2)) * (H * 0.34f);
                        cv.splat(x1, y1, tail == 0 ? 1.45f : 1.05f, c_cyan, 0.72f * tf * tf * orbit_w);
                        cv.splat(x2, y2, tail == 0 ? 1.45f : 1.05f, c_gold, 0.62f * tf * tf * orbit_w);
                    }

                    // Crisp centered "OS" emblem (11px wide: 'O' ice + 'S' gold)
                    const char* badge = "OS";
                    int bx = std::max(0, (W - 11) / 2);
                    int by = (H >= 15) ? 3 : std::max(0, (H - 7) / 2);
                    float breath = 0.86f + 0.14f * std::sin(static_cast<float>(p * 3.2));
                    for (int ci = 0; ci < 2; ++ci) {
                        const uint8_t* cols = glyph_for(badge[ci]);
                        Rgb gc = (ci == 0) ? c_ice : c_gold;
                        for (int cx_i = 0; cx_i < 5; ++cx_i) {
                            for (int cy_i = 0; cy_i < 7; ++cy_i) {
                                if (cols[cx_i] & (1 << cy_i)) {
                                    cv.add(bx + ci * 6 + cx_i, by + cy_i, gc, emblem_in * breath * 0.95f);
                                }
                            }
                        }
                    }
                } else {
                    // Stage C: Silky subpixel "OPENSTATION MAX" + drifting depth particles
                    double scroll_t = p - 3.1;
                    float enter = smoothstep(static_cast<float>(scroll_t / 0.35));

                    // Delicate starry ambiance behind scroll
                    for (int s = 0; s < 5; ++s) {
                        float sx = static_cast<float>(std::fmod(s * 6.7 + scroll_t * (1.2 + s * 0.25), static_cast<double>(W)));
                        float sy = static_cast<float>(1 + (s * 3) % std::max(1, H - 4));
                        float blink = 0.22f + 0.25f * std::sin(static_cast<float>(scroll_t * 2.5 + s * 1.4));
                        cv.splat(sx, sy, 0.9f, (s & 1) ? c_violet : c_cyan, blink * enter);
                    }

                    const char* txt = "OPENSTATION MAX";
                    int len = static_cast<int>(std::strlen(txt));
                    int txt_w = len * 6 - 1;
                    int span = txt_w + W;
                    double shift = std::fmod(scroll_t * 19.5, static_cast<double>(std::max(1, span)));
                    double start_x = static_cast<double>(W) - shift;
                    int top_y = (H > 9) ? (H - 9) / 2 : 0;

                    for (int ci = 0; ci < len; ++ci) {
                        const uint8_t* cols = glyph_for(txt[ci]);
                        float mix = 0.5f + 0.5f * std::sin(static_cast<float>(scroll_t * 2.6 - ci * 0.42));
                        Rgb lc = lerp_rgb(c_cyan, c_gold, mix * 0.52f);
                        if (ci >= 12) lc = c_gold;
                        for (int cx_i = 0; cx_i < 5; ++cx_i) {
                            double fx = start_x + ci * 6 + cx_i;
                            if (fx <= -1.0 || fx >= W) continue;
                            int x0 = static_cast<int>(std::floor(fx));
                            float frac = static_cast<float>(fx - x0);
                            float w0 = 1.0f - frac;
                            float w1 = frac;
                            auto edge_k = [&](int px) {
                                if (px < 0 || px >= W) return 0.0f;
                                if (px == 0 || px == W - 1) return 0.45f;
                                if (px == 1 || px == W - 2) return 0.78f;
                                return 1.0f;
                            };
                            for (int cy_i = 0; cy_i < 7; ++cy_i) {
                                int py = top_y + cy_i;
                                if (py >= 0 && py < H && (cols[cx_i] & (1 << cy_i))) {
                                    cv.add(x0, py, lc, w0 * edge_k(x0) * enter * 0.94f);
                                    cv.add(x0 + 1, py, lc, w1 * edge_k(x0 + 1) * enter * 0.94f);
                                }
                            }
                        }
                    }
                }

                // Bottom row live loading track & comet glint (H >= 14)
                if (H >= 14) {
                    int y_bar = H - 2;
                    float fill_frac = std::clamp(0.18f + static_cast<float>(p / 12.0), 0.18f, 1.0f);
                    float lit_x = fill_frac * static_cast<float>(W - 1);
                    double glint_pos = std::fmod(p * 15.0, static_cast<double>(W + 8)) - 4.0;
                    for (int x = 0; x < W; ++x) {
                        float fill_k = std::clamp(lit_x - x + 0.6f, 0.0f, 1.0f);
                        double dist = std::fabs(x - glint_pos);
                        float glow = static_cast<float>(std::exp(-dist * dist * 0.16));
                        Rgb bc = lerp_rgb(c_cyan, c_gold, std::min(1.0f, glow * 0.85f + static_cast<float>(x) / std::max(1, W - 1) * 0.35f));
                        float alpha = (0.10f + 0.45f * fill_k) + 0.55f * glow;
                        cv.add(x, y_bar, bc, alpha);
                    }
                }
            }
            cv.flush_to(screen, global_in);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(22));
    }

    if (!exited_on_handoff) {
        if (ring.fd >= 0) {
            std::fill(ring.buf.begin(), ring.buf.end(), 0);
            ring.has_prev = false;
            flush_fb(ring);
        }
        if (screen.fd >= 0) {
            std::fill(screen.buf.begin(), screen.buf.end(), 0);
            screen.has_prev = false;
            flush_fb(screen);
        }
    }

    if (ring.fd >= 0) close(ring.fd);
    if (screen.fd >= 0) close(screen.fd);
    return 0;
}
