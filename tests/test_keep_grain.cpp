// test_keep_grain (plan 16b task 3b, P16b-R21): "keep grain size" on a reduced export, Pipeline::render_reduced_grain, on the GPU with
// synthetic ACES scenes (oracle-free). The plain reduce is the export without it: render_gpu, then rgb_out area-averaged to the export
// size (reduce_rgb's weights; the factors here are whole numbers, so a plain box average).
// - identity: at the input's own size render_reduced_grain gives render_gpu's picture (to the area average's GPU rounding); render_gpu after
//   it gives its bits again (the stage caches kept); two keep renders are bit-identical (the grain repeats for the same photo and size).
// - grain_radius: a flat 18 % grey, 1200 x 720 at 35000/4256 um (a 4256 px photo's pixel): the 1/e radius (px) of the grain's
//   autocorrelation, of the original render, the keep render at 1/2 and 1/3, and the plain reduce, for two looks (limits there).
// - shape: the bit-exact scene (smooth grade, bright points) with grain and glare off (the noise), the scanner's unsharp mask off, black
//   pro mist 0.5, the default halation and cinebloom 0.5 in the enlarger, at 1/2 and 1/3: keep against the plain reduce, mean |diff| below
//   5 % of what the mists and the halation add to the plain reduce.
// - domain: cmy_pre_grain area-averaged as density (the engine's choice) and as transmittance (10^-D averaged, then -log10), each through
//   print, scan, compress and encode (run_stage, the scanner's unsharp mask off so that its size cannot differ): density no worse.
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
#include <exception>
#include <iostream>
#include <vector>

namespace {

using namespace otaru;

constexpr int W = 1200, H = 720;
constexpr double kPx = 35000.0 / 4256;

// whole-number box average (w, h divisible by f); `to` maps each value before the average, `back` the average after it
template <class To, class Back>
std::vector<float> box(const std::vector<float>& v, int w, int h, int f, To to, Back back) {
    const int w2 = w / f, h2 = h / f;
    std::vector<float> o(size_t(w2) * size_t(h2) * 3);
    for (int y = 0; y < h2; ++y)
        for (int x = 0; x < w2; ++x)
            for (int c = 0; c < 3; ++c) {
                double s = 0;
                for (int dy = 0; dy < f; ++dy)
                    for (int dx = 0; dx < f; ++dx) s += to(double(v[(size_t(y * f + dy) * size_t(w) + size_t(x * f + dx)) * 3 + size_t(c)]));
                o[(size_t(y) * size_t(w2) + size_t(x)) * 3 + size_t(c)] = float(back(s / (f * f)));
            }
    return o;
}
std::vector<float> box(const std::vector<float>& v, int w, int h, int f) {
    return box(v, w, h, f, [](double a) { return a; }, [](double a) { return a; });
}

// The 1/e radius of the autocorrelation (px): in the middle 80 % of a w x h picture, per channel and direction the mean removed, the
// normalised autocorrelation at lags 1, 2, ...; the lag where it first falls below 1/e, linear between lags; the mean of the six.
double radius(const std::vector<float>& v, int w, int h) {
    const int x0 = w / 10, x1 = w - w / 10, y0 = h / 10, y1 = h - h / 10;
    const auto at = [&](int x, int y, int c) { return double(v[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)]); };
    const double e = std::exp(-1.0);
    double sum = 0;
    for (int c = 0; c < 3; ++c) {
        double m = 0, var = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) m += at(x, y, c);
        m /= double(x1 - x0) * (y1 - y0);
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) var += (at(x, y, c) - m) * (at(x, y, c) - m);
        var /= double(x1 - x0) * (y1 - y0);
        for (int dir = 0; dir < 2; ++dir) {
            double prev = 1, r = 0;
            for (int lag = 1; lag <= 12; ++lag) {
                const int dx = dir == 0 ? lag : 0, dy = dir == 1 ? lag : 0;
                double cov = 0;
                for (int y = y0; y + dy < y1; ++y)
                    for (int x = x0; x + dx < x1; ++x) cov += (at(x, y, c) - m) * (at(x + dx, y + dy, c) - m);
                const double rho = cov / (double(x1 - x0 - dx) * (y1 - y0 - dy)) / var;
                if (rho < e) {
                    r = lag - 1 + (prev - e) / (prev - rho);
                    break;
                }
                prev = rho;
                r = lag;
            }
            sum += r;
        }
    }
    return sum / 6;
}

// The grain's standard deviation: in the middle 80 %, per channel about its mean; the mean of the three.
double stdev(const std::vector<float>& v, int w, int h) {
    const int x0 = w / 10, x1 = w - w / 10, y0 = h / 10, y1 = h - h / 10;
    double sum = 0;
    for (int c = 0; c < 3; ++c) {
        double m = 0, q = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) m += v[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)];
        m /= double(x1 - x0) * (y1 - y0);
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                const double d = v[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)] - m;
                q += d * d;
            }
        sum += std::sqrt(q / (double(x1 - x0) * (y1 - y0)));
    }
    return sum / 3;
}

struct Diff {
    double mean = 0, max = 0;
};
Diff diff(const std::vector<float>& a, const std::vector<float>& b) {
    Diff d;
    for (size_t i = 0; i < a.size(); ++i) {
        const double t = std::abs(double(a[i]) - double(b[i]));
        d.mean += t;
        d.max = std::max(d.max, t);
    }
    d.mean /= double(a.size());
    return d;
}

std::vector<float> full(Pipeline& p) {
    p.render_gpu(kPx);
    std::vector<float> o(size_t(W) * H * 3);
    p.read_output(o);
    return o;
}
std::vector<float> keep(Pipeline& p, int f) {
    std::vector<float> o(size_t(W / f) * size_t(H / f) * 3);
    p.render_reduced_grain(W / f, H / f, o, kPx);
    return o;
}

}  // namespace

int main() {
    try {
        const auto baked = load_baked(data_root());
        gpu::Context ctx(true);
        Pipeline p(ctx, baked);
        RenderSettings look;
        look.auto_exposure = false;

        // ---- identity and repeat
        {
            p.configure(look);
            p.set_input(scene(W, H), W, H);
            const std::vector<float> a = full(p);
            std::vector<float> same(a.size());
            p.render_reduced_grain(W, H, same, kPx);
            // Not bit for bit: the area average's weights are a GPU division (within 2.5 ulp of 1, not exactly 1), so the grain's input moves
            // by an ulp and a few binomial draws flip. Measured: mean 6.5e-7, max 0.0024.
            const Diff d = diff(same, a);
            std::printf("identity: own size mean |diff| %.3g max %.3g; render_gpu after it %s\n", d.mean, d.max, full(p) == a ? "same bits" : "DIFFERENT");
            CHECK(d.mean < 1e-5 && d.max < 0.01);
            CHECK(full(p) == a);
            CHECK(keep(p, 2) == keep(p, 2));
        }

        // ---- grain_radius, the default look and a coarse grain (grain blur 2.5 px). Keep: the original's within 3 % (the estimate's own
        // noise is ~1 %; measured within 0.8 %). The 1/e measure cannot go below ~0.63 px (a crossing between lags 0 and 1), so the plain
        // reduce of the fine default grain is only checked to shrink below 0.6 x; the coarse one to scale as 1/f within 15 % (a box average
        // of a correlated field is not an exact 1/f; measured 4 % and 9 %).
        for (const double blur : {0.89, 2.5}) {
            RenderSettings s = look;
            s.grain_blur = blur;
            p.configure(s);
            p.set_input(std::vector<float>(size_t(W) * H * 3, 0.18f), W, H);
            const std::vector<float> o = full(p);
            const double r0 = radius(o, W, H), s0 = stdev(o, W, H);
            std::printf("grain radius (grain blur %.2f px): original %.3f px\n", blur, r0);
            CHECK(r0 > 1.0);   // a real grain (blur, dye clouds), not white noise
            for (const int f : {2, 3}) {
                const std::vector<float> k = keep(p, f), pl = box(o, W, H, f);
                const double rk = radius(k, W / f, H / f), rp = radius(pl, W / f, H / f);
                const double sk = stdev(k, W / f, H / f) / s0, sp = stdev(pl, W / f, H / f) / s0;
                std::printf("  1/%d: keep %.3f px (%.3f of the original), plain reduce %.3f px (%.3f of the original, x %d = %.3f); "
                            "std keep %.3f, plain %.3f of the original\n", f, rk, rk / r0, rp, rp / r0, f, rp * f / r0, sk, sp);
                CHECK(std::abs(rk / r0 - 1) <= 0.03);
                // fix round 1 (M2): the grain's strength kept too (a wrong particle count changes it, not the radius). Within 3 %: the
                // std of >= 50 000 correlated samples is good to well under 1 %; measured within 1 %, the plain reduce 0.58 - 0.97
                CHECK(std::abs(sk - 1) <= 0.03);
                if (blur > 1) CHECK(std::abs(rp * f / r0 - 1) <= 0.15);
                else CHECK(rp / r0 <= 0.6);
            }
        }

        // ---- shape: camera mist and halation as rendered at the original size, then reduced; the enlarger mist (after the grain, at the
        // export size with px * f) the same size on the picture. The scanner's unsharp mask is off: it is not a mist, and on the keep path it
        // works in the export's px (sharper than the plain reduce's, which averaged it; with it on: 1.2 % and 3.6 %). The keep path averages
        // the film's density before the print's curves, the plain one the output after them: at pixel-sized edges the two averages differ,
        // and the enlarger mist's kernel is sampled on the coarser pixels (measured 0.8 % and 2.6 % of the effect). 5 % still fails a mist at
        // the wrong size (the enlarger mist with px instead of px * f: 18 % and 23 %).
        {
            RenderSettings s = look;
            s.grain_active = false;
            s.glare_active = false;
            s.unsharp_amount = 0;
            s.mist.active = true;
            s.mist.family = "black_pro_mist";
            s.mist.strength = 0.5;
            s.enlarger_mist.active = true;
            s.enlarger_mist.family = "cinebloom";
            s.enlarger_mist.strength = 0.5;
            RenderSettings bare = s;
            bare.mist.active = false;
            bare.enlarger_mist.active = false;
            bare.halation_active = false;
            const std::vector<float> img = scene(W, H);
            p.configure(bare);
            p.set_input(img, W, H);
            const std::vector<float> o_bare = full(p);
            p.configure(s);
            const std::vector<float> o = full(p);
            for (const int f : {2, 3}) {
                const std::vector<float> plain = box(o, W, H, f), k = keep(p, f);
                const Diff effect = diff(plain, box(o_bare, W, H, f)), d = diff(k, plain);
                std::printf("shape 1/%d: keep vs plain mean %.6f max %.4f; mists + halation add mean %.6f max %.4f (ratio %.4f)\n", f, d.mean,
                            d.max, effect.mean, effect.max, d.mean / effect.mean);
                CHECK(effect.mean > 0.005);
                CHECK(d.mean <= 0.05 * effect.mean);
            }
        }

        // ---- domain: which value of cmy_pre_grain to average
        {
            RenderSettings s = look;
            s.grain_active = false;
            s.glare_active = false;
            s.unsharp_amount = 0;
            s.mist.active = true;
            s.mist.family = "black_pro_mist";
            s.mist.strength = 0.5;
            p.configure(s);
            const Pipeline::Result r = p.render(scene(W, H), W, H, true, kPx);
            const std::vector<float>& d = r.taps.at("cmy_pre_grain");
            for (const int f : {2, 3}) {
                const int w2 = W / f, h2 = H / f;
                const auto tail = [&](const std::vector<float>& cmy) {
                    std::vector<float> v = p.run_stage(Stage::PrintExpose, cmy, w2, h2, kPx * f);
                    for (const Stage st : {Stage::PrintDevelop, Stage::Scan, Stage::Compress, Stage::Encode}) v = p.run_stage(st, v, w2, h2, kPx * f);
                    return v;
                };
                const std::vector<float> plain = box(r.rgb_out, W, H, f);
                const Diff by_density = diff(tail(box(d, W, H, f)), plain);
                const Diff by_light = diff(tail(box(d, W, H, f, [](double x) { return std::pow(10.0, -x); }, [](double t) { return -std::log10(t); })), plain);
                std::printf("domain 1/%d against the plain reduce: density mean %.6f max %.4f, transmittance mean %.6f max %.4f\n", f,
                            by_density.mean, by_density.max, by_light.mean, by_light.max);
                // measured: equal means within 7 % (transmittance a little lower), density the lower max; so density (no conversion, the
                // grain's own input) is kept, and this guards that it stays no worse
                CHECK(by_density.mean <= 1.1 * by_light.mean && by_density.max <= by_light.max);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
