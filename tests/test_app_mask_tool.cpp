// The mask tool's gradient handles (plan 24 task 10, P24-R11): hits, the 15 degree step and the gestures' maths in S, under a rotated
// crop and a Transform; the handles' segments.
#include <algorithm>
#include <cmath>
#include <numbers>

#include "app/marks.hpp"
#include "app/mask_tool.hpp"
#include "check.hpp"
#include "engine/geometry.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr int kUw = 6000, kUh = 4000;   // S: 3 : 2

struct Frame {
    RenderSettings s;
    MaskMap m;
};

// a picture cropped, straightened by 7 degrees, turned or not, under a Transform
Frame frame(bool rotated, bool transformed, int turn = 0) {
    Frame f;
    if (rotated) {
        f.s.geometry.angle = 7;
        f.s.geometry.cx = 0.48, f.s.geometry.cy = 0.52, f.s.geometry.w = 0.7, f.s.geometry.h = 0.75;
    }
    f.s.geometry.turn = turn;
    if (transformed) f.s.transform.vertical = 40, f.s.transform.rotate = 2;
    const PxSize o = geometry_size(kUw, kUh, f.s.geometry);
    f.m = mask_map(f.s, kUw, kUh, o.w / 4, o.h / 4);
    return f;
}

MaskPart linear(Vec2 a, Vec2 b) {
    MaskPart p;
    p.kind = PartKind::linear;
    p.a = a, p.b = b;
    return p;
}

MaskPart radial(Vec2 c, double rx, double ry, double angle) {
    MaskPart p;
    p.kind = PartKind::radial;
    p.centre = c, p.rx = rx, p.ry = ry, p.angle = angle;
    return p;
}

bool near2(Vec2 a, Vec2 b, double tol) { return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol; }

void test_round_trip() {   // screen -> S -> screen, a rotated crop and a Transform: 1e-6
    for (const bool rot : {false, true})
        for (const bool tf : {false, true})
            for (const int turn : {0, 1, 3}) {
                const Frame f = frame(rot, tf, turn);
                for (const Vec2 px : {Vec2{10.5, 12.25}, Vec2{f.m.sw * 0.5, f.m.sh * 0.5}, Vec2{f.m.sw * 0.9, f.m.sh * 0.2}}) {
                    const Vec2 s = screen_to_s(f.m, px);
                    CHECK(std::isfinite(s[0]));
                    CHECK(near2(s_to_screen(f.m, s), px, 1e-6));
                }
            }
}

void test_hits() {
    const Frame f = frame(true, true);
    const MaskPart lin = linear({0.3, 0.4}, {0.6, 0.55});
    const Vec2 a = s_to_screen(f.m, lin.a), b = s_to_screen(f.m, lin.b);
    const Vec2 mid = s_to_screen(f.m, {0.45, 0.475});
    CHECK(mask_hit(lin, f.m, {a[0] + 3, a[1] - 3}, 8) == MaskHit::End0);
    CHECK(mask_hit(lin, f.m, {b[0], b[1] + 5}, 8) == MaskHit::End1);
    CHECK(mask_hit(lin, f.m, mid, 8) == MaskHit::Pin);
    CHECK(mask_hit(lin, f.m, {mid[0] + 40, mid[1] + 40}, 8) == MaskHit::None);
    // on the line but not a handle: nothing (an empty spot makes a new gradient)
    const Vec2 q{(a[0] * 3 + mid[0]) / 4, (a[1] * 3 + mid[1]) / 4};
    CHECK(mask_hit(lin, f.m, q, 8) == MaskHit::None);
    CHECK(mask_hit(MaskPart{}, f.m, a, 8) == MaskHit::None);   // a brush part has no handles

    const MaskPart rad = radial({0.5, 0.5}, 0.2, 0.1, 20);
    const Vec2 c = s_to_screen(f.m, rad.centre);
    CHECK(mask_hit(rad, f.m, c, 8) == MaskHit::Pin);
    const std::vector<Segment> seg = mask_part_segments(rad, f.m, 1);
    CHECK(seg.size() == kMaxPartSegments);   // the outline, five rings, the centre's dot
    // each radius handle is where the ellipse's frame puts it
    for (int k = 0; k < 4; ++k) {
        const double u = k == 0 ? rad.rx : k == 2 ? -rad.rx : 0, v = k == 1 ? rad.ry : k == 3 ? -rad.ry : 0;
        const double c20 = std::cos(20 * std::numbers::pi / 180), s20 = std::sin(20 * std::numbers::pi / 180);
        const double qx = 0.5 * 1.0 + u * c20 - v * s20, qy = 0.5 / 1.5 + u * s20 + v * c20;   // metric: aspect 3 : 2
        const Vec2 h = s_to_screen(f.m, {qx, qy * 1.5});
        CHECK(mask_hit(rad, f.m, h, 8) == MaskHit(int(MaskHit::Radius0) + k));
    }
    // outside the outline near it: turning; far outside or inside: none.
    // a point on the outline 45 degrees round, pushed out by 14 px
    const double t = std::numbers::pi / 4;
    const double ux = rad.rx * std::cos(t), uy = rad.ry * std::sin(t);
    const double c20 = std::cos(20 * std::numbers::pi / 180), s20 = std::sin(20 * std::numbers::pi / 180);
    const Vec2 edge = s_to_screen(f.m, {0.5 + (ux * c20 - uy * s20), (0.5 / 1.5 + (ux * s20 + uy * c20)) * 1.5});
    const Vec2 dir{edge[0] - c[0], edge[1] - c[1]};
    const double len = std::hypot(dir[0], dir[1]);
    const Vec2 ring{edge[0] + dir[0] / len * 14, edge[1] + dir[1] / len * 14}, distant{edge[0] + dir[0] / len * 60, edge[1] + dir[1] / len * 60};   // (`far` is a Windows macro)
    CHECK(mask_hit(rad, f.m, ring, 8) == MaskHit::Rotate);
    CHECK(mask_hit(rad, f.m, distant, 8) == MaskHit::None);
    CHECK(mask_hit(rad, f.m, {c[0] + 4, c[1] + 20}, 8) == MaskHit::None);   // inside
}

void test_new() {
    const Frame f = frame(false, false);
    // linear: the press is the full end, the let-go the none end; S of the screen points
    const auto lin = new_linear(f.m, {100, 100}, {300, 200}, false);
    CHECK(lin.has_value());
    CHECK(near2(lin->a, screen_to_s(f.m, {100, 100}), 1e-12) && near2(lin->b, screen_to_s(f.m, {300, 200}), 1e-12));
    CHECK(!new_linear(f.m, {100, 100}, {101, 101}, false).has_value());   // shorter than 1 % of the long side
    // a drag past the picture is held inside S
    const auto out = new_linear(f.m, {100, 100}, {double(f.m.sw + 500), double(f.m.sh + 500)}, false);
    CHECK(out && out->b[0] <= 1 && out->b[1] <= 1);
    // Shift: the axis at 15 degree steps on the screen (no rotation: in S's metric too)
    for (const double deg : {3.0, 12.0, 29.0, 51.0, 100.0, 170.0}) {
        const double a = deg * std::numbers::pi / 180;
        const auto p = new_linear(f.m, {400, 300}, {400 + 200 * std::cos(a), 300 + 200 * std::sin(a)}, true);
        CHECK(p.has_value());
        const Vec2 qa{p->a[0], p->a[1] * kUh / kUw}, qb{p->b[0], p->b[1] * kUh / kUw};   // metric (3 : 2 -> y x 2/3)
        const double got = std::atan2(qb[1] - qa[1], qb[0] - qa[0]) / (15 * std::numbers::pi / 180);
        CHECK_NEAR(got, std::round(got), 1e-6);
        CHECK_NEAR(got * 15, std::round(deg / 15) * 15 > 180 ? 180 : std::round(deg / 15) * 15, 1e-6);   // the angle is a screen one: the same here
    }
    // radial: the centre at the press, the semi-axes the drag's metric x and y; Shift a circle
    const auto rad = new_radial(f.m, {400, 300}, {400 + 120, 300 - 60}, false);
    CHECK(rad.has_value() && rad->angle == 0);
    CHECK(near2(rad->centre, screen_to_s(f.m, {400, 300}), 1e-12));
    const Vec2 sx = screen_to_s(f.m, {520, 300}), cx = rad->centre;
    CHECK_NEAR(rad->rx, std::abs(sx[0] - cx[0]), 1e-12);
    CHECK_NEAR(rad->ry, std::abs(screen_to_s(f.m, {400, 240})[1] - cx[1]) * kUh / kUw, 1e-12);
    const auto circle = new_radial(f.m, {400, 300}, {400 + 120, 300 - 60}, true);
    CHECK(circle && circle->rx == circle->ry);
    CHECK(!new_radial(f.m, {400, 300}, {401, 300}, false).has_value());
}

void test_drag() {
    for (const bool tf : {false, true}) {
        const Frame f = frame(true, tf);
        // the pin: the middle goes where the cursor is moved to, by the same S delta
        const MaskPart lin = linear({0.3, 0.4}, {0.6, 0.55});
        const Vec2 mid_px = s_to_screen(f.m, {0.45, 0.475});
        const Vec2 to{mid_px[0] + 30, mid_px[1] + 12};
        const MaskPart moved = drag_part(lin, MaskHit::Pin, f.m, mid_px, to, false);
        const Vec2 d = {screen_to_s(f.m, to)[0] - screen_to_s(f.m, mid_px)[0], screen_to_s(f.m, to)[1] - screen_to_s(f.m, mid_px)[1]};
        CHECK(near2(moved.a, {0.3 + d[0], 0.4 + d[1]}, 1e-9) && near2(moved.b, {0.6 + d[0], 0.55 + d[1]}, 1e-9));
        CHECK(near2(s_to_screen(f.m, {(moved.a[0] + moved.b[0]) / 2, (moved.a[1] + moved.b[1]) / 2}), to, 1e-6));
        // an end: the end follows the cursor, the other stays
        const MaskPart end = drag_part(lin, MaskHit::End1, f.m, s_to_screen(f.m, lin.b), to, false);
        CHECK(end.a == lin.a && near2(s_to_screen(f.m, end.b), to, 1e-6));
        // Shift: the screen angle from the fixed end is a multiple of 15
        const MaskPart snap = drag_part(lin, MaskHit::End1, f.m, s_to_screen(f.m, lin.b), to, true);
        const Vec2 fa = s_to_screen(f.m, snap.a), fb = s_to_screen(f.m, snap.b);
        const double steps = std::atan2(fb[1] - fa[1], fb[0] - fa[0]) / (15 * std::numbers::pi / 180);
        CHECK_NEAR(steps, std::round(steps), 1e-6);
        // the pin held inside the picture
        const MaskPart wall = drag_part(lin, MaskHit::Pin, f.m, mid_px, {mid_px[0] + 1e5, mid_px[1]}, false);
        CHECK(wall.a[0] <= 1 + 1e-12 && wall.b[0] <= 1 + 1e-12);

        // radial: the centre, a radius (in the ellipse's own frame), turning
        const MaskPart rad = radial({0.5, 0.5}, 0.2, 0.1, 20);
        const Vec2 c = s_to_screen(f.m, rad.centre);
        const MaskPart rm = drag_part(rad, MaskHit::Pin, f.m, c, {c[0] + 15, c[1] - 9}, false);
        CHECK(rm.rx == rad.rx && rm.ry == rad.ry && rm.angle == rad.angle);
        CHECK(near2(s_to_screen(f.m, rm.centre), {c[0] + 15, c[1] - 9}, 1e-6));
        const double c20 = std::cos(20 * std::numbers::pi / 180), s20 = std::sin(20 * std::numbers::pi / 180);
        const auto at = [&](double u, double v) { return s_to_screen(f.m, {0.5 + (u * c20 - v * s20), (0.5 / 1.5 + (u * s20 + v * c20)) * 1.5}); };
        const MaskPart r0 = drag_part(rad, MaskHit::Radius0, f.m, at(0.2, 0), at(0.3, 0), false);   // +x out to 0.3
        CHECK_NEAR(r0.rx, 0.3, 1e-9);
        CHECK(r0.ry == rad.ry);
        const MaskPart r3 = drag_part(rad, MaskHit::Radius3, f.m, at(0, -0.1), at(0, -0.05), false);   // -y in to 0.05
        CHECK_NEAR(r3.ry, 0.05, 1e-9);
        CHECK(r3.rx == rad.rx);
        const MaskPart tiny = drag_part(rad, MaskHit::Radius2, f.m, at(-0.2, 0), at(0, 0), false);
        CHECK(tiny.rx == kMinRadius);
        // turning: the angle moves by the metric angle the cursor swept about the centre
        const MaskPart rot = drag_part(rad, MaskHit::Rotate, f.m, at(0.25, 0), at(0.25 * std::cos(0.3) - 0.0, 0.25 * std::sin(0.3)), false);
        CHECK_NEAR(rot.angle, 20 + 0.3 * 180 / std::numbers::pi, 1e-6);
        CHECK(rot.centre == rad.centre && rot.rx == rad.rx && rot.ry == rad.ry);
    }
}

void test_segments() {
    for (const bool tf : {false, true}) {
        const Frame f = frame(true, tf);
        const MaskPart lin = linear({0.3, 0.4}, {0.6, 0.55});
        const std::vector<Segment> seg = mask_part_segments(lin, f.m, 1);
        // two solid lines, the dashed middle one (a few dashes), three rings and the pin's dot
        CHECK(seg.size() > 2 + 1 + 3 * kRingSides + kDotSides && seg.size() <= 2 + kMaxDashes + 3 * kRingSides + kDotSides);
        for (const Segment& s : seg)
            for (const double v : {s.x0, s.x1}) CHECK(v >= -1e-6 && v <= f.m.sw + 1e-6);
        // the 100 % line passes through the a handle: distance of s_to_screen(a) to the first line is 0
        const Vec2 a = s_to_screen(f.m, lin.a);
        const Segment& l = seg[0];
        const double dx = l.x1 - l.x0, dy = l.y1 - l.y0;
        CHECK_NEAR(std::abs((a[0] - l.x0) * dy - (a[1] - l.y0) * dx) / std::hypot(dx, dy), 0, 1e-6);
        CHECK(mask_part_segments(MaskPart{}, f.m, 1).empty());
        // the worst case (a radial part, every ring and the dot on the picture; a very zoomed-in unit for the dashes) stays within the canvas budget
        const size_t rad = mask_part_segments(radial({0.5, 0.5}, 0.2, 0.1, 0), f.m, 1).size();
        CHECK(rad <= kMaxPartSegments);
        if (!tf) CHECK(rad == kMaxPartSegments);
        CHECK(mask_part_segments(lin, f.m, 0.001).size() <= 2 + kMaxDashes + 3 * kRingSides + kDotSides);
        CHECK(kMaxPartSegments + 96 <= otaru::display::kMaxSegments);   // plus task 11's brush cursor (at most 96)
    }
    // the middle line is dashed: the segments are line a, the dashes, line b, then the rings; the dashes are collinear with gaps between them
    {
        const Frame f = frame(false, false);
        const std::vector<Segment> seg = mask_part_segments(linear({0.3, 0.4}, {0.6, 0.55}), f.m, 1);
        const size_t dashes = seg.size() - 2 - 3 * kRingSides - kDotSides;
        CHECK(dashes >= 2);
        const Segment& d0 = seg[1];
        for (size_t i = 1; i <= dashes; ++i) {
            const Segment& d = seg[i];
            for (const Vec2 p : {Vec2{d.x0, d.y0}, Vec2{d.x1, d.y1}})
                CHECK_NEAR(((p[0] - d0.x0) * (d0.y1 - d0.y0) - (p[1] - d0.y0) * (d0.x1 - d0.x0)) / std::hypot(d0.x1 - d0.x0, d0.y1 - d0.y0), 0, 1e-6);
            if (i > 1) CHECK(std::hypot(d.x0 - seg[i - 1].x1, d.y0 - seg[i - 1].y1) > 1);   // a gap
        }
    }
    // an axis-aligned radial drag is a circle of the other axis, not a hairline (F5)
    {
        const Frame f = frame(false, false);
        const auto flat = new_radial(f.m, {400, 300}, {400 + 120, 300}, false);
        CHECK(flat && flat->rx == flat->ry);
        const auto tall = new_radial(f.m, {400, 300}, {400, 300 + 120}, false);
        CHECK(tall && tall->rx == tall->ry);
    }
}

// plan 24 task 11: the stroke grows by points 0.1 r apart (quantised, the stroke before untouched); the cursor; the brush settings' steps
void test_brush() {
    const Frame f = frame(true, true);
    Stroke s;
    s.r = 0.02;
    s.pts = {pack_point({0.5, 0.5})};
    const double aspect = double(kUw) / kUh;
    CHECK(!stroke_grown(s, {0.5 + 0.0019, 0.5}, aspect));   // under 0.1 r (S x is metric x on a wide S): dropped
    const auto g = stroke_grown(s, {0.5 + 0.0021, 0.5}, aspect);
    CHECK(g && g->pts.size() == 2 && g->pts[0] == s.pts[0] && g->pts[1] == pack_point({0.5021, 0.5}) && s.pts.size() == 1);
    CHECK(g && g->r == s.r && g->feather == s.feather && g->erase == s.erase);
    CHECK(!stroke_grown(s, {std::nan(""), 0.5}, aspect));
    CHECK(!stroke_grown(s, {0.5, 0.5 + 0.0019 * 1.5}, aspect));   // metric y = S y x 2/3: 0.00285 in S is 0.0019 metric
    CHECK(stroke_grown(s, {0.5, 0.5 + 0.0021 * 1.5}, aspect).has_value());
    // the cursor: a solid circle, a dashed one (half its segments) and a "+"; with any part's handles within the canvas budget
    static_assert(kMaxCursorSegments == 74 && kMaxPartSegments + kMaxCursorSegments <= otaru::display::kMaxSegments);
    const Vec2 mid{f.m.sw * 0.5, f.m.sh * 0.5};
    CHECK(brush_cursor_segments(f.m, mid, 0.05, 50, 1).size() == kMaxCursorSegments);
    CHECK(brush_cursor_segments(f.m, mid, 0.05, 0, 1).size() == kCursorSides + 2);     // the core is the whole disc: no dashed ring
    CHECK(brush_cursor_segments(f.m, mid, 0.05, 100, 1).size() == kCursorSides + 2);   // no core
    {   // not under a Transform: the outer circle's points are r away (metric) from the centre, the dashed ones r / 2; the "+" 5 unit long each way
        const Frame p = frame(false, false);
        const Vec2 at{p.m.sw * 0.4, p.m.sh * 0.6};
        const Vec2 c = screen_to_s(p.m, at);
        const std::vector<Segment> plain = brush_cursor_segments(p.m, at, 0.05, 50, 2);
        CHECK(plain.size() == kMaxCursorSegments);
        for (size_t i = 0; i + 2 < plain.size(); ++i) {
            const Vec2 sp = screen_to_s(p.m, {plain[i].x0, plain[i].y0});
            CHECK_NEAR(std::hypot((sp[0] - c[0]) * 1.0, (sp[1] - c[1]) / aspect), i < kCursorSides ? 0.05 : 0.025, 1e-6);
        }
        const Segment h = plain[plain.size() - 2], v = plain.back();
        CHECK(h.x0 == at[0] - 10 && h.x1 == at[0] + 10 && h.y0 == at[1] && v.y0 == at[1] - 10 && v.y1 == at[1] + 10 && v.x0 == at[0]);
    }
    // the settings: clamped, stepped
    CHECK(BrushSet{}.size == 0.05 && BrushSet{}.feather == 50 && BrushSet{}.flow == 100 && BrushSet{}.density == 100);
    CHECK((BrushSet{9, -3, 140, std::nan("")}.clamped() == BrushSet{kBrushSizeMax, 0, 100, 100}));
    CHECK(BrushSet{0.0001, 50, 100, 100}.clamped().size == kBrushSizeMin);
    CHECK_NEAR(BrushSet{}.stepped(1, 0).size, 0.05 * kBrushSizeStep, 1e-12);
    CHECK_NEAR(BrushSet{}.stepped(-2, 0).size, 0.05 / kBrushSizeStep / kBrushSizeStep, 1e-12);
    CHECK(BrushSet{}.stepped(0, 1).feather == 60 && BrushSet{}.stepped(0, -9).feather == 0 && BrushSet{}.stepped(100, 0).size == kBrushSizeMax);
    BrushSets sets;
    CHECK(sets.use == BrushUse::A);
    sets.swap_ab();
    CHECK(sets.use == BrushUse::B);
    sets.swap_ab();
    CHECK(sets.use == BrushUse::A);
    sets.use = BrushUse::Erase;
    sets.swap_ab();
    CHECK(sets.use == BrushUse::A);
}

}  // namespace

int main() {
    test_round_trip();
    test_hits();
    test_new();
    test_drag();
    test_segments();
    test_brush();
    return check_result();
}
