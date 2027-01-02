// app_curve_edit (plan 11 task 5, P11-R6): the curve editor's gesture rules and readout, pure. SpektraLab's grab / press /
// drag / move rules on ChannelCurve, and the one promise the editor makes to the record: whatever the pointer does, the
// curve passes check_curves (a record that fails it is unreadable and never overwritten).
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "app/curve_edit.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr Vec2 kPlot{300, 300};

bool passes(const ChannelCurve& c) {
    CurveSet s;
    s.rgb = c;
    try {
        check_curves(s, "x");
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void test_press_point() {   // a press 10 px from (0.5, 0.7) takes that point
    ChannelCurve c;
    c.points = {{0, 0}, {0.5, 0.7}, {1, 1}};
    const std::optional<Press> p = press(c, {0.5, 0.7 + 10.0 / 300}, kPlot);
    CHECK(p && p->index == 1 && !p->added && c.points.size() == 3);
    CHECK(p && std::abs(p->offset[1] + 10.0 / 300) < 1e-12 && std::abs(p->offset[0]) < 1e-12);
}

void test_press_curve() {   // 5 px above the identity curve at x 0.4: a new point ON the curve, the curve unchanged
    ChannelCurve c;
    const ChannelCurve before = c;
    const std::optional<Press> p = press(c, {0.4, 0.4 + 5.0 / 300}, kPlot);
    CHECK(p && p->added && !p->bent && p->index == 1 && c.points.size() == 3);
    CHECK(c.points[1] == Vec2({0.4, 0.4}));
    for (const double x : {0.0, 0.1, 0.4, 0.77, 1.0}) CHECK(std::abs(evaluate(c, x) - evaluate(before, x)) < 1e-12);
}

void test_press_empty() {
    ChannelCurve c;
    CHECK(!press(c, {0.4, 1 + 30.0 / 300}, kPlot) && !press(c, {0.4, -30.0 / 300}, kPlot) && c.points.size() == 2);   // outside the plot
    const std::optional<Press> far = press(c, {0.4, 0.9}, kPlot);   // off the curve: the point stands there, the curve goes through it
    CHECK(far && far->added && c.points.size() == 3 && far->bent && c.points[1] == Vec2({0.4, 0.9}) && far->offset == Vec2({0, 0}));
    const std::optional<Press> same_x = press(c, {0.405, 0.3}, kPlot);   // under that point: it comes to the press
    CHECK(same_x && !same_x->added && same_x->bent && c.points.size() == 3 && c.points[1] == Vec2({0.4, 0.3}));
    c.points = {{0.2, 0}, {1, 1}};                                              // the black point moved in
    CHECK(!press(c, {0.1, 0.1}, kPlot));                                         // left of it: flat, no place
    CHECK(!press(c, {0.5, 0.5}, Vec2{0, 0}));                                    // a plot with no size
}

void test_drag_remove() {
    ChannelCurve c;
    c.points = {{0, 0}, {0.5, 0.5}, {1, 1}};
    CHECK(!drag(c, 1, {0.5, -0.25}) && c.points.size() == 2);   // an interior point 0.25 out: removed
    c.points = {{0, 0}, {0.5, 0.5}, {1, 1}};
    CHECK(drag(c, 1, {0.5, -0.15}) && c.points.size() == 3 && c.points[1][1] == 0);   // 0.15 out: held at the edge
    CHECK(drag(c, 0, {0.5, -0.25}) == std::optional<size_t>(0));   // an end: kept, clamped
    CHECK(c.points.size() == 3 && c.points[0][1] == 0 && std::abs(c.points[0][0] - (c.points[1][0] - 0.01)) < 1e-12);
    c.points = {{0, 0}, {0.5, 0.5}, {1, 1}};
    CHECK(drag(c, 2, {1.5, 1.5}) == std::optional<size_t>(2) && c.points[2] == Vec2({1, 1}));
}

void test_guard() {   // with points x 0.3, 0.5: dragging 0.5 to x 0.2 stops at 0.31
    ChannelCurve c;
    c.points = {{0, 0}, {0.3, 0.3}, {0.5, 0.5}, {1, 1}};
    CHECK(drag(c, 2, {0.2, 0.5}) == std::optional<size_t>(2));
    CHECK(std::abs(c.points[2][0] - 0.31) < 1e-12 && passes(c));
}

void test_cap() {   // 63 points 0.012 apart under x 0.75 and the end: a press on the curve at 0.87 adds no 65th
    ChannelCurve c;
    c.points.clear();
    for (int i = 0; i < 63; ++i) c.points.push_back({0.012 * i, 0.012 * i});
    c.points.push_back({1, 1});
    CHECK(c.points.size() == 64 && passes(c));
    CHECK(!press(c, {0.87, evaluate_points(c.points, 0.87)}, kPlot) && c.points.size() == 64);
}

void test_remove_point() {
    ChannelCurve c;
    c.points = {{0, 0}, {0.5, 0.5}, {1, 1}};
    CHECK(!remove_point(c, 0) && !remove_point(c, 2) && !remove_point(c, 3) && c.points.size() == 3);
    CHECK(remove_point(c, 1) && c.points.size() == 2);
}

void test_splits() {
    ParametricCurve p;
    set_split(p, 0, 0.9);
    CHECK(std::abs(p.shadow_split - 0.45) < 1e-12);   // 0.05 under the midtone split
    set_split(p, 2, 0.0);
    CHECK(std::abs(p.highlight_split - 0.55) < 1e-12);
    set_split(p, 1, 5);
    CHECK(std::abs(p.midtone_split - 0.50) < 1e-12);   // between 0.45 + 0.05 and 0.55 - 0.05
    set_split(p, 2, 5);
    CHECK(std::abs(p.highlight_split - 0.95) < 1e-12);
}

void test_readout() {
    CHECK(curve_readout(true, -2.3, -1.1) == L"In -2.30 · Out -1.10");
    CHECK(curve_readout(false, 128, 141) == L"In 128 · Out 141");
    CHECK(curve_readout(true, -0.001, 0) == L"In 0.00 · Out 0.00");
    set_language(Lang::Ko);
    CHECK(curve_readout(false, 1, 2) == L"입력 1 · 출력 2");
    set_language(Lang::En);
    CHECK(curve_readout_value(true, 0.5) == 0 && curve_readout_value(true, 1) == 8 && curve_readout_value(true, 0) == -8);
    CHECK(curve_readout_value(false, 0.5) == 128 && curve_readout_value(false, 1) == 255);
}

void test_ids() {
    CHECK(curve_control_id(false, CurveChannel::Red) == "tone_curve_red");
    CHECK(curve_control_id(true, CurveChannel::Rgb) == "scene_curve_rgb");
    CHECK(curve_control_id(false, CurveChannel::Blue) == "tone_curve_blue");
    for (const bool scene : {true, false})
        for (const CurveChannel ch : kCurveChannels) {
            const auto id = curve_id_of(curve_control_id(scene, ch));
            CHECK(id && id->scene == scene && id->channel == ch);
        }
    CHECK(!curve_id_of("tone_curve") && !curve_id_of("exposure_ev"));
}

// The promise: any pointer, any order, any amounts: the curve stays what check_curves accepts.
void test_extremes() {
    std::mt19937_64 rng(2026);
    std::uniform_real_distribution<double> any(-0.4, 1.4), unit(0, 1);
    for (int run = 0; run < 300; ++run) {
        ChannelCurve c;
        const Vec2 size{double(40 + rng() % 600), double(40 + rng() % 600)};
        std::optional<size_t> held;
        for (int step = 0; step < 400; ++step) {
            const int op = int(rng() % 6);
            if (op <= 1 || !held) {   // a press, anywhere, or on the curve
                const double x = unit(rng);
                const Vec2 at = op == 0 ? Vec2{x, unit(rng)} : Vec2{x, evaluate_points(c.points, x) + (unit(rng) - 0.5) * 0.1};
                const auto p = press(c, at, size);
                held = p ? std::optional<size_t>(p->index) : std::nullopt;
            } else if (op <= 3) {   // a drag, often far outside, often onto a neighbour
                const Vec2 u = rng() % 3 ? Vec2{any(rng), any(rng)} : c.points[*held];
                held = drag(c, *held, u);
            } else if (op == 4) {   // a second press on the point removes it
                if (remove_point(c, *held)) held.reset();
            } else {   // splits and amounts to anything
                for (int k = 0; k < 3; ++k) set_split(c.parametric, k, any(rng));
                c.parametric.highlights = std::round((unit(rng) * 200 - 100));
                c.parametric.shadows = rng() % 2 ? 100 : -100;
            }
            if (!passes(c)) {
                CHECK(passes(c));
                return;
            }
            if (held && *held >= c.points.size()) held.reset();
        }
    }
}

void test_scene_distribution() {
    AePreview p;   // two pixels: middle grey and 2 stops over, grey
    p.width = 2, p.height = 1;
    p.prophoto = {0.186, 0.186, 0.186, 0.744, 0.744, 0.744};   // a hair over, off the bins' edges
    const Vec3 y_row{0.2880748, 0.7118352, 0.0000899};
    const std::vector<float> h = scene_distribution(p, CurveSet{}, 0, y_row);
    CHECK(h.size() == size_t(kDistBins));
    CHECK(h[32] == 1.f && h[40] == 1.f);   // 0 stops -> bin 32; +2 stops -> bin 40 (16 stops over 64 bins: 4 per stop)
    float sum = 0;
    for (const float v : h) sum += v;
    CHECK(sum == 2.f);
    const std::vector<float> g = scene_distribution(p, CurveSet{}, 1, y_row);   // one stop brighter: both move up 4 bins
    CHECK(g[36] == 1.f && g[44] == 1.f);
    CHECK(scene_distribution(AePreview{}, CurveSet{}, 0, y_row).empty());
    CurveSet lifted;   // a curve that lifts every stop by one: the distribution moves too
    lifted.rgb.points = {{0, 0.0625}, {1, 1}};
    lifted.rgb.points[0] = {0, 0.0625};
    const std::vector<float> l = scene_distribution(p, lifted, 0, y_row);
    CHECK(l != h);
}

}  // namespace

int main() {
    test_press_point();
    test_press_curve();
    test_press_empty();
    test_drag_remove();
    test_guard();
    test_cap();
    test_remove_point();
    test_splits();
    test_readout();
    test_ids();
    test_extremes();
    test_scene_distribution();
    return check_result();
}
