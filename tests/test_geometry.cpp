// test_geometry: the engine's pure crop & rotate geometry (plan 15c task 1, P15c-R3/R4): orientations, the dihedral group,
// exact pixel copies for angle 0, the straighten sign, fit, extremes and the pixel size. No GPU.
#include "check.hpp"
#include "engine/code_value.hpp"
#include "engine/geometry.hpp"
#include "engine/parallel.hpp"
#include "engine/pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <numbers>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using namespace otaru;
using Fv = std::vector<float>;

Fv apply1(const Fv& img, int w, int h, const Geometry& g, int ch = 1) {
    return apply_geometry<float>(img, w, h, ch, g, 2);
}

Fv rot_cw(const Fv& s, int w, int h) {   // (x, y) -> (h - 1 - y, x), one channel
    Fv o(s.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) o[size_t(x) * size_t(h) + size_t(h - 1 - y)] = s[size_t(y) * size_t(w) + size_t(x)];
    return o;
}
Fv flip_x(const Fv& s, int w, int h) {
    Fv o(s.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) o[size_t(y) * size_t(w) + size_t(w - 1 - x)] = s[size_t(y) * size_t(w) + size_t(x)];
    return o;
}
Fv flip_y(const Fv& s, int w, int h) {
    Fv o(s.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) o[size_t(h - 1 - y) * size_t(w) + size_t(x)] = s[size_t(y) * size_t(w) + size_t(x)];
    return o;
}

void orient_exact() {
    const Fv img{0, 1, 2, 3, 4, 5};   // 3 x 2, value = number
    struct Case { bool mirror; int turn; Fv expect; };
    const Case cases[] = {
        {false, 0, {0, 1, 2, 3, 4, 5}}, {false, 1, {3, 0, 4, 1, 5, 2}}, {false, 2, {5, 4, 3, 2, 1, 0}}, {false, 3, {2, 5, 1, 4, 0, 3}},
        {true, 0, {2, 1, 0, 5, 4, 3}},  {true, 1, {5, 2, 4, 1, 3, 0}},  {true, 2, {3, 4, 5, 0, 1, 2}},  {true, 3, {0, 3, 1, 4, 2, 5}},
    };
    for (const Case& c : cases) {
        Geometry g;
        g.mirror = c.mirror;
        g.turn = c.turn;
        const PxSize s = geometry_size(3, 2, g);
        CHECK(s.w == (c.turn % 2 ? 2 : 3) && s.h == (c.turn % 2 ? 3 : 2));
        CHECK(apply1(img, 3, 2, g) == c.expect);
    }
    CHECK(apply1(img, 3, 2, flip_vertical(Geometry{})) == (Fv{3, 4, 5, 0, 1, 2}));
    CHECK(apply1(img, 3, 2, flip_horizontal(Geometry{})) == (Fv{2, 1, 0, 5, 4, 3}));
}

void group() {
    Geometry g;   // dyadic values: the 1 - x steps are exact
    g.turn = 1; g.mirror = true; g.angle = 7.5; g.cx = 0.375; g.cy = 0.625; g.w = 0.25; g.h = 0.5;
    Geometry r = g;
    for (int i = 0; i < 4; ++i) r = rotate_right(r);
    CHECK(r == g);
    CHECK(rotate_left(rotate_right(g)) == g);
    CHECK(rotate_right(rotate_left(g)) == g);
    CHECK(flip_horizontal(flip_horizontal(g)) == g);
    CHECK(flip_vertical(flip_vertical(g)) == g);
    const Geometry hv = flip_horizontal(flip_vertical(g));
    CHECK(hv.turn == (g.turn + 2) % 4 && hv.mirror == g.mirror && hv.cx == 1 - g.cx && hv.cy == 1 - g.cy && hv.angle == g.angle);
    CHECK(hv.w == g.w && hv.h == g.h);

    // each op on the pixels = the old result turned the same way (bit-exact, angle 0): an 8 x 4 picture, crop 4 x 2 at (5, 3)
    const int W = 8, H = 4;
    Fv img(size_t(W * H));
    for (size_t i = 0; i < img.size(); ++i) img[i] = float(i * 7 % 31);
    for (int turn = 0; turn < 4; ++turn)
        for (int m = 0; m < 2; ++m) {
            Geometry b;
            b.turn = turn; b.mirror = m != 0; b.w = 0.5; b.h = 0.5;
            b.cx = turn % 2 ? 0.5 : 0.625;    // whole pixels either way: 8 x 4 frame centre (5, 3), 4 x 8 frame centre (2, 5)
            b.cy = turn % 2 ? 0.625 : 0.75;
            const PxSize s = geometry_size(W, H, b);
            const Fv before = apply1(img, W, H, b);
            CHECK(int(before.size()) == s.w * s.h);
            CHECK(apply1(img, W, H, rotate_right(b)) == rot_cw(before, s.w, s.h));
            CHECK(apply1(img, W, H, rotate_left(b)) == rot_cw(rot_cw(rot_cw(before, s.w, s.h), s.h, s.w), s.w, s.h));
            CHECK(apply1(img, W, H, flip_horizontal(b)) == flip_x(before, s.w, s.h));
            CHECK(apply1(img, W, H, flip_vertical(b)) == flip_y(before, s.w, s.h));
        }
}

void crop_px() {
    const int W = 4256, H = 2848;
    Fv img(size_t(W) * H);
    for (size_t i = 0; i < img.size(); ++i) img[i] = float(i % 65521);
    Geometry g;
    g.cx = 0.4; g.cy = 0.55; g.w = 0.5; g.h = 0.3;
    const PxSize s = geometry_size(W, H, g);
    CHECK(s.w == 2128 && s.h == 854);
    const Fv o = apply1(img, W, H, g);
    CHECK(int(o.size()) == s.w * s.h);
    bool same = o.size() == size_t(s.w) * s.h;
    for (int v = 0; same && v < s.h; ++v)
        same = std::equal(o.begin() + size_t(v) * s.w, o.begin() + size_t(v + 1) * s.w, img.begin() + size_t(1139 + v) * W + 638);
    CHECK(same);
}

void angle_sign() {
    const int N = 301;
    Fv img(size_t(N) * N);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x) img[size_t(y) * N + x] = float(x);
    Geometry g;
    g.angle = 10; g.w = g.h = 151.0 / N;
    const PxSize s = geometry_size(N, N, g);
    CHECK(s.w == 151 && s.h == 151);
    const double a = 40, ca = std::cos(10 * std::numbers::pi / 180), sa = std::sin(10 * std::numbers::pi / 180);
    const Vec2 p = source_point(N, N, g, 75 + a, 75);   // 40 px right of the centre pixel (75, 75)
    CHECK_NEAR(p[0], 150.5 + a * ca, 1e-4);
    CHECK_NEAR(p[1], 150.5 - a * sa, 1e-4);
    CHECK(p[1] < 150.5);
    const Fv o = apply1(img, N, N, g);
    CHECK_NEAR(o[size_t(75) * s.w + size_t(75 + a)], p[0] - 0.5, 1e-4);   // f = x sampled at pixel centres
}

void fit() {
    const int W = 3000, H = 2000;
    Geometry g;
    g.angle = 10;
    const double c = std::cos(10 * std::numbers::pi / 180), sn = std::sin(10 * std::numbers::pi / 180);
    CHECK_NEAR(fit_scale(W, H, g), std::min(W / (W * c + H * sn), H / (W * sn + H * c)), 1e-9);
    CHECK(!inside(W, H, g));
    CHECK(inside(W, H, fit_inside(g, W, H)));
    CHECK(fit_inside(g, W, H).cx == g.cx);
    Geometry z;
    CHECK(fit_scale(W, H, z) == 1);
    CHECK(fit_inside(z, W, H) == z);
    CHECK(inside(W, H, z));
}

void fit_other_aspect() {
    const int W = 200, H = 300;   // portrait frame
    Geometry g;
    g.w = 1; g.h = 0.8; g.angle = 30;   // taken on a landscape frame
    const PxSize s = geometry_size(W, H, g);
    CHECK(s.w >= 1 && s.h >= 1);
    CHECK(inside(W, H, fit_inside(g, W, H)));
    bool in = true;
    for (int v : {0, s.h - 1})
        for (int u : {0, s.w - 1}) {
            const Vec2 p = source_point(W, H, g, u, v);
            in = in && p[0] >= 0 && p[0] <= W && p[1] >= 0 && p[1] <= H;
        }
    CHECK(in);
    const Fv img(size_t(W) * H, 1.0f);
    const Fv o = apply1(img, W, H, g);
    CHECK(int(o.size()) == s.w * s.h);
    CHECK(*std::min_element(o.begin(), o.end()) == 1.0f);   // no empty corner
}

void extremes() {
    const int sizes[][2] = {{2, 1}, {7, 5}};
    for (const auto& sz : sizes)
        for (double ang : {-45.0, 45.0})
            for (int turn : {0, 1, 3})
                for (int kind = 0; kind < 2; ++kind) {
                    const int W = sz[0], H = sz[1];
                    Geometry g;
                    g.turn = turn; g.angle = ang;
                    const PxSize t = turned_size(W, H, g);
                    if (kind == 0) { g.w = 1; g.h = 9.0 / 16 * t.w / t.h; }   // a 16:9 box
                    else { g.w = 64.0 / t.w; g.h = 64.0 / t.h; }              // a 64 px box
                    const PxSize s = geometry_size(W, H, g);
                    const double k = fit_scale(W, H, g);
                    CHECK(s.w >= 1 && s.h >= 1 && k > 0 && std::isfinite(k));
                    CHECK(inside(W, H, fit_inside(g, W, H)));
                    std::vector<float> f(size_t(W) * H * 3);
                    std::vector<uint8_t> u8(size_t(W) * H * 4);
                    for (size_t i = 0; i < size_t(W) * H; ++i)
                        for (size_t c = 0; c < 3; ++c) {
                            const uint8_t v = uint8_t((i * 53 + c * 91 + 17) % 256);
                            f[i * 3 + c] = v;
                            u8[i * 4 + c] = v;
                        }
                    for (size_t i = 0; i < size_t(W) * H; ++i) u8[i * 4 + 3] = 255;
                    const auto of = apply_geometry<float>(f, W, H, 3, g, 1);
                    const auto ou = apply_geometry<uint8_t>(u8, W, H, 4, g, 1);
                    CHECK(of.size() == size_t(s.w) * s.h * 3 && ou.size() == size_t(s.w) * s.h * 4);
                    bool ok = of.size() == size_t(s.w) * s.h * 3 && ou.size() == size_t(s.w) * s.h * 4;
                    for (size_t i = 0; ok && i < size_t(s.w) * s.h; ++i) {
                        for (size_t c = 0; c < 3; ++c) ok = ok && std::abs(int(ou[i * 4 + c]) - std::lround(of[i * 3 + c])) <= 1;
                        ok = ok && ou[i * 4 + 3] == 255;
                    }
                    CHECK(ok);
                }
}

void pixel_size() {
    for (int L : {4256, 3000, 1000, 6000})
        CHECK(geometry_pixel_size_um(35, L, L, L) == pixel_size_um(35, L, L));
    const double frame_px = pixel_size_um(35, 4000, 3000);
    CHECK_NEAR(geometry_pixel_size_um(35, 4000, 2000, 2000), frame_px, 1e-12);        // half crop, full size
    CHECK_NEAR(geometry_pixel_size_um(35, 4000, 2000, 500), frame_px * 4, 1e-12);     // the same crop at quarter size
}

// clamped_geometry (plan 15c task 3, T2-M1): what a producer commits is always accepted by check_geometry, and a value in range is untouched
void clamped() {
    const Geometry ok{3, true, -12.25, 0.4, 0.55, 0.5, 0.75};
    CHECK(clamped_geometry(ok) == ok);
    CHECK(clamped_geometry(Geometry{}).identity());
    const double nan = std::nan(""), inf = std::numeric_limits<double>::infinity();
    const std::vector<Geometry> bad = {
        {4, false, 0, 0.5, 0.5, 1, 1},   {-1, false, 0, 0.5, 0.5, 1, 1},   {0, false, 45.00000000000001, 0.5, 0.5, 1, 1},
        {0, false, -46, 0.5, 0.5, 1, 1}, {0, false, 0, 1.5, -0.2, 1, 1},   {0, false, 0, 0.5, 0.5, 1.0000000000000002, 2},
        {0, false, 0, 0.5, 0.5, 0, -1},  {0, false, nan, nan, nan, nan, nan}, {0, false, inf, -inf, inf, inf, -inf}};
    for (const Geometry& g : bad) {
        const Geometry c = clamped_geometry(g);
        check_geometry(c);   // throws std::invalid_argument (a failed test) when a value is still out of range
        CHECK(c.w > 0 && c.h > 0);
    }
    CHECK_EQ(clamped_geometry(bad[2]).angle, 45.0);
    CHECK_EQ(clamped_geometry(bad[5]).w, 1.0);
    CHECK_EQ(clamped_geometry(bad[0]).turn, 0);   // a turn is taken mod 4
    CHECK_EQ(clamped_geometry(bad[1]).turn, 3);
}

// upright_point (plan 16a task 5, P16-R10): the upright photo's point an output pixel samples. The host input is the
// upright photo (EXIF already applied), so the eight orientations are mirror x turn on it.
// The test's own way back from a turned-frame point (X, Y): undo one clockwise quarter turn at a time (a turned frame
// W x H came from H x W by (x, y) -> (W - y, x)), then the mirror.
Vec2 untake(int w, int h, const Geometry& g, Vec2 q) {
    PxSize t = turned_size(w, h, g);
    for (int k = 0; k < (g.turn & 3); ++k) {
        q = {q[1], double(t.w) - q[0]};
        t = {t.h, t.w};
    }
    return {g.mirror ? w - q[0] : q[0], q[1]};
}

// angle 0: the pixel of an image numbered 0, 1, 2, ... under floor(upright_point) is the one apply_geometry copies
int exact_misses(int w, int h, const Geometry& g) {
    Fv img(size_t(w) * h);
    for (size_t i = 0; i < img.size(); ++i) img[i] = float(i);
    const PxSize o = geometry_size(w, h, g);
    const Fv out = apply1(img, w, h, g);
    int bad = 0;
    for (int v = 0; v < o.h; ++v)
        for (int u = 0; u < o.w; ++u) {
            const Vec2 p = upright_point(w, h, g, Transform{}, u, v);
            const int x = int(std::floor(p[0])), y = int(std::floor(p[1]));
            if (x < 0 || x >= w || y < 0 || y >= h || img[size_t(y) * w + size_t(x)] != out[size_t(v) * o.w + size_t(u)]) ++bad;
        }
    return bad;
}

void upright_orient() {
    constexpr int w = 37, h = 23;
    Fv lin(size_t(w) * h);
    for (int y = 0; y < h; ++y)   // linear in the upright point: bilinear sampling reproduces it exactly
        for (int x = 0; x < w; ++x) lin[size_t(y) * w + size_t(x)] = float((x + 0.5) + 64 * (y + 0.5));
    for (const bool mirror : {false, true})
        for (int turn = 0; turn < 4; ++turn) {
            Geometry g{turn, mirror, 0, 0.4, 0.55, 0.5, 0.3};
            const int bad = exact_misses(w, h, g);
            CHECK_EQ(bad, 0);
            // a crop whose pixel rect starts half a pixel off source_point's (x0 = lround(10.5)): the copy, not source_point, is followed
            CHECK_EQ(exact_misses(40, 40, Geometry{turn, mirror, 0, 0.5, 0.5, 0.475, 0.475}), 0);
            if (turn == 0 && !mirror) {   // and apply_geometry's own rect there starts at (11, 11): lround(10.5), pinned by hand
                Fv img(40 * 40);
                for (size_t i = 0; i < img.size(); ++i) img[i] = float(i);
                const Fv out = apply1(img, 40, 40, Geometry{0, false, 0, 0.5, 0.5, 0.475, 0.475});
                CHECK_EQ(out[0], float(11 * 40 + 11));
            }
            // straightened 10 degrees: source_point taken back, and the value apply_geometry samples there
            g.angle = 10;
            const PxSize oa = geometry_size(w, h, g);
            const Fv outa = apply1(lin, w, h, g);
            double worst_pt = 0, worst_val = 0;
            for (int v = 0; v < oa.h; ++v)
                for (int u = 0; u < oa.w; ++u) {
                    const Vec2 p = upright_point(w, h, g, Transform{}, u, v), r = untake(w, h, g, source_point(w, h, g, u, v));
                    worst_pt = std::max({worst_pt, std::abs(p[0] - r[0]), std::abs(p[1] - r[1])});
                    if (p[0] >= 0.5 && p[0] <= w - 0.5 && p[1] >= 0.5 && p[1] <= h - 0.5)   // no edge clamping
                        worst_val = std::max(worst_val, std::abs(outa[size_t(v) * oa.w + size_t(u)] - (p[0] + 64 * p[1])));
                }
            std::printf("upright_point mirror %d turn %d: angle 0 %d bad px; angle 10 point %.3e, value %.3e\n", int(mirror), turn, bad,
                        worst_pt, worst_val);
            CHECK(worst_pt <= 1e-9);
            CHECK(worst_val <= 1e-3);
        }
}

// plan 17c (P17c-R5): apply_geometry_codes is apply_geometry<float> of code_value of each code, bit for bit
void geometry_codes() {
    constexpr int w = 37, h = 23;
    std::vector<uint16_t> codes(size_t(w) * h * 3);
    for (size_t i = 0; i < codes.size(); ++i) codes[i] = uint16_t((i * 2654435761u) >> 7);   // fixed scramble
    Fv f(codes.size());
    for (size_t i = 0; i < f.size(); ++i) f[i] = code_value(codes[i]);
    std::vector<Geometry> gs(5);
    gs[1].turn = 1; gs[1].mirror = true; gs[1].cx = 0.4; gs[1].cy = 0.6; gs[1].w = 0.5; gs[1].h = 0.7;   // angle 0: a crop
    gs[2].angle = 7.3;
    gs[3].angle = -45; gs[3].cx = 0.45; gs[3].w = 0.6; gs[3].h = 0.4;
    gs[4].turn = 3; gs[4].angle = 12;
    for (const Geometry& g : gs)
        for (int t : {1, 4}) {
            const Fv a = apply_geometry_codes(codes, w, h, g, t);
            const Fv b = apply_geometry<float>(f, w, h, 3, g, t);
            CHECK(a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
        }
}

// plan 17d (P17d-R3): apply_geometry_samples of a picture's codes (8 and 16 bit, a fixed transform) is apply_geometry<float> of
// picture_value of each sample; of a RAW's codes (no picture) apply_geometry_codes; of floats apply_geometry<float>; bit for bit
template <class T>
Fv picture_floats(const std::vector<T>& codes, const PictureTransform& pt) {
    Fv f(codes.size());
    for (size_t i = 0; i < f.size(); ++i) f[i] = picture_value(pt, codes.data() + (i - i % 3), int(i % 3));
    return f;
}

void geometry_picture() {
    constexpr int w = 37, h = 23;
    std::vector<uint16_t> c16(size_t(w) * h * 3);
    for (size_t i = 0; i < c16.size(); ++i) c16[i] = uint16_t((i * 2654435761u) >> 7);   // fixed scramble
    std::vector<uint8_t> c8(c16.size());
    for (size_t i = 0; i < c8.size(); ++i) c8[i] = uint8_t(c16[i] >> 3);
    PictureTransform p8, p16;
    for (size_t k = 0; k < 3; ++k) {
        p8.lut[k].resize(256);
        p16.lut[k].resize(65536);
        for (size_t c = 0; c < 256; ++c) p8.lut[k][c] = float(std::pow(c / 255.0, 2.2) * (1 + 0.1 * double(k)) - 0.05);
        for (size_t c = 0; c < 65536; ++c) p16.lut[k][c] = float(std::pow(c / 65535.0, 1.8) * 3.9 - 0.1 * double(k));
    }
    p8.to_aces = {0.7, 0.2, 0.1, -0.3, 1.4, -0.1, 0.05, -0.25, 1.2};
    p16.to_aces = {1.9, -0.6, -0.3, 0.1, 0.8, 0.1, -1.2, 0.4, 1.8};
    const Fv f8 = picture_floats(c8, p8), f16 = picture_floats(c16, p16), raw = [&] {
        Fv f(c16.size());
        for (size_t i = 0; i < f.size(); ++i) f[i] = code_value(c16[i]);
        return f;
    }();
    std::vector<Geometry> gs(5);
    gs[1].turn = 1; gs[1].mirror = true; gs[1].cx = 0.4; gs[1].cy = 0.6; gs[1].w = 0.5; gs[1].h = 0.7;   // angle 0: a crop
    gs[2].angle = 7.3;
    gs[3].angle = -45; gs[3].cx = 0.45; gs[3].w = 0.6; gs[3].h = 0.4;
    gs[4].turn = 3; gs[4].angle = 12;
    const auto same = [](const Fv& a, const Fv& b) { return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0; };
    for (const Geometry& g : gs)
        for (int t : {1, 4}) {
            CHECK(same(apply_geometry_samples(Samples<uint8_t>{c8, &p8}, w, h, g, t), apply_geometry<float>(f8, w, h, 3, g, t)));
            CHECK(same(apply_geometry_samples(Samples<uint16_t>{c16, &p16}, w, h, g, t), apply_geometry<float>(f16, w, h, 3, g, t)));
            CHECK(same(apply_geometry_samples(Samples<uint16_t>{c16}, w, h, g, t), apply_geometry_codes(c16, w, h, g, t)));
            CHECK(same(apply_geometry_samples(Samples<uint16_t>{c16}, w, h, g, t), apply_geometry<float>(raw, w, h, 3, g, t)));
            CHECK(same(apply_geometry_samples(Samples<float>{f16}, w, h, g, t), apply_geometry<float>(f16, w, h, 3, g, t)));
        }
}

// Every index once whatever the threads; what a worker throws comes back to the caller (it ended the program before)
void chunks() {
    for (const int n : {0, 1, 7, 1000})
        for (const int threads : {0, 1, 3, 64}) {
            std::vector<int> seen(size_t(n), 0);
            parallel_chunks(n, threads, [&](int a, int b) { for (int i = a; i < b; ++i) ++seen[size_t(i)]; });
            CHECK(std::ranges::all_of(seen, [](int v) { return v == 1; }));
        }
    for (const int bad : {0, 99}) {   // on the caller's own part, on another thread's
        bool caught = false;
        try {
            parallel_chunks(100, 4, [&](int a, int b) { if (a <= bad && bad < b) throw std::bad_alloc(); });
        } catch (const std::bad_alloc&) {
            caught = true;
        }
        CHECK(caught);
    }
}

}  // namespace

int main() {
    chunks();
    orient_exact();
    group();
    crop_px();
    angle_sign();
    fit();
    fit_other_aspect();
    extremes();
    pixel_size();
    clamped();
    upright_orient();
    geometry_codes();
    geometry_picture();
    return check_result();
}
