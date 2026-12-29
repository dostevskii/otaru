// curves (plan 11 task 1, P11-R2): the curve model of engine/curves (SpektraLab CurveMath.swift) and the CPU references
// of the two curve passes. CPU only.
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"
#include "engine/curves.hpp"

using namespace otaru;

namespace {

// what() of the std::invalid_argument fn throws; a marker otherwise.
std::string invalid_of(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const std::invalid_argument& e) {
        return e.what();
    } catch (...) {
        return "<not std::invalid_argument>";
    }
    return "<no exception>";
}

bool rel_eq(double a, double b, double tol) { return std::abs(a - b) <= tol * std::abs(b); }

void test_identity() {
    CHECK(CurveSet{}.identity());
    for (int i = 0; i <= 1000; ++i) {
        const double x = i / 1000.0;
        CHECK_EQ(evaluate(ChannelCurve{}, x), x);
    }
    const auto t = curve_tables(CurveSet{}, kToneTableSize);
    CHECK_EQ(t.size(), size_t(5 * 256));
    CHECK_EQ(t[3 * 256 + 128], float(128 / 255.0));
    CurveSet s;
    s.blue.parametric.shadows = 1;
    CHECK(!s.identity() && !s.blue.identity() && s.red.identity());
    s = {};
    s.luma.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    CHECK(!s.identity());
}

void test_monotone() {
    ChannelCurve c;
    c.points = {{0, 0}, {0.3, 0.6}, {0.35, 0.62}, {1, 1}};
    double prev = -1;
    bool ok = true;
    for (int i = 0; i <= 10000; ++i) {
        const double y = evaluate(c, i / 10000.0);
        ok = ok && y >= prev && y <= 1;
        prev = y;
    }
    CHECK(ok);
    // Golden off-knot value (Task 1 review): Swift's tangents, the second segment's limiter (s = 10.51 > 9) pulling
    // m[1] from 1.2 to 1.11018; the Hermite on segment 0 at t = 2/3 gives 0.43954656257556907 (0.43555... without it).
    CHECK_NEAR(evaluate(c, 0.2), 0.43954656257556907, 1e-12);
    // A curve that is not monotone without the Fritsch-Carlson limiter: m[1] = (1 + 50) / 2 = 25.5 on a slope-1 segment.
    ChannelCurve steep;
    steep.points = {{0, 0}, {0.5, 0.5}, {0.51, 1}, {1, 1}};
    prev = -1;
    ok = true;
    for (int i = 0; i <= 10000; ++i) {
        const double y = evaluate(steep, i / 10000.0);
        ok = ok && y >= prev && y <= 1;
        prev = y;
    }
    CHECK(ok);
}

// curve_tables: row r entry i is float(evaluate(channel r, i / (n - 1))), rows in rgb, luma, red, green, blue order.
void test_table_rows() {
    CurveSet s;
    for (const CurveChannel ch : kCurveChannels) {
        const double k = int(ch) / 10.0;
        s[ch].points = {{0, 0.02 * int(ch)}, {0.3 + k, 0.5 - k / 2}, {1, 1 - 0.03 * int(ch)}};
        s[ch].parametric.shadows = 20 + 10 * int(ch);
        s[ch].parametric.highlights = -15 - 5 * int(ch);
    }
    const auto t = curve_tables(s, kToneTableSize);
    CHECK_EQ(t.size(), size_t(5 * kToneTableSize));
    int bad = 0;
    for (const CurveChannel ch : kCurveChannels)
        for (int i = 0; i < kToneTableSize; ++i)
            if (t[size_t(int(ch) * kToneTableSize + i)] != float(evaluate(s[ch], i / 255.0))) ++bad;
    CHECK_EQ(bad, 0);
}

void test_ends_flat() {
    ChannelCurve c;
    c.points = {{0.1, 0.2}, {0.9, 0.8}};
    CHECK_EQ(evaluate(c, 0.05), 0.2);
    CHECK_EQ(evaluate(c, 0.95), 0.8);
    CHECK_EQ(evaluate(c, 0.1), 0.2);
}

void test_parametric() {
    ChannelCurve c;
    c.parametric.shadow_split = 0.3;
    c.parametric.midtone_split = 0.5;
    c.parametric.highlight_split = 0.8;
    for (int i = 0; i <= 1000; ++i) CHECK_EQ(evaluate(c, i / 1000.0), i / 1000.0);   // parametric_neutral
    ChannelCurve v;   // parametric_value
    v.parametric.shadows = 100;
    CHECK_EQ(evaluate(v, 0.125), 0.25);
    CHECK_EQ(evaluate(v, 0.25), 0.3125);   // the split: halfway between the two regions' offsets (0.125 and 0)
    // Held non-decreasing: Shadows +100 under a split at 0.4 then Darks -100 would fall from 0.475 to 0.4 at 0.45.
    ParametricCurve fall;
    fall.shadows = 100;
    fall.darks = -100;
    fall.shadow_split = 0.4;
    const auto fp = parametric_points(fall);
    CHECK(fp.size() == 9 && std::abs(fp[2][1] - 0.475) < 1e-12 && std::abs(fp[3][0] - 0.45) < 1e-12 &&
          fp[3][1] == fp[2][1]);
    bool rising = true;
    for (size_t i = 1; i < fp.size(); ++i) rising = rising && fp[i][1] >= fp[i - 1][1];
    CHECK(rising && fp.back() == (Vec2{1, 1}));
    // region_local: bit-equal to the identity outside the region's reach
    const auto unchanged = [](double ParametricCurve::*amount, const std::function<bool(double)>& where) {
        ChannelCurve r;
        r.parametric.*amount = 50;
        int n = 0, bad = 0;
        for (int i = 0; i <= 1000; ++i) {
            const double x = i / 1000.0;
            if (!where(x)) continue;
            ++n;
            if (evaluate(r, x) != x) ++bad;
        }
        return n > 0 && bad == 0;
    };
    CHECK(unchanged(&ParametricCurve::shadows, [](double x) { return x >= 0.5; }));
    CHECK(unchanged(&ParametricCurve::darks, [](double x) { return x >= 0.75; }));
    CHECK(unchanged(&ParametricCurve::lights, [](double x) { return x <= 0.25; }));
    CHECK(unchanged(&ParametricCurve::highlights, [](double x) { return x <= 0.5; }));
    // ... and the region itself moves
    ChannelCurve h;
    h.parametric.highlights = 50;
    CHECK(evaluate(h, 0.875) > 0.875);
}

void test_check() {
    CHECK_EQ(invalid_of([] { check_curves(CurveSet{}, "tone_curve"); }), "<no exception>");
    const auto bad = [](const std::function<void(ChannelCurve&)>& change) {
        CurveSet s;
        change(s.red);
        const std::string m = invalid_of([&] { check_curves(s, "tone_curve"); });
        if (!m.starts_with("tone_curve.red:")) std::cerr << "check_curves: " << m << "\n";
        return m.starts_with("tone_curve.red:");
    };
    CHECK(bad([](ChannelCurve& c) { c.points = {{0, 0}}; }));
    CHECK(bad([](ChannelCurve& c) { c.points = {{0, 0}, {0.5, 0.5}, {0.495, 0.6}, {1, 1}}; }));
    CHECK(bad([](ChannelCurve& c) { c.points = {{0, 0}, {0.5, 1.2}, {1, 1}}; }));
    CHECK(bad([](ChannelCurve& c) { c.points = {{0, 0}, {0.5, std::numeric_limits<double>::quiet_NaN()}, {1, 1}}; }));
    CHECK(bad([](ChannelCurve& c) {
        c.points.clear();
        for (int i = 0; i < 65; ++i) c.points.push_back({i / 64.0, i / 64.0});
    }));
    CHECK(bad([](ChannelCurve& c) { c.parametric.lights = 101; }));
    CHECK(bad([](ChannelCurve& c) {
        c.parametric.shadow_split = 0.5;
        c.parametric.midtone_split = 0.52;
        c.parametric.highlight_split = 0.75;
    }));
    // The limits themselves are good: 64 points 0.01 apart and more, amounts +-100, splits 0.05 from each other and the ends.
    CurveSet ok;
    ok.green.points.clear();
    for (int i = 0; i < 64; ++i) ok.green.points.push_back({i / 63.0, 1 - i / 63.0});
    ok.red.points = {{0, 0}, {0.01, 1}, {1, 1}};
    ok.blue.parametric = {100, -100, 100, -100, 0.05, 0.1, 0.95};
    CHECK_EQ(invalid_of([&] { check_curves(ok, "scene_curve"); }), "<no exception>");
}

// One table row of n entries, each = f(i / (n - 1)), into rows r of t.
void set_row(std::vector<float>& t, int n, int r, const std::function<double(double)>& f) {
    for (int i = 0; i < n; ++i) t[size_t(r * n + i)] = float(f(double(i) / (n - 1)));
}

void test_scene_cpu() {
    const int n = kSceneTableSize;
    const Vec3 y_row{0.2880748, 0.7118352, 0.0000899};   // a ProPhoto-like Y row (sums to 1)
    const auto lifted = [](double u) { return u + 1.0 / 16; };   // one stop everywhere: 2 S (y - u) = 1
    std::vector<float> rgb = curve_tables(CurveSet{}, n), red = rgb;
    set_row(rgb, n, 0, lifted);
    set_row(red, n, 2, lifted);
    for (int k = -6; k <= 6; ++k) {
        const double v = kSceneMidGrey * std::exp2(k);
        const Vec3 a = apply_scene_curve({v, v, v}, rgb, y_row);
        CHECK(rel_eq(a[0], 2 * v, 1e-12) && rel_eq(a[1], 2 * v, 1e-12) && rel_eq(a[2], 2 * v, 1e-12));
        const Vec3 b = apply_scene_curve({v, v, v}, red, y_row);
        CHECK(rel_eq(b[0], 2 * v, 1e-12) && rel_eq(b[1], v, 1e-12) && rel_eq(b[2], v, 1e-12));
    }
    const double far = kSceneMidGrey * std::exp2(10);   // past +8 stops: the end's gain held
    const Vec3 f = apply_scene_curve({far, far, far}, rgb, y_row);
    CHECK(rel_eq(f[0], 2 * far, 1e-12) && rel_eq(f[2], 2 * far, 1e-12));
    for (const double v : {0.0, -1.0}) {
        const Vec3 o = apply_scene_curve({v, v, v}, rgb, y_row);
        CHECK(o[0] == v && o[1] == v && o[2] == v);
    }
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const Vec3 o = apply_scene_curve({nan, nan, nan}, rgb, y_row);
    CHECK(std::isnan(o[0]) && std::isnan(o[1]) && std::isnan(o[2]));
}

void test_tone_cpu() {
    // Identity tables at 257 entries (i / 256, exact as floats): unchanged exactly. At 256 (i / 255 rounded to float)
    // unchanged to the floats' rounding.
    const auto t257 = curve_tables(CurveSet{}, 257), t256 = curve_tables(CurveSet{}, kToneTableSize);
    bool exact = true;
    double worst = 0;
    for (int i = 0; i <= 20; ++i)
        for (int j = 0; j <= 20; j += 4) {
            const Vec3 c{i / 20.0, j / 20.0, (i * j % 21) / 20.0};
            const Vec3 a = apply_tone_curve(c, t257), b = apply_tone_curve(c, t256);
            exact = exact && a == c;
            for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(b[k] - c[k]));
        }
    CHECK(exact);
    CHECK(worst <= 5e-7);
    // A luma-only S-curve keeps R:G:B of a pixel it does not clip.
    CurveSet s;
    s.luma.points = {{0, 0}, {0.25, 0.18}, {0.75, 0.85}, {1, 1}};
    const auto t = curve_tables(s, 257);
    const Vec3 c{0.30, 0.45, 0.20};
    const Vec3 a = apply_tone_curve(c, t);
    CHECK(a[1] != c[1]);
    CHECK(rel_eq(a[0] / a[1], c[0] / c[1], 1e-12) && rel_eq(a[2] / a[1], c[2] / c[1], 1e-12));
    // Out of [0, 1] in: clamped first.
    const Vec3 o = apply_tone_curve({-0.5, 1.5, 0.5}, t257);
    CHECK(o[0] == 0 && o[1] == 1 && o[2] == 0.5);
}

}  // namespace

int main() {
    test_identity();
    test_monotone();
    test_table_rows();
    test_ends_flat();
    test_parametric();
    test_check();
    test_scene_cpu();
    test_tone_cpu();
    return check_result();
}
