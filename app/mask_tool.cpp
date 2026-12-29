#include "app/mask_tool.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "engine/transform.hpp"

namespace otaru::app {

namespace {

constexpr double kRad = std::numbers::pi / 180;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool valid(Vec2 p) { return std::isfinite(p[0]) && std::isfinite(p[1]); }

// metric = S * k: S's long side is 1
Vec2 axes(double aspect) { return aspect >= 1 ? Vec2{1, 1 / aspect} : Vec2{aspect, 1}; }
Vec2 to_metric(Vec2 s, double aspect) {
    const Vec2 k = axes(aspect);
    return {s[0] * k[0], s[1] * k[1]};
}
Vec2 from_metric(Vec2 q, double aspect) {
    const Vec2 k = axes(aspect);
    return {q[0] / k[0], q[1] / k[1]};
}
Vec2 clamp01(Vec2 s) { return {std::clamp(s[0], 0.0, 1.0), std::clamp(s[1], 0.0, 1.0)}; }
double dist(Vec2 a, Vec2 b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }

// the point of the ellipse's own frame (u, v) (metric, from the centre) in S
Vec2 ellipse_point(const MaskPart& p, double aspect, double u, double v) {
    const double c = std::cos(p.angle * kRad), s = std::sin(p.angle * kRad);
    const Vec2 q = to_metric(p.centre, aspect);
    return from_metric({q[0] + u * c - v * s, q[1] + u * s + v * c}, aspect);
}

// a Shift drag's end: the vector from `from` to `to` at the nearest 15 degrees
Vec2 snapped(Vec2 from, Vec2 to) {
    const double dx = to[0] - from[0], dy = to[1] - from[1], len = std::hypot(dx, dy);
    const double step = 15 * kRad, a = std::round(std::atan2(dy, dx) / step) * step;
    return {from[0] + len * std::cos(a), from[1] + len * std::sin(a)};
}

// a move of delta by which every point of `pts` stays inside [0, 1]^2 where it can
Vec2 kept_inside(const std::vector<Vec2>& pts, Vec2 delta) {
    Vec2 out = delta;
    for (int k = 0; k < 2; ++k) {
        double lo = -1e9, hi = 1e9;
        for (const Vec2& p : pts) lo = std::max(lo, -p[k]), hi = std::min(hi, 1 - p[k]);
        if (lo <= hi) out[k] = std::clamp(delta[k], lo, hi);
    }
    return out;
}

// a polygon of n sides about c (the handles are rings: kRingSides, the pin's dot kDotSides)
void add_ring(std::vector<Segment>& out, Vec2 c, double r, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const double a = 2 * std::numbers::pi * double(i) / double(n), b = 2 * std::numbers::pi * double(i + 1) / double(n);
        out.push_back({c[0] + r * std::cos(a), c[1] + r * std::sin(a), c[0] + r * std::cos(b), c[1] + r * std::sin(b)});
    }
}

// a segment as at most kMaxDashes dashes (dash 8 unit, gap 6 unit; longer lines get longer dashes)
void add_dashed(std::vector<Segment>& out, const Segment& s, double unit) {
    const double dx = s.x1 - s.x0, dy = s.y1 - s.y0, len = std::hypot(dx, dy);
    const double period = std::max(14 * unit, len / kMaxDashes);
    for (size_t i = 0; i < kMaxDashes; ++i) {
        const double t = double(i) * period;
        if (t >= len) break;
        const double a = t / len, b = std::min(t + period * 8 / 14, len) / len;
        out.push_back({s.x0 + a * dx, s.y0 + a * dy, s.x0 + b * dx, s.y0 + b * dy});
    }
}

// the line through screen points p and q, cut to the picture [0, sw] x [0, sh] (Liang-Barsky); none when it misses. dashed: unit > 0
void add_line(std::vector<Segment>& out, const MaskMap& m, Vec2 p, Vec2 q, double dashed_unit = 0) {
    const double dx = q[0] - p[0], dy = q[1] - p[1];
    if (std::hypot(dx, dy) < 1e-9) return;
    double t0 = -1e9, t1 = 1e9;
    const double lo[2] = {0, 0}, hi[2] = {double(m.sw), double(m.sh)}, d[2] = {dx, dy};
    for (int k = 0; k < 2; ++k) {
        if (std::abs(d[k]) < 1e-12) {
            if (p[k] < lo[k] || p[k] > hi[k]) return;
            continue;
        }
        double a = (lo[k] - p[k]) / d[k], b = (hi[k] - p[k]) / d[k];
        if (a > b) std::swap(a, b);
        t0 = std::max(t0, a), t1 = std::min(t1, b);
    }
    if (t0 >= t1) return;
    const Segment cut{p[0] + t0 * dx, p[1] + t0 * dy, p[0] + t1 * dx, p[1] + t1 * dy};
    if (dashed_unit > 0) add_dashed(out, cut, dashed_unit);
    else out.push_back(cut);
}

// the line through S point s with metric direction dir, across the picture
void add_s_line(std::vector<Segment>& out, const MaskMap& m, Vec2 s, Vec2 dir, double dashed_unit = 0) {
    const Vec2 q = to_metric(s, m.aspect);
    const Vec2 p0 = s_to_screen(m, s), p1 = s_to_screen(m, from_metric({q[0] + 0.1 * dir[0], q[1] + 0.1 * dir[1]}, m.aspect));
    if (valid(p0) && valid(p1)) add_line(out, m, p0, p1, dashed_unit);
}

std::vector<Vec2> ellipse_px(const MaskPart& p, const MaskMap& m) {
    std::vector<Vec2> pts;
    for (size_t i = 0; i < kRadialSegments; ++i) {
        const double t = 2 * std::numbers::pi * double(i) / double(kRadialSegments);
        pts.push_back(s_to_screen(m, ellipse_point(p, m.aspect, p.rx * std::cos(t), p.ry * std::sin(t))));
    }
    return pts;
}

double dist_to_segment(Vec2 p, Vec2 a, Vec2 b) {
    const double dx = b[0] - a[0], dy = b[1] - a[1], len2 = dx * dx + dy * dy;
    const double t = len2 > 0 ? std::clamp(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / len2, 0.0, 1.0) : 0;
    return dist(p, {a[0] + t * dx, a[1] + t * dy});
}

}  // namespace

MaskMap mask_map(const RenderSettings& s, int uw, int uh, int sw, int sh) {
    MaskMap m;
    m.to_s = mask_frame(s, uw, uh, false);
    m.from_s = inverse(m.to_s);
    m.aspect = uh > 0 ? double(uw) / uh : 1;
    m.sw = sw, m.sh = sh;
    return m;
}

Vec2 screen_to_s(const MaskMap& m, Vec2 px) {
    if (m.sw <= 0 || m.sh <= 0) return {kNaN, kNaN};
    return mask_frame_point(m.to_s, {px[0] / m.sw, px[1] / m.sh});
}

Vec2 s_to_screen(const MaskMap& m, Vec2 s) {
    const Vec3 v = m.from_s * Vec3{s[0], s[1], 1};
    if (!(v[2] > kTfMinW)) return {kNaN, kNaN};
    return {v[0] / v[2] * m.sw, v[1] / v[2] * m.sh};
}

MaskHit mask_hit(const MaskPart& part, const MaskMap& m, Vec2 px, double reach) {
    struct Spot {
        MaskHit hit;
        Vec2 at;
    };
    std::vector<Spot> spots;   // the pin last: it wins a tie
    if (part.kind == PartKind::linear) {
        spots = {{MaskHit::End0, s_to_screen(m, part.a)}, {MaskHit::End1, s_to_screen(m, part.b)},
                 {MaskHit::Pin, s_to_screen(m, {(part.a[0] + part.b[0]) / 2, (part.a[1] + part.b[1]) / 2})}};
    } else if (part.kind == PartKind::radial) {
        const double r[4][2] = {{part.rx, 0}, {0, part.ry}, {-part.rx, 0}, {0, -part.ry}};
        for (int k = 0; k < 4; ++k) spots.push_back({MaskHit(int(MaskHit::Radius0) + k), s_to_screen(m, ellipse_point(part, m.aspect, r[k][0], r[k][1]))});
        spots.push_back({MaskHit::Pin, s_to_screen(m, part.centre)});
    } else {
        return MaskHit::None;
    }
    MaskHit best = MaskHit::None;
    double best_d = reach;
    for (const Spot& s : spots) {
        if (!valid(s.at)) continue;
        const double d = dist(s.at, px);
        if (d <= best_d) best = s.hit, best_d = d;
    }
    if (best != MaskHit::None || part.kind != PartKind::radial) return best;
    // outside the outline and near it: turning (the ellipse's d > 1 in metric)
    const Vec2 s = screen_to_s(m, px);
    if (!valid(s)) return MaskHit::None;
    const Vec2 q = to_metric(s, m.aspect), c = to_metric(part.centre, m.aspect);
    const double ca = std::cos(part.angle * kRad), sa = std::sin(part.angle * kRad), qx = q[0] - c[0], qy = q[1] - c[1];
    const double u = qx * ca + qy * sa, v = -qx * sa + qy * ca;
    if (std::hypot(u / std::max(part.rx, 1e-9), v / std::max(part.ry, 1e-9)) <= 1) return MaskHit::None;
    const std::vector<Vec2> ring = ellipse_px(part, m);
    double near = 1e300;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Vec2 a = ring[i], b = ring[(i + 1) % ring.size()];
        if (valid(a) && valid(b)) near = std::min(near, dist_to_segment(px, a, b));
    }
    return near <= kMaskRotateReach * reach ? MaskHit::Rotate : MaskHit::None;
}

std::optional<MaskPart> new_linear(const MaskMap& m, Vec2 from_px, Vec2 to_px, bool shift) {
    if (shift) to_px = snapped(from_px, to_px);
    const Vec2 a = screen_to_s(m, from_px), b = screen_to_s(m, to_px);
    if (!valid(a) || !valid(b)) return std::nullopt;
    MaskPart p;
    p.kind = PartKind::linear;
    p.a = clamp01(a), p.b = clamp01(b);
    const Vec2 qa = to_metric(p.a, m.aspect), qb = to_metric(p.b, m.aspect);
    if (dist(qa, qb) < kMinGradient) return std::nullopt;
    return p;
}

std::optional<MaskPart> new_radial(const MaskMap& m, Vec2 from_px, Vec2 to_px, bool shift) {
    const Vec2 c = screen_to_s(m, from_px), e = screen_to_s(m, to_px);
    if (!valid(c) || !valid(e)) return std::nullopt;
    MaskPart p;
    p.kind = PartKind::radial;
    p.centre = clamp01(c);
    const Vec2 qc = to_metric(p.centre, m.aspect), qe = to_metric(e, m.aspect);
    double dx = std::abs(qe[0] - qc[0]), dy = std::abs(qe[1] - qc[1]);
    if (std::hypot(dx, dy) < kMinGradient) return std::nullopt;
    if (shift) dx = dy = std::hypot(dx, dy);
    else if (dx < kMinRadius) dx = dy;   // an axis-aligned drag makes a circle of the other axis, not a hairline
    else if (dy < kMinRadius) dy = dx;
    p.rx = std::clamp(dx, kMinRadius, kMaxRadius);
    p.ry = std::clamp(dy, kMinRadius, kMaxRadius);
    p.angle = 0;
    return p;
}

MaskPart drag_part(const MaskPart& start, MaskHit hit, const MaskMap& m, Vec2 press_px, Vec2 now_px, bool shift) {
    MaskPart out = start;
    const Vec2 press = screen_to_s(m, press_px);
    if (hit == MaskHit::End0 || hit == MaskHit::End1) {
        const Vec2& fixed = hit == MaskHit::End0 ? start.b : start.a;
        if (shift) {
            const Vec2 f = s_to_screen(m, fixed);
            if (!valid(f)) return start;
            now_px = snapped(f, now_px);
        }
        const Vec2 s = screen_to_s(m, now_px);
        if (!valid(s)) return start;
        (hit == MaskHit::End0 ? out.a : out.b) = clamp01(s);
        return out;
    }
    const Vec2 now = screen_to_s(m, now_px);
    if (!valid(now) || !valid(press)) return start;
    const Vec2 delta{now[0] - press[0], now[1] - press[1]};
    if (hit == MaskHit::Pin && start.kind == PartKind::linear) {
        const Vec2 d = kept_inside({start.a, start.b}, delta);
        out.a = {start.a[0] + d[0], start.a[1] + d[1]};
        out.b = {start.b[0] + d[0], start.b[1] + d[1]};
    } else if (hit == MaskHit::Pin && start.kind == PartKind::radial) {
        const Vec2 d = kept_inside({start.centre}, delta);
        out.centre = {start.centre[0] + d[0], start.centre[1] + d[1]};
    } else if (start.kind == PartKind::radial && hit >= MaskHit::Radius0 && hit <= MaskHit::Radius3) {
        const Vec2 q = to_metric(now, m.aspect), c = to_metric(start.centre, m.aspect);
        const double ca = std::cos(start.angle * kRad), sa = std::sin(start.angle * kRad), qx = q[0] - c[0], qy = q[1] - c[1];
        const double u = qx * ca + qy * sa, v = -qx * sa + qy * ca;
        if ((int(hit) - int(MaskHit::Radius0)) % 2 == 0) out.rx = std::clamp(std::abs(u), kMinRadius, kMaxRadius);
        else out.ry = std::clamp(std::abs(v), kMinRadius, kMaxRadius);
    } else if (start.kind == PartKind::radial && hit == MaskHit::Rotate) {
        const Vec2 c = to_metric(start.centre, m.aspect), q0 = to_metric(press, m.aspect), q1 = to_metric(now, m.aspect);
        const double turn = std::atan2(q1[1] - c[1], q1[0] - c[0]) - std::atan2(q0[1] - c[1], q0[0] - c[0]);
        double a = std::fmod(start.angle + turn / kRad, 360.0);
        if (a > 180) a -= 360;
        if (a <= -180) a += 360;
        out.angle = a;
    }
    return out;
}

std::vector<Segment> mask_part_segments(const MaskPart& part, const MaskMap& m, double unit) {
    std::vector<Segment> out;
    const auto ring = [&](Vec2 s, bool pin) {   // a ring about 10 device px across; the pin has a small dot in it
        const Vec2 p = s_to_screen(m, s);
        if (!valid(p)) return;
        add_ring(out, p, 5 * unit, kRingSides);
        if (pin) add_ring(out, p, 1.5 * unit, kDotSides);
    };
    if (part.kind == PartKind::linear) {
        const Vec2 qa = to_metric(part.a, m.aspect), qb = to_metric(part.b, m.aspect);
        const double len = dist(qa, qb);
        if (len < 1e-9) return out;
        const Vec2 dir{-(qb[1] - qa[1]) / len, (qb[0] - qa[0]) / len};   // across the gradient
        const Vec2 mid{(part.a[0] + part.b[0]) / 2, (part.a[1] + part.b[1]) / 2};
        add_s_line(out, m, part.a, dir);
        add_s_line(out, m, mid, dir, unit);   // the middle line is dashed
        add_s_line(out, m, part.b, dir);
        ring(part.a, false);
        ring(mid, true);
        ring(part.b, false);
    } else if (part.kind == PartKind::radial) {
        const std::vector<Vec2> outline = ellipse_px(part, m);
        for (size_t i = 0; i < outline.size(); ++i) {
            const Vec2 a = outline[i], b = outline[(i + 1) % outline.size()];
            if (valid(a) && valid(b)) out.push_back({a[0], a[1], b[0], b[1]});
        }
        ring(part.centre, true);
        const double r[4][2] = {{part.rx, 0}, {0, part.ry}, {-part.rx, 0}, {0, -part.ry}};
        for (const auto& e : r) ring(ellipse_point(part, m.aspect, e[0], e[1]), false);
    }
    return out;
}

BrushSet BrushSet::clamped() const {
    const auto hold = [](double v, double lo, double hi, double def) { return std::isnan(v) ? def : std::clamp(v, lo, hi); };
    const BrushSet d;
    return {hold(size, kBrushSizeMin, kBrushSizeMax, d.size), hold(feather, 0, 100, d.feather), hold(flow, 0, 100, d.flow), hold(density, 0, 100, d.density)};
}

BrushSet BrushSet::stepped(int size_steps, int feather_steps) const {
    BrushSet b = *this;
    b.size *= std::pow(kBrushSizeStep, size_steps);
    b.feather += feather_steps * kBrushFeatherStep;
    return b.clamped();
}

std::optional<Stroke> stroke_grown(const Stroke& stroke, Vec2 s, double aspect) {
    if (!valid(s)) return std::nullopt;
    const StrokePoint p = pack_point(s);
    if (!stroke.pts.empty() && dist(to_metric(unpack_point(stroke.pts.back()), aspect), to_metric(unpack_point(p), aspect)) < 0.1 * stroke.r) return std::nullopt;
    Stroke out = stroke;
    out.pts.push_back(p);
    return out;
}

std::vector<Segment> brush_cursor_segments(const MaskMap& m, Vec2 px, double r, double feather, double unit) {
    std::vector<Segment> out;
    const Vec2 c = screen_to_s(m, px);
    if (!valid(c)) return out;
    const Vec2 q = to_metric(c, m.aspect);
    const double inner = r * (1 - std::clamp(feather, 0.0, 100.0) / 100);
    for (const auto& [radius, dashed] : {std::pair{r, false}, std::pair{inner, true}}) {
        if (dashed && (!(radius > 0) || radius >= r)) continue;   // no core, or the core is the whole disc
        Vec2 prev{};
        for (size_t i = 0; i <= kCursorSides; ++i) {
            const double t = 2 * std::numbers::pi * double(i) / double(kCursorSides);
            const Vec2 p = s_to_screen(m, from_metric({q[0] + radius * std::cos(t), q[1] + radius * std::sin(t)}, m.aspect));
            if (i > 0 && (!dashed || i % 2) && valid(prev) && valid(p)) out.push_back({prev[0], prev[1], p[0], p[1]});
            prev = p;
        }
    }
    const double arm = kCursorCross * unit;   // the "+": screen-aligned, kCursorCross device px each way
    out.push_back({px[0] - arm, px[1], px[0] + arm, px[1]});
    out.push_back({px[0], px[1] - arm, px[0], px[1] + arm});
    return out;
}

}  // namespace otaru::app
