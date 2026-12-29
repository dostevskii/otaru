#pragma once
// The Color Grading section's calculations without a window (plan 12 task 8, P12-R10): where a wheel's handle is for a
// hue and a saturation and the reverse, one wheel's mouse gesture (what it reports, when), and the section's layout in
// its two sizes (the 3-Way view of three small wheels, or one big wheel). ColorWheel and GradingPanel (Qt Widgets) draw
// and place with these; tests drive them directly.
#include <QPointF>
#include <QRectF>

#include <functional>
#include <vector>

#include "engine/edit_layer.hpp"

namespace otaru::app {

// The wheel indexes (also the order of the view buttons after 3-Way) and the views.
inline constexpr int kShadowsWheel = 0, kMidtonesWheel = 1, kHighlightsWheel = 2, kGlobalWheel = 3, kWheelCount = 4;
enum class GradeView { ThreeWay, Shadows, Midtones, Highlights, Global };   // GradeView(1 + wheel) shows one big wheel
inline constexpr int kViewCount = 5;
static_assert(int(GradeView::Global) + 1 == kViewCount && int(GradeView::Global) == 1 + kGlobalWheel &&
              int(GradeView::Shadows) == 1 + kShadowsWheel && int(GradeView::Midtones) == 1 + kMidtonesWheel &&
              int(GradeView::Highlights) == 1 + kHighlightsWheel);

// Where a hue (0 red, 120 green, 240 blue: the shader's circle) stands on the wheel: DaVinci Resolve's (owner 2026-12-25,
// measured on its colour wheels), counter-clockwise with red at 120 degrees (upper left), yellow left, blue right. Only the
// place on the screen: the stored hue and the picture do not know it.
inline constexpr double kRedAngle = 120;
double wheel_hue(double dx, double dy);   // the hue in the direction (dx right, dy up) from the centre, 0 <= hue < 360

// Screen y runs down. saturation = distance / radius, at most 1; at the centre the hue stays hue_at_centre.
// luminance goes into the result as it is (a wheel's drag does not touch it).
GradeWheel wheel_at(QPointF p, QPointF centre, double radius, double luminance, double hue_at_centre = 0);
QPointF handle_of(const GradeWheel& w, QPointF centre, double radius);

// One wheel's mouse input. press / move put the handle under the mouse (the saturation stops at the rim) and report
// on_change(wheel, dragging = true, merge = false) each time the wheel changes; release reports on_change(wheel, false,
// merge) once when the press changed it, merge = true when the press was a click (its jump the only change). double_click
// reports GradeWheel{} (hue, saturation and luminance) once, not dragging, merge = true: Qt's double-click is press, release,
// double-click, release, so the click's step and the reset are one History step (the panel reports merge as a nudge).
class WheelGesture {
public:
    std::function<void(const GradeWheel&, bool dragging, bool merge)> on_change;
    const GradeWheel& wheel() const { return w_; }
    void set(const GradeWheel& w) { w_ = w; }   // shown at once; no callback
    bool held() const { return held_; }
    void press(QPointF p, QPointF centre, double radius);
    void move(QPointF p, QPointF centre, double radius);
    void release();
    void double_click();

private:
    void move_to(QPointF p, QPointF centre, double radius);
    GradeWheel w_;
    bool held_ = false, changed_ = false;
    int reports_ = 0;   // dragging reports since the press
};

// The section's layout in a content `width` wide, y from 0 (the view buttons sit above it). 3-Way: Midtones top centre,
// Shadows bottom left, Highlights bottom right, each a small wheel with its name above and its compact Luminance slider
// below. A single view: one big wheel and a full-width Luminance row.
struct GradeSlot {
    int wheel = 0;
    QRectF caption, wheel_rect, slider;   // caption empty in a single view; wheel_rect square
    bool compact = false;                 // the slider is the narrow one (no name, from the slot's left to its right)
};
struct GradeLayout {
    std::vector<GradeSlot> items;
    double height = 0;
};
GradeLayout grade_layout(double width, GradeView view);

}  // namespace otaru::app
