#pragma once
// The 100 % view's panning (plan 7 task 3), the Navigator's view maths (task 8, P7-R14) and click to zoom (plan 8 task
// 7, P8-R9; anchored under the mouse, task 12, P8-R20; 300 %, task 16, P8-R28: "100 %" below is v.zoom x 100 %, the
// canvas showing canvas / v.zoom image px). Pure: no window, no GPU.
#include <optional>

#include "app/schedule.hpp"

namespace otaru::app {

// At 100 %: a mouse move of (dx, dy) device px moves the centre by (-dx, -dy) / v.zoom image px, clamped as
// display::one_to_one_view clamps (centre = view.ox + canvas_w / (2 v.zoom)), so dragging past an edge stores no
// travel.
// Fitted: v unchanged.
ViewState pan_view(ViewState v, double dx, double dy, int img_w, int img_h, int canvas_w, int canvas_h);

struct ImageRect {   // image px
    double x = 0, y = 0, w = 0, h = 0;
};
// The part of the image the canvas shows: fitted, the whole image; at 100 %, the canvas around the clamped centre,
// cut to the image on an axis the image does not fill.
ImageRect visible_rect(const ViewState& v, int img_w, int img_h, int canvas_w, int canvas_h);
// 100 % around image point (ix, iy), clamped as display::one_to_one_view (one_to_one = true; other fields, zoom too,
// kept).
ViewState centre_on(ViewState v, double ix, double iy, int img_w, int img_h, int canvas_w, int canvas_h);
// P8-R20 (Lightroom's click to zoom): 100 % with image point (ix, iy) under canvas device position (x, y):
// centre_on(v, ix - (x - canvas_w / 2.0) / v.zoom, iy - (y - canvas_h / 2.0) / v.zoom, img_w, img_h, canvas_w,
// canvas_h), so clamped as centre_on is (display::one_to_one_view's origin is the centre - canvas / (2 zoom)); zoom
// kept.
ViewState anchor_on(ViewState v, double ix, double iy, double x, double y, int img_w, int img_h, int canvas_w,
                    int canvas_h);

struct ImagePoint {   // image px
    double x = 0, y = 0;
};
// The image point under canvas device position (x, y) from its top-left: fitted (display::fit_view, inset inside
// the canvas on every side, as the GPU thread draws it) or at 100 % (display::one_to_one_view around the centre; no
// inset). nullopt where the canvas pass draws no image: no image (img_w <= 0), a canvas below display::kCanvasMinSide,
// or the device pixel under (x, y) has its footprint centre off the image (canvas.comp's test: the letterbox and the
// fit inset's band).
std::optional<ImagePoint> image_at(const ViewState& v, double x, double y, int img_w, int img_h, int canvas_w,
                                   int canvas_h, display::FitInset inset = {});
struct PickPixel {   // a pixel of the picture on screen
    int x = 0, y = 0;
};
// P12-R7 (the eyedropper): the pixel of the render on screen (render_w x render_h: the full render, or the drag preview of the same
// aspect) under canvas device position (x, y): image_at's point (the photo's img_w x img_h px) scaled to the render's size,
// floored, kept inside it. nullopt where image_at is, or for a render of no size.
std::optional<PickPixel> pick_pixel(const ViewState& v, double x, double y, int img_w, int img_h, int canvas_w, int canvas_h,
                                    display::FitInset inset, int render_w, int render_h);
enum class CanvasCursor { Arrow, ZoomIn, OpenHand, ClosedHand, Cross, Shape, Rotate };   // Rotate: plan 25a, outside the crop box (style::rotate_cursor)
// Shape: the crop mode's handle cursors (CanvasWidget::show_shape). Cross: the eyedropper waiting for its click (P12-R7).
// 12.7's table: at 100 % OpenHand, ClosedHand while dragging; fitted ZoomIn over the image, else Arrow.
CanvasCursor canvas_cursor(bool one_to_one, bool over_image, bool dragging);
// The magnifier's lens centre (logical px, both axes) in its box at dpr (Task 7 fix round 1): the centre of the device
// pixel Qt's hot spot names, qRound(hot x dpr) with hot = kCursorHot x kCursorSize (qwindowscursor.cpp:88-89), so a
// click lands on the "+" crossing.
double zoom_lens_centre(double dpr);

}  // namespace otaru::app
