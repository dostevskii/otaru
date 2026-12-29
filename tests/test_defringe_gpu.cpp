// defringe_gpu (plan 20b task 4, P20b-R11): the scene stage's Defringe (after the noise reduction, before the sharpening, before W and
// the gain) on the GPU against engine/scene_adjust's apply_defringe_cpu (double). The picture is a synthetic ACES2065-1 made here
// (picture()): 16-px stripes, a coloured plate (Oklab C 0.1, the hue going round along x) next to a dark grey plate; the top half a
// strong edge (L 0.8 | 0.01 grey), the bottom half a weak one (L 0.6 | 0.08 grey), and a few pixels at -0.02 (last row). argv[1], when
// given and present: the CC0 Sony ARW, whose middle 1024 x 1024 is compared too. Its place, the amount-0 bits, the preview's radius,
// the caches keyed on it and the GPU memory it adds. The relative difference is taken against the pixel's largest |value|.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 512, kH = 256;
constexpr Vec2 kAsShot{0.3324, 0.3474};   // near D55
// GPU (float32) against apply_defringe_cpu (double), every pixel: the brief's 1e-4.
constexpr double kDefringeLimit = 1e-4;
// place: the sharpening of the GPU's own defringed picture against apply_sharpen_cpu of it: test_sharpen_gpu's kSharpLimit.
constexpr double kSharpLimit = 2.9e-4;
// radius_scaled: the k = 2 preview's film None output against the defringe-off render of the CPU-defringed preview input (R = 1)
constexpr double kPreviewLimit = 1e-4;

Vec3 aces_of(const Mat3& to_lms, double L, double C, double h_deg) {   // Oklab (L, C, h) -> the stage's ACES
    const double h = h_deg * std::numbers::pi / 180;
    const Vec3 lp = inverse(kOklabM2) * Vec3{L, C * std::cos(h), C * std::sin(h)};
    return inverse(to_lms) * Vec3{lp[0] * lp[0] * lp[0], lp[1] * lp[1] * lp[1], lp[2] * lp[2] * lp[2]};
}

std::vector<float> picture(const Mat3& to_lms, int w, int h) {
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool top = y < h / 2;
            Vec3 a;
            if (x * 32 / w % 2 == 0) {
                a = aces_of(to_lms, top ? 0.8 : 0.6, 0.1, 360.0 * x / w);
            } else {
                const double g = top ? 0.01 : 0.08;
                a = {g, g, g};
            }
            if (y == h - 1 && x < 8) a = x < 4 ? Vec3{-0.02, -0.02, -0.02} : Vec3{-0.02, 0.1, 0.05};
            for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(a[size_t(c)]);
        }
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

// max over the pixels of max_c |a - b| / max_c |b| (0 where both are 0)
double max_rel_pixel(const std::vector<float>& a, const std::vector<float>& b) {
    double m = 0;
    for (size_t i = 0; i < b.size(); i += 3) {
        const double scale = std::max({std::abs(double(b[i])), std::abs(double(b[i + 1])), std::abs(double(b[i + 2]))});
        for (size_t c = 0; c < 3; ++c) {
            const double d = std::abs(double(a[i + c]) - double(b[i + c]));
            if (d > 0) m = std::max(m, scale > 0 ? d / scale : INFINITY);
        }
    }
    return m;
}

std::vector<float> device_floats(gpu::Context& ctx, const gpu::Buffer& b, size_t n) {
    gpu::Buffer host(ctx, n * sizeof(float));
    gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(b), host, n * sizeof(float));
    const auto* p = static_cast<const float*>(host.data());
    return {p, p + n};
}

}  // namespace

int main(int argc, char** argv) {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const Mat3 to_lms = defringe_to_lms(baked);
            const Vec3 luma{baked.aces.rgb_to_xyz.m[1][0], baked.aces.rgb_to_xyz.m[1][1], baked.aces.rgb_to_xyz.m[1][2]};
            const std::vector<float> aces = picture(to_lms, kW, kH);
            Pipeline p(ctx, baked);
            RenderSettings film;
            film.auto_exposure = false;
            RenderSettings none = film;
            none.film = "";
            const Defringe d1{20, 30, 70, 20, 40, 60}, d2{12, 10, 90, 7, 20, 80};
            const auto with = [](RenderSettings s, const Defringe& d) {
                s.lens.defringe = d;
                return s;
            };
            const auto cpu_def = [&](std::vector<float> v, int w, int h, const Defringe& d, int r = 2) {
                apply_defringe_cpu(v, w, h, d, r, to_lms, luma);
                return v;
            };
            const auto render_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h, bool taps = true) {
                p.configure(s);
                return p.render(in, w, h, taps, 0, nullptr, kAsShot);
            };
            const auto tap_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h) {   // zeros when missing
                const Pipeline::Result r = render_n(s, in, w, h);
                const auto it = r.taps.find("rgb_scene");
                CHECK(it != r.taps.end());
                return it != r.taps.end() ? it->second : std::vector<float>(in.size());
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

            // defringe_gpu_parity: film None, scene identity, WB off: rgb_scene (= the defringed input: CALIBRATE with the identity is
            // exact) against apply_defringe_cpu (R = 2) for two settings; then tiny pictures; then the CC0 crop
            for (const Defringe& d : {d1, d2}) {
                const std::vector<float> t = tap_of(with(none, d)), ref = cpu_def(aces, kW, kH, d);
                const double e = max_rel_pixel(t, ref), moved = max_rel_pixel(t, aces);
                std::printf("defringe_gpu_parity: synthetic {%g %g/%g, %g %g/%g} max rel %.3g (limit %.2g), moved from the input by %.3g\n",
                            d.purple, d.purple_lo, d.purple_hi, d.green, d.green_lo, d.green_hi, e, kDefringeLimit, moved);
                CHECK(e <= kDefringeLimit && moved > 0.05 && finite(t));
            }
            {
                double worst = 0;
                bool ok = true;
                for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{7, 5}, std::pair{3, 64}}) {
                    std::vector<float> in(size_t(w) * size_t(h) * 3);
                    for (size_t i = 0; i < in.size(); ++i) in[i] = float(0.002 + 0.6 * ((i * 7919) % 13) / 13.0);
                    const std::vector<float> t = tap_n(with(none, d1), in, w, h);
                    ok = ok && finite(t);
                    worst = std::max(worst, max_rel_pixel(t, cpu_def(in, w, h, d1)));
                }
                std::printf("defringe_gpu_parity: tiny pictures max rel %.3g (limit %.2g), finite %d\n", worst, kDefringeLimit, int(ok));
                CHECK(worst <= kDefringeLimit && ok);
            }
            if (argc > 1 && std::filesystem::exists(argv[1])) {
                const raw::LinearImage im = raw::decode_as_shot(argv[1]);
                const std::vector<float> all = raw::aces_floats(im);
                constexpr int n = 1024;
                const int x0 = (im.width - n) / 2, y0 = (im.height - n) / 2;
                std::vector<float> crop(size_t(n) * n * 3);
                for (int y = 0; y < n; ++y)
                    std::memcpy(&crop[size_t(y) * n * 3], &all[(size_t(y0 + y) * size_t(im.width) + size_t(x0)) * 3], size_t(n) * 12);
                for (const Defringe& d : {d1, d2}) {
                    const std::vector<float> t = tap_n(with(none, d), crop, n, n), ref = cpu_def(crop, n, n, d);
                    const double e = max_rel_pixel(t, ref), moved = max_rel_pixel(t, crop);
                    std::printf("defringe_gpu_parity: CC0 %s middle %dx%d {%g, %g} max rel %.3g (limit %.2g), moved %.3g\n",
                                std::filesystem::path(argv[1]).filename().string().c_str(), n, n, d.purple, d.green, e, kDefringeLimit, moved);
                    CHECK(e <= kDefringeLimit && moved > 0);
                }
            } else {
                std::printf("defringe_gpu_parity: no CC0 sample given, the crop is not compared\n");
            }

            // place: after the noise reduction (rgb_scene of NR + Defringe = apply_defringe_cpu of the NR-only rgb_scene, not of the input),
            // before the sharpening (with the sharpening too, rgb_scene = apply_sharpen_cpu of the NR + Defringe rgb_scene)
            {
                RenderSettings s = none;
                s.scene.nr_luminance = 40, s.scene.nr_color = 40;
                const std::vector<float> nr = tap_of(s), t = tap_of(with(s, d1));
                const double e = max_rel_pixel(t, cpu_def(nr, kW, kH, d1)), o = max_rel_pixel(t, cpu_def(aces, kW, kH, d1));
                RenderSettings ss = with(s, d1);
                ss.sharpen = Sharpen{100, 1.0, 50, 0};
                std::vector<float> sharp_t = t, sharp_n = nr;
                apply_sharpen_cpu(sharp_t, kW, kH, ss.sharpen, 1);
                apply_sharpen_cpu(sharp_n, kW, kH, ss.sharpen, 1);
                const std::vector<float> ts = tap_of(ss);
                const double es = max_rel_pixel(ts, sharp_t), os = max_rel_pixel(ts, cpu_def(sharp_n, kW, kH, d1));
                std::printf("place: NR then Defringe %.3g (limit %.2g), vs Defringe of the input %.3g; with the sharpening: sharpen(defringed) "
                            "%.3g (limit %.2g), vs defringe(sharpened) %.3g\n",
                            e, kDefringeLimit, o, es, kSharpLimit, os);
                CHECK(e <= kDefringeLimit && o > 10 * kDefringeLimit && es <= kSharpLimit && os > 10 * kSharpLimit);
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

            // defringe_off_bits (Review Focus 1): both amounts 0 with other hues ({0 20/50, 0 10/80}) renders as the default: same
            // bits, no scene stage (no "scene_adjust" timing, no rgb_scene tap: scene_on() as today); with the noise reduction on, the
            // same bits as the noise reduction alone. K1's key: after the default render the idle Defringe renders from K2 (no
            // expose, develop or scene scope). KT's key: Dehaze 30, then the idle Defringe and a film exposure change (a K1 miss)
            // hits KT (no scene_haze scope). Film and film None.
            {
                const Defringe idle{0, 20, 50, 0, 10, 80};
                bool same = true, stage = false;
                for (const RenderSettings& base : {film, none})
                    for (const bool nr : {false, true}) {
                        RenderSettings s0 = base;
                        if (nr) s0.scene.nr_luminance = 40;
                        const RenderSettings s1 = with(s0, idle);
                        same = same && same_bits(fresh(s1), fresh(s0));
                        if (!nr) {
                            const Pipeline::Result r = render_n(s1, aces, kW, kH);
                            stage = stage || has_timing(r, "scene_adjust") || r.taps.count("rgb_scene") != 0;
                            same = same && same_bits(r.rgb_out, fresh(s0));
                        }
                    }
                Pipeline q(ctx, baked);
                q.configure(film);
                q.set_input(aces, kW, kH, kAsShot);
                scopes_of(q, film);
                const auto recs = scopes_of(q, with(film, idle));
                const bool k1 = has_scope(recs, "expose/") || has_scope(recs, "develop/") || has_scope(recs, "scene_");
                RenderSettings h = film;
                h.scene.dehaze = 30;
                Pipeline qt(ctx, baked);
                qt.configure(h);
                qt.set_input(aces, kW, kH, kAsShot);
                scopes_of(qt, h);
                RenderSettings h1 = with(h, idle);
                h1.film_exposure_ev = 0.5;
                const auto recs_t = scopes_of(qt, h1);
                const bool kt = has_scope(recs_t, "scene_haze/"), kt_ran = has_scope(recs_t, "expose/"), same_t = same_bits(out_of(qt), fresh(h1));
                std::printf("defringe_off_bits: same %d, scene stage %d; K1: idle Defringe ran a stage %d; KT: scene_haze %d (expose ran %d) same %d\n",
                            int(same), int(stage), int(k1), int(kt), int(kt_ran), int(same_t));
                CHECK(same && !stage && !k1 && !kt && kt_ran && same_t);
            }

            // radius_scaled (Review Focus 5): a 2048 x 1024 picture's set_input_downscaled(.., 1024) preview (k = 2, R = 1): its film None
            // output against the Defringe-off render of apply_defringe_cpu (R = 1) of the preview's input; R = 2 is further off
            {
                constexpr int bw = 2048, bh = 1024;
                CHECK(defringe_radius(1) == 2 && defringe_radius(2) == 1);
                const std::vector<float> big = picture(to_lms, bw, bh);
                Pipeline full(ctx, baked), pv(ctx, baked);
                const RenderSettings s = with(none, d1);
                full.configure(s);
                full.set_input(big, bw, bh, kAsShot);
                pv.configure(s);
                pv.set_input_downscaled(full, 1024);
                const int w2 = pv.width(), h2 = pv.height();
                const std::vector<float> small = device_floats(ctx, pv.input(), size_t(w2) * size_t(h2) * 3);
                pv.render_gpu();
                std::vector<float> out(small.size());
                pv.read_output(out);
                const double e = max_rel_pixel(out, fresh_n(none, cpu_def(small, w2, h2, d1, 1), w2, h2)),
                             o = max_rel_pixel(out, fresh_n(none, cpu_def(small, w2, h2, d1, 2), w2, h2));
                std::printf("radius_scaled: %dx%d k 2: preview output vs R = 1 ref %.3g (limit %.2g), vs R = 2 ref %.3g\n", w2, h2, e,
                            kPreviewLimit, o);
                CHECK(e <= kPreviewLimit && o > 4 * kPreviewLimit);
            }

            // cache: noise reduction + Defringe, then Purple alone: K1 is made again (expose runs), K0 serves (no scene_nr), Defringe runs;
            // same bits as a fresh Pipeline
            {
                RenderSettings s = with(film, d1);
                s.scene.nr_luminance = 40, s.scene.nr_color = 40;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                const bool first = has_scope(scopes_of(q, s), "scene_nr/");
                s.lens.defringe.purple = 10;
                const auto recs = scopes_of(q, s);
                const bool expose = has_scope(recs, "expose/"), nr = has_scope(recs, "scene_nr/"), def = has_scope(recs, "scene_defringe/"),
                           same = same_bits(out_of(q), fresh(s));
                std::printf("cache: first scene_nr %d; Purple: expose %d scene_nr %d scene_defringe %d same %d\n", int(first), int(expose), int(nr),
                            int(def), int(same));
                CHECK(first && expose && !nr && def && same);
            }

            // k2_peek: the `\` peek is a film None render with the same Defringe (and sharpening); it leaves K1 and K2 alone with Defringe
            // alone (s1 is the other work buffer). A film render that differs only after K2 (print exposure) then renders from K2: no
            // expose, develop or scene scope; same bits as a fresh Pipeline
            {
                const RenderSettings s = with(film, d1);
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(aces, kW, kH, kAsShot);
                scopes_of(q, s);
                const bool peek = has_scope(scopes_of(q, with(none, d1)), "scene_defringe/");
                RenderSettings t = s;
                t.print_exposure = 1.1;
                const auto recs = scopes_of(q, t);
                const bool stages = has_scope(recs, "expose/") || has_scope(recs, "develop/") || has_scope(recs, "scene_"),
                           same = same_bits(out_of(q), fresh(t));
                std::printf("k2_peek: the peek defringes %d; then print exposure: film or scene scope %d same %d\n", int(peek), int(stages),
                            int(same));
                CHECK(peek && !stages && same);
            }

            // memory (G1): at 1024 x 683, from the default render's device_peak, Defringe adds 0 (film and film None: it writes a free
            // scene buffer); after an amount-0 render device_bytes is back at the default's
            {
                constexpr int mw = 1024, mh = 683;
                const std::vector<float> in = picture(to_lms, mw, mh);
                const auto peak_of = [&](Pipeline& q, const RenderSettings& t) {
                    q.configure(t);
                    ctx.reset_peaks();
                    q.render_gpu();
                    return ctx.counters().device_peak;
                };
                int64_t g[2], back[2];
                int i = 0;
                for (const RenderSettings& base : {film, none}) {
                    Pipeline q(ctx, baked);
                    q.configure(base);
                    q.set_input(in, mw, mh, kAsShot);
                    q.render_gpu();   // the default render's buffers
                    const uint64_t b0 = peak_of(q, base), bytes0 = ctx.counters().device_bytes;
                    g[i] = int64_t(peak_of(q, with(base, d1)) - b0);
                    peak_of(q, with(base, Defringe{0, 30, 70, 0, 40, 60}));
                    back[i] = int64_t(ctx.counters().device_bytes) - int64_t(bytes0);
                    ++i;
                }
                std::printf("memory: G1 film + Defringe %lld (0), film None + Defringe %lld (0); after amount 0: film %lld, film None %lld (0)\n",
                            (long long)g[0], (long long)g[1], (long long)back[0], (long long)back[1]);
                CHECK(g[0] == 0 && g[1] == 0 && back[0] == 0 && back[1] == 0);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
