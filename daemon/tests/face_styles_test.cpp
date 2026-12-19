// Face styles: every style lights the eyes, blinks, and opens its mouth with speech.
#include "hw/face_styles.hpp"

#include <cassert>
#include <cstdio>
#include <vector>

using namespace openstation;

namespace {

constexpr int W = 25;
constexpr int H = 16;

float region_energy(const std::vector<MatrixRgb>& px, int x0, int y0, int x1, int y1) {
    float sum = 0.0f;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const MatrixRgb& p = px[static_cast<size_t>(y * W + x)];
            sum += p.r + p.g + p.b;
        }
    }
    return sum;
}

FaceFrame settled(int mode, float voice) {
    FaceRigState rig;
    FaceFrame f;
    double t = 0.0;
    const float dt = 1.0f / 30.0f;
    for (; t < 0.6; t += dt) f = step_face_rig(rig, 0, t, dt, 0.0f, 30.0f);
    for (double end = t + 0.6; t < end; t += dt) f = step_face_rig(rig, mode, t, dt, voice, 30.0f);
    f.lid_open = 1.0f;
    return f;
}

}  // namespace

int main() {
    assert(face_style_from_name("") == FaceStyle::Visor);
    assert(face_style_from_name("classic") == FaceStyle::Visor);
    assert(face_style_from_name("symbiote") == FaceStyle::Symbiote);
    assert(face_style_from_name("garbage") == FaceStyle::Visor);
    for (const char* n : {"classic", "humanoid", "cyber_demon", "symbiote", "cat", "robot", "kawaii"}) {
        assert(is_known_face_style(n));
        assert(std::string(face_style_name(face_style_from_name(n))) == n);
    }
    assert(!is_known_face_style("venom"));
    assert(!is_known_face_style(""));

    const FaceStyle all[] = {FaceStyle::Visor, FaceStyle::Humanoid, FaceStyle::CyberDemon, FaceStyle::Symbiote,
                             FaceStyle::Cat,   FaceStyle::Robot,    FaceStyle::Kawaii};
    std::vector<MatrixRgb> open_px(W * H), shut_px(W * H), quiet_px(W * H), loud_px(W * H);
    for (FaceStyle s : all) {
        FaceFrame idle = settled(0, 0.0f);
        render_face_styled(idle, s, 1.0, W, H, open_px.data());
        // Eyes are lit (rows 2..11 around both eye centres).
        assert(region_energy(open_px, 1, 2, 10, 11) > 600.0f);
        assert(region_energy(open_px, 14, 2, 23, 11) > 600.0f);

        // A blink clearly darkens the eye area.
        FaceFrame shut = idle;
        shut.lid_open = 0.08f;
        shut.eye_ry = std::max(0.72f, idle.eye_ry * 0.08f);  // as step_face_rig does for a blink
        render_face_styled(shut, s, 1.0, W, H, shut_px.data());
        assert(region_energy(shut_px, 1, 1, 23, 9) < region_energy(open_px, 1, 1, 23, 9) * 0.75f);

        // Speech opens the mouth (more light in the mouth rows than a quiet speaking frame).
        if (s != FaceStyle::Visor) {
            FaceFrame quiet = settled(3, 0.0f);
            quiet.voice_level = 0.0f;
            FaceFrame loud = quiet;
            loud.voice_level = 0.95f;
            render_face_styled(quiet, s, 2.0, W, H, quiet_px.data());
            render_face_styled(loud, s, 2.0, W, H, loud_px.data());
            float diff = 0.0f;
            for (int y = 10; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const MatrixRgb& a = quiet_px[static_cast<size_t>(y * W + x)];
                    const MatrixRgb& b = loud_px[static_cast<size_t>(y * W + x)];
                    diff += std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b);
                }
            }
            assert(diff > 150.0f);
        }

        // Rendering is deterministic for the same frame and time (no hidden state).
        std::vector<MatrixRgb> again(W * H);
        render_face_styled(idle, s, 1.0, W, H, again.data());
        for (int i = 0; i < W * H; ++i) {
            assert(again[i].r == open_px[i].r && again[i].g == open_px[i].g && again[i].b == open_px[i].b);
        }
    }

    // The symbiote's tongue licks out at the start of its cycle and is gone later.
    {
        FaceFrame idle = settled(0, 0.0f);
        std::vector<MatrixRgb> out_px(W * H), in_px(W * H);
        render_face_styled(idle, FaceStyle::Symbiote, 7.3 * 3 + 1.0, W, H, out_px.data());
        render_face_styled(idle, FaceStyle::Symbiote, 7.3 * 3 + 4.0, W, H, in_px.data());
        float pink_out = 0.0f, pink_in = 0.0f;
        for (int i = 0; i < W * H; ++i) {
            if (out_px[i].r > 120 && out_px[i].g < 90) pink_out += 1.0f;
            if (in_px[i].r > 120 && in_px[i].g < 90) pink_in += 1.0f;
        }
        assert(pink_out > pink_in + 2.0f);
    }

    {
        auto f = settled(0,0);
        std::vector<MatrixRgb> a(W*H), b(W*H);
        auto draw = [&](FaceStyle style, double time, FaceOptions o = {}) {
            render_face_styled(f,style,time,W,H,a.data());
            render_face_styled(f,style,time,W,H,b.data(),o);
            for (int i=0;i<W*H;i++)
                if (a[i].r!=b[i].r || a[i].g!=b[i].g || a[i].b!=b[i].b) return true;
            return false;
        };
        assert(!draw(FaceStyle::Cat,1));
        assert(draw(FaceStyle::Symbiote,1,{false,true,true,true}));
        assert(draw(FaceStyle::Symbiote,1,{true,true,true,false}));
        bool tear=false;
        for (int i=0;i<80;i++)
            tear |= draw(FaceStyle::CyberDemon,(i+0.05)/2.7,{true,false,true,true});
        assert(tear);
        f = settled(3,0.9f);
        assert(draw(FaceStyle::Robot,1,{true,true,false,true}));
    }
    std::printf("ALL_FACE_STYLE_TESTS_PASSED\n");
    return 0;
}
