#pragma once

// Styled faces for the 25x16 front matrix. Every style is drawn from the same FaceFrame the
// face rig produces (spring-damped gaze, blinks, mood morph, speech envelope), so all faces get
// the same smooth motion; only the drawing differs. Pure math, no allocations: the hardware
// renderer and the unit tests produce identical pixels.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include "hw/screen_animation_policy.hpp"

namespace openstation {

enum class FaceStyle {
    Visor = 0,   // "classic": glowing rounded visor eyes (the stock face)
    Humanoid,    // eyes with iris and pupil, brows, talking mouth
    CyberDemon,  // slanted toxic eyes, slit pupils, jagged grin, glitches
    Symbiote,    // glossy black face, huge white angular eyes, toothy grin, tongue
    Cat,         // slit pupils, ears, nose, whiskers, "w" mouth
    Robot,       // LED-panel eyes with scanlines, equalizer mouth
    Kawaii,      // big sparkly eyes, blush, tiny mouth
};

inline FaceStyle face_style_from_name(const std::string& name) {
    if (name == "humanoid") return FaceStyle::Humanoid;
    if (name == "cyber_demon") return FaceStyle::CyberDemon;
    if (name == "symbiote") return FaceStyle::Symbiote;
    if (name == "cat") return FaceStyle::Cat;
    if (name == "robot") return FaceStyle::Robot;
    if (name == "kawaii") return FaceStyle::Kawaii;
    return FaceStyle::Visor;  // "", "classic" and anything unknown
}

inline const char* face_style_name(FaceStyle s) {
    switch (s) {
        case FaceStyle::Humanoid: return "humanoid";
        case FaceStyle::CyberDemon: return "cyber_demon";
        case FaceStyle::Symbiote: return "symbiote";
        case FaceStyle::Cat: return "cat";
        case FaceStyle::Robot: return "robot";
        case FaceStyle::Kawaii: return "kawaii";
        case FaceStyle::Visor:
        default: return "classic";
    }
}

inline bool is_known_face_style(const std::string& name) {
    return name == "classic" || name == "humanoid" || name == "cyber_demon" || name == "symbiote" ||
           name == "cat" || name == "robot" || name == "kawaii";
}

struct FaceOptions {
    bool background = true;
    bool glitches = true;
    bool emotions = true;
    bool effects = true;
};

namespace face_detail {

constexpr int kMaxPixels = 1024;

struct Col {
    float r = 0.0f, g = 0.0f, b = 0.0f;
};

inline Col mix(Col a, Col b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return Col{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

inline Col scale(Col c, float k) { return Col{c.r * k, c.g * k, c.b * k}; }

// One-pixel anti-aliasing: coverage of a pixel centre at signed distance sd (negative inside).
inline float cover(float sd) { return smoothstep01(0.5f - sd); }

inline float sd_ellipse(float px, float py, float rx, float ry) {
    rx = std::max(0.05f, rx);
    ry = std::max(0.05f, ry);
    const float k = std::hypot(px / rx, py / ry);
    return (k - 1.0f) * std::min(rx, ry);
}

inline float sd_round_box(float px, float py, float hx, float hy, float r) {
    r = std::min(r, std::min(hx, hy));
    const float dx = std::fabs(px) - (hx - r);
    const float dy = std::fabs(py) - (hy - r);
    return std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r;
}

inline float sd_segment(float px, float py, float ax, float ay, float bx, float by) {
    const float vx = bx - ax, vy = by - ay;
    const float wx = px - ax, wy = py - ay;
    const float len2 = vx * vx + vy * vy;
    const float t = len2 > 1e-6f ? std::clamp((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(wx - vx * t, wy - vy * t);
}

// Convex polygon given clockwise or counter-clockwise; signed distance to the nearest edge line
// (exact enough for 1-px anti-aliasing of small shapes).
inline float sd_convex(float px, float py, const float* xs, const float* ys, int n) {
    float area2 = 0.0f;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        area2 += xs[i] * ys[j] - xs[j] * ys[i];
    }
    const float orient = area2 >= 0.0f ? 1.0f : -1.0f;
    float d = -1e9f;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const float ex = xs[j] - xs[i], ey = ys[j] - ys[i];
        const float len = std::max(1e-4f, std::hypot(ex, ey));
        // Outward normal for a counter-clockwise polygon is (ey, -ex).
        const float nx = orient * ey / len, ny = orient * -ex / len;
        d = std::max(d, (px - xs[i]) * nx + (py - ys[i]) * ny);
    }
    return d;
}

// Small hash-based noise for the living textures (glitches, goo shimmer).
inline float hash01(int a, int b) {
    uint32_t h = static_cast<uint32_t>(a) * 374761393u + static_cast<uint32_t>(b) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
}

struct Canvas {
    int w = 25;
    int h = 16;
    float r[kMaxPixels] = {};
    float g[kMaxPixels] = {};
    float b[kMaxPixels] = {};

    bool in(int x, int y) const { return x >= 0 && y >= 0 && x < w && y < h; }

    // Alpha-composite `c` over the pixel.
    void over(int x, int y, Col c, float a) {
        if (!in(x, y) || a <= 0.0f) return;
        a = std::min(1.0f, a);
        const int i = y * w + x;
        r[i] += (c.r - r[i]) * a;
        g[i] += (c.g - g[i]) * a;
        b[i] += (c.b - b[i]) * a;
    }
    void add(int x, int y, Col c, float a) {
        if (!in(x, y) || a <= 0.0f) return;
        const int i = y * w + x;
        r[i] += c.r * a;
        g[i] += c.g * a;
        b[i] += c.b * a;
    }
    // Darken towards black (pupils, mouth interiors): LEDs show "black" as off.
    void cut(int x, int y, float a, float keep = 0.0f) {
        if (!in(x, y) || a <= 0.0f) return;
        const float k = 1.0f - std::min(1.0f, a) * (1.0f - keep);
        const int i = y * w + x;
        r[i] *= k;
        g[i] *= k;
        b[i] *= k;
    }

    // Fill a shape given by a signed-distance lambda inside a bounding box.
    template <typename SdFn>
    void fill(float x0, float y0, float x1, float y1, Col c, SdFn sd, float alpha = 1.0f) {
        const int ix0 = std::max(0, static_cast<int>(std::floor(x0)) - 1);
        const int iy0 = std::max(0, static_cast<int>(std::floor(y0)) - 1);
        const int ix1 = std::min(w - 1, static_cast<int>(std::ceil(x1)) + 1);
        const int iy1 = std::min(h - 1, static_cast<int>(std::ceil(y1)) + 1);
        for (int y = iy0; y <= iy1; ++y) {
            for (int x = ix0; x <= ix1; ++x) {
                const float a = cover(sd(static_cast<float>(x), static_cast<float>(y))) * alpha;
                if (a > 0.004f) over(x, y, c, a);
            }
        }
    }
    template <typename SdFn>
    void carve(float x0, float y0, float x1, float y1, SdFn sd, float keep = 0.0f) {
        const int ix0 = std::max(0, static_cast<int>(std::floor(x0)) - 1);
        const int iy0 = std::max(0, static_cast<int>(std::floor(y0)) - 1);
        const int ix1 = std::min(w - 1, static_cast<int>(std::ceil(x1)) + 1);
        const int iy1 = std::min(h - 1, static_cast<int>(std::ceil(y1)) + 1);
        for (int y = iy0; y <= iy1; ++y) {
            for (int x = ix0; x <= ix1; ++x) {
                const float a = cover(sd(static_cast<float>(x), static_cast<float>(y)));
                if (a > 0.004f) cut(x, y, a, keep);
            }
        }
    }
    void line(float ax, float ay, float bx, float by, float width, Col c, float alpha = 1.0f) {
        const float hw = width * 0.5f;
        fill(std::min(ax, bx) - hw, std::min(ay, by) - hw, std::max(ax, bx) + hw, std::max(ay, by) + hw, c,
             [&](float x, float y) { return sd_segment(x, y, ax, ay, bx, by) - hw; }, alpha);
    }
    void disc(float cx, float cy, float rad, Col c, float alpha = 1.0f) {
        fill(cx - rad, cy - rad, cx + rad, cy + rad, c,
             [&](float x, float y) { return std::hypot(x - cx, y - cy) - rad; }, alpha);
    }
};

// Eye openness from the rig: 1 = open, ~0.06 = closed during a blink.
inline float openness(const FaceFrame& f) { return std::clamp(f.lid_open, 0.06f, 1.15f); }

// Speech level drives mouths only while speaking (listening keeps the mouth calm).
inline float talk(const FaceFrame& f) {
    return f.mood == FaceMood::Speaking ? std::clamp(f.voice_level, 0.0f, 1.0f) : 0.0f;
}

// Overall brightness per mood: listening and speaking are the most alive.
inline float mood_gain(const FaceFrame& f) {
    switch (f.mood) {
        case FaceMood::Listening: return 1.0f;
        case FaceMood::Speaking: return 0.92f + 0.08f * std::clamp(f.voice_level, 0.0f, 1.0f);
        case FaceMood::Thinking: return 0.88f;
        case FaceMood::IdleSleepy: return 0.55f;
        case FaceMood::IdleHappy: return 0.95f;
        case FaceMood::IdleCalm:
        default: return 0.85f;
    }
}

inline bool happy(const FaceFrame& f) { return f.mood == FaceMood::IdleHappy || f.lower_smile > 0.35f; }

// ------------------------------------------------------------------------------------------------
inline void draw_humanoid(const FaceFrame& f, double t, Canvas& c) {
    const float open = openness(f);
    const float g = mood_gain(f);
    const Col sclera = scale(Col{205, 222, 238}, 0.78f * g);
    const Col iris = scale(Col{40, 175, 255}, g);
    const Col iris_edge = scale(Col{10, 90, 200}, g);
    const Col brow = scale(Col{150, 172, 196}, 0.62f * g);
    const float ex[2] = {f.left_cx, f.right_cx};
    const float ey[2] = {f.left_cy + 0.2f, f.right_cy + 0.2f};
    for (int e = 0; e < 2; ++e) {
        const float rx = 3.25f, ry = std::max(0.35f, 2.75f * std::min(1.0f, open));
        const float cx = ex[e], cy = ey[e];
        c.fill(cx - rx, cy - ry, cx + rx, cy + ry, sclera,
               [&](float x, float y) { return sd_ellipse(x - cx, y - cy, rx, ry); });
        // Iris and pupil follow the gaze, clipped to the eye opening.
        const float ix = cx + std::clamp(f.gaze_x, -1.45f, 1.45f) * 1.05f;
        const float iy = cy + std::clamp(f.gaze_y, -1.0f, 1.0f) * 0.75f;
        const float ir = 1.85f;
        for (int y = static_cast<int>(cy - ry) - 1; y <= static_cast<int>(cy + ry) + 1; ++y) {
            for (int x = static_cast<int>(cx - rx) - 1; x <= static_cast<int>(cx + rx) + 1; ++x) {
                const float inside = cover(sd_ellipse(x - cx, y - cy, rx, ry));
                if (inside <= 0.0f) continue;
                const float d = std::hypot(x - ix, y - iy);
                const float a = cover(d - ir) * inside;
                if (a > 0.004f) c.over(x, y, mix(iris, iris_edge, std::clamp(d / ir, 0.0f, 1.0f)), a);
                const float p = cover(d - 0.8f) * inside;
                if (p > 0.004f) c.cut(x, y, p, 0.08f);
            }
        }
        if (open > 0.5f) c.disc(ix - 0.75f, iy - 0.7f, 0.42f, Col{255, 255, 255}, 0.85f * (open - 0.5f) * 2.0f);
        // Brows: raised when listening, knitted when thinking.
        float lift = (f.mood == FaceMood::Listening) ? -0.55f : 0.0f;
        float knit = (f.mood == FaceMood::Thinking) ? 0.55f : 0.0f;
        lift += -f.brow_tilt * 0.4f;
        const float inner_x = (e == 0) ? cx + 2.6f : cx - 2.6f;
        const float outer_x = (e == 0) ? cx - 2.8f : cx + 2.8f;
        c.line(outer_x, cy - 4.15f + lift, inner_x, cy - 4.05f + lift + knit, 0.75f, brow);
    }
    // Mouth: a soft smile at rest, an opening mouth while speaking.
    const float v = talk(f);
    const float mx = 12.0f + std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.35f;
    const float my = 13.1f;
    const Col lip = scale(Col{255, 120, 135}, 0.85f * g);
    if (v > 0.06f) {
        const float rx = 2.6f + v * 0.6f, ry = 0.55f + v * 1.45f;
        c.fill(mx - rx, my - ry, mx + rx, my + ry, scale(Col{150, 30, 45}, 0.55f * g),
               [&](float x, float y) { return sd_ellipse(x - mx, y - my, rx, ry); });
        c.fill(mx - rx - 1, my - ry - 1, mx + rx + 1, my + ry + 1, lip,
               [&](float x, float y) { return std::fabs(sd_ellipse(x - mx, y - my, rx, ry)) - 0.42f; });
    } else {
        const float smile = 0.45f + std::clamp(f.lower_smile, 0.0f, 0.85f) * 0.9f;
        const float half = 3.1f;
        c.fill(mx - half - 1, my - 2, mx + half + 1, my + 2, lip, [&](float x, float y) {
            const float u = std::clamp((x - mx) / half, -1.0f, 1.0f);
            const float yc = my - smile * (1.0f - u * u) * 0.9f + smile * 0.45f;
            const float edge = std::max(0.0f, std::fabs(x - mx) - half);
            return std::hypot(edge, y - yc) - 0.45f;
        });
    }
    (void)t;
}

// ------------------------------------------------------------------------------------------------
inline void draw_cyber_demon(const FaceFrame& f, double t, Canvas& c, FaceOptions options) {
    const float open = openness(f);
    const float g = mood_gain(f);
    const Col rim = scale(Col{10, 150, 95}, g);
    const Col core = scale(Col{120, 255, 185}, g);
    const Col slit = scale(Col{255, 35, 60}, g);
    // Glitch: a short horizontal tear every few seconds.
    const int slot = static_cast<int>(t * 2.7);
    const bool glitch = options.glitches && hash01(slot, 7) > 0.78f && std::fmod(t * 2.7, 1.0) < 0.16;
    const int tear_row = 3 + static_cast<int>(hash01(slot, 11) * 8.0f);
    const float ex[2] = {f.left_cx, f.right_cx};
    const float ey[2] = {f.left_cy, f.right_cy};
    for (int e = 0; e < 2; ++e) {
        const float s = (e == 0) ? 1.0f : -1.0f;  // mirror for the right eye
        const float cx = ex[e] + std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.35f;
        const float cy = ey[e];
        const float k = std::min(1.0f, open);
        // Angry slant: inner corner low, outer corner high.
        float xs[4] = {cx - s * 3.9f, cx + s * 3.1f, cx + s * 2.8f, cx - s * 3.2f};
        float ys[4] = {cy - 3.5f * k, cy - 0.9f * k, cy + 1.7f * k, cy + 1.9f * k};
        c.fill(cx - 4, cy - 3.5f, cx + 4, cy + 2.0f, core, [&](float x, float y) {
            const float d = sd_convex(x, y, xs, ys, 4);
            return d;
        });
        // Rim shading towards the edges.
        c.fill(cx - 4, cy - 3.5f, cx + 4, cy + 2.0f, rim, [&](float x, float y) {
            const float d = sd_convex(x, y, xs, ys, 4);
            return std::fabs(d + 0.55f) - 0.45f;
        }, 0.7f);
        if (open > 0.3f) {
            const float px = cx + std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.75f;
            const float py = cy - 0.3f + std::clamp(f.gaze_y, -1.0f, 1.0f) * 0.4f;
            const float sry = 1.75f * k;
            c.fill(px - 1, py - sry, px + 1, py + sry, slit, [&](float x, float y) {
                const float inside = sd_convex(x, y, xs, ys, 4);
                return std::max(sd_ellipse(x - px, y - py, 0.55f, sry), inside + 0.3f);
            });
        }
    }
    // Jagged grin: teeth part when speaking, a red glow inside.
    const float v = talk(f);
    const float gap = 0.15f + v * 1.25f;
    const float my = 13.0f;
    if (v > 0.05f) {
        c.fill(6.5f, my - gap, 17.5f, my + gap, scale(Col{255, 25, 45}, 0.55f * v * g),
               [&](float x, float y) { return sd_ellipse(x - 12.0f, y - my, 5.2f, gap + 0.2f); });
    }
    for (int row = 0; row < 2; ++row) {
        const float base = (row == 0) ? my - gap : my + gap;
        const float dir = (row == 0) ? 1.0f : -1.0f;
        c.fill(6.0f, base - 1.5f, 18.0f, base + 1.5f, core, [&](float x, float y) {
            if (x < 6.4f || x > 17.6f) return 2.0f;
            const float tri = 1.0f - std::fabs(std::fmod(x - 6.4f, 1.6f) / 0.8f - 1.0f);  // 0..1 zigzag
            const float tip = base + dir * tri * 0.95f;
            return std::fabs(y - (base + tip) * 0.5f) - std::fabs(tip - base) * 0.5f - 0.32f;
        }, 0.85f);
    }
    // Small horns in the top corners.
    const Col horn = scale(Col{170, 25, 40}, 0.75f * g);
    {
        const float hx1[3] = {0.6f, 2.4f, 3.6f}, hy1[3] = {3.0f, 0.2f, 2.6f};
        const float hx2[3] = {24.4f, 22.6f, 21.4f}, hy2[3] = {3.0f, 0.2f, 2.6f};
        c.fill(0, 0, 4, 3.5f, horn, [&](float x, float y) { return sd_convex(x, y, hx1, hy1, 3); });
        c.fill(21, 0, 25, 3.5f, horn, [&](float x, float y) { return sd_convex(x, y, hx2, hy2, 3); });
    }
    if (glitch) {
        // Shift one band sideways with a chromatic split.
        for (int y = tear_row; y < std::min(c.h, tear_row + 2); ++y) {
            float rr[64], gg[64], bb[64];
            for (int x = 0; x < c.w && x < 64; ++x) {
                rr[x] = c.r[y * c.w + x];
                gg[x] = c.g[y * c.w + x];
                bb[x] = c.b[y * c.w + x];
            }
            for (int x = 0; x < c.w && x < 64; ++x) {
                const int sx = std::clamp(x - 2, 0, c.w - 1);
                const int bx = std::clamp(x + 1, 0, c.w - 1);
                c.r[y * c.w + x] = rr[sx];
                c.g[y * c.w + x] = gg[std::clamp(x - 1, 0, c.w - 1)];
                c.b[y * c.w + x] = bb[bx];
            }
        }
    }
}

// ------------------------------------------------------------------------------------------------
// Symbiote: glossy black living face (dim shimmer), huge white angular eyes, a wide toothy grin
// and a long tongue that licks out now and then.
inline void draw_symbiote(const FaceFrame& f, double t, Canvas& c, FaceOptions options) {
    const float open = openness(f);
    const float g = mood_gain(f);
    const float tf = static_cast<float>(t);
    // Living goo: a slow, very dim violet sheen sliding over the black skin.
    if (options.background) for (int y = 0; y < c.h; ++y) {
        for (int x = 0; x < c.w; ++x) {
            const float n = 0.5f + 0.5f * std::sin(x * 0.55f + tf * 0.9f + std::sin(y * 0.7f - tf * 0.6f) * 1.6f);
            const float streak = std::max(0.0f, 1.0f - std::fabs((x - y * 0.8f) - std::fmod(tf * 6.0f, 40.0f) + 8.0f) * 0.35f);
            const float a = (n * n * 0.55f + streak * 0.45f) * 0.22f;
            c.add(x, y, Col{24, 16, 52}, a * g);
        }
    }
    const Col eye_core = scale(Col{244, 246, 255}, g);
    const Col eye_rim = scale(Col{120, 132, 190}, g);
    const float ex[2] = {f.left_cx, f.right_cx};
    const float ey[2] = {f.left_cy, f.right_cy};
    for (int e = 0; e < 2; ++e) {
        const float s = (e == 0) ? 1.0f : -1.0f;
        const float cx = ex[e] + std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.5f;
        const float cy = ey[e] - 0.2f + std::clamp(f.gaze_y, -1.0f, 1.0f) * 0.35f;
        const float k = std::min(1.0f, open);
        const float lid = std::clamp(f.upper_cut + (s > 0 ? f.left_upper : f.right_upper), 0.0f, 0.6f);
        // Leaf-shaped eye: pointed outer tip swept up, heavy inner corner low.
        float xs[6] = {cx - s * 4.9f, cx - s * 1.0f, cx + s * 2.4f, cx + s * 3.5f, cx + s * 0.6f, cx - s * 3.6f};
        float ys[6] = {cy - 4.9f * k + lid * 2.0f, cy - 3.4f * k + lid * 2.6f, cy - 0.9f * k + lid * 1.6f,
                       cy + 1.3f * k, cy + 2.6f * k, cy + 0.2f * k};
        c.fill(cx - 5.5f, cy - 5.5f, cx + 4.0f, cy + 3.2f, eye_core, [&](float x, float y) {
            return sd_convex(x, y, xs, ys, 6);
        });
        c.fill(cx - 5.5f, cy - 5.5f, cx + 4.0f, cy + 3.2f, eye_rim, [&](float x, float y) {
            const float d = sd_convex(x, y, xs, ys, 6);
            return std::fabs(d + 0.5f) - 0.42f;
        }, 0.75f);
    }
    // Grin: corners swept up, rows of teeth, the mouth opens with speech and breathes at rest.
    const float v = talk(f);
    const float breathe = 0.5f + 0.5f * std::sin(tf * 1.3f);
    const float gape = 0.8f + 0.25f * breathe + v * 1.5f;
    auto top = [&](float x) {
        const float u = (x - 12.0f) / 10.5f;
        return 12.35f - 1.9f * u * u;
    };
    auto bot = [&](float x) {
        const float u = (x - 12.0f) / 10.5f;
        return 12.75f + gape - (1.2f + gape * 0.6f) * u * u;
    };
    const Col inside = scale(Col{95, 0, 28}, 0.55f * g);
    const Col tooth = scale(Col{236, 240, 250}, g);
    for (int y = 8; y < c.h; ++y) {
        for (int x = 1; x < c.w - 1; ++x) {
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            const float t0 = top(fx), t1 = bot(fx);
            if (t1 <= t0 + 0.05f) continue;
            const float mouth = std::min(cover(t0 - fy), cover(fy - t1)) * smoothstep01((10.7f - std::fabs(fx - 12.0f)) * 1.5f);
            if (mouth > 0.004f) c.over(x, y, inside, mouth);
            const float lip = std::max(cover(std::fabs(fy - t0) - 0.32f), cover(std::fabs(fy - t1) - 0.32f)) *
                              smoothstep01((10.9f - std::fabs(fx - 12.0f)) * 1.5f);
            if (lip > 0.004f) c.over(x, y, scale(Col{130, 140, 190}, 0.45f * g), lip * 0.45f);
            // Upper teeth hang down from the top lip, lower teeth stand on the bottom lip.
            // One fang every second column (a dark gap between): reads as teeth, not a white bar.
            const bool fang_col = ((x & 1) == 0);
            const bool fang_lo = ((x & 1) == 1);
            const float centre = 1.0f - 0.35f * std::fabs(fx - 12.0f) / 10.5f;  // longer in the middle
            const float up_len = fang_col ? (1.1f + 0.45f * gape) * centre : 0.0f;
            const float lo_len = fang_lo ? (0.9f + 0.35f * gape) * centre : 0.0f;
            const float du = up_len > 0.0f ? std::max(t0 - 0.2f - fy, fy - (t0 + up_len)) : 9.0f;
            const float dl = lo_len > 0.0f ? std::max(fy - (t1 + 0.2f), (t1 - lo_len) - fy) : 9.0f;
            const float edge = smoothstep01((10.4f - std::fabs(fx - 12.0f)) * 1.5f);
            const float at = std::max(cover(du), cover(dl)) * edge;
            if (at > 0.004f) c.over(x, y, tooth, at);
        }
    }
    // Tongue: licks out every ~7 s at rest, wriggles inside while speaking.
    const double cycle = std::fmod(t, 7.3);
    float reach = 0.0f;
    if (v > 0.1f) {
        reach = 0.25f + 0.25f * v;
    } else if (cycle < 2.0) {
        const float u = static_cast<float>(cycle / 2.0);
        reach = smoothstep01(u / 0.25f) * (1.0f - smoothstep01((u - 0.75f) / 0.25f));
    }
    if (options.effects && reach > 0.02f) {
        const Col tongue = scale(Col{235, 40, 96}, g);
        const float bx = 12.6f, by = (top(12.6f) + bot(12.6f)) * 0.5f + 0.3f;
        float px = bx, py = by;
        const int segs = 7;
        for (int i = 1; i <= segs; ++i) {
            const float u = static_cast<float>(i) / segs;
            const float len = 6.2f * reach;
            const float wig = std::sin(tf * 9.0f + u * 4.5f) * 1.1f * u;
            const float nx = bx + u * len * 0.55f + wig;
            const float ny = by + u * len * 0.85f;
            c.line(px, py, nx, ny, 1.25f - 0.5f * u, tongue);
            px = nx;
            py = ny;
        }
    }
}

// ------------------------------------------------------------------------------------------------
inline void draw_cat(const FaceFrame& f, double t, Canvas& c) {
    const float open = openness(f);
    const float g = mood_gain(f);
    const float tf = static_cast<float>(t);
    const Col ear = scale(Col{230, 140, 50}, 0.7f * g);
    {
        const float ax[3] = {0.2f, 1.6f, 4.6f}, ay[3] = {3.4f, -0.4f, 1.2f};
        const float bx[3] = {24.8f, 23.4f, 20.4f}, by[3] = {3.4f, -0.4f, 1.2f};
        const float aix[3] = {1.2f, 1.9f, 3.4f}, aiy[3] = {2.4f, 0.8f, 1.5f};
        const float bix[3] = {23.8f, 23.1f, 21.6f}, biy[3] = {2.4f, 0.8f, 1.5f};
        c.fill(0, 0, 5, 4, ear, [&](float x, float y) { return sd_convex(x, y, ax, ay, 3); });
        c.fill(20, 0, 25, 4, ear, [&](float x, float y) { return sd_convex(x, y, bx, by, 3); });
        const Col ear_in = scale(Col{255, 120, 150}, 0.55f * g);
        c.fill(0, 0, 5, 4, ear_in, [&](float x, float y) { return sd_convex(x, y, aix, aiy, 3); });
        c.fill(20, 0, 25, 4, ear_in, [&](float x, float y) { return sd_convex(x, y, bix, biy, 3); });
    }
    const Col iris_in = scale(Col{205, 240, 70}, g);
    const Col iris_out = scale(Col{235, 150, 25}, g);
    // Pupil width: wide when listening, a thin slit when sleepy or thinking.
    float dil = 0.45f;
    if (f.mood == FaceMood::Listening) dil = 1.15f;
    else if (f.mood == FaceMood::Speaking) dil = 0.75f;
    else if (f.mood == FaceMood::IdleSleepy) dil = 0.25f;
    else if (f.mood == FaceMood::Thinking) dil = 0.3f;
    const float ex[2] = {f.left_cx, f.right_cx};
    const float ey[2] = {f.left_cy + 0.3f, f.right_cy + 0.3f};
    for (int e = 0; e < 2; ++e) {
        const float cx = ex[e], cy = ey[e];
        const float rx = 3.0f, ry = std::max(0.3f, 2.9f * std::min(1.0f, open));
        for (int y = static_cast<int>(cy - ry) - 1; y <= static_cast<int>(cy + ry) + 1; ++y) {
            for (int x = static_cast<int>(cx - rx) - 1; x <= static_cast<int>(cx + rx) + 1; ++x) {
                const float d = sd_ellipse(x - cx, y - cy, rx, ry);
                const float a = cover(d);
                if (a <= 0.004f) continue;
                const float rr = std::hypot((x - cx) / rx, (y - cy) / std::max(0.3f, ry));
                c.over(x, y, mix(iris_in, iris_out, rr), a);
            }
        }
        const float px = cx + std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.9f;
        const float py = cy + std::clamp(f.gaze_y, -1.0f, 1.0f) * 0.5f;
        c.carve(px - 2, cy - ry, px + 2, cy + ry, [&](float x, float y) {
            return std::max(sd_ellipse(x - px, y - py, dil, ry * 0.92f), sd_ellipse(x - cx, y - cy, rx, ry));
        }, 0.04f);
        if (open > 0.55f) c.disc(cx - 1.1f, cy - 1.2f, 0.45f, Col{255, 255, 240}, 0.8f);
    }
    // Nose and the "w" mouth.
    const Col pink = scale(Col{255, 120, 160}, g);
    {
        const float nx[3] = {11.0f, 13.0f, 12.0f}, ny[3] = {10.5f, 10.5f, 11.6f};
        c.fill(10.5f, 10, 13.5f, 12, pink, [&](float x, float y) { return sd_convex(x, y, nx, ny, 3); });
    }
    const float v = talk(f);
    if (v > 0.06f) {
        const float ry = 0.35f + v * 1.3f;
        c.fill(10.5f, 12.0f, 13.5f, 14.8f, scale(Col{120, 20, 40}, 0.7f * g),
               [&](float x, float y) { return sd_ellipse(x - 12.0f, y - (12.6f + ry * 0.6f), 1.3f, ry); });
    }
    const Col mouth = scale(Col{255, 150, 170}, 0.9f * g);
    for (int side = -1; side <= 1; side += 2) {
        const float acx = 12.0f + side * 1.05f, acy = 11.9f;
        c.fill(acx - 1.6f, acy - 0.2f, acx + 1.6f, acy + 1.6f, mouth, [&](float x, float y) {
            const float d = std::fabs(std::hypot(x - acx, y - acy) - 1.05f) - 0.36f;
            return (y < acy) ? std::max(d, acy - y) : d;
        });
    }
    // Whiskers, with an occasional twitch.
    const float tw = std::sin(tf * 23.0f) * smoothstep01(1.0f - std::fabs(std::fmod(tf, 5.3f) - 0.3f) * 4.0f) * 0.5f;
    const Col wh = scale(Col{185, 190, 200}, 0.30f * g);
    for (int k = 0; k < 2; ++k) {
        const float y0 = 12.0f + k * 1.4f;
        const float y1 = y0 - 0.8f + k * 1.6f;
        c.line(9.4f, y0, 3.4f, y1 + tw, 0.42f, wh);
        c.line(14.6f, y0, 20.6f, y1 - tw, 0.42f, wh);
    }
}

// ------------------------------------------------------------------------------------------------
inline void draw_robot(const FaceFrame& f, double t, Canvas& c) {
    const float open = openness(f);
    const float g = mood_gain(f);
    const float tf = static_cast<float>(t);
    const Col panel = scale(Col{0, 175, 255}, g);
    const Col hot = scale(Col{220, 250, 255}, g);
    const float ex[2] = {f.left_cx, f.right_cx};
    const float ey[2] = {f.left_cy, f.right_cy};
    const bool thinking = f.mood == FaceMood::Thinking;
    const float scan = std::fmod(tf * 7.0f, 14.0f) - 2.0f;  // row of the scan bar
    for (int e = 0; e < 2; ++e) {
        const float cx = ex[e] + std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.3f;
        const float cy = ey[e];
        const float hx = 3.3f, hy = std::max(0.3f, 2.8f * std::min(1.0f, open));
        for (int y = static_cast<int>(cy - hy) - 1; y <= static_cast<int>(cy + hy) + 1; ++y) {
            for (int x = static_cast<int>(cx - hx) - 1; x <= static_cast<int>(cx + hx) + 1; ++x) {
                const float a = cover(sd_round_box(x - cx, y - cy, hx, hy, 0.9f));
                if (a <= 0.004f) continue;
                // LED-panel scanlines, a sweeping bright bar while thinking.
                float k = (y % 2 == 0) ? 0.78f : 0.58f;
                if (thinking) k += 0.55f * std::max(0.0f, 1.0f - std::fabs(y - scan) * 0.8f);
                c.over(x, y, scale(panel, std::min(1.0f, k)), a);
            }
        }
        // Bright square "pupil" that tracks the gaze.
        const float px = cx + std::clamp(f.gaze_x, -1.45f, 1.45f) * 1.25f;
        const float py = cy + std::clamp(f.gaze_y, -1.0f, 1.0f) * 0.8f;
        if (open > 0.35f) {
            c.fill(px - 1.5f, py - 1.5f, px + 1.5f, py + 1.5f, hot, [&](float x, float y) {
                return std::max(sd_round_box(x - px, y - py, 1.0f, 1.0f * std::min(1.0f, open), 0.3f),
                                sd_round_box(x - cx, y - cy, hx - 0.3f, hy - 0.3f, 0.8f));
            });
        }
    }
    // Equalizer mouth: bars dance with the voice, a calm line with a blinking cursor at rest.
    const float v = talk(f);
    const Col bar = scale(Col{0, 230, 210}, g);
    for (int i = 0; i < 9; ++i) {
        const float x = 8.0f + i;
        const float wave = 0.5f + 0.5f * std::sin(tf * 13.0f + i * 1.35f + std::sin(tf * 5.1f + i) * 1.2f);
        const float env = 1.0f - std::fabs(i - 4.0f) / 6.0f;
        const float hgt = 0.35f + v * (0.6f + 1.7f * wave) * env;
        c.fill(x - 0.6f, 13.0f - hgt, x + 0.6f, 13.0f + hgt, bar, [&](float px, float py) {
            return std::max(std::fabs(px - x) - 0.38f, std::fabs(py - 13.0f) - hgt);
        }, 0.9f);
    }
    if (v < 0.06f && std::fmod(tf, 1.1f) < 0.55f) c.disc(17.6f, 13.0f, 0.45f, hot, 0.8f);
}

// ------------------------------------------------------------------------------------------------
inline void draw_kawaii(const FaceFrame& f, double t, Canvas& c) {
    const float open = openness(f);
    const float g = mood_gain(f);
    const float tf = static_cast<float>(t);
    const Col eye = scale(Col{95, 135, 255}, g);
    const Col eye_deep = scale(Col{55, 60, 190}, g);
    const Col shine = Col{255, 255, 255};
    const Col blush = scale(Col{255, 85, 140}, g);
    const bool joy = happy(f) && f.mood != FaceMood::Speaking;
    const float ex[2] = {f.left_cx, f.right_cx};
    const float ey[2] = {f.left_cy, f.right_cy};
    for (int e = 0; e < 2; ++e) {
        const float cx = ex[e], cy = ey[e] + 0.2f;
        if (joy) {
            // ^ ^ eyes
            c.line(cx - 2.4f, cy + 0.9f, cx, cy - 1.4f, 0.9f, eye);
            c.line(cx, cy - 1.4f, cx + 2.4f, cy + 0.9f, 0.9f, eye);
        } else {
            const float r = 2.9f, ry = std::max(0.35f, r * std::min(1.0f, open));
            for (int y = static_cast<int>(cy - ry) - 1; y <= static_cast<int>(cy + ry) + 1; ++y) {
                for (int x = static_cast<int>(cx - r) - 1; x <= static_cast<int>(cx + r) + 1; ++x) {
                    const float a = cover(sd_ellipse(x - cx, y - cy, r, ry));
                    if (a <= 0.004f) continue;
                    c.over(x, y, mix(eye, eye_deep, std::clamp((y - cy) / ry * 0.5f + 0.5f, 0.0f, 1.0f)), a);
                }
            }
            if (open > 0.45f) {
                const float tw = 0.75f + 0.25f * std::sin(tf * 3.1f + e);
                const float gx = std::clamp(f.gaze_x, -1.45f, 1.45f) * 0.6f;
                const float gy = std::clamp(f.gaze_y, -1.0f, 1.0f) * 0.45f;
                c.disc(cx - 1.0f + gx, cy - 1.05f + gy, 0.95f, shine, 0.95f * tw);
                c.disc(cx + 1.1f + gx, cy + 0.9f + gy, 0.45f, shine, 0.8f * tw);
            }
        }
        const float pulse = 0.32f + 0.12f * std::sin(tf * 1.7f);
        const float bx = cx + ((e == 0) ? -1.2f : 1.2f), by = cy + 3.9f;
        c.fill(bx - 2.0f, by - 1.0f, bx + 2.0f, by + 1.0f, blush,
               [&](float x, float y) { return sd_ellipse(x - bx, y - by, 1.5f, 0.55f); }, pulse);
    }
    const float v = talk(f);
    const Col mouth = scale(Col{255, 150, 175}, g);
    if (v > 0.06f) {
        const float r = 0.55f + v * 0.85f;
        c.fill(12.0f - r - 1, 12.6f - r - 1, 12.0f + r + 1, 12.6f + r + 1, scale(Col{160, 40, 70}, 0.8f * g),
               [&](float x, float y) { return sd_ellipse(x - 12.0f, y - 12.6f, r * 0.9f, r); });
        c.fill(12.0f - r - 1, 12.6f - r - 1, 12.0f + r + 1, 12.6f + r + 1, mouth,
               [&](float x, float y) { return std::fabs(sd_ellipse(x - 12.0f, y - 12.6f, r * 0.9f, r)) - 0.35f; });
    } else {
        // Tiny "ω" mouth.
        for (int side = -1; side <= 1; side += 2) {
            const float acx = 12.0f + side * 0.85f, acy = 12.2f;
            c.fill(acx - 1.3f, acy - 0.2f, acx + 1.3f, acy + 1.3f, mouth, [&](float x, float y) {
                const float d = std::fabs(std::hypot(x - acx, y - acy) - 0.85f) - 0.33f;
                return (y < acy) ? std::max(d, acy - y) : d;
            });
        }
    }
}

}  // namespace face_detail

// Renders `style` for the rig frame `f` into width*height pixels (25x16 layout).
inline void render_face_styled(FaceFrame f, FaceStyle style, double t_sec, int width, int height,
                               MatrixRgb* out_pixels, FaceOptions options = {}) {
    if (!options.emotions) {
        const float blink = std::min(f.lid_open,1.0f);
        f = FaceFrame{};
        f.lid_open = blink;
    }
    const double motion = options.effects ? t_sec : 0.0;
    if (!out_pixels || width <= 0 || height <= 0) return;
    if (style == FaceStyle::Visor || static_cast<size_t>(width) * height > face_detail::kMaxPixels) {
        render_face_matrix(f, motion, width, height, out_pixels);
        return;
    }
    face_detail::Canvas c;
    c.w = width;
    c.h = height;
    switch (style) {
        case FaceStyle::Humanoid: face_detail::draw_humanoid(f, motion, c); break;
        case FaceStyle::CyberDemon: face_detail::draw_cyber_demon(f, t_sec, c, options); break;
        case FaceStyle::Symbiote: face_detail::draw_symbiote(f, motion, c, options); break;
        case FaceStyle::Cat: face_detail::draw_cat(f, motion, c); break;
        case FaceStyle::Robot: face_detail::draw_robot(f, motion, c); break;
        case FaceStyle::Kawaii: face_detail::draw_kawaii(f, motion, c); break;
        case FaceStyle::Visor:
        default: break;
    }
    for (int i = 0; i < width * height; ++i) {
        out_pixels[i] = MatrixRgb{static_cast<uint8_t>(std::clamp(c.r[i] + 0.5f, 0.0f, 255.0f)),
                                  static_cast<uint8_t>(std::clamp(c.g[i] + 0.5f, 0.0f, 255.0f)),
                                  static_cast<uint8_t>(std::clamp(c.b[i] + 0.5f, 0.0f, 255.0f))};
    }
}

}  // namespace openstation
