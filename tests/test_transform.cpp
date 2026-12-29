// transform (plan 21 task 2, P21-R3..R8, R10, R14): the homography (transform_matrix, TransformMap) against its long-double reference
// (transform_point_exact), the lens + transform + geometry resample on synthetic pictures (a keystone grid, a coordinate picture, the fused
// strips and threads, the empty areas at 0), the transform-free path bit for bit with the code of before, the rotate and flip conjugates,
// constrain_crop, the Guided solve and its bad guides, the ends of every slider and tiny frames. CPU, no files.
#include "check.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/transform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <vector>

using namespace otaru;

namespace {

// T2-R1: 4 x the first measured values (debug, 2026-12-09); the causes are in the comments of each.
// map_vs_exact: TransformMap (double, the inverses of the factors) against the long-double forward solved back: double's rounding of a
// few products, measured 8.198e-13 px where a source can be read (within one frame of it), relative 5.760e-13 everywhere (a source 1.2e7 px
// away near the horizon differs by 6.8e-6 px)
constexpr double kMapVsExactPx = 3.3e-12, kMapVsExactRel = 2.3e-12;
// coordinates: the output is float; a coordinate of about 1000 has a half step of 6.1e-5 (measured 3.052e-5)
constexpr double kCoordinatesPx = 1.23e-4;
// orient_conjugate at angle 5: measured 0 (the crop's rotation, then the transform and the turn about the frames' centres, are exact sign
// changes too), so it is held bit for bit like angle 0
// orient_conjugate with Guided: U is solved again from the turned guides (P21-R6: U's bits are not required); the solve stops at a slightly
// other point; measured 6.104e-5 px (one float step at about 1000)
constexpr double kOrientGuidedPx = 2.45e-4;
// the structure limits the plan sets beforehand (P21-R10): not 4 x measured
constexpr double kKeystonePx = 1e-3, kGuideDegrees = 0.05;
constexpr double kRad = std::numbers::pi / 180;

LensProfile profile() {   // test_lens.cpp's synthetic profile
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

std::vector<float> picture(int w, int h) {   // test_lens.cpp's smooth picture (values 0.1..1.1)
    std::vector<float> px(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c)
                px[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)] =
                    float(0.6 + 0.5 * std::sin(0.037 * x * (c + 1) + 0.021 * y) * std::cos(0.013 * y * (3 - c) + 0.5 * c));
    return px;
}

std::vector<float> coordinates(int w, int h) {   // R = x, G = y, B = x + y at pixel centres (reference 2)
    std::vector<float> px(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float* d = &px[(size_t(y) * size_t(w) + size_t(x)) * 3];
            d[0] = float(x + 0.5), d[1] = float(y + 0.5), d[2] = float(x + y + 1);
        }
    return px;
}

uint64_t fnv(const std::vector<float>& v) {
    uint64_t h = 1469598103934665603ull;
    const unsigned char* b = reinterpret_cast<const unsigned char*>(v.data());
    for (size_t i = 0; i < v.size() * sizeof(float); ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

bool finite(const std::vector<float>& v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}

Transform sliders(double v, double h, double rot, double aspect, double scale, double x, double y) {
    Transform t;
    t.vertical = v, t.horizontal = h, t.rotate = rot, t.aspect = aspect, t.scale = scale, t.x_offset = x, t.y_offset = y;
    return t;
}
const Transform kT1 = sliders(-30, 20, 3, 10, 110, 5, -5);   // the brief's combination

// the trapezoid's sides (top width 0.7, bottom 1.0) as vertical guides
const GuideLine kLeft{{0.135, 0.1}, {0.015, 0.9}}, kRight{{0.865, 0.1}, {0.985, 0.9}};
Transform guided(std::vector<GuideLine> g, Transform t = {}) {
    t.upright = Upright::Guided;
    t.guides = std::move(g);
    return t;
}

Transform found(Upright m, UprightSolve s) {   // plan 21b: a found mode with its solved values
    Transform t;
    t.upright = m;
    t.solved = s;
    return t;
}
const Transform kVs = found(Upright::Vertical, {1.5, 0.1, -0.05, 0.2}), kFs = found(Upright::Full, {-2, -0.2, 0.3, -0.1});

Vec2 project(const Mat3& m, Vec2 p) {
    const Vec3 v = m * Vec3{p[0], p[1], 1};
    return {v[0] / v[2], v[1] / v[2]};
}

// rendered RGB w x h -> turned clockwise (h x w), counter-clockwise, mirrored left-right, mirrored top-bottom
using Px = std::vector<float>;
Px turned(const Px& a, int w, int h, int how) {
    Px out(a.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int nx, ny, nw;
            switch (how) {
            case 0: nx = h - 1 - y, ny = x, nw = h; break;   // clockwise
            case 1: nx = y, ny = w - 1 - x, nw = h; break;   // counter-clockwise
            case 2: nx = w - 1 - x, ny = y, nw = w; break;   // left-right
            default: nx = x, ny = h - 1 - y, nw = w; break;  // top-bottom
            }
            std::memcpy(&out[(size_t(ny) * size_t(nw) + size_t(nx)) * 3], &a[(size_t(y) * size_t(w) + size_t(x)) * 3], 3 * sizeof(float));
        }
    return out;
}

// the largest difference of two coordinate renders where both have light; `lone`: pixels where only one has
double worst_diff(const Px& a, const Px& b, int& lone) {
    double worst = 0;
    lone = 0;
    for (size_t i = 0; i < a.size(); i += 3) {
        const bool za = a[i] == 0 && a[i + 1] == 0 && a[i + 2] == 0, zb = b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 0;
        if (za != zb) ++lone;
        else if (!za)
            for (int c = 0; c < 2; ++c) worst = std::max(worst, double(std::abs(a[i + size_t(c)] - b[i + size_t(c)])));
    }
    return worst;
}

// a guide's angle off its axis after the normalised U (degrees), the axis from its slope before (P21-R8)
double guide_off_deg(const Mat3& u, const GuideLine& g, int tw, int th) {
    const double n = std::max(tw, th) / 2.0;
    const auto norm = [&](Vec2 p) { return Vec2{(p[0] * tw - tw / 2.0) / n, (p[1] * th - th / 2.0) / n}; };
    const Vec2 a = project(u, norm(g.a)), b = project(u, norm(g.b));
    const bool vertical = std::abs((g.b[1] - g.a[1]) * th) >= std::abs((g.b[0] - g.a[0]) * tw);
    double dx = b[0] - a[0], dy = b[1] - a[1];
    if (vertical) {
        if (dy < 0) dx = -dx, dy = -dy;
        return std::atan2(dx, dy) / kRad;
    }
    if (dx < 0) dx = -dx, dy = -dy;
    return std::atan2(dy, dx) / kRad;
}

Px render(const Px& px, int w, int h, const LensMap* m, const Geometry& g, const Transform& t) {
    return apply_lens_geometry(Samples<float>{px}, w, h, m, g, t);
}

}  // namespace

int main() {
    const LensProfile prof = profile();

    {   // identity: the defaults, Off with guides: the identity matrix, acts() false, the map gives q back bit for bit
        Transform off;
        off.guides = {kLeft, kRight};
        off.constrain = true;
        for (const Transform& t : {Transform{}, off}) {
            CHECK(!t.acts());
            CHECK(transform_matrix(t, 1024, 683) == transform_matrix(Transform{}, 1, 1));
            const Mat3 m = transform_matrix(t, 1024, 683);
            CHECK(m.m[0][0] == 1 && m.m[1][1] == 1 && m.m[2][2] == 1 && m.m[0][1] == 0 && m.m[0][2] == 0 && m.m[1][0] == 0 &&
                  m.m[1][2] == 0 && m.m[2][0] == 0 && m.m[2][1] == 0);
            const TransformMap map(t, 1024, 683);
            CHECK(map.identity());
            for (const Vec2 q : {Vec2{0.1, 0.2}, Vec2{511.3, 682.9}, Vec2{-3.25, 1e9}}) {
                const Vec2 s = map.source(q);
                CHECK(std::memcmp(&s, &q, sizeof q) == 0);
            }
        }
        // a Guided with no guides, one guide, or guides too short on any frame does not act (Task 1's note); two usable guides do
        CHECK(!guided({}).acts() && !guided({kLeft}).acts() && !guided({kLeft, kLeft}).acts());
        CHECK(!guided({kLeft, {{0.5, 0.5}, {0.51, 0.505}}}).acts());
        CHECK(guided({kLeft, kRight}).acts());
        CHECK(!guided({kLeft, kRight}).effective().constrain);
    }

    {   // map_vs_exact (reference 1, P21-R10): TransformMap::source against transform_point_exact, a 64 x 64 grid, twelve combinations
        const std::vector<Transform> ts = {sliders(-30, 0, 0, 0, 100, 0, 0), sliders(0, 40, 0, 0, 100, 0, 0), sliders(0, 0, 7, 0, 100, 0, 0),
                                           sliders(0, 0, 0, -60, 100, 0, 0), sliders(0, 0, 0, 0, 60, 0, 0), sliders(0, 0, 0, 0, 100, 30, -20),
                                           kT1, sliders(100, 100, 10, 100, 150, 100, 100), sliders(-100, -100, -10, -100, 50, -100, -100),
                                           sliders(100, -100, 0, 0, 100, 0, 0), guided({kLeft, kRight}, sliders(-10, 0, 0, 0, 100, 0, 0)),
                                           sliders(0, 0, -10, 50, 150, 0, 0), kVs, kFs};   // plan 21b: two found modes
        // The px limit is over the points whose source can be read: within one frame of the turned frame (farther ones are empty, 0). Near
        // the horizon (w -> kTfMinW) a source lies up to 1e7 px away and double's relative 6e-13 is 7e-6 px there: that is held relatively.
        double worst = 0, worst_rel = 0;
        int disagree = 0, behind = 0;
        for (const auto [w, h] : {std::pair{1024, 683}, std::pair{683, 1024}})
            for (size_t k = 0; k < ts.size(); ++k) {
                const Transform& t = ts[k];
                const TransformMap map(t, w, h);
                CHECK(!map.identity());
                for (int j = 0; j < 64; ++j)
                    for (int i = 0; i < 64; ++i) {
                        const Vec2 q{(i + 0.5) * w / 64, (j + 0.5) * h / 64};
                        const Vec2 a = map.source(q), e = transform_point_exact(t, w, h, q);
                        if (std::isnan(a[0]) != std::isnan(e[0])) {
                            ++disagree;
                            continue;
                        }
                        if (std::isnan(a[0])) {
                            ++behind;
                            continue;
                        }
                        const double d = std::hypot(a[0] - e[0], a[1] - e[1]);
                        worst_rel = std::max(worst_rel, d / std::max(1.0, std::hypot(e[0], e[1])));
                        if (e[0] >= -w && e[0] <= 2 * w && e[1] >= -h && e[1] <= 2 * h) worst = std::max(worst, d);
                    }
            }
        std::printf("map_vs_exact: max %.3e px where a source can be read, max relative %.3e everywhere, %d points behind in both, %d disagree\n",
                    worst, worst_rel, behind, disagree);
        CHECK(worst_rel <= kMapVsExactRel);
        CHECK(worst <= kMapVsExactPx);
        CHECK(worst <= 1e-6);   // P21-R10: over this, stop and report (where a source can be read)
        CHECK(disagree == 0);
        CHECK(behind > 0);   // the ends do reach behind (the rule is exercised)
    }

    {   // keystone_grid (structure, P21-R10): a picture made through T (vertical -40) forward renders as a rectangular grid: each of 16 vertical
        // lines (R = X_k) at one x from top to bottom within 1e-3 px; in the source picture they slant
        const int w = 256, h = 171;
        const Transform t = sliders(-40, 0, 0, 0, 100, 0, 0);
        const Mat3 fwd = transform_matrix(t, w, h);
        Px src(size_t(w) * size_t(h) * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const Vec2 q = project(fwd, {x + 0.5, y + 0.5});
                float* d = &src[(size_t(y) * size_t(w) + size_t(x)) * 3];
                d[0] = float(q[0]), d[1] = float(q[1]), d[2] = 1;
            }
        const Px out = render(src, w, h, nullptr, Geometry{}, t);
        const UprightPoints up(w, h, Geometry{}, t);
        double out_spread = 0, src_spread = 0;
        for (int k = 0; k < 16; ++k) {
            const double X = (k + 0.5) * 16;
            double lo = 1e9, hi = -1e9, slo = 1e9, shi = -1e9;
            int rows = 0;
            for (int v = 0; v < h; ++v) {
                for (int u = 0; u + 1 < w; ++u) {
                    const Vec2 pa = up.at(u, v), pb = up.at(u + 1, v);
                    const bool inner = pa[0] > 1.5 && pa[0] < w - 1.5 && pa[1] > 1.5 && pa[1] < h - 1.5 && pb[0] > 1.5 && pb[0] < w - 1.5 &&
                                       pb[1] > 1.5 && pb[1] < h - 1.5;   // NaN: false; bilinear reads no clamped edge
                    const double ra = out[(size_t(v) * w + size_t(u)) * 3], rb = out[(size_t(v) * w + size_t(u) + 1) * 3];
                    if (inner && ra <= X && rb > X) {
                        const double x = u + 0.5 + (X - ra) / (rb - ra);
                        lo = std::min(lo, x), hi = std::max(hi, x), ++rows;
                    }
                }
                for (int u = 0; u + 1 < w; ++u) {
                    const double ra = src[(size_t(v) * w + size_t(u)) * 3], rb = src[(size_t(v) * w + size_t(u) + 1) * 3];
                    if (ra <= X && rb > X) {
                        const double x = u + 0.5 + (X - ra) / (rb - ra);
                        slo = std::min(slo, x), shi = std::max(shi, x);
                    }
                }
            }
            if (rows >= 100) out_spread = std::max(out_spread, hi - lo);
            if (rows >= 100) src_spread = std::max(src_spread, shi - slo);
            CHECK(rows >= 100 || k == 0 || k == 15);   // the outer lines may lie in the empty sides
        }
        std::printf("keystone_grid: the lines' x spread top to bottom %.3e px (source picture %.2f px)\n", out_spread, src_spread);
        CHECK(out_spread <= kKeystonePx);
        CHECK(src_spread > 5);
    }

    {   // signs (P21-R4)
        const int w = 1024, h = 683;
        const Vec2 c{w / 2.0, h / 2.0};
        {   // vertical -50 widens the picture at the top: the top edge reads a narrower span of the source than the bottom
            const TransformMap m(sliders(-50, 0, 0, 0, 100, 0, 0), w, h);
            const double top = m.source({w - 0.5, 0.5})[0] - m.source({0.5, 0.5})[0], bottom = m.source({w - 0.5, h - 0.5})[0] - m.source({0.5, h - 0.5})[0];
            CHECK(top < bottom);
        }
        {   // rotate +5 is clockwise, as Geometry::angle +5: a point right of the centre moves down; the output there reads from above
            const Transform t = sliders(0, 0, 5, 0, 100, 0, 0);
            CHECK(project(transform_matrix(t, w, h), {c[0] + 100, c[1]})[1] > c[1]);
            CHECK(TransformMap(t, w, h).source({c[0] + 100, c[1]})[1] < c[1]);
            Geometry g;
            g.angle = 5;
            const PxSize o = geometry_size(w, h, g);
            CHECK(source_point(w, h, g, o.w / 2.0 + 100, o.h / 2.0)[1] < c[1]);
        }
        {   // aspect +50 stretches across (and shortens up and down)
            const Mat3 m = transform_matrix(sliders(0, 0, 0, 50, 100, 0, 0), w, h);
            CHECK(project(m, {c[0] + 100, c[1]})[0] > c[0] + 100 && project(m, {c[0], c[1] + 100})[1] < c[1] + 100);
        }
        {   // x_offset +50 moves the picture right (half the long side times 0.5); y_offset +50 down
            const Vec2 r = project(transform_matrix(sliders(0, 0, 0, 0, 100, 50, 50), w, h), c);
            CHECK(std::abs(r[0] - (c[0] + 256)) < 1e-9 && std::abs(r[1] - (c[1] + 256)) < 1e-9);
        }
        {   // scale 150 enlarges about the centre
            const Vec2 r = project(transform_matrix(sliders(0, 0, 0, 0, 150, 0, 0), w, h), {c[0] + 100, c[1] + 50});
            CHECK(std::abs(r[0] - (c[0] + 150)) < 1e-9 && std::abs(r[1] - (c[1] + 75)) < 1e-9);
        }
    }

    {   // coordinates (reference 2): no lens, angle 0, a crop, kT1: the output's R, G are upright_point's x, y (bilinear is exact on them)
        const int w = 1024, h = 683;
        Geometry g;
        g.cx = 0.45, g.cy = 0.5, g.w = 0.8, g.h = 0.7;
        const Px out = render(coordinates(w, h), w, h, nullptr, g, kT1);
        const PxSize o = geometry_size(w, h, g);
        double worst = 0;
        int used = 0;
        for (int v = 0; v < o.h; ++v)
            for (int u = 0; u < o.w; ++u) {
                const Vec2 p = upright_point(w, h, g, kT1, u, v);
                if (!(p[0] > 2 && p[0] < w - 2 && p[1] > 2 && p[1] < h - 2)) continue;   // the empty areas and the edge's 2 px
                const float* d = &out[(size_t(v) * size_t(o.w) + size_t(u)) * 3];
                worst = std::max({worst, std::abs(d[0] - p[0]), std::abs(d[1] - p[1])});
                ++used;
            }
        std::printf("coordinates: max %.3e px over %d pixels\n", worst, used);
        CHECK(used > o.w * o.h / 2);
        CHECK(worst <= kCoordinatesPx);
    }

    {   // fused: kT1 + the lens + turn 1, mirror, angle 5, a crop: strips and threads give apply_lens_geometry's bits; codes = code_value's floats
        const int w = 300, h = 200;
        const Px px = picture(w, h);
        const LensMap m(prof, LensCorrection{}, w, h);
        Geometry g;
        g.turn = 1, g.mirror = true, g.angle = 5, g.cx = 0.45, g.cy = 0.55, g.w = 0.7, g.h = 0.6;
        const Px whole = render(px, w, h, &m, g, kT1);
        const PxSize o = geometry_size(w, h, g);
        const size_t n = size_t(o.w) * size_t(o.h);
        for (const size_t strip : {size_t(1), size_t(777), n})
            for (const int threads : {1, 3, 0}) {
                Px out(n * 3);
                for (size_t first = 0; first < n; first += strip)
                    lens_geometry_fill(Samples<float>{px}, w, h, &m, g, kT1, first, std::min(strip, n - first), out.data() + first * 3, threads);
                CHECK(same_bits(out, whole));
            }
        std::vector<uint16_t> codes(px.size());
        Px widened(px.size());
        for (size_t i = 0; i < px.size(); ++i) {
            codes[i] = uint16_t(std::lround(std::clamp(px[i], 0.0f, 1.0f) * 65535));
            widened[i] = code_value(codes[i]);
        }
        CHECK(same_bits(apply_lens_geometry(Samples<uint16_t>{codes}, w, h, &m, g, kT1), render(widened, w, h, &m, g, kT1)));
        CHECK(same_bits(apply_lens_geometry_from(Samples<float>{px}, w, h, w, h, &m, g, kT1), whole));
        CHECK(same_bits(render(px, w, h, nullptr, g, kT1), apply_lens_geometry_from(Samples<float>{px}, w, h, w, h, nullptr, g, kT1)));
    }

    {   // empty_zero (P21-R3): where upright_point is NaN or outside the frame every channel is exactly 0; inside, a picture of 1.0 is not 0
        const int w = 512, h = 341;
        const Px ones(size_t(w) * size_t(h) * 3, 1.0f);
        Geometry crop;
        crop.cx = 0.45, crop.cy = 0.5, crop.w = 0.8, crop.h = 0.7;
        int empty = 0;
        bool ok = true;
        for (const Geometry& g : {Geometry{}, crop})
            for (const Transform& t : {kT1, sliders(100, -100, 10, 100, 50, 100, -100)}) {
                const Px out = render(ones, w, h, nullptr, g, t);
                const PxSize o = geometry_size(w, h, g);
                for (int v = 0; v < o.h; ++v)
                    for (int u = 0; u < o.w; ++u) {
                        const Vec2 p = upright_point(w, h, g, t, u, v);
                        const float* d = &out[(size_t(v) * size_t(o.w) + size_t(u)) * 3];
                        const bool in = p[0] >= 0 && p[0] <= w && p[1] >= 0 && p[1] <= h;
                        if (!in) ok = ok && d[0] == 0 && d[1] == 0 && d[2] == 0, ++empty;
                        else ok = ok && d[0] != 0 && d[1] != 0 && d[2] != 0;
                    }
            }
        std::printf("empty_zero: %d empty pixels\n", empty);
        CHECK(ok);
        CHECK(empty > 1000);
    }

    {   // no_transform_bits (P21-R14): with a lens map and Transform{} the output is the code of before's, bit for bit. The constants were
        // made with the code before this task (no `t` argument; build/t21/t2-hash.cpp, 2026-12-09): 1024 x 683, angle 5, a crop
        const int w = 1024, h = 683;
        const Px px = picture(w, h);
        const LensMap m(prof, LensCorrection{}, w, h);
        Geometry g;
        g.angle = 5, g.cx = 0.45, g.cy = 0.5, g.w = 0.8, g.h = 0.7;
        const uint64_t a = fnv(render(px, w, h, &m, g, Transform{}));
        g.turn = 1, g.mirror = true;
        const uint64_t b = fnv(render(px, w, h, &m, g, Transform{}));
        std::printf("no_transform_bits: 0x%016llx 0x%016llx\n", (unsigned long long)a, (unsigned long long)b);
        CHECK(a == 0x436feb28dd660734ull);
        CHECK(b == 0x0e41312d2af6791dull);
        // Off with guides and Constrain is no transform too
        Transform idle;
        idle.guides = {kLeft, kRight};
        idle.constrain = true;
        CHECK(fnv(render(px, w, h, &m, g, idle)) == b);
    }

    {   // throws_without_work (P21-R5): no map and no transform is apply_geometry's path
        const Px px = picture(16, 12);
        Px out(16 * 12 * 3);
        bool t1 = false, t2 = false, t3 = false;
        try { lens_geometry_fill(Samples<float>{px}, 16, 12, nullptr, Geometry{}, Transform{}, 0, 16 * 12, out.data()); } catch (const std::invalid_argument&) { t1 = true; }
        try { apply_lens_geometry(Samples<float>{px}, 16, 12, nullptr, Geometry{}, Transform{}); } catch (const std::invalid_argument&) { t2 = true; }
        try { apply_lens_geometry_from(Samples<float>{px}, 16, 12, 16, 12, nullptr, Geometry{}, Transform{}); } catch (const std::invalid_argument&) { t3 = true; }
        CHECK(t1 && t2 && t3);
    }

    {   // orient_conjugate (Review Focus 1, P21-R6): the render of the stepped geometry with the stepped transform is the render stepped
        const int w = 1024, h = 683;
        const Px px = coordinates(w, h);
        Transform off = kT1;   // guides kept while Off (not used)
        off.guides = {kLeft, kRight};
        const Transform gd = guided({kLeft, kRight}, kT1);
        Geometry g1;
        g1.turn = 1, g1.mirror = true;
        Geometry a5;
        a5.angle = 5;
        double worst_guided = 0;
        int lone_guided = 0;
        bool bits = true;
        // how: 0 rotate_right (clockwise), 1 rotate_left, 2 flip_horizontal, 3 flip_vertical
        const auto step = [](int how, const Geometry& g) {
            return how == 0 ? rotate_right(g) : how == 1 ? rotate_left(g) : how == 2 ? flip_horizontal(g) : flip_vertical(g);
        };
        const auto stept = [](int how, const Transform& t) {
            return how == 0 ? rotate_right(t) : how == 1 ? rotate_left(t) : how == 2 ? flip_horizontal(t) : flip_vertical(t);
        };
        for (int how = 0; how < 4; ++how)
            for (const Geometry& g : {Geometry{}, g1, a5})
                for (const Transform& t : {kT1, off, gd}) {
                    const PxSize o = geometry_size(w, h, g);
                    const Px a = turned(render(px, w, h, nullptr, g, t), o.w, o.h, how);
                    const Px b = render(px, w, h, nullptr, step(how, g), stept(how, t));
                    if (a.size() != b.size()) {
                        CHECK(a.size() == b.size());
                        continue;
                    }
                    int lone = 0;
                    const double d = worst_diff(a, b, lone);
                    if (t.upright == Upright::Guided) worst_guided = std::max(worst_guided, d), lone_guided = std::max(lone_guided, lone);
                    else bits = bits && same_bits(a, b);   // angle 0 and angle 5
                }
        std::printf("orient_conjugate: sliders (angle 0 and 5) bit for bit %d; Guided max %.3e px (%d lone empty)\n", int(bits), worst_guided,
                    lone_guided);
        CHECK(bits);
        CHECK(worst_guided <= kOrientGuidedPx);
        CHECK(lone_guided <= 2 * (w + h));   // only along the edge of the empty area
        // four rotate_right, two flip_horizontal: the first value exactly (the guides' shares are dyadic, so 1 - x is exact)
        Transform d = sliders(-30, 20, 3, 10, 110, 5, -5);
        d.upright = Upright::Guided;
        d.guides = {{{0.125, 0.25}, {0.0625, 0.875}}, {{0.875, 0.25}, {0.9375, 0.875}}};
        CHECK(rotate_right(rotate_right(rotate_right(rotate_right(d)))) == d);
        CHECK(flip_horizontal(flip_horizontal(d)) == d);
        CHECK(rotate_left(rotate_right(d)) == d && flip_vertical(flip_vertical(d)) == d);
        CHECK(rotate_right(Transform{}) == Transform{} && !std::signbit(rotate_right(Transform{}).horizontal));   // a default stays +0
    }

    {   // orient_conjugate_solved (plan 21b Review Focus 2, P21b-R6): a found mode's solved values move with the step, and the render of the
        // stepped geometry with the stepped transform is the render stepped, bit for bit (angle 0, no crop)
        const int w = 1024, h = 683;
        const Px px = coordinates(w, h);
        Geometry g1;
        g1.turn = 1, g1.mirror = true;
        bool bits = true;
        for (int how = 0; how < 4; ++how)
            for (const Geometry& g : {Geometry{}, g1})
                for (const Transform& t : {kVs, kFs}) {
                    const PxSize o = geometry_size(w, h, g);
                    const Geometry sg = how == 0 ? rotate_right(g) : how == 1 ? rotate_left(g) : how == 2 ? flip_horizontal(g) : flip_vertical(g);
                    const Transform st = how == 0 ? rotate_right(t) : how == 1 ? rotate_left(t) : how == 2 ? flip_horizontal(t) : flip_vertical(t);
                    bits = bits && same_bits(turned(render(px, w, h, nullptr, g, t), o.w, o.h, how), render(px, w, h, nullptr, sg, st));
                }
        std::printf("orient_conjugate_solved: bit for bit %d\n", int(bits));
        CHECK(bits);
        for (const Transform& t : {kVs, kFs}) {
            CHECK(rotate_right(rotate_right(rotate_right(rotate_right(t)))) == t && rotate_left(rotate_left(rotate_left(rotate_left(t)))) == t);
            CHECK(flip_horizontal(flip_horizontal(t)) == t && flip_vertical(flip_vertical(t)) == t && rotate_left(rotate_right(t)) == t);
            CHECK(rotate_right(t).solved != t.solved && flip_horizontal(t).solved != t.solved);
        }
    }

    {   // constrain (P21-R7)
        const int w = 1024, h = 683;
        const Transform t = sliders(-60, 0, 0, 0, 100, 0, 0);
        const Geometry r = constrain_crop(Geometry{}, t, w, h);
        bool threw = false;
        try { check_geometry(r); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(!threw);
        const TransformMap map(t, w, h);
        const auto box_inside = [&](const Geometry& b, double grow) {   // 257 points per edge
            const double ex = b.w * w / 2 * grow, ey = b.h * h / 2 * grow, cx = b.cx * w, cy = b.cy * h;
            const double cs = std::cos(b.angle * kRad), sn = std::sin(b.angle * kRad);
            for (int e = 0; e < 4; ++e)
                for (int i = 0; i <= 256; ++i) {
                    const double s = -1 + 2 * (i / 256.0);
                    const double dx = e < 2 ? s * ex : (e == 2 ? -ex : ex), dy = e < 2 ? (e == 0 ? -ey : ey) : s * ey;
                    const Vec2 src = map.source({cx + cs * dx + sn * dy, cy - sn * dx + cs * dy});
                    if (!(src[0] >= 0 && src[0] <= w && src[1] >= 0 && src[1] <= h)) return false;
                }
            return true;
        };
        const double k = r.w;
        std::printf("constrain: k %.9f (w %.9f h %.9f)\n", k, r.w, r.h);
        CHECK(k < 1 && k > kMinConstrain && std::abs(r.h - k) < 1e-15 && r.cx == 0.5 && r.cy == 0.5);
        CHECK(box_inside(r, 1));
        CHECK(!box_inside(r, (k + 1e-6) / k));
        // a turned, rotated box
        Geometry g;
        g.turn = 1, g.angle = 4, g.w = 0.9, g.h = 0.9, g.cx = 0.5, g.cy = 0.5;
        const Geometry r2 = constrain_crop(g, t, w, h);
        CHECK(r2.angle == 4 && r2.turn == 1 && r2.w < g.w);
        // !acts(): fit_inside alone
        Geometry big;
        big.cx = 0.9, big.w = 0.5;
        CHECK(constrain_crop(big, Transform{}, w, h) == fit_inside(big, w, h));
        // the centre outside the picture moves to T(the frame's centre)
        Geometry left;
        left.cx = 0.1, left.w = 0.1, left.h = 0.1;
        const Transform right = sliders(0, 0, 0, 0, 100, 50, 0);
        const Geometry r3 = constrain_crop(left, right, w, h);
        CHECK(std::abs(r3.cx - 0.75) < 1e-12 && std::abs(r3.cy - 0.5) < 1e-12);
        // final review I1: a fit only ever shrinks, so the caller fits from the crop the gesture started with. From a crop already fitted at -80 the fit at -10
        // stays small (the ratchet); from the start crop it is the fresh fit, and a crop whose centre is covered keeps its centre
        Geometry start;
        start.cx = 0.6, start.cy = 0.45, start.w = 0.8, start.h = 0.8;
        const Transform far = sliders(-80, 0, 0, 0, 100, 0, 0), near = sliders(-10, 0, 0, 0, 100, 0, 0);
        const Geometry at_far = constrain_crop(start, far, w, h), fresh_near = constrain_crop(start, near, w, h);
        const Geometry ratchet = constrain_crop(at_far, near, w, h);
        CHECK(fresh_near.w > at_far.w && fresh_near.h > at_far.h);   // -10 needs less of a shrink than -80
        CHECK(ratchet.w == at_far.w && ratchet.h == at_far.h);        // the ratchet: it never grows back
        CHECK(fresh_near.cx == start.cx && fresh_near.cy == start.cy && at_far.cx == start.cx && at_far.cy == start.cy);   // covered centre: not moved
    }

    {   // guided (P21-R8): the guides straight within 0.05 degrees after U
        const int w = 1024, h = 683;
        const std::vector<std::vector<GuideLine>> sets = {
            {kLeft, kRight},                                                                            // two verticals
            {{{0.1, 0.2}, {0.9, 0.25}}, {{0.1, 0.8}, {0.9, 0.75}}},                                     // two horizontals
            {{{0.3, 0.1}, {0.32, 0.9}}, {{0.1, 0.5}, {0.9, 0.52}}},                                     // one of each
            {kLeft, kRight, {{0.2, 0.5}, {0.8, 0.51}}},                                                 // two verticals and a horizontal
            {kLeft, kRight, {{0.2, 0.15}, {0.8, 0.15}}, {{0.1, 0.85}, {0.9, 0.85}}},                    // four
        };
        double worst = 0;
        for (const auto& s : sets) {
            const std::optional<Mat3> u = guided_upright(s, w, h);
            CHECK(u.has_value());
            if (!u) continue;
            for (const GuideLine& g : s) worst = std::max(worst, std::abs(guide_off_deg(*u, g, w, h)));
            const Vec2 c = project(*u, {0, 0});
            CHECK(std::hypot(c[0], c[1]) * w / 2 <= 1e-9);   // the frame's centre stays (px)
            CHECK(guided_upright(s, w, h)->m == u->m);       // deterministic
        }
        std::printf("guided: the worst guide %.3e degrees off\n", worst);
        CHECK(worst <= kGuideDegrees);
        // two straight verticals: U is the identity
        const std::optional<Mat3> id = guided_upright({{{0.3, 0.1}, {0.3, 0.9}}, {{0.7, 0.2}, {0.7, 0.8}}}, w, h);
        CHECK(id.has_value());
        if (id)
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) CHECK(std::abs(id->m[size_t(i)][size_t(j)] - (i == j ? 1.0 : 0.0)) <= 1e-9);
        // the render straightens them: kLeft's two ends land on one x in the transformed frame
        const Mat3 T = transform_matrix(guided({kLeft, kRight}), w, h);
        const Vec2 a = project(T, {kLeft.a[0] * w, kLeft.a[1] * h}), b = project(T, {kLeft.b[0] * w, kLeft.b[1] * h});
        CHECK(std::abs(std::atan2(b[0] - a[0], b[1] - a[1])) / kRad <= kGuideDegrees);
    }

    {   // guided_bad (Review Focus 6): nullopt and no throw; ends on [0, 1] are fine
        const int w = 1024, h = 683;
        const GuideLine v{{0.3, 0.1}, {0.32, 0.9}};
        bool threw = false;
        try {
            CHECK(!guided_upright({v}, w, h));                                                   // one
            CHECK(!guided_upright({v, v}, w, h));                                                // the same line twice
            CHECK(!guided_upright({v, {{0.305, 0.3}, {0.315, 0.7}}}, w, h));                     // a piece of the same line
            CHECK(!guided_upright({v, {{0.5, 0.5}, {0.5, 0.5}}}, w, h));                         // length 0
            CHECK(!guided_upright({v, {{0.5, 0.5}, {0.505, 0.51}}}, w, h));                      // under 2 % of the long side
            CHECK(!guided_upright({{{0.2, 0.1}, {0.1, 0.9}}, {{0.5, 0.1}, {0.5, 0.9}}, {{0.8, 0.1}, {0.8, 0.9}}}, w, h));   // no one vanishing point
            CHECK(guided_upright({{{0, 0}, {0, 1}}, {{1, 0}, {1, 1}}}, w, h).has_value());       // the frame's own sides
            (void)guided_upright({{{0.1, 0.1}, {0.9, 0.9}}, {{0.9, 0.1}, {0.1, 0.9}}}, w, h);    // crossing
            (void)guided_upright({{{0, 0}, {1, 1}}, {{1, 0}, {0, 1}}, {{0, 0.5}, {1, 0.5}}, {{0.5, 0}, {0.5, 1}}}, w, h);
        } catch (...) {
            threw = true;
        }
        CHECK(!threw);
        // an unsolved Guided renders as no transform would (the identity map)
        const Transform bad = guided({{{0.2, 0.1}, {0.1, 0.9}}, {{0.5, 0.1}, {0.5, 0.9}}, {{0.8, 0.1}, {0.8, 0.9}}});
        CHECK(bad.acts() && TransformMap(bad, w, h).identity() && transform_matrix(bad, w, h) == transform_matrix(Transform{}, w, h));
    }

    {   // extremes (Review Focus 2): every slider at its ends together (2^7), with and without Guided's U: points finite or NaN, renders finite
        const int w = 64, h = 43;
        const Px px = picture(w, h);
        const LensMap m(prof, LensCorrection{}, w, h);
        bool ok = true;
        for (int bits = 0; bits < 128; ++bits)
            for (const bool gd : {false, true}) {
                const auto e = [&](int b, double lo, double hi) { return bits >> b & 1 ? hi : lo; };
                Transform t = sliders(e(0, -100, 100), e(1, -100, 100), e(2, -10, 10), e(3, -100, 100), e(4, 50, 150), e(5, -100, 100),
                                      e(6, -100, 100));
                if (gd) t = guided({kLeft, kRight}, t);
                const TransformMap map(t, w, h);
                for (int j = 0; j <= 8; ++j)
                    for (int i = 0; i <= 8; ++i) {
                        const Vec2 s = map.source({w * i / 8.0, h * j / 8.0});
                        ok = ok && ((std::isfinite(s[0]) && std::isfinite(s[1])) || (std::isnan(s[0]) && std::isnan(s[1])));
                    }
                ok = ok && finite(render(px, w, h, &m, Geometry{}, t)) && finite(render(px, w, h, nullptr, Geometry{}, t));
                const Geometry c = constrain_crop(Geometry{}, t, w, h);
                ok = ok && std::isfinite(c.w) && c.w > 0;
            }
        CHECK(ok);
    }

    {   // tiny (Review Focus 2): 1 x 1, 2 x 3, 3 x 64, 64 x 3 finish and are finite
        bool ok = true;
        for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{3, 64}, std::pair{64, 3}}) {
            const Px px = picture(w, h);
            const LensMap m(prof, LensCorrection{}, w, h);
            for (const Transform& t : {kT1, sliders(100, 100, 10, 100, 150, 100, 100), guided({kLeft, kRight}, kT1)}) {
                Geometry g;
                g.angle = 5;
                ok = ok && finite(render(px, w, h, nullptr, Geometry{}, t)) && finite(render(px, w, h, &m, g, t));
                (void)constrain_crop(g, t, w, h);
                (void)guided_upright({kLeft, kRight}, w, h);
            }
        }
        CHECK(ok);
    }

    return check_result();
}
