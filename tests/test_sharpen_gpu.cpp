// sharpen_gpu (plan 19 task 2, P19-R3..R9): the scene stage's sharpening (1b: after the noise reduction, before W and the gain) on
// the GPU against engine/scene_adjust's apply_sharpen_cpu (double). The picture is a synthetic ACES2065-1 made here (picture()):
// a grey ladder of 16 cells 0.002..8 (rows 0..79 of 341), colour bands (hue along x, light 0.01..2.56 along y, AP1 saturation
// 0.9; rows 80..239), a grey vertical edge 0.05 | 0.5 at x = w / 2 (rows 240..289), a colour edge (0.4, 0.1, 0.05) |
// (0.05, 0.1, 0.4) (rows 290..340) and a few pixels at -0.02 (last row). The as-shot light is kAsShot (near D55). Its place
// (before W, after the noise reduction, before the gain), the caches K0, KT, K1 and K2 keyed on it, the drag's lite frames, the
// preview's sigma / k, film None, the grain, negative values, tiny pictures and the GPU memory it adds. Oracle-free.
// The tap relative difference is taken against the pixel's largest |value| (as scene_adjust_gpu).
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings.hpp"
#include "engine/white_balance.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 512, kH = 341;
constexpr int kCells = 16;
constexpr Vec2 kAsShot{0.3324, 0.3474};   // near D55
// Limits (P19-R9, ruling T2-R1: 4x the first run's largest, 2026-12-09, debug build, this PC's GPU).
// The GPU's rgb_scene (float32: the square-root luma, blur_fir.comp, the tanh limit and the edge mask in CALIBRATE) against
// apply_sharpen_cpu (double), per pixel, expected about 1e-5:
// - kSharpLitLimit, every pixel the sharpening leaves at >= 1 % of its input: measured 6.84e-6 (sharp_gpu_cpu {150, 2.5, 80, 0};
//   4.92e-7 {60, 1, 25, 30}, 7.16e-7 sharp_before_wb, 1.73e-6 sharp_nr_order, 9.15e-7 sharp_preview's full picture): float rounding.
// - kSharpLimit, every pixel: measured 7.29e-5 (sharp_gpu_cpu {150, 2.5, 80, 0} at x 381, y 83: a dark colour band pixel
//   (0.011, 0.0047, 0.020) three rows under the ladder's 0.87 cell, undershot to 3.7e-7: Y' = Y - 1.5 h' cancels to ~6e-3 Y, so
//   the float rounding of Y and B (~2e-8) becomes ~3.6e-5 of Y' and twice that after the square; absolute 4.8e-11). Not the passes:
//   the same setting's other pixels are within kSharpLitLimit.
constexpr double kSharpLitLimit = 2.8e-5;
constexpr double kSharpLimit = 2.9e-4;
// sharp_iir (Radius 3.0: the GPU's IIR blur against apply_sharpen_cpu's exact Gaussian, 4x the first run's, 2026-12-09, debug build):
// - kSharpIirLimit, the grey edge band's max rel: measured 0.1303. Cause: the IIR's blur error (about 1e-2 of B, the IIR is not the
//   exact Gaussian) next to the 0.05 | 0.5 edge, where Amount 150 undershoots the dark side to a small Y' = Y - 1.5 h': the
//   cancellation turns the blur error into a large relative error of the few pixels there (Radius 2.5, the FIR, has 7.29e-5).
// - kSharpIirOvershootLimit, |GPU / CPU - 1| of the bright side's overshoot (0.086656 / 0.086653): measured 3.75e-5.
constexpr double kSharpIirLimit = 0.53, kSharpIirOvershootLimit = 1.5e-4;
// sharp_preview: the k = 2 preview's film None output (display values) against the sharpening-off render of the CPU-sharpened
// preview input: measured 4.04e-6 (float rounding through neutral.comp's encode).
constexpr double kSharpPreviewLimit = 1.7e-5;

double cell_grey(int cell) { return 0.002 * std::pow(4000.0, cell / double(kCells - 1)); }   // 0.002 .. 8

// the picture's rows: [0, ladder) the grey ladder, [ladder, bands) the colour bands, [bands, grey_edge) the grey edge, the rest the
// colour edge (scaled from 80, 240, 290 of 341)
struct Rows {
    int ladder, bands, grey_edge;
};
Rows rows_of(int h) { return {h * 80 / 341, h * 240 / 341, h * 290 / 341}; }

std::vector<float> picture(const Baked& b, int w, int h) {
    const Mat3 ap1_to_ap0 = inverse(b.aces.rgb_to_xyz) * rgb_to_xyz(kAp1Red, kAp1Green, kAp1Blue, b.aces.whitepoint);
    const Rows r = rows_of(h);
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            Vec3 a;
            if (y < r.ladder) {
                const double g = cell_grey(x * kCells / w);
                a = {g, g, g};
            } else if (y < r.bands) {
                const double hue = 2 * std::numbers::pi * x / w,
                             l = 0.01 * std::exp2(8.0 * (y - r.ladder) / std::max(r.bands - r.ladder - 1, 1));
                Vec3 ap1;
                for (int c = 0; c < 3; ++c) ap1[size_t(c)] = l * (1 + 0.9 * std::cos(hue - 2 * std::numbers::pi * c / 3));
                a = ap1_to_ap0 * ap1;
            } else if (y < r.grey_edge) {
                const double g = x < w / 2 ? 0.05 : 0.5;
                a = {g, g, g};
            } else {
                a = x < w / 2 ? Vec3{0.4, 0.1, 0.05} : Vec3{0.05, 0.1, 0.4};
            }
            if (y == h - 1 && x < 8) a = x < 4 ? Vec3{-0.02, -0.02, -0.02} : Vec3{-0.02, 0.1, 0.05};
            for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(a[size_t(c)]);
        }
    return v;
}

std::vector<float> cpu_sharp(std::vector<float> v, int w, int h, const Sharpen& s, double k = 1) {
    apply_sharpen_cpu(v, w, h, s, k);
    return v;
}

bool has_timing(const Pipeline::Result& r, const char* name) {
    return std::any_of(r.timings_ms.begin(), r.timings_ms.end(), [&](const auto& t) { return t.first == name; });
}

bool has_scope(const std::vector<gpu::ProfileRecord>& recs, const char* prefix) {
    return std::any_of(recs.begin(), recs.end(), [&](const gpu::ProfileRecord& r) { return r.label.starts_with(prefix); });
}

bool finite(const std::vector<float>& v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// the per-pixel CPU reference: f(x) of each input pixel (double)
std::vector<double> per_pixel(const std::vector<float>& in, const std::function<Vec3(Vec3)>& f) {
    std::vector<double> out(in.size());
    for (size_t i = 0; i < in.size(); i += 3) {
        const Vec3 r = f(Vec3{in[i], in[i + 1], in[i + 2]});
        for (size_t c = 0; c < 3; ++c) out[i + c] = r[c];
    }
    return out;
}

// max over the pixels `keep` takes (keep(pixel index)) of max_c |a - b| / max_c |b| (0 where both are 0)
template <class B>
double max_rel_pixel(const std::vector<float>& a, const std::vector<B>& b, const std::function<bool(size_t)>& keep = {}) {
    double m = 0;
    for (size_t i = 0; i < b.size(); i += 3) {
        if (keep && !keep(i / 3)) continue;
        const double scale = std::max({std::abs(double(b[i])), std::abs(double(b[i + 1])), std::abs(double(b[i + 2]))});
        for (size_t c = 0; c < 3; ++c) {
            const double d = std::abs(double(a[i + c]) - double(b[i + c]));
            if (d > 0) m = std::max(m, scale > 0 ? d / scale : INFINITY);
        }
    }
    return m;
}

const std::vector<float>* tap(const Pipeline::Result& r, const char* name) {
    const auto it = r.taps.find(name);
    if (it == r.taps.end()) {
        std::cerr << "no tap " << name << "\n";
        CHECK(false);
        return nullptr;
    }
    return &it->second;
}

// the grey edge's bright-side overshoot in v (w x h): (max - flat) / flat over rows [bands + 10, grey_edge - 10) and x >= w / 2,
// flat = channel 0 at (w - 20, the middle row)
double overshoot(const std::vector<float>& v, int w, int h) {
    const Rows r = rows_of(h);
    const int mid = (r.bands + r.grey_edge) / 2;
    const double flat = v[(size_t(mid) * w + size_t(w - 20)) * 3];
    double mx = 0;
    for (int y = r.bands + 10; y < r.grey_edge - 10; ++y)
        for (int x = w / 2; x < w; ++x) mx = std::max(mx, double(v[(size_t(y) * w + x) * 3]));
    return (mx - flat) / flat;
}

std::vector<float> device_floats(gpu::Context& ctx, const gpu::Buffer& b, size_t n) {
    gpu::Buffer host(ctx, n * sizeof(float));
    gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(b), host, n * sizeof(float));
    const auto* p = static_cast<const float*>(host.data());
    return {p, p + n};
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> aces = picture(baked, kW, kH);
            const Rows rows = rows_of(kH);
            Pipeline p(ctx, baked);
            RenderSettings film;
            film.auto_exposure = false;
            RenderSettings none = film;
            none.film = "";
            const auto render_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h, bool taps = true) {
                p.configure(s);
                return p.render(in, w, h, taps, 0, nullptr, kAsShot);
            };
            const auto render = [&](const RenderSettings& s, bool taps) { return render_n(s, aces, kW, kH, taps); };
            const auto tap_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h) {   // zeros when missing
                const Pipeline::Result r = render_n(s, in, w, h);
                const auto* t = tap(r, "rgb_scene");
                return t ? *t : std::vector<float>(in.size());
            };
            const auto tap_of = [&](const RenderSettings& s) { return tap_n(s, aces, kW, kH); };
            const auto fresh_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h) {   // a fresh Pipeline's rgb_out
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(in, w, h, kAsShot);
                q.render_gpu();
                std::vector<float> out(in.size());
                q.read_output(out);
                return out;
            };
            const auto fresh = [&](const RenderSettings& s) { return fresh_n(s, aces, kW, kH); };
            const auto with = [](RenderSettings s, const Sharpen& sh) {
                s.sharpen = sh;
                return s;
            };
            // pixel j next to the colour edge (rows [grey_edge, kH - 1), |x - 255.5| < 4)
            const auto near_colour_edge = [&](size_t j) {
                const int x = int(j % kW), y = int(j / kW);
                return y >= rows.grey_edge && y < kH - 1 && std::abs(x - 255.5) < 4;
            };

            // sharp_gpu_cpu: two settings, WB off, scene identity, film None: rgb_scene against apply_sharpen_cpu (k = 1)
            for (const Sharpen& sh : {Sharpen{60, 1.0, 25, 30}, Sharpen{150, 2.5, 80, 0}}) {
                const Pipeline::Result r = render(with(none, sh), true);
                const auto* t = tap(r, "rgb_scene");
                CHECK(t != nullptr && has_timing(r, "scene_sharpen") && has_timing(r, "scene_adjust"));
                if (t) {
                    const std::vector<float> ref = cpu_sharp(aces, kW, kH, sh);
                    const double d = max_rel_pixel(*t, ref), moved = max_rel_pixel(*t, aces);
                    const double lit = max_rel_pixel(*t, ref, [&](size_t q) {   // not darkened below 1 % of the input
                        return std::max({ref[3 * q], ref[3 * q + 1], ref[3 * q + 2]}) >=
                               0.01f * std::max({aces[3 * q], aces[3 * q + 1], aces[3 * q + 2]});
                    });
                    std::printf("sharp_gpu_cpu: {%g, %g, %g, %g} max rel %.3g (limit %.2g), not darkened below 1 %% %.3g (limit %.2g), "
                                "moved from the input by %.3g\n",
                                sh.amount, sh.radius, sh.detail, sh.masking, d, kSharpLimit, lit, kSharpLitLimit, moved);
                    CHECK(d <= kSharpLimit && lit <= kSharpLitLimit && moved > 100 * kSharpLimit);
                }
            }

            // identity_bits: an idle {0, 1.2, 10, 70} and an idle {0, 2.5, 80, 40} (non-default fields at Amount 0) render as the
            // default photo that never touched sharpen: same bits, no
            // "scene_sharpen" or "scene_adjust" timing, no rgb_scene tap. Portra / Endura and film None, wb_custom off and on (4000 K)
            for (const RenderSettings& base : {film, none})
                for (const bool wb : {false, true}) {
                    RenderSettings s0 = base;
                    s0.wb_custom = wb;
                    s0.wb_temperature_k = 4000;
                    const RenderSettings s1 = with(s0, Sharpen{0, 1.2, 10, 70}), s2 = with(s0, Sharpen{0, 2.5, 80, 40});
                    const std::vector<float> o0 = fresh(s0);
                    bool same = same_bits(fresh(s1), o0) && same_bits(fresh(s2), o0);
                    for (const RenderSettings& s : {s1, s2}) {
                        const Pipeline::Result r = render(s, true);
                        CHECK(!has_timing(r, "scene_sharpen") && !has_timing(r, "scene_adjust") && r.taps.count("rgb_scene") == 0);
                        same = same && same_bits(r.rgb_out, o0);
                    }
                    std::printf("identity_bits: film %s wb %d same %d\n", base.film.empty() ? "none" : "portra", int(wb), int(same));
                    CHECK(same);
                }

            // sharp_iir (final review M5): Radius 3.0 is the GPU's IIR blur, the CPU reference's exact Gaussian. Film None, scene
            // identity, WB off, k = 1, {150, 3, 25, 0}. Compared on the grey edge band (rows [bands, grey_edge): 0.05 | 0.5, smooth
            // apart from the edge) and by the bright side's overshoot; the whole picture is not compared: there the IIR's blur
            // error (about 1e-2 of B) is amplified by the dark cancellation pixels (a few go from ~1e-5 to 0). Limits: 4x the
            // first run's (ruling T2-R1), see kSharpIirLimit.
            {
                const Sharpen sh{150, 3.0, 25, 0};
                const Pipeline::Result r = render(with(none, sh), true);
                const auto* t = tap(r, "rgb_scene");
                if (t) {
                    const std::vector<float> ref = cpu_sharp(aces, kW, kH, sh);
                    const auto band = [&](size_t q) { return int(q / kW) >= rows.bands && int(q / kW) < rows.grey_edge; };
                    const double d = max_rel_pixel(*t, ref, band), moved = max_rel_pixel(*t, aces, band);
                    const double og = overshoot(*t, kW, kH), oc = overshoot(ref, kW, kH);
                    std::printf("sharp_iir: {150, 3, 25, 0} grey edge band max rel %.4g (limit %.2g), overshoot GPU %.5g CPU %.5g (|ratio - 1| %.3g, "
                                "limit %.2g), moved from the input by %.3g\n",
                                d, kSharpIirLimit, og, oc, std::abs(og / oc - 1), kSharpIirOvershootLimit, moved);
                    CHECK(d <= kSharpIirLimit && std::abs(og / oc - 1) <= kSharpIirOvershootLimit && moved > 0.1);
                }
            }

            // sharp_before_wb: wb_custom 4000 K + Red Hue +40 + {120, 1.5, 10, 50}: rgb_scene = Cal(C . W, sharpen(x)), and differs
            // from sharpen(Cal(C . W, x)) by more than 1e-3 next to the colour edge
            {
                SceneAdjust wc;
                wc.red_hue = 40;
                RenderSettings s = with(none, Sharpen{120, 1.5, 10, 50});
                s.wb_custom = true, s.wb_temperature_k = 4000, s.wb_tint = 10, s.scene = wc;
                const Mat3 cw = calibration_matrix(wc, baked) * wb_matrix(baked, kAsShot, cct_duv_to_xy(4000, 10 / kTintScale));
                const std::vector<float> t = tap_of(s);
                const auto cal = [&](Vec3 x) { return apply_calibration(wc, cw, baked, x); };
                const double d = max_rel_pixel(t, per_pixel(cpu_sharp(aces, kW, kH, s.sharpen), cal));
                const std::vector<double> c = per_pixel(aces, cal);
                const double o = max_rel_pixel(t, cpu_sharp(std::vector<float>(c.begin(), c.end()), kW, kH, s.sharpen), near_colour_edge);
                std::printf("sharp_before_wb: vs Cal(sharpen(x)) %.3g (limit %.2g), vs sharpen(Cal(x)) next to the colour edge %.3g (> 1e-3)\n",
                            d, kSharpLitLimit, o);
                CHECK(d <= kSharpLitLimit && o > 1e-3);
            }

            // sharp_nr_order: the noise reduction's rgb_scene N; with the sharpening too, rgb_scene = sharpen(N) (after the noise
            // reduction), not sharpen(x)
            {
                RenderSettings s = none;
                s.scene.nr_luminance = 40, s.scene.nr_color = 40;
                const std::vector<float> n = tap_of(s);
                const Sharpen sh{100, 1.0, 50, 0};
                const std::vector<float> t = tap_of(with(s, sh));
                const double d = max_rel_pixel(t, cpu_sharp(n, kW, kH, sh)), o = max_rel_pixel(t, cpu_sharp(aces, kW, kH, sh));
                std::printf("sharp_nr_order: vs sharpen(N) %.3g (limit %.2g), vs sharpen(x) %.3g\n", d, kSharpLitLimit, o);
                CHECK(d <= kSharpLitLimit && o > 10 * kSharpLitLimit);
            }

            // sharp_before_gain: rgb_scene (gain 1) is the same bits at exposure_ev 0 and +2, film and film None
            for (const RenderSettings& base : {film, none}) {
                RenderSettings s = with(base, Sharpen{80, 1.0, 25, 20});
                const std::vector<float> t0 = tap_of(s);
                s.exposure_ev = 2;
                const bool same = same_bits(tap_of(s), t0);
                std::printf("sharp_before_gain: film %s same %d\n", base.film.empty() ? "none" : "portra", int(same));
                CHECK(same);
            }

            // the scopes the next render_gpu of q records
            const auto scopes_of = [&](Pipeline& q, const RenderSettings& s) {
                q.configure(s);
                ctx.set_profiling(true);
                ctx.take_profile();
                q.render_gpu();
                auto recs = ctx.take_profile();
                ctx.set_profiling(false);
                return recs;
            };
            const auto out_of = [&](Pipeline& q) {
                std::vector<float> out(aces.size());
                q.read_output(out);
                return out;
            };

            // k1_exposure_sharp: after a sharpened render, an exposure change renders from K1: no expose, scene_sharpen or
            // scene_adjust scope; bit for bit a fresh Pipeline's render
            {
                RenderSettings s = with(film, Sharpen{60, 1.0, 25, 30});
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                const bool first = has_scope(scopes_of(q, s), "scene_sharpen/");
                s.exposure_ev = 1.25;
                const auto recs = scopes_of(q, s);
                const bool expose = has_scope(recs, "expose/"), sharp = has_scope(recs, "scene_sharpen/"),
                           stage = has_scope(recs, "scene_adjust/"), same = same_bits(out_of(q), fresh(s));
                std::printf("k1_exposure_sharp: first scene_sharpen %d; exposure: expose %d scene_sharpen %d scene_adjust %d same %d\n",
                            int(first), int(expose), int(sharp), int(stage), int(same));
                CHECK(first && !expose && !sharp && !stage && same);
            }

            // k0_sharp: noise reduction + sharpening, then Amount alone: K0 serves (no scene_nr), the sharpening runs; same bits
            {
                RenderSettings s = with(film, Sharpen{60, 1.0, 25, 30});
                s.scene.nr_luminance = 40, s.scene.nr_color = 40;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                const bool first = has_scope(scopes_of(q, s), "scene_nr/");
                s.sharpen.amount = 100;
                const auto recs = scopes_of(q, s);
                const bool nr = has_scope(recs, "scene_nr/"), sharp = has_scope(recs, "scene_sharpen/"), same = same_bits(out_of(q), fresh(s));
                std::printf("k0_sharp: first scene_nr %d; Amount: scene_nr %d scene_sharpen %d same %d\n", int(first), int(nr), int(sharp),
                            int(same));
                CHECK(first && !nr && sharp && same);
            }

            // kt_sharp: Dehaze 30 + sharpening: Amount alone misses KT (T is computed from the sharpened X: scene_haze), Dehaze
            // alone hits it (no scene_haze); both the same bits as a fresh Pipeline
            {
                RenderSettings s = with(film, Sharpen{60, 1.0, 25, 30});
                s.scene.dehaze = 30;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                scopes_of(q, s);
                s.sharpen.amount = 100;
                const bool amount = has_scope(scopes_of(q, s), "scene_haze/"), same_a = same_bits(out_of(q), fresh(s));
                s.scene.dehaze = 50;
                const bool dehaze = has_scope(scopes_of(q, s), "scene_haze/"), same_d = same_bits(out_of(q), fresh(s));
                std::printf("kt_sharp: Amount scene_haze %d same %d; Dehaze scene_haze %d same %d\n", int(amount), int(same_a), int(dehaze),
                            int(same_d));
                CHECK(amount && same_a && !dehaze && same_d);
            }

            // sharp_idle_fields: at Amount 0, Radius alone renders from K2: no develop or scene stage scope
            {
                RenderSettings s = with(film, Sharpen{0, 1.0, 25, 0});
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                scopes_of(q, s);
                s.sharpen.radius = 2.5;
                const auto recs = scopes_of(q, s);
                const bool develop = has_scope(recs, "develop/"), stage = has_scope(recs, "scene_adjust/") || has_scope(recs, "scene_sharpen/");
                std::printf("sharp_idle_fields: Radius at Amount 0: develop %d scene stage %d\n", int(develop), int(stage));
                CHECK(!develop && !stage);
            }

            // k2_peek_sharp (final review M1): the `\` peek is a film None render with the same sharpening; it leaves K2 alone. A
            // film render that differs only after K2 (print exposure) then renders from K2: no expose, develop or scene scope; same
            // bits as a fresh Pipeline
            {
                RenderSettings s = with(film, Sharpen{60, 1.0, 25, 30});
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                scopes_of(q, s);
                const bool peek = has_scope(scopes_of(q, with(none, s.sharpen)), "scene_sharpen/");
                s.print_exposure = 1.1;
                const auto recs = scopes_of(q, s);
                const bool stages = has_scope(recs, "expose/") || has_scope(recs, "develop/") || has_scope(recs, "scene_adjust/") ||
                                    has_scope(recs, "scene_sharpen/"),
                           same = same_bits(out_of(q), fresh(s));
                std::printf("k2_peek_sharp: the peek sharpens %d; then print exposure: film or scene scope %d same %d\n", int(peek), int(stages),
                            int(same));
                CHECK(peek && !stages && same);
            }

            // sharp_lite_exact (Review Focus 4): S = noise reduction + Dehaze + sharpening; three lite renders (Amount 40, 120, then
            // S's 80), lite off, S: bit for bit a fresh Pipeline's S. render(keep_taps) ignores lite: the same rgb_scene and rgb_out
            {
                RenderSettings s = with(film, Sharpen{80, 1.2, 40, 20});
                s.scene.nr_luminance = 40, s.scene.nr_color = 40, s.scene.dehaze = 30;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                q.set_drag_lite(true);
                for (const double a : {40.0, 120.0, 80.0}) {
                    RenderSettings t = s;
                    t.sharpen.amount = a;
                    q.configure(t);
                    q.render_gpu();
                }
                const std::vector<float> lite = out_of(q), exact = fresh(s);
                q.set_drag_lite(false);
                q.configure(s);
                q.render_gpu();
                const bool same = same_bits(out_of(q), exact), lite_differs = !same_bits(lite, exact);
                q.set_drag_lite(true);
                const Pipeline::Result r1 = q.render(aces, kW, kH, true, 0, nullptr, kAsShot);
                q.set_drag_lite(false);
                const Pipeline::Result r0 = q.render(aces, kW, kH, true, 0, nullptr, kAsShot);
                const bool taps_same = same_bits(r1.taps.at("rgb_scene"), r0.taps.at("rgb_scene")) && same_bits(r1.rgb_out, r0.rgb_out);
                std::printf("sharp_lite_exact: exact after lite same %d (the lite frame differed %d), render(keep_taps) lite on = off %d\n",
                            int(same), int(lite_differs), int(taps_same));
                CHECK(same && !lite_differs && taps_same);   // owner 2026-12-29: a drag frame is the exact picture
            }

            // sharp_preview (Review Focus 5): a 2048 x 1365 picture's rgb_scene against the CPU reference (k = 1), and its
            // set_input_downscaled(.., 1024) preview (k = 2): its film None output against the sharpening-off render of the CPU
            // reference (k = 2) of the preview's input; the grey edge's overshoot grows from Amount 40 to 150 in both
            {
                constexpr int bw = 2048, bh = 1365;
                const std::vector<float> big = picture(baked, bw, bh);
                const Sharpen sh{60, 1.5, 25, 30};
                const RenderSettings s = with(none, sh);
                const double d_full = max_rel_pixel(tap_n(s, big, bw, bh), cpu_sharp(big, bw, bh, sh));
                Pipeline full(ctx, baked), pv(ctx, baked);
                full.configure(s);
                full.set_input(big, bw, bh, kAsShot);
                pv.configure(s);
                pv.set_input_downscaled(full, 1024);
                const int w2 = pv.width(), h2 = pv.height();
                const std::vector<float> small = device_floats(ctx, pv.input(), size_t(w2) * size_t(h2) * 3);
                const auto pv_out = [&](const RenderSettings& t) {
                    pv.configure(t);
                    pv.render_gpu();
                    std::vector<float> out(small.size());
                    pv.read_output(out);
                    return out;
                };
                const std::vector<float> out = pv_out(s);
                const double d_pv = max_rel_pixel(out, fresh_n(none, cpu_sharp(small, w2, h2, sh, 2), w2, h2)),
                             o_pv = max_rel_pixel(out, fresh_n(none, cpu_sharp(small, w2, h2, sh, 1), w2, h2));
                const double f40 = overshoot(tap_n(with(none, Sharpen{40, 1.5, 25, 30}), big, bw, bh), bw, bh),
                             f150 = overshoot(tap_n(with(none, Sharpen{150, 1.5, 25, 30}), big, bw, bh), bw, bh),
                             p40 = overshoot(pv_out(with(none, Sharpen{40, 1.5, 25, 30})), w2, h2),
                             p150 = overshoot(pv_out(with(none, Sharpen{150, 1.5, 25, 30})), w2, h2);
                std::printf("sharp_preview: %dx%d k 2; full rgb_scene %.3g (limit %.2g); preview output vs k = 2 ref %.3g (limit %.2g), vs k = 1 "
                            "ref %.3g; overshoot Amount 40 -> 150: full %.4g -> %.4g, preview %.4g -> %.4g\n",
                            w2, h2, d_full, kSharpLitLimit, d_pv, kSharpPreviewLimit, o_pv, f40, f150, p40, p150);
                CHECK(d_full <= kSharpLitLimit && d_pv <= kSharpPreviewLimit && o_pv > 4 * kSharpPreviewLimit);
                CHECK(0 < f40 && f40 < f150 && 0 < p40 && p40 < p150);
            }

            // sharp_film_none (Review Focus 6): Amount 100 changes the film None picture; the ladder's flat cells' middles stay
            // within 1e-5 (relative)
            {
                const std::vector<float> on = fresh(with(none, Sharpen{100, 1.0, 25, 0})), off = fresh(none);
                double d = 0;
                for (size_t i = 0; i < on.size(); ++i) d = std::max(d, std::abs(double(on[i]) - off[i]));
                const int cw = kW / kCells;
                const double flat = max_rel_pixel(on, off, [&](size_t j) {
                    const int x = int(j % kW), y = int(j / kW);
                    return y >= 20 && y < rows.ladder - 20 && x % cw >= 10 && x % cw < cw - 10;
                });
                std::printf("sharp_film_none: max change %.3g; the ladder cells' middles %.3g (limit 1e-5)\n", d, flat);
                CHECK(d > 1e-3 && flat <= 1e-5);
            }

            // sharp_grain: Portra / Endura, grain on (seed 0): Amount 150 on a noise-free flat 0.18 leaves the output within 1e-3 of
            // the sharpening-off output (the grain is after the sharpening: not sharpened)
            {
                const std::vector<float> flat(aces.size(), 0.18f);
                const std::vector<float> on = fresh_n(with(film, Sharpen{150, 1.0, 25, 0}), flat, kW, kH), off = fresh_n(film, flat, kW, kH);
                double d = 0, g = 0;
                for (size_t i = 0; i < on.size(); ++i) d = std::max(d, std::abs(double(on[i]) - off[i]));
                for (size_t i = 3; i < off.size(); ++i) g = std::max(g, std::abs(double(off[i]) - off[i - 3]));
                std::printf("sharp_grain: flat 0.18 Amount 150 vs off max %.3g (limit 1e-3); the grain's own pixel steps up to %.3g\n", d, g);
                CHECK(d <= 1e-3 && g > 1e-3);
            }

            // sharp_negatives (Review Focus 1): a 64 x 64 block and single pixels at -0.02 (grey, and one colour) with Amount 150,
            // Detail 100: no NaN or Inf in rgb_scene or rgb_out (film None and Portra); the block's inside stays its bits in rgb_scene
            {
                std::vector<float> in = aces;
                const auto put = [&](int x, int y, Vec3 v) {
                    for (int c = 0; c < 3; ++c) in[(size_t(y) * kW + x) * 3 + size_t(c)] = float(v[size_t(c)]);
                };
                for (int y = 100; y < 164; ++y)
                    for (int x = 64; x < 128; ++x) put(x, y, {-0.02, -0.02, -0.02});
                for (int i = 0; i < 16; ++i) put(300 + 7 * i, 250 + 5 * i, i % 2 ? Vec3{-0.02, -0.02, -0.02} : Vec3{-0.02, 0.1, 0.05});
                bool ok = true, block = true;
                for (const RenderSettings& base : {none, film}) {
                    const RenderSettings s = with(base, Sharpen{150, 1.0, 100, 0});
                    const std::vector<float> t = tap_n(s, in, kW, kH);
                    ok = ok && finite(t) && finite(fresh_n(s, in, kW, kH));
                    for (int y = 110; y < 154; ++y)
                        for (int x = 74; x < 118; ++x)
                            block = block && std::memcmp(&t[(size_t(y) * kW + x) * 3], &in[(size_t(y) * kW + x) * 3], 12) == 0;
                }
                std::printf("sharp_negatives: finite %d, the block's inside its bits %d\n", int(ok), int(block));
                CHECK(ok && block);
            }

            // sharp_tiny (Review Focus 2): 1x1, 2x3, 7x5, 3x64 with the sharpening (Radius 3, Masking 100), alone and with the noise
            // reduction and Dehaze: finite, film None and Portra
            {
                bool ok = true;
                for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{7, 5}, std::pair{3, 64}}) {
                    std::vector<float> in(size_t(w) * size_t(h) * 3);
                    for (size_t i = 0; i < in.size(); ++i) in[i] = float(0.02 + 0.3 * ((i * 7919) % 13) / 13.0);
                    for (const RenderSettings& base : {none, film})
                        for (const bool all : {false, true}) {
                            RenderSettings s = with(base, Sharpen{150, 3.0, 100, 100});
                            if (all) s.scene.nr_luminance = 60, s.scene.nr_color = 60, s.scene.dehaze = 50;
                            const bool f = finite(fresh_n(s, in, w, h)) && finite(tap_n(s, in, w, h));
                            if (!f) std::printf("sharp_tiny: %dx%d film %s all %d not finite\n", w, h, base.film.empty() ? "none" : "portra", int(all));
                            ok = ok && f;
                        }
                }
                // the GPU's rgb_scene against apply_sharpen_cpu (k = 1) at each size; Radius 2.5 so the GPU blur is the FIR
                // (Radius 3 is the IIR, which the exact CPU Gaussian does not match); film None, scene identity
                double worst = 0, moved = 0;
                for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{7, 5}, std::pair{3, 64}}) {
                    std::vector<float> in(size_t(w) * size_t(h) * 3);
                    for (size_t i = 0; i < in.size(); ++i) in[i] = float(0.02 + 0.3 * ((i * 7919) % 13) / 13.0);
                    const Sharpen sh{150, 2.5, 100, 0};
                    const std::vector<float> g = tap_n(with(none, sh), in, w, h);
                    worst = std::max(worst, max_rel_pixel(g, cpu_sharp(in, w, h, sh)));
                    if (w * h > 1) moved = std::max(moved, max_rel_pixel(g, in));
                }
                std::printf("sharp_tiny: all finite %d, GPU vs apply_sharpen_cpu max rel %.3g (limit %.2g), moved from the input by %.3g\n", int(ok), worst, kSharpLimit, moved);
                CHECK(ok && worst <= kSharpLimit && moved > 100 * kSharpLimit);
            }

            // memory (G1..G3, P19-R6) at 1024 x 683: from the default render's device_peak, the film path with the sharpening adds 0
            // (s1, s2 are the work buffer and K1; Blur's intermediate is already there for the halation); film None adds at most
            // Blur's intermediate W x H x 12; after an Amount 0 render device_bytes is back at the default's
            {
                constexpr int mw = 1024, mh = 683;
                constexpr uint64_t blur = uint64_t(mw) * mh * 12;
                const std::vector<float> in = picture(baked, mw, mh);
                const Sharpen sh{60, 1.0, 25, 30};
                const auto peak_of = [&](Pipeline& q, const RenderSettings& t) {
                    q.configure(t);
                    ctx.reset_peaks();
                    q.render_gpu();
                    return ctx.counters().device_peak;
                };
                Pipeline q(ctx, baked);
                q.configure(film);
                q.set_input(in, mw, mh, kAsShot);
                q.render_gpu();   // the default render's buffers
                const uint64_t base = peak_of(q, film), base_bytes = ctx.counters().device_bytes;
                const int64_t g1 = int64_t(peak_of(q, with(film, sh)) - base);
                peak_of(q, with(film, Sharpen{0, 1.0, 25, 30}));
                const int64_t back = int64_t(ctx.counters().device_bytes) - int64_t(base_bytes);
                Pipeline n(ctx, baked);
                n.configure(none);
                n.set_input(in, mw, mh, kAsShot);
                n.render_gpu();
                const uint64_t base_none = peak_of(n, none), base_none_bytes = ctx.counters().device_bytes;
                const int64_t g2 = int64_t(peak_of(n, with(none, sh)) - base_none);
                peak_of(n, with(none, Sharpen{0, 1.0, 25, 30}));
                const int64_t back_none = int64_t(ctx.counters().device_bytes) - int64_t(base_none_bytes);
                std::printf("memory: G1 film + sharpening %lld (0), G2 film None + sharpening %lld (<= %llu), G3 after Amount 0: film %lld, "
                            "film None %lld (0)\n",
                            (long long)g1, (long long)g2, (unsigned long long)blur, (long long)back, (long long)back_none);
                CHECK(g1 == 0 && g2 <= int64_t(blur) && back == 0 && back_none == 0);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
