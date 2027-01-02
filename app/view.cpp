#include "app/view.hpp"

#include <algorithm>
#include <cmath>

#include "app/theme.hpp"
#include "display/canvas.hpp"

namespace otaru::app {

ViewState pan_view(ViewState v, double dx, double dy, int img_w, int img_h, int canvas_w, int canvas_h) {
    if (!v.one_to_one) return v;
    const display::CanvasView c = display::one_to_one_view(img_w, img_h, canvas_w, canvas_h, v.centre_x - dx / v.zoom,
                                                           v.centre_y - dy / v.zoom, v.zoom);
    v.centre_x = c.ox + canvas_w / (2.0 * v.zoom);
    v.centre_y = c.oy + canvas_h / (2.0 * v.zoom);
    return v;
}

ImageRect visible_rect(const ViewState& v, int img_w, int img_h, int canvas_w, int canvas_h) {
    if (!v.one_to_one) return {0, 0, double(img_w), double(img_h)};
    const display::CanvasView c =
        display::one_to_one_view(img_w, img_h, canvas_w, canvas_h, v.centre_x, v.centre_y, v.zoom);
    const double x = std::max(0.0, c.ox), y = std::max(0.0, c.oy);
    return {x, y, std::min(double(img_w), c.ox + canvas_w * c.scale) - x,
            std::min(double(img_h), c.oy + canvas_h * c.scale) - y};
}

ViewState centre_on(ViewState v, double ix, double iy, int img_w, int img_h, int canvas_w, int canvas_h) {
    v.one_to_one = true;
    v.centre_x = ix, v.centre_y = iy;
    return pan_view(v, 0, 0, img_w, img_h, canvas_w, canvas_h);   // the clamp
}

ViewState anchor_on(ViewState v, double ix, double iy, double x, double y, int img_w, int img_h, int canvas_w,
                    int canvas_h) {
    return centre_on(v, ix - (x - canvas_w / 2.0) / v.zoom, iy - (y - canvas_h / 2.0) / v.zoom, img_w, img_h, canvas_w,
                     canvas_h);
}

int zoom_percent(double zoom) {
    for (const ZoomLevel& l : kZoomLevels)
        if (l.zoom == zoom) return l.percent;
    return int(std::lround(zoom * 100));
}

std::optional<double> zoom_level(int percent) {
    for (const ZoomLevel& l : kZoomLevels)
        if (l.percent == percent) return l.zoom;
    return std::nullopt;
}

ViewState fill_view(ViewState v, int img_w, int img_h, int canvas_w, int canvas_h) {
    if (img_w <= 0 || img_h <= 0 || canvas_w <= 0 || canvas_h <= 0) return v;
    v.one_to_one = v.fill = true;
    v.zoom = std::max(double(canvas_w) / img_w, double(canvas_h) / img_h);
    return pan_view(v, 0, 0, img_w, img_h, canvas_w, canvas_h);   // the clamp
}

bool drag_needs_full(const ViewState& v, int full_long, int preview_long) {
    return v.one_to_one && v.zoom * full_long > preview_long;
}

std::optional<ImagePoint> image_at(const ViewState& v, double x, double y, int img_w, int img_h, int canvas_w,
                                   int canvas_h, display::FitInset inset) {
    if (img_w <= 0 || img_h <= 0 || std::min(canvas_w, canvas_h) < display::kCanvasMinSide) return std::nullopt;
    const display::CanvasView c =
        v.one_to_one ? display::one_to_one_view(img_w, img_h, canvas_w, canvas_h, v.centre_x, v.centre_y, v.zoom)
                     : display::fit_view(img_w, img_h, canvas_w, canvas_h, inset);
    // The device pixel's footprint centre decides, as canvas.comp does, so the hit test and the drawn picture agree.
    const double cx = c.ox + (std::floor(x) + 0.5) * c.scale, cy = c.oy + (std::floor(y) + 0.5) * c.scale;
    if (cx < 0 || cy < 0 || cx >= img_w || cy >= img_h) return std::nullopt;
    return ImagePoint{c.ox + x * c.scale, c.oy + y * c.scale};
}

std::optional<PickPixel> pick_pixel(const ViewState& v, double x, double y, int img_w, int img_h, int canvas_w, int canvas_h,
                                    display::FitInset inset, int render_w, int render_h) {
    if (render_w <= 0 || render_h <= 0) return std::nullopt;
    const std::optional<ImagePoint> at = image_at(v, x, y, img_w, img_h, canvas_w, canvas_h, inset);
    if (!at) return std::nullopt;
    return PickPixel{std::clamp(int(std::floor(at->x * render_w / img_w)), 0, render_w - 1),
                     std::clamp(int(std::floor(at->y * render_h / img_h)), 0, render_h - 1)};
}

std::optional<PictureArea> area_at(const ViewState& v, double x, double y, int img_w, int img_h, int canvas_w, int canvas_h,
                                   display::FitInset inset) {
    const std::optional<ImagePoint> p = image_at(v, std::floor(x), std::floor(y), img_w, img_h, canvas_w, canvas_h, inset);
    if (!p) return std::nullopt;
    const double side = v.one_to_one ? 1.0 / v.zoom : display::fit_view(img_w, img_h, canvas_w, canvas_h, inset).scale;
    return PictureArea{p->x / img_w, p->y / img_h, (p->x + side) / img_w, (p->y + side) / img_h};
}

std::array<int, 2> pixels_in(double a, double b, int n) {
    const int first = std::clamp(int(std::ceil(a * n - 0.5)), 0, n), end = std::clamp(int(std::ceil(b * n - 0.5)), 0, n);
    if (first < end) return {first, end};
    const int one = std::clamp(int(std::floor((a + b) / 2 * n)), 0, n - 1);
    return {one, one + 1};
}

CanvasCursor canvas_cursor(bool one_to_one, bool over_image, bool dragging) {
    if (one_to_one) return dragging ? CanvasCursor::ClosedHand : CanvasCursor::OpenHand;
    return over_image ? CanvasCursor::ZoomIn : CanvasCursor::Arrow;
}

double zoom_lens_centre(double dpr) {
    const double hot = std::round(theme::kCursorHot * theme::kCursorSize);
    return (std::floor(hot * dpr + 0.5) + 0.5) / dpr;   // qRound of a positive value, then that pixel's centre
}

}  // namespace otaru::app
