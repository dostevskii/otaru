// curves_gpu (plan 11 task 2, P11-R3, P11-R4): the two curve passes on the GPU against the CPU references of
// engine/curves (apply_scene_curve, apply_tone_curve), on a fixed synthetic 64x48 scene built in ProPhoto (grey steps
// over +-6 stops, red, green and blue bands with 3 % of the other two channels, one zero and one negative pixel) and
// converted to ACES2065-1 in double. Identity curves add no pass, tap or timing. Oracle-free.
// The scene relative difference is taken against the pixel's largest |value|: the float32 ACES -> ProPhoto product
// rounds to the pixel's scale, not to each channel's.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/curves.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 64, kH = 48;

std::vector<float> scene_aces(const Baked& baked) {
    const Mat3 to_aces = inverse(baked.aces_to_prophoto);
    std::vector<float> v(size_t(kW) * kH * 3);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            Vec3 pp;
            if (y < 16) {   // grey steps, -6 .. +6 stops about 0.184
                const double g = 0.184 * std::exp2(-6.0 + 12.0 * x / (kW - 1));
                pp = {g, g, g};
            } else {   // primary bands, -5 .. +4 stops
                const double l = 0.184 * std::exp2(-5.0 + 9.0 * x / (kW - 1));
                const int band = std::min((y - 16) / 11, 2);
                pp = {0.03 * l, 0.03 * l, 0.03 * l};
                pp[size_t(band)] = l;
            }
            if (y == 0 && x == 0) pp = {0, 0, 0};
            if (y == 0 && x == 1) pp = {-0.02, -0.01, -0.005};
            const Vec3 a = to_aces * pp;
            for (int c = 0; c < 3; ++c) v[(size_t(y) * kW + x) * 3 + c] = float(a[size_t(c)]);
        }
    return v;
}

// An S curve per row, each row its own (row k: (0.25, 0.18 + 0.02 k), (0.75, 0.82 - 0.02 k)), so a shader that reads
// the wrong row fails.
CurveSet s_curve() {
    CurveSet s;
    for (const CurveChannel c : kCurveChannels) {
        const double k = double(c);
        s[c].points = {{0, 0}, {0.25, 0.18 + 0.02 * k}, {0.75, 0.82 - 0.02 * k}, {1, 1}};
    }
    return s;
}

bool has_timing(const Pipeline::Result& r, const char* name) {
    return std::any_of(r.timings_ms.begin(), r.timings_ms.end(), [&](const auto& t) { return t.first == name; });
}

// max over pixels of max_c |a - b| / max_c |b| (0 where both are 0)
double max_rel_pixel(const std::vector<float>& a, const std::vector<double>& b) {
    double m = 0;
    for (size_t i = 0; i < b.size(); i += 3) {
        const double scale = std::max({std::abs(b[i]), std::abs(b[i + 1]), std::abs(b[i + 2])});
        for (size_t c = 0; c < 3; ++c) {
            const double d = std::abs(double(a[i + c]) - b[i + c]);
            if (d > 0) m = std::max(m, scale > 0 ? d / scale : INFINITY);
        }
    }
    return m;
}

double max_abs(const std::vector<float>& a, const std::vector<float>& b) {
    double m = 0;
    for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::abs(double(a[i]) - double(b[i])));
    return m;
}

// CHECKs that r has the tap; returns whether it has
bool tap_ok(const Pipeline::Result& r, const char* name) {
    const bool ok = r.taps.count(name) != 0;
    if (!ok) std::cerr << "no tap " << name << "\n";
    CHECK(ok);
    return ok;
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> aces = scene_aces(baked);
            const Vec3 y_row{baked.prophoto.rgb_to_xyz.m[1][0], baked.prophoto.rgb_to_xyz.m[1][1],
                             baked.prophoto.rgb_to_xyz.m[1][2]};
            Pipeline p(ctx, baked);
            RenderSettings base;
            base.auto_exposure = false;
            const auto render = [&](const RenderSettings& s, bool taps) {
                p.configure(s);
                return p.render(aces, kW, kH, taps);
            };

            // scene_identity, tone_identity
            {
                const Pipeline::Result r = render(base, true);
                const bool scene_tap = r.taps.count("rgb_scene_curve") != 0, tone_tap = r.taps.count("rgb_pre_tone") != 0;
                std::printf("scene_identity: tap %d timing %d\n", int(scene_tap), int(has_timing(r, "scene_curve")));
                std::printf("tone_identity: tap %d timing %d\n", int(tone_tap), int(has_timing(r, "tone_curve")));
                CHECK(!scene_tap && !has_timing(r, "scene_curve"));
                CHECK(!tone_tap && !has_timing(r, "tone_curve"));
            }

            // scene_gpu_cpu: a different S curve on each of the five rows
            {
                RenderSettings s = base;
                s.scene_curve = s_curve();
                const Pipeline::Result r = render(s, true);
                CHECK(has_timing(r, "scene_curve"));
                if (tap_ok(r, "rgb_scene_curve")) {
                    const std::vector<float> tab = curve_tables(s.scene_curve, kSceneTableSize);
                    const std::vector<float>& pre = r.taps.at("rgb_pre");
                    std::vector<double> ref(pre.size());
                    for (size_t i = 0; i < pre.size(); i += 3) {
                        const Vec3 o = apply_scene_curve({pre[i], pre[i + 1], pre[i + 2]}, tab, y_row);
                        for (size_t c = 0; c < 3; ++c) ref[i + c] = o[c];
                    }
                    const double d = max_rel_pixel(r.taps.at("rgb_scene_curve"), ref);
                    std::printf("scene_gpu_cpu: max relative difference %.3g (limit 2e-6)\n", d);
                    CHECK(d <= 2e-6);
                }
            }

            // scene_plus1: the rgb row +1 stop at exposure_ev 0.5 equals exposure_ev 1.5 (spatial effects off: the negative pixel passes
            // the curve unchanged but is doubled by the exposure, and a blur would carry that to its neighbours;
            // stochastic effects off: a grain draw could flip on a rounding). scene_plus1_boost: the same with boost_ev 2
            // (the gain then sits in the scene pass's matrix: it must still be applied once).
            for (const double boost : {0.0, 2.0}) {
                RenderSettings s = base;
                s.spatial_effects = s.stochastic_effects = false;
                s.boost_ev = boost;
                s.exposure_ev = 0.5;   // not 0: the gain must be applied once, before the curve
                RenderSettings plain = s;
                plain.exposure_ev = 1.5;
                s.scene_curve.rgb.points = {{0, 1.0 / 16}, {15.0 / 16, 1}};
                const Pipeline::Result rc = render(s, true);
                const Pipeline::Result rp = render(plain, true);
                if (tap_ok(rc, "cmy_film") && tap_ok(rp, "cmy_film")) {
                    const double dc = max_abs(rc.taps.at("cmy_film"), rp.taps.at("cmy_film"));
                    const double dr = max_abs(rc.rgb_out, rp.rgb_out);
                    std::printf("%s: max |d| cmy_film %.3g, rgb_out %.3g (limit 1e-5)\n",
                                boost != 0 ? "scene_plus1_boost" : "scene_plus1", dc, dr);
                    CHECK(dc <= 1e-5);
                    CHECK(dr <= 1e-5);
                }
            }

            // scene_red: the red row +1 stop doubles R (where it is > 0), G and B unchanged
            {
                RenderSettings s = base;
                s.scene_curve.red.points = {{0, 1.0 / 16}, {15.0 / 16, 1}};
                const Pipeline::Result r = render(s, true);
                if (tap_ok(r, "rgb_scene_curve")) {
                    const std::vector<float>& pre = r.taps.at("rgb_pre");
                    std::vector<double> ref(pre.begin(), pre.end());
                    for (size_t i = 0; i < ref.size(); i += 3)
                        if (ref[i] > 0) ref[i] *= 2;
                    const double d = max_rel_pixel(r.taps.at("rgb_scene_curve"), ref);
                    std::printf("scene_red: max relative difference %.3g (limit 2e-6)\n", d);
                    CHECK(d <= 2e-6);
                }
            }

            // render_gpu (stage cache on) equals render's rgb_out with taps (cache off, tap copies between the passes)
            // bit for bit: scene_boost, both_render_gpu
            const auto same_bits = [&](const char* what, const RenderSettings& s) {
                const Pipeline::Result r = render(s, true);
                p.set_input(aces, kW, kH);
                p.render_gpu();
                std::vector<float> out(aces.size());
                p.read_output(out);
                const bool same = std::memcmp(out.data(), r.rgb_out.data(), out.size() * sizeof(float)) == 0;
                std::printf("%s: render_gpu == render bit for bit: %s\n", what, same ? "yes" : "no");
                CHECK(same);
            };
            {
                RenderSettings s = base;
                s.boost_ev = 2;
                s.scene_curve = s_curve();
                same_bits("scene_boost", s);
            }

            // tone_gpu_cpu: a different S tone curve on each of the five rows
            {
                RenderSettings s = base;
                s.tone_curve = s_curve();
                const Pipeline::Result r = render(s, true);
                CHECK(has_timing(r, "tone_curve"));
                if (tap_ok(r, "rgb_pre_tone")) {
                    const std::vector<float> tab = curve_tables(s.tone_curve, kToneTableSize);
                    const std::vector<float>& pre = r.taps.at("rgb_pre_tone");
                    std::vector<float> ref(pre.size());
                    for (size_t i = 0; i < pre.size(); i += 3) {
                        const Vec3 o = apply_tone_curve({pre[i], pre[i + 1], pre[i + 2]}, tab);
                        for (size_t c = 0; c < 3; ++c) ref[i + c] = float(o[c]);
                    }
                    const double d = max_abs(r.rgb_out, ref);
                    std::printf("tone_gpu_cpu: max |d| %.3g (limit 2e-6)\n", d);
                    CHECK(d <= 2e-6);
                }
            }

            {
                RenderSettings s = base;
                s.scene_curve = s.tone_curve = s_curve();
                same_bits("both_render_gpu", s);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
