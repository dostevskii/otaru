// test_mask (mask_units): plan 24 task 2 (P24-R2..R4): the mask model, SpektraLab's formulas with Density, and the S frame
// (mask_frame against upright_point). Plan 25b task 2 (P25b-R2): the moire value's range and ==. Plan 29 task 5: a stroke covers by
// its largest dab (feather_width, hard_same). CPU, no files.
#include "check.hpp"
#include "engine/geometry.hpp"
#include "engine/mask.hpp"
#include "engine/settings.hpp"
#include "engine/transform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <stdexcept>
#include <vector>

namespace {

using namespace otaru;

double s01(double t) { return t * t * (3 - 2 * t); }
double smooth(double e0, double e1, double x) { return e0 == e1 ? (x < e0 ? 0.0 : 1.0) : s01(std::clamp((x - e0) / (e1 - e0), 0.0, 1.0)); }

// S point from a metric point on aspect a (W / H)
Vec2 from_metric(Vec2 p, double a) {
    const double ax = a >= 1 ? 1 : a, ay = a >= 1 ? 1 / a : 1;
    return {p[0] / ax, p[1] / ay};
}

Plane plane(int w, int h, float v = 0) { return {w, h, std::vector<float>(size_t(w) * size_t(h), v)}; }

// Plan 29 decision 9 in its closed form, in double (the reference of the reference): each stroke (from a start dab) covers a texel
// by c = the largest a = F (1 - smoothstep(h, 1, rho)) of its dabs (rho < 1), then folds once: paint v + c max(D - v, 0), erase
// v (1 - c D)
std::vector<double> stamp_ref(int w, int h, std::vector<double> v, const std::vector<Dab>& dabs) {
    const double L = std::max(w, h);
    for (size_t s = 0; s < dabs.size();) {
        size_t e = s + 1;
        while (e < dabs.size() && !dabs[e].start) ++e;
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) {
                double c = 0;
                for (size_t k = s; k < e; ++k) {
                    const Dab& d = dabs[k];
                    const double rho = std::hypot(i + 0.5 - d.x * L, j + 0.5 - d.y * L) / (d.r * L);
                    if (rho < 1) c = std::max(c, d.flow * (1 - smooth(d.hard, 1, rho)));
                }
                const Dab& d = dabs[s];
                double& x = v[size_t(j) * size_t(w) + size_t(i)];
                x = d.erase ? x * (1 - c * d.density) : x + c * std::max(d.density - x, 0.0);
            }
        s = e;
    }
    return v;
}

// Before plan 29 (the reference of what changed): every dab folded on its own, alpha0 = 1 - (1 - F)^(1/20), in double
std::vector<double> stamp_old(int w, int h, std::vector<double> v, const std::vector<Dab>& dabs) {
    const double L = std::max(w, h);
    for (const Dab& d : dabs) {
        const double a0 = 1 - std::pow(1 - double(d.flow), 1.0 / 20);
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) {
                const double rho = std::hypot(i + 0.5 - d.x * L, j + 0.5 - d.y * L) / (d.r * L);
                if (!(rho < 1)) continue;
                const double a = a0 * (1 - smooth(d.hard, 1, rho));
                double& x = v[size_t(j) * size_t(w) + size_t(i)];
                x = d.erase ? x * (1 - a * d.density) : x + a * std::max(d.density - x, 0.0);
            }
    }
    return v;
}

Stroke stroke(std::vector<Vec2> pts, double r, double feather, double flow, double density, bool erase = false) {
    Stroke s;
    s.r = r, s.feather = feather, s.flow = flow, s.density = density, s.erase = erase;
    for (Vec2 p : pts) s.pts.push_back(pack_point(p));
    return s;
}

void stamp_stroke(Plane& p, const Stroke& s) {
    const std::vector<Dab> d = stroke_dabs(s, double(p.w) / p.h);
    stamp_cpu(p, d);
}

void linear_center() {
    MaskPart p;
    p.kind = PartKind::linear;
    p.a = {0.2, 0.5};
    p.b = {0.8, 0.5};
    const double a = 1.5;
    CHECK_NEAR(linear_value(p, {0.5, 0.5}, a), 0.5, 1e-12);
    CHECK_NEAR(linear_value(p, {0.5, 0.05}, a), 0.5, 1e-12);
    CHECK(linear_value(p, {0.2, 0.5}, a) == 1);
    CHECK(linear_value(p, {0.8, 0.5}, a) == 0);
    CHECK(linear_value(p, {0.05, 0.9}, a) == 1);    // before a
    CHECK(linear_value(p, {0.95, 0.1}, a) == 0);    // after b
    CHECK_NEAR(linear_value(p, {0.35, 0.3}, a), 1 - s01(0.25), 1e-12);
    // a diagonal on 3:2: the middle line is normal to b - a in metric, not in S
    p.a = {0.2, 0.2};
    p.b = {0.8, 0.8};
    CHECK_NEAR(linear_value(p, {0.46, 0.59}, a), 0.5, 1e-12);   // (0.5, 0.5) + 0.1 (-0.4, 0.6) metric = (-0.04, +0.09) in S
    CHECK(std::abs(linear_value(p, {0.54, 0.41}, a) - 0.5) < 1e-12);
    p.b = p.a;   // a = b: 0
    CHECK(linear_value(p, {0.2, 0.2}, a) == 0);
    CHECK(linear_value(p, {0.7, 0.1}, a) == 0);
}

void radial() {
    const double a = 1.5;
    MaskPart r;
    r.kind = PartKind::radial;
    r.centre = {0.4, 0.6};
    r.rx = 0.3;
    r.ry = 0.1;
    r.angle = 30;
    r.feather = 0.5;
    const Vec2 cm{0.4, 0.6 / a};   // the centre in metric
    const double c = std::cos(30 * std::numbers::pi / 180), s = std::sin(30 * std::numbers::pi / 180);
    const auto major = [&](double k) { return from_metric({cm[0] + k * c, cm[1] + k * s}, a); };    // + clockwise, y down
    const auto minor = [&](double k) { return from_metric({cm[0] - k * s, cm[1] + k * c}, a); };
    CHECK(radial_value(r, r.centre, a) == 1);
    CHECK_NEAR(radial_value(r, major(0.27), a), 1 - s01(0.8), 1e-9);   // d = 0.9
    CHECK_NEAR(radial_value(r, minor(0.075), a), 1 - s01(0.5), 1e-9);  // d = 0.75
    CHECK_NEAR(radial_value(r, major(0.12), a), 1, 1e-12);             // d = 0.4: inside 1 - f
    CHECK(radial_value(r, major(0.3), a) <= 1e-12);                    // on the ellipse
    CHECK(radial_value(r, major(0.31), a) == 0);
    CHECK(radial_value(r, minor(0.2), a) == 0);
    CHECK(radial_value(r, {0.95, 0.05}, a) == 0);
    CHECK(radial_value(r, from_metric({cm[0] + 0.2, cm[1]}, a), a) == 0);   // 0.2 along x: d = 1.15 (the minor axis is near)
    r.feather = 0;   // a step at d = 1
    CHECK(radial_value(r, major(0.2997), a) == 1);
    CHECK(radial_value(r, major(0.3003), a) == 0);
    CHECK(radial_value(r, minor(0.0999), a) == 1);
    // rx = ry on 3:2 is a circle in long-side units
    MaskPart o;
    o.kind = PartKind::radial;
    o.centre = {0.5, 0.5};
    o.rx = o.ry = 0.2;
    o.feather = 1;
    const double vx = radial_value(o, {0.6, 0.5}, a), vy = radial_value(o, {0.5, 0.65}, a);
    CHECK_NEAR(vx, 1 - s01(0.5), 1e-12);
    CHECK_NEAR(vx, vy, 1e-12);
    CHECK(radial_value(o, {0.5, 0.6}, a) > vx + 0.1);   // 0.1 in S y is only 0.0667 metric
}

void joins() {
    const double v[] = {0, 0.5, 1};
    for (double m : v)
        for (double c : v) {
            CHECK_NEAR(join(m, c, Join::add, false), m + c - m * c, 1e-15);
            CHECK_NEAR(join(m, c, Join::subtract, false), m * (1 - c), 1e-15);
            CHECK_NEAR(join(m, c, Join::intersect, false), m * c, 1e-15);
            for (Join j : {Join::add, Join::subtract, Join::intersect}) CHECK(join(m, c, j, true) == join(m, 1 - c, j, false));
        }
    CHECK(join(0.5, 0.5, Join::add, false) == 0.75);
    CHECK(join(0.5, 0.5, Join::subtract, false) == 0.25);
    CHECK(join(0.5, 0.5, Join::intersect, false) == 0.25);
    CHECK(join(0, 1, Join::add, true) == 0);
    CHECK(join(1, 0, Join::subtract, true) == 0);
    CHECK(join(1, 0, Join::intersect, true) == 1);
}

void dab() {
    // one stroke of one point: its dab's values
    const Stroke s = stroke({{0.25, 0.75}}, 0.03, 40, 50, 70);
    const std::vector<Dab> d = stroke_dabs(s, 2.0);
    CHECK(d.size() == 1);
    if (d.size() == 1) {
        const Vec2 p = unpack_point(s.pts[0]);
        CHECK(d[0].x == p[0] && std::abs(d[0].y - p[1] / 2) <= 1e-16 && d[0].r == 0.03 && !d[0].erase);
        CHECK(d[0].flow == float(0.5) && d[0].start);   // plan 29: flow is the stroke's strength
        CHECK(d[0].hard == float(0.6) && d[0].density == float(0.7));
    }
    // flow, feather and density outside 0..100 are clamped (SpektraLab drawn())
    const Dab c = stroke_dabs(stroke({{0.5, 0.5}}, 0.03, -10, 150, 130), 1.0)[0];
    CHECK(c.flow == 1 && c.hard == 1 && c.density == 1);
    const Dab z = stroke_dabs(stroke({{0.5, 0.5}}, 0.03, 120, -5, -1), 1.0)[0];
    CHECK(z.flow == 0 && z.hard == 0 && z.density == 0);
    Plane big = plane(16, 16);   // a huge radius: the rectangle clamped before int
    const Dab huge{0.5, 0.5, 1e12, 0.5f, 1.0f, 1.0f, false};
    stamp_cpu(big, std::span<const Dab>(&huge, 1));
    CHECK(std::all_of(big.v.begin(), big.v.end(), [](float v) { return v == 0.5f; }));
    // a dab on texel (32, 32)'s centre, r 10 texels: the centre F, rho >= 1 zero, feather 0 / 50 / 100
    for (double feather : {0.0, 50.0, 100.0}) {
        Plane p = plane(64, 64);
        const Dab one{32.5 / 64, 32.5 / 64, 10.0 / 64, 0.3f, float(1 - feather / 100), 1.0f, false};
        stamp_cpu(p, std::span<const Dab>(&one, 1));
        CHECK(p.v[32 * 64 + 32] == 0.3f);
        double worst = 0;
        for (int j = 0; j < 64; ++j)
            for (int i = 0; i < 64; ++i) {
                const double rho = std::hypot(i - 32.0, j - 32.0) / 10;
                const double want = rho >= 1 ? 0 : 0.3 * (1 - smooth(1 - feather / 100, 1, rho));
                const float got = p.v[size_t(j) * 64 + size_t(i)];
                if (rho >= 1) CHECK(got == 0);
                worst = std::max(worst, std::abs(got - want));
            }
        CHECK(worst <= 1e-6);
        if (feather == 0) CHECK(p.v[32 * 64 + 41] == 0.3f);   // rho 0.9, hard: F
        if (feather == 100) CHECK(p.v[32 * 64 + 41] < 0.01f);
    }
}

void spacing() {
    const double a = 1.5;
    const Stroke s = stroke({{0.1, 0.5}, {0.6, 0.5}}, 0.05, 50, 100, 100);
    const std::vector<Dab> d = stroke_dabs(s, a);
    const Vec2 p0 = unpack_point(s.pts[0]), p1 = unpack_point(s.pts[1]);
    const double len = p1[0] - p0[0], step = 0.005;
    CHECK(!d.empty() && d[0].x == p0[0] && std::abs(d[0].y - p0[1] / a) <= 1e-15);
    CHECK(d.size() == size_t(1 + std::floor(len / step + 1e-9)));
    for (size_t i = 1; i < d.size(); ++i) CHECK_NEAR(std::hypot(d[i].x - d[i - 1].x, d[i].y - d[i - 1].y), step, 1e-12);
    CHECK(len - (d.back().x - d[0].x) < step);
    // the spacing runs on over a short segment and a corner of collinear points
    const Stroke t = stroke({{0.1, 0.5}, {0.1012, 0.5}, {0.1027, 0.5}, {0.4, 0.5}}, 0.05, 50, 100, 100);
    const std::vector<Dab> e = stroke_dabs(t, a);
    CHECK(e.size() > 50);
    for (size_t i = 1; i < e.size(); ++i) CHECK_NEAR(e[i].x - e[i - 1].x, step, 1e-12);
    // a turn: each dab 0.1 r along the path from the one before
    const Stroke u = stroke({{0.1, 0.1}, {0.5, 0.1}, {0.5, 0.6}}, 0.02, 50, 100, 100);
    const std::vector<Dab> f = stroke_dabs(u, 1.0);
    const Vec2 c = unpack_point(u.pts[1]);
    for (size_t i = 1; i < f.size(); ++i) {
        const bool before = f[i - 1].y == f[0].y, after = f[i].x == c[0];
        const double arc = before && after ? (c[0] - f[i - 1].x) + (f[i].y - c[1]) : std::hypot(f[i].x - f[i - 1].x, f[i].y - f[i - 1].y);
        CHECK_NEAR(arc, 0.002, 1e-12);
    }
}

void flow() {
    for (double F : {20.0, 50.0, 80.0}) {
        Plane p = plane(400, 200);
        stamp_stroke(p, stroke({{0.1, 0.5}, {0.9, 0.5}}, 0.02, 0, F, 100));
        double worst = 0;
        for (int i = 120; i < 280; ++i) worst = std::max(worst, std::abs(p.v[100 * 400 + size_t(i)] - F / 100));
        // a vertical stroke on column 200's texel centres: aspect 2's y metric (H / L = 0.5) in the spacing
        Plane q = plane(400, 200);
        stamp_stroke(q, stroke({{200.5 / 400, 0.1}, {200.5 / 400, 0.9}}, 0.02, 0, F, 100));
        for (int j = 40; j < 160; ++j) worst = std::max(worst, std::abs(q.v[size_t(j) * 400 + 200] - F / 100));
        std::printf("  flow %g: max |centre line - F| = %.2e\n", F, worst);
        CHECK(worst <= 1e-5);
    }
}

void erase() {
    const std::vector<Vec2> path{{0.1, 0.2}, {0.5, 0.7}, {0.9, 0.3}};
    const Stroke paint = stroke(path, 0.06, 50, 70, 80), rub = stroke(path, 0.04, 30, 40, 50, true);   // D < 1 both
    Plane p = plane(120, 80);
    stamp_stroke(p, paint);
    stamp_stroke(p, rub);
    std::vector<Dab> all = stroke_dabs(paint, 1.5);
    const std::vector<Dab> r = stroke_dabs(rub, 1.5);
    all.insert(all.end(), r.begin(), r.end());
    const std::vector<double> want = stamp_ref(120, 80, std::vector<double>(120 * 80, 0.0), all);
    double worst = 0, most = 0;
    for (size_t i = 0; i < want.size(); ++i) worst = std::max(worst, std::abs(p.v[i] - want[i])), most = std::max(most, want[i]);
    CHECK(worst <= 1e-5);
    CHECK(most > 0.1);   // something stayed
    Plane z = plane(120, 80);
    stamp_stroke(z, rub);
    CHECK(std::all_of(z.v.begin(), z.v.end(), [](float v) { return v == 0; }));
}

void density() {
    const Stroke s = stroke({{0.1, 0.4}, {0.8, 0.6}}, 0.08, 30, 60, 50);
    Plane p = plane(120, 80);
    float last = 0;
    for (int k = 0; k < 10; ++k) {
        stamp_stroke(p, s);
        CHECK(*std::max_element(p.v.begin(), p.v.end()) <= 0.5f);
        const float c = p.v[40 * 120 + 54];
        CHECK(c > last);
        last = c;
    }
    std::printf("  density 0.5 x 10: centre %.6f\n", last);
    CHECK(last >= 0.499f);
    Plane q = plane(120, 80, 0.8f);   // above D: unchanged
    stamp_stroke(q, s);
    CHECK(std::all_of(q.v.begin(), q.v.end(), [](float v) { return v == 0.8f; }));
    // D = 1 is SpektraLab's blend bit for bit: paint v <- a (1 - v) + v, erase v <- v (1 - a). Hard dabs on texel centres (r 3.7
    // texels: no texel near rho = 1), so a is F or 0 whatever the rho arithmetic; each dab its own stroke (start, plan 29).
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u01(0, 1);
    Plane b = plane(48, 32);
    for (float& v : b.v) v = u01(rng);
    std::vector<float> ref = b.v;
    std::vector<Dab> ds;
    for (int k = 0; k < 40; ++k)
        ds.push_back({(int(rng() % 48) + 0.5) / 48, (int(rng() % 32) + 0.5) / 48, 3.7 / 48, u01(rng), 1.0f, 1.0f, k % 3 == 2, true});
    stamp_cpu(b, ds);
    for (const Dab& d : ds)
        for (int j = 0; j < 32; ++j)
            for (int i = 0; i < 48; ++i) {
                if (std::hypot(i + 0.5 - d.x * 48, j + 0.5 - d.y * 48) >= 3.7) continue;
                float& v = ref[size_t(j) * 48 + size_t(i)];
                const float a = d.flow;
                v = d.erase ? v * (1.0f - a) : a * (1.0f - v) + v;
            }
    CHECK(b.v == ref);
}

void dab_prefix() {
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> u(0.05, 0.95);
    std::vector<Vec2> pts;
    for (int i = 0; i < 9; ++i) pts.push_back({u(rng), u(rng)});
    for (int k = 1; k <= 5; ++k)
        for (int n : {1, 4}) {
            const StrokeRef a(stroke({pts.begin(), pts.begin() + k}, 0.03, 20, 80, 90));
            const StrokeRef b(stroke({pts.begin(), pts.begin() + k + n}, 0.03, 20, 80, 90));
            const std::vector<Dab> da = stroke_dabs(*a, 1.5), db = stroke_dabs(*b, 1.5);
            CHECK(a.get() != b.get());
            CHECK(da.size() < db.size());
            CHECK(da.size() <= db.size() && std::equal(da.begin(), da.end(), db.begin()));
        }
}

// plan 29 (decision 9): a straight stroke's edge (0.1 < v < 0.9 across it, in r) for feather 0, 25, 50, 81, 100, now (stamp_cpu)
// and before (stamp_old). Now it is the smoothstep's 0.1..0.9 part of the feather: 0.6084 feather / 100; 81 against 50 is 1.62.
void feather_width() {
    const int W = 800, H = 400;
    const double r = 0.1, rt = r * W;   // 80 texels
    const Vec2 a{0.1, 200.5 / 400}, b{0.9, 200.5 / 400};   // on row 200's texel centres
    // where the column x = 400 crosses `level` going down from the centre line, in r (linear between texels)
    const auto cross = [&](const auto& v, double level) {
        for (int j = 200; j < H - 1; ++j) {
            const double v0 = v[size_t(j) * W + 400], v1 = v[size_t(j + 1) * W + 400];
            if (v0 >= level && v1 < level) return (j - 200 + (v0 - level) / (v0 - v1)) / rt;
        }
        return -1.0;
    };
    double w50 = 0, w81 = 0, o50 = 0, o81 = 0;
    for (const double f : {0.0, 25.0, 50.0, 81.0, 100.0}) {
        const Stroke s = stroke({a, b}, r, f, 100, 100);
        Plane p = plane(W, H);
        stamp_stroke(p, s);
        const std::vector<double> old = stamp_old(W, H, std::vector<double>(size_t(W) * H, 0.0), stroke_dabs(s, double(W) / H));
        const double now_w = cross(p.v, 0.1) - cross(p.v, 0.9), old_w = cross(old, 0.1) - cross(old, 0.9);
        std::printf("  feather %3.0f: edge 0.1..0.9 now %.4f r (want %.4f), before %.4f r\n", f, now_w, 0.6084 * f / 100, old_w);
        CHECK(std::abs(now_w - 0.6084 * f / 100) <= 1.5 / rt);   // within a texel and a half
        if (f == 50) w50 = now_w, o50 = old_w;
        if (f == 81) w81 = now_w, o81 = old_w;
    }
    std::printf("  feather_width: 81 / 50 now %.3f (%.4f r wider), before %.3f (%.4f r wider)\n", w81 / w50, w81 - w50, o81 / o50, o81 - o50);
    CHECK(w81 / w50 >= 1.5 && w81 / w50 <= 1.75);
}

// plan 29: feather 0 (a hard brush) at flow 100 is the shape it was (paint at D 1 and 0.6 over each other, an erase): stamp_cpu
// against stamp_old within 1e-5 off the hard-step edge texels (|rho - 1| < 1e-5)
void hard_same() {
    const int W = 240, H = 160;
    const std::vector<Stroke> strokes = {stroke({{0.1, 0.3}, {0.5, 0.6}, {0.9, 0.4}}, 0.06, 0, 100, 100),
                                         stroke({{0.2, 0.8}, {0.6, 0.2}}, 0.05, 0, 100, 60),
                                         stroke({{0.15, 0.45}, {0.8, 0.5}}, 0.03, 0, 100, 100, true)};
    Plane p = plane(W, H);
    std::vector<Dab> all;
    for (const Stroke& s : strokes) {
        const std::vector<Dab> d = stroke_dabs(s, double(W) / H);
        stamp_cpu(p, d);
        all.insert(all.end(), d.begin(), d.end());
    }
    const std::vector<double> old = stamp_old(W, H, std::vector<double>(size_t(W) * H, 0.0), all);
    const double L = std::max(W, H);
    double worst = 0, sum = 0;
    size_t edge = 0;
    for (int j = 0; j < H; ++j)
        for (int i = 0; i < W; ++i) {
            const bool on_edge = std::any_of(all.begin(), all.end(), [&](const Dab& d) {
                return std::abs(std::hypot(i + 0.5 - d.x * L, j + 0.5 - d.y * L) / (d.r * L) - 1) < 1e-5;
            });
            const size_t k = size_t(j) * W + size_t(i);
            sum += p.v[k];
            if (on_edge) ++edge;
            else worst = std::max(worst, std::abs(p.v[k] - old[k]));
        }
    std::printf("  hard_same: max |now - before| %.3g off %zu edge texels, mean v %.4f\n", worst, edge, sum / (W * H));
    CHECK(worst <= 1e-5);
    CHECK(sum > 0);
}

void frame_matches_upright() {
    const int W = 601, H = 401;
    std::mt19937 rng(11);
    double worst = 0, worst_rel = 0;
    int cases = 0, behind = 0;
    for (double angle : {0.0, 5.0})
        for (int turn = 0; turn < 4; ++turn)
            for (bool mirror : {false, true})
                for (int tf = 0; tf < 6; ++tf)
                    for (bool view : {false, true}) {
                        RenderSettings rs;
                        rs.geometry.angle = angle;
                        rs.geometry.turn = turn;
                        rs.geometry.mirror = mirror;
                        rs.geometry.cx = 0.46, rs.geometry.cy = 0.53, rs.geometry.w = 0.7, rs.geometry.h = 0.63;
                        Transform& t = rs.transform;
                        if (tf == 1) t.vertical = 35;
                        if (tf == 2) t.rotate = 4;
                        if (tf == 3) t.aspect = -40;
                        if (tf == 4) t.vertical = -60, t.horizontal = 30, t.rotate = -7, t.aspect = 25, t.scale = 80, t.x_offset = 10;
                        if (tf == 5)   // map_vs_exact's extreme: reaches behind (w <= kTfMinW)
                            t.vertical = 100, t.horizontal = 100, t.rotate = 10, t.aspect = 100, t.scale = 150, t.x_offset = 100, t.y_offset = 100;
                        const Mat3 f = mask_frame(rs, W, H, view);
                        const Geometry g = view ? view_geometry(rs.geometry) : rs.geometry;
                        const PxSize o = geometry_size(W, H, g);
                        ++cases;
                        for (int k = 0; k < 1000; ++k) {
                            const int u = int(rng() % unsigned(o.w)), v = int(rng() % unsigned(o.h));
                            const Vec2 want = upright_point(W, H, g, t, u, v);
                            const Vec2 s = mask_frame_point(f, {(u + 0.5) / o.w, (v + 0.5) / o.h});
                            if (std::isnan(want[0])) {
                                ++behind;
                                CHECK(std::isnan(s[0]) && std::isnan(s[1]));
                                continue;
                            }
                            const double e = std::max(std::abs(s[0] * W - want[0]), std::abs(s[1] * H - want[1]));
                            // near the picture 1e-6 px; a source far out near the horizon (up to 1e7 px) relatively, as map_vs_exact
                            const bool near = want[0] >= -W && want[0] <= 2 * W && want[1] >= -H && want[1] <= 2 * H;
                            const double rel = e / std::max(1.0, std::hypot(want[0], want[1]));
                            if (!(near ? e <= 1e-6 : rel <= 1e-12)) {
                                std::printf("  angle %g turn %d mirror %d tf %d view %d (%d, %d): %.3g px, rel %.3g\n", angle, turn, mirror, tf,
                                            view, u, v, e, rel);
                                CHECK(near ? e <= 1e-6 : rel <= 1e-12);
                            }
                            if (near) worst = std::max(worst, e);
                            else worst_rel = std::max(worst_rel, rel);
                        }
                    }
    std::printf("  %d cases x 1000 pixels, %d behind, max |mask_frame - upright_point| = %.3g px near the picture, %.3g relative far\n",
                cases, behind, worst, worst_rel);
    CHECK(behind > 0);
    // the identity: S is the output
    const Mat3 id = mask_frame(RenderSettings{}, W, H, false);
    const Vec2 c = mask_frame_point(id, {0.25, 0.75});
    CHECK_NEAR(c[0], 0.25, 1e-15);
    CHECK_NEAR(c[1], 0.75, 1e-15);
}

void frame_outside() {
    const int W = 300, H = 200;
    RenderSettings rs;
    rs.transform.vertical = 100;
    rs.transform.scale = 60;
    const Mat3 f = mask_frame(rs, W, H, false);
    const PxSize o = geometry_size(W, H, rs.geometry);
    Mask all;   // 1 everywhere in S
    MaskPart r;
    r.kind = PartKind::radial;
    r.rx = r.ry = 10;
    r.feather = 0;
    all.parts.push_back(r);
    int out = 0, in = 0;
    for (int v = 0; v < o.h; v += 3)
        for (int u = 0; u < o.w; u += 3) {
            const Vec2 p = upright_point(W, H, rs.geometry, rs.transform, u, v);
            const double e = std::min({std::abs(p[0]), std::abs(p[0] - W), std::abs(p[1]), std::abs(p[1] - H)});
            if (e < 1e-6) continue;   // on the frame's edge
            const bool inside = p[0] >= 0 && p[0] <= W && p[1] >= 0 && p[1] <= H;
            const float m = mask_value_cpu(all, {}, mask_frame_point(f, {(u + 0.5) / o.w, (v + 0.5) / o.h}), double(W) / H);
            CHECK(m == (inside ? 1.0f : 0.0f));
            ++(inside ? in : out);
        }
    std::printf("  %d inside, %d outside the picture\n", in, out);
    CHECK(out > 100 && in > 100);
    // behind (w <= kTfMinW): NaN, m 0
    Mat3 b;
    b.m = {{{1, 0, 0}, {0, 1, 0}, {0, 0, kTfMinW}}};
    CHECK(std::isnan(mask_frame_point(b, {0.5, 0.5})[0]));
    b.m[2][2] = -1;
    CHECK(mask_value_cpu(all, {}, mask_frame_point(b, {0.5, 0.5}), 1.5) == 0);
    CHECK(mask_value_cpu(all, {}, {0.5, 0.5}, 1.5) == 1);
    CHECK(mask_value_cpu(all, {}, {-0.01, 0.5}, 1.5) == 0);
}

void mask_value() {   // the fold in order: a linear added, a brush subtracted inverted, a radial intersected
    const double a = 1.5;
    Plane p = plane(96, 64);
    for (int j = 0; j < 64; ++j)
        for (int i = 0; i < 96; ++i) p.v[size_t(j) * 96 + size_t(i)] = float(i) / 95;   // 0 at the left texel centre, 1 at the right
    Mask m;
    MaskPart lin, br, rad;
    lin.kind = PartKind::linear, lin.a = {0.1, 0.5}, lin.b = {0.9, 0.5};
    br.kind = PartKind::brush, br.id = 7, br.join = Join::subtract, br.invert = true;
    rad.kind = PartKind::radial, rad.centre = {0.5, 0.5}, rad.rx = 0.4, rad.ry = 0.3, rad.join = Join::intersect;
    m.parts = {lin, br, rad};
    const PlaneSet planes{{7, &p}};
    for (Vec2 s : std::vector<Vec2>{{0.3, 0.4}, {0.5, 0.5}, {0.7, 0.6}, {0.2, 0.9}}) {
        const double x = std::clamp(s[0] * 96 - 0.5, 0.0, 95.0), c = x / 95;   // the bilinear between texel centres of a ramp
        const double want = join(join(join(0, linear_value(lin, s, a), Join::add, false), c, Join::subtract, true),
                                 radial_value(rad, s, a), Join::intersect, false);
        CHECK_NEAR(mask_value_cpu(m, planes, s, a), want, 1e-6);
    }
    CHECK(mask_value_cpu(Mask{}, {}, {0.5, 0.5}, a) == 0);
}

void limits() {
    const auto throws = [](const std::vector<Mask>& v) {
        try {
            check_masks(v);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    const auto masks = [](int n, int parts) {   // ids 0..n-1; part ids unique over the photo
        std::vector<Mask> v(static_cast<size_t>(n));
        int pid = 0;
        for (int i = 0; i < n; ++i) {
            v[size_t(i)].id = i;
            v[size_t(i)].parts.resize(size_t(parts));
            for (MaskPart& p : v[size_t(i)].parts) p.id = pid++;
        }
        return v;
    };
    CHECK(!throws(masks(8, 16)));
    CHECK(throws(masks(9, 1)));
    std::vector<Mask> v = masks(3, 2);
    v[1].parts.resize(16);
    for (size_t i = 2; i < 16; ++i) v[1].parts[i].id = int(100 + i);
    CHECK(!throws(v));
    v[1].parts.resize(17);
    v[1].parts[16].id = 200;
    CHECK(throws(v));
    CHECK(!throws({}));
    // ids unique: a mask id twice, a part id twice in one mask or across masks (the plane key is the part id)
    v = masks(3, 2);
    v[2].id = 0;
    CHECK(throws(v));
    v = masks(3, 2);
    v[1].parts[1].id = v[1].parts[0].id;
    CHECK(throws(v));
    v = masks(3, 2);
    v[2].parts[0].id = v[0].parts[1].id;
    CHECK(throws(v));
    CHECK(!throws(masks(3, 2)));

    // value ranges: each edge reads, just outside it, NaN and infinity throw
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    const auto one = [&](const std::function<void(Mask&, MaskPart&, Stroke&)>& set) {
        Mask m;
        m.id = 1;
        MaskPart p;
        p.id = 2;
        Stroke s;
        s.pts = {pack_point({0.5, 0.5})};
        set(m, p, s);
        p.strokes = {StrokeRef(s)};
        m.parts = {p};
        return std::vector<Mask>{m};
    };
    CHECK(!throws(one([](Mask&, MaskPart&, Stroke&) {})));
    for (const double x : {0.0, 100.0}) CHECK(!throws(one([&](Mask& m, MaskPart&, Stroke&) { m.amount = x; })));
    for (const double x : {-0.001, 100.001, nan, inf}) CHECK(throws(one([&](Mask& m, MaskPart&, Stroke&) { m.amount = x; })));
    for (const double x : {0.002, 0.5}) CHECK(!throws(one([&](Mask&, MaskPart&, Stroke& s) { s.r = x; })));
    for (const double x : {0.0019, 0.5001, nan, inf}) CHECK(throws(one([&](Mask&, MaskPart&, Stroke& s) { s.r = x; })));
    for (double Stroke::*f : {&Stroke::feather, &Stroke::flow, &Stroke::density}) {
        for (const double x : {0.0, 100.0}) CHECK(!throws(one([&](Mask&, MaskPart&, Stroke& s) { s.*f = x; })));
        for (const double x : {-0.001, 100.001, nan, -inf}) CHECK(throws(one([&](Mask&, MaskPart&, Stroke& s) { s.*f = x; })));
    }
    for (const double x : {0.0, 1.0}) CHECK(!throws(one([&](Mask&, MaskPart& p, Stroke&) { p.feather = x; })));
    for (const double x : {-0.001, 1.001, nan, inf}) CHECK(throws(one([&](Mask&, MaskPart& p, Stroke&) { p.feather = x; })));
    for (double MaskPart::*f : {&MaskPart::rx, &MaskPart::ry}) {
        for (const double x : {1e-9, 1e6}) CHECK(!throws(one([&](Mask&, MaskPart& p, Stroke&) { p.*f = x; })));
        for (const double x : {0.0, -0.1, nan, inf}) CHECK(throws(one([&](Mask&, MaskPart& p, Stroke&) { p.*f = x; })));
    }
    for (const double x : {-1e6, 1e6}) CHECK(!throws(one([&](Mask&, MaskPart& p, Stroke&) { p.angle = x; })));
    for (const double x : {nan, inf, -inf}) CHECK(throws(one([&](Mask&, MaskPart& p, Stroke&) { p.angle = x; })));
    for (Vec2 MaskPart::*f : {&MaskPart::a, &MaskPart::b, &MaskPart::centre})
        for (const int i : {0, 1}) {
            CHECK(!throws(one([&](Mask&, MaskPart& p, Stroke&) { (p.*f)[size_t(i)] = -5; })));   // off the photo is fine
            for (const double x : {nan, inf}) CHECK(throws(one([&](Mask&, MaskPart& p, Stroke&) { (p.*f)[size_t(i)] = x; })));
        }
    // the mask's edit layer and Tone Curve: check_edit_layer and check_curves, as settings.edit and tone_curve
    CHECK(!throws(one([](Mask& m, MaskPart&, Stroke&) { m.edit.contrast = 50; })));
    for (const double x : {50.001, 5000.0, nan}) CHECK(throws(one([&](Mask& m, MaskPart&, Stroke&) { m.edit.contrast = x; })));
    CHECK(!throws(one([](Mask& m, MaskPart&, Stroke&) { m.tone_curve[CurveChannel::Rgb].points = {{0, 0}, {0.5, 0.6}, {1, 1}}; })));
    CHECK(throws(one([](Mask& m, MaskPart&, Stroke&) { m.tone_curve[CurveChannel::Rgb].points = {{0, 0}, {0.6, 0.5}, {0.5, 0.6}, {1, 1}}; })));
    CHECK(throws(one([](Mask& m, MaskPart&, Stroke&) { m.tone_curve[CurveChannel::Rgb].points = {{0, 0}, {0.5, 0.5}, {0.505, 0.6}, {1, 1}}; })));
    // the painting of all strokes together: corner to corner with the smallest brush is about 7,071 dabs a point
    const auto zigzag = [&](size_t n) {
        return one([n](Mask&, MaskPart&, Stroke& s) {
            s.r = 0.002;
            s.pts.clear();
            for (size_t i = 0; i < n; ++i) s.pts.push_back(i % 2 ? StrokePoint{65535, 65535} : StrokePoint{0, 0});
        });
    };
    CHECK(!throws(zigzag(1400)));
    CHECK(throws(zigzag(1500)));
    try {   // the message names the mask
        check_masks(one([](Mask& m, MaskPart&, Stroke&) { m.edit.contrast = 5000; }));
        CHECK(false);
    } catch (const std::invalid_argument& e) {
        std::printf("limits: bad mask edit: %s\n", e.what());
        CHECK(std::string(e.what()).find("masks: mask 1 edit.contrast") != std::string::npos);
    }
}

void stroke_eq() {
    const Stroke s = stroke({{0.1, 0.2}, {0.3, 0.4}, {0.5, 0.6}}, 0.04, 50, 100, 100);
    const StrokeRef a(s), b(s);
    CHECK(a.get() != b.get());
    CHECK(a == b);
    Stroke s2 = s;
    s2.pts[1][0] += 1;
    const StrokeRef c(s2);
    CHECK(!(a == c));
    const StrokeRef d = a;
    CHECK(d.get() == a.get() && d == a);
    MaskPart p, q;
    p.strokes = {a};
    q.strokes = {b};
    CHECK(p == q);
    q.strokes = {c};
    CHECK(!(p == q));
    // points are quantised when made
    CHECK(pack_point({0.5, 1.5}) == (StrokePoint{32768, 65535}));
    CHECK(pack_point({-0.2, 0.0}) == (StrokePoint{0, 0}));
    CHECK(pack_point({std::numeric_limits<double>::quiet_NaN(), 0.25}) == (StrokePoint{0, 16384}));   // NaN: 0; 16383.75 rounds up
    CHECK(pack_point(unpack_point({12345, 54321})) == (StrokePoint{12345, 54321}));
}

// plan 25b (P25b-R2): moire 0..100; -1, 100.5 and NaN throw, 0 and 100 pass
void moire_range() {
    const auto throws = [](double v) {
        Mask m;
        m.id = 1;
        m.moire = v;
        try {
            check_masks({m});
        } catch (const std::invalid_argument& e) {
            std::printf("moire_range: %g -> %s\n", v, e.what());
            return true;
        }
        std::printf("moire_range: %g -> passes\n", v);
        return false;
    };
    CHECK(!throws(0) && !throws(100));
    CHECK(throws(-1) && throws(100.5) && throws(std::numeric_limits<double>::quiet_NaN()));
}

// two masks that differ only in moire are not ==
void moire_eq() {
    Mask a, b;
    b.moire = 40;
    std::printf("moire_eq: a == b %d, a == a %d\n", int(a == b), int(a == Mask{}));
    CHECK(!(a == b) && a == Mask{});
}

void run(const char* name, const std::function<void()>& f) {
    const int before = check_failures();
    std::printf("%s\n", name);
    f();
    std::printf("%s: %s\n", name, check_failures() == before ? "ok" : "FAILED");
}

}  // namespace

int main() {
    run("linear_center", linear_center);
    run("radial", radial);
    run("joins", joins);
    run("dab", dab);
    run("spacing", spacing);
    run("flow", flow);
    run("erase", erase);
    run("density", density);
    run("dab_prefix", dab_prefix);
    run("feather_width", feather_width);
    run("hard_same", hard_same);
    run("frame_matches_upright", frame_matches_upright);
    run("frame_outside", frame_outside);
    run("mask_value", mask_value);
    run("limits", limits);
    run("stroke_eq", stroke_eq);
    run("moire_range", moire_range);
    run("moire_eq", moire_eq);
    return check_result();
}
