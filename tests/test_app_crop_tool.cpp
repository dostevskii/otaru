// The crop tool's gestures (plan 15c task 4, P15c-R5, R6): pure maths in frame px.
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>
#include <vector>

#include "app/crop_tool.hpp"
#include "app/marks.hpp"
#include "check.hpp"

using otaru::Geometry, otaru::Vec2, otaru::PxSize, otaru::turned_size, otaru::inside, otaru::check_geometry, otaru::fit_inside,
    otaru::rotate_right;
using namespace otaru::app;

namespace {

constexpr int W = 3000, H = 2000;
constexpr double kRad = std::numbers::pi / 180;

CropState state(const Geometry& g, int w = W, int h = H) {
    const PxSize t = turned_size(w, h, g);
    return {g, {g.cx * t.w, g.cy * t.h}};
}

Geometry box_geometry(double cx, double cy, double bw, double bh, double angle = 0) {
    Geometry g;
    g.cx = cx, g.cy = cy, g.w = bw, g.h = bh, g.angle = angle;
    return g;
}

// The picture's point under frame point f: C + R (f - A) (otaru::display::CanvasTurn).
Vec2 image_point(const CropState& s, Vec2 f, int w = W, int h = H) {
    const PxSize t = turned_size(w, h, s.g);
    const double c = std::cos(s.g.angle * kRad), n = std::sin(s.g.angle * kRad);
    const double dx = f[0] - s.anchor[0], dy = f[1] - s.anchor[1];
    return {s.g.cx * t.w + c * dx + n * dy, s.g.cy * t.h - n * dx + c * dy};
}

bool in_range(const Geometry& g) {
    try {
        check_geometry(g);
        return true;
    } catch (...) {
        return false;
    }
}

void test_hits() {
    const Rect b{100, 100, 500, 400};
    CHECK(crop_hit(b, 105, 104, 8) == CropHit::TopLeft);
    CHECK(crop_hit(b, 100, 107, 8) == CropHit::TopLeft);   // on the left edge, but within the corner's reach: the corner first
    CHECK(crop_hit(b, 497, 102, 8) == CropHit::TopRight);
    CHECK(crop_hit(b, 103, 396, 8) == CropHit::BottomLeft);
    CHECK(crop_hit(b, 506, 404, 8) == CropHit::BottomRight);   // outside, within reach
    CHECK(crop_hit(b, 95, 250, 8) == CropHit::Left);
    CHECK(crop_hit(b, 505, 250, 8) == CropHit::Right);
    CHECK(crop_hit(b, 300, 93, 8) == CropHit::Top);
    CHECK(crop_hit(b, 300, 407, 8) == CropHit::Bottom);
    CHECK(crop_hit(b, 300, 250, 8) == CropHit::Inside);
    CHECK(crop_hit(b, 109, 250, 8) == CropHit::Inside);   // past the edge's reach
    CHECK(crop_hit(b, 50, 50, 8) == CropHit::Rotate);   // plan 25a (P25a-R7): outside the box beyond reach turns the picture
    CHECK(crop_hit(b, 520, 250, 8) == CropHit::Rotate);
    CHECK(crop_hit(b, 300, 393, 8) == CropHit::Bottom);   // inside, within reach of the edge
    CHECK(crop_hit({100, 100, 110, 110}, 101, 101, 8) == CropHit::TopLeft);   // a box under 2 reaches: the nearest corner
    CHECK(crop_hit({100, 100, 110, 110}, 109, 110, 8) == CropHit::BottomRight);
    // P15c-R5's cursors
    CHECK(crop_cursor(CropHit::TopLeft, false) == Qt::SizeFDiagCursor);
    CHECK(crop_cursor(CropHit::BottomRight, true) == Qt::SizeFDiagCursor);
    CHECK(crop_cursor(CropHit::TopRight, false) == Qt::SizeBDiagCursor);
    CHECK(crop_cursor(CropHit::BottomLeft, false) == Qt::SizeBDiagCursor);
    CHECK(crop_cursor(CropHit::Left, false) == Qt::SizeHorCursor);
    CHECK(crop_cursor(CropHit::Right, false) == Qt::SizeHorCursor);
    CHECK(crop_cursor(CropHit::Top, false) == Qt::SizeVerCursor);
    CHECK(crop_cursor(CropHit::Bottom, false) == Qt::SizeVerCursor);
    CHECK(crop_cursor(CropHit::Inside, false) == Qt::OpenHandCursor);
    CHECK(crop_cursor(CropHit::Inside, true) == Qt::ClosedHandCursor);
    CHECK(crop_cursor(CropHit::None, false) == Qt::ArrowCursor);
    CHECK(crop_cursor(CropHit::Rotate, false) == Qt::ArrowCursor);   // the window shows its own curved arrow
    std::cout << "crop_tool_hits: done\n";
}

void test_drag_limits() {
    const CropState s = state(box_geometry(0.5, 0.5, 0.5, 0.5));   // box 750, 500 .. 2250, 1500
    const Rect b0 = crop_box(W, H, s);
    CHECK_NEAR(b0.x0, 750, 1e-9);
    CHECK_NEAR(b0.y1, 1500, 1e-9);
    {   // the bottom-right corner: the top-left stays
        const Rect b = crop_box(W, H, drag_crop(s, CropHit::BottomRight, {-200, -100}, W, H, 0));
        CHECK_NEAR(b.x0, 750, 1e-9);
        CHECK_NEAR(b.y0, 500, 1e-9);
        CHECK_NEAR(b.x1, 2050, 1e-9);
        CHECK_NEAR(b.y1, 1400, 1e-9);
    }
    {   // locked 4:5 (long : short 1.25) on a landscape box: 5 : 4; on a portrait one: 4 : 5
        const Rect b = crop_box(W, H, drag_crop(s, CropHit::BottomRight, {100, 300}, W, H, 1.25));
        CHECK_NEAR((b.x1 - b.x0) / (b.y1 - b.y0), 1.25, 1e-9);
        CHECK_NEAR(b.x0, 750, 1e-9);
        CHECK_NEAR(b.y0, 500, 1e-9);
        const CropState p = state(box_geometry(0.5, 0.5, 0.3, 0.5));   // 900 x 1000
        const Rect q = crop_box(W, H, drag_crop(p, CropHit::TopLeft, {-40, -10}, W, H, 1.25));
        CHECK_NEAR((q.x1 - q.x0) / (q.y1 - q.y0), 0.8, 1e-9);
        CHECK_NEAR(q.x1, 1950, 1e-9);
        CHECK_NEAR(q.y1, 1500, 1e-9);
        // a locked edge: the opposite edge's middle stays, both sides grow
        const Rect e = crop_box(W, H, drag_crop(s, CropHit::Right, {300, 0}, W, H, 1.5));
        CHECK_NEAR(e.x0, 750, 1e-9);
        CHECK_NEAR((e.y0 + e.y1) / 2, 1000, 1e-9);
        CHECK_NEAR(e.x1 - e.x0, 1800, 1e-6);
        CHECK_NEAR(e.y1 - e.y0, 1200, 1e-6);
    }
    {   // plan 25a (P25a-R5): a locked corner takes its orientation from the pointer; an edge keeps the start's
        const Rect p = crop_box(W, H, drag_crop(s, CropHit::BottomRight, {-300, 400}, W, H, 1.5));   // wants 1200 x 1400: portrait
        CHECK_NEAR((p.x1 - p.x0) / (p.y1 - p.y0), 2.0 / 3, 1e-9);
        CHECK_NEAR(p.x0, 750, 1e-9);
        CHECK_NEAR(p.y0, 500, 1e-9);
        const Rect l = crop_box(W, H, drag_crop(s, CropHit::BottomRight, {400, -100}, W, H, 1.5));   // wants 1900 x 900: landscape
        CHECK_NEAR((l.x1 - l.x0) / (l.y1 - l.y0), 1.5, 1e-9);
        const Rect e = crop_box(W, H, drag_crop(s, CropHit::Bottom, {0, 900}, W, H, 1.5));   // an edge: stays landscape
        CHECK_NEAR((e.x1 - e.x0) / (e.y1 - e.y0), 1.5, 1e-9);
        // a flip near the picture's edge stays inside it (Review Focus 5)
        const CropState edge = state(box_geometry(0.8, 0.75, 0.4, 0.5));   // 1200 x 1000 at the bottom-right corner
        const CropState f = drag_crop(edge, CropHit::TopLeft, {600, -900}, W, H, 1.5);   // wants 600 x 1900: portrait
        const Rect fb = crop_box(W, H, f);
        CHECK(inside(W, H, f.g));
        CHECK(fb.y1 - fb.y0 > fb.x1 - fb.x0);
        CHECK_NEAR((fb.x1 - fb.x0) / (fb.y1 - fb.y0), 2.0 / 3, 1e-9);
    }
    {   // out of the frame: stops where inside() holds (both sides reach the frame); never under 64 px
        const CropState d = drag_crop(s, CropHit::BottomRight, {5000, 5000}, W, H, 0);
        const Rect b = crop_box(W, H, d);
        CHECK(inside(W, H, d.g));
        CHECK_NEAR(b.x1, 3000, 1e-6);
        CHECK_NEAR(b.y1, 2000, 1e-6);
        const Rect m = crop_box(W, H, drag_crop(s, CropHit::BottomRight, {-5000, -5000}, W, H, 0));
        CHECK_NEAR(m.x1 - m.x0, kMinCropPx, 1e-9);
        CHECK_NEAR(m.y1 - m.y0, kMinCropPx, 1e-9);
        CHECK_NEAR(m.x0, 750, 1e-9);
        const Rect l = crop_box(W, H, drag_crop(s, CropHit::Left, {5000, 0}, W, H, 1.25));
        CHECK(l.x1 - l.x0 >= kMinCropPx - 1e-9 && l.y1 - l.y0 >= kMinCropPx - 1e-9);
        const CropState big = drag_crop(s, CropHit::TopLeft, {-5000, -2000}, W, H, 1.25);
        CHECK(inside(W, H, big.g));
    }
    {   // inside: C moves, A stays; it stops at the frame's edge
        const CropState d = drag_crop(s, CropHit::Inside, {100, 50}, W, H, 0);
        CHECK_NEAR(d.anchor[0], s.anchor[0], 0);
        CHECK_NEAR(d.anchor[1], s.anchor[1], 0);
        CHECK_NEAR(d.g.cx, 1400.0 / 3000, 1e-12);
        CHECK_NEAR(d.g.cy, 950.0 / 2000, 1e-12);
        CHECK_NEAR(d.g.w, s.g.w, 0);
        const CropState e = drag_crop(s, CropHit::Inside, {5000, -100}, W, H, 0);
        CHECK_NEAR(e.g.cx, 0.25, 1e-12);   // the box's left edge at the picture's left edge
        CHECK_NEAR(e.g.cy, 1100.0 / 2000, 1e-12);
        CHECK(inside(W, H, e.g));
        const CropState r = release_crop(e, W, H);   // A = C
        CHECK_NEAR(r.anchor[0], 750, 1e-9);
        CHECK_NEAR(r.anchor[1], 1100, 1e-9);
        CHECK(drag_crop(s, CropHit::None, {10, 10}, W, H, 0).g == s.g);
        CHECK(drag_crop(s, CropHit::Rotate, {10, 10}, W, H, 1.5).g == s.g);
        // a non-finite delta is ignored (it must not make the box jump to the whole frame)
        const double nan = std::nan(""), inf = HUGE_VAL;
        for (const CropHit hit : {CropHit::BottomRight, CropHit::Left, CropHit::Inside})
            for (const Vec2 d : {Vec2{nan, 10}, Vec2{10, nan}, Vec2{inf, 0}, Vec2{0, -inf}}) {
                const CropState r = drag_crop(s, hit, d, W, H, 0);
                CHECK(r.g == s.g && r.anchor == s.anchor);
            }
    }
    {   // an odd turn: frame px are the turned frame's (2000 x 3000)
        Geometry g;
        g.turn = 1;
        const Rect b = crop_box(W, H, drag_crop(state(g), CropHit::BottomRight, {-100, -100}, W, H, 0));
        CHECK_NEAR(b.x1, 1900, 1e-9);
        CHECK_NEAR(b.y1, 2900, 1e-9);
    }
    // angle 20: every result lies inside and in range; a box drag leaves the picture where it is; release_crop: A = C
    const CropState a = state(with_angle(box_geometry(0.45, 0.55, 0.6, 0.6), 20, W, H));
    int checked = 0, failed = 0;
    const CropHit hits[] = {CropHit::Inside, CropHit::Left, CropHit::Right, CropHit::Top, CropHit::Bottom,
                            CropHit::TopLeft, CropHit::TopRight, CropHit::BottomLeft, CropHit::BottomRight};
    const Vec2 deltas[] = {{5000, 5000}, {-5000, -5000}, {300, -200}, {-150, 400}, {5000, -30}, {12, 7}, {-3000, 2500}};
    for (const CropHit hit : hits)
        for (const Vec2 d : deltas)
            for (const double ratio : {0.0, 1.0, 1.25, 16.0 / 9})
                for (const int turn : {0, 1}) {
                    CropState from = a;
                    if (turn) from = state(with_angle(rotate_right(box_geometry(0.45, 0.55, 0.6, 0.6)), 20, W, H));
                    const CropState r = drag_crop(from, hit, d, W, H, ratio);
                    const Rect b = crop_box(W, H, r);
                    bool ok = inside(W, H, r.g) && in_range(r.g) && b.x1 - b.x0 >= kMinCropPx - 1e-6 &&
                              b.y1 - b.y0 >= kMinCropPx - 1e-6;
                    if (hit != CropHit::Inside) {   // the picture stays put
                        const Vec2 p0 = image_point(from, {1200, 1100}), p1 = image_point(r, {1200, 1100});
                        ok = ok && std::abs(p0[0] - p1[0]) < 1e-6 && std::abs(p0[1] - p1[1]) < 1e-6;
                        if (ratio > 0) {
                            const double bw = b.x1 - b.x0, bh = b.y1 - b.y0;
                            ok = ok && std::abs(std::max(bw, bh) / std::min(bw, bh) - ratio) < 1e-9;
                        }
                    } else {
                        ok = ok && r.anchor == from.anchor;
                    }
                    const CropState rel = release_crop(r, W, H);
                    const PxSize t = turned_size(W, H, r.g);
                    ok = ok && std::abs(rel.anchor[0] - r.g.cx * t.w) < 1e-9 && std::abs(rel.anchor[1] - r.g.cy * t.h) < 1e-9 &&
                         rel.g == r.g;
                    ++checked;
                    failed += !ok;
                }
    std::cout << "crop_drag_limits: angle 20, " << checked << " drags, " << failed << " failed\n";
    CHECK_EQ(failed, 0);
}

void test_angle_aspect() {
    {   // an uncropped 3:2 at 10 degrees: Task 1's largest box inside; back at 0: the start box
        const Geometry g = with_angle(Geometry{}, 10, W, H);
        const Geometry want = fit_inside(box_geometry(0.5, 0.5, 1, 1, 10), W, H);
        CHECK_NEAR(g.angle, 10, 0);
        CHECK_NEAR(g.w, want.w, 1e-12);
        CHECK_NEAR(g.h, want.h, 1e-12);
        CHECK(g.w < 1 && inside(W, H, g));
        const Geometry back = with_angle(Geometry{}, 0, W, H);
        CHECK(back.identity());
        const Geometry start = box_geometry(0.4, 0.6, 0.3, 0.2);
        const Geometry turned = with_angle(start, -30, W, H);
        CHECK(inside(W, H, turned));
        CHECK(with_angle(start, 0, W, H) == start);
    }
    {   // 1:1: the largest square about the centre
        const Geometry g = with_aspect(Geometry{}, 1.0, W, H);
        CHECK_NEAR(g.w * W, 2000, 1e-9);
        CHECK_NEAR(g.h * H, 2000, 1e-9);
        CHECK_NEAR(g.cx, 0.5, 0);
        const Geometry off = with_aspect(box_geometry(0.3, 0.5, 0.2, 0.2), 1.0, W, H);   // about x 900: 1800 wide
        CHECK_NEAR(off.w * W, 1800, 1e-9);
        CHECK_NEAR(off.h * H, 1800, 1e-9);
        // a portrait box stays portrait: 16:9 as 9:16
        const Geometry p = with_aspect(box_geometry(0.5, 0.5, 0.2, 0.6), 16.0 / 9, W, H);
        CHECK_NEAR(p.h * H / (p.w * W), 16.0 / 9, 1e-9);
        CHECK_NEAR(p.h * H, 2000, 1e-9);
        CHECK(with_aspect(Geometry{}, 0, W, H) == Geometry{});
        CHECK(inside(W, H, with_aspect(box_geometry(0.5, 0.5, 0.5, 0.5, 25), 1.25, W, H)));
    }
    {   // the 64 px floor (fix round 1): a small box near a corner turned 45 degrees, a square about a centre 30 px from an edge
        const auto floor_ok = [](const Geometry& g, int w, int h) {
            const PxSize t = turned_size(w, h, g);
            return g.w * t.w >= kMinCropPx - 1e-6 && g.h * t.h >= kMinCropPx - 1e-6 && inside(w, h, g) && in_range(g);
        };
        const Geometry corner = box_geometry(0.03, 0.04, 0.03, 0.04);   // 90 x 80 px at (90, 80)
        for (const double angle : {45.0, -45.0, 30.0}) CHECK(floor_ok(with_angle(corner, angle, W, H), W, H));
        const Geometry sq = with_aspect(box_geometry(0.01, 0.5, 0.005, 0.1), 1.0, W, H);   // about x 30: 60 px before the floor
        CHECK(floor_ok(sq, W, H));
        CHECK_NEAR(sq.w * W, sq.h * H, 1e-9);   // the ratio kept
        CHECK(floor_ok(with_aspect(box_geometry(0.02, 0.97, 0.01, 0.01, 45), 16.0 / 9, H, W), H, W));   // 16:9, portrait, 45 deg
        const Geometry big = box_geometry(0.4, 0.6, 0.3, 0.2);   // a box well above the floor is untouched
        CHECK(with_angle(big, 0, W, H) == big);
    }
    {   // swap twice: the ratio comes back (the size may have shrunk to fit)
        const Geometry once = swap_aspect(Geometry{}, W, H);
        CHECK_NEAR(once.h * H / (once.w * W), 1.5, 1e-9);
        CHECK(inside(W, H, once));
        const Geometry twice = swap_aspect(once, W, H);
        CHECK_NEAR(twice.w * W / (twice.h * H), 1.5, 1e-9);
        CHECK(in_range(twice));
    }
    CHECK_NEAR(preset_ratio(AspectPreset::Original, W, H, 0, 1, 1), 1.5, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::Original, H, W, 0, 1, 1), 1.5, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::AsShot, W, H, 0, 1, 1), 1.5, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::AsShot, W, H, 4.0 / 3, 1, 1), 4.0 / 3, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::R1x1, W, H, 0, 1, 1), 1, 0);
    CHECK_NEAR(preset_ratio(AspectPreset::R4x5, W, H, 0, 1, 1), 1.25, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::R5x7, W, H, 0, 1, 1), 1.4, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::R2x3, W, H, 0, 1, 1), 1.5, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::R16x9, W, H, 0, 1, 1), 16.0 / 9, 1e-12);
    CHECK_NEAR(preset_ratio(AspectPreset::Custom, W, H, 0, 3, 1), 3, 0);
    CHECK_NEAR(preset_ratio(AspectPreset::Custom, W, H, 0, 1, 3), 3, 0);
    CHECK_NEAR(preset_ratio(AspectPreset::Custom, W, H, 0, 0, 3), 1.5, 1e-12);
    std::cout << "crop_angle_aspect: done\n";
}

void test_segments() {
    const Rect b{100, 100, 500, 400};
    const auto off = crop_segments(b, Guide::Off, 0, 4, false);
    const auto drag = crop_segments(b, Guide::Off, 0, 4, true);
    CHECK_EQ(off.size(), size_t(52));   // 4 edges + 8 handles x 3 lines x 2 arms
    CHECK_EQ(drag.size(), size_t(56));
    CHECK(drag.size() <= otaru::display::kMaxSegments);
    CHECK_EQ(crop_segments(b, Guide::Thirds, 0, 4, false).size(), size_t(56));
    // plan 34: the spiral's arcs twice and its lines after the box's own: all of them fit
    CHECK_EQ(crop_segments(b, Guide::GoldenSpiral, 0, 4, true).size(), size_t(52 + kSpiralSegments));
    CHECK(52 + kSpiralSegments <= int(otaru::display::kMaxSegments));
    const size_t inner = 52 + size_t(kSpiralSegmentsPerCopy);   // the second arc's first segment: two device px in, not one
    CHECK(crop_segments(b, Guide::GoldenSpiral, 0, 4, true, 2)[inner].x0 != crop_segments(b, Guide::GoldenSpiral, 0, 4, true, 1)[inner].x0);
    CHECK(crop_segments(b, Guide::Grid, 0, 16, true).size() <= otaru::display::kMaxSegments);
    // the edges first, then handles outside the box, then the guide inside it
    CHECK(off[0].x0 == 100 && off[0].y0 == 100 && off[0].x1 == 500 && off[0].y1 == 100);
    for (size_t i = 4; i < 52; ++i) {   // fix round 1: one device px (unit 1) inside the box, never on or past its edges
        const Segment& s = off[i];
        CHECK(std::min(s.x0, s.x1) >= b.x0 + 1 && std::max(s.x0, s.x1) <= b.x1 - 1 && std::min(s.y0, s.y1) >= b.y0 + 1 &&
              std::max(s.y0, s.y1) <= b.y1 - 1);
    }
    for (size_t i = 52; i < 56; ++i)
        CHECK(drag[i].x0 >= b.x0 && drag[i].x1 <= b.x1 && drag[i].y0 >= b.y0 && drag[i].y1 <= b.y1);
    // guide_marks in crop mode: the box's mask (0.6), the turn, the box's lines; no aspect frame
    ViewMarks v;
    v.aspect = 2.39;
    v.crop = CropMarks{b, otaru::display::CanvasTurn{0.9, 0.1, 300, 250, 310, 240}, true};
    const otaru::display::CanvasMarks m = guide_marks(v, W, H);
    CHECK(m.mask.has_value() && (*m.mask)[0] == 100 && (*m.mask)[1] == 100 && (*m.mask)[2] == 500 && (*m.mask)[3] == 400);
    CHECK_EQ(m.mask_colour, premultiplied(0, 0.6));
    CHECK(m.turn.has_value() && *m.turn == v.crop->turn);
    CHECK_EQ(m.segments.size(), size_t(56));
    CHECK(m.guide_colour != 0);
    std::cout << "crop_segments_count: " << drag.size() << " segments while dragging\n";
}

// plan 25a (P25a-R7): the angle the pointer swept about the box centre, screen clockwise +, clamped to [-45, 45]
void test_rotate_angle() {
    const Rect b{0, 0, 200, 100};   // centre (100, 50)
    CHECK_NEAR(rotate_angle(b, {300, 50}, {300, 60}, 0), std::atan2(10.0, 200.0) / kRad, 1e-9);   // down on the right = clockwise = +
    CHECK_NEAR(rotate_angle(b, {300, 50}, {300, 40}, 5), 5 - std::atan2(10.0, 200.0) / kRad, 1e-9);
    CHECK_NEAR(rotate_angle(b, {300, 50}, {100, 250}, 0), 45, 0);   // a quarter turn: clamped
    CHECK_NEAR(rotate_angle(b, {300, 50}, {300, 250}, -10), 35, 1e-9);
    // left of the centre atan2 jumps from 180 to -180: the swept angle does not (Review Focus 1)
    const double a = rotate_angle(b, {-100, 40}, {-100, 60}, 0);
    CHECK_NEAR(a, -(std::atan2(10.0, 200.0) * 2) / kRad, 1e-9);   // down on the left is counter-clockwise: -
    // the pointer on the centre: no jump (Review Focus 2)
    CHECK_NEAR(rotate_angle(b, {300, 50}, {100, 50}, 7.5), 7.5, 0);
    CHECK_NEAR(rotate_angle(b, {100, 50}, {300, 80}, 7.5), 7.5, 0);
    for (const double x : {-500.0, 0.0, 250.0, 900.0})
        for (const double y : {-500.0, 0.0, 120.0, 900.0}) {
            const double r = rotate_angle(b, {300, 50}, {x, y}, 30);
            CHECK(r >= -45 && r <= 45);
        }
    std::cout << "crop_rotate_angle: done\n";
}

// plan 25a (P25a-R6): the square grid while the angle changes, instead of the chosen guide
void test_straighten_grid() {
    const Rect b{0, 0, 3000, 2000};
    const auto base = crop_segments(b, Guide::Thirds, 0, 4, false, 1);
    const auto grid = crop_segments(b, Guide::Thirds, 0, 4, false, 1, true);
    const auto off = crop_segments(b, Guide::Off, 0, 4, false, 1);
    CHECK_EQ(base.size(), off.size() + 4);   // not straightening: as today
    const double cell = 2000.0 / 35;          // max(2000 / 35, 18, 5000 / 200)
    std::vector<Segment> lines(grid.begin() + long(off.size()), grid.end());
    size_t vertical = 0, horizontal = 0;
    for (const Segment& s : lines) {
        CHECK(s.x0 >= 0 && s.x1 <= 3000 && s.y0 >= 0 && s.y1 <= 2000);
        if (s.x0 == s.x1) {
            ++vertical;
            const double k = (s.x0 - 1500) / cell;
            CHECK_NEAR(k, std::round(k), 1e-9);
            CHECK(s.y0 == 0 && s.y1 == 2000);
        } else {
            ++horizontal;
            const double k = (s.y0 - 1000) / cell;
            CHECK_NEAR(k, std::round(k), 1e-9);
        }
    }
    CHECK_EQ(vertical, size_t(2 * std::floor(1500 / cell) + 1) - (std::fmod(1500, cell) == 0 ? 2 : 0));
    CHECK_EQ(horizontal, size_t(2 * std::floor(1000 / cell) + 1) - (std::fmod(1000, cell) == 0 ? 2 : 0));
    // a small box: 18 device px cells (unit 2 frame px each: 36 frame px)
    const auto small = crop_segments(Rect{0, 0, 360, 360}, Guide::Off, 0, 4, false, 2, true);
    const auto small_off = crop_segments(Rect{0, 0, 360, 360}, Guide::Off, 0, 4, false, 2);
    CHECK_EQ(small.size() - small_off.size(), size_t(18));   // 9 lines each way at 180 + k 36, |k| <= 4
    // a thin long box stays within the cap (Review Focus 3)
    for (const Rect& r : {Rect{0, 0, 64, 6000}, Rect{0, 0, 6000, 64}, Rect{0, 0, 20000, 20000}})
        CHECK(crop_segments(r, Guide::Grid, 0, 16, true, 0.1, true).size() <= otaru::display::kMaxSegments);
    std::cout << "crop_straighten_grid: " << grid.size() << " segments\n";
}

// Fix round 1 (review I2): on the GPU, a crop box flush with the picture's edges (the uncropped start) shows all 8 handles. A grey
// 200 x 100 picture at scale 1, guide Off, not dragging: each handle's pixel differs from the plain draw; a pixel on the box's
// inner rows away from any handle does not.
void test_flush_handles() {
    using namespace otaru::display;
    const int w = 200, h = 100;
    otaru::gpu::Context ctx(false);
    const std::vector<float> grey(size_t(w) * h * 3, 0.5f);
    otaru::gpu::Buffer src(ctx, grey.size() * sizeof(float), otaru::gpu::Memory::Host);
    std::memcpy(src.data(), grey.data(), grey.size() * sizeof(float));
    Canvas canvas(ctx);
    const otaru::Mat3 id{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
    const auto draw = [&](const CanvasMarks& m) {
        canvas.draw(src, CanvasSource::Encoded, w, h, 0, id, CanvasView{1, 0, 0}, w, h, w, h, {}, nullptr, m);
        otaru::gpu::Buffer host(ctx, VkDeviceSize(w) * h * 4, otaru::gpu::Memory::Host);
        otaru::gpu::copy_buffer(ctx, canvas.pixels(), host, VkDeviceSize(w) * h * 4);
        std::vector<uint32_t> out(size_t(w) * h);
        std::memcpy(out.data(), host.data(), out.size() * 4);
        return out;
    };
    const auto plain = draw(CanvasMarks{});
    ViewMarks v;
    v.crop = CropMarks{Rect{0, 0, double(w), double(h)}, CanvasTurn{1, 0, 100, 50, 100, 50}, false};
    const auto got = draw(guide_marks(v, w, h, 1.0));
    const auto changed = [&](int x, int y) { return got[size_t(y) * w + x] != plain[size_t(y) * w + x]; };
    const int handles[][2] = {{8, 1}, {1, 8}, {191, 1}, {198, 8}, {8, 98}, {1, 91}, {191, 98}, {198, 91},   // the corners' arms
                              {100, 1}, {100, 98}, {1, 50}, {198, 50}};                                    // the edges' middles
    int shown = 0;
    for (const auto& p : handles) shown += changed(p[0], p[1]);
    const bool quiet = !changed(50, 1) && !changed(1, 30) && !changed(150, 98) && !changed(100, 50);
    std::cout << "crop_flush_handles: " << shown << " of 12 handle pixels drawn, elsewhere untouched " << quiet << "\n";
    CHECK_EQ(shown, 12);
    CHECK(quiet);
}

}  // namespace

int main() {
    test_hits();
    test_rotate_angle();
    test_straighten_grid();
    test_drag_limits();
    test_angle_aspect();
    test_segments();
    test_flush_handles();
    return check_result();
}
