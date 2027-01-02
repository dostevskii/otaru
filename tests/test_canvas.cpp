// Canvas pass (P6-R7) on the GPU without a window: pixels() are read back and compared with a CPU double reference
// (sRGB decode -> nearest (a magnifying view of a full-resolution source, P8-R28) / box / bilinear in linear light ->
// clip -> encode -> lut_lookup -> round).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

#include "check.hpp"
#include "display/canvas.hpp"

using namespace otaru;
using namespace otaru::display;

namespace {

using V3 = std::array<double, 3>;

double decode(double v) {
    const double a = std::abs(v);
    return std::copysign(a <= 0.04045 ? a / 12.92 : std::pow((a + 0.055) / 1.055, 2.4), v);
}
double encode(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055; }

// Linear-light source in stored order.
struct LinImage {
    int w, h;
    std::vector<V3> px;
    const V3& at(int x, int y) const { return px[size_t(y) * w + x]; }
};

// Oriented (u, v) -> stored pixel, the brief's flip formulas.
V3 oriented(const LinImage& s, int flip, int u, int v) {
    const bool turned = flip == 5 || flip == 6;
    const int ow = turned ? s.h : s.w, oh = turned ? s.w : s.h;
    u = std::clamp(u, 0, ow - 1);
    v = std::clamp(v, 0, oh - 1);
    switch (flip) {
        case 3: return s.at(s.w - 1 - u, s.h - 1 - v);
        case 5: return s.at(s.w - 1 - v, u);
        case 6: return s.at(v, s.h - 1 - u);
        default: return s.at(u, v);
    }
}

// Per canvas pixel, the other colours a nearest-neighbour sample may take at an exact tie (none elsewhere).
using Ties = std::vector<std::vector<uint32_t>>;

// Expected packed canvas, one uint32 per pixel (B8G8R8A8), with the monitor LUT applied by lut_lookup. ties (nearest
// only): the other candidates of each pixel whose sample centre lies at an exact tie.
std::vector<uint32_t> reference(const LinImage& s, int flip, const CanvasView& view, int img_w, int img_h, int cw, int ch,
                                const DisplayLut& lut, Ties* ties = nullptr) {
    const bool turned = flip == 5 || flip == 6;
    const int ow = turned ? s.h : s.w, oh = turned ? s.w : s.h;
    const double sx = double(ow) / img_w, sy = double(oh) / img_h;
    // P8-R28 (Task 16 fix round 1): nearest for a magnifying view of a full-resolution source; a stretched one stays
    // bilinear.
    const bool nearest = view.scale < 1 && sx >= 1 && sy >= 1;
    const bool box = view.scale * sx >= 1 && view.scale * sy >= 1;
    std::vector<uint32_t> out(size_t(cw) * ch);
    if (ties) ties->assign(out.size(), {});
    const auto pack = [&](const V3& c) {
        std::array<float, 3> e{};
        for (int k = 0; k < 3; ++k) e[k] = float(encode(std::clamp(c[k], 0.0, 1.0)));
        if (lut.n > 0) e = lut_lookup(lut, e);
        uint32_t q[3];
        for (int k = 0; k < 3; ++k) q[k] = uint32_t(std::lround(std::clamp(double(e[k]), 0.0, 1.0) * 255));
        return q[2] | (q[1] << 8) | (q[0] << 16) | (255u << 24);
    };
    // The source index under q; both neighbours when q is within 1e-6 px of an edge (an exact tie: the GPU's float
    // and this double break it each their own way, pre-flight 3 ruling on F39).
    const auto sides = [](double q) {
        const double r = std::round(q);
        return std::abs(q - r) < 1e-6 ? std::vector<int>{int(r) - 1, int(r)} : std::vector<int>{int(std::floor(q))};
    };
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            const double cx = view.ox + (x + 0.5) * view.scale, cy = view.oy + (y + 0.5) * view.scale;
            uint32_t& o = out[size_t(y) * cw + x];
            if (cx < 0 || cy < 0 || cx >= img_w || cy >= img_h) {
                o = kCanvasBackground;
                continue;
            }
            V3 c{};
            if (nearest) {   // the oriented source pixel under the footprint's centre
                const std::vector<int> us = sides(cx * sx), vs = sides(cy * sy);
                c = oriented(s, flip, us[0], vs[0]);
                for (const int v : vs)
                    for (const int u : us)
                        if (ties && (u != us[0] || v != vs[0]))
                            (*ties)[size_t(y) * cw + x].push_back(pack(oriented(s, flip, u, v)));
            } else if (box) {
                const double x0 = std::max((view.ox + x * view.scale) * sx, 0.0), x1 = std::min((view.ox + (x + 1) * view.scale) * sx, double(ow));
                const double y0 = std::max((view.oy + y * view.scale) * sy, 0.0), y1 = std::min((view.oy + (y + 1) * view.scale) * sy, double(oh));
                double wsum = 0;
                for (int v = int(std::floor(y0)); v < y1; ++v)
                    for (int u = int(std::floor(x0)); u < x1; ++u) {
                        const double w = (std::min(v + 1.0, y1) - std::max<double>(v, y0)) * (std::min(u + 1.0, x1) - std::max<double>(u, x0));
                        const V3 p = oriented(s, flip, u, v);
                        for (int k = 0; k < 3; ++k) c[k] += w * p[k];
                        wsum += w;
                    }
                for (double& k : c) k /= wsum;
            } else {
                const double qx = cx * sx - 0.5, qy = cy * sy - 0.5;
                const int iu = int(std::floor(qx)), iv = int(std::floor(qy));
                const double fx = qx - iu, fy = qy - iv;
                const V3 a = oriented(s, flip, iu, iv), b = oriented(s, flip, iu + 1, iv), c2 = oriented(s, flip, iu, iv + 1),
                         d = oriented(s, flip, iu + 1, iv + 1);
                for (int k = 0; k < 3; ++k) c[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c2[k] * (1 - fx) + d[k] * fx) * fy;
            }
            o = pack(c);
        }
    return out;
}

std::vector<uint32_t> read_pixels(gpu::Context& ctx, const Canvas& canvas, int cw, int ch) {
    const VkDeviceSize bytes = VkDeviceSize(cw) * ch * 4;
    gpu::Buffer host(ctx, bytes, gpu::Memory::Host);
    gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(canvas.pixels()), host, bytes);
    std::vector<uint32_t> out(size_t(cw) * ch);
    std::memcpy(out.data(), host.data(), bytes);
    return out;
}

// Largest per-channel code difference; background pixels must match exactly (reported as 255 when they do not). At a
// tie (ties) a pixel is judged against the nearest of its candidates.
int max_diff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, const Ties* ties = nullptr) {
    const auto diff = [](uint32_t p, uint32_t q) {
        int d = 0;
        for (int shift : {0, 8, 16}) d = std::max(d, std::abs(int((p >> shift) & 255) - int((q >> shift) & 255)));
        return d;
    };
    int worst = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if ((a[i] == kCanvasBackground) != (b[i] == kCanvasBackground)) return 255;
        int d = diff(a[i], b[i]);
        if (ties)
            for (uint32_t t : (*ties)[i]) d = std::min(d, diff(a[i], t));
        worst = std::max(worst, d);
        if ((a[i] >> 24) != 255) return 255;
    }
    return worst;
}

size_t tie_pixels(const Ties& ties) {
    return size_t(std::count_if(ties.begin(), ties.end(), [](const auto& t) { return !t.empty(); }));
}

Mat3 identity() { return {{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}}; }

std::unique_ptr<gpu::Buffer> upload(gpu::Context& ctx, const void* data, size_t bytes) {
    auto buf = std::make_unique<gpu::Buffer>(ctx, bytes, gpu::Memory::Host);
    std::memcpy(buf->data(), data, bytes);
    return buf;
}

void test_random_encoded(gpu::Context& ctx) {
    const int w = 37, h = 23, cw = 30, ch = 20;
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> data(size_t(w) * h * 3);
    LinImage lin{w, h, {}};
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        V3 p;
        for (int k = 0; k < 3; ++k) {
            data[3 * i + k] = uni(rng);
            p[k] = decode(data[3 * i + k]);
        }
        lin.px.push_back(p);
    }
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    Canvas canvas(ctx);
    DisplayLut none;
    for (double scale : {1.0, 1.37, 2.5, 0.6, 1.0 / 3})
        for (auto [ox, oy] : {std::pair{0.0, 0.0}, {3.0, 2.0}, {1.3, 0.7}, {-5.5, -4.25}}) {
            const CanvasView view{scale, ox, oy};
            canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
            Ties ties;
            const std::vector<uint32_t> want = reference(lin, 0, view, w, h, cw, ch, none, &ties);
            const int d = max_diff(read_pixels(ctx, canvas, cw, ch), want, &ties);
            std::cout << "encoded scale " << scale << " offset (" << ox << ", " << oy << "): worst code difference "
                      << d << " (" << tie_pixels(ties) << " pixels at an exact nearest tie)\n";
            CHECK(d <= 1);
        }
    // The source stretched onto a larger displayed image (the JPEG onto the full-resolution frame). Magnified (0.7) it
    // stays bilinear (Task 16 fix round 1): a preview at 300 % is not drawn as hard squares.
    const int iw = 41, ih = 26;
    for (double scale : {1.0, 1.4, 0.7}) {
        const CanvasView view{scale, 2.5, 1.5};
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, iw, ih, cw, ch);
        Ties ties;
        const std::vector<uint32_t> want = reference(lin, 0, view, iw, ih, cw, ch, none, &ties);
        const int d = max_diff(read_pixels(ctx, canvas, cw, ch), want, &ties);
        std::cout << "encoded stretched 37x23 -> 41x26 scale " << scale << ": worst code difference " << d << " ("
                  << tie_pixels(ties) << " pixels at an exact nearest tie)\n";
        CHECK(d <= 1);
    }
}

void test_flips(gpu::Context& ctx) {
    const int w = 5, h = 3;
    std::vector<uint32_t> data(size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) data[size_t(y) * w + x] = uint32_t(x * 40 + 10) | (uint32_t(y * 60 + 20) << 8) | (uint32_t((x + y * w) * 15) << 16) | (255u << 24);
    auto src = upload(ctx, data.data(), data.size() * 4);
    Canvas canvas(ctx);
    const int n = kCanvasMinSide;   // the image in the canvas's top-left corner (a smaller canvas shows the background only)
    for (int flip : {0, 3, 5, 6}) {
        const bool turned = flip == 5 || flip == 6;
        const int dw = turned ? h : w, dh = turned ? w : h;
        canvas.draw(*src, CanvasSource::Bgra8, w, h, flip, identity(), {1, 0, 0}, dw, dh, n, n);
        const auto got = read_pixels(ctx, canvas, n, n);
        int wrong = 0;
        for (int v = 0; v < dh; ++v)
            for (int u = 0; u < dw; ++u) {
                int sx = u, sy = v;
                if (flip == 3) sx = w - 1 - u, sy = h - 1 - v;
                if (flip == 6) sx = v, sy = h - 1 - u;
                if (flip == 5) sx = w - 1 - v, sy = u;
                if (got[size_t(v) * n + u] != data[size_t(sy) * w + sx]) ++wrong;
            }
        std::cout << "flip " << flip << ": " << wrong << " wrong pixels of " << dw * dh << "\n";
        CHECK_EQ(wrong, 0);
    }
}

void test_linear_aces(gpu::Context& ctx) {
    Canvas canvas(ctx);
    const int n = kCanvasMinSide;   // the 1x1 image is canvas pixel 0
    {
        const float v[3] = {0.5f, 0.5f, 0.5f};
        auto src = upload(ctx, v, sizeof v);
        canvas.draw(*src, CanvasSource::LinearAces, 1, 1, 0, identity(), {1, 0, 0}, 1, 1, n, n);
        const uint32_t px = read_pixels(ctx, canvas, n, n)[0];
        const double want = encode(0.5) * 255;   // 0.7354 -> 187.5
        std::cout << "linear aces 0.5 -> " << (px & 255) << ", " << ((px >> 8) & 255) << ", " << ((px >> 16) & 255) << " (expect " << want << ")\n";
        for (int shift : {0, 8, 16}) CHECK(std::abs(double((px >> shift) & 255) - want) <= 1.0);
    }
    {   // the matrix rows: out.r = aces.g, out.g = aces.b, out.b = aces.r
        const float v[3] = {0.2f, 0.5f, 0.8f};
        auto src = upload(ctx, v, sizeof v);
        const Mat3 m{{{{0, 1, 0}, {0, 0, 1}, {1, 0, 0}}}};
        canvas.draw(*src, CanvasSource::LinearAces, 1, 1, 0, m, {1, 0, 0}, 1, 1, n, n);
        const uint32_t px = read_pixels(ctx, canvas, n, n)[0];
        const double want[3] = {encode(0.5) * 255, encode(0.8) * 255, encode(0.2) * 255};   // r, g, b
        CHECK(std::abs(double((px >> 16) & 255) - want[0]) <= 1.0);
        CHECK(std::abs(double((px >> 8) & 255) - want[1]) <= 1.0);
        CHECK(std::abs(double(px & 255) - want[2]) <= 1.0);
    }
}

void test_lut(gpu::Context& ctx) {
    const int w = 16, h = 12, cw = kCanvasMinSide, ch = kCanvasMinSide;   // a 16x12 canvas would show the background only
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> data(size_t(w) * h * 3);
    LinImage lin{w, h, {}};
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        V3 p;
        for (int k = 0; k < 3; ++k) {
            data[3 * i + k] = uni(rng);
            p[k] = decode(data[3 * i + k]);
        }
        lin.px.push_back(p);
    }
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    const CanvasView view{1.5, 0.5, 0.25};
    Canvas canvas(ctx);
    canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    const auto none = read_pixels(ctx, canvas, cw, ch);

    canvas.set_lut(identity_lut(17));
    canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    const int d_identity = max_diff(read_pixels(ctx, canvas, cw, ch), none);
    std::cout << "identity LUT vs no LUT: worst code difference " << d_identity << "\n";
    CHECK(d_identity == 0);

    DisplayLut blue = identity_lut(17);   // every node outputs its blue coordinate in all three channels
    for (size_t i = 0; i < blue.rgba.size(); i += 4) blue.rgba[i] = blue.rgba[i + 1] = blue.rgba[i + 2];
    canvas.set_lut(blue);
    canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    const auto got = read_pixels(ctx, canvas, cw, ch);
    int grey_wrong = 0;
    for (size_t i = 0; i < got.size(); ++i) {
        const uint32_t r = (got[i] >> 16) & 255, g = (got[i] >> 8) & 255, b = got[i] & 255;
        if (r != g || g != b) ++grey_wrong;
    }
    std::cout << "blue LUT: " << grey_wrong << " pixels with R != G or G != B\n";
    CHECK_EQ(grey_wrong, 0);
    // ... and the grey is the identity result's blue channel.
    int blue_diff = 0;
    for (size_t i = 0; i < got.size(); ++i) blue_diff = std::max(blue_diff, std::abs(int(got[i] & 255) - int(none[i] & 255)));
    std::cout << "blue LUT grey vs the unprocessed blue channel: worst code difference " << blue_diff << "\n";
    CHECK(blue_diff <= 1);

    // A non-trivial LUT against the CPU twin.
    DisplayLut warp = identity_lut(9);
    std::mt19937 wr(11);
    for (size_t i = 0; i < warp.rgba.size(); i += 4)
        for (int k = 0; k < 3; ++k) warp.rgba[i + k] = std::clamp(warp.rgba[i + k] + 0.1f * (uni(wr) - 0.5f), 0.f, 1.f);
    canvas.set_lut(warp);
    canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    const int d = max_diff(read_pixels(ctx, canvas, cw, ch), reference(lin, 0, view, w, h, cw, ch, warp));
    std::cout << "random 9^3 LUT vs lut_lookup: worst code difference " << d << "\n";
    CHECK(d <= 1);
}

void test_background_and_views(gpu::Context& ctx) {
    const float px[4 * 3] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    auto src = upload(ctx, px, sizeof px);
    Canvas canvas(ctx);
    const int cw = 20, ch = 16;
    const CanvasView fit = fit_view(2, 2, cw, ch);
    canvas.draw(*src, CanvasSource::Encoded, 2, 2, 0, identity(), fit, 2, 2, cw, ch);
    const auto got = read_pixels(ctx, canvas, cw, ch);
    CHECK_EQ(got[0], kCanvasBackground);
    CHECK_EQ(got[size_t(cw) * ch - 1], kCanvasBackground);
    CHECK_EQ(got[size_t(2) * cw + cw / 2], 0xFFFFFFFFu);   // the white image in the middle
    CHECK_EQ(kCanvasBackground, 0xFF1E1E1Eu);
    int white = 0;
    for (uint32_t p : got) white += p == 0xFFFFFFFFu;
    CHECK_EQ(white, 16 * 16);   // 2x2 image at scale 1/8 on a 20x16 canvas: letterboxed to 16x16

    const CanvasView one = one_to_one_view(100, 80, 30, 20, 5, 90);   // centre outside: clamped
    CHECK_EQ(one.scale, 1.0);
    CHECK_EQ(one.ox, 0.0);
    CHECK_EQ(one.oy, 60.0);
    const CanvasView small = one_to_one_view(10, 8, 30, 20, 5, 4);
    CHECK_EQ(small.ox, -10.0);
    CHECK_EQ(small.oy, -6.0);

    bool threw = false;
    const auto expect_throw = [&](auto&& f) {
        threw = false;
        try { f(); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
    };
    expect_throw([&] { canvas.draw(*src, CanvasSource::Encoded, 2, 2, 0, identity(), {1, 0, 0}, 2, 2, 0, 5); });
    expect_throw([&] { canvas.draw(*src, CanvasSource::Encoded, 2, 2, 1, identity(), {1, 0, 0}, 2, 2, 5, 5); });
    expect_throw([&] { canvas.draw(*src, CanvasSource::Encoded, 3, 3, 0, identity(), {1, 0, 0}, 3, 3, 5, 5); });   // 3x3x12 > 48
    expect_throw([&] { canvas.draw(*src, CanvasSource::Bgra8, 4, 4, 0, identity(), {1, 0, 0}, 4, 4, 5, 5); });     // 4x4x4 = 64 > 48
}

// P8-R28 (pre-flight F39): the exact case that tells nearest from bilinear. A black | white 2x1 source at scale 1/3 on
// a kCanvasMinSide canvas covers 6x3 canvas pixels; every one of them is exactly black or white (0 and 1 pass both
// conversions and the identity LUT unchanged), 9 of each. Bilinear would blend greys between them. The rest is the
// background.
void test_nearest_exact(gpu::Context& ctx) {
    const float px[2 * 3] = {0, 0, 0, 1, 1, 1};
    auto src = upload(ctx, px, sizeof px);
    Canvas canvas(ctx);
    const int n = kCanvasMinSide;
    canvas.draw(*src, CanvasSource::Encoded, 2, 1, 0, identity(), {1.0 / 3, 0, 0}, 2, 1, n, n);
    int black = 0, white = 0, other = 0;
    for (uint32_t p : read_pixels(ctx, canvas, n, n)) {
        if (p == kCanvasBackground) continue;
        (p == 0xFF000000u ? black : p == 0xFFFFFFFFu ? white : other) += 1;
    }
    std::cout << "nearest black|white 2x1 at scale 1/3: " << black << " black, " << white << " white, " << other
              << " other (expect 9, 9, 0)\n";
    CHECK(black == 9 && white == 9 && other == 0);
}

// P8-R4 fit inset (pure): the photo fitted into the canvas less the inset on every side, centred; 0 is the old fit;
// the inset shrinks so kCanvasMinSide stays inside.
void test_fit_inset() {
    // Task 5's window at 150 %: inset round(13 x 1.5) = 20; the height decides (1860 - 2 x 20), the photo's top is at
    // canvas y 20 and its left at (2889 - 7028 x 1820 / 4688) / 2 = 80.28.
    const CanvasView v = fit_view(7028, 4688, 2889, 1860, 20);
    CHECK_NEAR(v.scale, 4688.0 / 1820, 1e-12);
    CHECK_NEAR(-v.oy / v.scale, 20, 1e-9);
    CHECK_NEAR(-v.ox / v.scale, (2889 - 7028 * 1820.0 / 4688) / 2, 1e-9);
    const CanvasView w = fit_view(4000, 1000, 1000, 1000, 20);   // the width decides: 960 wide from x 20
    CHECK_NEAR(w.scale, 4000.0 / 960, 1e-12);
    CHECK_NEAR(-w.ox / w.scale, 20, 1e-9);
    const CanvasView a = fit_view(4256, 2848, 1000, 700), b = fit_view(4256, 2848, 1000, 700, 0);
    CHECK(a.scale == b.scale && a.ox == b.ox && a.oy == b.oy);
    CHECK_NEAR(-a.ox / a.scale, 0, 1e-9);   // no inset: the old fit, the long side from edge to edge
    const CanvasView t = fit_view(100, 100, 30, 30, 20);   // 30 - 2 x 20 < 16: the inset shrinks to (30 - 16) / 2 = 7
    CHECK_NEAR(t.scale, 100.0 / kCanvasMinSide, 1e-12);
    CHECK_NEAR(-t.ox / t.scale, 7, 1e-9);
    // plan 22 (R95-1): image_rect of the fit above: rows 20 .. 1839, columns from the first centre past 80.28
    const CanvasRect r = image_rect(v, 7028, 4688, 2889, 1860);
    CHECK(r.x == 80 && r.y == 20 && r.h == 1820);
    CHECK_EQ(r.w, 2809 - 80);   // the image ends at 80.28 + 2728.44 = 2808.72: column 2808's centre (2808.5) is the last inside
    const CanvasRect z = image_rect(one_to_one_view(100, 80, 30, 20, 50, 40), 100, 80, 30, 20);   // the image beyond the canvas: clamped
    CHECK(z.x == 0 && z.y == 0 && z.w == 30 && z.h == 20);
    const CanvasRect none = image_rect(fit_view(100, 80, 0, 0), 100, 80, 0, 0);
    CHECK(none.w == 0 && none.h == 0);
    // plan 35: the picture with its film border's margins (shares of its sides) is what is fitted, still centred
    const CanvasView m = fit_view(900, 600, 1000, 800, {20, 0.1, 0.2});
    CHECK_NEAR(m.scale, std::max(900 * 1.2 / 960, 600 * 1.4 / 760), 1e-12);
    CHECK_NEAR((450 - m.ox) / m.scale, 500, 1e-9);
    CHECK_NEAR((300 - m.oy) / m.scale, 400, 1e-9);
}

// plan 35: a film border's piece goes through the monitor LUT, another overlay does not
void test_overlay_lut(gpu::Context& ctx) {
    Canvas canvas(ctx);
    DisplayLut inverted = identity_lut(2);
    for (size_t i = 0; i < inverted.rgba.size(); i += 4)
        for (int k = 0; k < 3; ++k) inverted.rgba[i + k] = 1 - inverted.rgba[i + k];
    canvas.set_lut(inverted);
    const std::vector<uint32_t> px{0xFF102030u};
    const std::vector<OverlayPicture> pictures{{0, 0, 1, 1, px, true}, {1, 0, 1, 1, px}};
    const std::vector<uint32_t> packed = pack_overlays(pictures);
    auto ov = upload(ctx, packed.data(), packed.size() * 4);
    const std::vector<float> blank(3, 0.f);
    auto src = upload(ctx, blank.data(), blank.size() * sizeof(float));
    canvas.draw(*src, CanvasSource::Encoded, 1, 1, 0, identity(), CanvasView{1, 2, 2}, 1, 1, 16, 16, {}, ov.get());   // background only
    const std::vector<uint32_t> out = read_pixels(ctx, canvas, 16, 16);
    CHECK_EQ(out[0], 0xFFEFDFCFu);
    CHECK_EQ(out[1], 0xFF102030u);
    CHECK_EQ(out[2], kCanvasBackground);
}

// A canvas side under kCanvasMinSide draws the background only (final review): fitted, one such canvas pixel covers up
// to the whole photo, summed by one shader invocation (a GPU timeout). Each case has pixels whose centre lies inside the
// fitted image, so without the rule they would be drawn. At kCanvasMinSide the image is drawn; its GPU time is printed.
void test_tiny_canvas(gpu::Context& ctx) {
    const int w = 4256, h = 2848;
    const VkDeviceSize bytes = VkDeviceSize(w) * h * 12;
    gpu::Buffer src(ctx, bytes, gpu::Memory::Device);
    {
        gpu::Buffer host(ctx, bytes, gpu::Memory::Host);
        float* f = static_cast<float*>(host.data());
        for (size_t i = 0; i < size_t(w) * h * 3; ++i) f[i] = float(i % 251) / 250.f;
        gpu::copy_buffer(ctx, host, src, bytes);
    }   // ~Buffer flushes the copy
    Canvas canvas(ctx);
    const auto inside = [&](int cw, int ch) {   // canvas pixels whose centre lies inside the fitted image
        const CanvasView v = fit_view(w, h, cw, ch);
        int n = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const double cx = v.ox + (x + 0.5) * v.scale, cy = v.oy + (y + 0.5) * v.scale;
                n += cx >= 0 && cy >= 0 && cx < w && cy < h;
            }
        return n;
    };
    const auto drawn = [&](int cw, int ch) {   // pixels that are not the background
        canvas.draw(src, CanvasSource::Encoded, w, h, 0, identity(), fit_view(w, h, cw, ch), w, h, cw, ch);
        int n = 0;
        for (uint32_t p : read_pixels(ctx, canvas, cw, ch)) n += p != kCanvasBackground;
        return n;
    };
    CHECK_EQ(kCanvasMinSide, 16);
    // The 15-px cases first: when they draw, the test stops before the 1-px ones, whose one footprint of about the whole
    // photo could reach a GPU timeout.
    for (auto [cw, ch] : {std::pair{15, 601}, {601, 15}, {1, 601}, {1, 1}, {901, 1}}) {
        const int in = inside(cw, ch), got = drawn(cw, ch);
        std::cout << "canvas " << cw << "x" << ch << " over 4256x2848: " << in << " pixel centres inside the image, "
                  << got << " drawn (expect 0)\n";
        CHECK(in > 0);
        CHECK_EQ(got, 0);
        if (got != 0) return;
    }
    const int in = inside(16, 601);
    ctx.set_profiling(true);
    const int got = drawn(16, 601);
    double gpu_ms = -1;
    for (const auto& r : ctx.take_profile())
        if (r.label.find("canvas") != std::string::npos) gpu_ms = std::max(gpu_ms, r.gpu_ms);
    ctx.set_profiling(false);
    std::cout << "canvas 16x601 over 4256x2848: " << in << " pixel centres inside the image, " << got << " drawn, "
              << gpu_ms << " ms GPU (printed only)\n";
    CHECK(in > 0);
    CHECK_EQ(got, in);
}

// The card's top corners (P8-R4, Review Focus 1): RenderThread::draw's background-only view (Source::None: the view
// starts beyond a 1x1 image) on a 64x48 canvas with a card of radius 10. Outside the arcs: outside; the top, left and
// right edges (and the arcs): edge; the rest, the bottom row included: background. With CanvasCard{} every pixel is
// kCanvasBackground, as before the card existed.
void test_card_corners(gpu::Context& ctx) {
    const float px[3] = {0, 0, 0};
    auto src = upload(ctx, px, sizeof px);
    Canvas canvas(ctx);
    const int cw = 64, ch = 48;
    const auto draw = [&](const CanvasCard& card) {
        canvas.draw(*src, CanvasSource::Encoded, 1, 1, 0, identity(), {1, 2, 2}, 1, 1, cw, ch, card);
        return read_pixels(ctx, canvas, cw, ch);
    };
    const auto got = draw(CanvasCard{0xFF101010, 0xFF202020, 0xFF303030, 10});
    struct Point {
        int x, y;
        uint32_t want;
    };
    // A grey blended as the pass blends in a corner (P8-R4): d from the arc's centre (10, 10) to the pixel centre; the
    // background turns to edge past r - 1 and the edge to outside past r, each over one px. (2,4): d 9.30, 80 % edge;
    // (1,4): d 10.12, 62 % outside.
    const auto blended = [](int x, int y) {
        const double d = std::hypot(x + 0.5 - 10, y + 0.5 - 10);
        const double to_edge = std::clamp(d - 10 + 1.5, 0.0, 1.0), to_outside = std::clamp(d - 10 + 0.5, 0.0, 1.0);
        const double g = (0x10 + (0x30 - 0x10) * to_edge) * (1 - to_outside) + 0x20 * to_outside;
        const uint32_t v = uint32_t(std::lround(g));
        return 0xFF000000u | v << 16 | v << 8 | v;
    };
    const Point points[] = {{0, 0, 0xFF202020},   {63, 0, 0xFF202020},  {1, 1, 0xFF202020},   {32, 0, 0xFF303030},
                            {20, 0, 0xFF303030},  {0, 24, 0xFF303030},  {63, 24, 0xFF303030}, {0, 47, 0xFF303030},
                            {63, 47, 0xFF303030}, {32, 24, 0xFF101010}, {32, 47, 0xFF101010},
                            {8, 8, 0xFF101010},   {55, 8, 0xFF101010},   // inside the corner squares, inside the arcs
                            {2, 4, blended(2, 4)}, {1, 4, blended(1, 4)}, {61, 4, blended(2, 4)}};   // on the arcs
    std::cout << "card corners 64x48 r 10:";
    for (const Point& p : points) {
        const uint32_t v = got[size_t(p.y) * cw + p.x];
        std::cout << " (" << p.x << "," << p.y << ")=" << std::hex << v << std::dec;
        CHECK_EQ(v, p.want);
    }
    std::cout << "\n";
    int other = 0;
    for (uint32_t p : draw(CanvasCard{})) other += p != kCanvasBackground;
    std::cout << "card corners with CanvasCard{}: " << other << " pixels other than kCanvasBackground (expect 0)\n";
    CHECK_EQ(other, 0);
}

// P8-R29: the overlay picture (binding 4: x, y, w, h, then w*h premultiplied B,G,R,A) over the drawn canvas, after the
// LUT and the card: out = overlay + (1 - a) * out per channel, rounded; outside it every pixel as drawn without one.
// The canvas is 20 x kCanvasMinSide with a fitted photo under the overlay (a 20 x 12 canvas would draw the background
// alone, kCanvasMinSide).
void test_overlay(gpu::Context& ctx) {
    const int w = 10, h = 8, cw = 20, ch = kCanvasMinSide;
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> data(size_t(w) * h * 3);
    for (float& v : data) v = uni(rng);
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    Canvas canvas(ctx);
    const CanvasView fit = fit_view(w, h, cw, ch);
    const auto draw = [&](const CanvasCard& card, const gpu::Buffer* ov) {
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), fit, w, h, cw, ch, card, ov);
        return read_pixels(ctx, canvas, cw, ch);
    };
    const auto bgra = [](uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return b | g << 8 | r << 16 | a << 24; };
    // A 4 x 3 picture: black at 0.60 (premultiplied (0, 0, 0, 153)), opaque white, and one half-covered grey.
    const auto picture = [&](uint32_t x, uint32_t y) {
        std::vector<uint32_t> p = {x, y, 4, 3};
        for (int i = 0; i < 12; ++i)
            p.push_back(i == 5 ? bgra(40, 80, 120, 128) : i % 2 ? bgra(255, 255, 255, 255) : bgra(0, 0, 0, 153));
        return p;
    };
    // round(overlay + (1 - a / 255) * under) per channel inside the picture at (x, y); under elsewhere.
    const auto expected = [&](const std::vector<uint32_t>& under, const std::vector<uint32_t>& p) {
        std::vector<uint32_t> out = under;
        for (int j = 0; j < 3; ++j)
            for (int i = 0; i < 4; ++i) {
                const uint32_t o = p[4 + size_t(j) * 4 + i], u = under[size_t(p[1] + j) * cw + p[0] + i];
                const double k = 1 - (o >> 24) / 255.0;
                uint32_t v = 255u << 24;
                for (const int shift : {0, 8, 16})
                    v |= uint32_t(std::lround(((o >> shift) & 255) + k * ((u >> shift) & 255))) << shift;
                out[size_t(p[1] + j) * cw + p[0] + i] = v;
            }
        return out;
    };
    const auto count_diff = [](const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        int n = 0;
        for (size_t i = 0; i < a.size(); ++i) n += a[i] != b[i];
        return n;
    };
    // (a) No overlay (nullptr) and an empty one (w = 0) draw exactly what the pass drew before overlays existed.
    const std::vector<uint32_t> plain = draw(CanvasCard{}, nullptr);
    const std::vector<uint32_t> empty = pack_overlays(std::vector<OverlayPicture>{{6, 4, 0, 3, {}}});   // w = 0: dropped
    CHECK_EQ(empty.size(), size_t(1));
    auto none = upload(ctx, empty.data(), empty.size() * 4);
    const int d_none = count_diff(draw(CanvasCard{}, none.get()), plain);
    // (b) The picture at (6, 4), over the photo.
    const std::vector<uint32_t> p = picture(6, 4);
    const auto packed = [](const std::vector<uint32_t>& q) {   // the picture (header, pixels) as binding 4's words
        const OverlayPicture pic{int(q[0]), int(q[1]), int(q[2]), int(q[3]), std::span<const uint32_t>(q).subspan(4)};
        return pack_overlays(std::span<const OverlayPicture>(&pic, 1));
    };
    const std::vector<uint32_t> packed_p = packed(p);
    auto ov = upload(ctx, packed_p.data(), packed_p.size() * 4);
    const std::vector<uint32_t> want = expected(plain, p);
    const int d_photo = count_diff(draw(CanvasCard{}, ov.get()), want);
    // (c) At (0, 0) over the card's top-left corner (its arc, edge and the ground beyond it).
    const CanvasCard card{0xFF101010, 0xFF202020, 0xFF303030, 6};
    const std::vector<uint32_t> carded = draw(card, nullptr), q = picture(0, 0);
    const std::vector<uint32_t> packed_q = packed(q);
    auto ov_corner = upload(ctx, packed_q.data(), packed_q.size() * 4);
    const int d_card = count_diff(draw(card, ov_corner.get()), expected(carded, q));
    const int moved = count_diff(plain, want);   // the picture does change the pixels it covers
    std::cout << "overlay: empty " << d_none << ", over the photo " << d_photo << ", over the card corner " << d_card
              << " pixels off (expect 0, 0, 0); " << moved << " of 12 covered pixels changed\n";
    CHECK_EQ(d_none, 0);
    CHECK_EQ(d_photo, 0);
    CHECK_EQ(d_card, 0);
    CHECK_EQ(moved, 12);
}

uint64_t fnv(const std::vector<uint32_t>& v, uint64_t h = 1469598103934665603ull) {
    for (uint32_t x : v)
        for (int s = 0; s < 32; s += 8) h = (h ^ ((x >> s) & 255)) * 1099511628211ull;
    return h;
}

// P11-R13: CanvasMarks{} is the pass as it was before marks existed. The hash is of this scene drawn at the commit before
// marks (BASE 31e02ed built with the old binding-4 header on this same scene; output kept in buildplan11-t9-base-hash.txt): an Encoded source through a random 9^3
// LUT, a card and a picture overlay at a fitted-with-inset, a magnifying and a minifying view, then a flipped Bgra8 source
// and a LinearAces one. `marks` on every draw (CanvasMarks{} for the hash above).
uint64_t marks_off_hash(gpu::Context& ctx, const CanvasMarks& marks) {
    const int w = 40, h = 30, cw = 64, ch = 40;
    std::mt19937 rng(21);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> data(size_t(w) * h * 3);
    for (float& v : data) v = uni(rng);
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    Canvas canvas(ctx);
    DisplayLut warp = identity_lut(9);
    for (size_t i = 0; i < warp.rgba.size(); i += 4)
        for (int k = 0; k < 3; ++k) warp.rgba[i + k] = std::clamp(warp.rgba[i + k] + 0.1f * (uni(rng) - 0.5f), 0.f, 1.f);
    canvas.set_lut(warp);
    const CanvasCard card{0xFF101010, 0xFF202020, 0xFF303030, 6};
    std::vector<uint32_t> pixels;
    for (int i = 0; i < 12; ++i) pixels.push_back(i % 2 ? 0xFFFFFFFFu : 0x99000000u);
    const OverlayPicture pic{10, 8, 4, 3, pixels};
    const std::vector<uint32_t> packed = pack_overlays(std::span<const OverlayPicture>(&pic, 1));
    auto ov = upload(ctx, packed.data(), packed.size() * 4);
    uint64_t hash = 1469598103934665603ull;
    for (const CanvasView& view : {fit_view(w, h, cw, ch, 4), CanvasView{0.5, 3, 2}, CanvasView{2.5, -4, 1}}) {
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, card, ov.get(), marks);
        hash = fnv(read_pixels(ctx, canvas, cw, ch), hash);
    }
    std::vector<uint32_t> bgra(size_t(20) * 12);
    for (uint32_t& v : bgra) v = 0xFF000000u | uint32_t(uni(rng) * 16777215.f);
    auto bs = upload(ctx, bgra.data(), bgra.size() * 4);
    canvas.draw(*bs, CanvasSource::Bgra8, 20, 12, 6, identity(), fit_view(12, 20, cw, ch), 12, 20, cw, ch, {}, nullptr, marks);
    hash = fnv(read_pixels(ctx, canvas, cw, ch), hash);
    canvas.draw(*src, CanvasSource::LinearAces, w, h, 0, {{{{0.9, 0.1, 0}, {0, 1, 0}, {0, 0.2, 0.8}}}}, fit_view(w, h, cw, ch),
                w, h, cw, ch, {}, nullptr, marks);
    return fnv(read_pixels(ctx, canvas, cw, ch), hash);
}

void test_marks_off(gpu::Context& ctx) {
    const uint64_t hash = marks_off_hash(ctx, CanvasMarks{});
    std::cout << "marks off: hash " << hash << " (expect 2062132892012185329)\n";
    CHECK(hash == 2062132892012185329ull);
}

// Plan 15c task 4 (P15c-R5): an identity turn (cos 1, the two centres the same, at 0 and elsewhere) draws the pixels of no turn,
// and those of the pass before plan 15c (the marks-off hash above).
void test_turn_identity(gpu::Context& ctx) {
    CanvasMarks at_zero, elsewhere;
    at_zero.turn = CanvasTurn{};
    elsewhere.turn = CanvasTurn{1, 0, 13.3, 7.7, 13.3, 7.7};
    const uint64_t a = marks_off_hash(ctx, at_zero), b = marks_off_hash(ctx, elsewhere);
    std::cout << "canvas_turn_identity: hashes " << a << ", " << b << " (expect 2062132892012185329)\n";
    CHECK(a == 2062132892012185329ull);
    CHECK(b == 2062132892012185329ull);
}

// P15c-R5: a picture of a horizontal white band (rows 45..54 of 200 x 100, black elsewhere) turned by 10 degrees about its middle
// (+ = clockwise): along a frame row the band lies lower to the right by tan 10 deg per column; a frame corner whose image point is
// outside the picture is the background; a horizontal line mark stays on its own device row.
void test_turn_samples(gpu::Context& ctx) {
    const int w = 200, h = 100;
    std::vector<float> data(size_t(w) * h * 3, 0.f);
    for (int y = 45; y < 55; ++y)
        for (int x = 0; x < w; ++x)
            for (int k = 0; k < 3; ++k) data[(size_t(y) * w + x) * 3 + k] = 1.f;
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    Canvas canvas(ctx);
    const double a = 10 * 3.14159265358979323846 / 180;
    CanvasMarks m;
    m.turn = CanvasTurn{std::cos(a), std::sin(a), 100, 50, 100, 50};
    canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), CanvasView{1, 0, 0}, w, h, w, h, {}, nullptr, m);
    const auto got = read_pixels(ctx, canvas, w, h);
    const auto green = [&](int x, int y) { return double((got[size_t(y) * w + x] >> 8) & 255); };
    const auto band_row = [&](int x) {   // the band's centre row in column x, weighted by brightness over half (not the background)
        double s = 0, sy = 0;
        for (int y = 0; y < h; ++y) {
            const double v = std::max(0.0, green(x, y) - 128);
            s += v, sy += v * (y + 0.5);
        }
        return sy / s;
    };
    const double left = band_row(50), right = band_row(150), want = 100 * std::tan(a);
    std::cout << "canvas_turn_samples: band row " << left << " at x 50, " << right << " at x 150 (drop " << right - left
              << ", expect " << want << "); corner " << std::hex << got[0] << std::dec << "\n";
    CHECK(std::abs((right - left) - want) < 1.0);
    CHECK(std::abs((left + right) / 2 - 50) < 1.0);
    CHECK_EQ(got[0], kCanvasBackground);                   // frame (0.5, 0.5) -> image x -6.6: outside
    CHECK_EQ(got[size_t(h - 1) * w + w - 1], kCanvasBackground);
    CHECK(got[size_t(50) * w + 100] != kCanvasBackground);
    // a line mark at frame y 20.5 from x 30 to 170: device row 20 red there, rows 19 and 21 not
    m.segments = {{30.f, 20.5f, 170.f, 20.5f}};
    m.guide_colour = 0xFFFF0000u;
    canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), CanvasView{1, 0, 0}, w, h, w, h, {}, nullptr, m);
    const auto lined = read_pixels(ctx, canvas, w, h);
    int on = 0, off = 0;
    for (int x = 31; x < 170; ++x) {
        on += lined[size_t(20) * w + x] == 0xFFFF0000u;
        off += lined[size_t(19) * w + x] == 0xFFFF0000u || lined[size_t(21) * w + x] == 0xFFFF0000u;
    }
    std::cout << "canvas_turn_samples: line on row 20 " << on << " of 139, beside " << off << "\n";
    CHECK_EQ(on, 139);
    CHECK_EQ(off, 0);
}

// Spec item 122: the turned picture's own edge is smooth. A white picture (300 x 200) turned by 13.77 degrees in the middle of a
// 400 x 320 canvas, drawn 1:1, magnified and reduced: every pixel is the background and white mixed by the part of the pixel the
// picture covers (16 x 16 points a pixel), never a hard step.
void test_turn_edge(gpu::Context& ctx) {
    const int w = 300, h = 200, cw = 400, ch = 320;
    const std::vector<float> data(size_t(w) * h * 3, 1.f);
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    Canvas canvas(ctx);
    const double a = 13.77 * 3.14159265358979323846 / 180, co = std::cos(a), si = std::sin(a);
    for (const double scale : {1.0, 0.8, 1.7}) {
        const CanvasView view{scale, w / 2.0 - cw * scale / 2, h / 2.0 - ch * scale / 2};
        CanvasMarks m;
        m.turn = CanvasTurn{co, si, w / 2.0, h / 2.0, w / 2.0, h / 2.0};
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto got = read_pixels(ctx, canvas, cw, ch);
        const double bg = double((kCanvasBackground >> 8) & 255);
        double worst = 0;
        int edge = 0, hard = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                int in = 0;
                for (int j = 0; j < 16; ++j)
                    for (int i = 0; i < 16; ++i) {
                        const double dx = view.ox + (x + (i + 0.5) / 16) * scale - w / 2.0, dy = view.oy + (y + (j + 0.5) / 16) * scale - h / 2.0;
                        const double u = w / 2.0 + co * dx + si * dy, v = h / 2.0 + co * dy - si * dx;
                        in += u >= 0 && v >= 0 && u < w && v < h;
                    }
                const double cover = in / 256.0, is = (double((got[size_t(y) * cw + x] >> 8) & 255) - bg) / (255 - bg);
                worst = std::max(worst, std::abs(is - cover));
                if (cover > 0.3 && cover < 0.7) ++edge, hard += is <= 0.0 || is >= 1.0;
            }
        std::cout << "canvas_turn_edge: scale " << scale << ": " << edge << " half-covered pixels, " << hard << " hard, worst off by "
                  << worst << " of the pixel\n";
        CHECK(edge > 100);
        CHECK_EQ(hard, 0);
        CHECK(worst < 0.12);
    }
}

// A random Encoded image of `w` x `h`, values in [lo, hi].
struct Scene {
    int w, h;
    std::unique_ptr<gpu::Buffer> src;
    Scene(gpu::Context& ctx, int w_, int h_, unsigned seed, float lo = 0.f, float hi = 1.f) : w(w_), h(h_) {
        std::mt19937 rng(seed);
        std::uniform_real_distribution<float> uni(lo, hi);
        std::vector<float> data(size_t(w) * h * 3);
        for (float& v : data) v = uni(rng);
        src = upload(ctx, data.data(), data.size() * sizeof(float));
    }
};

// P11-R13: the guide lines, the aspect mask, the clipping cover and the split line, in image space.
void test_marks(gpu::Context& ctx) {
    constexpr uint32_t kRed = 0xFFFF0000u;
    // line: one vertical segment at image x 100.5 on a canvas whose column 50 is image x 100..101 (scale 1, ox 50): that
    // column in full colour, the columns beside it as drawn (coverage 1 - the distance from their centre, 0 there)
    {
        const int w = 200, h = 24, cw = 120, ch = 24;
        Scene sc(ctx, w, h, 31);
        Canvas canvas(ctx);
        const CanvasView view{1.0, 50, 0};
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        const auto plain = read_pixels(ctx, canvas, cw, ch);
        CanvasMarks m;
        m.segments = {{100.5f, 0.f, 100.5f, 24.f}};
        m.guide_colour = kRed;
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto got = read_pixels(ctx, canvas, cw, ch);
        int full = 0, beside = 0, elsewhere = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const uint32_t g = got[size_t(y) * cw + x], p = plain[size_t(y) * cw + x];
                if (x == 50) full += g == kRed;
                else if (x == 49 || x == 51) beside += g == p;
                else elsewhere += g != p;
            }
        std::cout << "marks line: " << full << " of " << ch << " rows full colour, beside as drawn " << beside << " of "
                  << 2 * ch << ", elsewhere changed " << elsewhere << "\n";
        CHECK_EQ(full, ch);
        CHECK_EQ(beside, 2 * ch);
        CHECK_EQ(elsewhere, 0);
        // a line between two columns (image x 101.0, half a pixel from both centres) blends half and half
        m.segments = {{101.0f, 0.f, 101.0f, 24.f}};
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto half = read_pixels(ctx, canvas, cw, ch);
        const uint32_t a = half[5 * cw + 50], p = plain[5 * cw + 50];
        int worst = 0;
        for (const int shift : {0, 8, 16}) {
            const double want = 0.5 * ((kRed >> shift) & 255) + 0.5 * ((p >> shift) & 255);
            worst = std::max(worst, int(std::abs(double((a >> shift) & 255) - want) + 0.5));
        }
        std::cout << "marks line: half coverage off by " << worst << " codes\n";
        CHECK(worst <= 1);
        // a premultiplied half-transparent colour over the pixel: c + cover * (guide + (1 - a) c - c)
        m.segments = {{100.5f, 0.f, 100.5f, 24.f}};
        m.guide_colour = 0x80800000u;   // premultiplied: r 128, a 128
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const uint32_t t = read_pixels(ctx, canvas, cw, ch)[7 * cw + 50], q = plain[7 * cw + 50];
        const int want_r = int(std::lround(128 + (1 - 128 / 255.0) * ((q >> 16) & 255)));
        const int want_g = int(std::lround((1 - 128 / 255.0) * ((q >> 8) & 255)));
        CHECK(std::abs(int((t >> 16) & 255) - want_r) <= 1);
        CHECK(std::abs(int((t >> 8) & 255) - want_g) <= 1);
        // kMaxSegments go; one more throws
        m.segments.assign(kMaxSegments, {10.f, 2.f, 20.f, 2.f});
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        m.segments.push_back({10.f, 2.f, 20.f, 2.f});
        bool threw = false;
        try {
            canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    // mask: a 2.39 frame on a 3:2 image (30 x 20 on a 60 x 40 canvas, scale 0.5): the band's pixel is the frame's
    // * (1 - 0.75) (+-1 code), inside unchanged
    {
        const int w = 30, h = 20, cw = 60, ch = 40;
        Scene sc(ctx, w, h, 32);
        Canvas canvas(ctx);
        const CanvasView view = fit_view(w, h, cw, ch);
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        const auto plain = read_pixels(ctx, canvas, cw, ch);
        const double y0 = h * (1 - 1.5 / 2.39) / 2;   // 3.7343...
        CanvasMarks m;
        m.mask = std::array<double, 4>{0, y0, double(w), h - y0};
        m.mask_colour = 191u << 24;   // black at 0.75
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto got = read_pixels(ctx, canvas, cw, ch);
        int band_wrong = 0, inside_changed = 0, band = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const double iy = (y + 0.5) * view.scale;   // the pixel centre's image y
                const uint32_t g = got[size_t(y) * cw + x], p = plain[size_t(y) * cw + x];
                if (iy < y0 || iy >= h - y0) {
                    ++band;
                    for (const int shift : {0, 8, 16}) {
                        const int want = int(std::lround((1 - 191 / 255.0) * ((p >> shift) & 255)));
                        band_wrong += std::abs(int((g >> shift) & 255) - want) > 1;
                    }
                } else {
                    inside_changed += g != p;
                }
            }
        std::cout << "marks mask: " << band << " band pixels, " << band_wrong << " channels off, " << inside_changed
                  << " inside pixels changed\n";
        CHECK(band > 0);
        CHECK_EQ(band_wrong, 0);
        CHECK_EQ(inside_changed, 0);
    }
    // letterbox: the mask never darkens the canvas outside the image (a 30 x 20 image in a 64 x 40 canvas)
    {
        const int w = 30, h = 20, cw = 64, ch = 40;
        Scene sc(ctx, w, h, 33);
        Canvas canvas(ctx);
        const CanvasView view = fit_view(w, h, cw, ch);
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        const auto plain = read_pixels(ctx, canvas, cw, ch);
        CanvasMarks m;
        m.mask = std::array<double, 4>{10, 5, 20, 15};
        m.mask_colour = 255u << 24;
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto got = read_pixels(ctx, canvas, cw, ch);
        int bg_changed = 0, black = 0;
        for (size_t i = 0; i < got.size(); ++i) {
            bg_changed += plain[i] == kCanvasBackground && got[i] != kCanvasBackground;
            black += got[i] == 0xFF000000u;
        }
        CHECK_EQ(bg_changed, 0);
        CHECK(black > 0);
    }
    // clip: an Encoded pixel at 1.0 with the white end 0.99 is clip_high, one at 0 is clip_low, one at 0.5 unchanged, and
    // one channel at an end is enough; the cover is for Encoded sources only
    {
        const int w = 20, h = kCanvasMinSide, cw = 20, ch = kCanvasMinSide;
        std::vector<float> data(size_t(w) * h * 3, 0.5f);
        const auto set = [&](int x, int y, float r, float g, float b) {
            data[3 * (size_t(y) * w + x)] = r, data[3 * (size_t(y) * w + x) + 1] = g, data[3 * (size_t(y) * w + x) + 2] = b;
        };
        set(1, 1, 1.f, 1.f, 1.f);       // the white end
        set(2, 1, 0.f, 0.f, 0.f);       // the black end
        set(3, 1, 1.f, 0.5f, 0.1f);     // one channel at the white end, one low: the white end wins
        set(4, 1, 0.5f, 0.5f, 0.f);     // one channel at the black end
        set(5, 1, 0.9f, 0.9f, 0.9f);    // 229.5 -> 230, below 251.95
        set(6, 1, 0.991f, 0.5f, 0.5f);  // 252.7 -> 253 >= 251.95: at the white end
        set(7, 1, 0.985f, 0.5f, 0.5f);  // 251.2 -> 251 < 251.95: not
        auto src = upload(ctx, data.data(), data.size() * sizeof(float));
        Canvas canvas(ctx);
        const CanvasView view{1.0, 0, 0};
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        const auto plain = read_pixels(ctx, canvas, cw, ch);
        CanvasMarks m;
        m.clip = std::array<float, 6>{0, 0, 0, 0.99f, 0.99f, 0.99f};
        m.clip_low = 0xFF4A73D8u, m.clip_high = 0xFFD9584Bu;
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto got = read_pixels(ctx, canvas, cw, ch);
        const auto at = [&](int x, int y) { return got[size_t(y) * cw + x]; };
        CHECK_EQ(at(1, 1), m.clip_high);
        CHECK_EQ(at(2, 1), m.clip_low);
        CHECK_EQ(at(3, 1), m.clip_high);
        CHECK_EQ(at(4, 1), m.clip_low);
        CHECK_EQ(at(5, 1), plain[size_t(1) * cw + 5]);
        CHECK_EQ(at(6, 1), m.clip_high);
        CHECK_EQ(at(7, 1), plain[size_t(1) * cw + 7]);
        int others = 0;   // the 0.5 grey: unchanged
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x)
                if (!(y == 1 && x >= 1 && x <= 7)) others += got[size_t(y) * cw + x] != plain[size_t(y) * cw + x];
        CHECK_EQ(others, 0);
        // a Bgra8 source is never covered
        std::vector<uint32_t> bgra(size_t(w) * h, 0xFFFFFFFFu);
        auto bs = upload(ctx, bgra.data(), bgra.size() * 4);
        canvas.draw(*bs, CanvasSource::Bgra8, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto bgra_got = read_pixels(ctx, canvas, cw, ch);
        CHECK_EQ(bgra_got[size_t(5) * cw + 5], 0xFFFFFFFFu);
        // a white end of 0.5 puts the 0.5 grey (127.5 -> 128 >= 127) at the white end
        m.clip = std::array<float, 6>{0, 0, 0, 0.5f, 0.5f, 0.5f};
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, m);
        const auto grey_got = read_pixels(ctx, canvas, cw, ch);
        CHECK_EQ(grey_got[size_t(10) * cw + 10], m.clip_high);
    }
    // split: two draws (x0 = 0, x1 = 50, then x0 = 50) of two sources: columns < 50 from the first, > 50 from the second,
    // column 50 white; the clipping cover only from the split on
    {
        const int w = 100, h = kCanvasMinSide, cw = 100, ch = kCanvasMinSide;
        Scene a(ctx, w, h, 41), b(ctx, w, h, 42, 0.2f, 0.8f);
        Canvas canvas(ctx);
        const CanvasView view{1.0, 0, 0};
        canvas.draw(*a.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        const auto pa = read_pixels(ctx, canvas, cw, ch);
        canvas.draw(*b.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        const auto pb = read_pixels(ctx, canvas, cw, ch);
        std::vector<float> ones(size_t(w) * h * 3, 1.f);
        auto white = upload(ctx, ones.data(), ones.size() * sizeof(float));
        CanvasMarks m;
        m.split_x = 50;
        const auto halves = [&](const gpu::Buffer& left, const gpu::Buffer& right, const CanvasMarks& marks) {
            CanvasMarks l = marks, r = marks;   // the same marks, the two halves' columns
            l.x0 = 0, l.x1 = 50;
            r.x0 = 50;
            canvas.draw(left, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, l);
            canvas.draw(right, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, r);
            return read_pixels(ctx, canvas, cw, ch);
        };
        const auto got = halves(*a.src, *b.src, m);
        int left_wrong = 0, right_wrong = 0, line = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const uint32_t g = got[size_t(y) * cw + x];
                if (x < 50) left_wrong += g != pa[size_t(y) * cw + x];
                else if (x == 50) line += g == 0xFFFFFFFFu;
                else right_wrong += g != pb[size_t(y) * cw + x];
            }
        std::cout << "marks split: left " << left_wrong << ", right " << right_wrong << " pixels off, line " << line << " of "
                  << ch << "\n";
        CHECK_EQ(left_wrong, 0);
        CHECK_EQ(right_wrong, 0);
        CHECK_EQ(line, ch);
        // without a split_x the halves are the two sources and no line is drawn
        const auto plain2 = halves(*a.src, *b.src, CanvasMarks{});
        CHECK(plain2[size_t(3) * cw + 50] == pb[size_t(3) * cw + 50]);
        // a draw writes only its columns [x0, x1): b everywhere, then a over [20, 50) alone
        canvas.draw(*b.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        CanvasMarks band;
        band.x0 = 20, band.x1 = 50;
        canvas.draw(*a.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, band);
        const auto banded = read_pixels(ctx, canvas, cw, ch);
        int band_wrong = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x)
                band_wrong += banded[size_t(y) * cw + x] != ((x >= 20 && x < 50 ? pa : pb)[size_t(y) * cw + x]);
        std::cout << "marks columns: " << band_wrong << " pixels off outside or inside [20, 50)\n";
        // Image Wipe: b over a by a share of x and y: 0 leaves a, 1 is b, between them both (rounded)
        canvas.draw(*a.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
        CanvasMarks wipe;
        wipe.wipe = std::array<float, 3>{0.05f, 0.1f, -2.f};
        canvas.draw(*b.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, wipe);
        const auto wiped = read_pixels(ctx, canvas, cw, ch);
        int wipe_wrong = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const double t = std::clamp(0.05 * (x + 0.5) + 0.1 * (y + 0.5) - 2, 0.0, 1.0);
                const size_t i = size_t(y) * cw + x;
                for (int s = 0; s < 24; s += 8) {
                    const int ca = (pa[i] >> s) & 255, cb = (pb[i] >> s) & 255, got8 = (wiped[i] >> s) & 255;
                    wipe_wrong += t <= 0 ? got8 != ca : t >= 1 ? got8 != cb : std::abs(got8 - (ca + (cb - ca) * t)) > 1.01;
                }
            }
        std::cout << "marks wipe: " << wipe_wrong << " channels off\n";
        CHECK_EQ(wipe_wrong, 0);
        CHECK_EQ(band_wrong, 0);
        // the cover: white on both sides, the cover on, split at 50: only the right of the line is covered
        m.clip = std::array<float, 6>{0, 0, 0, 1, 1, 1};
        m.clip_low = 0xFF0000FFu, m.clip_high = 0xFF00FF00u;
        const auto cov = halves(*white, *white, m);
        int left_covered = 0, right_covered = 0;
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                const uint32_t g = cov[size_t(y) * cw + x];
                left_covered += x < 50 && g == m.clip_high;
                right_covered += x > 50 && g == m.clip_high;
            }
        std::cout << "marks split clip: " << left_covered << " left pixels covered (expect 0), " << right_covered << " of "
                  << 49 * ch << " right\n";
        CHECK_EQ(left_covered, 0);
        CHECK_EQ(right_covered, 49 * ch);
    }
}

// Task 9 review M7: a flipped Bgra8 source (the embedded preview, stored 20 x 12, shown turned as 12 x 20): the mask and the
// lines are in the displayed image's pixels, not the stored ones. The mask's bands differ (3 and 5 rows) so a mask put in
// stored coordinates, or a mirrored one, lands elsewhere.
void test_marks_bgra_flip(gpu::Context& ctx) {
    const int sw = 20, sh = 12, iw = 12, ih = 20, cw = 60, ch = 100;
    std::mt19937 rng(51);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<uint32_t> bgra(size_t(sw) * sh);
    for (uint32_t& v : bgra) v = 0xFF000000u | uint32_t(uni(rng) * 16777215.f);
    auto bs = upload(ctx, bgra.data(), bgra.size() * 4);
    Canvas canvas(ctx);
    const CanvasView view = fit_view(iw, ih, cw, ch);   // the image fills the canvas: scale 0.2
    CHECK_NEAR(view.scale, 0.2, 1e-12);
    canvas.draw(*bs, CanvasSource::Bgra8, sw, sh, 6, identity(), view, iw, ih, cw, ch);
    const auto plain = read_pixels(ctx, canvas, cw, ch);
    CanvasMarks m;
    m.mask = std::array<double, 4>{0, 3, double(iw), 15};
    m.mask_colour = 191u << 24;
    m.segments = {{6.1f, 0.f, 6.1f, 20.f}};   // image x 6.1 = the middle of device column 30 (scale 0.2)
    m.guide_colour = 0xFFFFFFFFu;
    canvas.draw(*bs, CanvasSource::Bgra8, sw, sh, 6, identity(), view, iw, ih, cw, ch, {}, nullptr, m);
    const auto got = read_pixels(ctx, canvas, cw, ch);
    int line_wrong = 0, band_wrong = 0, inside_changed = 0, band = 0;
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            const uint32_t g = got[size_t(y) * cw + x], p = plain[size_t(y) * cw + x];
            if (x == 30) {
                line_wrong += g != 0xFFFFFFFFu;
                continue;
            }
            if (x == 29 || x == 31) continue;   // the line's anti-aliased neighbours
            const double iy = (y + 0.5) * view.scale;
            if (iy < 3 || iy >= 15) {
                ++band;
                for (const int shift : {0, 8, 16})
                    band_wrong += std::abs(int((g >> shift) & 255) - int(std::lround((1 - 191 / 255.0) * ((p >> shift) & 255)))) > 1;
            } else {
                inside_changed += g != p;
            }
        }
    std::cout << "marks bgra flip 6: line " << line_wrong << ", band " << band << " pixels " << band_wrong
              << " channels off, inside changed " << inside_changed << "\n";
    CHECK_EQ(line_wrong, 0);
    CHECK(band > 0);
    CHECK_EQ(band_wrong, 0);
    CHECK_EQ(inside_changed, 0);
}

// P11-R13: two overlay pictures (the I info overlay and the zoom percent) at their places, the second over the first where
// they meet; an empty first slot draws as the second alone.
void test_overlay_slots(gpu::Context& ctx) {
    const int w = 20, h = 12, cw = 20, ch = kCanvasMinSide;
    Scene sc(ctx, w, h, 51);
    Canvas canvas(ctx);
    const CanvasView view = fit_view(w, h, cw, ch);
    canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    const auto plain = read_pixels(ctx, canvas, cw, ch);
    const std::vector<uint32_t> first(6 * 4, 0x80000000u), second(3 * 3, 0xFF00FF00u);   // black at 0.5; opaque green
    const OverlayPicture pics[2] = {{2, 3, 6, 4, first}, {6, 5, 3, 3, second}};
    const auto drawn = [&](std::span<const OverlayPicture> p) {
        const std::vector<uint32_t> words = pack_overlays(p);
        auto ov = upload(ctx, words.data(), words.size() * 4);
        canvas.draw(*sc.src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, ov.get());
        return read_pixels(ctx, canvas, cw, ch);
    };
    const auto both = drawn(pics);
    int off = 0, blended = 0, green = 0;
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            const uint32_t g = both[size_t(y) * cw + x], p = plain[size_t(y) * cw + x];
            const bool in1 = x >= 2 && x < 8 && y >= 3 && y < 7, in2 = x >= 6 && x < 9 && y >= 5 && y < 8;
            if (in2) {
                green += g == 0xFF00FF00u;
            } else if (in1) {
                ++blended;
                for (const int shift : {0, 8, 16}) {
                    const int want = int(std::lround(0.5 * ((p >> shift) & 255)));
                    off += std::abs(int((g >> shift) & 255) - want) > 1;
                }
            } else {
                off += g != p;
            }
        }
    std::cout << "overlay slots: " << green << " of 9 second-picture pixels, " << blended << " first-picture pixels, " << off
              << " off\n";
    CHECK_EQ(green, 9);
    CHECK(blended > 0);
    CHECK_EQ(off, 0);
    // the second alone, and an empty first slot (w = 0): the same as the second alone
    const auto alone = drawn(std::span<const OverlayPicture>(&pics[1], 1));
    const OverlayPicture with_empty[2] = {{0, 0, 0, 0, {}}, pics[1]};
    CHECK(drawn(with_empty) == alone);
    CHECK(alone != plain);
    CHECK(drawn(std::span<const OverlayPicture>()) == plain);
}

// Plan 22 task 4 (R95-1): the Snap job's picture. A Canvas whose LUT was never set writes an Encoded picture as the 8-bit rounding of
// its values; on the Fit rectangle (image_rect, sub_view) it holds exactly the pixels the frame's own canvas pass draws there, and a
// canvas with a monitor LUT differs from it by the LUT alone.
void test_snap_bytes(gpu::Context& ctx) {
    // R across, G down, B the ticks: a 1-px column every 25 px
    const auto picture = [](int w, int h) {
        std::vector<float> d(size_t(w) * h * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float* p = &d[(size_t(y) * w + x) * 3];
                p[0] = float(x) / float(w - 1), p[1] = float(y) / float(h - 1), p[2] = x % 25 == 12 ? 1.f : 0.f;
            }
        return d;
    };
    const auto code = [](uint32_t px, int k) { return int((px >> (16 - 8 * k)) & 255); };   // k: 0 R, 1 G, 2 B
    {   // the canvas as large as the picture: every byte is the input rounded
        const int w = 97, h = 61;
        const std::vector<float> d = picture(w, h);
        auto src = upload(ctx, d.data(), d.size() * sizeof(float));
        const CanvasView v = fit_view(w, h, w, h);
        const CanvasRect r = image_rect(v, w, h, w, h);
        CHECK(r.x == 0 && r.y == 0 && r.w == w && r.h == h);
        Canvas canvas(ctx);
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), sub_view(v, r), w, h, r.w, r.h);
        const auto got = read_pixels(ctx, canvas, r.w, r.h);
        int worst = 0;
        size_t exact = 0;
        for (size_t i = 0; i < got.size(); ++i) {
            bool same = got[i] >> 24 == 255;
            for (int k = 0; k < 3; ++k) {
                const int e = int(std::lround(double(d[3 * i + k]) * 255)), dd = std::abs(code(got[i], k) - e);
                worst = std::max(worst, dd);
                same = same && dd == 0;
            }
            exact += same;
        }
        std::cout << "snap_bytes same size " << w << "x" << h << ": worst code difference from the rounded input " << worst << ", "
                  << exact << " of " << got.size() << " pixels exact\n";
        CHECK(worst <= 1);
    }
    // a frame at 0.6 x, the image's left (then its top) at a fraction of a canvas pixel
    struct Frame {
        int iw, ih, cw, ch, inset;
    };
    for (const Frame fr : {Frame{401, 250, 300, 164, 7}, Frame{400, 251, 260, 200, 10}}) {
        const std::vector<float> d = picture(fr.iw, fr.ih);
        auto src = upload(ctx, d.data(), d.size() * sizeof(float));
        const CanvasView v = fit_view(fr.iw, fr.ih, fr.cw, fr.ch, fr.inset);
        const CanvasRect r = image_rect(v, fr.iw, fr.ih, fr.cw, fr.ch);
        const CanvasView sv = sub_view(v, r);
        Canvas frame(ctx), snap(ctx);
        frame.draw(*src, CanvasSource::Encoded, fr.iw, fr.ih, 0, identity(), v, fr.iw, fr.ih, fr.cw, fr.ch);
        const auto f = read_pixels(ctx, frame, fr.cw, fr.ch);
        snap.draw(*src, CanvasSource::Encoded, fr.iw, fr.ih, 0, identity(), sv, fr.iw, fr.ih, r.w, r.h);
        const auto s = read_pixels(ctx, snap, r.w, r.h);
        // the rectangle is the image's: background outside it, none inside
        size_t wrong_edge = 0;
        std::vector<uint32_t> crop;
        for (int y = 0; y < fr.ch; ++y)
            for (int x = 0; x < fr.cw; ++x) {
                const bool in = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
                const uint32_t p = f[size_t(y) * fr.cw + x];
                wrong_edge += in == (p == kCanvasBackground);
                if (in) crop.push_back(p);
            }
        const int vs_frame = max_diff(s, crop);
        size_t exact = 0;
        for (size_t i = 0; i < s.size(); ++i) exact += s[i] == crop[i];
        // the ticks where the picture has them: the B centroid (linear light, area weights keep it) against the tick's centre
        double worst_pos = 0;
        int ticks = 0;
        const int row = r.h / 2;
        for (int t = 12; t < fr.iw; t += 25) {
            const double e = (t + 0.5 - sv.ox) / sv.scale;   // the tick's centre in snap px
            if (e < 4 || e > r.w - 4) continue;
            double sum = 0, at = 0;
            for (int i = int(e) - 3; i <= int(e) + 3; ++i) {
                const double b = decode(code(s[size_t(row) * r.w + i], 2) / 255.0);
                sum += b, at += b * (i + 0.5);
            }
            worst_pos = std::max(worst_pos, std::abs(at / sum - e));
            ++ticks;
        }
        // the mean colour (linear light), as codes
        double in_mean[3] = {}, out_mean[3] = {};
        for (size_t i = 0; i < d.size() / 3; ++i)
            for (int k = 0; k < 3; ++k) in_mean[k] += decode(d[3 * i + k]) / double(d.size() / 3);
        for (const uint32_t p : s)
            for (int k = 0; k < 3; ++k) out_mean[k] += decode(code(p, k) / 255.0) / double(s.size());
        double mean_diff = 0;
        for (int k = 0; k < 3; ++k) mean_diff = std::max(mean_diff, std::abs(encode(in_mean[k]) - encode(out_mean[k])) * 255);
        // a monitor LUT (a linear mix: tetrahedral interpolation is exact on it) differs from the snap by the LUT's share alone
        DisplayLut mix = identity_lut(9);
        for (size_t i = 0; i < mix.rgba.size(); i += 4) {
            const float rr = mix.rgba[i], gg = mix.rgba[i + 1], bb = mix.rgba[i + 2];
            mix.rgba[i] = 0.85f * rr + 0.1f * gg + 0.03f, mix.rgba[i + 1] = 0.9f * gg + 0.05f * bb + 0.02f, mix.rgba[i + 2] = 0.8f * bb + 0.1f * rr + 0.05f;
        }
        Canvas lut(ctx);
        lut.set_lut(mix);
        lut.draw(*src, CanvasSource::Encoded, fr.iw, fr.ih, 0, identity(), sv, fr.iw, fr.ih, r.w, r.h);
        const auto l = read_pixels(ctx, lut, r.w, r.h);
        int lut_share = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            const std::array<float, 3> m = lut_lookup(mix, {code(s[i], 0) / 255.f, code(s[i], 1) / 255.f, code(s[i], 2) / 255.f});
            for (int k = 0; k < 3; ++k) lut_share = std::max(lut_share, std::abs(code(l[i], k) - int(std::lround(std::clamp(m[k], 0.f, 1.f) * 255))));
        }
        std::cout << "snap_bytes " << fr.iw << "x" << fr.ih << " on " << fr.cw << "x" << fr.ch << " inset " << fr.inset << ": scale " << v.scale
                  << ", image left/top " << -v.ox / v.scale << "/" << -v.oy / v.scale << " -> rect " << r.x << "," << r.y << " " << r.w << "x" << r.h
                  << "; edge pixels wrong " << wrong_edge << "; vs the frame's pixels worst " << vs_frame << " (" << exact << " of " << s.size()
                  << " exact); " << ticks << " ticks, worst position " << worst_pos << " px; mean colour worst " << mean_diff
                  << " codes; with a LUT vs the LUT of the snap worst " << lut_share << "\n";
        CHECK_EQ(wrong_edge, size_t(0));
        CHECK(std::abs(r.w - std::lround(fr.iw * 0.6)) <= 1 && std::abs(r.h - std::lround(fr.ih * 0.6)) <= 1);
        CHECK(vs_frame <= 1);
        CHECK(ticks >= 10 && worst_pos <= 0.25);
        CHECK(mean_diff <= 1);
        CHECK(lut_share <= 1);
    }
}

// Plan 24 task 7 (P24-R13), mask_off_same: overlay_m nullptr is today's pass, byte for byte, even with an overlay colour set. With no
// other mark: the marks-off hash above. With every mark on (mask, guide lines, clipping cover, split, turn): the hash of this same
// scene drawn by the pass before the overlay existed (task 7's red state: the CanvasMarks fields added, canvas.comp and canvas.cpp
// unchanged; output kept in build/t24/t7-red.txt), 15779667052196160072 until item 122 made the turned picture's edge smooth: of the
// five drawings' pixels only those within half a pixel of that edge changed (410 of 12800; compared one by one, 2026-12-27).
void test_mask_off_same(gpu::Context& ctx) {
    CanvasMarks colour_only;   // an overlay colour and size, no m buffer
    colour_only.overlay_rgb = {1.f, 59 / 255.f, 48 / 255.f};
    colour_only.overlay_opacity = 0.5f;
    colour_only.overlay_w = 40, colour_only.overlay_h = 30;
    CanvasMarks every = colour_only;
    every.mask = std::array<double, 4>{4, 3, 30, 25};
    every.mask_colour = 191u << 24;
    every.segments = {{2.f, 2.f, 38.f, 27.f}, {20.5f, 0.f, 20.5f, 30.f}};
    every.guide_colour = 0x80808080u;
    every.clip = std::array<float, 6>{0.05f, 0.05f, 0.05f, 0.95f, 0.95f, 0.95f};
    every.clip_low = 0xFF4A73D8u, every.clip_high = 0xFFD9584Bu;
    every.split_x = 30;
    every.turn = CanvasTurn{std::cos(0.1), std::sin(0.1), 20, 15, 20, 15};
    const uint64_t a = marks_off_hash(ctx, colour_only), b = marks_off_hash(ctx, every);
    std::cout << "mask_off_same: hashes " << a << " (expect 2062132892012185329), " << b << " (expect 12892245929234819415)\n";
    CHECK(a == 2062132892012185329ull);
    CHECK(b == 12892245929234819415ull);
}

// mask_red: m = 1 over the left half of a random picture, 0 over the right, at scale 1 (one canvas pixel per picture pixel); the m
// buffer larger than W x H. R13's red (255, 59, 48) at 50 %: through an identity LUT the left is mix(print, red, 0.5) (+-1 code) and
// the right the pixels drawn without the overlay; through a squaring LUT the left is LUT(mix(print, red, 0.5)) (+-1), and most of it
// is not mix(LUT(print), red, 0.5) (the mix comes before the monitor LUT).
void test_mask_red(gpu::Context& ctx) {
    const int w = 20, h = 16, half = 10;
    std::mt19937 rng(41);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> data(size_t(w) * h * 3);
    for (float& v : data) v = uni(rng);
    auto src = upload(ctx, data.data(), data.size() * sizeof(float));
    std::vector<float> mv(size_t(w) * h + 37, 0.f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < half; ++x) mv[size_t(y) * w + x] = 1.f;
    auto mbuf = upload(ctx, mv.data(), mv.size() * sizeof(float));
    const std::array<float, 3> red{1.f, 59 / 255.f, 48 / 255.f};
    CanvasMarks marks;
    marks.overlay_m = mbuf.get(), marks.overlay_w = w, marks.overlay_h = h, marks.overlay_rgb = red, marks.overlay_opacity = 0.5f;
    Canvas canvas(ctx);
    const CanvasView view{1, 0, 0};
    const auto code = [](uint32_t p, int k) { return int((p >> (16 - 8 * k)) & 255); };   // k: 0 r, 1 g, 2 b
    const auto q = [](double v) { return int(std::lround(std::clamp(v, 0.0, 1.0) * 255)); };
    for (const bool square : {false, true}) {
        DisplayLut lut = identity_lut(17);
        if (square)
            for (size_t i = 0; i < lut.rgba.size(); i += 4)
                for (int k = 0; k < 3; ++k) lut.rgba[i + k] *= lut.rgba[i + k];
        canvas.set_lut(lut);
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, w, h);
        const auto plain = read_pixels(ctx, canvas, w, h);
        canvas.draw(*src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, w, h, {}, nullptr, marks);
        const auto got = read_pixels(ctx, canvas, w, h);
        int worst = 0, right_changed = 0, not_after = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                if (x >= half) {
                    right_changed += got[i] != plain[i];
                    continue;
                }
                std::array<float, 3> print{}, mixed{};
                for (int k = 0; k < 3; ++k) print[k] = data[3 * i + k], mixed[k] = 0.5f * print[k] + 0.5f * red[k];
                const std::array<float, 3> want = lut_lookup(lut, mixed), lut_first = lut_lookup(lut, print);
                int off_after = 0;
                for (int k = 0; k < 3; ++k) {
                    worst = std::max(worst, std::abs(code(got[i], k) - q(want[k])));
                    off_after = std::max(off_after, std::abs(code(got[i], k) - q(0.5 * std::clamp(lut_first[k], 0.f, 1.f) + 0.5 * red[k])));
                }
                not_after += off_after > 1;
            }
        std::cout << "mask_red (" << (square ? "squaring" : "identity") << " LUT): m = 1 off LUT(mix) by " << worst
                  << " codes, m = 0 pixels changed " << right_changed << ", m = 1 pixels unlike mix(LUT(print)) " << not_after << " of "
                  << half * h << "\n";
        CHECK(worst <= 1);
        CHECK_EQ(right_changed, 0);
        if (square) CHECK(not_after >= half * h / 2);
    }
}

// mask_zoom: a step from black to white at image column 22 (or row 18) in the picture, and the same step in m, at 100 % and fitted,
// the picture and m full size or half (stretched onto the image as a preview is): a pixel is more than half white in the picture
// exactly when it is more than half covered by m (white at opacity 1 over a black picture). Pixels whose sample centre lies within
// 1e-3 source px of the step (a tie) are left out.
void test_mask_zoom(gpu::Context& ctx) {
    const int iw = 64, ih = 48;
    Canvas canvas(ctx);
    struct Case {
        const char* name;
        int cw, ch;
        CanvasView view;
    };
    const Case cases[] = {{"100 %", 40, 30, one_to_one_view(iw, ih, 40, 30, iw / 2.0, ih / 2.0, 1)},
                          {"fit", 50, 41, fit_view(iw, ih, 50, 41)}};
    for (const int div : {1, 2})
        for (const bool rows : {false, true}) {
            const int w = iw / div, h = ih / div, e = (rows ? 18 : 22) / div;
            std::vector<float> pic(size_t(w) * h * 3), black(size_t(w) * h * 3, 0.f), mv(size_t(w) * h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t i = size_t(y) * w + x;
                    mv[i] = (rows ? y : x) >= e ? 1.f : 0.f;
                    for (int k = 0; k < 3; ++k) pic[3 * i + k] = mv[i];
                }
            auto ps = upload(ctx, pic.data(), pic.size() * sizeof(float));
            auto bs = upload(ctx, black.data(), black.size() * sizeof(float));
            auto ms = upload(ctx, mv.data(), mv.size() * sizeof(float));
            CanvasMarks marks;
            marks.overlay_m = ms.get(), marks.overlay_w = w, marks.overlay_h = h, marks.overlay_rgb = {1.f, 1.f, 1.f};
            marks.overlay_opacity = 1.f;
            for (const Case& c : cases) {
                canvas.draw(*ps, CanvasSource::Encoded, w, h, 0, identity(), c.view, iw, ih, c.cw, c.ch);
                const auto a = read_pixels(ctx, canvas, c.cw, c.ch);
                canvas.draw(*bs, CanvasSource::Encoded, w, h, 0, identity(), c.view, iw, ih, c.cw, c.ch, {}, nullptr, marks);
                const auto b = read_pixels(ctx, canvas, c.cw, c.ch);
                int bad = 0, on = 0, n = 0, ties = 0;
                for (int y = 0; y < c.ch; ++y)
                    for (int x = 0; x < c.cw; ++x) {
                        const double cx = c.view.ox + (x + 0.5) * c.view.scale, cy = c.view.oy + (y + 0.5) * c.view.scale;
                        if (cx < 0 || cy < 0 || cx >= iw || cy >= ih) continue;   // the background
                        if (std::abs((rows ? cy : cx) / div - e) < 1e-3) {
                            ++ties;
                            continue;
                        }
                        const size_t i = size_t(y) * c.cw + x;
                        const bool pic_on = (a[i] & 255) >= 188, m_on = (b[i] & 255) >= 128;   // linear 0.5 encodes to 187.5
                        bad += pic_on != m_on, on += pic_on, ++n;
                    }
                std::cout << "mask_zoom " << c.name << (div == 2 ? " stretched" : "") << (rows ? " rows" : " columns") << ": " << bad
                          << " of " << n << " pixels where m's step is not the picture's (" << on << " white, " << ties << " ties)\n";
                CHECK_EQ(bad, 0);
                CHECK(on > 0 && on < n);
            }
        }
}

void test_timing(gpu::Context& ctx) {
#ifdef NDEBUG
    const int w = 4256, h = 2848, cw = 3300, ch = 2054;
    const VkDeviceSize bytes = VkDeviceSize(w) * h * 12;
    gpu::Buffer host(ctx, bytes, gpu::Memory::Host);
    float* f = static_cast<float*>(host.data());
    for (size_t i = 0; i < size_t(w) * h * 3; ++i) f[i] = float(i % 251) / 250.f;
    gpu::Buffer src(ctx, bytes, gpu::Memory::Device);
    gpu::copy_buffer(ctx, host, src, bytes);
    Canvas canvas(ctx);
    canvas.set_lut(identity_lut(65));
    const CanvasView view = fit_view(w, h, cw, ch);
    canvas.draw(src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    ctx.flush();
    ctx.set_profiling(true);
    for (int i = 0; i < 5; ++i) canvas.draw(src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch);
    double best = 1e9;
    for (const auto& r : ctx.take_profile())
        if (r.label.find("canvas") != std::string::npos) best = std::min(best, r.gpu_ms);
    ctx.set_profiling(false);
    std::cout << "canvas 4256x2848 -> 3300x2054 (fit, 65^3 LUT): " << best << " ms GPU (expect <= 1 ms, printed only)\n";
    // P11-R13: the same with every mark on: 128 (a spiral's) and 256 segments of an ellipse, a mask, the clipping cover and a
    // split (two passes), printed only
    for (const size_t n : {size_t(128), kMaxSegments}) {
        CanvasMarks m;
        for (size_t i = 0; i < n; ++i) {
            const double a = 6.2831853 * double(i) / double(n), b = 6.2831853 * double(i + 1) / double(n);
            m.segments.push_back({float(2128 + 1800 * std::cos(a)), float(1424 + 1200 * std::sin(a)),
                                  float(2128 + 1800 * std::cos(b)), float(1424 + 1200 * std::sin(b))});
        }
        m.guide_colour = 0x80808080u;
        m.mask = std::array<double, 4>{0, 400, 4256, 2448};
        m.mask_colour = 191u << 24;
        m.clip = std::array<float, 6>{0, 0, 0, 0.99f, 0.99f, 0.99f};
        m.clip_low = 0xFF4A73D8u, m.clip_high = 0xFFD9584Bu;
        m.split_x = cw / 2;
        ctx.flush();
        ctx.set_profiling(true);
        for (int i = 0; i < 5; ++i) {
            CanvasMarks l = m, r = m;
            l.x1 = cw / 2, r.x0 = cw / 2;
            canvas.draw(src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, l);
            canvas.draw(src, CanvasSource::Encoded, w, h, 0, identity(), view, w, h, cw, ch, {}, nullptr, r);
        }
        double halves = 0, worst = 0;   // the two halves of one frame: their GPU times added, best frame
        std::vector<double> t;
        for (const auto& r : ctx.take_profile())
            if (r.label.find("canvas") != std::string::npos) t.push_back(r.gpu_ms);
        for (size_t i = 0; i + 1 < t.size(); i += 2) {
            const double frame = t[i] + t[i + 1];
            halves = halves == 0 ? frame : std::min(halves, frame);
            worst = std::max(worst, frame);
        }
        ctx.set_profiling(false);
        std::cout << "canvas with every mark, " << n << " segments, split in two passes: " << halves << " ms GPU best, "
                  << worst << " ms worst (printed only)\n";
    }
#else
    (void)ctx;
    std::cout << "canvas timing: printed in release only\n";
#endif
}

}  // namespace

int main() {
    test_fit_inset();
    gpu::Context ctx(false);
    test_random_encoded(ctx);
    test_nearest_exact(ctx);
    test_flips(ctx);
    test_linear_aces(ctx);
    test_lut(ctx);
    {   // plan 22 task 4: the Snap's canvas path under the validation layer
        gpu::Context vctx(true);
        test_snap_bytes(vctx);
        std::cout << "snap_bytes: " << vctx.validation_errors() << " Vulkan validation errors\n";
        CHECK_EQ(vctx.validation_errors(), 0u);
    }
    test_background_and_views(ctx);
    test_tiny_canvas(ctx);
    test_card_corners(ctx);
    test_overlay(ctx);
    test_marks_off(ctx);
    test_turn_identity(ctx);
    test_turn_samples(ctx);
    test_turn_edge(ctx);
    test_marks(ctx);
    test_marks_bgra_flip(ctx);
    test_overlay_slots(ctx);
    test_overlay_lut(ctx);
    test_mask_off_same(ctx);
    test_mask_red(ctx);
    test_mask_zoom(ctx);
    test_timing(ctx);
    return check_result();
}
