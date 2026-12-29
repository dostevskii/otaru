#include "app/grade_math.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace otaru::app {

namespace {

constexpr double kPad = 16;          // the panel's side pad (theme kPanelPad)
constexpr double kCaption = 14, kCaptionGap = 2, kSliderGap = 4, kSliderHeight = 20;   // kRowPitch high
constexpr double kBlockGap = 12, kRowGap = 8;   // between the two small wheels; between the two rows
constexpr double kSmallMax = 112, kBigMax = 180, kBigTop = 4, kBigSliderGap = 6;

double degrees(double radians) { return radians * 180 / std::numbers::pi; }

}  // namespace

double wheel_hue(double dx, double dy) {
    double hue = degrees(std::atan2(dy, dx)) - kRedAngle;   // -300..60
    if (hue < 0) hue += 360;
    return hue >= 360 ? 0 : hue;   // a hair below 0 rounds up to 360
}

GradeWheel wheel_at(QPointF p, QPointF centre, double radius, double luminance, double hue_at_centre) {
    const double dx = p.x() - centre.x(), dy = centre.y() - p.y();
    const double d = std::hypot(dx, dy);
    GradeWheel w;
    w.luminance = luminance;
    w.saturation = radius > 0 ? std::min(d / radius, 1.0) : 0;
    w.hue = d < 1e-9 ? hue_at_centre : wheel_hue(dx, dy);
    return w;
}

QPointF handle_of(const GradeWheel& w, QPointF centre, double radius) {
    const double a = (w.hue + kRedAngle) * std::numbers::pi / 180, r = w.saturation * radius;
    return {centre.x() + r * std::cos(a), centre.y() - r * std::sin(a)};
}

void WheelGesture::move_to(QPointF p, QPointF centre, double radius) {
    const GradeWheel n = wheel_at(p, centre, radius, w_.luminance, w_.hue);
    if (n == w_) return;
    w_ = n;
    changed_ = true;
    ++reports_;
    if (on_change) on_change(w_, true, false);
}

void WheelGesture::press(QPointF p, QPointF centre, double radius) {
    held_ = true;
    changed_ = false;
    reports_ = 0;
    move_to(p, centre, radius);
}

void WheelGesture::move(QPointF p, QPointF centre, double radius) {
    if (held_) move_to(p, centre, radius);
}

void WheelGesture::release() {
    const bool report = held_ && changed_;
    held_ = changed_ = false;
    if (report && on_change) on_change(w_, false, reports_ == 1);
}

void WheelGesture::double_click() {
    held_ = changed_ = false;
    w_ = GradeWheel{};
    if (on_change) on_change(w_, false, true);
}

GradeLayout grade_layout(double width, GradeView view) {
    GradeLayout l;
    const double inner = std::max(0.0, width - 2 * kPad);
    if (view != GradeView::ThreeWay) {
        const double d = std::min(kBigMax, inner);
        GradeSlot s;
        s.wheel = int(view) - 1;
        s.wheel_rect = {(width - d) / 2, kBigTop, d, d};
        s.slider = {0, kBigTop + d + kBigSliderGap, width, kSliderHeight};
        l.items.push_back(s);
        l.height = s.slider.bottom();
        return l;
    }
    const double block = (inner - kBlockGap) / 2;   // a slot's width: its wheel centred, its slider all of it
    const double d = std::min(kSmallMax, block);
    const double block_h = kCaption + kCaptionGap + d + kSliderGap + kSliderHeight;
    const auto slot = [&](int wheel, double x, double y) {
        GradeSlot s;
        s.wheel = wheel;
        s.caption = {x, y, block, kCaption};
        s.wheel_rect = {x + (block - d) / 2, y + kCaption + kCaptionGap, d, d};
        s.slider = {x, y + kCaption + kCaptionGap + d + kSliderGap, block, kSliderHeight};
        s.compact = true;
        l.items.push_back(s);
    };
    slot(kMidtonesWheel, (width - block) / 2, 0);
    slot(kShadowsWheel, kPad, block_h + kRowGap);
    slot(kHighlightsWheel, kPad + block + kBlockGap, block_h + kRowGap);
    l.height = 2 * block_h + kRowGap;
    return l;
}

}  // namespace otaru::app
