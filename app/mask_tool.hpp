#pragma once
// The mask tool's gradient handles (plan 24 task 10, P24-R11, R13), pure. A screen point is a point of the picture on screen
// (the render's px, sw x sh); its normalised form goes through mask_frame (P24-R3) to S, where a gradient is stored; drawing takes
// the inverse. Lines and the ellipse are made in S and carried to the screen point by point (the ellipse as 64 segments), so the
// shapes are right under a rotated crop and a Transform. Distances are metric (S's long side, P24-R4).
#include <array>
#include <optional>
#include <vector>

#include "app/guides.hpp"
#include "engine/mask.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

// The screen picture <-> S
struct MaskMap {
    Mat3 to_s, from_s;      // output normalised <-> S normalised (mask_frame and its inverse)
    double aspect = 1;      // S's W / H
    int sw = 0, sh = 0;     // the picture on screen, px
};
// settings' geometry and Transform; upright_w x upright_h: the photo's upright size (S); sw x sh: the picture on screen (the render's size)
MaskMap mask_map(const RenderSettings& s, int upright_w, int upright_h, int sw, int sh);
// {NaN, NaN} behind the Transform
Vec2 screen_to_s(const MaskMap& m, Vec2 px);
Vec2 s_to_screen(const MaskMap& m, Vec2 s);

// What a press at a screen point takes of the selected gradient. Linear: End0 (the 100 % end a), End1 (the 0 % end b), Pin (the middle).
// Radial: Pin (the centre), Radius0..3 (the ends of the semi-axes: +x, +y, -x, -y of the ellipse's own frame), Rotate (outside the
// outline, within kMaskRotateReach x reach of it).
enum class MaskHit { None, Pin, End0, End1, Radius0, Radius1, Radius2, Radius3, Rotate };
inline constexpr double kMaskReach = 8;         // device px, as the crop box's and the guides' handles
inline constexpr double kMaskRotateReach = 3;   // the rotate ring's width in reaches
inline constexpr size_t kRadialSegments = 64;
inline constexpr double kMinGradient = 0.01;    // a gradient made by a drag shorter than this (S long side) is no gradient
inline constexpr double kMinRadius = 0.005, kMaxRadius = 2;
inline constexpr size_t kRingSides = 12, kDotSides = 6, kMaxDashes = 32;   // a handle ring, the pin's dot, the dashes of the middle line
// the most segments one part draws: radial = outline + 5 rings + the centre's dot; linear = 2 lines + dashes + 3 rings + the pin's dot
inline constexpr size_t kMaxPartSegments = kRadialSegments + 5 * kRingSides + kDotSides;

// reach: screen px (image px of the shown picture) a press may be from a handle. A part of the brush kind: None.
MaskHit mask_hit(const MaskPart& part, const MaskMap& m, Vec2 px, double reach);
// A new gradient from a drag (screen points). Linear: a at the press, b at the let-go (Shift: the axis at 15 degree steps on the screen),
// both inside S. Radial: centre at the press, the semi-axes the drag's metric x and y in S's frame (Shift: a circle). nullopt: shorter than
// kMinGradient, or a point behind the Transform. id, join and invert are the caller's.
std::optional<MaskPart> new_linear(const MaskMap& m, Vec2 from_px, Vec2 to_px, bool shift);
std::optional<MaskPart> new_radial(const MaskMap& m, Vec2 from_px, Vec2 to_px, bool shift);
// `start` with the gesture `hit` pressed at press_px and now at now_px applied (Shift: End's axis at 15 degree steps). Everything the gesture
// does not move is as it was; a point behind the Transform: start.
MaskPart drag_part(const MaskPart& start, MaskHit hit, const MaskMap& m, Vec2 press_px, Vec2 now_px, bool shift);
// The selected part's handles on the screen: linear 3 lines (cut to the picture; the middle one dashed) and 3 rings (the ends and the
// middle, the middle with a small dot); radial kRadialSegments (the outline) and 5 rings (the centre with a dot, the four radius handles).
// unit: image px per device px (a ring is 10 unit across). A brush part: none. At most kMaxPartSegments.
std::vector<Segment> mask_part_segments(const MaskPart& part, const MaskMap& m, double unit);

// plan 24 task 11 (P24-R12): a brush's settings. size is Stroke::r (S long-side units); feather, flow, density 0..100.
inline constexpr double kBrushSizeMin = 0.002, kBrushSizeMax = 0.5;
inline constexpr double kBrushSizeStep = 1.15, kBrushFeatherStep = 10;   // a [ ] or a wheel notch: size x / 1.15; Shift+[ ]: feather -/+ 10
struct BrushSet {
    double size = 0.05, feather = 50, flow = 100, density = 100;
    BrushSet clamped() const;   // size kBrushSizeMin..kBrushSizeMax, the others 0..100 (NaN: the default)
    BrushSet stepped(int size_steps, int feather_steps) const;   // size x kBrushSizeStep^n, feather + n x kBrushFeatherStep, clamped
    friend bool operator==(const BrushSet&, const BrushSet&) = default;
};
// The three sets (A, B, the eraser's, as Lightroom) and the one the next stroke uses: its chip. Alt held is the eraser whatever the chip.
enum class BrushUse { A, B, Erase };
struct BrushSets {
    std::array<BrushSet, 3> sets{};   // in BrushUse order
    BrushUse use = BrushUse::A;
    BrushSet& set(BrushUse u) { return sets[size_t(u)]; }
    const BrushSet& set(BrushUse u) const { return sets[size_t(u)]; }
    void swap_ab() { use = use == BrushUse::A ? BrushUse::B : BrushUse::A; }   // `/`: A <-> B (from the eraser: A)
    friend bool operator==(const BrushSets&, const BrushSets&) = default;
};
// The stroke so far with the point at S `s` added (quantised, P24-R2); nullopt when s is not finite or lies within 0.1 r (the dab
// step, metric) of the last point. aspect: S's W / H.
std::optional<Stroke> stroke_grown(const Stroke& stroke, Vec2 s, double aspect);
// The brush cursor at screen point px: a solid circle of radius r (metric, S long side, kCursorSides segments), a dashed one of
// r (1 - feather / 100), the edge of the full-strength core (every other of kCursorSides segments; none when it is 0 or r), and a
// "+" at the centre, its arms kCursorCross device px (unit: picture px per device px). Made in S and carried to the screen point by
// point. None behind the Transform. Task 11 fix round 1 (review F6): at most kMaxCursorSegments.
inline constexpr size_t kCursorSides = 48;
inline constexpr double kCursorCross = 5;
inline constexpr size_t kMaxCursorSegments = kCursorSides + kCursorSides / 2 + 2;
std::vector<Segment> brush_cursor_segments(const MaskMap& m, Vec2 px, double r, double feather, double unit);

}  // namespace otaru::app
