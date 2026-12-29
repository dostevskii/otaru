#include "app/color_wheel.hpp"

#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>

#include "app/style.hpp"

namespace otaru::app {

namespace {

constexpr double kRim = 4;        // the wheel's margin inside the widget (the handle at the rim stays inside it)
constexpr double kRing = 3;       // the hue ring's width at the rim
constexpr double kHandle = 5.5;   // the handle's radius
constexpr double kFade = 0.9;     // how far the disc's colour goes at the ring's inner edge

// The colour at `hue`, sRGB 0xRRGGBB; one table for the disc's pixels.
const std::array<uint32_t, 360>& hue_table() {
    static const std::array<uint32_t, 360> table = [] {
        std::array<uint32_t, 360> t{};
        for (size_t i = 0; i < t.size(); ++i) t[i] = ColorWheel::hue_rgb(double(i)) & 0xFFFFFF;
        return t;
    }();
    return table;
}

// a and b (0xRRGGBB) mixed in sRGB, t of the way to b
uint32_t mixed(uint32_t a, uint32_t b, double t) {
    uint32_t out = 0;
    for (const int shift : {16, 8, 0}) {
        const double x = (a >> shift) & 255u, y = (b >> shift) & 255u;
        out |= uint32_t(std::lround(x + (y - x) * t)) << shift;
    }
    return out;
}

}  // namespace

ColorWheel::ColorWheel(QWidget* parent) : QWidget(parent) {
    setCursor(Qt::CrossCursor);
    g_.on_change = [this](const GradeWheel& w, bool dragging, bool merge) {
        update();
        if (parentWidget()) parentWidget()->update();   // the caption's dot
        if (on_change) on_change(w, dragging, merge);
    };
}

uint32_t ColorWheel::hue_rgb(double hue) {
    return uint32_t(QColor::fromHsvF(std::fmod(hue, 360.0) / 360, 0.85, 0.95).rgb()) & 0xFFFFFF;
}

QPointF ColorWheel::centre() const { return QRectF(rect()).center(); }
double ColorWheel::radius() const { return std::max(1.0, std::min(width(), height()) / 2.0 - kRim); }
QPointF ColorWheel::handle() const { return handle_of(g_.wheel(), centre(), radius()); }

void ColorWheel::set_wheel(const GradeWheel& w) {
    if (w == g_.wheel()) return;
    g_.set(w);
    update();
    if (parentWidget()) parentWidget()->update();
}

void ColorWheel::end_drag() { g_.release(); }

const QImage& ColorWheel::disc(double dpr) {
    const theme::Colours& u = style::ui();
    const Key key{size(), dpr, uint32_t(style::colour(0xFF4020).rgba()), u.field};
    if (key == key_ && !disc_.isNull()) return disc_;
    key_ = key;
    const int w = std::max(1, int(std::lround(width() * dpr))), h = std::max(1, int(std::lround(height() * dpr)));
    QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
    const QPointF c = centre();
    const double r = radius();
    const std::array<uint32_t, 360>& hues = hue_table();
    for (int y = 0; y < h; ++y) {
        auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double dx = (x + 0.5) / dpr - c.x(), dy = c.y() - (y + 0.5) / dpr;
            const double d = std::hypot(dx, dy);
            const double cover = std::clamp((r - d) * dpr + 0.5, 0.0, 1.0);   // the rim's antialiasing
            if (cover <= 0) {
                line[x] = 0;
                continue;
            }
            const double hue = wheel_hue(dx, dy);
            // the disc fades from the neutral at the centre to the hue at the ring; the ring is the hue itself
            const double ring = std::clamp((d - (r - kRing)) * dpr + 0.5, 0.0, 1.0);
            const double t = std::min(1.0, kFade * d / (r - kRing)) * (1 - ring) + ring;
            const QColor col = style::colour(mixed(u.field, hues[size_t(hue) % 360], t));
            line[x] = qPremultiply(qRgba(col.red(), col.green(), col.blue(), int(std::lround(255 * cover))));
        }
    }
    img.setDevicePixelRatio(dpr);
    disc_ = std::move(img);
    return disc_;
}

void ColorWheel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    p.drawImage(QPointF(0, 0), disc(devicePixelRatioF()));
    p.setRenderHint(QPainter::Antialiasing);
    const QPointF c = centre();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(style::colour(u.dim, 0.7), 1));   // the neutral point
    p.drawEllipse(c, 2.5, 2.5);
    const GradeWheel& w = g_.wheel();
    const QPointF h = handle_of(w, c, radius());
    p.setPen(QPen(style::colour(u.shadow, 0.55), 3));   // a dark halo under the white ring, readable on any hue
    p.drawEllipse(h, kHandle, kHandle);
    p.setPen(QPen(style::colour(u.selection), 1.5));
    p.setBrush(w.saturation > 0.005 ? style::colour(hue_rgb(w.hue)) : style::colour(u.field));
    p.drawEllipse(h, kHandle, kHandle);
}

void ColorWheel::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    g_.press(e->position(), centre(), radius());
}

void ColorWheel::mouseMoveEvent(QMouseEvent* e) {
    g_.move(e->position(), centre(), radius());   // acts only while pressed
}

void ColorWheel::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) g_.release();
}

void ColorWheel::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) g_.double_click();
}

}  // namespace otaru::app
