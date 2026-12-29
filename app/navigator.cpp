#include "app/navigator.hpp"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

#include "app/style.hpp"
#include "app/theme.hpp"

namespace otaru::app {

Navigator::Navigator(QWidget* parent) : QWidget(parent) {}

int Navigator::heightForWidth(int w) const { return int(std::lround(w / theme::kNavigatorAspect)); }

void Navigator::set_image(const NavImage& n) {
    image_ = n.width > 0 && n.height > 0
                 ? QImage(reinterpret_cast<const uchar*>(n.bgra.data()), n.width, n.height, QImage::Format_RGB32).copy()
                 : QImage();
    update();
}

void Navigator::set_view(const ImageRect& visible, int img_w, int img_h, bool one_to_one) {
    visible_ = visible, img_w_ = img_w, img_h_ = img_h, one_to_one_ = one_to_one;
    update();
}

QRectF Navigator::image_rect() const {
    const double r = devicePixelRatioF();   // centred both ways on device pixel edges
    const double x = std::round((width() * r - image_.width()) / 2) / r;
    const double y = std::round((height() * r - image_.height()) / 2) / r;
    return {x, y, image_.width() / r, image_.height() / r};
}

QPointF Navigator::point_at(double fx, double fy) const {
    const QRectF r = image_rect();
    return {r.x() + fx * r.width(), r.y() + fy * r.height()};
}

void Navigator::paintEvent(QPaintEvent*) {
    if (image_.isNull()) return;
    QPainter p(this);
    const QRectF r = image_rect();
    p.drawImage(r, image_);
    if (!one_to_one_ || img_w_ <= 0 || img_h_ <= 0 || visible_.w <= 0 || visible_.h <= 0) return;
    // On whole device px: the light line on the rectangle's edge, the dark one just inside it (theme.hpp, F3).
    const QRectF v = style::snapped(p, QRectF(r.x() + visible_.x / img_w_ * r.width(),
                                              r.y() + visible_.y / img_h_ * r.height(),
                                              visible_.w / img_w_ * r.width(), visible_.h / img_h_ * r.height()));
    const double px = 1 / p.deviceTransform().m11();   // one device px
    const auto ring = [&](const QRectF& o, uint32_t rgb) {   // the one-device-px band inside o (odd-even fill)
        QPainterPath band;
        band.addRect(o);
        band.addRect(o.adjusted(px, px, -px, -px));
        p.fillPath(band, style::colour(rgb));
    };
    ring(v, theme::kNavViewLight);
    ring(v.adjusted(px, px, -px, -px), theme::kNavViewDark);
}

void Navigator::mousePressEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton) point(e->position());
}

void Navigator::mouseMoveEvent(QMouseEvent* e) {
    if (e->buttons() & Qt::LeftButton) point(e->position());
}

void Navigator::point(QPointF p) {
    if (image_.isNull() || !on_point) return;
    const QRectF r = image_rect();
    on_point(std::clamp((p.x() - r.x()) / r.width(), 0.0, 1.0), std::clamp((p.y() - r.y()) / r.height(), 0.0, 1.0));
}

}  // namespace otaru::app
