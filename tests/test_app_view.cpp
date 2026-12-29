// app_view: panning the 100 % view (plan 7 task 3), the Navigator's visible rectangle and click (task 8, P7-R14), the
// image point under the mouse and the canvas cursor (plan 8 task 7, P8-R9), click to zoom anchored under the mouse
// (task 12, P8-R20), 300 % (plan 8 task 16, P8-R28). Pure: an image of 4256x2848 on a 2000x1200 canvas (device px).
#include <cmath>
#include <optional>

#include "app/view.hpp"
#include "display/canvas.hpp"
#include "tests/check.hpp"

using namespace otaru::app;

void check_rect(const ImageRect& r, double x, double y, double w, double h) {
    CHECK_EQ(r.x, x);
    CHECK_EQ(r.y, y);
    CHECK_EQ(r.w, w);
    CHECK_EQ(r.h, h);
}

int main() {
    ViewState fit;   // fitted: the whole image is visible
    check_rect(visible_rect(fit, 4256, 2848, 2000, 1200), 0, 0, 4256, 2848);
    ViewState one;
    one.one_to_one = true;
    one.centre_x = 2128, one.centre_y = 1424;
    check_rect(visible_rect(one, 4256, 2848, 2000, 1200), 1128, 824, 2000, 1200);
    check_rect(visible_rect(one, 4256, 1000, 2000, 1200), 1128, 0, 2000, 1000);   // lower than the canvas: all rows

    fit.bypass = true;   // kept
    ViewState c = centre_on(fit, 1064, 712, 4256, 2848, 2000, 1200);
    CHECK(c.one_to_one && c.bypass);
    CHECK_EQ(c.centre_x, 1064.0);
    CHECK_EQ(c.centre_y, 712.0);
    c = centre_on(fit, 10, 10, 4256, 2848, 2000, 1200);   // clamped to the top-left end
    CHECK_EQ(c.centre_x, 1000.0);
    CHECK_EQ(c.centre_y, 600.0);

    ViewState v;
    v.one_to_one = true;
    v.centre_x = 2128, v.centre_y = 1424;
    ViewState r = pan_view(v, 15, 0, 4256, 2848, 2000, 1200);   // the image moves with the mouse
    CHECK_EQ(r.centre_x, 2113.0);
    CHECK_EQ(r.centre_y, 1424.0);
    CHECK(r.one_to_one);

    v.centre_x = 1000, v.centre_y = 600;   // the top-left end: nothing further to show
    r = pan_view(v, 50, 50, 4256, 2848, 2000, 1200);
    CHECK_EQ(r.centre_x, 1000.0);
    CHECK_EQ(r.centre_y, 600.0);

    v.centre_x = 2128, v.centre_y = 500;   // an image lower than the canvas stays centred vertically
    for (double dy : {-700.0, -1.0, 0.0, 3.0, 900.0}) CHECK_EQ(pan_view(v, 0, dy, 4256, 1000, 2000, 1200).centre_y, 500.0);

    ViewState fitted;
    fitted.centre_x = 7, fitted.centre_y = 9;
    r = pan_view(fitted, 15, 20, 4256, 2848, 2000, 1200);
    CHECK(!r.one_to_one);
    CHECK_EQ(r.centre_x, 7.0);
    CHECK_EQ(r.centre_y, 9.0);

    // P8-R9: the image point under a canvas device position.
    const auto close_to = [](const std::optional<ImagePoint>& p, double x, double y) {
        return p && std::abs(p->x - x) <= 1e-6 && std::abs(p->y - y) <= 1e-6;
    };
    const ViewState f;   // fitted
    CHECK(close_to(image_at(f, 1000, 600, 4256, 2848, 2000, 1200), 2128, 1424));
    CHECK(!image_at(f, 5, 600, 4256, 2848, 2000, 1200));    // the letterbox (fit_view's ox < 0)
    CHECK(!image_at(f, 1000, 600, 0, 2848, 2000, 1200));    // no image
    // The fit inset (P8-R4, 13 device px): the canvas centre is still the image centre; a point in the band above the
    // photo, on the image without the inset, is off it.
    CHECK(close_to(image_at(f, 1000, 600, 4256, 2848, 2000, 1200, 13), 2128, 1424));
    CHECK(image_at(f, 1000, 5, 4256, 2848, 2000, 1200).has_value());
    CHECK(!image_at(f, 1000, 5, 4256, 2848, 2000, 1200, 13));
    ViewState hundred;
    hundred.one_to_one = true;
    hundred.centre_x = 2128, hundred.centre_y = 1424;
    CHECK(close_to(image_at(hundred, 0, 0, 4256, 2848, 2000, 1200), 1128, 824));
    CHECK(close_to(image_at(hundred, 1000, 600, 4256, 2848, 2000, 1200), 2128, 1424));
    // Round trip: a fitted point clicked, then 100 % around it: the canvas centre shows it again.
    const std::optional<ImagePoint> pressed = image_at(f, 700, 400, 4256, 2848, 2000, 1200);
    CHECK(pressed.has_value());
    if (pressed) {
        const ViewState z = centre_on(f, pressed->x, pressed->y, 4256, 2848, 2000, 1200);
        const std::optional<ImagePoint> back = image_at(z, 1000, 600, 4256, 2848, 2000, 1200);
        CHECK(back && std::abs(back->x - pressed->x) <= 1 && std::abs(back->y - pressed->y) <= 1);
    }
    // An edge point, image (10, 10): found where the fitted view draws it; 100 % around it is clamped to (1000, 600).
    const otaru::display::CanvasView fv = otaru::display::fit_view(4256, 2848, 2000, 1200);
    const std::optional<ImagePoint> edge =
        image_at(f, (10 - fv.ox) / fv.scale, (10 - fv.oy) / fv.scale, 4256, 2848, 2000, 1200);
    CHECK(close_to(edge, 10, 10));
    if (edge) {
        const ViewState z = centre_on(f, edge->x, edge->y, 4256, 2848, 2000, 1200);
        CHECK_EQ(z.centre_x, 1000.0);
        CHECK_EQ(z.centre_y, 600.0);
    }
    // P8-R20 (Lightroom): click to zoom keeps the pressed image point under the mouse. Fitted with the fit inset the
    // app draws with (13 device px, pre-flight F21): q = (700, 400) shows P; 100 % anchored there shows P at q again,
    // the centre P - q + canvas / 2 (no clamp there).
    const std::optional<ImagePoint> P = image_at(f, 700, 400, 4256, 2848, 2000, 1200, 13);
    CHECK(P.has_value());
    if (P) {
        const ViewState a = anchor_on(fit, P->x, P->y, 700, 400, 4256, 2848, 2000, 1200);   // fitted, bypass on
        CHECK(a.one_to_one && a.bypass);   // other fields kept
        CHECK(close_to(image_at(a, 700, 400, 4256, 2848, 2000, 1200), P->x, P->y));
        CHECK(std::abs(a.centre_x - (P->x - 700 + 1000)) <= 1e-6);
        CHECK(std::abs(a.centre_y - (P->y - 400 + 600)) <= 1e-6);
        CHECK(std::abs(a.centre_x - P->x) > 1 && std::abs(a.centre_y - P->y) > 1);   // not centre_on's
    }
    // Pressed at the canvas centre: the same view as centre_on.
    const std::optional<ImagePoint> mid = image_at(f, 1000, 600, 4256, 2848, 2000, 1200, 13);
    CHECK(mid.has_value());
    if (mid) {
        const ViewState a = anchor_on(f, mid->x, mid->y, 1000, 600, 4256, 2848, 2000, 1200);
        const ViewState z = centre_on(f, mid->x, mid->y, 4256, 2848, 2000, 1200);
        CHECK(std::abs(a.centre_x - z.centre_x) <= 1e-6 && std::abs(a.centre_y - z.centre_y) <= 1e-6);
    }
    // The edge point, image (10, 10), where the inset fit draws it (about (126.9, 17.1)): anchored, the centre would be
    // about (883.1, 592.9), off the image's end on both axes, so it is clamped to (1000, 600) as centre_on's.
    const otaru::display::CanvasView iv = otaru::display::fit_view(4256, 2848, 2000, 1200, 13);
    const double ex = (10 - iv.ox) / iv.scale, ey = (10 - iv.oy) / iv.scale;
    const std::optional<ImagePoint> edge13 = image_at(f, ex, ey, 4256, 2848, 2000, 1200, 13);
    CHECK(close_to(edge13, 10, 10));
    if (edge13) {
        CHECK(10 - ex + 1000 < 1000 && 10 - ey + 600 < 600);   // the unclamped centre is off on both axes
        const ViewState a = anchor_on(f, edge13->x, edge13->y, ex, ey, 4256, 2848, 2000, 1200);
        CHECK_EQ(a.centre_x, 1000.0);
        CHECK_EQ(a.centre_y, 600.0);
        const ViewState z = centre_on(f, edge13->x, edge13->y, 4256, 2848, 2000, 1200);
        CHECK(a.centre_x == z.centre_x && a.centre_y == z.centre_y);
    }

    // P8-R28: 300 % (zoom 3) shows the canvas / 3 image px around the centre, scale 1/3.
    const otaru::display::CanvasView z3 = otaru::display::one_to_one_view(4256, 2848, 2000, 1200, 2128, 1424, 3);
    CHECK(std::abs(z3.scale - 1.0 / 3) <= 1e-15);
    CHECK(std::abs(z3.ox - (2128 - 1000.0 / 3)) <= 1e-9);
    CHECK(std::abs(z3.oy - (1424 - 200)) <= 1e-9);
    ViewState f3;   // fitted, the click zoom 300 %
    CHECK(f3.zoom == 1);   // 100 % unless chosen
    f3.zoom = 3;
    if (P) {   // click zoom from fitted: P stays under q = (700, 400)
        const ViewState a = anchor_on(f3, P->x, P->y, 700, 400, 4256, 2848, 2000, 1200);
        CHECK(a.one_to_one && a.zoom == 3);
        CHECK(close_to(image_at(a, 700, 400, 4256, 2848, 2000, 1200), P->x, P->y));
        const double cx = P->x - (700 - 1000) / 3.0, cy = P->y - (400 - 600) / 3.0;
        CHECK(std::abs(a.centre_x - cx) <= 1e-6 && std::abs(a.centre_y - cy) <= 1e-6);
        CHECK(cx - 1000.0 / 3 > 0 && cx + 1000.0 / 3 < 4256 && cy - 200 > 0 && cy + 200 < 2848);   // inside the clamp
    }
    ViewState v3;
    v3.one_to_one = true;
    v3.zoom = 3;
    v3.centre_x = 2128, v3.centre_y = 1424;
    const ViewState p3 = pan_view(v3, 30, 0, 4256, 2848, 2000, 1200);   // 30 device px: 10 image px
    CHECK(p3.zoom == 3 && std::abs(p3.centre_x - 2118) <= 1e-9 && std::abs(p3.centre_y - 1424) <= 1e-9);
    const ImageRect r3 = visible_rect(v3, 4256, 2848, 2000, 1200);
    CHECK(std::abs(r3.x - (2128 - 1000.0 / 3)) <= 1e-9 && std::abs(r3.y - 1224) <= 1e-9);
    CHECK(std::abs(r3.w - 2000.0 / 3) <= 1e-9 && std::abs(r3.h - 400) <= 1e-9);
    const ViewState e3 = centre_on(f3, 10, 10, 4256, 2848, 2000, 1200);   // the top-left end at 300 %
    CHECK(e3.zoom == 3 && std::abs(e3.centre_x - 1000.0 / 3) <= 1e-9 && std::abs(e3.centre_y - 200) <= 1e-9);

    // 12.7's cursor table: fitted, the magnifier over the image and the arrow off it; at 100 % the hand, closed while
    // dragging.
    CHECK(canvas_cursor(false, true, false) == CanvasCursor::ZoomIn);
    CHECK(canvas_cursor(false, false, false) == CanvasCursor::Arrow);
    for (bool over : {false, true}) {
        CHECK(canvas_cursor(true, over, false) == CanvasCursor::OpenHand);
        CHECK(canvas_cursor(true, over, true) == CanvasCursor::ClosedHand);
    }
    // Task 7 fix round 1: the lens centre is the centre of the device pixel Qt's hot spot (qRound(8 x dpr), 8 logical)
    // names, at 100, 125, 150 and 200 %.
    for (double dpr : {1.0, 1.25, 1.5, 2.0}) {
        const int qt_hot = int(8 * dpr + 0.5);
        CHECK(std::abs(zoom_lens_centre(dpr) * dpr - (qt_hot + 0.5)) <= 1e-9);
    }

    // Plan 12 task 9 (P12-R7), pick_maps_through_zoom: the render pixel under a click. The same photo point under the click
    // reads the same pixel fitted, at 100 % and at 300 % on a panned view; a half-size preview render reads half the pixel.
    {
        const int iw = 4256, ih = 2848, cw = 2000, ch = 1200;
        ViewState z3;
        z3.one_to_one = true, z3.zoom = 3;
        z3 = centre_on(z3, 1500, 900, iw, ih, cw, ch);   // panned off the middle
        ViewState one100;
        one100.one_to_one = true;
        const ViewState z1 = anchor_on(one100, 3000, 2000, 1000, 600, iw, ih, cw, ch);
        for (const ViewState& v : {fit, z1, z3}) {
            const std::optional<ImagePoint> at = image_at(v, 1000, 600, iw, ih, cw, ch, 13);
            CHECK(at.has_value());
            if (!at) continue;
            const std::optional<PickPixel> full = pick_pixel(v, 1000, 600, iw, ih, cw, ch, 13, iw, ih);
            CHECK(full && full->x == int(std::floor(at->x)) && full->y == int(std::floor(at->y)));
            const std::optional<PickPixel> half = pick_pixel(v, 1000, 600, iw, ih, cw, ch, 13, iw / 2, ih / 2);
            CHECK(half && half->x == int(std::floor(at->x / 2)) && half->y == int(std::floor(at->y / 2)));
        }
        // 300 %: one image pixel is three device px, so two clicks 2 device px apart read the same pixel, 3 apart the next
        const std::optional<PickPixel> a = pick_pixel(z3, 1000, 600, iw, ih, cw, ch, 0, iw, ih);
        const std::optional<PickPixel> b = pick_pixel(z3, 1000 + 3, 600, iw, ih, cw, ch, 0, iw, ih);
        CHECK(a && b && b->x == a->x + 1 && b->y == a->y);
        // nothing where the canvas shows no image (the letterbox, the inset's band), and the last pixel stays inside
        CHECK(!pick_pixel(fit, 5, 600, iw, ih, cw, ch, 0, iw, ih));
        CHECK(!pick_pixel(fit, 1000, 5, iw, ih, cw, ch, 13, iw, ih));
        CHECK(!pick_pixel(fit, 1000, 600, iw, ih, cw, ch, 0, 0, 100));
        const std::optional<PickPixel> edge = pick_pixel(z3, 1999, 1199, iw, ih, cw, ch, 0, iw / 2, ih / 2);
        CHECK(edge && edge->x < iw / 2 && edge->y < ih / 2);
    }
    return check_result();
}
