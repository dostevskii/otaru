// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-20 (NOTICE).
#include "engine/curves.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace otaru {
namespace {

double unit(double v) { return std::min(std::max(v, 0.0), 1.0); }

// A row of tables (rows of n) at u in [0, 1], read as the shaders read it: linear between two entries (Metal's mix,
// a + (b - a) f, which is exact on an identity row of 2^k + 1 entries).
double read_row(std::span<const float> t, size_t n, size_t row, double u) {
    const double x = unit(u) * double(n - 1);
    const size_t i = std::min(size_t(x), n - 2);
    const double f = x - double(i), a = t[row * n + i], b = t[row * n + i + 1];
    return a + (b - a) * f;
}

// scene_latitude.metal scene_curve_gain with c = 0: the gain on v from one row over +-kSceneStops about kSceneMidGrey.
double scene_gain(double v, std::span<const float> t, size_t n, size_t row) {
    if (!(v > 0) || !std::isfinite(v)) return 1;
    const double u = std::clamp((std::log2(v / kSceneMidGrey) + kSceneStops) / (2 * kSceneStops), 0.0, 1.0);
    // At the clamp, u is the end's: the gain there is held beyond it.
    return std::clamp(std::exp2(2 * kSceneStops * (read_row(t, n, row, u) - u)), std::exp2(-30.0), std::exp2(30.0));
}

}  // namespace

bool ChannelCurve::identity() const { return points == std::vector<Vec2>{{0, 0}, {1, 1}} && parametric.neutral(); }

std::string_view curve_channel_name(CurveChannel c) {
    switch (c) {
    case CurveChannel::Rgb: return "rgb";
    case CurveChannel::Luma: return "luma";
    case CurveChannel::Red: return "red";
    case CurveChannel::Green: return "green";
    case CurveChannel::Blue: return "blue";
    }
    return "";
}

bool CurveSet::identity() const {
    return rgb.identity() && luma.identity() && red.identity() && green.identity() && blue.identity();
}

ChannelCurve& CurveSet::operator[](CurveChannel c) {
    return const_cast<ChannelCurve&>(static_cast<const CurveSet&>(*this)[c]);
}

const ChannelCurve& CurveSet::operator[](CurveChannel c) const {
    switch (c) {
    case CurveChannel::Luma: return luma;
    case CurveChannel::Red: return red;
    case CurveChannel::Green: return green;
    case CurveChannel::Blue: return blue;
    case CurveChannel::Rgb: break;
    }
    return rgb;
}

// Curve.evaluate (CurveMath.swift:151-182). OTARU's change: a segment whose two tangents equal its secant is that
// straight line and is evaluated as the line, so the identity and a region the parametric curve does not reach stay
// bit-equal to x (the Hermite sum gives the same value up to rounding).
double evaluate_points(const std::vector<Vec2>& p, double x) {
    const size_t n = p.size();
    if (n < 2) return x;
    if (x <= p[0][0]) return p[0][1];
    if (x >= p[n - 1][0]) return p[n - 1][1];
    // Secants and tangents.
    std::vector<double> d(n - 1), m(n);
    for (size_t i = 0; i + 1 < n; ++i) d[i] = (p[i + 1][1] - p[i][1]) / std::max(p[i + 1][0] - p[i][0], 1e-6);
    m[0] = d[0];
    m[n - 1] = d[n - 2];
    for (size_t i = 1; i + 1 < n; ++i) m[i] = d[i - 1] * d[i] <= 0 ? 0 : (d[i - 1] + d[i]) / 2;
    for (size_t i = 0; i + 1 < n; ++i) {
        if (d[i] == 0) continue;
        const double a = m[i] / d[i], b = m[i + 1] / d[i], s = a * a + b * b;
        if (s > 9) {
            const double t = 3 / std::sqrt(s);
            m[i] = t * a * d[i];
            m[i + 1] = t * b * d[i];
        }
    }
    // Locate the segment.
    size_t i = 0;
    while (i < n - 2 && x > p[i + 1][0]) ++i;
    if (m[i] == d[i] && m[i + 1] == d[i]) return unit(p[i][1] + (x - p[i][0]) * d[i]);
    const double h = std::max(p[i + 1][0] - p[i][0], 1e-6), t = (x - p[i][0]) / h, t2 = t * t, t3 = t2 * t;
    const double h00 = 2 * t3 - 3 * t2 + 1, h10 = t3 - 2 * t2 + t, h01 = -2 * t3 + 3 * t2, h11 = t3 - t2;
    return unit(h00 * p[i][1] + h10 * h * m[i] + h01 * p[i + 1][1] + h11 * h * m[i + 1]);
}

// ParametricCurve.curve (CurveMath.swift:344-368): each region's offset at its middle is +-100 -> half the region's
// width; each split halfway between its two regions' offsets; held in [0, 1] and never falling, the last point at 1.
std::vector<Vec2> parametric_points(const ParametricCurve& p) {
    const double s[5] = {0, p.shadow_split, p.midtone_split, p.highlight_split, 1};
    const double amounts[4] = {p.shadows, p.darks, p.lights, p.highlights};
    double off[4];
    for (int r = 0; r < 4; ++r) off[r] = amounts[r] / 100 * (s[r + 1] - s[r]) / 2;
    std::vector<Vec2> pts{{0, 0}};
    for (int r = 0; r < 4; ++r) {
        const double mid = (s[r] + s[r + 1]) / 2;
        pts.push_back({mid, mid + off[r]});
        if (r < 3) pts.push_back({s[r + 1], s[r + 1] + (off[r] + off[r + 1]) / 2});
    }
    pts.push_back({1, 1});
    double floor = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        double y = i + 1 == pts.size() ? 1 : unit(pts[i][1]);
        y = std::max(y, floor);
        floor = pts[i][1] = y;
    }
    return pts;
}

// CurveSet.evaluate (CurveMath.swift:484-487): the parametric curve (skipped while neutral), then the point curve.
double evaluate(const ChannelCurve& c, double x) {
    const double u = c.parametric.neutral() ? x : evaluate_points(parametric_points(c.parametric), x);
    return evaluate_points(c.points, u);
}

std::vector<float> curve_tables(const CurveSet& s, int n) {
    std::vector<float> t;
    t.reserve(size_t(5 * n));
    for (const CurveChannel ch : kCurveChannels) {
        const ChannelCurve& c = s[ch];
        // The parametric points once per row, not once per entry (evaluate's own rule otherwise).
        const std::vector<Vec2> pc = c.parametric.neutral() ? std::vector<Vec2>{} : parametric_points(c.parametric);
        for (int i = 0; i < n; ++i) {
            const double x = double(i) / (n - 1);
            const double u = pc.empty() ? x : evaluate_points(pc, x);
            t.push_back(float(evaluate_points(c.points, u)));
        }
    }
    return t;
}

void check_curves(const CurveSet& s, std::string_view field) {
    // ponytail: 1e-9 of slack on the gaps: an editor that clamps to "neighbour +- 0.01" lands within rounding of it.
    constexpr double kSlack = 1e-9, kPointGap = 0.01, kSplitGap = 0.05;
    for (const CurveChannel ch : kCurveChannels) {
        const ChannelCurve& c = s[ch];
        const auto fail = [&](const std::string& why) {
            throw std::invalid_argument(std::string(field) + "." + std::string(curve_channel_name(ch)) + ": " + why);
        };
        if (c.points.size() < 2 || c.points.size() > kMaxCurvePoints)
            fail(std::to_string(c.points.size()) + " points, not 2.." + std::to_string(kMaxCurvePoints));
        for (size_t i = 0; i < c.points.size(); ++i) {
            const auto [x, y] = c.points[i];
            if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1))   // NaN fails too
                fail("point " + std::to_string(i + 1) + " (" + std::to_string(x) + ", " + std::to_string(y) +
                     ") outside [0, 1]");
            if (i > 0 && !(x - c.points[i - 1][0] >= kPointGap - kSlack))
                fail("point " + std::to_string(i + 1) + ": x not 0.01 past the point before");
        }
        const ParametricCurve& p = c.parametric;
        for (const double a : {p.highlights, p.lights, p.darks, p.shadows})
            if (!(a >= -100 && a <= 100)) fail("a region amount " + std::to_string(a) + " outside -100..100");
        const double sp[5] = {0, p.shadow_split, p.midtone_split, p.highlight_split, 1};
        for (int i = 0; i < 4; ++i)
            if (!(sp[i + 1] - sp[i] >= kSplitGap - kSlack))
                fail("splits (" + std::to_string(sp[1]) + ", " + std::to_string(sp[2]) + ", " + std::to_string(sp[3]) +
                     ") not 0.05 apart from each other and the ends");
    }
}

Vec3 apply_scene_curve(Vec3 c, std::span<const float> t, const Vec3& y_row) {
    const size_t n = t.size() / 5;
    // Metal's max(NaN, 0) is 0: fmax, not std::max.
    const double y = y_row[0] * std::fmax(c[0], 0) + y_row[1] * std::fmax(c[1], 0) + y_row[2] * std::fmax(c[2], 0);
    const double g = scene_gain(y, t, n, 1);
    for (double& v : c) v *= g;
    for (double& v : c) v *= scene_gain(v, t, n, 0);
    for (size_t k = 0; k < 3; ++k) c[k] *= scene_gain(c[k], t, n, 2 + k);
    return c;
}

Vec3 apply_tone_curve(Vec3 c, std::span<const float> t) {
    const size_t n = t.size() / 5;
    for (double& v : c) v = unit(v);
    const double ly = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
    const double g = ly > 1e-4 ? read_row(t, n, 1, ly) / ly : 1;
    for (double& v : c) v = unit(v * g);
    for (double& v : c) v = read_row(t, n, 0, v);
    for (size_t k = 0; k < 3; ++k) c[k] = read_row(t, n, 2 + k, c[k]);
    return c;
}

}  // namespace otaru
