// The Guided Upright tool's gestures (plan 21 task 5, P21-R8): pure maths in the turned frame's px, on and off a transform.
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

#include "app/guide_tool.hpp"
#include "check.hpp"

using otaru::GuideLine, otaru::Transform, otaru::Upright, otaru::Vec2, otaru::Mat3, otaru::Vec3;
using namespace otaru::app;

namespace {

constexpr int W = 3000, H = 2000;

Transform plain() { return Transform{}; }

Transform tilted() {   // a transform that acts: Vertical, Rotate and an offset, and Guided with two guides that solve
    Transform t;
    t.vertical = -35;
    t.rotate = 2.5;
    t.x_offset = 8;
    t.upright = Upright::Guided;
    t.guides = {{{0.30, 0.10}, {0.33, 0.90}}, {{0.70, 0.12}, {0.66, 0.88}}};
    return t;
}

Vec2 screen_of(const Transform& t, Vec2 share) {
    const Vec3 v = otaru::transform_matrix(t, W, H) * Vec3{share[0] * W, share[1] * H, 1};
    return {v[0] / v[2], v[1] / v[2]};
}

double worst(const Vec2& a, const Vec2& b) { return std::max(std::abs(a[0] - b[0]), std::abs(a[1] - b[1])); }

void test_from_drag() {
    for (const Transform& t : {plain(), tilted()}) {
        const Vec2 from{900, 300}, to{1000, 1600};
        const std::optional<GuideLine> g = guide_from_drag(from, to, t, W, H);
        CHECK(g.has_value());
        if (!g) continue;
        const double e0 = worst(screen_of(t, g->a), from), e1 = worst(screen_of(t, g->b), to);
        std::cout << "guide_round_trip: " << (t.acts() ? "transformed" : "plain") << " ends back at " << e0 << " / " << e1 << " px\n";
        CHECK(e0 < 1e-9 && e1 < 1e-9);
        for (const Vec2 p : {g->a, g->b})
            for (const double c : p) CHECK(c >= 0 && c <= 1);
    }
    CHECK(!guide_from_drag({1000, 1000}, {1000, 1000}, plain(), W, H));    // a click
    CHECK(!guide_from_drag({1000, 1000}, {1030, 1030}, plain(), W, H));    // 42 px: under 2 % of 3000
    CHECK(guide_from_drag({1000, 1000}, {1000, 1062}, plain(), W, H));      // 62 px: over it
    // a drag that leaves the picture is cut at the edge ALONG ITS OWN LINE (final review M3): the direction is the drawn one, not a per-axis clamp's
    const std::optional<GuideLine> out = guide_from_drag({500, 500}, {-400, 5000}, plain(), W, H);
    CHECK(out && std::abs(out->b[1] - 1) < 1e-12 && out->b[0] > 0 && out->b[0] < 1);
    if (out) CHECK(std::abs((out->b[0] - out->a[0]) * W / ((out->b[1] - out->a[1]) * H) - (-900.0 / 4500.0)) < 1e-9);   // dx / dy as drawn
    // a near-vertical guide drawn past the bottom edge stays near-vertical
    const std::optional<GuideLine> tall = guide_from_drag({1500, 200}, {1560, 5000}, plain(), W, H);
    CHECK(tall && std::abs(tall->b[1] - 1) < 1e-12 && std::abs((tall->b[0] - tall->a[0]) * W / ((tall->b[1] - tall->a[1]) * H) - 60.0 / 4800.0) < 1e-9);
    // a drag wholly in the empty area (the line misses the picture) makes no guide
    CHECK(!guide_from_drag({-500, -500}, {-100, -900}, plain(), W, H));
}

void test_hits() {
    for (const Transform& t : {plain(), tilted()}) {
        std::vector<GuideLine> gs = {{{0.2, 0.2}, {0.25, 0.8}}, {{0.7, 0.2}, {0.72, 0.8}}};
        if (t.acts()) gs = t.guides;
        for (size_t i = 0; i < gs.size(); ++i) {
            const Vec2 a = screen_of(t, gs[i].a), b = screen_of(t, gs[i].b), mid{(a[0] + b[0]) / 2, (a[1] + b[1]) / 2};
            CHECK(guide_hit(gs, t, W, H, {a[0] + 3, a[1] - 4}, 8).index == int(i) && guide_hit(gs, t, W, H, {a[0] + 3, a[1] - 4}, 8).hit == GuideHit::End0);
            CHECK(guide_hit(gs, t, W, H, {b[0] - 5, b[1] + 5}, 8).hit == GuideHit::End1);
            const GuideHitAt line = guide_hit(gs, t, W, H, mid, 8);
            CHECK(line.index == int(i) && line.hit == GuideHit::Line);
            CHECK(guide_hit(gs, t, W, H, {a[0] + 30, a[1] - 30}, 8).hit != GuideHit::End0);
        }
        CHECK(guide_hit(gs, t, W, H, {1500, 1000}, 8).hit == GuideHit::None);
        CHECK(guide_hit({}, t, W, H, {1500, 1000}, 8).hit == GuideHit::None);
    }
    // an end wins over a line that crosses its reach
    const std::vector<GuideLine> cross = {{{0.5, 0.2}, {0.5, 0.8}}, {{0.5, 0.5}, {0.9, 0.5}}};
    const GuideHitAt at_end = guide_hit(cross, plain(), W, H, {1500, 1000}, 8);
    CHECK(at_end.index == 1 && at_end.hit == GuideHit::End0);
}

void test_move() {
    const Transform t = tilted();
    const std::vector<GuideLine> gs = t.guides;
    const Vec2 to{1200, 1500};
    const std::vector<GuideLine> m = move_guide_end(gs, 1, GuideHit::End1, to, t, W, H);
    CHECK(m.size() == 2 && m[0] == gs[0] && m[1].a == gs[1].a && !(m[1].b == gs[1].b));
    CHECK(worst(screen_of(t, m[1].b), to) < 1e-9);
    const std::vector<GuideLine> n = move_guide_end(gs, 0, GuideHit::End0, to, t, W, H);
    CHECK(n[1] == gs[1] && n[0].b == gs[0].b && !(n[0].a == gs[0].a));
    CHECK(move_guide_end(gs, 0, GuideHit::Line, to, t, W, H) == gs);   // a line is not an end
    CHECK(move_guide_end(gs, 2, GuideHit::End0, to, t, W, H) == gs);   // no such guide
    CHECK(move_guide_end(gs, -1, GuideHit::End0, to, t, W, H) == gs);
    const std::vector<GuideLine> out = move_guide_end(gs, 0, GuideHit::End1, {-9000, 9000}, t, W, H);   // cut at the border
    for (const double c : out[0].b) CHECK(c >= 0 && c <= 1);
    CHECK(out[0].a == gs[0].a);
    // final review M3: the end moved into the empty area keeps the direction from the fixed end to the cursor
    const std::vector<GuideLine> vs = {{{0.5, 0.2}, {0.5, 0.6}}};
    const std::vector<GuideLine> down = move_guide_end(vs, 0, GuideHit::End1, {1500 + 60, 2000 + 2000}, plain(), W, H);   // past the bottom, 60 px right
    CHECK(down[0].a == vs[0].a && std::abs(down[0].b[1] - 1) < 1e-12 && down[0].b[0] > 0.5);   // y cut at the border, x moved by the same line (a per-axis clamp left it where it was drawn)
    CHECK(std::abs((down[0].b[0] - 0.5) * W / ((down[0].b[1] - 0.2) * H) - 60.0 / (4000.0 - 400.0)) < 1e-9);
}

void test_segments() {
    for (const Transform& t : {plain(), tilted()}) {
        std::vector<GuideLine> gs;
        for (size_t n = 0; n <= 4; ++n) {
            CHECK_EQ(guide_segments(gs, t, W, H, 1.0).size(), n * (1 + 2 * kGuideHandleSegments));
            gs.push_back({{0.1 + 0.2 * double(n), 0.2}, {0.15 + 0.2 * double(n), 0.8}});
        }
    }
    // the handles are 8 device px wide: a line's ends sit at the screen's T(end)
    const Transform t = tilted();
    const std::vector<Segment> s = guide_segments({t.guides[0]}, t, W, H, 2.0);
    const Vec2 a = screen_of(t, t.guides[0].a);
    CHECK(std::abs(s[0].x0 - a[0]) < 1e-9 && std::abs(s[0].y0 - a[1]) < 1e-9);
    CHECK(std::abs(s[1].x1 - s[1].x0 - 16) < 1e-9);   // unit 2: 8 device px = 16 frame px
    CHECK(guide_segments(t.guides, t, W, H, 1.0).size() <= 256);
}

}  // namespace

int main() {
    test_from_drag();
    test_hits();
    test_move();
    test_segments();
    return check_result();
}
