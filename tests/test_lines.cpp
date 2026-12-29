// test_lines: the straight-line finder find_lines (plan 21b task 2, P21b-R3) on synthetic pictures the test makes (4 x 4 sub-pixels
// against aliasing, uniform noise from a fixed-seed LCG): six strips at known angles, noise and a gentle ramp with no lines, the order,
// determinism, tiny pictures and bad sizes. CPU, no files.
#include "check.hpp"
#include "engine/lines.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {

using namespace otaru;
using Fv = std::vector<float>;
constexpr double kPi = std::numbers::pi;
constexpr double kShrinkLen = 752;   // refine_shrink's edge: the band from the seed (x 17) to one 0.75 shrink of the radius (982 -> 736.5)

struct Lcg {   // Knuth's MMIX LCG, seed 21; the top 53 bits as a uniform in [0, 1)
    uint64_t s = 21;
    double next() {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        return double(s >> 11) * 0x1.0p-53;
    }
};

void add_noise(Fv& img, double amp) {
    Lcg r;
    for (float& v : img) v = float(v + (2 * r.next() - 1) * amp);
}

struct Strip { double cx, cy, deg; };   // 500 x 30 px; deg from the horizontal, counterclockwise on screen (y down)
constexpr double kHalfLen = 250, kHalfWid = 15;
const Strip kStrips[] = {{300, 60, 0}, {300, 150, 2.5}, {300, 420, 30}, {700, 400, 60}, {950, 400, 87.5}, {1100, 400, 90}};

Vec2 dir(double deg) { return {std::cos(deg * kPi / 180), -std::sin(deg * kPi / 180)}; }
Vec2 nrm(double deg) { return {std::sin(deg * kPi / 180), std::cos(deg * kPi / 180)}; }

Fv strips_picture(int w, int h) {   // background 60, strips 160, each pixel the mean of 4 x 4 sub-samples, then noise +-3
    Fv cover(size_t(w) * size_t(h), 0.f);
    for (const Strip& s : kStrips) {
        const Vec2 d = dir(s.deg), n = nrm(s.deg);
        const double ex = kHalfLen * std::abs(d[0]) + kHalfWid * std::abs(n[0]) + 2, ey = kHalfLen * std::abs(d[1]) + kHalfWid * std::abs(n[1]) + 2;
        for (int y = std::max(0, int(s.cy - ey)); y < std::min(h, int(s.cy + ey) + 1); ++y)
            for (int x = std::max(0, int(s.cx - ex)); x < std::min(w, int(s.cx + ex) + 1); ++x) {
                int in = 0;
                for (int j = 0; j < 4; ++j)
                    for (int i = 0; i < 4; ++i) {
                        const double px = x + (i + 0.5) / 4 - s.cx, py = y + (j + 0.5) / 4 - s.cy;
                        in += std::abs(px * d[0] + py * d[1]) <= kHalfLen && std::abs(px * n[0] + py * n[1]) <= kHalfWid;
                    }
                cover[size_t(y) * size_t(w) + size_t(x)] += float(in) / 16;
            }
    }
    Fv img(cover.size());
    for (size_t i = 0; i < img.size(); ++i) img[i] = 60 + 100 * cover[i];
    add_noise(img, 3);
    return img;
}

double px_len(const GuideLine& g, int w, int h) { return std::hypot((g.b[0] - g.a[0]) * w, (g.b[1] - g.a[1]) * h); }

void strips() {
    const int w = 1200, h = 800;
    const std::vector<GuideLine> found = find_lines(strips_picture(w, h), w, h);
    std::vector<bool> matched(found.size(), false);
    for (const Strip& s : kStrips) {
        const Vec2 d = dir(s.deg), n = nrm(s.deg);
        for (const double side : {-1.0, 1.0}) {
            const double ox = s.cx + side * kHalfWid * n[0], oy = s.cy + side * kHalfWid * n[1];   // a point on the true edge
            auto dist = [&](Vec2 p) { return std::abs((p[0] * w - ox) * n[0] + (p[1] * h - oy) * n[1]); };
            size_t best = found.size();
            double best_d = 1e9;
            for (size_t i = 0; i < found.size(); ++i) {
                const double dd = std::max(dist(found[i].a), dist(found[i].b));
                if (!matched[i] && dd < best_d) best_d = dd, best = i;
            }
            CHECK(best < found.size());
            if (best == found.size()) continue;
            matched[best] = true;
            const GuideLine& g = found[best];
            const double len = px_len(g, w, h);
            const double ang = std::atan2((g.b[1] - g.a[1]) * h, (g.b[0] - g.a[0]) * w);
            const double err = std::abs(std::remainder(ang - std::atan2(d[1], d[0]), kPi)) * 180 / kPi;
            std::printf("strip %5.1f deg side %+.0f: length %.2f px, angle error %.4f deg, ends %.3f / %.3f px from the edge\n", s.deg, side, len,
                        err, dist(g.a), dist(g.b));
            CHECK(len >= 450);
            CHECK(err <= 0.15);
            CHECK(dist(g.a) <= 1 && dist(g.b) <= 1);
        }
    }
    for (size_t i = 0; i < found.size(); ++i)
        if (!matched[i]) {
            std::printf("other line: length %.2f px\n", px_len(found[i], w, h));
            CHECK(px_len(found[i], w, h) <= 36);
        }
    std::printf("strips: %zu lines\n", found.size());
}

void noise_none() {
    const int w = 800, h = 600;
    Fv img(size_t(w) * size_t(h), 128.f);
    add_noise(img, 20);
    const std::vector<GuideLine> found = find_lines(img, w, h);
    std::printf("noise: %zu lines\n", found.size());
    CHECK(found.empty());
}

void ramp_none() {
    const int w = 800, h = 600;
    Fv img(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) img[size_t(y) * size_t(w) + size_t(x)] = float(255.0 * (x + 0.5) / w);   // the 4 x 4 sub-sample mean
    CHECK(find_lines(img, w, h).empty());
}

void order() {
    const int w = 1200, h = 800;
    const std::vector<GuideLine> found = find_lines(strips_picture(w, h), w, h);
    CHECK(found.size() >= 12);
    for (size_t i = 1; i < found.size(); ++i) CHECK(px_len(found[i - 1], w, h) >= px_len(found[i], w, h));
}

void deterministic() {
    const int w = 1200, h = 800;
    const Fv img = strips_picture(w, h);
    const std::vector<GuideLine> a = find_lines(img, w, h), b = find_lines(img, w, h);
    CHECK(a.size() == b.size());
    CHECK(a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(GuideLine)) == 0);
}

// A horizontal edge at y_top + 0.1 (row y_top is 90 % bright: a strong core row of gradient and a weak, noisy fringe row), 120 on 20 in
// columns [x0, x1) down to the bottom, noise +-3. Each spike is 2 x 4 pixels below the edge stepping up by 30: its gradient has the edge's
// angle, so it stays in the region through the narrowed tolerance (the fringe row widens the angle spread) and keeps the region too sparse
// (5 px wide) until the radius shrink drops it.
Fv spiked_edge(int w, int h, int y_top, int x0, int x1, std::initializer_list<int> spikes) {
    Fv img(size_t(w) * size_t(h), 20.f);
    for (int y = y_top; y < h; ++y)
        for (int x = x0; x < x1; ++x) img[size_t(y) * size_t(w) + size_t(x)] = y == y_top ? 110.f : 120.f;
    for (const int sx : spikes)
        for (int j = 1; j <= 4; ++j)
            for (int x = sx; x < sx + 2; ++x) img[size_t(y_top + 1 + j) * size_t(w) + size_t(x)] = 120.f + 30.f * float(j);
    add_noise(img, 3);
    return img;
}

void refine_shrink() {   // the whole edge with a spike at x 950: only the radius shrink can make it dense
    const int w = 1000, h = 600;
    Fv img = spiked_edge(w, h, 300, 0, w, {950});
    // pixels 10..19 just above the edge at 0: their gradient is the largest, so the seed is there, far from the spike, and shrinking the
    // radius drops the spike while most of the edge stays
    for (int x = 10; x < 20; ++x) img[size_t(299) * size_t(w) + size_t(x)] = 0.f;
    const std::vector<GuideLine> found = find_lines(img, w, h);
    const GuideLine* edge = nullptr;   // the longest line on the edge
    for (const GuideLine& g : found) {
        std::printf("refine_shrink line: (%.2f, %.2f) - (%.2f, %.2f), length %.2f px\n", g.a[0] * w, g.a[1] * h, g.b[0] * w, g.b[1] * h,
                    px_len(g, w, h));
        if (!edge && std::abs(g.a[1] * h - 300.1) <= 1 && std::abs(g.b[1] * h - 300.1) <= 1) edge = &g;
    }
    CHECK(edge != nullptr);
    if (!edge) return;
    const double ang = std::atan2((edge->b[1] - edge->a[1]) * h, (edge->b[0] - edge->a[0]) * w);
    CHECK(std::abs(std::remainder(ang, kPi)) * 180 / kPi <= 0.15);
    CHECK(std::max(edge->a[0], edge->b[0]) * w < 950);   // the spike was dropped
    CHECK_NEAR(px_len(*edge, w, h), kShrinkLen, 1.0);
}

void shrink_reject() {   // a 40 px edge (the minimum is 30) with three spikes: shrinking past them leaves it too short, so no line
    const int w = 1000, h = 600;
    const std::vector<GuideLine> found = find_lines(spiked_edge(w, h, 594, 100, 140, {104, 119, 134}), w, h);
    for (const GuideLine& g : found) std::printf("shrink_reject line: length %.2f px\n", px_len(g, w, h));
    CHECK(found.empty());
}

void timing() {   // U4 (<= 150 ms in release): 1536 x 1024, 128 +- 40 with three bright bars; printed, not checked
    const int w = 1536, h = 1024;
    Fv img(size_t(w) * size_t(h), 128.f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if ((y >= 200 && y < 240 && x >= 100 && x < 1400) || (x >= 700 && x < 730 && y >= 300 && y < 1000) || (y >= 800 && y < 830 && x >= 50 && x < 600))
                img[size_t(y) * size_t(w) + size_t(x)] = 220.f;
    add_noise(img, 40);
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<GuideLine> found = find_lines(img, w, h);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("timing: %d x %d, %zu lines, %.1f ms\n", w, h, found.size(), ms);
}

void tiny() {
    for (const auto [w, h] : {std::pair{1, 1}, std::pair{2, 3}, std::pair{3, 64}, std::pair{64, 3}}) {
        const Fv img(size_t(w) * size_t(h), 128.f);
        bool threw = false;
        try {
            CHECK(find_lines(img, w, h).empty());
        } catch (...) {
            threw = true;
        }
        CHECK(!threw);
    }
    auto throws = [](const Fv& img, int w, int h) {
        try {
            find_lines(img, w, h);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    CHECK(throws(Fv(5), 2, 3));
    CHECK(throws(Fv{}, 0, 3));
    CHECK(throws(Fv{}, 3, 0));
}

}  // namespace

int main() {
    strips();
    noise_none();
    ramp_none();
    order();
    deterministic();
    refine_shrink();
    shrink_reject();
    tiny();
    timing();
    return check_result();
}
