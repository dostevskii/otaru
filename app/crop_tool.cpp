#include "app/crop_tool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace otaru::app {

namespace {

constexpr double kRad = std::numbers::pi / 180;

struct Moves {
    int x = 0, y = 0;   // -1: the left / top side moves, 1: the right / bottom one, 0: neither (the box keeps its middle)
};

Moves moves(CropHit hit) {
    switch (hit) {
    case CropHit::Left: return {-1, 0};
    case CropHit::Right: return {1, 0};
    case CropHit::Top: return {0, -1};
    case CropHit::Bottom: return {0, 1};
    case CropHit::TopLeft: return {-1, -1};
    case CropHit::TopRight: return {1, -1};
    case CropHit::BottomLeft: return {-1, 1};
    case CropHit::BottomRight: return {1, 1};
    default: return {};
    }
}

// b with sides bw x bh, the side that does not move kept (an axis that does not move keeps its middle).
Rect sized(const Rect& b, Moves m, double bw, double bh) {
    const auto span = [](int move, double lo, double hi, double size, double& a, double& z) {
        if (move > 0) a = lo, z = lo + size;
        else if (move < 0) a = hi - size, z = hi;
        else a = (lo + hi) / 2 - size / 2, z = (lo + hi) / 2 + size / 2;
    };
    Rect r;
    span(m.x, b.x0, b.x1, bw, r.x0, r.x1);
    span(m.y, b.y0, b.y1, bh, r.y0, r.y1);
    return r;
}

// The state whose box is `box` over the same picture as s: A at the box's middle, C the picture's point under it.
CropState from_box(const CropState& s, const Rect& box, int w, int h) {
    const PxSize t = turned_size(w, h, s.g);
    const double c = std::cos(s.g.angle * kRad), n = std::sin(s.g.angle * kRad);
    const Vec2 b{(box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2};
    const double dx = b[0] - s.anchor[0], dy = b[1] - s.anchor[1];
    CropState r{s.g, b};
    r.g.cx = (s.g.cx * t.w + c * dx + n * dy) / t.w;
    r.g.cy = (s.g.cy * t.h - n * dx + c * dy) / t.h;
    r.g.w = (box.x1 - box.x0) / t.w;
    r.g.h = (box.y1 - box.y0) / t.h;
    return r;
}

// The largest t in [0, 1] with ok(t); ok(0) holds and the t that hold are an interval from 0.
template <class Ok>
double reach(Ok ok) {
    if (ok(1.0)) return 1;
    double lo = 0, hi = 1;
    for (int i = 0; i < 60; ++i) {
        const double mid = (lo + hi) / 2;
        (ok(mid) ? lo : hi) = mid;
    }
    return lo;
}

double lerp(double a, double b, double t) { return a + (b - a) * t; }

// g with (cx, cy) held where its turned box stays in the frame (each axis on its own); a box wider than the frame: the middle.
Geometry held(Geometry g, int w, int h) {
    const PxSize t = turned_size(w, h, g);
    const double c = std::abs(std::cos(g.angle * kRad)), n = std::abs(std::sin(g.angle * kRad));
    const double ex = g.w * t.w / 2 * c + g.h * t.h / 2 * n, ey = g.w * t.w / 2 * n + g.h * t.h / 2 * c;
    const auto hold = [](double v, double e, double side) { return e * 2 >= side ? 0.5 : std::clamp(v, e / side, 1 - e / side); };
    g.cx = hold(g.cx, ex, t.w);
    g.cy = hold(g.cy, ey, t.h);
    return g;
}

// A fitted box with a side under min(kMinCropPx, the frame's side) grown to it about its centre (ratio kept), the centre moved in
// as far as that box needs, then fitted again (a frame too small for it keeps the smaller box).
Geometry floored(const Geometry& g, int w, int h) {
    const PxSize t = turned_size(w, h, g);
    const double grow = std::max(std::min<double>(kMinCropPx, t.w) / (g.w * t.w), std::min<double>(kMinCropPx, t.h) / (g.h * t.h));
    if (!(grow > 1)) return g;
    Geometry r = g;
    r.w *= grow;
    r.h *= grow;
    return fit_inside(held(r, w, h), w, h);
}

}  // namespace

Rect crop_box(int w, int h, const CropState& s) {
    const PxSize t = turned_size(w, h, s.g);
    const double hw = s.g.w * t.w / 2, hh = s.g.h * t.h / 2;
    return {s.anchor[0] - hw, s.anchor[1] - hh, s.anchor[0] + hw, s.anchor[1] + hh};
}

CropHit crop_hit(const Rect& b, double x, double y, double reach_px) {
    const struct { double x, y; CropHit hit; } corners[] = {{b.x0, b.y0, CropHit::TopLeft}, {b.x1, b.y0, CropHit::TopRight},
                                                           {b.x0, b.y1, CropHit::BottomLeft}, {b.x1, b.y1, CropHit::BottomRight}};
    CropHit best = CropHit::None;
    double best_d = reach_px;
    for (const auto& c : corners)
        if (const double d = std::hypot(x - c.x, y - c.y); d <= best_d) best = c.hit, best_d = d;
    if (best != CropHit::None) return best;
    // the distance to each edge (a segment)
    const double over_y = std::max({0.0, b.y0 - y, y - b.y1}), over_x = std::max({0.0, b.x0 - x, x - b.x1});
    const struct { double d; CropHit hit; } edges[] = {{std::hypot(x - b.x0, over_y), CropHit::Left},
                                                       {std::hypot(x - b.x1, over_y), CropHit::Right},
                                                       {std::hypot(y - b.y0, over_x), CropHit::Top},
                                                       {std::hypot(y - b.y1, over_x), CropHit::Bottom}};
    for (const auto& e : edges)
        if (e.d <= best_d) best = e.hit, best_d = e.d;
    if (best != CropHit::None) return best;
    return x >= b.x0 && x <= b.x1 && y >= b.y0 && y <= b.y1 ? CropHit::Inside : CropHit::Rotate;
}

Qt::CursorShape crop_cursor(CropHit hit, bool held) {
    switch (hit) {
    case CropHit::TopLeft:
    case CropHit::BottomRight: return Qt::SizeFDiagCursor;
    case CropHit::TopRight:
    case CropHit::BottomLeft: return Qt::SizeBDiagCursor;
    case CropHit::Left:
    case CropHit::Right: return Qt::SizeHorCursor;
    case CropHit::Top:
    case CropHit::Bottom: return Qt::SizeVerCursor;
    case CropHit::Inside: return held ? Qt::ClosedHandCursor : Qt::OpenHandCursor;
    default: return Qt::ArrowCursor;
    }
}

CropState drag_crop(const CropState& start, CropHit hit, Vec2 delta, int w, int h, double ratio) {
    if (hit == CropHit::None || hit == CropHit::Rotate || !std::isfinite(delta[0]) || !std::isfinite(delta[1])) return start;
    CropState s = start;
    s.g = fit_inside(start.g, w, h);   // what is drawn (P15c-R3)
    const PxSize t = turned_size(w, h, s.g);
    if (hit == CropHit::Inside) {   // the picture moves by delta: C - R delta, each axis held where the box meets the frame's edge
        const double c = std::cos(s.g.angle * kRad), n = std::sin(s.g.angle * kRad);
        s.g.cx -= (c * delta[0] + n * delta[1]) / t.w;
        s.g.cy -= (-n * delta[0] + c * delta[1]) / t.h;
        return {clamped_geometry(held(s.g, w, h)), s.anchor};
    }
    const Moves m = moves(hit);
    const Rect b0 = crop_box(w, h, s);
    const double bw0 = b0.x1 - b0.x0, bh0 = b0.y1 - b0.y0;
    const double min_w = std::min<double>(kMinCropPx, t.w), min_h = std::min<double>(kMinCropPx, t.h);
    // the sides the pointer asks for: the moving side follows delta, never closer than the minimum to the side that stays
    const double want_w = m.x ? std::max(bw0 + m.x * delta[0], min_w) : bw0;
    const double want_h = m.y ? std::max(bh0 + m.y * delta[1], min_h) : bh0;
    const auto state = [&](double bw, double bh) { return from_box(s, sized(b0, m, bw, bh), w, h); };
    // fit_inside's tolerance, not inside()'s looser default: a box stopped at the frame lies on it, not up to 1e-9 past it
    const auto ok = [&](double bw, double bh) { return inside(w, h, state(bw, bh).g, 1e-12); };
    double bw = want_w, bh = want_h;
    if (ratio > 0) {   // locked: bw x bh = k * (a, 1), a in the box's own orientation
        const double a = (m.x && m.y ? want_w >= want_h : bw0 >= bh0) ? ratio : 1 / ratio;   // P25a-R5: a corner, the pointer's
        double k = m.x && m.y ? (want_w * a + want_h) / (a * a + 1) : m.x ? want_w / a : want_h;
        k = std::max({k, min_w / a, min_h});
        const double k0 = std::min(bw0 / a, bh0);   // inside the start box, hence inside the picture
        if (k > k0) k = lerp(k0, k, reach([&](double u) { const double q = lerp(k0, k, u); return ok(q * a, q); }));
        bw = k * a, bh = k;
    } else if (!ok(bw, bh)) {   // free: as far along the pointer's way as fits, then each side on its own
        const double u = reach([&](double v) { return ok(lerp(bw0, want_w, v), lerp(bh0, want_h, v)); });
        bw = lerp(bw0, want_w, u), bh = lerp(bh0, want_h, u);
        const double ws = bw, hs = bh;
        bw = lerp(ws, want_w, reach([&](double v) { return ok(lerp(ws, want_w, v), hs); }));
        bh = lerp(hs, want_h, reach([&](double v) { return ok(bw, lerp(hs, want_h, v)); }));
    }
    CropState r = state(bw, bh);
    r.g = clamped_geometry(r.g);
    return r;
}

double rotate_angle(const Rect& b, Vec2 from, Vec2 to, double start) {
    const double cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2;
    if (std::hypot(from[0] - cx, from[1] - cy) < 1e-6 || std::hypot(to[0] - cx, to[1] - cy) < 1e-6) return start;
    const double swept = std::remainder(std::atan2(to[1] - cy, to[0] - cx) - std::atan2(from[1] - cy, from[0] - cx), 2 * std::numbers::pi);
    return std::clamp(start + swept / kRad, -45.0, 45.0);
}

CropState release_crop(const CropState& s, int w, int h) {
    const PxSize t = turned_size(w, h, s.g);
    return {s.g, {s.g.cx * t.w, s.g.cy * t.h}};
}

Geometry with_angle(const Geometry& start, double angle, int w, int h) {
    Geometry g = start;
    g.angle = angle;
    return clamped_geometry(floored(fit_inside(clamped_geometry(g), w, h), w, h));
}

Geometry with_aspect(const Geometry& g, double ratio, int w, int h) {
    if (!(ratio > 0)) return g;
    const PxSize t = turned_size(w, h, g);
    const double a = g.w * t.w >= g.h * t.h ? ratio : 1 / ratio;
    Geometry r = g;
    const double side = 2.0 * (t.w + t.h);   // a box larger than the frame either way, then fitted down about the centre
    r.w = side * a / t.w;
    r.h = side / t.h;
    return clamped_geometry(floored(fit_inside(r, w, h), w, h));
}

Geometry swap_aspect(const Geometry& g, int w, int h) {
    const PxSize t = turned_size(w, h, g);
    Geometry r = g;
    r.w = g.h * t.h / t.w;
    r.h = g.w * t.w / t.h;
    return clamped_geometry(fit_inside(r, w, h));
}

double preset_ratio(AspectPreset p, int w, int h, double as_shot, double custom_w, double custom_h) {
    const auto long_short = [](double a, double b) { return std::max(a, b) / std::min(a, b); };
    const double original = long_short(w, h);
    switch (p) {
    case AspectPreset::AsShot: return as_shot > 0 ? long_short(as_shot, 1) : original;
    case AspectPreset::R1x1: return 1;
    case AspectPreset::R4x5: return 5.0 / 4;
    case AspectPreset::R5x7: return 7.0 / 5;
    case AspectPreset::R2x3: return 3.0 / 2;
    case AspectPreset::R16x9: return 16.0 / 9;
    case AspectPreset::Custom: return custom_w > 0 && custom_h > 0 ? long_short(custom_w, custom_h) : original;
    default: return original;
    }
}

std::vector<Segment> crop_segments(const Rect& b, Guide guide, int turn, int cells, bool dragging, double unit, bool straightening) {
    std::vector<Segment> s = {{b.x0, b.y0, b.x1, b.y0}, {b.x1, b.y0, b.x1, b.y1}, {b.x1, b.y1, b.x0, b.y1}, {b.x0, b.y1, b.x0, b.y0}};
    const double arm = std::min(20 * unit, std::min(b.x1 - b.x0, b.y1 - b.y0) / 6);
    // Handles 3 device px thick (three parallel 1 px lines, the nearest one device px inside the box; the marks buffer draws thin lines only): a box flush
    // with the picture's edge keeps its handles (nothing is drawn outside the picture). 4 corner L-shapes, 4 edge-middle bars.
    const double mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2;
    for (int k = 1; k <= 3; ++k) {
        const double l = b.x0 + k * unit, r = b.x1 - k * unit, t = b.y0 + k * unit, d = b.y1 - k * unit;
        const double l1 = b.x0 + unit, r1 = b.x1 - unit, t1 = b.y0 + unit, d1 = b.y1 - unit;   // the arms start at the outermost line
        for (const auto& [cx, cy, sx, sy] : {std::array{l, t, 1.0, 1.0}, std::array{r, t, -1.0, 1.0}, std::array{l, d, 1.0, -1.0},
                                             std::array{r, d, -1.0, -1.0}}) {
            const double ox = sx > 0 ? l1 : r1, oy = sy > 0 ? t1 : d1;
            s.push_back({ox, cy, ox + sx * arm, cy});
            s.push_back({cx, oy, cx, oy + sy * arm});
        }
        for (const double y : {t, d}) {
            s.push_back({mx, y, mx - arm, y});
            s.push_back({mx, y, mx + arm, y});
        }
        for (const double x : {l, r}) {
            s.push_back({x, my, x, my - arm});
            s.push_back({x, my, x, my + arm});
        }
    }
    if (straightening) {   // P25a-R6: square cells through the middle; (w + h) / 200 keeps a long thin box under kMaxSegments
        const double bw = b.x1 - b.x0, bh = b.y1 - b.y0, cell = std::max({std::min(bw, bh) / 35, 18 * unit, (bw + bh) / 200});
        for (int k = -int(bw / 2 / cell); k <= int(bw / 2 / cell); ++k)
            if (const double x = mx + k * cell; x > b.x0 && x < b.x1) s.push_back({x, b.y0, x, b.y1});
        for (int k = -int(bh / 2 / cell); k <= int(bh / 2 / cell); ++k)
            if (const double y = my + k * cell; y > b.y0 && y < b.y1) s.push_back({b.x0, y, b.x1, y});
        return s;
    }
    const std::vector<Segment> lines = guide_segments(guide == Guide::Off && dragging ? Guide::Thirds : guide, turn, cells, b, unit);
    s.insert(s.end(), lines.begin(), lines.end());
    return s;
}

}  // namespace otaru::app
