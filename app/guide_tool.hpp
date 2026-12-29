#pragma once
// The Guided Upright tool's gestures (plan 21 task 5, P21-R8), pure. Screen points are the turned frame AFTER the transform (crop mode's
// picture); guides are stored BEFORE it (shares of W', H'), so they stay on the picture while U changes.
#include <optional>
#include <vector>

#include "app/guides.hpp"
#include "engine/transform.hpp"

namespace otaru::app {

enum class GuideHit { None, End0, End1, Line };
struct GuideHitAt {
    int index = -1;
    GuideHit hit = GuideHit::None;
};

// the line's two end handles: a square of 4 segments each
inline constexpr size_t kGuideHandleSegments = 4;

// The guide end nearest to frame_px within `reach` (frame px), else the nearest guide's line within it, else None. tw, th: the turned frame's size.
GuideHitAt guide_hit(const std::vector<GuideLine>& guides, const Transform& t, int tw, int th, Vec2 frame_px, double reach);
// A new guide from a drag: its ends taken back through T^-1 and clamped to [0, 1]; nullopt: shorter than 2 % of the long side, or behind
std::optional<GuideLine> guide_from_drag(Vec2 from_px, Vec2 to_px, const Transform& t, int tw, int th);
// guides with end `end` of guide `index` at to_px (through T^-1, clamped); everything else as it was (an unusable index, end or point: unchanged)
std::vector<GuideLine> move_guide_end(std::vector<GuideLine> guides, int index, GuideHit end, Vec2 to_px, const Transform& t, int tw, int th);
// Each guide's line and its two end handles in screen frame px: 1 + 2 * kGuideHandleSegments segments, a handle 8 `unit` wide (unit: frame px per device px)
std::vector<Segment> guide_segments(const std::vector<GuideLine>& guides, const Transform& t, int tw, int th, double unit);

}  // namespace otaru::app
