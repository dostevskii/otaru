#include "app/guides.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace otaru::app {

namespace {

constexpr double kPi = std::numbers::pi;

using P = std::array<double, 2>;

// The segments of one rectangle's lines at the fractions fx (vertical lines) and fy (horizontal lines).
void lines_at(std::vector<Segment>& out, const Rect& r, const std::vector<double>& fx, const std::vector<double>& fy) {
    const double w = r.x1 - r.x0, h = r.y1 - r.y0;
    for (const double f : fx) out.push_back({r.x0 + f * w, r.y0, r.x0 + f * w, r.y1});
    for (const double f : fy) out.push_back({r.x0, r.y0 + f * h, r.x1, r.y0 + f * h});
}

// The golden spiral (guides.hpp): made in the lying phi rectangle [0, phi] x [0, 1], cut into squares (left, top, right, bottom,
// ...), a quarter circle in each from its start corner to the diagonal one, about the corner the two share a side with (so each
// arc leaves tangent to the one before); then stood up, flipped and fitted into r (plan 25a: not stretched).
std::vector<Segment> spiral(int turn, const Rect& r, double unit) {
    const double phi = (1 + std::sqrt(5.0)) / 2;
    const double w = r.x1 - r.x0, h = r.y1 - r.y0;
    const bool stands = (h > w) != (turn >= 4);   // x and y swapped
    const double W = stands ? 1 : phi, H = stands ? phi : 1, fit = std::min(w / W, h / H);
    const double ox = r.x0 + (w - W * fit) / 2, oy = r.y0 + (h - H * fit) / 2;
    const auto at = [&](P p) {   // the lying rectangle's point in r
        if (stands) std::swap(p[0], p[1]);
        if (turn & 1) p[1] = H - p[1];
        if (turn & 2) p[0] = W - p[0];
        return P{ox + p[0] * fit, oy + p[1] * fit};
    };
    const auto line = [&](std::vector<Segment>& v, P a, P b) {
        const P pa = at(a), pb = at(b);
        v.push_back({pa[0], pa[1], pb[0], pb[1]});
    };
    std::vector<Segment> out, inner, lines;
    line(lines, {0, 0}, {phi, 0});
    line(lines, {phi, 0}, {phi, 1});
    line(lines, {phi, 1}, {0, 1});
    line(lines, {0, 1}, {0, 0});
    double x0 = 0, y0 = 0, x1 = phi, y1 = 1;   // the rectangle still to cut
    for (int k = 0; k < kSpiralArcs; ++k) {
        const double s = std::min(x1 - x0, y1 - y0);   // the square's side: the short side of the rectangle
        P from, to, centre;
        switch (k % 4) {
            case 0:   // left: bottom-left -> top-right about bottom-right
                from = {x0, y1}, to = {x0 + s, y0}, centre = {x0 + s, y1};
                x0 += s;
                line(lines, {x0, y0}, {x0, y1});
                break;
            case 1:   // top: top-left -> bottom-right about bottom-left
                from = {x0, y0}, to = {x1, y0 + s}, centre = {x0, y0 + s};
                y0 += s;
                line(lines, {x0, y0}, {x1, y0});
                break;
            case 2:   // right: top-right -> bottom-left about top-left
                from = {x1, y0}, to = {x1 - s, y1}, centre = {x1 - s, y0};
                x1 -= s;
                line(lines, {x1, y0}, {x1, y1});
                break;
            default:   // bottom: bottom-right -> top-left about top-right
                from = {x1, y1}, to = {x0, y1 - s}, centre = {x1, y1 - s};
                y1 -= s;
                line(lines, {x0, y1}, {x1, y1});
                break;
        }
        const double in = std::max(0.0, 1 - unit / (s * fit));   // the radius one unit smaller, the same centre
        const auto point = [&](int i, double scale) {
            const double t = kPi / 2 * i / kSpiralArcSteps[k], c = std::cos(t) * scale, sn = std::sin(t) * scale;
            return P{centre[0] + (from[0] - centre[0]) * c + (to[0] - centre[0]) * sn,
                     centre[1] + (from[1] - centre[1]) * c + (to[1] - centre[1]) * sn};
        };
        for (int i = 1; i <= kSpiralArcSteps[k]; ++i) {
            line(out, point(i - 1, 1), point(i, 1));
            line(inner, point(i - 1, in), point(i, in));
        }
    }
    out.insert(out.end(), inner.begin(), inner.end());
    out.insert(out.end(), lines.begin(), lines.end());
    return out;
}

}  // namespace

void next_overlay(Guide& g, int& turn) {
    if (g == Guide::GoldenSpiral && turn < 2) {
        ++turn;
        return;
    }
    g = Guide((int(g) + 1) % (int(Guide::Centre) + 1));
    if (g == Guide::GoldenSpiral) turn = 0;
}

std::vector<Segment> guide_segments(Guide g, int turn, int cells, const Rect& r, double unit) {
    std::vector<Segment> out;
    const double w = r.x1 - r.x0, h = r.y1 - r.y0;
    switch (g) {
        case Guide::Off: break;
        case Guide::Thirds: lines_at(out, r, {1.0 / 3, 2.0 / 3}, {1.0 / 3, 2.0 / 3}); break;
        case Guide::GoldenRatio: {
            const double hi = 2 / (1 + std::sqrt(5.0)), lo = 1 - hi;   // 1 / phi, 1 / phi^2
            lines_at(out, r, {lo, hi}, {lo, hi});
            break;
        }
        case Guide::GoldenSpiral: out = spiral(((turn % 8) + 8) % 8, r, unit); break;
        case Guide::Diagonal: {
            const double s = std::min(w, h);
            out = {{r.x0, r.y0, r.x0 + s, r.y0 + s},
                   {r.x1, r.y0, r.x1 - s, r.y0 + s},
                   {r.x0, r.y1, r.x0 + s, r.y1 - s},
                   {r.x1, r.y1, r.x1 - s, r.y1 - s}};
            break;
        }
        case Guide::Harmonic: {
            // the diagonal a -> b, and the foot of the perpendicular from each of the other two corners
            const bool second = turn % 2 != 0;
            const P a = second ? P{r.x1, r.y0} : P{r.x0, r.y0}, b = second ? P{r.x0, r.y1} : P{r.x1, r.y1};
            const P c = second ? P{r.x0, r.y0} : P{r.x1, r.y0}, d = second ? P{r.x1, r.y1} : P{r.x0, r.y1};
            const double dx = b[0] - a[0], dy = b[1] - a[1], len2 = dx * dx + dy * dy;
            out.push_back({a[0], a[1], b[0], b[1]});
            for (const P& corner : {c, d}) {
                const double t = ((corner[0] - a[0]) * dx + (corner[1] - a[1]) * dy) / len2;
                out.push_back({corner[0], corner[1], a[0] + t * dx, a[1] + t * dy});
            }
            break;
        }
        case Guide::Grid: {
            const int n = std::clamp(cells, 2, 16);
            std::vector<double> f;
            for (int i = 1; i < n; ++i) f.push_back(double(i) / n);
            lines_at(out, r, f, f);
            break;
        }
        case Guide::Centre: {   // plan 25a (P25a-R3): a full cross, edge to edge
            const double cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
            out = {{r.x0, cy, r.x1, cy}, {cx, r.y0, cx, r.y1}};
            break;
        }
    }
    return out;
}

Rect aspect_rect(double ratio, double w, double h) {
    const double target = w >= h ? ratio : 1 / ratio;   // the frame's width / height
    if (target >= w / h) {                              // wider than the photo: bars above and below
        const double fh = w / target;
        return {0, (h - fh) / 2, w, (h + fh) / 2};
    }
    const double fw = h * target;   // narrower: bars at the sides
    return {(w - fw) / 2, 0, (w + fw) / 2, h};
}

}  // namespace otaru::app
