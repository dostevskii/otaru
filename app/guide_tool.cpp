#include "app/guide_tool.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace otaru::app {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kMinGuideShare = 0.02;   // P21-R8: the shortest guide, of the frame's long side

bool finite(Vec2 p) { return std::isfinite(p[0]) && std::isfinite(p[1]); }

// a guide end (a share of the frame before the transform) on screen; NaN: behind
Vec2 to_screen(const Mat3& forward, Vec2 share, int tw, int th) {
    const Vec3 v = forward * Vec3{share[0] * tw, share[1] * th, 1};
    if (!(v[2] > kTfMinW)) return {kNaN, kNaN};
    return {v[0] / v[2], v[1] / v[2]};
}

// a screen point back to a share of the frame before the transform (outside [0, 1] when it is in the empty area); NaN: behind
Vec2 to_share(const TransformMap& map, Vec2 screen_px, int tw, int th) {
    const Vec2 s = map.source(screen_px);
    if (!finite(s)) return {kNaN, kNaN};
    return {s[0] / tw, s[1] / th};
}

// final review M3: the segment a-b cut to the unit square along its own line (Liang-Barsky), so a guide end drawn into the empty area keeps the guide's direction;
// false: the line misses the square (or a == b outside it)
bool clip_to_unit(Vec2& a, Vec2& b) {
    const double dx = b[0] - a[0], dy = b[1] - a[1];
    double t0 = 0, t1 = 1;
    const double p[4] = {-dx, dx, -dy, dy}, q[4] = {a[0], 1 - a[0], a[1], 1 - a[1]};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0) return false;
            continue;
        }
        const double r = q[i] / p[i];
        if (p[i] < 0) t0 = std::max(t0, r);
        else t1 = std::min(t1, r);
    }
    if (!(t0 <= t1)) return false;
    const Vec2 a0 = a;
    a = {std::clamp(a0[0] + t0 * dx, 0.0, 1.0), std::clamp(a0[1] + t0 * dy, 0.0, 1.0)};   // (the clamp only absorbs rounding at the border)
    b = {std::clamp(a0[0] + t1 * dx, 0.0, 1.0), std::clamp(a0[1] + t1 * dy, 0.0, 1.0)};
    return true;
}

double segment_distance(Vec2 p, Vec2 a, Vec2 b) {
    const double dx = b[0] - a[0], dy = b[1] - a[1], len2 = dx * dx + dy * dy;
    const double u = len2 > 0 ? std::clamp(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / len2, 0.0, 1.0) : 0.0;
    return std::hypot(p[0] - (a[0] + u * dx), p[1] - (a[1] + u * dy));
}

}  // namespace

GuideHitAt guide_hit(const std::vector<GuideLine>& guides, const Transform& t, int tw, int th, Vec2 frame_px, double reach) {
    const Mat3 forward = transform_matrix(t, tw, th);
    GuideHitAt best;
    double best_d = reach;
    for (size_t i = 0; i < guides.size(); ++i) {   // the ends first
        const Vec2 a = to_screen(forward, guides[i].a, tw, th), b = to_screen(forward, guides[i].b, tw, th);
        if (!finite(a) || !finite(b)) continue;
        for (const auto& [p, hit] : {std::pair{a, GuideHit::End0}, std::pair{b, GuideHit::End1}})
            if (const double d = std::hypot(frame_px[0] - p[0], frame_px[1] - p[1]); d <= best_d) best = {int(i), hit}, best_d = d;
    }
    if (best.hit != GuideHit::None) return best;
    best_d = reach;
    for (size_t i = 0; i < guides.size(); ++i) {
        const Vec2 a = to_screen(forward, guides[i].a, tw, th), b = to_screen(forward, guides[i].b, tw, th);
        if (!finite(a) || !finite(b)) continue;
        if (const double d = segment_distance(frame_px, a, b); d <= best_d) best = {int(i), GuideHit::Line}, best_d = d;
    }
    return best;
}

std::optional<GuideLine> guide_from_drag(Vec2 from_px, Vec2 to_px, const Transform& t, int tw, int th) {
    const TransformMap map(t, tw, th);
    Vec2 a = to_share(map, from_px, tw, th), b = to_share(map, to_px, tw, th);
    if (!finite(a) || !finite(b) || !clip_to_unit(a, b)) return std::nullopt;
    if (!(std::hypot((b[0] - a[0]) * tw, (b[1] - a[1]) * th) >= kMinGuideShare * std::max(tw, th))) return std::nullopt;
    return GuideLine{a, b};
}

std::vector<GuideLine> move_guide_end(std::vector<GuideLine> guides, int index, GuideHit end, Vec2 to_px, const Transform& t, int tw, int th) {
    if (index < 0 || size_t(index) >= guides.size() || (end != GuideHit::End0 && end != GuideHit::End1)) return guides;
    Vec2 moved = to_share(TransformMap(t, tw, th), to_px, tw, th);
    if (!finite(moved)) return guides;
    GuideLine& g = guides[size_t(index)];
    Vec2& end_p = end == GuideHit::End0 ? g.a : g.b;
    Vec2 fixed = end == GuideHit::End0 ? g.b : g.a;
    if (!clip_to_unit(fixed, moved)) return guides;   // (the fixed end is inside: clipped, it stays; the moved one is cut along the line from it)
    end_p = moved;
    return guides;
}

std::vector<Segment> guide_segments(const std::vector<GuideLine>& guides, const Transform& t, int tw, int th, double unit) {
    const Mat3 forward = transform_matrix(t, tw, th);
    std::vector<Segment> out;
    for (const GuideLine& g : guides) {
        const Vec2 a = to_screen(forward, g.a, tw, th), b = to_screen(forward, g.b, tw, th);
        if (!finite(a) || !finite(b)) continue;
        out.push_back({a[0], a[1], b[0], b[1]});
        for (const Vec2 p : {a, b}) {   // a square of 8 device px about the end
            const double h = 4 * unit, x0 = p[0] - h, x1 = p[0] + h, y0 = p[1] - h, y1 = p[1] + h;
            out.push_back({x0, y0, x1, y0});
            out.push_back({x1, y0, x1, y1});
            out.push_back({x1, y1, x0, y1});
            out.push_back({x0, y1, x0, y0});
        }
    }
    return out;
}

}  // namespace otaru::app
