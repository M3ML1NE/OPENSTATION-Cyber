#include "hw/screen_animation_policy.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>

static void print_face_ascii(const char* label, const std::array<openstation::MatrixRgb, 25 * 16>& px) {
    std::printf("=== %s ===\n", label);
    const char* ramp = " .:-=+*#%@";
    for (int y = 0; y < 16; ++y) {
        std::printf("%2d|", y);
        for (int x = 0; x < 25; ++x) {
            const auto& c = px[static_cast<size_t>(y * 25 + x)];
            int lum = (77 * c.r + 150 * c.g + 29 * c.b) >> 8;
            int idx = (lum * 9 + 127) / 255;
            if (idx < 0) idx = 0;
            if (idx > 9) idx = 9;
            std::putchar(ramp[idx]);
        }
        std::printf("|\n");
    }
}

int main() {
    using namespace openstation;

    // 1. Subpixel marquee positioning & soft edge vignette
    {
        const double center_x = compute_marquee_scroll_x(2.0, 11, 25, 16.0, false);
        assert(std::fabs(center_x - 7.0) < 1e-6);

        const double scroll_start = compute_marquee_scroll_x(0.0, 60, 25, 20.0, true);
        const double scroll_step = compute_marquee_scroll_x(0.025, 60, 25, 20.0, true);
        assert(std::fabs(scroll_start - 25.0) < 1e-6);
        assert(std::fabs(scroll_step - 24.5) < 1e-6);

        assert(screen_edge_fade_factor(-1, 25) == 0.0f);
        assert(screen_edge_fade_factor(0, 25) < 0.6f);
        assert(screen_edge_fade_factor(12, 25) == 1.0f);
        assert(screen_edge_fade_factor(24, 25) < 0.6f);
    }

    // 2. Smooth spectrum envelope
    {
        std::array<float, 24> raw{};
        std::array<float, 24> smoothed{};
        raw.fill(1.5f);
        smooth_spectrum_step(raw, smoothed, 0.03f);
        const float after_attack = smoothed[0];
        assert(after_attack > 0.35f && after_attack <= 1.0f);

        raw.fill(0.0f);
        smooth_spectrum_step(raw, smoothed, 0.03f);
        assert(smoothed[0] < after_attack && smoothed[0] > 0.1f);
    }

    // 3. Organic Vector/Cozmo-style FaceRig expressions, blinks & pixel rendering
    {
        FaceRigState rig;
        double t = 0.0;
        float min_lid = 1.0f;
        float max_gaze = 0.0f;
        FaceFrame blink_frame{};
        FaceFrame idle_frame{};
        for (int i = 0; i < 200; ++i) {
            t += 0.03;
            const FaceFrame f = step_face_rig(rig, 0, t, 0.03f, 0.0f, 20.0f);
            if (f.lid_open < min_lid) {
                min_lid = f.lid_open;
                blink_frame = f;
            }
            if (i == 10) idle_frame = f;
            max_gaze = std::max(max_gaze, std::fabs(f.gaze_x));
            assert(f.left_cx >= 4.0f && f.right_cx <= 21.0f);
            assert(f.eye_rx >= 2.5f && f.eye_ry >= 0.5f);
        }
        assert(min_lid < 0.35f);
        assert(max_gaze > 0.1f);

        // Render and inspect real 25x16 frames
        std::array<MatrixRgb, 25 * 16> px{};
        render_face_matrix(idle_frame, 0.3, 25, 16, px.data());
        print_face_ascii("IdleCalm", px);
        // Eyes stay solidly illuminated at center with NO dark pupil hole (center lum > rim lum)
        const auto& c_eye = px[static_cast<size_t>(7 * 25 + 6)];
        assert(c_eye.r + c_eye.g + c_eye.b > 320);

        // Nose bridge column x=12 stays completely clean when looking near center
        FaceFrame center_f{};
        center_f.mood = FaceMood::IdleCalm;
        render_face_matrix(center_f, 0.0, 25, 16, px.data());
        for (int y = 0; y < 16; ++y) {
            const auto& nb = px[static_cast<size_t>(y * 25 + 12)];
            assert(nb.r == 0 && nb.g == 0 && nb.b == 0);
        }

        // Blink frame compresses vertically into clean horizontal slit around y=7
        render_face_matrix(blink_frame, 1.0, 25, 16, px.data());
        print_face_ascii("Blink", px);
        assert(px[static_cast<size_t>(3 * 25 + 6)].g == 0);
        assert(px[static_cast<size_t>(7 * 25 + 6)].b > 120);

        // Thinking tilts brow asymmetrically & looks upward
        FaceFrame tf{};
        for (int i = 0; i < 30; ++i) {
            t += 0.03;
            tf = step_face_rig(rig, 2, t, 0.03f, 0.0f, 20.0f);
        }
        assert(tf.mood == FaceMood::Thinking);
        assert(std::max(tf.left_upper, tf.right_upper) + tf.upper_cut > 0.3f);
        assert(tf.gaze_y < -0.2f);
        assert(std::fabs(tf.left_upper - tf.right_upper) > 0.2f);
        render_face_matrix(tf, t, 25, 16, px.data());
        print_face_ascii("Thinking", px);

        // Happy frame forms joyful crescent arc (center bottom row of eye darker than corners!)
        FaceFrame hf{};
        hf.mood = FaceMood::IdleHappy;
        hf.lower_smile = 0.68f;
        render_face_matrix(hf, t, 25, 16, px.data());
        print_face_ascii("IdleHappy", px);
        assert(px[static_cast<size_t>(11 * 25 + 6)].g == 0); // carved upward arc at eye bottom center

        // Speaking modulates lower smile & warms colors (expressions morph in over ~0.3 s)
        FaceFrame sf{};
        for (int i = 0; i < 10; ++i) {
            t += 0.03;
            sf = step_face_rig(rig, 3, t, 0.03f, 0.90f, 20.0f);
        }
        assert(sf.mood == FaceMood::Speaking);
        assert(sf.lower_smile > 0.3f);
        assert(sf.voice_level > 0.3f);
        render_face_matrix(sf, t, 25, 16, px.data());
        print_face_ascii("Speaking", px);

        // Dim room (~0.4 lux) stays alert and expressive; pitch-dark room (<0.08 lux) sleeps calmly
        const FaceFrame dim_idle = step_face_rig(rig, 0, t + 50.0, 0.03f, 0.0f, 0.4f);
        assert(dim_idle.mood == FaceMood::IdleCalm || dim_idle.mood == FaceMood::IdleHappy);

        const FaceFrame dark_idle = step_face_rig(rig, 0, t + 50.0, 0.03f, 0.0f, 0.05f);
        assert(dark_idle.mood == FaceMood::IdleSleepy);
        render_face_matrix(dark_idle, t + 50.0, 25, 16, px.data());
        print_face_ascii("IdleSleepy", px);
    }

    // 4. AI Snake reaches food cleanly on 25x16 arena without collisions
    {
        SnakeArenaState snake;
        reset_snake_arena(snake, 25, 16);
        const auto initial_food = snake.food;
        bool ate_food = false;
        for (int step = 0; step < 300; ++step) {
            step_snake_arena(snake, 25, 16, 0.05f);
            assert(snake.body.size() >= 5 && snake.body.size() <= snake.max_len + 1);
            std::set<std::pair<int, int>> uniq;
            for (const auto& p : snake.body) {
                assert(p.x >= 0 && p.x < 25 && p.y >= 0 && p.y < 16);
                assert(uniq.insert({p.x, p.y}).second);
            }
            if (!(snake.food == initial_food)) ate_food = true;
        }
        assert(ate_food);
    }

    std::printf("ANIM_TEST_OK\n");
    // 8. Smoothness helpers for the LED screen (v1.6.69)
    {
        // Whole-pixel centring for static text (odd leftover width no longer lands on x.5).
        assert(std::fabs(compute_marquee_scroll_x(1.0, 12, 25, 16.0, false) - 6.0) < 1e-9);

        // Crisp sub-pixel: exact pixels stay put, early/late fractions snap, the step is monotonic.
        assert(crisp_subpixel_x(5.0) == 5.0);
        assert(crisp_subpixel_x(5.2) == 5.0);
        assert(crisp_subpixel_x(5.85) == 6.0);
        assert(std::fabs(crisp_subpixel_x(5.5) - 5.5) < 1e-9);
        assert(std::fabs(crisp_subpixel_x(-3.2) - (-3.0)) < 1e-9);  // left of the screen as well
        assert(std::fabs(crisp_subpixel_x(-3.85) - (-4.0)) < 1e-9);
        double prev = -100.0;
        for (int i = 0; i <= 1000; ++i) {
            const double v = crisp_subpixel_x(-5.0 + i * 0.013);
            assert(v >= prev - 1e-12);
            prev = v;
        }

        // Perceptual mix: endpoints exact, equal pixels untouched, hand-over has no bright double exposure.
        assert(perceptual_mix(200.0f, 50.0f, 0.0f) == 200.0f);
        assert(std::fabs(perceptual_mix(200.0f, 50.0f, 1.0f) - 50.0f) < 1e-3f);
        assert(std::fabs(perceptual_mix(120.0f, 120.0f, 0.37f) - 120.0f) < 1e-3f);
        const float out_px = perceptual_mix(255.0f, 0.0f, 0.5f);
        const float in_px = perceptual_mix(0.0f, 255.0f, 0.5f);
        assert(out_px < 127.5f && in_px < 127.5f);   // linear would show both at 50% (~73% perceived)
        assert(out_px + in_px > 100.0f);            // ...but the screen does not go dark either

        // Clock flip: rows start top to bottom, every row completes within the total time.
        assert(clock_flip_progress(0.0, 0, 16) == 0.0f);
        assert(clock_flip_progress(0.15, 0, 16) > clock_flip_progress(0.15, 15, 16));
        for (int y = 0; y < 16; ++y) assert(clock_flip_progress(kClockFlipTotalSec + 1e-6, y, 16) == 1.0f);
        assert(clock_flip_progress(-1.0, 3, 16) == 0.0f);

        // Backlight easing: first value snaps, then glides (up faster than down), lands exactly.
        float bl = smooth_backlight_step(-1.0f, 40.0f, 0.02f);
        assert(bl == 40.0f);
        bl = smooth_backlight_step(bl, 120.0f, 0.02f);
        assert(bl > 40.0f && bl < 80.0f);
        for (int i = 0; i < 200; ++i) bl = smooth_backlight_step(bl, 120.0f, 0.02f);
        assert(bl == 120.0f);
        const float down = smooth_backlight_step(120.0f, 20.0f, 0.02f);
        const float up = smooth_backlight_step(20.0f, 120.0f, 0.02f);
        assert((120.0f - down) < (up - 20.0f));

        // Blink lid: starts and ends open, closes in the first 40%, continuous.
        assert(std::fabs(face_blink_lid(0.0f) - 1.0f) < 1e-6f);
        assert(face_blink_lid(0.40f) < 0.07f);
        assert(face_blink_lid(1.0f) > 0.999f);
        for (int i = 1; i <= 100; ++i) {
            assert(std::fabs(face_blink_lid(i / 100.0f) - face_blink_lid((i - 1) / 100.0f)) < 0.08f);
        }

        // Expression morph: calm -> listening glides over several frames instead of snapping.
        FaceRigState rig;
        FaceFrame f{};
        double t = 0.0;
        for (int i = 0; i < 60; ++i, t += 0.02) f = step_face_rig(rig, 0, t, 0.02f, 0.0f, 20.0f);
        const float calm_core_r = f.core[0];
        assert(f.has_colors);
        f = step_face_rig(rig, 2, t, 0.02f, 0.0f, 20.0f);  // thinking: purple rim, top lid cut
        const float first_rim_r = f.rim[0];
        assert(f.mood == FaceMood::Thinking);
        assert(first_rim_r < 60.0f);  // still close to the calm cyan rim after one frame (target 115)
        for (int i = 0; i < 60; ++i) { t += 0.02; f = step_face_rig(rig, 2, t, 0.02f, 0.0f, 20.0f); }
        assert(f.rim[0] > 105.0f);  // ...and reaches the thinking palette after ~1 s
        assert(std::fabs(calm_core_r - 95.0f) < 1.0f);

        // Rendering a hand-built frame (no smoothed colours) still uses the mood palette.
        std::array<MatrixRgb, 25 * 16> px{};
        FaceFrame hf{};
        hf.mood = FaceMood::IdleHappy;
        render_face_matrix(hf, 0.0, 25, 16, px.data());
        bool any_mint = false;
        for (const auto& c : px) any_mint = any_mint || (c.g > 200 && c.r < 140 && c.b < 250 && c.b > 150);
        assert(any_mint);
    }

    // 9. Sleep mode front LED clock policy (clock stays visible softly dimmed unless mode == "off" or disabled)
    {
        assert(sleep_shows_clock(true, true, "clock"));
        assert(sleep_shows_clock(true, true, "face"));
        assert(!sleep_shows_clock(true, true, "off"));
        assert(!sleep_shows_clock(true, false, "clock"));
        assert(!sleep_shows_clock(false, true, "clock"));

        // Manual 100% (bl=255, max=255) is gently capped at <= 32% (81) during sleep
        const int cap_manual = effective_sleep_clock_backlight(255, 255, false);
        assert(cap_manual >= 12 && cap_manual <= 81);
        // Zero manual brightness without auto-brightness still honors dark room off
        assert(effective_sleep_clock_backlight(0, 255, false) == 0);
        // Low adaptive lux stays readable above floor (>= 5%)
        const int floor_auto = effective_sleep_clock_backlight(2, 255, true);
        assert(floor_auto >= 12);
    }

    // 10. Front LED timer countdown formatting
    {
        int d[4] = {};
        bool hrs = true;
        format_timer_countdown_digits(305, d, hrs);
        assert(!hrs && d[0] == 0 && d[1] == 5 && d[2] == 0 && d[3] == 5);
        format_timer_countdown_digits(3665, d, hrs);
        assert(hrs && d[0] == 0 && d[1] == 1 && d[2] == 0 && d[3] == 1);
        format_timer_countdown_digits(-10, d, hrs);
        assert(!hrs && d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0);
    }

    return 0;
}
