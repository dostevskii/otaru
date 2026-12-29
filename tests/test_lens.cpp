// lens (plan 20 task 3, P20-R4, P20-R5, P20-R7): the lens map (LensMap: tables, the hide zoom) against its direct reference
// (lens_point_exact), the lens + geometry resample (apply_lens_geometry, lens_geometry_fill) on synthetic pictures: a coordinate picture
// (reference 2), straight lines, the gain, no empty edge, the crop at angle 0 against the crop of the lens-only picture (Review Focus 1),
// strips and threads, the ends of the amounts and tiny pictures (Review Focus 3). CPU, no files.
// The synthetic profile: D(r) = 1 - 0.04 r^2 + 0.01 r^4, C_r = 1 + 4e-4 r, C_b = 1 - 4e-4 r, V(rho) = 1 + 0.5 rho^2 (Radial::sampled).
#include "check.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/transform.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using namespace otaru;

namespace {

// P20-R7: 4 x the first measured values (debug, 2026-12-09): the tables' source points 4.237e-7 px and gain 2.855e-8 relative from
// Radial::at (the linear step between 4096 entries over 1.6 of the half-diagonal); the coordinate picture 6.103e-5 px (the float's
// half step at about 1000: the output is float)
constexpr double kTableVsExactPx = 1.7e-6, kTableVsExactGain = 1.2e-7, kCoordinatesPx = 2.5e-4;
// task 3 review, ruling T2-R1 (4 x measured, 2026-12-09, debug): gain is float rounding of the output (a float has a relative half step
// of 6e-8) plus the table's step: measured 7.881e-8 (v = 1) and 1.120e-7 (v = 2), limit 4.5e-7. straight_lines is double arithmetic
// (a bisection to 1e-16 of the radius, times about 600 px): measured 2.274e-13 px, limit 1e-12 (a little over 4 x: the last digits are
// the libm's, the same compiler runs it every time).
constexpr double kGainRel = 4.5e-7, kStraightPx = 1e-12;
// zoom_hides, the off-centre bump: the zoom at three sizes of the frame differs by what the frames' aspects differ (1.4993, 1.5004,
// 1.5; the half-diagonal and the edge points move with it): measured 4.397e-8 and 4.077e-8 (debug, 2026-12-09), limit 4 x
constexpr double kBumpZoomDiff = 1.8e-7;

LensProfile profile() {
    LensProfile p{};
    p.source = LensSource::DngOpcodes;
    p.centre = {0.48, 0.53};
    p.distortion = Radial::sampled([](double r) { return 1 - 0.04 * r * r + 0.01 * r * r * r * r; });
    p.red = Radial::sampled([](double r) { return 1 + 4e-4 * r; });
    p.blue = Radial::sampled([](double r) { return 1 - 4e-4 * r; });
    p.vignetting = Radial::sampled([](double r) { return 1 + 0.5 * r * r; });
    p.gain_at_source = true;
    return p;
}

// A correction that reads outward (D > 1): the frame must zoom to hide the empty edge
LensProfile outward() {
    LensProfile p = profile();
    p.centre = {0.5, 0.5};
    p.distortion = Radial::sampled([](double r) { return 1 + 0.04 * r * r; });
    return p;
}

LensCorrection amounts(double distortion, double vignetting, bool ca = true) {
    LensCorrection s;
    s.distortion = distortion;
    s.vignetting = vignetting;
    s.ca = ca;
    return s;
}

// A smooth, non-linear test picture (values 0.1..1.1 per channel)
std::vector<float> picture(int w, int h) {
    std::vector<float> px(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c)
                px[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)] =
                    float(0.6 + 0.5 * std::sin(0.037 * x * (c + 1) + 0.021 * y) * std::cos(0.013 * y * (3 - c) + 0.5 * c));
    return px;
}

double dist(Vec2 a, Vec2 b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }

bool finite(const std::vector<float>& v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// plan 20b (radius_zero_bits): the CC0 Sony A7 IV's 0x7037 knots (plan 20's reading: knot i at i / 15, 1 + v / 16384)
LensProfile sony_sample() {
    const int v[16] = {-2, 0, 3, 5, 9, 13, 17, 22, 26, 30, 33, 36, 38, 38, 38, 38};
    Radial d;
    for (int i = 0; i < 16; ++i) d.r.push_back(i / 15.0), d.v.push_back(1 + v[i] / 16384.0);
    d.cache_tangents();
    LensProfile p{};
    p.source = LensSource::SonyEmbedded;
    p.distortion = d;
    return p;
}

// FNV-1a over the bits of the zoom and of at() on a 97 x 65 grid of a w x h frame
uint64_t map_hash(const LensProfile& p, const LensCorrection& s, int w, int h) {
    uint64_t x = 1469598103934665603ull;
    const auto eat = [&](double d) {
        uint64_t u;
        std::memcpy(&u, &d, 8);
        for (int i = 0; i < 8; ++i) x = (x ^ ((u >> (8 * i)) & 0xFF)) * 1099511628211ull;
    };
    const LensMap m(p, s, w, h);
    eat(m.zoom());
    for (int j = 0; j < 65; ++j)
        for (int i = 0; i < 97; ++i) {
            const LensMap::Sample a = m.at({(i + 0.25) * w / 96.5, (j + 0.25) * h / 64.5});
            for (double d : {a.g[0], a.g[1], a.r[0], a.r[1], a.b[0], a.b[1], a.gain}) eat(d);
        }
    return x;
}

}  // namespace

int main() {
    const auto prof = std::make_shared<const LensProfile>(profile());
    const LensCorrection on;   // the defaults: profile, ca, distortion 100, vignetting 100

    {   // none: nothing to do
        CHECK(!lens_map(nullptr, on, 64, 48));
        LensCorrection off = on;
        off.profile = false;
        CHECK(!lens_map(prof, off, 64, 48));
        CHECK(!lens_map(prof, amounts(0, 0, false), 64, 48));
        LensProfile vig_only = profile();
        vig_only.distortion.reset(), vig_only.red.reset(), vig_only.blue.reset();
        CHECK(!lens_map(std::make_shared<const LensProfile>(vig_only), amounts(100, 0), 64, 48));
        CHECK(lens_map(prof, amounts(0, 0, true), 64, 48));    // CA alone is something
        CHECK(lens_map(prof, on, 64, 48));
    }

    {   // table_vs_exact (reference 1, P20-R7): the map's tables against Radial::at directly, a 64 x 64 grid
        double worst_px = 0, worst_gain = 0;
        for (const auto [w, h] : {std::pair{1024, 683}, std::pair{683, 1024}}) {
            const LensMap m(*prof, on, w, h);
            for (int j = 0; j < 64; ++j)
                for (int i = 0; i < 64; ++i) {
                    const Vec2 p{(i + 0.5) * w / 64, (j + 0.5) * h / 64};
                    const LensMap::Sample a = m.at(p), e = lens_point_exact(*prof, on, w, h, p);
                    worst_px = std::max({worst_px, dist(a.g, e.g), dist(a.r, e.r), dist(a.b, e.b)});
                    worst_gain = std::max(worst_gain, std::abs(a.gain / e.gain - 1));
                }
        }
        std::printf("table_vs_exact: max source point difference %.3e px, max relative gain difference %.3e\n", worst_px, worst_gain);
        // limits: 4 x the first measured values (P20-R7; measured 2026-12-09: see the report)
        CHECK(worst_px <= kTableVsExactPx);
        CHECK(worst_gain <= kTableVsExactGain);
        CHECK(worst_px <= 1e-3);
    }

    {   // coordinates (reference 2): R = x, G = y, B = x + y at pixel centres; bilinear is exact on them, so out = the source points
        const int w = 1024, h = 683;
        std::vector<float> px(size_t(w) * size_t(h) * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float* d = &px[(size_t(y) * size_t(w) + size_t(x)) * 3];
                d[0] = float(x + 0.5), d[1] = float(y + 0.5), d[2] = float(x + y + 1);
            }
        const LensCorrection s = amounts(100, 0);
        const LensMap m(*prof, s, w, h);
        const std::vector<float> out = apply_lens_geometry(Samples<float>{px}, w, h, &m, Geometry{}, Transform{});
        double worst = 0;
        for (int v = 2; v < h - 2; ++v)
            for (int u = 2; u < w - 2; ++u) {
                const LensMap::Sample a = m.at(upright_point(w, h, Geometry{}, Transform{}, u, v));
                const float* o = &out[(size_t(v) * size_t(w) + size_t(u)) * 3];
                worst = std::max({worst, std::abs(o[0] - a.r[0]), std::abs(o[1] - a.g[1]), std::abs(o[2] - (a.b[0] + a.b[1]))});
            }
        std::printf("coordinates: max |out - source point| %.3e px\n", worst);
        CHECK(worst <= kCoordinatesPx);   // 4 x the measured float rounding
    }

    {   // straight_lines: the source curve of a straight output line, taken back through the model, is that line
        const int w = 1024, h = 683;
        const LensMap m(*prof, on, w, h);
        const double z = m.zoom(), a = 1;
        const Vec2 c{prof->centre[0] * w, prof->centre[1] * h};
        double norm = 0;
        for (const Vec2 k : {Vec2{0, 0}, Vec2{double(w), 0}, Vec2{0, double(h)}, Vec2{double(w), double(h)}})
            norm = std::max(norm, dist(k, c));
        const auto da = [&](double r) { return 1 + a * (prof->distortion->at(r) - 1); };
        double worst = 0, bend = 0;
        for (int line = 0; line < 2; ++line)
            for (double k : {20.5, 200.5, 341.5, 660.5}) {
                for (int i = 0; i <= 100; ++i) {
                    const double t = (line == 0 ? w : h) * i / 100.0;
                    const Vec2 p = line == 0 ? Vec2{t, k} : Vec2{k, t};
                    const Vec2 s = lens_point_exact(*prof, on, w, h, p).g;
                    bend = std::max(bend, std::abs(line == 0 ? s[1] - k : s[0] - k));
                    // back: rho = |s - c| / norm = r D_a(r); r by bisection (r D_a(r) rises on [0, 1.6]); then p = c + (q - c) z
                    const double rho = dist(s, c) / norm;
                    double lo = 0, hi = 1.6;
                    for (int n = 0; n < 200; ++n) {
                        const double mid = (lo + hi) / 2;
                        (mid * da(mid) < rho ? lo : hi) = mid;
                    }
                    const double r = (lo + hi) / 2, f = rho > 0 ? r / rho * z : z;
                    const Vec2 back{c[0] + (s[0] - c[0]) * f, c[1] + (s[1] - c[1]) * f};
                    worst = std::max(worst, std::abs(line == 0 ? back[1] - k : back[0] - k));
                }
            }
        std::printf("straight_lines: the source curves bend up to %.3f px; back through the model they are straight within %.3e px\n",
                    bend, worst);
        CHECK(bend > 1);   // the lines do bend in the source
        CHECK(worst <= kStraightPx);
    }

    {   // gain: a picture of 1.0 gives V(rho)^v; v = 0 exactly 1, v = 2 the square
        const int w = 256, h = 171;
        const std::vector<float> ones(size_t(w) * size_t(h) * 3, 1.0f);
        const Vec2 c{prof->centre[0] * w, prof->centre[1] * h};
        double norm = 0;
        for (const Vec2 k : {Vec2{0, 0}, Vec2{double(w), 0}, Vec2{0, double(h)}, Vec2{double(w), double(h)}})
            norm = std::max(norm, dist(k, c));
        for (const double vig : {0.0, 100.0, 200.0}) {
            const LensCorrection s = amounts(100, vig, false);
            const LensMap m(*prof, s, w, h);
            const std::vector<float> out = apply_lens_geometry(Samples<float>{ones}, w, h, &m, Geometry{}, Transform{});
            double worst = 0;
            bool exact = true;
            for (int v = 0; v < h; ++v)
                for (int u = 0; u < w; ++u) {
                    const Vec2 p{u + 0.5, v + 0.5};
                    const double r = dist(p, c) / m.zoom() / norm, rho = r * (prof->distortion->at(r));
                    const double want = std::pow(prof->vignetting->at(rho), vig / 100);
                    for (int k = 0; k < 3; ++k) {
                        const float o = out[(size_t(v) * size_t(w) + size_t(u)) * 3 + size_t(k)];
                        worst = std::max(worst, std::abs(o / want - 1));
                        exact = exact && o == 1.0f;
                    }
                }
            std::printf("gain: vignetting %.0f: max relative |out - V(rho)^v| %.3e\n", vig, worst);
            CHECK(worst <= kGainRel);
            if (vig == 0) CHECK(exact);
        }
    }

    {   // zoom_hides: no empty edge (every edge pixel's three source points inside the frame); z = 1 when nothing reads outside; the
        // zoom is the same at any size of the frame
        const LensProfile out = outward();
        const auto edges_inside = [](const LensMap& m, int w, int h) {
            bool ok = true;
            for (int v = 0; v < h; ++v)
                for (int u = 0; u < w; ++u) {
                    if (v != 0 && v != h - 1 && u != 0 && u != w - 1) continue;
                    const LensMap::Sample s = m.at(upright_point(w, h, Geometry{}, Transform{}, u, v));
                    for (const Vec2 q : {s.g, s.r, s.b}) ok = ok && q[0] >= 0 && q[0] <= w && q[1] >= 0 && q[1] <= h;
                }
            return ok;
        };
        const LensMap big(out, on, 1024, 683), small(out, on, 256, 171), in(*prof, on, 1024, 683);
        std::printf("zoom_hides: outward z %.15f (1024 x 683), %.15f (256 x 171), |d| %.3e; inward z %.17g\n", big.zoom(), small.zoom(),
                    std::abs(big.zoom() - small.zoom()), in.zoom());
        CHECK(big.zoom() > 1 && big.zoom() < 2);
        CHECK(std::abs(big.zoom() - small.zoom()) <= 1e-12);
        CHECK(edges_inside(big, 1024, 683) && edges_inside(small, 256, 171));
        CHECK(in.zoom() == 1);
        CHECK(edges_inside(in, 1024, 683));

        // an off-centre profile whose reading bulges outward only around r = 0.83: there the zoom is bound at the right edge near its
        // middle, not at a corner (the corners alone would give a smaller zoom), at any size of the frame (task 3 review)
        LensProfile bump = profile();
        bump.centre = {0.3, 0.45};
        bump.distortion = Radial::sampled([](double r) { return 1 + 0.08 * std::exp(-std::pow((r - 0.83) / 0.04, 2)); });
        bump.red.reset(), bump.blue.reset();
        const LensCorrection dist_only = amounts(100, 0, false);
        const auto corners_only = [&](int w, int h) {   // the smallest z in [1, 2] at which the four corners read inside the frame
            const Vec2 c{bump.centre[0] * w, bump.centre[1] * h};
            double norm = 0;
            for (const Vec2 k : {Vec2{0, 0}, Vec2{double(w), 0}, Vec2{0, double(h)}, Vec2{double(w), double(h)}}) norm = std::max(norm, dist(k, c));
            const auto inside = [&](double z) {
                for (const Vec2 k : {Vec2{0, 0}, Vec2{double(w), 0}, Vec2{0, double(h)}, Vec2{double(w), double(h)}}) {
                    const double qx = (k[0] - c[0]) / z, qy = (k[1] - c[1]) / z, d = bump.distortion->at(std::hypot(qx, qy) / norm);
                    const double sx = c[0] + qx * d, sy = c[1] + qy * d;
                    if (!(sx >= 0 && sx <= w && sy >= 0 && sy <= h)) return false;
                }
                return true;
            };
            if (inside(1)) return 1.0;
            double lo = 1, hi = 2;
            for (int i = 0; i < 60; ++i) {
                const double mid = (lo + hi) / 2;
                (inside(mid) ? hi : lo) = mid;
            }
            return hi;
        };
        const LensMap b0(bump, dist_only, 1024, 683), b1(bump, dist_only, 2048, 1365), b2(bump, dist_only, 6000, 4000);
        std::printf("zoom_hides: off-centre z %.12f (1024 x 683), %.12f (2048 x 1365), %.12f (6000 x 4000); corners alone %.12f; |d| %.3e %.3e\n",
                    b0.zoom(), b1.zoom(), b2.zoom(), corners_only(1024, 683), std::abs(b1.zoom() - b0.zoom()), std::abs(b2.zoom() - b0.zoom()));
        CHECK(b0.zoom() > corners_only(1024, 683) + 0.01);   // an edge binds, not a corner
        CHECK(b0.zoom() > 1 && b0.zoom() < 2);
        CHECK(edges_inside(b0, 1024, 683) && edges_inside(b1, 2048, 1365));
        CHECK(std::abs(b1.zoom() - b0.zoom()) <= kBumpZoomDiff && std::abs(b2.zoom() - b0.zoom()) <= kBumpZoomDiff);
    }

    {   // identity_points: no distortion and no CA: the source points are p itself, bit for bit, and only the gain acts (task 3 review)
        LensProfile vig = profile();
        vig.distortion.reset(), vig.red.reset(), vig.blue.reset();
        const LensMap m(vig, amounts(100, 100, false), 641, 427);
        bool same = true;
        for (int j = 0; j < 40; ++j)
            for (int i = 0; i < 40; ++i) {
                const Vec2 p{(i + 0.37) * 641 / 40.0, (j + 0.61) * 427 / 40.0};
                const LensMap::Sample s = m.at(p);
                same = same && s.g == p && s.r == p && s.b == p && s.gain > 1;
            }
        CHECK(m.zoom() == 1);
        CHECK(same);
        // the resample then reads the picture at the pixel's own point: a lens-gain-only picture is the plain one times the gain
        const std::vector<float> px = picture(64, 43);
        const LensMap small(vig, amounts(100, 100, false), 64, 43);
        const std::vector<float> out = apply_lens_geometry(Samples<float>{px}, 64, 43, &small, Geometry{}, Transform{});
        bool at_pixel = true;
        for (int y = 0; y < 43; ++y)
            for (int x = 0; x < 64; ++x)
                for (int k = 0; k < 3; ++k) {
                    const size_t i = (size_t(y) * 64 + size_t(x)) * 3 + size_t(k);
                    at_pixel = at_pixel && out[i] == float(double(px[i]) * small.at({x + 0.5, y + 0.5}).gain);
                }
        CHECK(at_pixel);
    }

    const int fw = 300, fh = 200;
    const std::vector<float> pic = picture(fw, fh);
    {   // fused_crop (Review Focus 1): at angle 0 the lens + crop resample is the crop of the lens-only picture, bit for bit
        const LensMap m(*prof, on, fw, fh);
        Geometry g;
        g.turn = 1, g.mirror = true, g.cx = 0.4, g.cy = 0.55, g.w = 0.5, g.h = 0.3;
        const std::vector<float> fused = apply_lens_geometry(Samples<float>{pic}, fw, fh, &m, g, Transform{});
        const std::vector<float> lens_only = apply_lens_geometry(Samples<float>{pic}, fw, fh, &m, Geometry{}, Transform{});
        const std::vector<float> two = apply_geometry<float>(lens_only, fw, fh, 3, g);
        CHECK(same_bits(fused, two));
        g.angle = 5;
        const std::vector<float> fused5 = apply_lens_geometry(Samples<float>{pic}, fw, fh, &m, g, Transform{});
        const std::vector<float> two5 = apply_geometry<float>(lens_only, fw, fh, 3, g);
        CHECK(fused5.size() == two5.size() && !same_bits(fused5, two5) && finite(fused5));
    }

    {   // strips_threads: any strip and any thread count give the same bits; codes read as code_value
        const int w = 120, h = 80;
        const std::vector<float> px = picture(w, h);
        const LensMap m(*prof, on, w, h);
        Geometry g;
        g.angle = 5, g.cx = 0.45, g.w = 0.7, g.h = 0.8;
        const std::vector<float> whole = apply_lens_geometry(Samples<float>{px}, w, h, &m, g, Transform{});
        const size_t n = whole.size() / 3;
        bool same = true;
        for (const size_t strip : {size_t(1), size_t(777), n})
            for (const int threads : {1, 3, 0}) {
                std::vector<float> out(whole.size());
                for (size_t first = 0; first < n; first += strip)
                    lens_geometry_fill(Samples<float>{px}, w, h, &m, g, Transform{}, first, std::min(strip, n - first), out.data() + first * 3, threads);
                same = same && same_bits(out, whole);
            }
        CHECK(same);
        std::vector<uint16_t> codes(px.size());
        std::vector<float> widened(px.size());
        for (size_t i = 0; i < px.size(); ++i) {
            codes[i] = uint16_t((i * 2654435761u) >> 16);
            widened[i] = code_value(codes[i]);
        }
        CHECK(same_bits(apply_lens_geometry(Samples<uint16_t>{codes}, w, h, &m, g, Transform{}), apply_lens_geometry(Samples<float>{widened}, w, h, &m, g, Transform{})));
        // from (plan 20 task 5b): read from the frame's own size it is apply_lens_geometry, bit for bit
        CHECK(same_bits(apply_lens_geometry_from(Samples<float>{px}, w, h, w, h, &m, g, Transform{}), whole));
    }

    {   // from_twice (plan 20 task 5b, a lens Drag frame): a 512 x 342 frame read from a coordinate picture of twice its size gives twice the
        // frame's source points (bilinear is exact on coordinates; values up to 1024 as in reference 2, so its float rounding and limit)
        const int w = 512, h = 342, sw = 2 * w, sh = 2 * h;
        std::vector<float> px(size_t(sw) * size_t(sh) * 3);
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x) {
                float* d = &px[(size_t(y) * size_t(sw) + size_t(x)) * 3];
                d[0] = float(x + 0.5), d[1] = float(y + 0.5), d[2] = float(x + y + 1);
            }
        const LensMap m(*prof, amounts(100, 0), w, h);
        const std::vector<float> out = apply_lens_geometry_from(Samples<float>{px}, sw, sh, w, h, &m, Geometry{}, Transform{});
        double worst = 0;
        for (int v = 2; v < h - 2; ++v)
            for (int u = 2; u < w - 2; ++u) {
                const LensMap::Sample a = m.at(upright_point(w, h, Geometry{}, Transform{}, u, v));
                const float* o = &out[(size_t(v) * size_t(w) + size_t(u)) * 3];
                worst = std::max({worst, std::abs(o[0] - 2 * a.r[0]), std::abs(o[1] - 2 * a.g[1]), std::abs(o[2] - 2 * (a.b[0] + a.b[1]))});
            }
        std::printf("from_twice: max |out - 2 x source point| %.3e px\n", worst);
        CHECK(out.size() == size_t(w) * size_t(h) * 3 && worst <= kCoordinatesPx);
    }

    {   // extremes (Review Focus 3): the ends of the amounts give finite values, z <= 2; a radius beyond the table's end reads its end
        for (const LensCorrection& s : {amounts(0, 100), amounts(200, 100), amounts(100, 200), amounts(200, 200)})
            for (const LensProfile& p : {profile(), outward()}) {
                const LensMap m(p, s, fw, fh);
                CHECK(m.zoom() >= 1 && m.zoom() <= kLensMaxZoom);
                CHECK(finite(apply_lens_geometry(Samples<float>{pic}, fw, fh, &m, Geometry{}, Transform{})));
            }
        const LensMap m(*prof, amounts(200, 200), fw, fh);
        const Vec2 c{prof->centre[0] * fw, prof->centre[1] * fh}, far{40.0 * fw, -30.0 * fh};
        const LensMap::Sample s = m.at(far);
        const double qx = (far[0] - c[0]) / m.zoom();
        const double d_end = 1 + 2 * (prof->distortion->at(kLensTableEnd) - 1);
        CHECK_NEAR((s.g[0] - c[0]) / qx, d_end, 1e-12);
        CHECK_NEAR((s.r[0] - c[0]) / qx, d_end * prof->red->at(kLensTableEnd), 1e-12);
        CHECK_NEAR(s.gain, std::pow(prof->vignetting->at(kLensTableEnd), 2), 1e-12);
    }

    {   // tiny (Review Focus 3): cards and thumbnails
        for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{3, 64}, std::pair{64, 3}}) {
            const std::vector<float> px = picture(w, h);
            const auto m = lens_map(prof, on, w, h);
            CHECK(m && m->zoom() >= 1 && m->zoom() <= kLensMaxZoom);
            if (!m) continue;
            const std::vector<float> out = apply_lens_geometry(Samples<float>{px}, w, h, &*m, Geometry{}, Transform{});
            CHECK(out.size() == px.size() && finite(out));
        }
    }
    {   // final review M2: effective(profile): an amount the profile has no component for is back at its default
        const LensCorrection a = amounts(30, 70, false);
        CHECK(a.effective(prof.get()) == a && a.effective(nullptr) == LensCorrection{});   // no profile: the amounts are back at their defaults
        LensProfile v = profile();
        v.distortion.reset(), v.red.reset(), v.blue.reset();
        CHECK(a.effective(&v) == amounts(100, 70, true));
        LensProfile d = profile();
        d.vignetting.reset(), d.red.reset(), d.blue.reset();
        CHECK(a.effective(&d) == amounts(30, 100, true));
        CHECK(amounts(30, 10, false).effective(&d) == a.effective(&d));
        CHECK(LensCorrection{.profile = false}.effective(&d) == LensCorrection{.profile = false});
    }
    {   // plan 20b task 1 (P20b-R2) effective_lens: the profile off idles the profile's values only; the Manual tab and Defringe stay
        CHECK(!LensCorrection{}.manual_acts());
        LensCorrection a{.profile = false, .distortion = 50};
        a.manual_distortion = 20;
        const LensCorrection e = a.effective();
        CHECK(!e.profile && e.distortion == 100 && e.manual_distortion == 20 && e.manual_acts());
        CHECK((LensCorrection{.profile = false, .ca = false, .distortion = 30, .vignetting = 0}.effective() == LensCorrection{.profile = false}));
        LensCorrection m;
        m.manual_vignetting = 0, m.manual_midpoint = 80;
        CHECK(m.effective().manual_midpoint == 50 && m.effective() == LensCorrection{});   // idle midpoint
        m.manual_vignetting = -10;
        CHECK(m.effective().manual_midpoint == 80 && m.manual_acts());
        LensCorrection f;
        f.defringe.purple = 5, f.defringe.green_lo = 20;   // green idle: its hues back at the default; purple on keeps its own
        f.defringe.purple_lo = 10;
        const Defringe fe = f.effective().defringe;
        CHECK(fe.purple == 5 && fe.purple_lo == 10 && fe.green_lo == 40 && fe.green_hi == 60 && f.defringe.on());
        CHECK(Defringe{0, 10, 20, 0, 5, 15}.effective() == Defringe{} && !Defringe{}.on());
        CHECK(f.effective(prof.get()).defringe == Defringe{} && f.effective(nullptr).defringe == Defringe{} && f.effective().defringe.on());
        LensCorrection k = f;   // a Defringe drag moves no re-pick key: effective(p) is the same whatever the Defringe
        k.defringe.purple = 15, k.defringe.purple_hi = 90;
        CHECK(f.effective(prof.get()) == k.effective(prof.get()));
        LensCorrection q = amounts(30, 70, false);   // final review #2: no profile, so the profile's own amounts do not move the key
        q.manual_distortion = 20;
        LensCorrection r = amounts(160, 10, true);
        r.manual_distortion = 20;
        CHECK(q.effective(nullptr) == r.effective(nullptr) && q.effective(nullptr).manual_distortion == 20);
        CHECK(LensCorrection{}.manual_midpoint == 50 && kManualDistortionK == 0.1 && kManualVignetteStops == 1 && kDefringeHueGap == 10);
    }
    // neutral_json (the four values of the default LensCorrection{} in lens_json) is in test_settings: this target has no JSON include path

    {   // plan 20b (P20b-R8) radius_zero_bits: radius 0 keeps plan 20's map bit for bit (hashes taken on ff01069, before LensProfile::radius)
        const uint64_t sony = map_hash(sony_sample(), on, 7008, 4672), synth = map_hash(*prof, on, 1024, 683);
        std::printf("radius_zero_bits: sony %016llx synthetic %016llx\n", (unsigned long long)sony, (unsigned long long)synth);
        CHECK(sony == 0x6097ed1536a5e85dull);
        CHECK(synth == 0x2b0216fbf1fd5955ull);
    }
    {   // plan 20b (P20b-R8) radius_norm: radius 0.9907 (an Olympus crop) normalises by 0.9907 x hypot(W, H) / 2 about the profile's centre;
        // the tables against the exact reference, and the exact reference against the formula written out here
        LensProfile p = profile();
        p.radius = 0.9907;
        p.red.reset(), p.blue.reset();
        const int w = 1048, h = 782;   // the Olympus frame / 5: the table's step error grows with the frame (P20-R7 measured at 1024)
        const LensMap m(p, on, w, h);
        const double z = m.zoom(), cx = p.centre[0] * w, cy = p.centre[1] * h, norm = 0.9907 * std::hypot(w, h) / 2;
        double worst = 0, worst_formula = 0;
        for (int j = 0; j < 33; ++j)
            for (int i = 0; i < 33; ++i) {
                const Vec2 q{(i + 0.5) * w / 33, (j + 0.5) * h / 33};
                const LensMap::Sample a = m.at(q), e = lens_point_exact(p, on, w, h, q);
                worst = std::max(worst, dist(a.g, e.g));
                const double qx = (q[0] - cx) / z, qy = (q[1] - cy) / z, d = p.distortion->at(std::hypot(qx, qy) / norm);
                worst_formula = std::max(worst_formula, dist(e.g, Vec2{cx + qx * d, cy + qy * d}));
            }
        std::printf("radius_norm: zoom %.6f, table vs exact %.3e px, exact vs formula %.3e px\n", z, worst, worst_formula);
        CHECK(worst <= 1e-6);
        CHECK(worst_formula <= 1e-9);
    }

    {   // Plan 20 final review I1: a profile built by hand with absurd values (the readers refuse them) gives no NaN source point and no
        // NaN pixel: a non-finite table entry reads as 1 (no shift, no gain), never reaches the float-to-int cast of the bilinear
        for (const double big : {1e308, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
            LensProfile p = profile();
            p.distortion = Radial::sampled([big](double r) { return r > 0.1 ? big : 1.0; });
            p.vignetting = Radial::sampled([big](double r) { return r > 0.1 ? big : 1.0; });
            const auto bad = std::make_shared<const LensProfile>(p);
            const std::vector<float> px = picture(40, 30);
            const LensMap m(*bad, amounts(200, 200), 40, 30);
            const LensMap::Sample s = m.at({39.5, 29.5});
            CHECK(std::isfinite(s.g[0]) && std::isfinite(s.r[1]) && std::isfinite(s.b[0]) && std::isfinite(s.gain));
            CHECK(finite(apply_lens_geometry(Samples<float>{px}, 40, 30, &m, Geometry{}, Transform{})));
        }
    }

    // ---- plan 20b task 3 (P20b-R9, R10): the Manual tab in the lens tables, on photos with no profile too ----
    const auto manual = [](double distortion, double vignetting, double midpoint = 50) {
        LensCorrection s;
        s.manual_distortion = distortion, s.manual_vignetting = vignetting, s.manual_midpoint = midpoint;
        return s;
    };
    {   // manual_exact: the tables against lens_point_exact with the Manual amounts, on no profile, the Sony sample and an Olympus form
        // (radius != 0, off centre). 480 x 320: the linear step's error grows with the frame (1e-6 px is about 1.5 x the step error of
        // Manual 60's r^2 at the corner of a 1048 frame)
        LensProfile oly{};
        oly.source = LensSource::Olympus;
        oly.centre = {0.496947, 0.5};
        oly.radius = 0.990945;
        oly.distortion = Radial::sampled([](double r) { return 0.99 * (1 + r * r * (-0.03 + r * r * 0.004)); });
        double worst_px = 0, worst_gain = 0;
        int maps = 0;
        for (const LensProfile& p : {LensProfile{}, sony_sample(), oly})
            for (const double d : {-60.0, 0.0, 60.0})
                for (const double v : {-80.0, 0.0, 80.0})
                    for (const double mid : {20.0, 50.0, 90.0}) {
                        if (v == 0 && mid != 50) continue;
                        const LensCorrection s = manual(d, v, mid);
                        const int w = 480, h = 320;
                        const LensMap m(p, s, w, h);
                        ++maps;
                        for (int j = 0; j <= 32; ++j)
                            for (int i = 0; i <= 32; ++i) {
                                const Vec2 q{i * w / 32.0, j * h / 32.0};
                                const LensMap::Sample a = m.at(q), e = lens_point_exact(p, s, w, h, q);
                                worst_px = std::max({worst_px, dist(a.g, e.g), dist(a.r, e.r), dist(a.b, e.b)});
                                worst_gain = std::max(worst_gain, std::abs(a.gain / e.gain - 1));
                            }
                    }
        std::printf("manual_exact: %d maps, max source point difference %.3e px, max relative gain difference %.3e\n", maps, worst_px, worst_gain);
        CHECK(worst_px <= 1e-6);
        CHECK(worst_gain <= 1e-6);
        // the exact reference is the formula of P20b-R9 (no profile, centre 0.5: r_m = r, rho = |p - c| / the corner's distance)
        const int w = 480, h = 320;
        const LensCorrection s = manual(60, 80, 20);
        const LensMap m(LensProfile{}, s, w, h);
        const Vec2 c{w / 2.0, h / 2.0}, q{50, 290};
        const double corner = std::hypot(w / 2.0, h / 2.0), z = m.zoom();
        const double rm = dist(q, c) / z / corner, k = -kManualDistortionK * 60 / 100, rho = dist(q, c) / corner;
        const double e0 = 0.9 * 20 / 100, t = std::clamp((rho - e0) / (1 - e0), 0.0, 1.0);
        const LensMap::Sample e = lens_point_exact(LensProfile{}, s, w, h, q);
        CHECK(z == 1);
        CHECK_NEAR(e.g[0], c[0] + (q[0] - c[0]) * (1 + k * rm * rm), 1e-9);
        CHECK_NEAR(e.gain, std::exp2(kManualVignetteStops * 0.8 * t * t * (3 - 2 * t)), 1e-12);
    }
    {   // manual_sign: +50 corrects barrel (the corner reads from inside, D < 1, no zoom); -50 reads outside (D > 1), the zoom hides it;
        // Vignetting +100 doubles the corner and leaves rho < 0.45 (midpoint 50) alone
        const int w = 600, h = 400;
        const Vec2 c{w / 2.0, h / 2.0}, corner{0, 0};
        const LensMap plus(LensProfile{}, manual(50, 0), w, h), minus(LensProfile{}, manual(-50, 0), w, h);
        const double dp = dist(plus.at(corner).g, c) / dist(corner, c);
        const double dm = dist(minus.at(corner).g, c) / (dist(corner, c) / minus.zoom());
        std::printf("manual_sign: +50 corner D %.6f zoom %.6f; -50 corner D %.6f zoom %.6f\n", dp, plus.zoom(), dm, minus.zoom());
        CHECK(dp < 1 && plus.zoom() == 1);
        CHECK(dm > 1 && minus.zoom() > 1 && minus.zoom() < kLensMaxZoom);
        const LensMap vig(LensProfile{}, manual(0, 100, 50), w, h);
        CHECK_NEAR(vig.at(corner).gain, 2.0, 1e-12);
        CHECK_NEAR(vig.at({double(w), double(h)}).gain, 2.0, 1e-12);
        bool inner = true;
        for (int j = 0; j <= 40; ++j)
            for (int i = 0; i <= 40; ++i) {
                const Vec2 p{i * w / 40.0, j * h / 40.0};
                if (dist(p, c) / dist(corner, c) < 0.449) inner = inner && vig.at(p).gain == 1.0;
            }
        CHECK(inner);
        CHECK(vig.at(c).g == c && vig.zoom() == 1);   // vignetting alone moves no point
    }
    {   // manual_zero_bits (Review Focus 1): Manual 0 keeps plan 20's Sony map bit for bit, whatever the idle midpoint and the Defringe;
        // with no profile Manual 0 (or back to 0) does nothing
        LensCorrection idle = on;
        idle.manual_midpoint = 80;
        idle.defringe.purple = 10;
        CHECK(map_hash(sony_sample(), idle, 7008, 4672) == 0x6097ed1536a5e85dull);
        CHECK(map_hash(*prof, idle, 1024, 683) == 0x2b0216fbf1fd5955ull);
        CHECK(!lens_acts(nullptr, manual(0, 0)) && !lens_acts(nullptr, idle));
        LensCorrection back = manual(30, -20);
        CHECK(lens_acts(nullptr, back));
        back.manual_distortion = 0, back.manual_vignetting = 0;
        CHECK(!lens_acts(nullptr, back) && !lens_map(nullptr, back, 64, 48));
        LensCorrection off = manual(0, 10);
        off.profile = false;
        CHECK(lens_acts(prof.get(), off));
        off.manual_vignetting = 0;
        CHECK(!lens_acts(prof.get(), off));
    }
    {   // no_profile_paths (P20b-R10): a photo with no profile gets the Manual map about the frame's centre; the resample's branch acts
        const LensCorrection s = manual(30, 0);
        const std::optional<LensMap> m = lens_map(nullptr, s, 640, 427);
        CHECK(m.has_value());
        if (m) {
            const Vec2 c{320, 213.5};
            CHECK(m->at(c).g == c);                                                  // the centre is 0.5, 0.5
            const LensMap::Sample a = m->at({10, 20}), b = m->at({630, 407});       // point-symmetric about it
            CHECK_NEAR(a.g[0] + b.g[0], 640, 1e-9);
            CHECK_NEAR(a.g[1] + b.g[1], 427, 1e-9);
        }
        CHECK(warp_acts(nullptr, s, Transform{}) && !warp_acts(nullptr, manual(0, 0), Transform{}));
        // the profile switched off: the Manual tab alone, the profile's components and centre unused (as no profile)
        LensCorrection off = s;
        off.profile = false;
        CHECK(map_hash(*prof, off, 640, 427) == map_hash(LensProfile{}, s, 640, 427));
        // final review (l): the same as the no-profile map the photo gets (lens_map(nullptr, ...)): equal at a spread of points, the centre 0.5 too
        const std::optional<LensMap> mo = lens_map(prof, off, 640, 427), mn = lens_map(nullptr, s, 640, 427);
        CHECK(mo.has_value() && mn.has_value());
        if (mo && mn) {
            bool same = mo->zoom() == mn->zoom();
            for (const Vec2 pt : {Vec2{320, 213.5}, Vec2{10, 20}, Vec2{630, 407}, Vec2{100, 300}}) {
                const LensMap::Sample a = mo->at(pt), b = mn->at(pt);
                same = same && a.g == b.g && a.r == b.r && a.b == b.b && a.gain == b.gain;
            }
            CHECK(same);
        }
    }
    return check_result();
}
