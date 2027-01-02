// scene_adjust_gpu (plan 18 task 2, P18-R3, P18-R4, P18-R7, P18-R8): the pipeline's scene stage on the GPU, Calibration only.
// The picture is a synthetic ACES2065-1 512x341 made here: a grey ladder of 16 cells 0.002..8 (rows 0..79), colour bands (hue
// along x, light 0.01..2.56 along y, AP1 saturation 0.9) and a few pixels at -0.02 (last row). The as-shot light is kAsShot
// (near D55). The reference is engine/scene_adjust's apply_calibration (double) on the float input. Oracle-free.
// The tap relative difference is taken against the pixel's largest |value| (as curves_gpu: the float32 3x3 product rounds
// to the pixel's scale, not to each channel's).
// Task 3 (P18-R5, R7): the noise reduction on a noisy 512x512 of two grey halves (halves()), against nr_cpu (P18-R5 in double
// with exact Gaussians) at >= 4 sigma from the border, its place before W and Calibration, the preview's sigma / k, the film
// grain it leaves, negative values, the K0 cache (hits, bits, release) and the GPU memory it adds.
// Task 4 (P18-R6, R7): Dehaze on a synthetic haze picture (haze_picture: I = J t + A (1 - t)) against haze_t_cpu / haze_apply_cpu
// (P18-R6 in double) at >= 4 sigma from the border, its haze light A (after W and Calibration, the preview's), its scale equivariance
// (gain 1 = Lightroom's after-exposure place), the KT cache (hits, bits, release), a changed input, negative values, tiny pictures and
// the GPU memory it adds.
// Task 5b (P18-R13): the drag approximation (set_drag_lite): an exact render after lite ones, render() ignoring it, exact entries
// serving lite renders, the lite picture's distance from the exact one, and tiny pictures.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/curves.hpp"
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
#include <random>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 512, kH = 341;
constexpr int kGreyRows = 80, kCells = 16, kCellW = kW / kCells;
constexpr Vec2 kAsShot{0.3324, 0.3474};   // near D55
// Limits (P18-R12: 4x the first run's largest, 2026-12-08, debug build, this PC's GPU).
// The GPU CALIBRATE pass (float32) against apply_calibration (double), per pixel: measured 3.15e-7 (cal_gpu_cpu setting 2;
// wb_before_cal 2.54e-7), expected about 1e-6.
constexpr double kTapLimit = 1.3e-6;
// rgb_out of a film render with the stage against the render of the CPU-calibrated input with the stage off: the float rounding of
// the two calibrations (the input's ~3e-7) grows through the film's contrast and moves a few grain draws: measured 6.27e-5
// (wb_full_path; scene_curve_path 4.57e-5; 1.98e-5 with the stochastic effects off). The plan's brief had 1e-5 here; W twice or
// Calibration twice moves the output by ~1e-1, so this limit still tells them apart, and the same tests also check bit equality with
// the stage's own result (the rgb_scene tap) as the input.
constexpr double kFilmLimit = 2.5e-4;
// Noise reduction (task 3), max |GPU - nr_cpu| in linear ACES at >= 4 sigma from the border, 4x the first run's largest (P18-R12,
// 2026-12-08, debug build, this PC's GPU):
// - against the exact Gaussians (P18-R5): measured 1.42e-3 (nr_gpu_cpu), 2.24e-3 (nr_before_wb: W at 4000 K scales the values);
//   expected below 1e-3. The cause is the Young-van Vliet IIR that Blur uses from sigma 3 on (sigma_C 5.76 here; spektrafilm's own
//   fast_gaussian_filter, as edit_layer_gpu's iir_step: 1-3 % of a step), not the passes: see the next limit.
// - against the same reference with the GPU's own IIR recursion in double (gauss(.., iir)): measured 4.88e-6 and 7.15e-6, float
//   rounding. This is the strict check of the passes.
constexpr double kNrLimit = 9e-3;
constexpr double kNrModelLimit = 3e-5;
// nr_preview_sigma: the k = 2 preview's film None output (display values, sigma_C 2.88 and sigma_L 0.55: FIR only) against the NR-off
// render of nr_cpu(sigma / 2) of the 2x2 average: measured 2.38e-6 (float rounding, and the downscale's few-ulp weights).
constexpr double kNrPreviewLimit = 1e-5;
// Dehaze (task 4), max |GPU - CPU| in linear ACES at >= 4 sigma (sigma = r = 5) from the border, 4x the first run's largest (P18-R12,
// 2026-12-08, debug build, this PC's GPU):
// - against the exact Gaussians: measured 7.73e-3 (+60), 6.14e-3 (-60), 1.35e-2 (+60 with WB 4000 K and Red Hue +40: W raises the
//   values). The cause is again Blur's Young-van Vliet IIR from sigma 3 on (as kNrLimit): it differs from the Gaussian by 1-3 % of a
//   step, t~ has steps of up to ~0.8 (the sky's lower edge, row 64), and x' moves by 0.6 |x - A| dT T^(-1.6); not the passes, see
//   the next limit.
// - against the same reference with the GPU's own IIR recursion in double: measured 2.54e-6, 1.12e-6, 2.72e-6 (float rounding).
constexpr double kHazeLimit = 5.4e-2;
constexpr double kHazeModelLimit = 1.1e-5;

double cell_grey(int cell) { return 0.002 * std::pow(4000.0, cell / double(kCells - 1)); }   // 0.002 .. 8

std::vector<float> scene_aces(const Baked& b) {
    const Mat3 ap1_to_ap0 = inverse(b.aces.rgb_to_xyz) * rgb_to_xyz(kAp1Red, kAp1Green, kAp1Blue, b.aces.whitepoint);
    std::vector<float> v(size_t(kW) * kH * 3);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            Vec3 a;
            if (y < kGreyRows) {
                const double g = cell_grey(x / kCellW);
                a = {g, g, g};
            } else {
                const double h = 2 * std::numbers::pi * x / kW, l = 0.01 * std::exp2(8.0 * (y - kGreyRows) / (kH - kGreyRows - 1));
                Vec3 ap1;
                for (int c = 0; c < 3; ++c) ap1[size_t(c)] = l * (1 + 0.9 * std::cos(h - 2 * std::numbers::pi * c / 3));
                a = ap1_to_ap0 * ap1;
            }
            if (y == kH - 1 && x < 8) a = x < 4 ? Vec3{-0.02, -0.02, -0.02} : Vec3{-0.02, 0.1, 0.05};
            for (int c = 0; c < 3; ++c) v[(size_t(y) * kW + x) * 3 + c] = float(a[size_t(c)]);
        }
    return v;
}

bool grey_px(size_t i) { return i / 3 / kW < size_t(kGreyRows); }                                   // i: a value's index
bool dark_grey_px(size_t i) { return grey_px(i) && cell_grey(int(i / 3 % kW) / kCellW) <= 0.01; }   // the dark cells

bool has_timing(const Pipeline::Result& r, const char* name) {
    return std::any_of(r.timings_ms.begin(), r.timings_ms.end(), [&](const auto& t) { return t.first == name; });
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

// max over the pixels `keep` takes of max_c |a - b| / max_c |b| (0 where both are 0)
template <class B>
double max_rel_pixel(const std::vector<float>& a, const std::vector<B>& b, const std::function<bool(size_t)>& keep = {}) {
    double m = 0;
    for (size_t i = 0; i < b.size(); i += 3) {
        if (keep && !keep(i)) continue;
        const double scale = std::max({std::abs(double(b[i])), std::abs(double(b[i + 1])), std::abs(double(b[i + 2]))});
        for (size_t c = 0; c < 3; ++c) {
            const double d = std::abs(double(a[i + c]) - double(b[i + c]));
            if (d > 0) m = std::max(m, scale > 0 ? d / scale : INFINITY);
        }
    }
    return m;
}

// ---- plan 18 task 3: noise reduction (P18-R5) ----
// The NR picture: kN x kN grey ACES, left half 0.05, right half 0.5 (the edge between x = 255 and 256), each channel with its own
// Gaussian noise of sd sqrt(v / 400) (sd 0.025 in the square-root domain), std::mt19937_64 seed 1; noise false: no noise.
constexpr int kN = 512;
std::vector<float> halves(int w, int h, bool noise, double lo = 0.05, double hi = 0.5) {
    std::mt19937_64 rng(1);
    std::normal_distribution<double> n01;
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double g = x < w / 2 ? lo : hi;
            for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(g + (noise ? n01(rng) * std::sqrt(g / 400) : 0.0));
        }
    return v;
}

// One line blurred by blur_iir.comp's Young-van Vliet cascade in double (causal from x[0], then anti-causal from the end), as
// test_edit_layer_gpu's gpu_blur_row; n values at stride `stride` from v[first].
void iir_line(std::vector<double>& v, size_t first, size_t stride, size_t n, const IirCascade& c) {
    const double A = 1 - c.p, G = 1 - c.c1 - c.c2, C2 = c.c2;
    double u1 = v[first], w1 = u1, w2 = u1;
    const auto step = [&](double x) {
        const double u = u1 + A * (x - u1), w = w1 + G * (u - w1) - C2 * (w1 - w2);
        u1 = u;
        w2 = w1;
        w1 = w;
        return w;
    };
    for (size_t i = 0; i < n; ++i) v[first + i * stride] = step(v[first + i * stride]);
    u1 = w2 = w1;
    for (size_t i = n; i-- > 0;) v[first + i * stride] = step(v[first + i * stride]);
}

// One channel (w*h) blurred with the exact Gaussian fir_kernel(sigma) (truncated at 3 sigma), separable, with blur_fir.comp's
// reflected edges (x = -1 reads x = 0); sigma <= 0: a copy. The GPU uses this kernel below sigma 3 and the Young-van Vliet IIR
// from 3 on (P18-R12: compared >= 4 sigma from the border). iir: from sigma 3 on the GPU's own IIR instead (rows, then columns):
// the model of the GPU's arithmetic, so that a pass error is told apart from the IIR's approximation of the Gaussian.
std::vector<double> gauss(const std::vector<double>& v, int w, int h, double sigma, bool iir = false) {
    if (sigma <= 0) return v;
    if (iir && sigma >= 3) {
        std::vector<double> o = v;
        const IirCascade c = iir_cascade(sigma);
        for (int y = 0; y < h; ++y) iir_line(o, size_t(y) * w, 1, size_t(w), c);
        for (int x = 0; x < w; ++x) iir_line(o, size_t(x), size_t(w), size_t(h), c);
        return o;
    }
    const std::vector<double> k = fir_kernel(sigma);
    const int r = int(k.size() / 2);
    const auto refl = [](int i, int n) { return i < 0 ? -i - 1 : i >= n ? 2 * n - 1 - i : i; };
    std::vector<double> t(v.size()), o(v.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double s = 0;
            for (int j = -r; j <= r; ++j) s += k[size_t(j + r)] * v[size_t(y) * w + size_t(refl(x + j, w))];
            t[size_t(y) * w + x] = s;
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double s = 0;
            for (int j = -r; j <= r; ++j) s += k[size_t(j + r)] * t[size_t(refl(y + j, h)) * w + x];
            o[size_t(y) * w + x] = s;
        }
    return o;
}

// GF(p; I, sigma, eps) of P18-R5 in double (var floored at 0 as the shader does)
std::vector<double> guided(const std::vector<double>& p, const std::vector<double>& I, int w, int h, double sigma, double eps,
                           bool iir = false) {
    const size_t n = p.size();
    std::vector<double> ip(n), ii(n);
    for (size_t i = 0; i < n; ++i) ip[i] = I[i] * p[i], ii[i] = I[i] * I[i];
    const std::vector<double> mi = gauss(I, w, h, sigma, iir), mp = gauss(p, w, h, sigma, iir), mip = gauss(ip, w, h, sigma, iir),
                              mii = gauss(ii, w, h, sigma, iir);
    std::vector<double> a(n), b(n);
    for (size_t i = 0; i < n; ++i) {
        const double var = std::max(mii[i] - mi[i] * mi[i], 0.0), cov = mip[i] - mi[i] * mp[i];
        a[i] = cov / (var + eps);
        b[i] = mp[i] - a[i] * mi[i];
    }
    const std::vector<double> ga = gauss(a, w, h, sigma, iir), gb = gauss(b, w, h, sigma, iir);
    std::vector<double> q(n);
    for (size_t i = 0; i < n; ++i) q[i] = ga[i] * I[i] + gb[i];
    return q;
}

// P18-R5 on an ACES picture (w*h*3), in double: the CPU reference of the scene stage's noise reduction (K0)
std::vector<double> nr_cpu(const std::vector<float>& in, int w, int h, const NrParams& p, bool iir = false) {
    const size_t n = size_t(w) * size_t(h);
    std::vector<double> s[3], y(n);
    for (int c = 0; c < 3; ++c) {
        s[c].resize(n);
        for (size_t i = 0; i < n; ++i) {
            const double x = in[i * 3 + size_t(c)];
            s[c][i] = std::copysign(std::sqrt(std::abs(x)), x);
        }
    }
    const auto luma = [&] {
        for (size_t i = 0; i < n; ++i) y[i] = (s[0][i] + s[1][i] + s[2][i]) / 3;
    };
    luma();
    if (p.color_sigma > 0) {   // colour first: the differences d_r, d_g guided by Y; d_b = -d_r - d_g
        std::vector<double> dr(n), dg(n);
        for (size_t i = 0; i < n; ++i) dr[i] = s[0][i] - y[i], dg[i] = s[1][i] - y[i];
        const std::vector<double> qr = guided(dr, y, w, h, p.color_sigma, p.color_eps, iir),
                                  qg = guided(dg, y, w, h, p.color_sigma, p.color_eps, iir);
        for (size_t i = 0; i < n; ++i) s[0][i] = y[i] + qr[i], s[1][i] = y[i] + qg[i], s[2][i] = y[i] - qr[i] - qg[i];
        luma();
    }
    if (p.luma_sigma > 0) {
        std::vector<double> yh = guided(y, y, w, h, p.luma_sigma, p.luma_eps, iir);
        if (p.luma_contrast > 0) {
            std::vector<double> d(n);
            for (size_t i = 0; i < n; ++i) d[i] = y[i] - yh[i];
            const std::vector<double> g = gauss(d, w, h, 2 * p.luma_sigma, iir);
            for (size_t i = 0; i < n; ++i) yh[i] += p.luma_contrast * g[i];
        }
        for (int c = 0; c < 3; ++c)
            for (size_t i = 0; i < n; ++i) s[c][i] = yh[i] + (s[c][i] - y[i]);
    }
    std::vector<double> out(n * 3);
    for (size_t i = 0; i < n; ++i)
        for (int c = 0; c < 3; ++c) out[i * 3 + size_t(c)] = std::copysign(s[c][i] * s[c][i], s[c][i]);
    return out;
}

// max |a - b| over the pixels at least `margin` px from every border of a w x h picture
template <class B>
double max_abs_inside(const std::vector<float>& a, const std::vector<B>& b, int w, int h, int margin) {
    double m = 0;
    for (int y = margin; y < h - margin; ++y)
        for (int x = margin; x < w - margin; ++x)
            for (int c = 0; c < 3; ++c) {
                const size_t i = (size_t(y) * w + x) * 3 + size_t(c);
                m = std::max(m, std::abs(double(a[i]) - double(b[i])));
            }
    return m;
}

// standard deviations of the square-root domain's Y, d_r and d_g over the rectangle [x0, x1) x [y0, y1) of a w-wide picture
Vec3 sqrt_stds(const std::vector<float>& v, int w, int x0, int x1, int y0, int y1) {
    double sum[3] = {}, sq[3] = {};
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            double s[3];
            for (int c = 0; c < 3; ++c) {
                const double t = v[(size_t(y) * w + x) * 3 + size_t(c)];
                s[c] = std::copysign(std::sqrt(std::abs(t)), t);
            }
            const double yy = (s[0] + s[1] + s[2]) / 3, q[3] = {yy, s[0] - yy, s[1] - yy};
            for (int k = 0; k < 3; ++k) sum[k] += q[k], sq[k] += q[k] * q[k];
        }
    const double n = double(x1 - x0) * (y1 - y0);
    Vec3 r;
    for (int k = 0; k < 3; ++k) r[size_t(k)] = std::sqrt(std::max(sq[k] / n - sum[k] / n * (sum[k] / n), 0.0));
    return r;
}

// the mean over the channels of each channel's standard deviation
double channel_std(const std::vector<float>& v) {
    double r = 0;
    for (int c = 0; c < 3; ++c) {
        double s = 0, q = 0;
        for (size_t i = size_t(c); i < v.size(); i += 3) s += v[i], q += double(v[i]) * v[i];
        const double n = double(v.size() / 3);
        r += std::sqrt(std::max(q / n - s / n * (s / n), 0.0)) / 3;
    }
    return r;
}

// ---- plan 18 task 4: Dehaze (P18-R6) ----
// The haze picture (w x h; 512 x 512 in most tests): J in 8 x 8 cells (cell (8x / w, 8y / h), 64 px at 512), one channel 0.01
// ((cx + cy) % 3), the other two from kHazeLevels; the haze light kSky; the top h / 8 rows (64) are sky (t = 0), below
// t(y) = 0.85 - 0.5 (y - h/8) / (h - 1 - h/8) (at 512: 0.85 - 0.5 (y - 64) / 447); I = J t + A (1 - t). haze false: J.
constexpr Vec3 kSky{0.75, 0.8, 0.85};
constexpr double kHazeLevels[8] = {0.1, 0.35, 0.6, 0.2, 0.5, 0.15, 0.45, 0.3};
std::vector<float> haze_picture(int w, int h, bool haze) {
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    const int sky = h / 8;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int cx = 8 * x / w, cy = 8 * y / h;
            const double t = !haze ? 1 : y < sky ? 0 : 0.85 - 0.5 * (y - sky) / (h - 1 - sky);
            for (int c = 0; c < 3; ++c) {
                const double j = c == (cx + cy) % 3 ? 0.01 : kHazeLevels[(cx + 3 * cy + c) % 8];
                v[(size_t(y) * w + x) * 3 + size_t(c)] = float(j * t + kSky[size_t(c)] * (1 - t));
            }
        }
    return v;
}

// P18-R6's transmission T of an ACES picture x (w*h*3) for the haze light a, in double: the dark channel min_c max(x_c, 0) / a_c
// over the (2r+1)^2 window clamped to the picture (r = dehaze_radius), t~ = 1 - omega D, the guided filter of t~ with the guide
// g = max(y.x, 0) / max(y.a, kHazeLightMin), sigma r and kHazeEps, clamped to [0, 1] and at least t0. iir: the GPU's own IIR (nr_cpu).
std::vector<double> haze_t_cpu(const std::vector<double>& x, int w, int h, Vec3 a, const Vec3& y_row, bool iir = false) {
    const int r = dehaze_radius(w, h);
    const size_t n = size_t(w) * size_t(h);
    std::vector<double> d(n), m(n), g(n), tt(n);
    for (size_t i = 0; i < n; ++i)
        d[i] = std::min({std::max(x[i * 3], 0.0) / a[0], std::max(x[i * 3 + 1], 0.0) / a[1], std::max(x[i * 3 + 2], 0.0) / a[2]});
    for (int y = 0; y < h; ++y)   // rows, then columns: the window's minimum
        for (int i = 0; i < w; ++i) {
            double v = d[size_t(y) * w + size_t(std::max(i - r, 0))];
            for (int j = std::max(i - r, 0); j <= std::min(i + r, w - 1); ++j) v = std::min(v, d[size_t(y) * w + j]);
            m[size_t(y) * w + i] = v;
        }
    for (int i = 0; i < h; ++i)
        for (int x0 = 0; x0 < w; ++x0) {
            double v = m[size_t(std::max(i - r, 0)) * w + x0];
            for (int j = std::max(i - r, 0); j <= std::min(i + r, h - 1); ++j) v = std::min(v, m[size_t(j) * w + x0]);
            d[size_t(i) * w + x0] = v;
        }
    const double ya = std::max(y_row[0] * a[0] + y_row[1] * a[1] + y_row[2] * a[2], kHazeLightMin);
    for (size_t i = 0; i < n; ++i) {
        g[i] = std::max(y_row[0] * x[i * 3] + y_row[1] * x[i * 3 + 1] + y_row[2] * x[i * 3 + 2], 0.0) / ya;
        tt[i] = 1 - kHazeOmega * d[i];
    }
    std::vector<double> t = guided(tt, g, w, h, r, kHazeEps, iir);
    for (double& v : t) v = std::max(std::clamp(v, 0.0, 1.0), kHazeT0);
    return t;
}

// x'_c = max(a_c + (x_c - a_c) T^(-amount / 100), 0) (P18-R6)
std::vector<double> haze_apply_cpu(const std::vector<double>& x, const std::vector<double>& t, Vec3 a, double amount) {
    std::vector<double> o(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        o[i] = std::max(a[i % 3] + (x[i] - a[i % 3]) * std::pow(t[i / 3], -amount / 100), 0.0);
    return o;
}

// a 512 x 512 picture's 64-px area average (8 x 8 boxes, double), as float: the CPU side of A's small picture
std::vector<float> small64(const std::vector<double>& x) {
    std::vector<float> s(64 * 64 * 3);
    for (int y = 0; y < 64; ++y)
        for (int x0 = 0; x0 < 64; ++x0)
            for (int c = 0; c < 3; ++c) {
                double t = 0;
                for (int j = 0; j < 64; ++j) t += x[(size_t(8 * y + j / 8) * 512 + size_t(8 * x0 + j % 8)) * 3 + size_t(c)];
                s[(size_t(y) * 64 + x0) * 3 + size_t(c)] = float(t / 64);
            }
    return s;
}

bool has_scope(const std::vector<gpu::ProfileRecord>& recs, const char* prefix) {
    return std::any_of(recs.begin(), recs.end(), [&](const gpu::ProfileRecord& r) { return r.label.starts_with(prefix); });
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

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> aces = scene_aces(baked);
            Pipeline p(ctx, baked);
            RenderSettings film;
            film.auto_exposure = false;
            RenderSettings none = film;
            none.film = "";
            const auto render = [&](const RenderSettings& s, bool taps, const std::vector<float>& in = {}) {
                p.configure(s);
                return p.render(in.empty() ? aces : in, kW, kH, taps, 0, nullptr, kAsShot);
            };
            const auto tap_of = [&](const RenderSettings& s, const char* name) {   // render(keep_taps)'s tap (zeros when missing)
                const Pipeline::Result r = render(s, true);
                const auto* t = tap(r, name);
                return t ? *t : std::vector<float>(aces.size());
            };
            // render_gpu of a fresh Pipeline (no cache): rgb_out
            const auto fresh = [&](const RenderSettings& s, const std::vector<float>& in) {
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(in, kW, kH, kAsShot);
                q.render_gpu();
                std::vector<float> out(in.size());
                q.read_output(out);
                return out;
            };
            const auto calibrated = [&](const SceneAdjust& a, const Mat3& m, const std::vector<float>& in) {   // as float
                const std::vector<double> d = per_pixel(in, [&](Vec3 x) { return apply_calibration(a, m, baked, x); });
                return std::vector<float>(d.begin(), d.end());
            };
            const Mat3 w4000 = wb_matrix(baked, kAsShot, cct_duv_to_xy(4000, 10 / kTintScale));

            // cal_gpu_cpu: three mixed settings, WB off, film None
            {
                SceneAdjust s1, s2, s3;
                s1.red_hue = 60, s1.green_saturation = -40, s1.shadows_tint = 30;
                s2.green_hue = -70, s2.blue_hue = 50, s2.red_saturation = 80, s2.shadows_tint = -50;
                s3.red_hue = -100, s3.green_hue = 100, s3.blue_hue = -30, s3.red_saturation = -20, s3.green_saturation = -100;
                s3.blue_saturation = 100, s3.shadows_tint = 100;
                int i = 0;
                for (const SceneAdjust& a : {s1, s2, s3}) {
                    RenderSettings s = none;
                    s.scene = a;
                    const Pipeline::Result r = render(s, true);
                    const Mat3 c = calibration_matrix(a, baked);
                    const auto* t = tap(r, "rgb_scene");
                    CHECK(t != nullptr);   // review M5: a missing tap must fail, not skip
                    if (t) {
                        const double rel = max_rel_pixel(*t, per_pixel(aces, [&](Vec3 x) { return apply_calibration(a, c, baked, x); }));
                        std::printf("cal_gpu_cpu: setting %d max rel %.3g (limit %.2g)\n", ++i, rel, kTapLimit);
                        CHECK(rel <= kTapLimit);
                    }
                    CHECK(has_timing(r, "scene_adjust"));
                }
            }

            // identity_bits: an identity scene (SceneAdjust{}, and Detail alone at 80) is today's render: no pass, timing or tap
            for (const RenderSettings& base : {film, none})
                for (const bool wb : {false, true}) {
                    RenderSettings s0 = base;
                    s0.wb_custom = wb;
                    s0.wb_temperature_k = 4000;
                    RenderSettings s1 = s0;
                    s1.scene.nr_luminance_detail = 80;
                    const std::vector<float> o0 = fresh(s0, aces), o1 = fresh(s1, aces);
                    bool same = o0.size() == o1.size() && std::memcmp(o0.data(), o1.data(), o0.size() * sizeof(float)) == 0;
                    for (const RenderSettings& s : {s0, s1}) {
                        const Pipeline::Result r = render(s, true);
                        CHECK(!has_timing(r, "scene_adjust") && r.taps.count("rgb_scene") == 0);
                        same = same && std::memcmp(r.rgb_out.data(), o0.data(), o0.size() * sizeof(float)) == 0;
                    }
                    std::printf("identity_bits: film %s wb %d same %d\n", base.film.empty() ? "none" : "portra", int(wb), int(same));
                    CHECK(same);
                }

            // k1_exposure: with Calibration on, an exposure change renders from K1 (no expose or scene_adjust GPU scope), bit
            // for bit a fresh Pipeline's render
            {
                RenderSettings s = film;
                s.scene.red_hue = 40, s.scene.shadows_tint = 30;
                p.configure(s);
                p.set_input(aces, kW, kH, kAsShot);
                ctx.set_profiling(true);
                ctx.take_profile();
                p.render_gpu();
                const auto scopes = [&](const char* prefix) {
                    bool any = false;
                    for (const auto& rec : ctx.take_profile()) any = any || rec.label.starts_with(prefix);
                    return any;
                };
                CHECK(scopes("scene_adjust/"));   // the first render ran the stage (the scope list is taken here)
                s.exposure_ev = 1.25;
                p.configure(s);
                p.render_gpu();
                std::vector<float> out(aces.size());
                bool expose = false, stage = false;
                for (const auto& rec : ctx.take_profile()) {
                    expose = expose || rec.label.starts_with("expose/");
                    stage = stage || rec.label.starts_with("scene_adjust/");
                }
                ctx.set_profiling(false);
                p.read_output(out);
                const std::vector<float> ref = fresh(s, aces);
                const bool same = std::memcmp(out.data(), ref.data(), out.size() * sizeof(float)) == 0;
                std::printf("k1_exposure: expose scope %d scene_adjust scope %d same %d\n", int(expose), int(stage), int(same));
                CHECK(!expose && !stage && same);
            }

            // wb_before_cal: W first, then Calibration (C . W), then the Shadows Tint on that
            SceneAdjust wc;
            wc.red_hue = 60, wc.shadows_tint = 40;
            RenderSettings swc = none;
            swc.wb_custom = true, swc.wb_temperature_k = 4000, swc.wb_tint = 10, swc.scene = wc;
            const Mat3 cwc = calibration_matrix(wc, baked);
            {
                const Pipeline::Result r = render(swc, true);
                const auto* t = tap(r, "rgb_scene");
                CHECK(t != nullptr);   // review M5: a missing tap must fail, not skip
                if (t) {
                    const double r1 = max_rel_pixel(*t, per_pixel(aces, [&](Vec3 x) { return apply_calibration(wc, cwc * w4000, baked, x); }));
                    const double r2 = max_rel_pixel(*t, per_pixel(aces, [&](Vec3 x) { return apply_calibration(wc, cwc, baked, w4000 * x); }));
                    const std::vector<double> cal_first =
                        per_pixel(aces, [&](Vec3 x) { return w4000 * apply_calibration(wc, cwc, baked, x); });
                    const double r3 = max_rel_pixel(*t, cal_first, dark_grey_px);
                    std::printf("wb_before_cal: vs C.W %.3g, vs C after W.x %.3g, vs W after Calibration (dark greys) %.3g\n", r1, r2, r3);
                    CHECK(r1 <= kTapLimit && r2 <= kTapLimit && r3 > 1e-3);
                }
            }

            // wb_full_path: the film render with WB and Calibration = the render of the CPU-calibrated input with both off (W once)
            {
                RenderSettings s = swc;
                s.film = film.film;
                RenderSettings off = s;
                off.wb_custom = false;
                off.scene = SceneAdjust{};
                const std::vector<float> out = fresh(s, aces);
                const double rel = max_rel_pixel(out, fresh(off, calibrated(wc, cwc * w4000, aces)));
                const bool same = out == fresh(off, tap_of(s, "rgb_scene"));
                std::printf("wb_full_path: max rel %.3g (limit %.2g), the stage's own result as input: same %d\n", rel, kFilmLimit, int(same));
                CHECK(rel <= kFilmLimit && same);
            }

            // before_gain: the scene stage is at gain 1: rgb_scene does not move with the exposure
            for (const RenderSettings& base : {film, none}) {
                RenderSettings s = base;
                s.scene.shadows_tint = 60, s.scene.red_hue = 30;
                const Pipeline::Result r0 = render(s, true);
                s.exposure_ev = 2;
                const Pipeline::Result r2 = render(s, true);
                const auto* t0 = tap(r0, "rgb_scene");
                const auto* t2 = tap(r2, "rgb_scene");
                const bool same = t0 && t2 && *t0 == *t2;
                std::printf("before_gain: film %s same %d\n", base.film.empty() ? "none" : "portra", int(same));
                CHECK(same);
            }

            // scene_curve_path: Scene Curve + Calibration = the Scene Curve alone on the CPU-calibrated input
            {
                CurveSet sc;
                for (const CurveChannel c : kCurveChannels) sc[c].points = {{0, 0}, {0.25, 0.2}, {0.75, 0.8}, {1, 1}};
                SceneAdjust a;
                a.red_hue = 40, a.shadows_tint = 30, a.blue_saturation = 50;
                RenderSettings s = film;
                s.scene_curve = sc;
                s.scene = a;
                RenderSettings off = s;
                off.scene = SceneAdjust{};
                const std::vector<float> out = fresh(s, aces);
                const double rel = max_rel_pixel(out, fresh(off, calibrated(a, calibration_matrix(a, baked), aces)));
                const bool same = out == fresh(off, tap_of(s, "rgb_scene"));
                std::printf("scene_curve_path: max rel %.3g (limit %.2g), the stage's own result as input: same %d\n", rel, kFilmLimit,
                            int(same));
                CHECK(rel <= kFilmLimit && same);
            }

            // film_none: Red Hue +60 changes the picture with no film; the grey ladder stays (C keeps a grey grey)
            {
                RenderSettings s = none;
                s.scene.red_hue = 60;
                const std::vector<float> on = fresh(s, aces), off = fresh(none, aces);
                const double grey = max_rel_pixel(on, off, grey_px), all = max_rel_pixel(on, off);
                std::printf("film_none: grey ladder max rel %.3g, whole picture %.3g\n", grey, all);
                CHECK(grey <= 1e-5 && all > 1e-2);
            }

            // ---- plan 18 task 3: noise reduction (P18-R5, R7) on the kN x kN halves ----
            const std::vector<float> noisy = halves(kN, kN, true);
            const auto render_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h) {   // render(keep_taps)
                p.configure(s);
                return p.render(in, w, h, true, 0, nullptr, kAsShot);
            };
            const auto fresh_n = [&](const RenderSettings& s, const std::vector<float>& in, int w, int h) {   // a fresh Pipeline's rgb_out
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(in, w, h, kAsShot);
                q.render_gpu();
                std::vector<float> out(in.size());
                q.read_output(out);
                return out;
            };
            const auto scene_tap = [&](const RenderSettings& s, const std::vector<float>& in) {
                const Pipeline::Result r = render_n(s, in, kN, kN);
                const auto* t = tap(r, "rgb_scene");
                return t ? *t : std::vector<float>(in.size());
            };
            const auto finite = [](const std::vector<float>& v) {
                return std::all_of(v.begin(), v.end(), [](float f) { return std::isfinite(f); });
            };

            // nr_reduces: L 60, C 60 (the rest default) on the flat parts more than 12 px from the edge and the border: the
            // square-root domain's Y and d_r, d_g keep at most half their standard deviation
            {
                RenderSettings s = none;
                s.scene.nr_luminance = 60, s.scene.nr_color = 60;
                const std::vector<float> out = scene_tap(s, noisy);
                double worst[3] = {};
                for (const auto [x0, x1] : {std::pair{13, 244}, std::pair{268, kN - 13}}) {
                    const Vec3 a = sqrt_stds(noisy, kN, x0, x1, 13, kN - 13), b = sqrt_stds(out, kN, x0, x1, 13, kN - 13);
                    for (int k = 0; k < 3; ++k) worst[k] = std::max(worst[k], b[size_t(k)] / a[size_t(k)]);
                }
                std::printf("nr_reduces: std out / in: Y %.3f, d_r %.3f, d_g %.3f (limit 0.5)\n", worst[0], worst[1], worst[2]);
                CHECK(worst[0] <= 0.5 && worst[1] <= 0.5 && worst[2] <= 0.5);

                // nr_edge: the column means' step at the edge keeps 0.95 of the clean 0.45
                const auto cols = [&](const std::vector<float>& v, int x0, int x1) {
                    double t = 0;
                    for (int y = 0; y < kN; ++y)
                        for (int x = x0; x <= x1; ++x)
                            for (int c = 0; c < 3; ++c) t += v[(size_t(y) * kN + x) * 3 + size_t(c)];
                    return t / (double(kN) * (x1 - x0 + 1) * 3);
                };
                const double step = cols(out, 256, 258) - cols(out, 253, 255);
                std::printf("nr_edge: step %.4f (at least %.4f)\n", step, 0.95 * 0.45);
                CHECK(step >= 0.95 * 0.45);
            }

            // nr_color_keeps_luma: L 0, C 100: each pixel's square-root domain Y stays within 1e-5 (the differences sum to 0)
            {
                RenderSettings s = none;
                s.scene.nr_color = 100;
                const std::vector<float> out = scene_tap(s, noisy);
                double worst = 0;
                for (size_t i = 0; i < out.size(); i += 3) {
                    double y0 = 0, y1 = 0;
                    for (size_t c = 0; c < 3; ++c) {
                        y0 += std::copysign(std::sqrt(std::abs(double(noisy[i + c]))), double(noisy[i + c])) / 3;
                        y1 += std::copysign(std::sqrt(std::abs(double(out[i + c]))), double(out[i + c])) / 3;
                    }
                    worst = std::max(worst, std::abs(y1 - y0));
                }
                std::printf("nr_color_keeps_luma: max |dY| %.3g (limit 1e-5)\n", worst);
                CHECK(worst <= 1e-5);
            }

            // nr_gpu_cpu: L 40 D 30 Ct 40, C 70 D 60 S 80 (WB and Calibration off): rgb_scene against nr_cpu at >= 4 sigma from the border
            SceneAdjust nr;
            nr.nr_luminance = 40, nr.nr_luminance_detail = 30, nr.nr_luminance_contrast = 40;
            nr.nr_color = 70, nr.nr_color_detail = 60, nr.nr_color_smoothness = 80;
            const NrParams np = nr_params(nr, 1);
            const int margin = int(std::ceil(4 * std::max({np.color_sigma, np.luma_sigma, 2 * np.luma_sigma})));
            const std::vector<double> nr_ref = nr_cpu(noisy, kN, kN, np), nr_iir = nr_cpu(noisy, kN, kN, np, true);
            {
                RenderSettings s = none;
                s.scene = nr;
                const std::vector<float> t = scene_tap(s, noisy);
                const double d = max_abs_inside(t, nr_ref, kN, kN, margin), m = max_abs_inside(t, nr_iir, kN, kN, margin);
                std::printf("nr_gpu_cpu: sigma L %.3g C %.3g, max |GPU - CPU| at >= %d px: exact Gaussian %.3g (limit %.2g), the GPU's IIR "
                            "%.3g (limit %.2g)\n",
                            np.luma_sigma, np.color_sigma, margin, d, kNrLimit, m, kNrModelLimit);
                CHECK(d <= kNrLimit && m <= kNrModelLimit);
            }

            // nr_before_wb: the same NR with wb_custom 4000 K and Red Hue +40: rgb_scene = apply_calibration(a, C . W, b, NR(x))
            {
                RenderSettings s = none;
                s.scene = nr;
                s.scene.red_hue = 40;
                s.wb_custom = true, s.wb_temperature_k = 4000, s.wb_tint = 0;
                const Mat3 w = wb_matrix(baked, kAsShot, cct_duv_to_xy(4000, 0));
                const Mat3 cw = calibration_matrix(s.scene, baked) * w;
                const auto calw = [&](const std::vector<double>& v) {   // apply_calibration(a, C . W, b, .) of each pixel
                    std::vector<double> r(v.size());
                    for (size_t i = 0; i < v.size(); i += 3) {
                        const Vec3 q = apply_calibration(s.scene, cw, baked, Vec3{v[i], v[i + 1], v[i + 2]});
                        for (size_t c = 0; c < 3; ++c) r[i + c] = q[c];
                    }
                    return r;
                };
                // the other order (W and Calibration first, then the NR), with the GPU's IIR as the model below
                const std::vector<double> cal = per_pixel(noisy, [&](Vec3 x) { return apply_calibration(s.scene, cw, baked, x); });
                const std::vector<double> other = nr_cpu(std::vector<float>(cal.begin(), cal.end()), kN, kN, np, true);
                const std::vector<float> t = scene_tap(s, noisy);
                const double d = max_abs_inside(t, calw(nr_ref), kN, kN, margin), m = max_abs_inside(t, calw(nr_iir), kN, kN, margin),
                             o = max_abs_inside(t, other, kN, kN, margin);
                std::printf("nr_before_wb: max |GPU - CalW(NR(x))|: exact Gaussian %.3g (limit %.2g), the GPU's IIR %.3g (limit %.2g); "
                            "vs NR(CalW(x)) %.3g\n",
                            d, kNrLimit, m, kNrModelLimit, o);
                CHECK(d <= kNrLimit && m <= kNrModelLimit && o > 100 * kNrModelLimit);
            }

            // nr_preview_sigma: a set_input_downscaled(.., 256) pipeline (k = 2) renders with sigma / 2: its film None output equals the
            // NR-off render of nr_cpu(sigma / 2) of the 2x2 average (the downscale's), within kNrPreviewLimit
            {
                RenderSettings s = none;
                s.scene = nr;
                Pipeline full(ctx, baked), pv(ctx, baked);
                full.configure(s);
                full.set_input(noisy, kN, kN, kAsShot);
                pv.configure(s);
                pv.set_input_downscaled(full, kN / 2);
                pv.render_gpu();
                const int h2 = kN / 2;
                std::vector<float> out(size_t(h2) * h2 * 3), small(out.size());
                pv.read_output(out);
                for (int y = 0; y < h2; ++y)
                    for (int x = 0; x < h2; ++x)
                        for (int c = 0; c < 3; ++c) {
                            double t = 0;
                            for (int j = 0; j < 4; ++j) t += noisy[(size_t(2 * y + j / 2) * kN + 2 * x + j % 2) * 3 + size_t(c)];
                            small[(size_t(y) * h2 + x) * 3 + size_t(c)] = float(t / 4);
                        }
                RenderSettings off = s;
                off.scene = SceneAdjust{};
                const NrParams half = nr_params(nr, 2), whole = nr_params(nr, 1);
                const int m2 = int(std::ceil(4 * std::max({half.color_sigma, 2 * half.luma_sigma})));
                const auto via_cpu = [&](const NrParams& q) {
                    const std::vector<double> r = nr_cpu(small, h2, h2, q);
                    return fresh_n(off, std::vector<float>(r.begin(), r.end()), h2, h2);
                };
                const double d = max_abs_inside(out, via_cpu(half), h2, h2, m2), o = max_abs_inside(out, via_cpu(whole), h2, h2, m2);
                std::printf("nr_preview_sigma: sigma L %.3g C %.3g, max |out - sigma/2 ref| %.3g (limit %.2g), vs the sigma ref %.3g\n",
                            half.luma_sigma, half.color_sigma, d, kNrPreviewLimit, o);
                CHECK(d <= kNrPreviewLimit && o > 4 * kNrPreviewLimit);
            }

            // nr_idle_fields: with nr_luminance 0 (colour on), Luminance Detail alone renders from K2: no develop or scene stage scope
            {
                RenderSettings s = film;
                s.scene.nr_color = 60;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(noisy, kN, kN, kAsShot);
                ctx.set_profiling(true);
                ctx.take_profile();
                q.render_gpu();
                const bool first = has_scope(ctx.take_profile(), "scene_nr/");
                s.scene.nr_luminance_detail = 80;
                q.configure(s);
                q.render_gpu();
                const auto recs = ctx.take_profile();
                ctx.set_profiling(false);
                const bool develop = has_scope(recs, "develop/"), stage = has_scope(recs, "scene_adjust/") || has_scope(recs, "scene_nr/");
                std::printf("nr_idle_fields: first render scene_nr %d; Detail alone: develop %d scene stage %d\n", int(first), int(develop),
                            int(stage));
                CHECK(first && !develop && !stage);
            }

            // nr_grain: Portra / Endura, grain on (seed 0)
            {
                RenderSettings s = film, son = film;
                son.scene.nr_luminance = 100, son.scene.nr_color = 100;
                const std::vector<float> flat = halves(kN, kN, false, 0.18, 0.18), flat_noisy = halves(kN, kN, true, 0.18, 0.18);
                const std::vector<float> off = fresh_n(s, flat, kN, kN), on = fresh_n(son, flat, kN, kN);
                double d = 0;
                for (size_t i = 0; i < on.size(); ++i) d = std::max(d, std::abs(double(on[i]) - off[i]));
                const double g = channel_std(off), n_on = channel_std(fresh_n(son, flat_noisy, kN, kN)),
                             n_off = channel_std(fresh_n(s, flat_noisy, kN, kN));
                std::printf("nr_grain: (a) flat 0.18 on vs off max %.3g (limit 1e-3); (b) std grain %.5f, noisy + NR %.5f, noisy %.5f\n", d, g,
                            n_on, n_off);
                CHECK(d <= 1e-3);
                CHECK(n_on >= 0.9 * g && n_on < n_off);
            }

            // nr_negatives: a 64 x 64 block and single pixels at -0.02 (grey, and one colour) in the noisy halves: L = C = 100 gives
            // no NaN or Inf, and the block's inside (12 px from its sides) stays negative in every channel
            {
                std::vector<float> in = noisy;
                const auto put = [&](int x, int y, Vec3 v) {
                    for (int c = 0; c < 3; ++c) in[(size_t(y) * kN + x) * 3 + size_t(c)] = float(v[size_t(c)]);
                };
                for (int y = 64; y < 128; ++y)
                    for (int x = 64; x < 128; ++x) put(x, y, {-0.02, -0.02, -0.02});
                for (int i = 0; i < 16; ++i) put(300 + 7 * i, 200 + 5 * i, i % 2 ? Vec3{-0.02, -0.02, -0.02} : Vec3{-0.02, 0.1, 0.05});
                RenderSettings s = none;
                s.scene.nr_luminance = 100, s.scene.nr_color = 100;
                const std::vector<float> out = scene_tap(s, in);
                bool negative = true;
                for (int y = 76; y < 116; ++y)
                    for (int x = 76; x < 116; ++x)
                        for (int c = 0; c < 3; ++c) negative = negative && out[(size_t(y) * kN + x) * 3 + size_t(c)] < 0;
                const bool ok = finite(out), out_ok = finite(fresh_n(s, in, kN, kN));
                std::printf("nr_negatives: finite tap %d rgb_out %d, block inside negative %d\n", int(ok), int(out_ok), int(negative));
                CHECK(ok && out_ok && negative);
            }

            // nr_film_none: L 60 changes the film None picture
            {
                RenderSettings s = none;
                s.scene.nr_luminance = 60;
                double d = 0;
                const std::vector<float> on = fresh_n(s, noisy, kN, kN), off = fresh_n(none, noisy, kN, kN);
                for (size_t i = 0; i < on.size(); ++i) d = std::max(d, std::abs(double(on[i]) - off[i]));
                std::printf("nr_film_none: max change %.3g\n", d);
                CHECK(d > 1e-2);
            }

            // k0_wb, k0_cal: after an L 60 render, a WB-only and then a Red-Hue-only change run no noise reduction (K0 hit, CALIBRATE
            // only) and give a fresh Pipeline's bits
            {
                RenderSettings s = film;
                s.scene.nr_luminance = 60;
                s.wb_custom = true, s.wb_temperature_k = 5000;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(noisy, kN, kN, kAsShot);
                ctx.set_profiling(true);
                ctx.take_profile();
                q.render_gpu();
                const bool first = has_scope(ctx.take_profile(), "scene_nr/");
                const auto step = [&](const char* name, const RenderSettings& t) {
                    q.configure(t);
                    q.render_gpu();
                    const auto recs = ctx.take_profile();
                    std::vector<float> out(noisy.size());
                    q.read_output(out);
                    const bool nr_ran = has_scope(recs, "scene_nr/"), cal = has_scope(recs, "scene_adjust/");
                    const bool same = out == fresh_n(t, noisy, kN, kN);
                    ctx.take_profile();   // drop the fresh Pipeline's scopes
                    std::printf("%s: first render scene_nr %d; then scene_nr %d scene_adjust %d, same as a fresh Pipeline %d\n", name,
                                int(first), int(nr_ran), int(cal), int(same));
                    CHECK(first && !nr_ran && cal && same);
                };
                s.wb_temperature_k = 4000;
                step("k0_wb", s);
                s.scene.red_hue = 40;
                step("k0_cal", s);
                ctx.set_profiling(false);
            }

            // k0_release: an L 0 render after an L 60 render frees K0 (owner Q3: only while it is on)
            {
                RenderSettings s = film;
                s.scene.nr_luminance = 60;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(noisy, kN, kN, kAsShot);
                q.render_gpu();
                const uint64_t on = ctx.counters().device_bytes;
                s.scene.nr_luminance = 0;
                q.configure(s);
                q.render_gpu();
                const uint64_t off = ctx.counters().device_bytes;
                std::printf("k0_release: device_bytes %llu -> %llu (freed %lld, K0 %d)\n", (unsigned long long)on, (unsigned long long)off,
                            (long long)(on - off), kN * kN * 12);
                CHECK(on - off == uint64_t(kN) * kN * 12);
            }

            // ---- plan 18 task 4: Dehaze (P18-R6, R7) on the kN x kN haze picture, WB and Calibration off unless said ----
            const std::vector<float> hazy = haze_picture(kN, kN, true), clear = haze_picture(kN, kN, false);
            const Vec3 y_row{baked.aces.rgb_to_xyz.m[1][0], baked.aces.rgb_to_xyz.m[1][1], baked.aces.rgb_to_xyz.m[1][2]};
            const auto dehazed = [&](const std::vector<float>& in, double amount) {   // film None's rgb_scene at this amount
                RenderSettings s = none;
                s.scene.dehaze = amount;
                return scene_tap(s, in);
            };
            const auto mean_abs = [](const std::vector<float>& a, const auto& b, size_t first = 0) {   // mean |a - b| from value first
                double t = 0;
                for (size_t i = first; i < a.size(); ++i) t += std::abs(double(a[i]) - double(b[i]));
                return t / double(a.size() - first);
            };

            // haze_uniform: a picture of one colour stays itself at any amount (A is that colour). Measured 8.94e-7 (2026-12-08): A
            // comes from the GPU's float area average, an ulp from 0.3f, and T is its floor 0.1, so 100 multiplies that ulp by 10.
            // Limit 4e-6 (the measured value, 4x and a little more): ruling T4-R1, 2026-12-08 (it was 1e-6; the cause is that ulp, not the stage).
            {
                const std::vector<float> flat(size_t(kN) * kN * 3, 0.3f);
                double worst = 0;
                for (const double amount : {-100.0, -50.0, 50.0, 100.0}) worst = std::max(worst, max_rel_pixel(dehazed(flat, amount), flat));
                std::printf("haze_uniform: max rel %.3g (limit 4e-6)\n", worst);
                CHECK(worst <= 4e-6);
            }

            // haze_clear: J alone (no haze) at 100 moves little: mean |out - J| / mean J <= 0.05
            {
                const std::vector<float> out = dehazed(clear, 100);
                double mj = 0;
                for (const float v : clear) mj += v;
                const double ratio = mean_abs(out, clear) / (mj / double(clear.size()));
                std::printf("haze_clear: mean |out - J| / mean J %.4f (limit 0.05)\n", ratio);
                CHECK(ratio <= 0.05);
            }

            // haze_recovers: I at 100 comes near J: mean |out - J| <= 0.35 mean |I - J| below the 64 sky rows
            const Pipeline::Result hr = render_n([&] {
                RenderSettings s = none;
                s.scene.dehaze = 100;
                return s;
            }(), hazy, kN, kN);
            {
                const size_t below = size_t(kN) * 64 * 3;
                const auto* t = tap(hr, "rgb_scene");
                const double d = t ? mean_abs(*t, clear, below) : 1, i = mean_abs(hazy, clear, below);
                std::printf("haze_recovers: mean |out - J| %.4f, mean |I - J| %.4f, ratio %.3f (limit 0.35)\n", d, i, d / i);
                CHECK(d <= 0.35 * i);
                CHECK(has_timing(hr, "scene_haze") && has_timing(hr, "scene_adjust"));
            }

            // haze_light_value: A of that render is the sky's within 0.02 a channel
            {
                const std::optional<Vec3> a = p.last_haze_light();
                std::printf("haze_light_value: A (%.5f, %.5f, %.5f)\n", a ? (*a)[0] : -1, a ? (*a)[1] : -1, a ? (*a)[2] : -1);
                CHECK(a && std::abs((*a)[0] - kSky[0]) <= 0.02 && std::abs((*a)[1] - kSky[1]) <= 0.02 && std::abs((*a)[2] - kSky[2]) <= 0.02);
            }

            // haze_adds: I at -100 moves towards A: mean |out - A| < mean |I - A|
            {
                const std::vector<float> out = dehazed(hazy, -100);
                std::vector<double> sky(hazy.size());
                for (size_t i = 0; i < sky.size(); ++i) sky[i] = kSky[i % 3];
                const double o = mean_abs(out, sky), i = mean_abs(hazy, sky);
                std::printf("haze_adds: mean |out - A| %.4f < mean |I - A| %.4f\n", o, i);
                CHECK(o < i);
            }

            // haze_light_wb: with WB 4000 K and Red Hue +40, A is haze_light of the 64-px average after apply_calibration(a, C . W, b, .)
            RenderSettings swb = none;
            swb.wb_custom = true, swb.wb_temperature_k = 4000, swb.wb_tint = 0;
            swb.scene.red_hue = 40, swb.scene.dehaze = 60;
            const Mat3 cw = calibration_matrix(swb.scene, baked) * wb_matrix(baked, kAsShot, cct_duv_to_xy(4000, 0));
            const std::vector<double> hazy_d(hazy.begin(), hazy.end());
            {
                render_n(swb, hazy, kN, kN);
                const std::optional<Vec3> a = p.last_haze_light();
                std::vector<float> sm = small64(hazy_d);
                for (size_t i = 0; i < sm.size(); i += 3) {
                    const Vec3 v = apply_calibration(swb.scene, cw, baked, Vec3{sm[i], sm[i + 1], sm[i + 2]});
                    for (size_t c = 0; c < 3; ++c) sm[i + c] = float(v[c]);
                }
                const Vec3 ref = haze_light(sm, 64, 64);
                double d = a ? 0 : 1;
                for (size_t c = 0; a && c < 3; ++c) d = std::max(d, std::abs((*a)[c] - ref[c]));
                std::printf("haze_light_wb: A (%.6f, %.6f, %.6f), max |A - CPU| %.3g (limit 1e-6)\n", ref[0], ref[1], ref[2], d);
                CHECK(d <= 1e-6);
            }

            // haze_gpu_cpu: +-60 (and +60 with WB 4000 K + Red Hue +40): rgb_scene against P18-R6 in double (A = last_haze_light()) at
            // >= 4 sigma (sigma = r) from the border, against exact Gaussians and against the GPU's own IIR
            {
                const int margin = 4 * dehaze_radius(kN, kN);
                int i = 0;
                for (const auto [wb, amount] : {std::pair{false, 60.0}, std::pair{false, -60.0}, std::pair{true, 60.0}}) {
                    RenderSettings s = wb ? swb : none;
                    s.scene.dehaze = amount;
                    const Pipeline::Result r = render_n(s, hazy, kN, kN);
                    const Vec3 a = p.last_haze_light().value_or(Vec3{1, 1, 1});
                    const std::vector<double> x =
                        wb ? per_pixel(hazy, [&](Vec3 v) { return apply_calibration(s.scene, cw, baked, v); }) : hazy_d;
                    const std::vector<double> exact = haze_apply_cpu(x, haze_t_cpu(x, kN, kN, a, y_row), a, amount),
                                              model = haze_apply_cpu(x, haze_t_cpu(x, kN, kN, a, y_row, true), a, amount);
                    const auto* t = tap(r, "rgb_scene");
                    const double d = t ? max_abs_inside(*t, exact, kN, kN, margin) : 1,
                                 m = t ? max_abs_inside(*t, model, kN, kN, margin) : 1;
                    std::printf("haze_gpu_cpu: case %d (dehaze %+.0f%s) max |GPU - CPU| at >= %d px: exact Gaussian %.3g (limit %.2g), "
                                "the GPU's IIR %.3g (limit %.2g)\n",
                                ++i, amount, wb ? ", WB 4000 K, Red Hue +40" : "", margin, d, kHazeLimit, m, kHazeModelLimit);
                    CHECK(d <= kHazeLimit && m <= kHazeModelLimit);
                }
            }

            // haze_scale (Lightroom's after-exposure place, P18-R6): in double, dehaze(g x) with A from g x = g dehaze(x) (g = 4, 1/8);
            // on the GPU rgb_scene does not move with the exposure (gain 1)
            {
                const auto dh = [&](double g) {   // dehaze 60 of g x with A from g x (the GPU's IIR: the property is the formula's)
                    std::vector<double> x = hazy_d;
                    for (double& v : x) v *= g;
                    std::vector<double> sx(x.begin(), x.end());
                    const Vec3 a = haze_light(small64(sx), 64, 64);
                    return haze_apply_cpu(x, haze_t_cpu(x, kN, kN, a, y_row, true), a, 60);
                };
                const std::vector<double> one = dh(1);
                double worst = 0;
                for (const double g : {4.0, 0.125}) {
                    const std::vector<double> o = dh(g);
                    for (size_t i = 0; i < o.size(); i += 3) {
                        const double scale = g * std::max({std::abs(one[i]), std::abs(one[i + 1]), std::abs(one[i + 2])});
                        for (size_t c = 0; c < 3; ++c)
                            if (scale > 0) worst = std::max(worst, std::abs(o[i + c] - g * one[i + c]) / scale);
                    }
                }
                RenderSettings s = film;
                s.scene.dehaze = 60;
                const std::vector<float> t0 = scene_tap(s, hazy);
                s.exposure_ev = 2;
                const bool same = t0 == scene_tap(s, hazy);
                std::printf("haze_scale: CPU max rel %.3g (limit 1e-9); GPU rgb_scene at exposure 0 and +2 same %d\n", worst, int(same));
                CHECK(worst <= 1e-9 && same);
            }

            // haze_preview: a 2048 x 1365 haze picture and its set_input_downscaled(.., 600) preview get A within 1e-3 (relative)
            {
                constexpr int bw = 2048, bh = 1365;
                RenderSettings s = none;
                s.scene.dehaze = 50;
                Pipeline full(ctx, baked), pv(ctx, baked);
                full.configure(s);
                full.set_input(haze_picture(bw, bh, true), bw, bh, kAsShot);
                full.render_gpu();
                pv.configure(s);
                pv.set_input_downscaled(full, 600);
                pv.render_gpu();
                const std::optional<Vec3> a = full.last_haze_light(), b = pv.last_haze_light();
                double d = a && b ? 0 : 1;
                for (size_t c = 0; a && b && c < 3; ++c) d = std::max(d, std::abs((*b)[c] / (*a)[c] - 1));
                std::printf("haze_preview: max rel |A preview / A full - 1| %.3g (limit 1e-3)\n", d);
                CHECK(d <= 1e-3);
            }

            // haze_cache (KT): after a dehaze 30 render, a dehaze 60 render computes no T (no scene_haze scope), submits once (no
            // read-back) and gives a fresh Pipeline's bits; then a WB change computes T again but no noise reduction (only KT falls);
            // the first Dehaze render of a new input submits at least twice (A's read-back, then the render)
            {
                RenderSettings s = film;
                s.scene.nr_luminance = 60, s.scene.dehaze = 30;
                s.wb_custom = true, s.wb_temperature_k = 5000;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(hazy, kN, kN, kAsShot);
                ctx.set_profiling(true);
                ctx.take_profile();
                const auto run = [&](const RenderSettings& t) {   // render_gpu: (submits, T computed, NR ran)
                    q.configure(t);
                    const uint64_t before = ctx.counters().submits;
                    q.render_gpu();
                    const uint64_t subs = ctx.counters().submits - before;
                    const auto recs = ctx.take_profile();
                    return std::tuple{subs, has_scope(recs, "scene_haze/"), has_scope(recs, "scene_nr/")};
                };
                const auto [s1, h1, n1] = run(s);
                s.scene.dehaze = 60;
                const auto [s2, h2, n2] = run(s);
                std::vector<float> out(hazy.size());
                q.read_output(out);
                ctx.set_profiling(false);
                const bool same = out == fresh_n(s, hazy, kN, kN);
                ctx.set_profiling(true);
                s.wb_temperature_k = 4000;
                const auto [s3, h3, n3] = run(s);
                ctx.set_profiling(false);
                std::printf("haze_cache: first render submits %llu T %d; dehaze 60: submits %llu T %d same %d; WB 4000: T %d NR %d\n",
                            (unsigned long long)s1, int(h1), (unsigned long long)s2, int(h2), int(same), int(h3), int(n3));
                CHECK(s1 >= 2 && h1 && n1);
                CHECK((kMac || s2 == 1) && !h2 && !n2 && same);   // a profiled Mac submits every command
                CHECK(h3 && !n3);
            }

            // kt_release: a dehaze 0 render after a dehaze 30 render frees KT (owner Q3)
            {
                RenderSettings s = film;
                s.scene.dehaze = 30;
                Pipeline q(ctx, baked);
                q.configure(s);
                q.set_input(hazy, kN, kN, kAsShot);
                q.render_gpu();
                const uint64_t on = ctx.counters().device_bytes;
                s.scene.dehaze = 0;
                q.configure(s);
                q.render_gpu();
                const uint64_t off = ctx.counters().device_bytes;
                std::printf("kt_release: device_bytes %llu -> %llu (freed %lld, KT %d)\n", (unsigned long long)on, (unsigned long long)off,
                            (long long)(on - off), kN * kN * 4);
                CHECK(on - off == uint64_t(kN) * kN * 4);
            }

            // cache_new_input (Review Focus 3): with the noise reduction and Dehaze on, inputs P, Q, P in turn on one Pipeline each
            // give a fresh Pipeline's bits (K0, KT and A are not the previous input's)
            {
                RenderSettings s = film;
                s.scene.nr_luminance = 40, s.scene.nr_color = 40, s.scene.dehaze = 40;
                Pipeline q(ctx, baked);
                q.configure(s);
                bool all = true;
                for (const std::vector<float>* in : {&hazy, &noisy, &hazy}) {
                    q.set_input(*in, kN, kN, kAsShot);
                    q.render_gpu();
                    std::vector<float> out(in->size());
                    q.read_output(out);
                    all = all && out == fresh_n(s, *in, kN, kN);
                }
                std::printf("cache_new_input: P, Q, P same as fresh Pipelines %d\n", int(all));
                CHECK(all);
            }

            // haze_negatives: a block and single pixels at -0.02 in I: at +-100 every rgb_scene value is >= 0 and finite, rgb_out finite
            {
                std::vector<float> in = hazy;
                const auto put = [&](int x, int y, Vec3 v) {
                    for (int c = 0; c < 3; ++c) in[(size_t(y) * kN + x) * 3 + size_t(c)] = float(v[size_t(c)]);
                };
                for (int y = 200; y < 264; ++y)
                    for (int x = 64; x < 128; ++x) put(x, y, {-0.02, -0.02, -0.02});
                for (int i = 0; i < 16; ++i) put(300 + 7 * i, 200 + 5 * i, i % 2 ? Vec3{-0.02, -0.02, -0.02} : Vec3{-0.02, 0.1, 0.05});
                bool ok = true;
                for (const double amount : {100.0, -100.0}) {
                    const std::vector<float> out = dehazed(in, amount);
                    ok = ok && finite(out) && std::all_of(out.begin(), out.end(), [](float v) { return v >= 0; });
                    RenderSettings s = none;
                    s.scene.dehaze = amount;
                    ok = ok && finite(fresh_n(s, in, kN, kN));
                }
                std::printf("haze_negatives: all >= 0 and finite %d\n", int(ok));
                CHECK(ok);
            }

            // tiny_sizes (Review Focus 2): 1x1, 2x3, 7x5, 3x64 with Calibration, the noise reduction and Dehaze all on render to finite
            // values, film None and Portra
            {
                bool ok = true;
                for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{7, 5}, std::pair{3, 64}})
                    for (const RenderSettings& base : {none, film}) {
                        RenderSettings s = base;
                        s.scene.red_hue = 40, s.scene.shadows_tint = 20, s.scene.nr_luminance = 60, s.scene.nr_color = 60;
                        s.scene.dehaze = 50;
                        const bool f = finite(fresh_n(s, halves(w, h, true), w, h));
                        if (!f) std::printf("tiny_sizes: %dx%d film %s not finite\n", w, h, base.film.empty() ? "none" : "portra");
                        ok = ok && f;
                    }
                std::printf("tiny_sizes: all finite %d\n", int(ok));
                CHECK(ok);
            }

            // ---- plan 18 task 5b: the drag approximation (P18-R13): with set_drag_lite(true) render_gpu computes a missed noise
            // reduction or T with the fast guided filter on a kDragLiteScale times smaller grid, its cache entries marked lite ----
            // S: the noise reduction, Dehaze, Calibration and WB all on, on the haze picture
            RenderSettings lite_s = film;
            lite_s.scene.nr_luminance = 40, lite_s.scene.nr_color = 40, lite_s.scene.nr_luminance_contrast = 30;
            lite_s.scene.dehaze = 40, lite_s.scene.red_hue = 20;
            lite_s.wb_custom = true, lite_s.wb_temperature_k = 5000;

            // lite_exact_after (Review Focus 7): three lite renders (Luminance changed, then WB changed, then S), then S with the lite off on
            // the same Pipeline computes the noise reduction and T again (scene_nr and scene_haze scopes: no lite entry used) and gives a
            // fresh Pipeline's bits. (render_gpu has no timings_ms: its GPU scopes have the same names.)
            {
                Pipeline q(ctx, baked);
                q.configure(lite_s);
                q.set_input(hazy, kN, kN, kAsShot);
                q.set_drag_lite(true);
                ctx.set_profiling(true);
                ctx.take_profile();
                RenderSettings t = lite_s;
                t.scene.nr_luminance = 50;
                q.configure(t);
                q.render_gpu();
                const bool lite_ran = has_scope(ctx.take_profile(), "scene_nr/downscale");   // the statistics' input reduced
                t = lite_s;
                t.wb_temperature_k = 4600;
                q.configure(t);
                q.render_gpu();
                q.configure(lite_s);
                q.render_gpu();
                ctx.take_profile();
                q.set_drag_lite(false);
                q.render_gpu();
                const auto recs = ctx.take_profile();
                ctx.set_profiling(false);
                std::vector<float> out(hazy.size());
                q.read_output(out);
                const bool nr = has_scope(recs, "scene_nr/"), haze = has_scope(recs, "scene_haze/");
                const bool same = out == fresh_n(lite_s, hazy, kN, kN);
                std::printf("lite_exact_after: lite ran %d; exact render scene_nr %d scene_haze %d, same as a fresh Pipeline %d\n",
                            int(lite_ran), int(nr), int(haze), int(same));
                CHECK(!lite_ran && nr && haze && same);   // owner 2026-12-29: a drag frame is exact, no smaller grid
            }

            // lite_render_exact: render() ignores set_drag_lite: rgb_scene (keep_taps) and rgb_out (no taps, the cache path) are the bits
            // of the same renders with it off
            {
                p.set_drag_lite(true);
                const Pipeline::Result r1 = render_n(lite_s, hazy, kN, kN);
                const std::vector<float> o1 = p.render(hazy, kN, kN, false, 0, nullptr, kAsShot).rgb_out;
                p.set_drag_lite(false);
                const Pipeline::Result r0 = render_n(lite_s, hazy, kN, kN);
                const std::vector<float> o0 = p.render(hazy, kN, kN, false, 0, nullptr, kAsShot).rgb_out;
                const auto* t1 = tap(r1, "rgb_scene");
                const auto* t0 = tap(r0, "rgb_scene");
                const bool same = t1 && t0 && *t1 == *t0 && o1 == o0;
                std::printf("lite_render_exact: rgb_scene and rgb_out same with the lite on %d\n", int(same));
                CHECK(same);
            }

            // lite_k1: after an exact render filled K0, KT and K1, a lite render that changes only the exposure runs from K1 (no expose,
            // scene_adjust, scene_nr or scene_haze scope: exact entries serve lite renders too) and gives a fresh Pipeline's bits
            {
                Pipeline q(ctx, baked);
                q.configure(lite_s);
                q.set_input(hazy, kN, kN, kAsShot);
                q.render_gpu();
                q.set_drag_lite(true);
                RenderSettings t = lite_s;
                t.exposure_ev = 0.5;
                q.configure(t);
                ctx.set_profiling(true);
                ctx.take_profile();
                q.render_gpu();
                const auto recs = ctx.take_profile();
                ctx.set_profiling(false);
                std::vector<float> out(hazy.size());
                q.read_output(out);
                const bool scene = has_scope(recs, "expose/") || has_scope(recs, "scene_adjust/") || has_scope(recs, "scene_nr/") ||
                                   has_scope(recs, "scene_haze/");
                const bool same = out == fresh_n(t, hazy, kN, kN);
                std::printf("lite_k1: exposure-only lite render ran expose or the scene stage %d, same as a fresh Pipeline %d\n",
                            int(scene), int(same));
                CHECK(!scene && same);
            }

            // lite_close: a drag frame of S equals the exact render bit for bit (owner 2026-12-29: quality before drag speed, kDragLiteScale 1), and the GPU memory
            // the lite renders add (none).
            {
                Pipeline q(ctx, baked);
                q.configure(lite_s);
                q.set_input(hazy, kN, kN, kAsShot);
                q.render_gpu();   // every buffer of the exact path
                const uint64_t bytes = ctx.counters().device_bytes;
                ctx.reset_peaks();
                q.set_drag_lite(true);
                RenderSettings t = lite_s;
                t.scene.nr_luminance = 50;   // K0 and KT miss: computed lite
                q.configure(t);
                q.render_gpu();
                q.configure(lite_s);
                q.render_gpu();
                const int64_t grew = int64_t(ctx.counters().device_peak) - int64_t(bytes);
                std::vector<float> out(hazy.size());
                q.read_output(out);
                const std::vector<float> exact = fresh_n(lite_s, hazy, kN, kN);
                double sum = 0, mx = 0;
                size_t at = 0;
                std::vector<double> diffs(out.size());
                for (size_t i = 0; i < out.size(); ++i) {
                    const double d = std::abs(double(out[i]) - double(exact[i]));
                    diffs[i] = d;
                    sum += d;
                    if (d > mx) mx = d, at = i;
                }
                const double mean = sum / double(out.size());
                const size_t p999_at = out.size() - 1 - out.size() / 1000;   // the 99.9th percentile: the max alone is a handful of corner pixels
                std::nth_element(diffs.begin(), diffs.begin() + std::ptrdiff_t(p999_at), diffs.end());
                const double p999 = diffs[p999_at];
                std::printf("lite_close: mean |lite - exact| %.3g, p99.9 %.3g, max %.3g at x %zu y %zu, memory grew %lld\n",
                            mean, p999, mx, at / 3 % kN, at / 3 / kN, (long long)grew);
                CHECK(mx == 0 && grew == 0);
            }

            // lite_tiny (Review Focus 2): 1x1, 2x3, 7x5 with everything on render lite to finite values (the small grid is
            // ceil(w / s) x ceil(h / s)), film None and Portra
            {
                bool ok = true;
                for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{7, 5}})
                    for (const RenderSettings& base : {none, film}) {
                        RenderSettings s = lite_s;
                        s.film = base.film;
                        s.scene.nr_luminance_contrast = 50, s.scene.dehaze = 50;
                        const std::vector<float> in = halves(w, h, true);
                        Pipeline q(ctx, baked);
                        q.configure(s);
                        q.set_input(in, w, h, kAsShot);
                        q.set_drag_lite(true);
                        q.render_gpu();
                        std::vector<float> out(in.size());
                        q.read_output(out);
                        const bool f = finite(out);
                        if (!f) std::printf("lite_tiny: %dx%d film %s not finite\n", w, h, base.film.empty() ? "none" : "portra");
                        ok = ok && f;
                    }
                std::printf("lite_tiny: all finite %d\n", int(ok));
                CHECK(ok);
            }

            // memory (G1, G3 and G2: the noise reduction and Dehaze, K0 + KT + A's 48 KiB small picture) at 1024 x 683
            {
                constexpr int mw = 1024, mh = 683;
                constexpr uint64_t k0 = uint64_t(mw) * mh * 12, kt = uint64_t(mw) * mh * 4, small = 64 * 64 * 3 * 4;
                const std::vector<float> in = halves(mw, mh, true);
                RenderSettings cal = film, nr_on = film;
                cal.scene.red_hue = 40, cal.scene.shadows_tint = 20;
                nr_on.scene.nr_luminance = 60, nr_on.scene.nr_color = 60, nr_on.scene.dehaze = 30;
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
                const int64_t g1 = int64_t(peak_of(q, cal) - base), g2 = int64_t(peak_of(q, nr_on) - base);
                q.configure(film);
                q.render_gpu();
                const int64_t back = int64_t(ctx.counters().device_bytes) - int64_t(base_bytes);
                Pipeline n(ctx, baked);   // film None: Blur's intermediate may grow first
                n.configure(none);
                n.set_input(in, mw, mh, kAsShot);
                n.render_gpu();
                RenderSettings nn = nr_on;   // G3: the noise reduction alone
                nn.film = "";
                nn.scene.dehaze = 0;
                const uint64_t base_none = peak_of(n, none), base_none_bytes = ctx.counters().device_bytes;
                const int64_t g3 = int64_t(peak_of(n, nn) - base_none);
                n.configure(none);   // final review I1: the noise reduction off again on film None: K0 and Blur's intermediate go
                n.render_gpu();
                const int64_t back_none = int64_t(ctx.counters().device_bytes) - int64_t(base_none_bytes);
                // after both off K0 and KT are freed; A's small picture (48 KiB) stays (only KT is "while on", kt_release)
                std::printf("memory: G1 calibration %lld (0), G2 noise reduction + Dehaze %lld (K0 + KT + small %llu), after them off %lld "
                            "(%llu), G3 film None %lld (<= %llu), film None after off %lld (0)\n",
                            (long long)g1, (long long)g2, (unsigned long long)(k0 + kt + small), (long long)back,
                            (unsigned long long)small, (long long)g3, (unsigned long long)(2 * k0), (long long)back_none);
                CHECK(g1 == 0 && g2 == int64_t(k0 + kt + small) && back == int64_t(small) && g3 <= int64_t(2 * k0) && back_none == 0);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
