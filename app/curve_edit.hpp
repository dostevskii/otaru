// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-20 (NOTICE).
#pragma once
// The curve editor's gesture rules and its text (plan 11 task 5, P11-R6), pure (otaru_app_core): SpektraLab's
// Model/CurveMath.swift Curve.press / drag / move / remove (the Mac's and the window's gestures) on OTARU's ChannelCurve,
// with every result kept inside what engine/curves' check_curves accepts, so a saved record can never fail it: point
// gaps of at least 0.01, at most kMaxCurvePoints points, splits 0.05 apart, amounts in -100..100.
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/autoexposure.hpp"
#include "engine/curves.hpp"

namespace otaru::app {

struct Press {
    size_t index;   // the point the pointer now holds
    Vec2 offset;    // the point's place less the pointer's (unit square): the drag carries the point, never jumps it
    bool added;     // the press made the point
    bool bent;      // the press was off the curve: the point stands where it was, and the curve bends to it (owner 2027-01-01)
};
// A press at p (unit square, y up) on a plot of `size` (logical px): the point within `radius` px; else, between the two
// ends (past an end the curve is flat), a new point at p itself, or ON the point curve when p is on the line (within 6 px); else nullopt.
// Never a 65th point; a press within 0.01 of a neighbour in x takes that neighbour (a new point there would break
// the gap).
std::optional<Press> press(ChannelCurve& c, Vec2 p, Vec2 size, double radius = 22);
// The pointer holding point i is at u (unit square, not clamped): an interior point more than 0.2 outside the square is
// removed (nullopt back), else moved: inside the square, 0.01 from each neighbour; an end moves in x too (between 0 or 1
// and its neighbour less 0.01).
std::optional<size_t> drag(ChannelCurve& c, size_t i, Vec2 u);
bool remove_point(ChannelCurve& c, size_t i);   // false for an end (or an index past the points)
// Split k (0 shadow | darks, 1 darks | lights, 2 lights | highlights) to v, held 0.05 from its neighbours and the ends.
void set_split(ParametricCurve& p, int k, double v);

// P11-R6: the readout under the plot. Scene: stops, "In -2.30 · Out -1.10"; tone: codes, "In 128 · Out 141". The words are
// the current language's.
std::wstring curve_readout(bool scene, double in, double out);
// The input / output the readout shows for a plot position x, y (unit square): stops about middle grey over +-8 for the
// scene curve, 0..255 codes for the tone curve.
double curve_readout_value(bool scene, double unit);
// "scene_curve_rgb" ... "tone_curve_blue": a channel's History step id.
std::string_view curve_control_id(bool scene, CurveChannel ch);
// The reverse: nullopt for any other id. scene is set for "scene_curve_*".
struct CurveId {
    bool scene;
    CurveChannel channel;
};
std::optional<CurveId> curve_id_of(std::string_view control);

// The Scene Curve's backdrop (P11-R6, 12.2 5): the preview's scene as the film sees it, stops about middle grey, 64
// bins over +-8 stops, heights 0..1 (the fullest bin 1, square-rooted so a thin tail shows). Each sampled pixel (at most
// about 6,000 of them, evenly spread) is multiplied by 2^gain_ev and sent through the scene curve exactly as the GPU pass
// does (apply_scene_curve with y_row), then its Y in stops. Empty for an empty preview.
inline constexpr int kDistBins = 64;
std::vector<float> scene_distribution(const AePreview& p, const CurveSet& curves, double gain_ev, const Vec3& y_row);

}  // namespace otaru::app
