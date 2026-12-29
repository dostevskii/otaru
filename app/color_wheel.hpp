#pragma once
// One colour wheel of the Color Grading section (plan 12 task 8, P12-R10), drawn with QPainter: a hue disc (the hues stand as on DaVinci
// Resolve's wheels, wheel_hue: red upper left, yellow left, blue right, turning counter-clockwise; the colour fades to the panel's neutral at the
// centre, saturation = the distance) with a full-colour hue ring at its rim, a small mark at the centre and the handle
// where the wheel's hue and saturation put it. The same widget is the big wheel of a single view and the small ones of the
// 3-Way view: it fills its size. The disc is a QImage drawn once per size, device pixel ratio and colour set (theme, monitor
// ICC) and kept. Colours come through style::colour, so the monitor's ICC rule applies as it does to every chrome colour.
// The mouse (WheelGesture, app/grade_math.hpp): a left press or drag puts the handle under the mouse (saturation stops at
// the rim) and reports on_change(wheel, true); the let-go reports on_change(wheel, false) once when the press changed
// something; a double-click reports GradeWheel{} (hue, saturation and luminance back to 0), not dragging. The wheel's
// luminance is the section's slider's: the widget carries it unchanged.
#include <QImage>
#include <QWidget>

#include <functional>

#include "app/grade_math.hpp"

namespace otaru::app {

class ColorWheel : public QWidget {
public:
    explicit ColorWheel(QWidget* parent);
    std::function<void(const GradeWheel&, bool dragging, bool merge)> on_change;
    const GradeWheel& wheel() const { return g_.wheel(); }
    void set_wheel(const GradeWheel& w);   // shown at once; no callback
    bool dragging() const { return g_.held(); }
    void end_drag();                       // the press ends as its let-go would
    QPointF centre() const;                // the disc's centre and radius in the widget's own coordinates
    double radius() const;
    QPointF handle() const;                // where the handle is drawn
    // The colour of a hue as the disc, the handle and the section's caption dots show it (sRGB 0xRRGGBB).
    static uint32_t hue_rgb(double hue);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;

private:
    const QImage& disc(double dpr);   // the cached disc, made again when its key changed

    WheelGesture g_;
    QImage disc_;
    struct Key {
        QSize size;
        double dpr = 0;
        uint32_t probe = 0, neutral = 0;
        friend bool operator==(const Key&, const Key&) = default;
    } key_;
};

}  // namespace otaru::app
