// upright (plan 21b task 3, P21b-R2, R5, R6): solve_upright's Level, Vertical, Full and Auto on synthetic lines (a straight grid sent
// through a known distortion D, U's accuracy after the solve, stray lines trimmed, too few lines, Full falling back to Vertical, Level on an
// off-centre keystoned building, the Auto chain, a grid of 200 D in range,
// determinism), Guided's bits unchanged by the widened fit, acts() of a solved value, and find_lines -> solve_upright end to end on synthetic
// buildings and a horizon (4 x 4 sub-pixels, uniform noise from a fixed-seed LCG). CPU, no files.
#include "check.hpp"
#include "engine/geometry.hpp"
#include "engine/lines.hpp"
#include "engine/transform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <vector>

using namespace otaru;

namespace {

constexpr double kRad = std::numbers::pi / 180;
// the limits the plan sets beforehand (task 3 brief): not 4 x measured
constexpr double kSynthDeg = 0.01, kOutlierDeg = 0.05, kImageDeg = 0.1, kHorizonDeg = 0.05;
constexpr uint64_t kGuidedBits = 0x258fa1ec1ec4dc66ull;   // Step 0: the code before this task (debug and release, 2026-12-13)

struct Lcg {   // Knuth's MMIX LCG; the top 53 bits as a uniform in [0, 1)
    uint64_t s;
    double next() {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        return double(s >> 11) * 0x1.0p-53;
    }
};

Transform found(Upright m, UprightSolve s) {
    Transform t;
    t.upright = m;
    t.solved = s;
    return t;
}

Vec2 project(const Mat3& m, Vec2 p) {
    const Vec3 v = m * Vec3{p[0], p[1], 1};
    return {v[0] / v[2], v[1] / v[2]};
}

bool same(const UprightSolve& a, const UprightSolve& b) { return std::memcmp(&a, &b, sizeof a) == 0; }
bool zero_bits(double v) {
    const double z = 0;
    return std::memcmp(&v, &z, sizeof v) == 0;
}

struct Edge {   // a straight edge in px of the true (undistorted) scene
    Vec2 a, b;
    bool vertical;
};

// the degrees an edge is off its axis after D then U (px matrices)
double off_deg(const Mat3& d, const Mat3& u, const Edge& e) {
    const Vec2 a = project(u, project(d, e.a)), b = project(u, project(d, e.b));
    const double dx = std::abs(b[0] - a[0]), dy = std::abs(b[1] - a[1]);
    return (e.vertical ? std::atan2(dx, dy) : std::atan2(dy, dx)) / kRad;
}

double worst_off(const Mat3& d, const Mat3& u, const std::vector<Edge>& es, int only = -1) {   // only: 1 verticals, 0 horizontals
    double w = 0;
    for (const Edge& e : es)
        if (only < 0 || int(e.vertical) == only)
            if (const double v = off_deg(d, u, e); !(v <= w)) w = v;   // NaN is kept (and fails the limit)
    return w;
}

// the synthetic grid on 3000 x 2000: verticals at x = 0.15 .. 0.85 (eight), horizontals at y = 0.2 .. 0.8 (six), each 60 % of the frame
constexpr int kW = 3000, kH = 2000;
std::vector<Edge> grid() {
    std::vector<Edge> es;
    for (int i = 0; i < 8; ++i) es.push_back({{(0.15 + 0.1 * i) * kW, 0.2 * kH}, {(0.15 + 0.1 * i) * kW, 0.8 * kH}, true});
    for (int i = 0; i < 6; ++i) es.push_back({{0.2 * kW, (0.2 + 0.12 * i) * kH}, {0.8 * kW, (0.2 + 0.12 * i) * kH}, false});
    return es;
}

// the edges sent through D, as shares of w x h; an edge with an end behind D is left out
std::vector<GuideLine> through(const Mat3& d, const std::vector<Edge>& es, int w, int h) {
    std::vector<GuideLine> out;
    for (const Edge& e : es) {
        const Vec3 a = d * Vec3{e.a[0], e.a[1], 1}, b = d * Vec3{e.b[0], e.b[1], 1};
        if (!(a[2] > 0 && b[2] > 0)) continue;
        out.push_back({{a[0] / a[2] / w, a[1] / a[2] / h}, {b[0] / b[2] / w, b[1] / b[2] / h}});
    }
    return out;
}

Mat3 dmat(const UprightSolve& d, int w, int h) { return transform_matrix(found(Upright::Full, d), w, h); }
Mat3 umat(const UprightFound& f, int w, int h) { return transform_matrix(found(f.chosen, f.solved), w, h); }
double keep(const UprightFound& f, int w, int h) { return constrain_crop(Geometry{}, found(f.chosen, f.solved), w, h).w; }

std::vector<Edge> only(const std::vector<Edge>& es, bool vertical) {
    std::vector<Edge> o;
    for (const Edge& e : es)
        if (e.vertical == vertical) o.push_back(e);
    return o;
}

// guided_bits (P21b-R5): guided_upright's nine entries (nullopt marked) over test_transform.cpp's guided and guided_bad inputs and the
// Guided guides of orient_conjugate (every conjugate, both frames) and its tiny frames, FNV-1a
const GuideLine kLeft{{0.135, 0.1}, {0.015, 0.9}}, kRight{{0.865, 0.1}, {0.985, 0.9}};
uint64_t guided_hash() {
    uint64_t h = 1469598103934665603ull;
    const auto eat = [&](const void* p, size_t n) {
        const unsigned char* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    };
    const auto one = [&](const std::vector<GuideLine>& g, int w, int h2) {
        const std::optional<Mat3> u = guided_upright(g, w, h2);
        const unsigned char tag = u ? 1 : 0;
        eat(&tag, 1);
        if (u) eat(u->m.data(), sizeof u->m);
    };
    const GuideLine v{{0.3, 0.1}, {0.32, 0.9}};
    const std::vector<std::vector<GuideLine>> sets = {
        {kLeft, kRight},
        {{{0.1, 0.2}, {0.9, 0.25}}, {{0.1, 0.8}, {0.9, 0.75}}},
        {{{0.3, 0.1}, {0.32, 0.9}}, {{0.1, 0.5}, {0.9, 0.52}}},
        {kLeft, kRight, {{0.2, 0.5}, {0.8, 0.51}}},
        {kLeft, kRight, {{0.2, 0.15}, {0.8, 0.15}}, {{0.1, 0.85}, {0.9, 0.85}}},
        {{{0.3, 0.1}, {0.3, 0.9}}, {{0.7, 0.2}, {0.7, 0.8}}},
        {v},
        {v, v},
        {v, {{0.305, 0.3}, {0.315, 0.7}}},
        {v, {{0.5, 0.5}, {0.5, 0.5}}},
        {v, {{0.5, 0.5}, {0.505, 0.51}}},
        {{{0.2, 0.1}, {0.1, 0.9}}, {{0.5, 0.1}, {0.5, 0.9}}, {{0.8, 0.1}, {0.8, 0.9}}},
        {{{0, 0}, {0, 1}}, {{1, 0}, {1, 1}}},
        {{{0.1, 0.1}, {0.9, 0.9}}, {{0.9, 0.1}, {0.1, 0.9}}},
        {{{0, 0}, {1, 1}}, {{1, 0}, {0, 1}}, {{0, 0.5}, {1, 0.5}}, {{0.5, 0}, {0.5, 1}}},
    };
    for (const auto& s : sets) one(s, 1024, 683);
    Transform gd;
    gd.upright = Upright::Guided;
    gd.guides = {kLeft, kRight};
    Transform d = gd;
    d.guides = {{{0.125, 0.25}, {0.0625, 0.875}}, {{0.875, 0.25}, {0.9375, 0.875}}};
    for (const Transform& t : {gd, d})
        for (const Transform& c : {t, rotate_right(t), rotate_left(t), flip_horizontal(t), flip_vertical(t)}) {
            one(c.guides, 1024, 683);
            one(c.guides, 683, 1024);
        }
    for (const auto [w, h2] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{3, 64}, std::pair{64, 3}}) one({kLeft, kRight}, w, h2);
    return h;
}

// ---- the pictures (1536 x 1024): a true scene (any point of the plane) seen through D, 4 x 4 sub-pixels, noise +-2 ----
constexpr int kIw = 1536, kIh = 1024;
using Scene = std::function<double(double, double)>;
std::vector<float> photo(const Scene& scene, const UprightSolve& d) {
    const TransformMap map(found(Upright::Full, d), kIw, kIh);   // D^-1: the true point a photo point shows
    std::vector<float> g(size_t(kIw) * size_t(kIh));
    Lcg r{21};
    for (int y = 0; y < kIh; ++y)
        for (int x = 0; x < kIw; ++x) {
            double s = 0;
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    const Vec2 p = map.source({x + (i + 0.5) / 4, y + (j + 0.5) / 4});
                    s += std::isnan(p[0]) ? 0 : scene(p[0], p[1]);
                }
            g[size_t(y) * size_t(kIw) + size_t(x)] = float(s / 16 + (2 * r.next() - 1) * 2);
        }
    return g;
}

// a wall (200) on 120 from (200, 150) to (1336, 900) with an 8 x 6 grid of windows (50), 60 x 90 px, 140 and 120 px apart
constexpr double kWallX0 = 200, kWallX1 = 1336, kWallY0 = 150, kWallY1 = 900;
double win_x(int c) { return 248 + 140.0 * c; }
double win_y(int r) { return 180 + 120.0 * r; }
double building(double x, double y) {
    if (!(x >= kWallX0 && x < kWallX1 && y >= kWallY0 && y < kWallY1)) return 120;
    const double cx = (x - 248) / 140, cy = (y - 180) / 120;
    const int c = int(std::floor(cx)), r = int(std::floor(cy));
    if (c >= 0 && c < 8 && r >= 0 && r < 6 && x - win_x(c) < 60 && y - win_y(r) < 90) return 50;
    return 200;
}
std::vector<Edge> window_edges() {
    std::vector<Edge> es;
    for (int r = 0; r < 6; ++r)
        for (int c = 0; c < 8; ++c) {
            const double x0 = win_x(c), y0 = win_y(r);
            es.push_back({{x0, y0}, {x0, y0 + 90}, true});
            es.push_back({{x0 + 60, y0}, {x0 + 60, y0 + 90}, true});
            es.push_back({{x0, y0}, {x0 + 60, y0}, false});
            es.push_back({{x0, y0 + 90}, {x0 + 60, y0 + 90}, false});
        }
    return es;
}

// sky 220 over ground 70 at y = 560; three pillars (140), 40 px wide, from y = 250 to 800
double horizon(double x, double y) {
    for (const double px : {400.0, 768.0, 1136.0})
        if (x >= px && x < px + 40 && y >= 250 && y < 800) return 140;
    return y < 560 ? 220 : 70;
}

}  // namespace

int main() {
    const std::vector<Edge> es = grid();
    const UprightSolve dv{1.5, 0, 0, -0.25}, dl{2.5, 0, 0, 0}, dfull{1, 0.05, 0.15, -0.2};

    {   // solve_vertical: the eight verticals within 0.01 degrees of the vertical after U; k and ph exactly 0
        const Mat3 d = dmat(dv, kW, kH);
        const std::optional<UprightFound> f = solve_upright(through(d, es, kW, kH), Upright::Vertical, kW, kH);
        CHECK(f.has_value());
        if (f) {
            const double w = worst_off(d, umat(*f, kW, kH), es, 1);
            std::printf("solve_vertical: (%.9f, %.3g, %.3g, %.9f), %d lines, worst vertical %.3e degrees\n", f->solved.theta, f->solved.k,
                        f->solved.ph, f->solved.pv, f->lines, w);
            CHECK(w <= kSynthDeg);
            CHECK(zero_bits(f->solved.k) && zero_bits(f->solved.ph));
            CHECK(f->chosen == Upright::Vertical && f->lines == 8);
        }
    }

    {   // solve_level: every line within 0.01 degrees of its axis; k, ph, pv exactly 0 (chapter 14's "Level: the horizon at 0 degrees")
        const Mat3 d = dmat(dl, kW, kH);
        const std::optional<UprightFound> f = solve_upright(through(d, es, kW, kH), Upright::Level, kW, kH);
        CHECK(f.has_value());
        if (f) {
            const double w = worst_off(d, umat(*f, kW, kH), es);
            std::printf("solve_level: theta %.9f, %d lines, worst %.3e degrees\n", f->solved.theta, f->lines, w);
            CHECK(w <= kSynthDeg);
            CHECK(zero_bits(f->solved.k) && zero_bits(f->solved.ph) && zero_bits(f->solved.pv));
        }
    }

    {   // solve_full: every line within 0.01 degrees (chapter 14's "a trapezoid grid becomes a rectangle")
        const Mat3 d = dmat(dfull, kW, kH);
        const std::optional<UprightFound> f = solve_upright(through(d, es, kW, kH), Upright::Full, kW, kH);
        CHECK(f.has_value());
        if (f) {
            const double w = worst_off(d, umat(*f, kW, kH), es);
            std::printf("solve_full: (%.9f, %.9f, %.9f, %.9f), %d lines, worst %.3e degrees\n", f->solved.theta, f->solved.k, f->solved.ph,
                        f->solved.pv, f->lines, w);
            CHECK(w <= kSynthDeg);
        }
    }

    std::vector<GuideLine> with_strays;
    {   // solve_outliers: solve_vertical's lines and four stray lines inside the vertical cone (30 % of a vertical's length, 10..28 degrees
        // off, fixed seed): the true verticals within 0.05 degrees
        const Mat3 d = dmat(dv, kW, kH);
        with_strays = through(d, es, kW, kH);
        Lcg r{7};
        for (int i = 0; i < 4; ++i) {
            const double cx = (0.1 + 0.8 * r.next()) * kW, cy = (0.3 + 0.4 * r.next()) * kH, a = (10 + 18 * r.next()) * kRad * (r.next() < 0.5 ? -1 : 1);
            const double half = 0.3 * 0.6 * kH / 2, dx = half * std::sin(a), dy = half * std::cos(a);
            with_strays.push_back({{(cx - dx) / kW, (cy - dy) / kH}, {(cx + dx) / kW, (cy + dy) / kH}});
        }
        const std::optional<UprightFound> f = solve_upright(with_strays, Upright::Vertical, kW, kH);
        CHECK(f.has_value());
        if (f) {
            const double w = worst_off(d, umat(*f, kW, kH), es, 1);
            std::printf("solve_outliers: %d lines kept of 12, worst true vertical %.3e degrees\n", f->lines, w);
            CHECK(w <= kOutlierDeg);
        }
    }

    {   // solve_requires (Review Focus 1): too few lines is nullopt, no throw; Guided and Off throw
        const Mat3 d = dmat(dfull, kW, kH);
        const std::vector<GuideLine> all = through(d, es, kW, kH), vs = through(d, only(es, true), kW, kH), hs = through(d, only(es, false), kW, kH);
        bool threw = false;
        try {
            for (const Upright m : {Upright::Auto, Upright::Level, Upright::Vertical, Upright::Full}) CHECK(!solve_upright({}, m, kW, kH));
            CHECK(!solve_upright({all[0]}, Upright::Level, kW, kH));
            CHECK(!solve_upright(hs, Upright::Vertical, kW, kH) && !solve_upright(hs, Upright::Full, kW, kH));   // Full on verticals only: full_falls_back
            CHECK(!solve_upright(all, Upright::Full, 0, kH) && !solve_upright(all, Upright::Level, kW, -1));
        } catch (...) {
            threw = true;
        }
        CHECK(!threw);
        for (const Upright m : {Upright::Guided, Upright::Off}) {
            bool inv = false;
            try { (void)solve_upright(all, m, kW, kH); } catch (const std::invalid_argument&) { inv = true; }
            CHECK(inv);
        }
    }

    {   // full_falls_back (final review M2): Full left with fewer than two horizontals is Vertical's fit (chosen Vertical, k and ph exactly 0):
        // verticals only (none at the start), and the verticals with two horizontals through the centre 15 degrees apart (the trim drops them)
        const std::vector<GuideLine> vs = through(dmat(dv, kW, kH), only(es, true), kW, kH);
        std::vector<GuideLine> crossed = vs;
        const double t15 = std::tan(15 * kRad) * 0.3 * kW / kH;   // half the 15 degree line's rise, in shares of H
        crossed.push_back({{0.2, 0.5}, {0.8, 0.5}});
        crossed.push_back({{0.2, 0.5 - t15}, {0.8, 0.5 + t15}});
        for (const std::vector<GuideLine>* ls : {&vs, static_cast<const std::vector<GuideLine>*>(&crossed)}) {
            const std::optional<UprightFound> f = solve_upright(*ls, Upright::Full, kW, kH), v = solve_upright(*ls, Upright::Vertical, kW, kH);
            CHECK(f && v && f->chosen == Upright::Vertical && same(f->solved, v->solved) && zero_bits(f->solved.k) && zero_bits(f->solved.ph));
            if (f) std::printf("full_falls_back: %s: theta %.6f pv %.6f, %d lines\n", ls == &vs ? "verticals only" : "crossed", f->solved.theta, f->solved.pv, f->lines);
        }
    }

    {   // level_offcentre (final review I1): a building on the right half (verticals x 0.5..0.85, true horizontals level) under a pure keystone.
        // Level fits the horizontals, so theta stays 0 (fitting the leaning verticals too gave 5.48 degrees at pv -0.45); Auto too, whatever it takes
        std::vector<Edge> b;
        for (int i = 0; i < 6; ++i) b.push_back({{(0.5 + 0.07 * i) * kW, 0.2 * kH}, {(0.5 + 0.07 * i) * kW, 0.8 * kH}, true});
        for (int j = 0; j < 4; ++j) b.push_back({{0.5 * kW, (0.25 + 0.15 * j) * kH}, {0.9 * kW, (0.25 + 0.15 * j) * kH}, false});
        {
            const std::vector<GuideLine> ls = through(dmat({0, 0, 0, -0.45}, kW, kH), b, kW, kH);
            const std::optional<UprightFound> l = solve_upright(ls, Upright::Level, kW, kH), a = solve_upright(ls, Upright::Auto, kW, kH);
            CHECK(l && std::abs(l->solved.theta) <= 0.05);
            CHECK(a && std::abs(a->solved.theta) <= 0.05);
            if (l && a)
                std::printf("level_offcentre: pv -0.45: Level theta %.6f (%d lines); Auto took %d, theta %.6f\n", l->solved.theta, l->lines, int(a->chosen),
                            a->solved.theta);
        }
        {   // a weaker keystone: Auto takes Full as before
            const std::vector<GuideLine> ls = through(dmat({0, 0, 0, -0.25}, kW, kH), b, kW, kH);
            const std::optional<UprightFound> a = solve_upright(ls, Upright::Auto, kW, kH), f = solve_upright(ls, Upright::Full, kW, kH);
            CHECK(a && f && a->chosen == Upright::Full && same(a->solved, f->solved));
            if (a) std::printf("level_offcentre: pv -0.25: Auto took %d, theta %.6f\n", int(a->chosen), a->solved.theta);
        }
    }

    {   // auto_chain (Review Focus 4)
        const auto lines_of = [&](const UprightSolve& d) { return through(dmat(d, kW, kH), es, kW, kH); };
        {   // a weak perspective: Full, its bits
            const std::vector<GuideLine> ls = lines_of({0, 0, 0, -0.25});
            const std::optional<UprightFound> a = solve_upright(ls, Upright::Auto, kW, kH), f = solve_upright(ls, Upright::Full, kW, kH);
            CHECK(a && f && a->chosen == Upright::Full && same(a->solved, f->solved));
            if (f) std::printf("auto_chain: pv -0.25: Full keeps %.4f\n", keep(*f, kW, kH));
        }
        {   // pv grown until Full keeps less than kAutoMinKeep (found pv -0.40: Full keeps 0.7895, 2026-12-13; Vertical needs the same pv,
            // so Auto takes Level, which keeps 1): Auto takes Vertical or Level, with its bits
            double pv = -0.25;
            std::optional<UprightFound> f;
            for (; pv >= -0.9; pv -= 0.05) {
                f = solve_upright(lines_of({0, 0, 0, pv}), Upright::Full, kW, kH);
                if (f && keep(*f, kW, kH) < kAutoMinKeep) break;
            }
            CHECK(pv >= -0.9 && f.has_value());
            const std::vector<GuideLine> ls = lines_of({0, 0, 0, pv});
            const std::optional<UprightFound> a = solve_upright(ls, Upright::Auto, kW, kH);
            CHECK(a && (a->chosen == Upright::Vertical || a->chosen == Upright::Level));
            if (a && f) {
                CHECK(same(a->solved, solve_upright(ls, a->chosen, kW, kH)->solved));
                std::printf("auto_chain: pv %.2f: Full keeps %.4f; Auto took %s, keeps %.4f\n", pv, keep(*f, kW, kH),
                            a->chosen == Upright::Vertical ? "Vertical" : "Level", keep(*a, kW, kH));
            }
        }
        {   // Vertical (final review M6): pv -0.25 with ph grown until Full keeps less than kAutoMinKeep; Vertical does not solve ph, so it keeps
            // pv -0.25's share: Auto takes Vertical, with its bits
            double ph = 0;
            std::optional<UprightFound> f;
            for (; ph <= 0.9; ph += 0.05) {
                f = solve_upright(lines_of({0, 0, ph, -0.25}), Upright::Full, kW, kH);
                if (f && keep(*f, kW, kH) < kAutoMinKeep) break;
            }
            const std::vector<GuideLine> ls = lines_of({0, 0, ph, -0.25});
            const std::optional<UprightFound> v = solve_upright(ls, Upright::Vertical, kW, kH), a = solve_upright(ls, Upright::Auto, kW, kH);
            CHECK(ph <= 0.9 && f && v && keep(*v, kW, kH) >= kAutoMinKeep);
            CHECK(a && v && a->chosen == Upright::Vertical && same(a->solved, v->solved));
            if (f && v) std::printf("auto_chain: ph %.2f pv -0.25: Full keeps %.4f, Vertical keeps %.4f; Auto took %d\n", ph, keep(*f, kW, kH), keep(*v, kW, kH), a ? int(a->chosen) : -1);
        }
        {   // a large tilt (theta 12 on 3:2): every mode keeps less than kAutoMinKeep; Auto still takes Level (coordinator 2026-12-13)
            const std::vector<GuideLine> ls = lines_of({12, 0, 0, 0});
            const std::optional<UprightFound> a = solve_upright(ls, Upright::Auto, kW, kH);
            double worst = 0;
            for (const Upright m : {Upright::Full, Upright::Vertical, Upright::Level}) {
                const std::optional<UprightFound> f = solve_upright(ls, m, kW, kH);
                CHECK(f && keep(*f, kW, kH) < kAutoMinKeep);
                if (f) worst = std::max(worst, keep(*f, kW, kH));
            }
            CHECK(a && a->chosen == Upright::Level && same(a->solved, solve_upright(ls, Upright::Level, kW, kH)->solved));
            std::printf("auto_chain: theta 12: the best mode keeps %.4f; Auto took %s\n", worst,
                        a && a->chosen == Upright::Level ? "Level" : "something else");
        }
        {   // horizontals only: Full and Vertical fail, Auto takes Level
            const std::vector<GuideLine> hs = through(dmat({2, 0, 0, -0.1}, kW, kH), only(es, false), kW, kH);
            CHECK(!solve_upright(hs, Upright::Full, kW, kH) && !solve_upright(hs, Upright::Vertical, kW, kH));
            const std::optional<UprightFound> a = solve_upright(hs, Upright::Auto, kW, kH);
            CHECK(a && a->chosen == Upright::Level && same(a->solved, solve_upright(hs, Upright::Level, kW, kH)->solved));
        }
    }

    {   // solve_ranges (Review Focus 4): 200 D (pv, ph -0.9..0.9 in five, theta -20..20 in eight): nullopt or in range, check_transform
        // passes, TransformMap's corner points finite or NaN
        int solved = 0, none = 0;
        bool ok = true;
        for (int ip = 0; ip < 5; ++ip)
            for (int ih = 0; ih < 5; ++ih)
                for (int it = 0; it < 8; ++it) {
                    const UprightSolve d{-20 + 40.0 * it / 7, 0, -0.9 + 0.45 * ih, -0.9 + 0.45 * ip};
                    const std::vector<GuideLine> ls = through(dmat(d, kW, kH), es, kW, kH);
                    for (const Upright m : {Upright::Auto, Upright::Level, Upright::Vertical, Upright::Full}) {
                        const std::optional<UprightFound> f = solve_upright(ls, m, kW, kH);
                        if (!f) {
                            ++none;
                            continue;
                        }
                        ++solved;
                        ok = ok && solve_in_range(f->solved);
                        try { check_transform(found(f->chosen, f->solved)); } catch (const std::invalid_argument&) { ok = false; }
                        const TransformMap map(found(f->chosen, f->solved), kW, kH);
                        for (const Vec2 q : {Vec2{0, 0}, Vec2{kW, 0}, Vec2{0, kH}, Vec2{kW, kH}}) {
                            const Vec2 s = map.source(q);
                            ok = ok && ((std::isfinite(s[0]) && std::isfinite(s[1])) || (std::isnan(s[0]) && std::isnan(s[1])));
                        }
                    }
                }
        std::printf("solve_ranges: %d solved, %d nullopt of 800\n", solved, none);
        CHECK(ok);
        CHECK(solved > 0);
    }

    {   // deterministic: the same input twice gives the same bits
        for (const Upright m : {Upright::Auto, Upright::Level, Upright::Vertical, Upright::Full}) {
            const std::optional<UprightFound> a = solve_upright(with_strays, m, kW, kH), b = solve_upright(with_strays, m, kW, kH);
            CHECK(a.has_value() == b.has_value());
            if (a && b) CHECK(same(a->solved, b->solved) && a->chosen == b->chosen && a->lines == b->lines);
        }
    }

    {   // guided_bits: Guided's U is the bits of before the widened fit
        const uint64_t h = guided_hash();
        std::printf("guided_bits: 0x%016llx\n", (unsigned long long)h);
        CHECK(!kRecordedHere || h == kGuidedBits);
    }

    {   // acts_solved (P21b-R2)
        const UprightSolve x{1.5, 0, 0, -0.2};
        const Transform none = found(Upright::Vertical, {});
        CHECK(!none.acts());
        const Mat3 m = transform_matrix(none, 1024, 683), id = transform_matrix(Transform{}, 1, 1);
        CHECK(std::memcmp(&m, &id, sizeof m) == 0 && m.m[0][0] == 1 && m.m[1][1] == 1 && m.m[2][2] == 1 && zero_bits(m.m[0][1]) &&
              zero_bits(m.m[0][2]) && zero_bits(m.m[1][0]) && zero_bits(m.m[1][2]) && zero_bits(m.m[2][0]) && zero_bits(m.m[2][1]));
        CHECK(found(Upright::Vertical, x).acts() && found(Upright::Auto, x).acts());
        CHECK(!found(Upright::Off, x).acts() && !found(Upright::Guided, x).acts());
    }

    const auto picture_test = [&](const char* name, const Scene& scene, const UprightSolve& d, Upright mode, const std::vector<Edge>& edges,
                                  double limit) {
        const std::vector<float> g = photo(scene, d);
        const std::vector<GuideLine> ls = find_lines(g, kIw, kIh);
        const std::optional<UprightFound> f = solve_upright(ls, mode, kIw, kIh);
        CHECK(f.has_value());
        if (!f) {
            std::printf("%s: %zu lines found, no solve\n", name, ls.size());
            return;
        }
        const Mat3 dm = dmat(d, kIw, kIh), um = umat(*f, kIw, kIh);
        const double w = worst_off(dm, um, edges);
        std::printf("%s: %zu lines found, %d used; (%.6f, %.6f, %.6f, %.6f) for D (%g, %g, %g, %g); worst edge %.4f degrees\n", name, ls.size(),
                    f->lines, f->solved.theta, f->solved.k, f->solved.ph, f->solved.pv, d.theta, d.k, d.ph, d.pv, w);
        CHECK(w <= limit);
    };
    // image_vertical (end to end, chapter 14's "straight-line finding test"): the windows' true vertical edges through D, vertical after U
    picture_test("image_vertical", building, dv, Upright::Vertical, only(window_edges(), true), kImageDeg);
    // image_level: the horizon tilted 2.5 degrees with three pillars tilted with it: Level puts it within 0.05 degrees of the horizontal
    picture_test("image_level", horizon, dl, Upright::Level, {{{100, 560}, {1436, 560}, false}}, kHorizonDeg);
    // image_full: the windows' vertical and horizontal edges after Full
    picture_test("image_full", building, {1, 0, 0.15, -0.2}, Upright::Full, window_edges(), kImageDeg);

    return check_result();
}
