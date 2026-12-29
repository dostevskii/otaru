// test_bw_render (plan 13 task 2, P13-R2, R3): the BW 3-lane path on the GPU, one context, the synthetic scene of
// tests/scene.hpp. Oracle-free invariants: a BW film printed on the BW print film is neutral with every effect on, also
// with the camera and enlarger mists on (warm halo families: each lane gets lane 0's kernel, plan 13 task 3); the
// three lanes share lane 0's grain draw; a development time change renders what a fresh Pipeline renders (the film's
// time is in the K2 key, the print's tables are uploaded by configure); a longer film development is darker below
// mid-grey and the same at mid-grey (the print exposure is balanced on the film's mid-grey). The colour rows of
// bitexact guard the colour path.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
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
#include <limits>
#include <optional>
#include <vector>

using namespace otaru;

namespace {

constexpr int kW = 384, kH = 256;
constexpr double kPx = 8.223684210526315;   // the bitexact scene's pixel size

RenderSettings doublex_2302() {
    RenderSettings s;
    s.film = "kodak_doublex";
    s.print = "kodak_2302";
    s.auto_exposure = false;
    s.grain_seed = 7;
    return s;
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> img = scene(kW, kH);

            // neutral: every effect on (spatial and stochastic defaults), grain seed 7; then also both mists on with warm
            // halo families (black_pro_mist and pro_mist, warmth_base > 0, plus 0.5)
            for (const bool mists : {false, true}) {
                RenderSettings s = doublex_2302();
                if (mists) {
                    s.mist.active = s.enlarger_mist.active = true;
                    s.enlarger_mist.family = "pro_mist";
                    s.mist.halo_warmth = s.enlarger_mist.halo_warmth = 0.5;
                }
                Pipeline p(ctx, baked);
                p.configure(s);
                const auto r = p.render(img, kW, kH, true, kPx);
                const std::vector<float>& out = r.rgb_out;
                // The print and the scan sum the lanes at 1/3 each, so lane-different mist kernels stay neutral in
                // rgb_out: the lanes of the exposures themselves must be one value (bit for bit).
                for (const char* tap : {"log_e_film", "log_e_print"}) {
                    const std::vector<float>& t = r.taps.at(tap);
                    size_t differ = 0;
                    for (size_t i = 0; i < t.size(); i += 3)
                        differ += std::memcmp(&t[i], &t[i + 1], 4) != 0 || std::memcmp(&t[i], &t[i + 2], 4) != 0;
                    std::printf("neutral%s: %s lanes differ at %zu pixels\n", mists ? " (mists on)" : "", tap, differ);
                    CHECK_EQ(differ, size_t(0));
                }
                double spread = 0;
                for (size_t i = 0; i < out.size(); i += 3) {
                    const float* q = &out[i];
                    spread = std::max(spread, double(std::max({q[0], q[1], q[2]}) - std::min({q[0], q[1], q[2]})));
                }
                std::printf("neutral%s: largest max(R,G,B) - min(R,G,B) %.3g\n", mists ? " (mists on)" : "", spread);
                CHECK(spread < 1e-3);
            }

            // grain_lanes: cmy_film with the grain on and off at the same seed; (on - off) equal in the three lanes bit for
            // bit (one Philox draw), and the grain really ran
            {
                const auto cmy_film = [&](bool grain) {
                    RenderSettings s = doublex_2302();
                    s.grain_active = grain;
                    Pipeline p(ctx, baked);
                    p.configure(s);
                    return p.render(img, kW, kH, true, kPx).taps.at("cmy_film");
                };
                const std::vector<float> on = cmy_film(true), off = cmy_film(false);
                bool lanes = true, ran = false;
                for (size_t i = 0; i < on.size(); i += 3) {
                    float d[3];
                    for (int c = 0; c < 3; ++c) d[c] = on[i + c] - off[i + c];
                    lanes = lanes && std::memcmp(&d[0], &d[1], 4) == 0 && std::memcmp(&d[0], &d[2], 4) == 0;
                    ran = ran || d[0] != 0;
                }
                std::printf("grain_lanes: lanes equal %d, grain ran %d\n", int(lanes), int(ran));
                CHECK(lanes);
                CHECK(ran);
            }

            // cache_fresh: one Pipeline through two development times vs a fresh Pipeline at the second
            {
                std::vector<float> got(img.size()), want(img.size());
                const auto check_change = [&](const char* what, RenderSettings first, RenderSettings second) {
                    Pipeline p(ctx, baked);
                    p.set_input(img, kW, kH);
                    p.configure(first);
                    p.render_gpu(kPx);
                    p.read_output(got);
                    const uint64_t before = fnv1a64(got);
                    p.configure(second);
                    p.render_gpu(kPx);
                    p.read_output(got);
                    Pipeline f(ctx, baked);
                    f.set_input(img, kW, kH);
                    f.configure(second);
                    f.render_gpu(kPx);
                    f.read_output(want);
                    std::printf("cache_fresh %s: %016llx fresh %016llx (before %016llx)\n", what,
                                static_cast<unsigned long long>(fnv1a64(got)), static_cast<unsigned long long>(fnv1a64(want)),
                                static_cast<unsigned long long>(before));
                    CHECK(fnv1a64(got) == fnv1a64(want));
                    CHECK(before != fnv1a64(got));   // the time did change the picture
                };
                RenderSettings a = doublex_2302(), b = doublex_2302();
                a.film_development_time = 12;
                b.film_development_time = 4;
                check_change("film 12 -> 4", a, b);
                a = b = doublex_2302();
                a.print_development_time = 9;
                b.print_development_time = 2;
                check_change("print 9 -> 2", a, b);
                a = b = doublex_2302();
                b.camera_filter = "hoya_r1";   // P13-R4: a BW film through a red filter (K1 key, shared tc_lut key)
                check_change("camera_filter none -> hoya_r1", a, b);
            }

            // time_direction: a flat patch, effects off; 4 min is lighter than 12 min below mid-grey (the research's
            // frozen Python: 0.1469 vs 0.0913 for 4/2 vs 12/9 min at a dark input) and the same at mid-grey, where the
            // print exposure normalisation pins it (task 2 review minor 3)
            {
                constexpr int n = 16;
                const auto lum = [&](double grey, double minutes) {
                    RenderSettings s = doublex_2302();
                    s.spatial_effects = s.stochastic_effects = false;
                    s.film_development_time = minutes;
                    Pipeline p(ctx, baked);
                    p.configure(s);
                    const std::vector<float> flat(size_t(n) * n * 3, float(grey));
                    const std::vector<float> out = p.render(flat, n, n, false, kPx).rgb_out;
                    const float* q = &out[(size_t(n / 2) * n + n / 2) * 3];
                    return (double(q[0]) + q[1] + q[2]) / 3;
                };
                for (double grey : {0.05, 0.184})
                    std::printf("time_direction: input %.3f -> 4 min %.4f, 12 min %.4f\n", grey, lum(grey, 4), lum(grey, 12));
                CHECK(lum(0.05, 4) > lum(0.05, 12) + 0.02);
                CHECK(std::abs(lum(0.184, 4) - lum(0.184, 12)) < 1e-3);
            }

            // Plan 13b task 2 (P13b-R3, R5): the Fotufilm films (four sub-layers merged to three) and SpektraLab's Tri-X 400
            // on Multigrade (its neutral-filter fallback until task 3's grades)
            const auto mgrc = [](const char* film) {
                RenderSettings s = doublex_2302();
                s.film = film;
                s.print = "ilford_multigrade_iv_rc";
                return s;
            };
            const auto spread_of = [](const std::vector<float>& out) {
                double spread = 0;
                bool finite = true;
                for (size_t i = 0; i < out.size(); i += 3) {
                    const float* q = &out[i];
                    finite = finite && std::isfinite(q[0]) && std::isfinite(q[1]) && std::isfinite(q[2]);
                    spread = std::max(spread, double(std::max({q[0], q[1], q[2]}) - std::min({q[0], q[1], q[2]})));
                }
                return finite ? spread : std::numeric_limits<double>::infinity();
            };
            const auto rgb_out = [&](const RenderSettings& s) {
                Pipeline p(ctx, baked);
                p.configure(s);
                return p.render(img, kW, kH, true, kPx).rgb_out;
            };

            // fotufilm_neutral: every effect on (spatial and stochastic defaults), grain seed 7
            for (const char* film : {"ilford_hp5_plus", "ilford_fp4_plus", "ilford_delta_3200", "kodak_tmax_100",
                                     "fujifilm_acros_100_ii"}) {
                const double spread = spread_of(rgb_out(mgrc(film)));
                std::printf("fotufilm_neutral %s: largest max(R,G,B) - min(R,G,B) %.3g\n", film, spread);
                CHECK(spread < 1e-3);
            }

            // grain_extreme: Delta 3200 at 16 min, grain 4x: finite, neutral, and the grain ran
            {
                RenderSettings s = mgrc("ilford_delta_3200");
                s.film_development_time = 16;
                s.grain_rms_scale = 4;
                const std::vector<float> on = rgb_out(s);
                s.grain_active = false;
                const std::vector<float> off = rgb_out(s);
                const double spread = spread_of(on);
                std::printf("grain_extreme: largest max(R,G,B) - min(R,G,B) %.3g, differs from grain off %d\n", spread,
                            int(on != off));
                CHECK(spread < 1e-3);
                CHECK(on != off);
            }

            // cache_fresh_dirs: one Pipeline through HP5 (data/fotufilm), Tri-X 400 (data/spektralab), HP5 again vs a fresh
            // Pipeline's HP5
            {
                std::vector<float> got(img.size()), want(img.size());
                Pipeline p(ctx, baked);
                p.set_input(img, kW, kH);
                for (const char* film : {"ilford_hp5_plus", "kodak_tri_x_400", "ilford_hp5_plus"}) {
                    p.configure(mgrc(film));
                    p.render_gpu(kPx);
                    p.read_output(got);
                }
                Pipeline f(ctx, baked);
                f.set_input(img, kW, kH);
                f.configure(mgrc("ilford_hp5_plus"));
                f.render_gpu(kPx);
                f.read_output(want);
                std::printf("cache_fresh_dirs: %016llx fresh %016llx\n", static_cast<unsigned long long>(fnv1a64(got)),
                            static_cast<unsigned long long>(fnv1a64(want)));
                CHECK(fnv1a64(got) == fnv1a64(want));
            }

            // cache_fresh_grade (plan 13b task 3, P13b-R7): one Pipeline through Tri-X 400 on Multigrade grade 2 -> 5 -> 2;
            // the third render is the first, the second is a fresh Pipeline's grade 5 (no stale print table)
            {
                std::vector<float> got(img.size()), want(img.size());
                Pipeline p(ctx, baked);
                p.set_input(img, kW, kH);
                std::vector<uint64_t> h;
                for (const char* grade : {"2", "5", "2"}) {
                    RenderSettings s = mgrc("kodak_tri_x_400");
                    s.paper_grade = grade;
                    p.configure(s);
                    p.render_gpu(kPx);
                    p.read_output(got);
                    h.push_back(fnv1a64(got));
                }
                RenderSettings s5 = mgrc("kodak_tri_x_400");
                s5.paper_grade = "5";
                Pipeline f(ctx, baked);
                f.set_input(img, kW, kH);
                f.configure(s5);
                f.render_gpu(kPx);
                f.read_output(want);
                std::printf("cache_fresh_grade: 2 %016llx, 5 %016llx (fresh %016llx), 2 %016llx\n",
                            static_cast<unsigned long long>(h[0]), static_cast<unsigned long long>(h[1]),
                            static_cast<unsigned long long>(fnv1a64(want)), static_cast<unsigned long long>(h[2]));
                CHECK(h[2] == h[0]);
                CHECK(h[1] == fnv1a64(want));
                CHECK(h[1] != h[0]);   // the grade did change the picture
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
