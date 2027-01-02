// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-20 (NOTICE).
#include "app/curve_edit.hpp"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>

#include "app/strings.hpp"

namespace otaru::app {

namespace {

constexpr double kGap = 0.01, kRemoveMargin = 0.2, kSplitGap = 0.05;
constexpr double kOnLine = 6;   // px: a press this near the curve is on it

double unit(double v) { return std::clamp(v, 0.0, 1.0); }
// min(max()) as SpektraLab writes it: std::clamp asserts when lo > hi by an ulp (splits 0.05 apart added up in doubles)
double held(double v, double lo, double hi) { return std::min(std::max(v, lo), hi); }

}  // namespace

std::optional<Press> press(ChannelCurve& c, Vec2 p, Vec2 size, double radius) {
    std::vector<Vec2>& pts = c.points;
    if (!(size[0] > 0 && size[1] > 0) || pts.size() < 2) return std::nullopt;
    const auto take = [&](size_t i) { return Press{i, {pts[i][0] - p[0], pts[i][1] - p[1]}, false, false}; };
    std::optional<size_t> best;   // the point nearest to p within radius, in px (a wide plot keeps a round target)
    double best_d = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        const double d = std::hypot((pts[i][0] - p[0]) * size[0], (pts[i][1] - p[1]) * size[1]);
        if (d <= radius && (!best || d < best_d)) best = i, best_d = d;
    }
    if (best) return take(*best);
    if (!(p[0] > pts.front()[0] + kGap && p[0] < pts.back()[0] - kGap)) return std::nullopt;   // past an end: flat
    if (-p[1] * size[1] > radius || (p[1] - 1) * size[1] > radius) return std::nullopt;   // above or below the plot
    for (size_t i = 0; i < pts.size(); ++i)   // a new point there would sit under 0.01 from this one
        if (std::abs(pts[i][0] - p[0]) < kGap) {   // (it is over `radius` away: it comes to the press)
            pts[i][1] = unit(p[1]);
            return Press{i, {pts[i][0] - p[0], pts[i][1] - p[1]}, false, true};
        }
    if (pts.size() >= kMaxCurvePoints) return std::nullopt;
    Vec2 on{p[0], evaluate_points(pts, p[0])};
    const bool bent = std::abs(on[1] - p[1]) * size[1] > kOnLine;
    if (bent) on[1] = unit(p[1]);
    const auto at = std::find_if(pts.begin(), pts.end(), [&](const Vec2& q) { return q[0] > on[0]; });
    const size_t i = size_t(at - pts.begin());   // (before the insert: the operands' order is unspecified)
    pts.insert(at, on);
    return Press{i, {on[0] - p[0], on[1] - p[1]}, true, bent};
}

std::optional<size_t> drag(ChannelCurve& c, size_t i, Vec2 u) {
    std::vector<Vec2>& pts = c.points;
    if (i >= pts.size()) return std::nullopt;
    const size_t last = pts.size() - 1;
    const bool outside = u[0] < -kRemoveMargin || u[0] > 1 + kRemoveMargin || u[1] < -kRemoveMargin ||
                         u[1] > 1 + kRemoveMargin;
    if (outside && i > 0 && i < last) {
        pts.erase(pts.begin() + std::ptrdiff_t(i));
        return std::nullopt;
    }
    const double lo = i == 0 ? 0 : pts[i - 1][0] + kGap, hi = i == last ? 1 : pts[i + 1][0] - kGap;
    pts[i] = {held(unit(u[0]), std::min(lo, hi), std::max(lo, hi)), unit(u[1])};
    return i;
}

bool remove_point(ChannelCurve& c, size_t i) {
    if (i == 0 || i + 1 >= c.points.size()) return false;
    c.points.erase(c.points.begin() + std::ptrdiff_t(i));
    return true;
}

void set_split(ParametricCurve& p, int k, double v) {
    if (k == 0) p.shadow_split = held(v, kSplitGap, p.midtone_split - kSplitGap);
    else if (k == 1) p.midtone_split = held(v, p.shadow_split + kSplitGap, p.highlight_split - kSplitGap);
    else p.highlight_split = held(v, p.midtone_split + kSplitGap, 1 - kSplitGap);
}

double curve_readout_value(bool scene, double u) {
    return scene ? (2 * u - 1) * kSceneStops : std::round(unit(u) * 255);
}

std::wstring curve_readout(bool scene, double in, double out) {
    const auto number = [&](double v) {
        wchar_t s[32];
        if (scene) {
            if (std::abs(v) < 0.005) v = 0;   // never "-0.00"
            std::swprintf(s, std::size(s), L"%.2f", v);
        } else {
            std::swprintf(s, std::size(s), L"%d", int(std::lround(v)));
        }
        return std::wstring(s);
    };
    return std::wstring(tr(Str::CurveIn)) + L" " + number(in) + L" · " + std::wstring(tr(Str::CurveOut)) + L" " +
           number(out);
}

std::string_view curve_control_id(bool scene, CurveChannel ch) {
    static constexpr std::string_view kScene[] = {"scene_curve_rgb", "scene_curve_luma", "scene_curve_red",
                                                  "scene_curve_green", "scene_curve_blue"};
    static constexpr std::string_view kTone[] = {"tone_curve_rgb", "tone_curve_luma", "tone_curve_red",
                                                 "tone_curve_green", "tone_curve_blue"};
    return (scene ? kScene : kTone)[size_t(ch)];
}

std::optional<CurveId> curve_id_of(std::string_view control) {
    for (const bool scene : {true, false})
        for (const CurveChannel ch : kCurveChannels)
            if (curve_control_id(scene, ch) == control) return CurveId{scene, ch};
    return std::nullopt;
}

std::vector<float> scene_distribution(const AePreview& p, const CurveSet& curves, double gain_ev, const Vec3& y_row) {
    const size_t pixels = size_t(std::max(p.width, 0)) * size_t(std::max(p.height, 0));
    if (pixels == 0 || p.prophoto.size() < pixels * 3) return {};
    const std::vector<float> tables = curve_tables(curves, kSceneTableSize);
    const size_t stride = std::max<size_t>(1, pixels / 6000);
    const double gain = std::exp2(gain_ev);
    std::vector<double> bins(kDistBins, 0.0);
    for (size_t i = 0; i < pixels; i += stride) {
        const double* v = &p.prophoto[i * 3];
        const Vec3 out = apply_scene_curve({v[0] * gain, v[1] * gain, v[2] * gain}, tables, y_row);
        const double y = y_row[0] * std::max(out[0], 0.0) + y_row[1] * std::max(out[1], 0.0) +
                         y_row[2] * std::max(out[2], 0.0);
        double u = 0;   // black and nothing: the bottom bin
        if (y > 0 && std::isfinite(y)) u = (std::log2(y / kSceneMidGrey) / kSceneStops + 1) / 2;
        bins[size_t(std::clamp(int(std::floor(u * kDistBins)), 0, kDistBins - 1))] += 1;
    }
    const double top = *std::max_element(bins.begin(), bins.end());
    std::vector<float> h(kDistBins, 0.f);
    for (size_t b = 0; b < bins.size(); ++b) h[b] = float(std::sqrt(bins[b] / top));
    return h;
}

}  // namespace otaru::app
