// Composition guides and aspect rectangles (plan 11 task 9, P11-R14, spec 14 M7c): pure geometry in image pixels.
#include <algorithm>
#include <cmath>
#include <vector>

#include "app/guides.hpp"
#include "app/marks.hpp"
#include "check.hpp"

using namespace otaru::app;

namespace {

constexpr double kTol = 1e-9;
const double kPhi = (1 + std::sqrt(5.0)) / 2;

// The segment (x0, y0)-(x1, y1) (either direction) is in the list within tol.
bool has(const std::vector<Segment>& s, double x0, double y0, double x1, double y1, double tol = kTol) {
    return std::any_of(s.begin(), s.end(), [&](const Segment& g) {
        const auto close = [&](double a, double b) { return std::abs(a - b) <= tol; };
        return (close(g.x0, x0) && close(g.y0, y0) && close(g.x1, x1) && close(g.y1, y1)) ||
               (close(g.x0, x1) && close(g.y0, y1) && close(g.x1, x0) && close(g.y1, y0));
    });
}

// The distance from (x, y) to the polyline of s.
double distance_to(const std::vector<Segment>& s, double x, double y) {
    double best = 1e300;
    for (const Segment& g : s) {
        const double dx = g.x1 - g.x0, dy = g.y1 - g.y0, len2 = dx * dx + dy * dy;
        const double t = len2 > 0 ? std::clamp(((x - g.x0) * dx + (y - g.y0) * dy) / len2, 0.0, 1.0) : 0;
        best = std::min(best, std::hypot(x - (g.x0 + t * dx), y - (g.y0 + t * dy)));
    }
    return best;
}

void test_thirds_golden() {
    const Rect r{0, 0, 3000, 2000};
    const auto t = guide_segments(Guide::Thirds, 0, 4, r);
    CHECK_EQ(t.size(), size_t(4));
    CHECK(has(t, 1000, 0, 1000, 2000) && has(t, 2000, 0, 2000, 2000));
    CHECK(has(t, 0, 2000.0 / 3, 3000, 2000.0 / 3) && has(t, 0, 4000.0 / 3, 3000, 4000.0 / 3));
    const double lo = 1 / (kPhi * kPhi), hi = 1 / kPhi;   // 0.381966..., 0.618034...
    CHECK_NEAR(lo, 0.381966011250105, 1e-12);
    const auto g = guide_segments(Guide::GoldenRatio, 0, 4, r);
    CHECK_EQ(g.size(), size_t(4));
    CHECK(has(g, 3000 * lo, 0, 3000 * lo, 2000) && has(g, 3000 * hi, 0, 3000 * hi, 2000));
    CHECK(has(g, 0, 2000 * lo, 3000, 2000 * lo) && has(g, 0, 2000 * hi, 3000, 2000 * hi));
    // inside an offset rectangle (a crop or an aspect frame)
    const auto o = guide_segments(Guide::Thirds, 0, 4, Rect{100, 50, 400, 350});
    CHECK(has(o, 200, 50, 200, 350) && has(o, 300, 50, 300, 350) && has(o, 100, 150, 400, 150) && has(o, 100, 250, 400, 250));
    CHECK(guide_segments(Guide::Off, 0, 4, r).empty());
}

// The spiral's segments: the arcs' polyline, the same again one unit inside it, then the straight lines.
constexpr size_t kArcs = size_t(kSpiralSegmentsPerCopy);
std::vector<Segment> part(const std::vector<Segment>& s, size_t from, size_t to) {
    if (s.size() < to) return {};
    return {s.begin() + std::ptrdiff_t(from), s.begin() + std::ptrdiff_t(to)};
}

void test_spiral() {
    // plan 25a (P25a-R2): the true phi spiral, uniform scale, the largest fit inside the box, centred; plan 34: the arcs twice
    // (the second one unit inside: twice as thick) and the straight lines of the squares
    const Rect r{0, 0, 3000, 2000};
    const auto all = guide_segments(Guide::GoldenSpiral, 0, 4, r);
    CHECK_EQ(all.size(), size_t(kSpiralSegments));
    const auto s = part(all, 0, kArcs), in = part(all, kArcs, 2 * kArcs), lines = part(all, 2 * kArcs, all.size());
    CHECK_EQ(lines.size(), size_t(4 + kSpiralArcs));
    const double side = 3000 / kPhi, y0 = (2000 - side) / 2;   // the phi rectangle 3000 x 1854.1, a gap of 72.95 above and below
    CHECK_NEAR(y0, 72.949, 1e-3);
    for (size_t i = 0; i < s.size(); ++i) {   // one polyline, inside the phi rectangle
        if (i) CHECK(std::abs(s[i].x0 - s[i - 1].x1) <= 1e-6 && std::abs(s[i].y0 - s[i - 1].y1) <= 1e-6);
        if (i) CHECK(std::abs(in[i].x0 - in[i - 1].x1) <= 1e-6 && std::abs(in[i].y0 - in[i - 1].y1) <= 1e-6);
    }
    for (const Segment& g : all) {
        for (const double x : {g.x0, g.x1}) CHECK(x >= -1e-6 && x <= 3000 + 1e-6);
        for (const double y : {g.y0, g.y1}) CHECK(y >= y0 - 1e-6 && y <= y0 + side + 1e-6);
    }
    const auto passes = [&](const std::vector<Segment>& v, double x, double y) { return distance_to(v, x, y) <= 1e-6 * 3000; };
    CHECK(passes(s, 0, y0 + side));              // the first arc starts at the phi rectangle's bottom-left corner
    CHECK(passes(s, side, y0));                  // and ends at the first square's top-right corner
    CHECK(passes(s, 3000, y0 + side / kPhi));    // the second ends on the right side
    // the first arc is a quarter circle (uniform scale) about (side, y0 + side); the inner copy is 1 unit (and 3 with unit 3) inside
    const auto in3 = part(guide_segments(Guide::GoldenSpiral, 0, 4, r, 3), kArcs, 2 * kArcs);
    for (int i = 0; i < kSpiralArcSteps[0]; ++i) {
        CHECK_NEAR(std::hypot(s[i].x1 - side, s[i].y1 - (y0 + side)), side, 1e-9 * side);
        CHECK_NEAR(std::hypot(in[i].x1 - side, in[i].y1 - (y0 + side)), side - 1, 1e-9 * side);
        CHECK_NEAR(std::hypot(in3[i].x1 - side, in3[i].y1 - (y0 + side)), side - 3, 1e-9 * side);
    }
    // the lines: the outer frame, then each square's dividing line; every arc's two ends lie on them
    CHECK(has(lines, 0, y0, 3000, y0, 1e-6) && has(lines, 3000, y0, 3000, y0 + side, 1e-6));
    CHECK(has(lines, 3000, y0 + side, 0, y0 + side, 1e-6) && has(lines, 0, y0 + side, 0, y0, 1e-6));
    CHECK(has(lines, side, y0, side, y0 + side, 1e-6));                                 // the first square's right side
    CHECK(has(lines, side, y0 + side / kPhi, 3000, y0 + side / kPhi, 1e-6));            // the second square's bottom
    for (size_t k = 0, at = 0; k < kSpiralArcs; at += size_t(kSpiralArcSteps[k]), ++k) {
        const Segment& a = s[at];
        const Segment& b = s[at + size_t(kSpiralArcSteps[k]) - 1];
        CHECK(distance_to(lines, a.x0, a.y0) <= 1e-6 && distance_to(lines, b.x1, b.y1) <= 1e-6);
    }
    const auto same_as = [](const std::vector<Segment>& a, const std::vector<Segment>& b, auto map) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            const auto p = map(b[i].x0, b[i].y0), q = map(b[i].x1, b[i].y1);
            if (std::abs(a[i].x0 - p.first) + std::abs(a[i].y0 - p.second) + std::abs(a[i].x1 - q.first) + std::abs(a[i].y1 - q.second) > 1e-6)
                return false;
        }
        return true;
    };
    // turn 1: top and bottom swapped; 2: left and right; 3: both (about the box's middle)
    CHECK(same_as(guide_segments(Guide::GoldenSpiral, 1, 4, r), all, [](double x, double y) { return std::pair{x, 2000 - y}; }));
    CHECK(same_as(guide_segments(Guide::GoldenSpiral, 2, 4, r), all, [](double x, double y) { return std::pair{3000 - x, y}; }));
    CHECK(same_as(guide_segments(Guide::GoldenSpiral, 3, 4, r), all, [](double x, double y) { return std::pair{3000 - x, 2000 - y}; }));
    // a portrait rectangle: turn 0 is the landscape one mirrored in the main diagonal (x and y swapped): upright, 1 : phi
    const Rect up{0, 0, 2000, 3000};
    const auto portrait = guide_segments(Guide::GoldenSpiral, 0, 4, up);
    CHECK(same_as(portrait, all, [](double x, double y) { return std::pair{y, x}; }));
    // turns 4..7: the other orientation (upright in the landscape box: 2000 high, centred across)
    const auto other = guide_segments(Guide::GoldenSpiral, 4, 4, r);
    const double qw = 2000 / kPhi, x0 = (3000 - qw) / 2;   // 1236.07 wide at 881.97
    for (const Segment& g : other) CHECK(g.x0 >= x0 - 1e-6 && g.x0 <= x0 + qw + 1e-6);
    if (!other.empty()) CHECK(std::abs(other[0].x0 - (x0 + qw)) < 1e-6 && std::abs(other[0].y0) < 1e-6);   // starts top right
    // a square box takes the landscape spiral; an offset portrait box: inside, centred
    const auto square = guide_segments(Guide::GoldenSpiral, 0, 4, Rect{0, 0, 1000, 1000});
    if (!square.empty()) CHECK(std::abs(square[0].x0) < 1e-6 && std::abs(square[0].y0 - (500 + 500 / kPhi)) < 1e-6);
    const Rect o{100, 50, 1100, 2050};   // 1000 x 2000: upright, 1000 wide, 1618 high, centred in y
    const auto p = guide_segments(Guide::GoldenSpiral, 0, 4, o);
    const double ph = 1000 * kPhi, py = 50 + (2000 - ph) / 2;
    CHECK(passes(p, 1100, py) && passes(p, 100, py + 1000));
    // all eight turns are distinct, inside the box, within the cap
    for (int t = 0; t < 8; ++t) {
        const auto k = guide_segments(Guide::GoldenSpiral, t, 4, r);
        CHECK(k.size() <= 256);
        for (const Segment& g : k) CHECK(g.x0 >= -1e-6 && g.x0 <= 3000 + 1e-6 && g.y0 >= -1e-6 && g.y0 <= 2000 + 1e-6);
        for (int u = t + 1; u < 8; ++u) {
            const auto l = guide_segments(Guide::GoldenSpiral, u, 4, r);
            bool same = true;
            for (size_t i = 0; i < k.size() && same; ++i) same = std::abs(k[i].x0 - l[i].x0) + std::abs(k[i].y0 - l[i].y0) < 1e-6;
            CHECK(!same);
        }
    }
}

void test_diagonal_harmonic_grid_centre() {
    const Rect r{0, 0, 3000, 2000};
    const auto d = guide_segments(Guide::Diagonal, 0, 4, r);   // 45 degrees from each corner for min(w, h) = 2000
    CHECK_EQ(d.size(), size_t(4));
    CHECK(has(d, 0, 0, 2000, 2000) && has(d, 3000, 0, 1000, 2000) && has(d, 0, 2000, 2000, 0) && has(d, 3000, 2000, 1000, 0));
    for (const int turn : {0, 1}) {
        const auto h = guide_segments(Guide::Harmonic, turn, 4, r);
        CHECK_EQ(h.size(), size_t(3));
        // the diagonal: top-left to bottom-right (turn 0) or top-right to bottom-left (turn 1)
        CHECK(turn ? has(h, 3000, 0, 0, 2000) : has(h, 0, 0, 3000, 2000));
        const Segment dg = turn ? Segment{3000, 0, 0, 2000} : Segment{0, 0, 3000, 2000};
        // the two other segments: perpendicular to the diagonal, from a free corner onto the diagonal
        int perpendicular = 0;
        for (const Segment& s : h) {
            const double dx = s.x1 - s.x0, dy = s.y1 - s.y0;
            if (std::abs(dx * (dg.x1 - dg.x0) + dy * (dg.y1 - dg.y0)) > 1e-6) continue;
            ++perpendicular;
            const bool from_corner = (s.x0 == 0 || s.x0 == 3000) && (s.y0 == 0 || s.y0 == 2000);
            CHECK(from_corner);
            CHECK_NEAR(distance_to({dg}, s.x1, s.y1), 0, 1e-9);   // its foot lies on the diagonal
        }
        CHECK_EQ(perpendicular, 2);
    }
    const auto g4 = guide_segments(Guide::Grid, 0, 4, r);   // 3 + 3 lines at the quarters
    CHECK_EQ(g4.size(), size_t(6));
    CHECK(has(g4, 750, 0, 750, 2000) && has(g4, 1500, 0, 1500, 2000) && has(g4, 2250, 0, 2250, 2000));
    CHECK(has(g4, 0, 500, 3000, 500) && has(g4, 0, 1000, 3000, 1000) && has(g4, 0, 1500, 3000, 1500));
    for (const int n : {6, 8, 12}) CHECK_EQ(guide_segments(Guide::Grid, 0, n, r).size(), size_t(2 * (n - 1)));
    const auto c = guide_segments(Guide::Centre, 0, 4, r);   // plan 25a (P25a-R3): a full cross through the middle, edge to edge
    CHECK_EQ(c.size(), size_t(2));
    CHECK(has(c, 0, 1000, 3000, 1000) && has(c, 1500, 0, 1500, 2000));
}

// plan 34: O's order (the spiral three times: as it is, top and bottom swapped, left and right swapped)
void test_next_overlay() {
    Guide g = Guide::Off;
    int turn = 1;   // left by the harmonic triangles: the spiral is entered at 0
    const std::pair<Guide, int> want[] = {{Guide::Thirds, 1},       {Guide::GoldenRatio, 1},  {Guide::GoldenSpiral, 0},
                                          {Guide::GoldenSpiral, 1}, {Guide::GoldenSpiral, 2}, {Guide::Diagonal, 2},
                                          {Guide::Harmonic, 2},     {Guide::Grid, 2},         {Guide::Centre, 2},
                                          {Guide::Off, 2},          {Guide::Thirds, 2}};
    for (const auto& [guide, t] : want) {
        next_overlay(g, turn);
        CHECK(g == guide && turn == t);
    }
    for (int t = 2; t < 8; ++t) {   // turned there with Shift+O: the next O leaves the spiral
        Guide s = Guide::GoldenSpiral;
        int at = t;
        next_overlay(s, at);
        CHECK(s == Guide::Diagonal && at == t);
    }
}

void test_aspect() {
    // 2.39 on a 3:2 photo: bands above and below of (1 - 1.5 / 2.39) / 2 of the height each
    const Rect a = aspect_rect(2.39, 3000, 2000);
    CHECK_NEAR(a.y0, 2000 * (1 - 1.5 / 2.39) / 2, 1e-9);
    CHECK_NEAR(a.y1, 2000 - a.y0, 1e-9);
    CHECK_EQ(a.x0, 0.0);
    CHECK_EQ(a.x1, 3000.0);
    // a portrait photo: the same bands on x (turned)
    const Rect p = aspect_rect(2.39, 2000, 3000);
    CHECK_NEAR(p.x0, 2000 * (1 - 1.5 / 2.39) / 2, 1e-9);
    CHECK_NEAR(p.x1, 2000 - p.x0, 1e-9);
    CHECK_EQ(p.y0, 0.0);
    CHECK_EQ(p.y1, 3000.0);
    // narrower than the photo: bars at the sides (1:1, 4:5; 3:2 on a 3:2 photo is the whole frame)
    const Rect sq = aspect_rect(1.0, 3000, 2000);
    CHECK_NEAR(sq.x0, 500, 1e-9);
    CHECK_NEAR(sq.x1, 2500, 1e-9);
    CHECK_EQ(sq.y0, 0.0);
    const Rect f = aspect_rect(1.25, 3000, 2000);   // 4:5: 2500 x 2000
    CHECK_NEAR(f.x1 - f.x0, 2500, 1e-9);
    const Rect full = aspect_rect(1.5, 3000, 2000);
    CHECK_NEAR(full.x0, 0, 1e-9);
    CHECK_NEAR(full.y0, 0, 1e-9);
    CHECK_NEAR(full.x1, 3000, 1e-9);
    CHECK_NEAR(full.y1, 2000, 1e-9);
    const Rect pf = aspect_rect(1.25, 2000, 3000);   // portrait 5:4 turned: 2000 x 2500 centred
    CHECK_NEAR(pf.y1 - pf.y0, 2500, 1e-9);
    CHECK_NEAR(pf.x1 - pf.x0, 2000, 1e-9);
}

// Plan 11 task 10 (Task 9 review M7): the menu's grid cells are the ones guide_segments draws (2..16 cells clamped), and the
// lines the canvas pass gets are guide_segments' inside the aspect frame, in premultiplied B8G8R8A8.
void test_menu_values() {
    const Rect r{0, 0, 3000, 2000};
    for (const int cells : kGridCells) CHECK_EQ(guide_segments(Guide::Grid, 0, cells, r).size(), size_t(2 * (cells - 1)));
    CHECK_EQ(guide_segments(Guide::Grid, 0, 1, r).size(), size_t(2));      // clamped to 2 cells
    CHECK_EQ(guide_segments(Guide::Grid, 0, 99, r).size(), size_t(2 * 15));   // clamped to 16 cells
    for (const double a : kAspects) CHECK(a >= 1 && a <= 4);   // --aspect's range, aspect_rect's "at least 1"
}

void test_premultiplied() {
    CHECK_EQ(premultiplied(0xFF8000, 0.5), 0x80804000u);   // alpha 127.5 -> 128, r 127.5 -> 128, g 64
    CHECK_EQ(premultiplied(0x123456, 1.0), 0xFF123456u);
    CHECK_EQ(premultiplied(0xFFFFFF, 0.0), 0u);
    CHECK_EQ(premultiplied(0, 0.75), 0xBF000000u);          // lround(191.25) = 191
}

void test_guide_marks() {
    using otaru::app::ViewMarks;
    using otaru::app::guide_marks;
    // nothing to draw: CanvasMarks{} (the marks_off path)
    {
        const auto m = guide_marks(ViewMarks{}, 3000, 2000);
        CHECK(!m.mask && m.segments.empty() && m.guide_colour == 0 && m.mask_colour == 0);
    }
    ViewMarks v;
    v.guide = Guide::Thirds;
    v.guide_rgb = 0x00FFFF;
    v.guide_opacity = 0.5;
    {
        const auto m = guide_marks(v, 3000, 2000);
        CHECK(!m.mask && m.segments.size() == 4);
        CHECK_EQ(m.guide_colour, premultiplied(0x00FFFF, 0.5));
        CHECK_NEAR(m.segments[0][0], 1000, 1e-3);   // x = 1/3 of the photo
    }
    v.aspect = 2.39;   // the lines go inside the frame; the outside is darkened
    v.aspect_opacity = 0.9;
    {
        const auto m = guide_marks(v, 3000, 2000);
        const Rect a = aspect_rect(2.39, 3000, 2000);
        CHECK(m.mask.has_value());
        CHECK_NEAR((*m.mask)[1], a.y0, 1e-9);
        CHECK_NEAR((*m.mask)[3], a.y1, 1e-9);
        CHECK_EQ(m.mask_colour, premultiplied(0, 0.9));
        CHECK_EQ(m.segments.size(), size_t(4));
        for (const auto& s : m.segments) CHECK(s[1] >= float(a.y0) - 1e-3f && s[3] <= float(a.y1) + 1e-3f);
        CHECK_NEAR(m.segments[2][1], a.y0 + (a.y1 - a.y0) / 3, 1e-2);   // a horizontal third of the frame
    }
    v.guide = Guide::Off;   // the frame alone: a mask, no lines, no line colour
    {
        const auto m = guide_marks(v, 3000, 2000);
        CHECK(m.mask.has_value() && m.segments.empty() && m.guide_colour == 0);
    }
    v.aspect = 1.0;   // a portrait photo's 1:1 takes the top and bottom (turned)
    {
        const auto m = guide_marks(v, 2000, 3000);
        CHECK(m.mask.has_value());
        CHECK_NEAR((*m.mask)[0], 0, 1e-9);
        CHECK_NEAR((*m.mask)[2], 2000, 1e-9);
        CHECK_NEAR((*m.mask)[1], 500, 1e-9);
        CHECK_NEAR((*m.mask)[3], 2500, 1e-9);
    }
}

// plan 24 task 7 F1: what the render thread draws while the mask tool's marks are set
void test_view_marks() {
    using otaru::app::MaskMarks;
    using otaru::app::view_marks;
    ViewMarks v;
    v.guide = Guide::Thirds;
    v.guide_rgb = 0x00FFFF;
    v.guide_opacity = 0.5;
    int dummy = 0;
    const auto* buf = reinterpret_cast<const otaru::gpu::Buffer*>(&dummy);   // only stored in the result
    // no mask tool: guide_marks, no overlay
    {
        const auto m = view_marks(v, 3000, 2000, 1, buf, 300, 200);
        CHECK(m.segments.size() == 4 && !m.overlay_m && m.guide_colour == premultiplied(0x00FFFF, 0.5));
    }
    // the mask tool: no guide lines; its segments alone, opaque in the guide's colour
    v.mask_marks = MaskMarks{false, {{1, 2, 3, 4}, {5, 6, 7, 8}}};
    {
        const auto m = view_marks(v, 3000, 2000, 1, buf, 300, 200);
        CHECK(m.segments.size() == 2 && m.segments[1][3] == 8);
        CHECK_EQ(m.guide_colour, premultiplied(0x00FFFF, 1.0));
        CHECK(!m.overlay_m && m.overlay_opacity == 0);   // the overlay is off
    }
    {   // the overlay on: the buffer and its size, the red of P24-R13; no buffer: none
        v.mask_marks->overlay = true;
        const auto m = view_marks(v, 3000, 2000, 1, buf, 300, 200);
        CHECK(m.overlay_m == buf && m.overlay_w == 300 && m.overlay_h == 200 && m.overlay_opacity == otaru::app::kMaskOverlayOpacity);
        CHECK(m.overlay_rgb == otaru::app::kMaskOverlayRgb);
        CHECK(!view_marks(v, 3000, 2000, 1).overlay_m);
    }
    // handles false (the embedded JPEG): no segments; no guides either
    {
        const auto m = view_marks(v, 3000, 2000, 1, nullptr, 0, 0, false);
        CHECK(m.segments.empty() && m.guide_colour == 0);
    }
    // more than kMaxSegments: the extra are dropped, the call does not throw (the draw would)
    v.mask_marks->segments.assign(300, {0, 0, 1, 1});
    CHECK(view_marks(v, 3000, 2000, 1).segments.size() == otaru::display::kMaxSegments);
    // with the aspect frame's mask and a crop box's lines the room is what is left
    v.aspect = 2.39;
    v.guide = Guide::Off;
    CHECK(view_marks(v, 3000, 2000, 1).segments.size() == otaru::display::kMaxSegments);
    v.mask_marks->segments.assign(10, {0, 0, 1, 1});
    CHECK(view_marks(v, 3000, 2000, 1).segments.size() == 10);
}

// The split's columns (Task 9 review M7): the middle inside the canvas, at or past its left edge (sx <= 0: the whole canvas is
// the shown picture, no line), at or past its right edge (sx >= cw: the whole canvas is the before picture, no line and no cover).
void test_split_plan() {
    const auto same = [](const SplitPlan& p, int line, int left, int right, bool cover) {
        return p.split_x == line && p.left_end == left && p.right_start == right && p.cover == cover;
    };
    // fitted: a 3000-wide photo at scale 4.0 in a 750-wide canvas: the middle is column 375
    CHECK(same(split_plan(3000, 4.0, 0, 750), 375, 375, 375, true));
    // magnified x2 (scale 0.5), the view's left edge at image x 0: the middle is column 3000 of 1800 (all before); at x 1200
    // it is column 600
    CHECK(same(split_plan(3000, 0.5, 0, 1800), -1, 1800, 1800, false));
    CHECK(same(split_plan(3000, 0.5, 1200, 1800), 600, 600, 600, true));
    // the middle at column 0 exactly (sx = 0), and left of it: all shown, no line, the cover on
    CHECK(same(split_plan(3000, 1.0, 1500, 800), -1, 0, 0, true));
    CHECK(same(split_plan(3000, 1.0, 2000, 800), -1, 0, 0, true));
    // the middle at column cw exactly: all before
    CHECK(same(split_plan(3000, 1.0, 700, 800), -1, 800, 800, false));
    CHECK(same(split_plan(3000, 1.0, 1499, 800), 1, 1, 1, true));   // column 1: both sides drawn
}

}  // namespace

int main() {
    test_split_plan();
    test_thirds_golden();
    test_spiral();
    test_next_overlay();
    test_diagonal_harmonic_grid_centre();
    test_aspect();
    test_menu_values();
    test_premultiplied();
    test_guide_marks();
    test_view_marks();
    return check_result();
}
