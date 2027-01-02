// app_view: panning the 100 % view (plan 7 task 3), the Navigator's visible rectangle and click (task 8, P7-R14), the
// image point under the mouse and the canvas cursor (plan 8 task 7, P8-R9), click to zoom anchored under the mouse
// (task 12, P8-R20), 300 % (plan 8 task 16, P8-R28). Pure: an image of 4256x2848 on a 2000x1200 canvas (device px).
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <optional>
#include <utility>

#include "app/marks.hpp"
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

    // Spec item 154: the menu's levels by their percent and back; under 100 % the photo is made smaller, and one the canvas is larger than is centred.
    for (const ZoomLevel& l : kZoomLevels) CHECK(zoom_percent(l.zoom) == l.percent && zoom_level(l.percent) == l.zoom);
    CHECK(std::size(kZoomLevels) == 12 && !zoom_level(250) && !zoom_level(0) && zoom_percent(0.456) == 46);
    {
        ViewState v;
        v.zoom = *zoom_level(6);
        v = centre_on(v, 100, 100, 4256, 2848, 2000, 1200);
        const otaru::display::CanvasView six = otaru::display::one_to_one_view(4256, 2848, 2000, 1200, v.centre_x, v.centre_y, v.zoom);
        CHECK(six.scale == 16 && six.ox == (4256 - 2000 * 16) / 2.0 && six.oy == (2848 - 1200 * 16) / 2.0);
        check_rect(visible_rect(v, 4256, 2848, 2000, 1200), 0, 0, 4256, 2848);
        const std::optional<ImagePoint> mid = image_at(v, 1000, 600, 4256, 2848, 2000, 1200);
        CHECK(mid && mid->x == 2128 && mid->y == 1424 && !image_at(v, 860, 600, 4256, 2848, 2000, 1200));   // 266 device px wide
    }
    // Fill: the picture covers the canvas on both axes and just fits on one, wider and higher than it, the centre kept and clamped.
    for (const auto& [w, h] : {std::pair{4256, 2848}, std::pair{2848, 4256}, std::pair{300, 200}}) {
        ViewState v;
        v.centre_x = w, v.centre_y = h / 2.0;
        v = fill_view(v, w, h, 2000, 1200);
        CHECK(v.one_to_one && v.fill && std::abs(std::min(w * v.zoom - 2000, h * v.zoom - 1200)) <= 1e-9);
        const ImageRect r = visible_rect(v, w, h, 2000, 1200);
        CHECK(std::abs(r.w * v.zoom - 2000) <= 1e-6 && std::abs(r.h * v.zoom - 1200) <= 1e-6 && r.x + r.w <= w + 1e-9);
        for (const auto& [x, y] : {std::pair{0, 0}, std::pair{1999, 1199}, std::pair{0, 1199}, std::pair{1999, 0}})
            CHECK(image_at(v, x, y, w, h, 2000, 1200).has_value());   // no letterbox at any corner
    }
    CHECK(!fill_view({}, 0, 0, 2000, 1200).one_to_one && !fill_view({}, 4256, 2848, 0, 0).one_to_one);
    // A drag is the full render only where the 3000 px preview would be enlarged.
    {
        ViewState v;
        CHECK(!drag_needs_full(v, 6000, 3000));   // fitted
        v.one_to_one = true;
        for (const auto& [zoom, full] : {std::pair{1.0 / 16, false}, std::pair{0.5, false}, std::pair{2.0 / 3, true}, std::pair{1.0, true}, std::pair{3.0, true}}) {
            v.zoom = zoom;
            CHECK(drag_needs_full(v, 6000, 3000) == full);
        }
    }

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
        // the RGB readout: the image pixels one device pixel covers: at 100 % the one under it, at 300 % too, fitted as many as the scale
        CHECK((pixels_in(0.25, 0.75, 4) == std::array{1, 3}));
        CHECK((pixels_in(0.30, 0.31, 10) == std::array{3, 4}));   // no centre inside: the pixel that holds it
        CHECK((pixels_in(0.999, 1.001, 10) == std::array{9, 10}));
        for (const ViewState& v : {z1, z3}) {
            const std::optional<ImagePoint> under = image_at(v, 1000.5, 600.5, iw, ih, cw, ch, 0);
            const std::optional<PictureArea> area = area_at(v, 1000.7, 600.2, iw, ih, cw, ch, 0);
            CHECK(under && area && (pixels_in(area->x0, area->x1, iw) == std::array{int(under->x), int(under->x) + 1}) &&
                  (pixels_in(area->y0, area->y1, ih) == std::array{int(under->y), int(under->y) + 1}));
        }
        const std::optional<PictureArea> wide = area_at(fit, 1000, 600, iw, ih, cw, ch, 13);
        const double scale = otaru::display::fit_view(iw, ih, cw, ch, 13).scale;
        CHECK(wide && std::abs((wide->x1 - wide->x0) * iw - scale) < 1e-9 && std::abs((wide->y1 - wide->y0) * ih - scale) < 1e-9);
        CHECK(!area_at(fit, 1000, 5, iw, ih, cw, ch, 13));
        const std::optional<PickPixel> edge = pick_pixel(z3, 1999, 1199, iw, ih, cw, ch, 0, iw / 2, ih / 2);
        CHECK(edge && edge->x < iw / 2 && edge->y < ih / 2);
    }
    // Image Wipe (owner 2027-01-01): the line goes with the hand, past the edge it comes in again with A and B changed, without a jump
    {
        const otaru::display::CanvasRect area{100, 50, 800, 400};
        const auto b_at = [&](const Wipe& w, double x, double y) {   // B's share of the pixel
            const std::array<float, 3> s = wipe_share(w, area);
            return std::clamp(s[0] * x + s[1] * y + s[2], 0.0, 1.0);
        };
        Wipe w;
        CHECK(b_at(w, 499, 200) == 0 && b_at(w, 501, 200) == 1);   // A left of the middle, B right of it
        w.pos = wipe_drag(w, 200, 999, area);                      // 200 px to the right, whatever up or down
        CHECK_EQ(w.pos, 0.75);
        CHECK(b_at(w, 699, 200) == 0 && b_at(w, 701, 200) == 1);
        w.pos = wipe_drag(w, 400, 0, area);                        // over the right edge: in again from the left, B before it
        CHECK_EQ(w.pos, 1.25);
        CHECK(b_at(w, 299, 200) == 1 && b_at(w, 301, 200) == 0);
        CHECK_EQ(wipe_drag(w, 1600, 0, area), 1.25);               // once round
        CHECK_EQ(wipe_drag(Wipe{WipeKind::Horizontal, 0.25}, -400, 0, area), 1.75);
        for (const WipeKind k : {WipeKind::Horizontal, WipeKind::Vertical, WipeKind::Diagonal, WipeKind::Mix})
            for (const double edge : {1.0, 2.0})   // the same picture on both sides of the turn
                for (const double x : {110.5, 480.5, 889.5})
                    for (const double y : {60.5, 250.5, 439.5})
                        CHECK(std::abs(b_at({k, edge - 1e-9}, x, y) - b_at({k, edge == 2 ? 0.0 : 1.0}, x, y)) < 1e-3);
        const Wipe down{WipeKind::Vertical, 0.5}, slant{WipeKind::Diagonal, 0.5}, mix{WipeKind::Mix, 0.25};
        CHECK(b_at(down, 300, 249) == 0 && b_at(down, 300, 251) == 1);
        CHECK_EQ(wipe_drag(down, 999, 100, area), 0.75);
        CHECK(b_at(slant, 300, 449 - 3) == 0 && b_at(slant, 300, 450 + 3) == 1 && b_at(slant, 503, 250) == 1 && b_at(slant, 497, 250) == 0);
        CHECK_EQ(b_at(mix, 300, 300), 0.75);
        // B of another shape is fitted for itself and the area holds both; zoomed, the same share of it is in the middle
        ViewState v;
        const otaru::display::CanvasRect both = wipe_area(v, 3000, 2000, 2000, 3000, 1200, 800, {});
        CHECK(both.x == 0 && both.y == 0 && both.w == 1200 && both.h == 800);
        v.one_to_one = true, v.centre_x = 750, v.centre_y = 1500;
        const ViewState bv = wipe_view(v, 3000, 2000, 2000, 3000);
        CHECK(bv.centre_x == 500 && bv.centre_y == 2250 && bv.zoom == v.zoom);
    }
    return check_result();
}
