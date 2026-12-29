#pragma once
// The Navigator (P7-R14, spec 12.2 left 1): the GPU thread's small picture of the whole photo (NavImage, already
// through the monitor LUT) drawn 1:1 in device px, centred both ways in a box kNavigatorAspect (3:2) of its width, the
// same box with any photo or none, so the History under it never moves (P8 Task 6 fix round 1); the GPU fits the
// picture into that box (MainWindow::send_navigator_box). The visible part as a rectangle at 100 % (a light and a dark
// one-device-px line, kNavViewLight / kNavViewDark); a left-button press or drag reports that point of the image
// (mapped on the drawn picture).
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QWidget>

#include <functional>

#include "app/render_thread.hpp"
#include "app/view.hpp"

namespace otaru::app {

class Navigator : public QWidget {
public:
    explicit Navigator(QWidget* parent);
    const QImage& image() const { return image_; }   // the picture shown (null: none); the export dialog's preview
    void set_image(const NavImage& n);   // drawn 1:1 in device px, centred both ways; 0x0 shows nothing
    void set_view(const ImageRect& visible, int img_w, int img_h, bool one_to_one);   // the rectangle at 100 %
    std::function<void(double fx, double fy)> on_point;   // press or drag: 0..1 of the image (clamped)
    QPointF point_at(double fx, double fy) const;          // widget point of image fraction
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override;   // round(w / kNavigatorAspect)

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;

private:
    QRectF image_rect() const;   // where the image is drawn (logical px, on device pixel edges)
    void point(QPointF p);
    QImage image_;
    ImageRect visible_;
    int img_w_ = 0, img_h_ = 0;
    bool one_to_one_ = false;
};

}  // namespace otaru::app
