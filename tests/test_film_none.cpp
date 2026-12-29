// test_film_none (film-none plan task 2, P-N1, P-N6): a photo rendered with no film (RenderSettings::film == "").
// (a) a grey patch (ACES 0.18) gives the output space's OETF of neutral::tone(0.18); (b) +1 EV gives tone(0.36); (c) a
// custom white balance tilts the grey, as shot R = G = B; (d) Contrast +50 changes the picture, 0 is (a) bit for bit;
// (e) film A -> None -> film A on one Pipeline: the third render is the same bits as a fresh Pipeline's film A render and
// is served from the stage caches (no expose, no develop: the None render keeps K1/K2, final review M2); film A -> None ->
// film B runs the film chain from the input and is the same bits as a fresh film B render; the preview path
// (set_input_downscaled) renders None too;
// (f) digest() still rejects bad edit, curve and white-balance values with no film; (g) (a) in Adobe RGB and ProPhoto.
// Oracle-free.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/neutral_curve.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 64, kH = 48;
constexpr double kTol = 1e-4;
const Vec2 kAsShot{0.3127, 0.3290};   // D65: an as-shot light for the white-balance shift

double srgb(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; }
double adobe(double l) { return std::pow(l, 256.0 / 563.0); }
double prophoto(double l) { return l < 1.0 / 512 ? 16 * l : std::pow(l, 1 / 1.8); }

RenderSettings none() {
    RenderSettings s;
    s.film = "";
    s.auto_exposure = false;
    return s;
}

template <class E>
bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
    }
    return false;
}
bool throws_invalid(const std::function<void()>& f) { return throws<std::invalid_argument>(f); }

}  // namespace

int main() {
    try {
        CHECK(!none().has_film());
        CHECK(RenderSettings{}.has_film());   // the engine's default stays Portra

        // (f) digest() with no film: no profile is read, the non-film checks still run
        {
            const auto dd = data_dir();
            CHECK(!throws_invalid([&] { digest(none(), dd); }));
            const auto bad = [&](const std::function<void(RenderSettings&)>& edit) {
                RenderSettings s = none();
                edit(s);
                return throws_invalid([&] { digest(s, dd); });
            };
            CHECK(bad([](RenderSettings& s) { s.edit.contrast = 51; }));
            CHECK(bad([](RenderSettings& s) { s.edit.texture = -101; }));
            CHECK(bad([](RenderSettings& s) { s.tone_curve.rgb.points = {{0.5, 0.5}}; }));
            CHECK(bad([](RenderSettings& s) { s.wb_tint = 151; }));
            CHECK(bad([](RenderSettings& s) { s.wb_temperature_k = 1000; }));
            CHECK(bad([](RenderSettings& s) { s.exposure_ev = 21; }));
        }

        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> grey(size_t(kW) * kH * 3, 0.18f);
            const auto render = [&](const RenderSettings& s, const std::vector<float>& in) {
                Pipeline p(ctx, baked);
                p.configure(s);
                return p.render(in, kW, kH, false, 0, nullptr, kAsShot).rgb_out;
            };
            const auto max_err = [](const std::vector<float>& v, double want) {
                double e = 0;
                for (float x : v) e = std::max(e, std::abs(double(x) - want));
                return e;
            };

            // (a) grey -> sRGB OETF of tone(0.18)
            const std::vector<float> a = render(none(), grey);
            const double want_a = srgb(neutral::tone(0.18));
            std::printf("(a) sRGB grey %.6f want %.6f err %.2e\n", a[0], want_a, max_err(a, want_a));
            CHECK(max_err(a, want_a) <= kTol);

            // (b) +1 EV -> tone(0.36); auto_exposure with a stored ae_ev adds it (the gain as the film path's)
            RenderSettings b = none();
            b.exposure_ev = 1;
            CHECK(max_err(render(b, grey), srgb(neutral::tone(0.36))) <= kTol);
            b.exposure_ev = 0.5;
            b.auto_exposure = true;
            b.ae_ev = 0.5;
            {
                Pipeline p(ctx, baked);   // render() meters no film-raw AE without a film: render_gpu uses the stored ae_ev
                p.configure(b);
                p.set_input(grey, kW, kH, kAsShot);
                p.render_gpu();
                std::vector<float> out(grey.size());
                p.read_output(out);
                CHECK(max_err(out, srgb(neutral::tone(0.36))) <= kTol);
            }

            // (b2) a picture file's light (toned): every 8-bit grey comes back as itself, white as white; the same input as a RAW's does not;
            // a downscaled pipeline and the next untoned input take their own table
            {
                std::vector<float> ramp(size_t(kW) * kH * 3);
                const auto code = [](size_t i) { return double(i / 3 % 256) / 255; };
                const auto eotf = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
                for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = float(neutral::light(eotf(code(i))));
                Pipeline p(ctx, baked), q(ctx, baked);
                p.configure(none());
                q.configure(none());
                std::vector<float> out(ramp.size());
                const auto worst = [&](Pipeline& x) {
                    x.render_gpu();
                    x.read_output(out);
                    double e = 0;
                    for (size_t i = 0; i < out.size(); ++i) e = std::max(e, std::abs(double(out[i]) - code(i)));
                    return e;
                };
                const auto to_aces = [&](const char* space) {   // the space's linear RGB -> ACES2065-1, row-major as LinearImage::toned
                    const ColourSpace& cs = baked.outputs.at(space).space;
                    const Mat3 m = inverse(cs.xyz_to_rgb * von_kries(baked.cat02, xy_to_XYZ(baked.aces.whitepoint), xy_to_XYZ(cs.whitepoint)) * baked.aces.rgb_to_xyz);
                    return std::array<double, 9>{m.m[0][0], m.m[0][1], m.m[0][2], m.m[1][0], m.m[1][1], m.m[1][2], m.m[2][0], m.m[2][1], m.m[2][2]};
                };
                p.set_input(ramp, kW, kH, kAsShot, to_aces("sRGB"));
                const double toned = worst(p);
                q.set_input_downscaled(p, std::max(kW, kH));   // its own size: the same pixels
                const double down = worst(q);
                p.set_input(ramp, kW, kH, kAsShot);
                const double raw = worst(p);
                std::printf("(b2) picture light round trip %.2e, downscaled %.2e, as a RAW's %.3f\n", toned, down, raw);
                CHECK(toned < 0.5 / 255 && down < 0.5 / 255 && raw > 0.02);
                // colours: a file in one space shown in another is the plain conversion of its values (the curve is undone and put on in the file's RGB)
                for (const char* file : {"sRGB", "Display P3", "Adobe RGB (1998)"})
                    for (const char* shown : {"sRGB", "Display P3"}) {
                        const std::array<double, 9> a = to_aces(file);
                        const std::array<double, 9> b = to_aces(shown);
                        const Mat3 from{{{{a[0], a[1], a[2]}, {a[3], a[4], a[5]}, {a[6], a[7], a[8]}}}};
                        const Mat3 conv = inverse(Mat3{{{{b[0], b[1], b[2]}, {b[3], b[4], b[5]}, {b[6], b[7], b[8]}}}}) * from;
                        std::vector<float> in(ramp.size());
                        std::vector<double> want(ramp.size());
                        for (size_t i = 0; i < in.size(); i += 3) {
                            const size_t n = i / 3;
                            const Vec3 v{eotf(double(n * 7 % 256) / 255), eotf(double(n * 31 % 256) / 255), eotf(double(n * 101 % 256) / 255)};
                            const Vec3 light = from * Vec3{neutral::light(v[0]), neutral::light(v[1]), neutral::light(v[2])};
                            const Vec3 o = conv * v;
                            for (size_t c = 0; c < 3; ++c) in[i + c] = float(light[c]), want[i + c] = srgb(std::clamp(o[c], 0.0, 1.0));
                        }
                        RenderSettings s = none();
                        s.output_space = shown;
                        p.configure(s);
                        p.set_input(in, kW, kH, kAsShot, a);
                        p.render_gpu();
                        p.read_output(out);
                        double e = 0;
                        for (size_t i = 0; i < out.size(); ++i) e = std::max(e, std::abs(double(out[i]) - want[i]));
                        std::printf("(b2) %s file shown in %s: worst %.2e\n", file, shown, e);
                        CHECK(e < 1.0 / 255);
                    }
            }

            // (c) white balance: as shot R = G = B; a lower temperature cools the grey (B > R), a higher one warms it
            // (R > B), as the film path's W (test_white_balance's directions)
            for (float v : {a[0], a[1], a[2]}) CHECK(std::abs(double(v) - a[0]) <= kTol);
            RenderSettings c = none();
            c.wb_custom = true;
            c.wb_temperature_k = 3000;
            const std::vector<float> cc = render(c, grey);
            std::printf("(c) 3000 K grey %.5f %.5f %.5f\n", cc[0], cc[1], cc[2]);
            CHECK(cc[2] - cc[0] > 0.05f);
            c.wb_temperature_k = 12000;
            const std::vector<float> cw = render(c, grey);
            std::printf("(c) 12000 K grey %.5f %.5f %.5f\n", cw[0], cw[1], cw[2]);
            CHECK(cw[0] - cw[2] > 0.05f);

            // (d) the edit layer runs on the None picture: Contrast +50 changes it, 0 is (a) bit for bit
            const std::vector<float> img = scene(kW, kH);
            RenderSettings d = none();
            const uint64_t plain = fnv1a64(render(d, img));
            d.edit.contrast = 50;
            CHECK(fnv1a64(render(d, img)) != plain);
            d.edit.contrast = 0;
            CHECK(fnv1a64(render(d, img)) == plain);
            CHECK(fnv1a64(render(d, grey)) == fnv1a64(a));

            // (g) Adobe RGB and ProPhoto: their own OETF
            RenderSettings g = none();
            g.output_space = "Adobe RGB (1998)";
            CHECK(max_err(render(g, grey), adobe(neutral::tone(0.18))) <= kTol);
            g.output_space = "ProPhoto RGB";
            CHECK(max_err(render(g, grey), prophoto(neutral::tone(0.18))) <= kTol);
            g.output_space = "Rec.2020";   // not baked: configure refuses it as for a film
            CHECK(throws_invalid([&] {
                Pipeline p(ctx, baked);
                p.configure(g);
            }));

            // (e) film -> None -> film on one Pipeline (render_gpu, the stage caches on)
            {
                RenderSettings film;   // A: Portra 400 (the engine's default)
                film.auto_exposure = false;
                RenderSettings other = film;   // B: another film
                other.film = "kodak_gold_200";
                std::vector<float> out(img.size());
                const auto fresh = [&](const RenderSettings& s) {   // a new Pipeline's first render: no cache to reuse
                    Pipeline q(ctx, baked);
                    q.configure(s);
                    q.set_input(img, kW, kH, kAsShot);
                    q.render_gpu();
                    q.read_output(out);
                    return fnv1a64(out);
                };
                const uint64_t fresh_a = fresh(film), fresh_b = fresh(other);
                Pipeline p(ctx, baked);
                p.set_input(img, kW, kH, kAsShot);
                ctx.set_profiling(true);
                // expose / develop: the stage ran (its profile labels), i.e. K1 / K2 were (re)computed
                const auto run = [&](const RenderSettings& s, bool& expose, bool& develop) {
                    p.configure(s);
                    ctx.take_profile();
                    p.render_gpu();
                    expose = develop = false;
                    for (const auto& r : ctx.take_profile()) {
                        expose = expose || r.label.starts_with("expose/");
                        develop = develop || r.label.starts_with("develop/");
                    }
                    p.read_output(out);
                    return fnv1a64(out);
                };
                bool e1 = false, e2 = false, e3 = false, e4 = false, e5 = false, e6 = false;
                bool d1 = false, d2 = false, d3 = false, d4 = false, d5 = false, d6 = false;
                const uint64_t h1 = run(film, e1, d1);
                const uint64_t h2 = run(none(), e2, d2);
                const uint64_t h3 = run(film, e3, d3);    // A -> None -> A
                const uint64_t h4 = run(film, e4, d4);    // control: nothing changed, the cache serves it
                const uint64_t h5 = run(none(), e5, d5);
                const uint64_t h6 = run(other, e6, d6);   // A -> None -> B
                ctx.set_profiling(false);
                std::printf("(e) A %016llx fresh %016llx, A-None-A %016llx, B %016llx fresh %016llx\n", (unsigned long long)h1,
                            (unsigned long long)fresh_a, (unsigned long long)h3, (unsigned long long)h6,
                            (unsigned long long)fresh_b);
                CHECK(e1 && d1);
                CHECK(!e2 && !d2);   // no film chain without a film
                CHECK(h2 == plain && h5 == plain);
                CHECK(h1 == fresh_a);
                CHECK(h3 == fresh_a);   // bit-identical to a fresh film A render
                CHECK(!e3 && !d3);      // K1/K2 kept across the None render: not recomputed
                CHECK(h3 == h4);
                CHECK(!e4 && !d4);
                CHECK(e6 && d6);        // another film: its keys differ, the chain runs from the input
                CHECK(h6 == fresh_b);
                CHECK(h6 != fresh_a);
                CHECK(throws<std::logic_error>([&] {
                    p.configure(none());
                    p.filming();
                }));
                // the preview path: a downscaled None render
                Pipeline pv(ctx, baked);
                pv.configure(none());
                pv.set_input_downscaled(p, 32);
                pv.render_gpu();
                std::vector<float> small(size_t(pv.width()) * pv.height() * 3);
                pv.read_output(small);
                CHECK(pv.width() == 32);
                for (float v : small) CHECK(v >= 0 && v <= 1);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
