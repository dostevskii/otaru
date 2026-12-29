#pragma once
// The crop tool's gestures (plan 15c task 4, P15c-R5, R6), pure (Qt Core only). Frame px: the turned picture at angle 0 (turned_size
// of the photo's w x h), where the crop box stands upright; the picture under it is drawn turned, image point = C + R * (f - A)
// (display::CanvasTurn), C = (cx * W', cy * H') the crop centre, A the box's anchor. Every Geometry returned lies inside the turned
// frame (inside()) and in check_geometry's range.
#include <vector>

#include <QtCore/qnamespace.h>

#include "app/guides.hpp"
#include "engine/geometry.hpp"

namespace otaru::app {

enum class CropHit { None, Inside, Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight, Rotate };   // Rotate: plan 25a
enum class AspectPreset { Original, AsShot, R1x1, R4x5, R5x7, R2x3, R16x9, Custom };

struct CropState {
    Geometry g;
    Vec2 anchor;   // A of P15c-R5, frame px
};

inline constexpr int kMinCropPx = 64;   // a box side's least length in frame px (or the frame's side, if shorter)

Rect crop_box(int w, int h, const CropState& s);   // A +- (g.w * W', g.h * H') / 2
// The handle at (x, y): the nearest corner within `reach` (8 device px in frame px), else the nearest edge within it, else Inside, else
// Rotate (outside the box: a drag turns the picture, plan 25a P25a-R7).
CropHit crop_hit(const Rect& box, double x, double y, double reach);
// P15c-R5: corners SizeFDiag (top-left, bottom-right) / SizeBDiag, edges SizeHor / SizeVer, inside OpenHand (held: ClosedHand),
// None and Rotate Arrow (the window shows its own curved arrow for Rotate).
Qt::CursorShape crop_cursor(CropHit hit, bool held);
// P25a-R7: start + the angle (degrees, screen clockwise +) the pointer swept from `from` to `to` about the box's centre, the short
// way round, clamped to [-45, 45]; a point within 1e-6 px of the centre: start.
double rotate_angle(const Rect& box, Vec2 from, Vec2 to, double start);
// P15c-R6: the box of `start` (fit_inside first) with its `hit` handle moved by delta (frame px). A corner or edge drag keeps the
// opposite side where it is (ratio > 0, long : short in the box's own orientation: an edge drag keeps the opposite edge's middle and
// grows both sides); the picture does not move (A follows the box, C the picture under it). Inside: the picture moves by delta (C
// only). Stops where the box would leave the turned picture; sides at least kMinCropPx. None, Rotate or a non-finite delta: start.
// P25a-R5: a locked corner drag takes the orientation from the sides the pointer asks for (width >= height: landscape).
CropState drag_crop(const CropState& start, CropHit hit, Vec2 delta, int w, int h, double ratio);
// The drag let go: anchor = (cx * W', cy * H') (box and picture move together once). w, h: the photo's, for W', H'.
CropState release_crop(const CropState& s, int w, int h);
// P15c-R6: start at `angle` with its box times min(1, fit_scale) about its centre (an uncropped photo: the largest box inside). A side
// that would fall under min(kMinCropPx, the frame's side) is grown back to it, the centre moved in as far as needed (this and
// with_aspect).
Geometry with_angle(const Geometry& start, double angle, int w, int h);
// The largest box of ratio (long : short) about g's centre, in the box's own orientation; ratio <= 0: g.
Geometry with_aspect(const Geometry& g, double ratio, int w, int h);
Geometry swap_aspect(const Geometry& g, int w, int h);   // portrait <-> landscape about the centre, then fit_inside
// long : short. Original: the turned frame's W' : H'; As Shot: as_shot (Original when not positive); Custom: custom_w : custom_h
// (Original when either is not positive).
double preset_ratio(AspectPreset p, int w, int h, double as_shot, double custom_w, double custom_h);
// The box's 4 edges, 8 handles (4 corner L-shapes, 4 edge-middle bars, 2 segments each, one device px inside the box), then the
// guide inside the box (thirds while dragging when the guide is Off; at most kSpiralSegments of it, so the whole fits one draw).
// unit: frame px per device px (handles 20 device px long, at most a sixth of the box's short side; the spiral's thickness). straightening (P25a-R6): instead of the guide, a square grid, lines through the box's middle
// every max(short side / 35, 18 device px, (w + h) / 200) frame px, none on the box's edges.
std::vector<Segment> crop_segments(const Rect& box, Guide guide, int turn, int cells, bool dragging, double unit = 1,
                                   bool straightening = false);

}  // namespace otaru::app
