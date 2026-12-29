// test_white_balance: the white-balance shift (P6-R8). Without arguments (oracle-free): directions, bit-exact defaults,
// the stage cache with W in the K1 key, settings and errors, the WB eyedropper's solve (plan 16a task 5). `--oracle <json>`: wb_matrix, xy_to_cct_duv and
// cct_duv_to_xy against colour-science (tools/oracle/wb_reference.py), tolerance 1e-9.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/code_value.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "engine/white_balance.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr double kTol = 1e-9;
constexpr int kW = 256, kH = 171;
const Vec2 kAsShot3615{0.341570178713, 0.359063729458};   // _DSC3615 (Task 1)

Vec2 vec2(const nlohmann::json& j) { return {j.at(0).get<double>(), j.at(1).get<double>()}; }

struct Worst {   // largest difference of one quantity
    double v = 0;
    void add(double d) { v = std::max(v, d); }
};

int oracle(const char* path) {
    std::ifstream in(path);
    if (!in) {
        std::cerr << "cannot open " << path << "\n";
        return 1;
    }
    const auto j = nlohmann::json::parse(in);
    const Baked baked = load_baked(data_root());
    Worst w_mat, w_cct, w_duv, w_txy, w_rxy, w_rcct, w_rduv;
    for (const auto& [name, p] : j.at("photos").items()) {
        const Vec2 as_shot = vec2(p.at("xy"));
        const CctDuv cd = xy_to_cct_duv(as_shot);
        w_cct.add(std::abs(cd.cct - p.at("cct").get<double>()) / p.at("cct").get<double>());
        w_duv.add(std::abs(cd.duv - p.at("duv").get<double>()));
        // the targets the panel makes (C++ CCT / Duv through cct_duv_to_xy) against the reference target xy
        const Vec2 mine[5] = {cct_duv_to_xy(cd.cct + 1000, cd.duv), cct_duv_to_xy(cd.cct - 1000, cd.duv),
                              cct_duv_to_xy(cd.cct, cd.duv + 20 / kTintScale), kDaylightXy, kTungstenXy};
        const char* names[5] = {"plus1000K", "minus1000K", "tint_plus20", "daylight", "tungsten"};
        for (int t = 0; t < 5; ++t) {
            const auto& ref = p.at("targets").at(names[t]);
            const Vec2 txy = vec2(ref.at("xy"));
            if (t < 3) w_txy.add(std::max(std::abs(mine[t][0] - txy[0]), std::abs(mine[t][1] - txy[1])));
            // W from the reference target xy, so the matrix is judged alone
            const Mat3 W = wb_matrix(baked, as_shot, txy);
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) w_mat.add(std::abs(W.m[r][c] - ref.at("W").at(r * 3 + c).get<double>()));
        }
        std::printf("%s: CCT %.6f K Duv %+.8f\n", name.c_str(), cd.cct, cd.duv);
    }
    for (const auto& p : j.at("xy_points")) {
        const CctDuv cd = xy_to_cct_duv(vec2(p.at("xy")));
        w_rcct.add(std::abs(cd.cct - p.at("cct").get<double>()) / p.at("cct").get<double>());
        w_rduv.add(std::abs(cd.duv - p.at("duv").get<double>()));
    }
    for (const auto& p : j.at("cct_duv_points")) {
        const Vec2 xy = cct_duv_to_xy(p.at("cct").get<double>(), p.at("duv").get<double>());
        const Vec2 ref = vec2(p.at("xy"));
        w_rxy.add(std::max(std::abs(xy[0] - ref[0]), std::abs(xy[1] - ref[1])));
    }
    std::printf("worst W element %.3e | CCT rel (photos) %.3e, Duv %.3e | CCT rel (points) %.3e, Duv %.3e | target xy %.3e | CCT_to_xy %.3e\n",
                w_mat.v, w_cct.v, w_duv.v, w_rcct.v, w_rduv.v, w_txy.v, w_rxy.v);
    CHECK(w_mat.v <= kTol);
    CHECK(w_cct.v <= kTol && w_rcct.v <= kTol);
    CHECK(w_duv.v <= kTol && w_rduv.v <= kTol);
    CHECK(w_txy.v <= kTol);
    CHECK(w_rxy.v <= kTol);
    return check_result();
}

Vec2 xy_of(const Baked& baked, const Mat3& W, Vec3 rgb) { return XYZ_to_xy(baked.aces.rgb_to_xyz * (W * rgb)); }

template <class E, class F>
bool throws(F&& f) {
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
    }
    return false;
}

// The WB eyedropper's solve (plan 16a task 5, P16-R10): max(|log R/G|, |log B/G|) of W c, W the renderer's own matrix
// for target t (wb_matrix of cct_duv_to_xy, as Pipeline::wb_shift).
Mat3 target_w(const Baked& baked, Vec2 as_shot, CctDuv t) { return wb_matrix(baked, as_shot, cct_duv_to_xy(t.cct, t.duv)); }
double grey_residual(const Mat3& W, Vec3 c) {
    const Vec3 o = W * c;
    return std::max(std::abs(std::log(o[0] / o[1])), std::abs(std::log(o[2] / o[1])));
}

template <class T>
void patch_mean_picture() {
    constexpr int w = 97, h = 61;
    std::mt19937 rng(29);
    PictureTransform pt;
    std::uniform_real_distribution<float> lut(-0.1f, 4.0f);
    std::uniform_real_distribution<double> mat(-2.0, 2.0);
    for (auto& l : pt.lut) {
        l.resize(size_t(std::numeric_limits<T>::max()) + 1);
        for (float& v : l) v = lut(rng);
    }
    for (double& v : pt.to_aces) v = mat(rng);
    std::uniform_int_distribution<int> u(0, int(std::numeric_limits<T>::max()));
    std::vector<T> codes(size_t(w) * h * 3);
    for (T& c : codes) c = T(u(rng));
    std::vector<float> f(codes.size());
    for (size_t i = 0; i < f.size(); ++i) f[i] = picture_value(pt, codes.data() + (i - i % 3), int(i % 3));
    for (const Vec2 p : {Vec2{0, 0}, Vec2{96, 60}, Vec2{48.3, 30.7}})
        for (const int r : {0, 3, 50}) {
            const Vec3 a = patch_mean(Samples<T>{codes, &pt}, w, h, p, r);
            const Vec3 b = patch_mean(std::span<const float>(f), w, h, p, r);
            CHECK(std::memcmp(a.data(), b.data(), sizeof(Vec3)) == 0);
        }
}

void wb_pick(const Baked& baked) {
    const Vec2 as_shot = cct_duv_to_xy(5200, 0.003);
    // wb_pick_neutral (Review 5): the patch a known light makes grey is solved back to that light
    for (const CctDuv t0 : {CctDuv{3000, 0}, CctDuv{6500, -0.01}, CctDuv{10000, 0.02}}) {
        const Vec3 c = inverse(target_w(baked, as_shot, t0)) * Vec3{0.18, 0.18, 0.18};
        const std::optional<CctDuv> t = neutral_target(baked, as_shot, c);
        CHECK(t.has_value());
        if (!t) continue;
        const double res = grey_residual(target_w(baked, as_shot, *t), c), rel = std::abs(t->cct - t0.cct) / t0.cct;
        std::printf("wb_pick_neutral %5.0f K duv %+.3f: got %.4f K duv %+.6f, residual %.3e, K rel %.3e, duv diff %.3e\n", t0.cct,
                    t0.duv, t->cct, t->duv, res, rel, std::abs(t->duv - t0.duv));
        CHECK(res <= 1e-4);
        CHECK(rel <= 1e-3);
    }
    // wb_pick_identity: a grey patch keeps the as-shot light
    {
        const std::optional<CctDuv> t = neutral_target(baked, as_shot, {0.2, 0.2, 0.2});
        CHECK(t.has_value());
        if (t) {
            const Mat3 W = target_w(baked, as_shot, *t);
            double worst = 0;
            for (int r = 0; r < 3; ++r)
                for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(W.m[r][k] - (r == k ? 1.0 : 0.0)));
            std::printf("wb_pick_identity: worst element off the identity %.3e\n", worst);
            CHECK(worst <= 1e-6);
        }
    }
    // wb_pick_film_input: ACES's neutral is the film input's neutral (P16-R10's premise), within 5e-4 in log (plan 16a
    // T5-R1). spektrafilm's aces_to_prophoto adapts by CAT02 between the two spaces' rounded white xy, not their matrices'
    // own whites: ProPhoto's stored D50 is (0.3457, 0.3585), its matrix's white (0.345703, 0.358539) (rebuilt from the
    // stored whites the matrix agrees to 3e-16). So (1, 1, 1) lands about 0.03 % off grey (log B/G 3.2e-4): not visible.
    {
        const Vec3 o = baked.aces_to_prophoto * Vec3{1, 1, 1};
        const double lr = std::log(o[0] / o[1]), lb = std::log(o[2] / o[1]);
        std::printf("wb_pick_film_input: aces_to_prophoto . 1 = (%.9f, %.9f, %.9f), log R/G %.3e, log B/G %.3e\n", o[0], o[1],
                    o[2], lr, lb);
        CHECK(std::abs(lr) <= 5e-4);
        CHECK(std::abs(lb) <= 5e-4);
    }
    // wb_pick_dark and the degenerate patches (black, one channel, not finite): nullopt, the settings unchanged
    const double nan = std::nan(""), inf = std::numeric_limits<double>::infinity();
    for (const Vec3 c : {Vec3{0.2, 0.001, 0.2}, Vec3{0, 0.2, 0.2}, Vec3{0.2, 0.2, -0.01}, Vec3{0.2, 0.002, 0.2}, Vec3{0, 0, 0},
                         Vec3{0.5, 0, 0}, Vec3{0, 0.5, 0}, Vec3{0, 0, 0.5}, Vec3{nan, 0.2, 0.2}, Vec3{0.2, inf, 0.2}})
        CHECK(!neutral_target(baked, as_shot, c).has_value());
    // strong colours and clipped or huge patches: a finite light or nullopt, never NaN
    for (const Vec3 c : {Vec3{1, 0.01, 0.01}, Vec3{0.01, 1, 0.01}, Vec3{0.01, 0.01, 1}, Vec3{1, 1, 0.003}, Vec3{1, 1, 1},
                         Vec3{16, 16, 3}, Vec3{1e6, 1e6, 1e6}, Vec3{0.003, 0.003, 0.003}}) {
        const std::optional<CctDuv> t = neutral_target(baked, as_shot, c);
        if (t) std::printf("strong (%g, %g, %g): %.2f K duv %+.5f\n", c[0], c[1], c[2], t->cct, t->duv);
        else std::printf("strong (%g, %g, %g): nullopt\n", c[0], c[1], c[2]);
        CHECK(!t || (std::isfinite(t->cct) && t->cct > 0 && std::isfinite(t->duv)));
    }
    // patch_mean_edges: 5 x 4, R = x + 10 y, G = 100 + x, B = 200 + y
    {
        constexpr int w = 5, h = 4;
        std::vector<float> rgb;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) rgb.insert(rgb.end(), {float(x + 10 * y), float(100 + x), float(200 + y)});
        const Vec3 one = patch_mean(rgb, w, h, {2.7, 1.2}, 0);   // pixel (2, 1)
        CHECK(one == (Vec3{12, 102, 201}));
        // the corner's 5 x 5: x and y each 0, 0, 0, 1, 2 (mean 0.6)
        const Vec3 corner = patch_mean(rgb, w, h, {0.2, 0.2}, 2);
        CHECK_NEAR(corner[0], 6.6, 1e-12);
        CHECK_NEAR(corner[1], 100.6, 1e-12);
        CHECK_NEAR(corner[2], 200.6, 1e-12);
        CHECK_EQ(pick_radius(1600), 3);
        CHECK_EQ(pick_radius(7008), 13);
        CHECK_EQ(pick_radius(100), 1);
    }
    // patch_mean_codes (plan 17c, P17c-R5): the code overload is the float one of code_value of each code, bit for bit
    {
        constexpr int w = 97, h = 61;
        std::mt19937 rng(23);
        std::uniform_int_distribution<int> u(0, 65535);
        std::vector<uint16_t> codes(size_t(w) * h * 3);
        for (uint16_t& c : codes) c = uint16_t(u(rng));
        std::vector<float> f(codes.size());
        for (size_t i = 0; i < f.size(); ++i) f[i] = code_value(codes[i]);
        for (const Vec2 p : {Vec2{0, 0}, Vec2{96, 60}, Vec2{48.3, 30.7}})
            for (const int r : {0, 3, 50}) {
                const Vec3 a = patch_mean(std::span<const uint16_t>(codes), w, h, p, r);
                const Vec3 b = patch_mean(std::span<const float>(f), w, h, p, r);
                CHECK(std::memcmp(a.data(), b.data(), sizeof(Vec3)) == 0);
            }
    }
    // patch_mean_picture (plan 17d, P17d-R3): a picture's codes through a random transform = the floats of picture_value
    patch_mean_picture<uint8_t>();
    patch_mean_picture<uint16_t>();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--oracle") return oracle(argv[2]);
        const Baked baked = load_baked(data_root());

        // directions: +1000 K warms (x above the ACES white), tint +20 goes magenta (y below the ACES white)
        {
            const CctDuv cd = xy_to_cct_duv(kAsShot3615);
            const Mat3 warm = wb_matrix(baked, kAsShot3615, cct_duv_to_xy(cd.cct + 1000, cd.duv));
            const Mat3 cool = wb_matrix(baked, kAsShot3615, cct_duv_to_xy(cd.cct - 1000, cd.duv));
            const Mat3 mag = wb_matrix(baked, kAsShot3615, cct_duv_to_xy(cd.cct, cd.duv + 20 / kTintScale));
            const Vec2 w_warm = xy_of(baked, warm, {1, 1, 1}), w_cool = xy_of(baked, cool, {1, 1, 1}),
                       w_mag = xy_of(baked, mag, {1, 1, 1});
            std::printf("ACES white through +1000K (%.5f, %.5f), -1000K (%.5f, %.5f), tint +20 (%.5f, %.5f)\n", w_warm[0], w_warm[1],
                        w_cool[0], w_cool[1], w_mag[0], w_mag[1]);
            CHECK(w_warm[0] > 0.32168);
            CHECK(w_cool[0] < 0.32168);
            CHECK(w_mag[1] < 0.33767);
            const Mat3 same = wb_matrix(baked, kAsShot3615, kAsShot3615);   // target = as shot: the identity
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) CHECK_NEAR(same.m[r][c], r == c ? 1.0 : 0.0, 1e-9);   // the baked ACES matrices invert to ~1e-11
        }

        // settings
        {
            RenderSettings d;
            CHECK(!d.wb_custom);
            CHECK_EQ(d.wb_temperature_k, 6500.0);
            CHECK_EQ(d.wb_tint, 0.0);
            const auto dir = std::filesystem::path("white_balance_test");
            std::filesystem::create_directories(dir);
            const auto write = [&](const char* text) {
                const auto p = dir / "s.json";
                std::ofstream(p) << text;
                return p;
            };
            CHECK(!load_render_settings(write("{\"film\": \"kodak_portra_400\"}")).wb_custom);
            const auto s = load_render_settings(write("{\"wb_custom\": true, \"wb_temperature_k\": 5200, \"wb_tint\": -12.5}"));
            CHECK(s.wb_custom);
            CHECK_EQ(s.wb_temperature_k, 5200.0);
            CHECK_EQ(s.wb_tint, -12.5);
            const auto data_dir = data_root() / "spektrafilm";
            const auto bad = [&](bool custom, double k, double tint) {
                RenderSettings r;
                r.wb_custom = custom;
                r.wb_temperature_k = k;
                r.wb_tint = tint;
                return throws<std::invalid_argument>([&] { digest(r, data_dir); });
            };
            CHECK(bad(true, 1666, 0));
            CHECK(bad(true, 25001, 0));
            CHECK(bad(true, 6500, 151));
            CHECK(bad(true, 6500, -151));
            CHECK(bad(false, 1666, 0));   // the range checks apply also when the shift is off
            CHECK(bad(false, 6500, 151));
            CHECK(!bad(true, 1667, 150));
            CHECK(!bad(true, 25000, -150));
            try {
                RenderSettings r;
                r.wb_tint = 151;
                digest(r, data_dir);
            } catch (const std::invalid_argument& e) {
                CHECK(std::string(e.what()).find("wb_tint") != std::string::npos);
            }
        }

        wb_pick(baked);

        gpu::Context ctx(true);
        {
            const std::vector<float> in = scene(kW, kH);
            std::vector<float> out(in.size());
            const Vec2 as_shot = kAsShot3615;

            RenderSettings off;   // as shot
            RenderSettings a;     // WB A
            a.wb_custom = true;
            a.wb_temperature_k = 6200;
            RenderSettings b = a;   // WB B
            b.wb_temperature_k = 4700;
            b.wb_tint = 25;

            // wb_custom == false: with or without as_shot_xy the render is the same bits
            {
                Pipeline p(ctx, baked);
                p.configure(off);
                const auto r0 = p.render(in, kW, kH);
                const auto r1 = p.render(in, kW, kH, false, 0, nullptr, as_shot);
                CHECK(fnv1a64(r0.rgb_out) == fnv1a64(r1.rgb_out));
            }
            // wb_custom without as_shot_xy: std::logic_error at render and at render_gpu
            {
                Pipeline p(ctx, baked);
                CHECK(throws<std::logic_error>([&] { p.filming(); }));   // before configure() (P10-R17)
                p.configure(a);
                CHECK(throws<std::logic_error>([&] { p.render(in, kW, kH); }));
                p.set_input(in, kW, kH);
                CHECK(throws<std::logic_error>([&] { p.render_gpu(); }));
                p.set_input(in, kW, kH, as_shot);
                p.render_gpu();   // with it: fine
            }
            // the shift changes the image, and the rgb_pre tap carries W
            {
                Pipeline p(ctx, baked);
                p.configure(off);
                const auto r_off = p.render(in, kW, kH, true, 0, nullptr, as_shot);
                p.configure(a);
                const auto r_a = p.render(in, kW, kH, true, 0, nullptr, as_shot);
                CHECK(fnv1a64(r_off.rgb_out) != fnv1a64(r_a.rgb_out));
                const Mat3 W = wb_matrix(baked, as_shot, cct_duv_to_xy(a.wb_temperature_k, a.wb_tint / kTintScale));
                const double gain = std::exp2(r_a.ae_ev + a.exposure_ev);
                const auto& pre = r_a.taps.at("rgb_pre");
                double worst = 0;
                for (size_t i = 0; i < in.size(); i += 3 * 97) {
                    const Vec3 v = baked.aces_to_prophoto * (W * Vec3{in[i], in[i + 1], in[i + 2]});
                    for (size_t c = 0; c < 3; ++c)
                        worst = std::max(worst, std::abs(pre[i + c] - v[c] * gain) / std::max(1e-3, std::abs(v[c] * gain)));
                }
                std::printf("rgb_pre tap vs W on the CPU: worst relative %.3e\n", worst);
                CHECK(worst < 1e-5);
                CHECK(r_off.taps.at("rgb_pre") != r_a.taps.at("rgb_pre"));   // as shot carries no W
            }
            // set_input_downscaled copies as_shot_xy from its source
            {
                Pipeline full(ctx, baked), small(ctx, baked);
                full.configure(a);
                small.configure(a);
                full.set_input(in, kW, kH, as_shot);
                small.set_input_downscaled(full, 128);
                small.render_gpu();
            }
            // stage cache: a sequence of WBs on one pipeline equals each on a fresh pipeline, bit for bit (W is in the K1 key)
            for (const double boost : {0.0, 1.0}) {
                RenderSettings sa = a, sb = b, so = off;
                sa.boost_ev = sb.boost_ev = so.boost_ev = boost;
                sa.ae_ev = sb.ae_ev = so.ae_ev = 0.3;   // the photo's stored AE (auto_exposure is on)
                Pipeline pipe(ctx, baked);
                pipe.set_input(in, kW, kH, as_shot);
                const auto fresh = [&](const RenderSettings& s) {
                    Pipeline p(ctx, baked);
                    p.configure(s);
                    p.set_input(in, kW, kH, as_shot);
                    p.render_gpu();
                    p.read_output(out);
                    return fnv1a64(out);
                };
                for (const RenderSettings* s : {&sa, &sb, &so, &sa, &sa}) {
                    pipe.configure(*s);
                    pipe.render_gpu();
                    pipe.read_output(out);
                    const uint64_t got = fnv1a64(out), ref = fresh(*s);
                    std::printf("boost %.0f wb_custom %d k %.0f tint %.0f: %016llx fresh %016llx\n", boost, int(s->wb_custom),
                                s->wb_temperature_k, s->wb_tint, static_cast<unsigned long long>(got),
                                static_cast<unsigned long long>(ref));
                    CHECK(got == ref);
                }
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
