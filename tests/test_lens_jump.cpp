// lens_jump_units (plan 22d): the pieces of the lens-jump fix without a GPU or a file - F1's place of an embedded JPEG on the frame it
// covers (jpeg_place: sizes and offsets, the refusals) and its margins (fill_margins), the same place turned by every flip, F2's rule
// (jpeg_uncorrected: 0, 1, 17, absent, another make) and its picture (lens_preview: lens_geometry_fill<uint8_t> of the R,G,B codes, rounded,
// bit for bit, with a crop and a transform; its cost on an FX3-sized JPEG printed).
#include "check.hpp"
#include "app/reduce.hpp"
#include "engine/downscale.hpp"
#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using namespace otaru;
using namespace otaru::raw;

namespace {

uint32_t px(const Preview& p, int x, int y) {
    const uint8_t* q = p.bgra.data() + (size_t(y) * size_t(p.width) + size_t(x)) * 4;
    return uint32_t(q[0]) | uint32_t(q[1]) << 8 | uint32_t(q[2]) << 16 | uint32_t(q[3]) << 24;
}

// a jw x jh JPEG of distinct pixels placed by pl, its margins filled
Preview placed(const JpegPlace& pl, int jw, int jh, int flip) {
    Preview p;
    p.width = pl.w, p.height = pl.h, p.flip = flip;
    p.bgra.assign(size_t(pl.w) * size_t(pl.h) * 4, 0);
    for (int y = 0; y < jh; ++y)
        for (int x = 0; x < jw; ++x) {
            uint8_t* q = p.bgra.data() + (size_t(y + pl.y) * size_t(pl.w) + size_t(x + pl.x)) * 4;
            q[0] = uint8_t(x), q[1] = uint8_t(y), q[2] = uint8_t(x + y), q[3] = 255;
        }
    fill_margins(p.bgra, pl, jw, jh);
    return p;
}

std::shared_ptr<const LensProfile> sony(double bend) {
    LensProfile p{};
    p.source = LensSource::SonyEmbedded;
    Radial d;
    for (int i = 0; i <= 8; ++i) d.r.push_back(i / 8.0), d.v.push_back(1 + bend * (i / 8.0) * (i / 8.0));
    d.cache_tangents();
    p.distortion = d;
    return std::make_shared<const LensProfile>(p);
}

}  // namespace

int main() {
    {   // place: the A7 IV (7008 x 4672 on DefaultCrop (12, 8) of 7028 x 4688), the FX3 (4240 x 2832 on (8, 8) of 4256 x 2848), a reduced JPEG
        CHECK((jpeg_place(7028, 4688, 12, 8, 7008, 4672, 7008, 4672) == JpegPlace{7028, 4688, 12, 8}));
        CHECK((jpeg_place(4256, 2848, 8, 8, 4240, 2832, 4240, 2832) == JpegPlace{4256, 2848, 8, 8}));
        // 1616 x 1080 for 4240 x 2832: w = round(1616 * 4256 / 4240) = 1622, h = round(1080 * 2848 / 2832) = 1086, x = round(8 * 1616 / 4240) = 3
        CHECK((jpeg_place(4256, 2848, 8, 8, 4240, 2832, 1616, 1080) == JpegPlace{1622, 1086, 3, 3}));
        // Olympus: 3200 x 2400 on {12, 12, 5184, 3888} of 5240 x 3912
        CHECK((jpeg_place(5240, 3912, 12, 12, 5184, 3888, 3200, 2400) == JpegPlace{3235, 2415, 7, 7}));
    }
    {   // refused: today's stretch
        CHECK(jpeg_place(4256, 2848, 0, 0, 4256, 2848, 4256, 2848).w == 0);        // the whole frame
        CHECK(jpeg_place(4256, 2848, 8, 8, 0, 2832, 4240, 2832).w == 0);           // no crop
        CHECK(jpeg_place(4256, 2848, 8, 8, 4250, 2832, 4240, 2832).w == 0);        // leaves the frame
        CHECK(jpeg_place(4256, 2848, -1, 8, 4240, 2832, 4240, 2832).w == 0);
        CHECK(jpeg_place(4256, 2848, 8, 8, 4240, 2832, 1920, 1080).w == 0);        // 16:9 on 3:2: not the crop's shape
        CHECK(jpeg_place(4256, 2848, 8, 8, 4240, 2832, 1616, 1083).w != 0);        // 0.3 % off: taken
        CHECK(jpeg_place(4256, 2848, 8, 8, 4240, 2832, 1616, 1070).w == 0);        // 1 % off: not
        CHECK(jpeg_place(4256, 2848, 8, 8, 4240, 2832, 0, 0).w == 0);
    }
    {   // crafted RAWs (untrusted input): degenerate or oversize crops place nothing, no blown-up size
        CHECK(jpeg_place(4256, 2848, 8, 8, 4240, 0, 4240, 2832).w == 0);                       // ch 0
        CHECK(jpeg_place(4256, 2848, 8, 8, 1, 1, 1616, 1080).w == 0);                           // 1x1 crop
        CHECK(jpeg_place(4256, 2848, 8, 8, -4240, 2832, 4240, 2832).w == 0);                    // negative crop
        CHECK(jpeg_place(4256, 2848, 0xffff - 0x10000, 8, 4240, 2832, 4240, 2832).w == 0);      // 0xffff minus a margin
        CHECK(jpeg_place(INT_MAX, INT_MAX, INT_MAX - 10, 8, 20, 20, 20, 20).w == 0);            // left + cw past INT_MAX
        CHECK(jpeg_place(424000, 283200, 8, 8, 4240, 2832, 4240, 2832).w == 0);                // frame 100x the crop
        CHECK(jpeg_place(4700, 3150, 8, 8, 4240, 2832, 4240, 2832).w == 0);                    // margins 11 %: refused
        CHECK(jpeg_place(4660, 3110, 8, 8, 4240, 2832, 4240, 2832).w != 0);                    // margins 9.9 %: taken
        CHECK(jpeg_place(30000, 20000, 8, 8, 28000, 18667, 28000, 18667).w == 0);              // padded size over kMaxJpegPixels
    }
    {   // margins: each row's first and last JPEG pixel to its sides, then the first and last row up and down
        const JpegPlace pl{9, 7, 2, 3};
        const Preview p = placed(pl, 5, 3, 0);
        bool ok = true;
        for (int y = 0; y < 7; ++y)
            for (int x = 0; x < 9; ++x) {
                const int sx = std::clamp(x - 2, 0, 4), sy = std::clamp(y - 3, 0, 2);
                const uint32_t want = uint32_t(sx) | uint32_t(sy) << 8 | uint32_t(sx + sy) << 16 | 255u << 24;
                ok = ok && px(p, x, y) == want;
            }
        CHECK(ok);
    }
    {   // the flips: placed before the flip (LibRaw's sizes and crop are the stored frame's), upright turns the whole picture, so the JPEG's
        // corner pixel lands where the stored frame's corner does
        const JpegPlace pl{12, 8, 1, 2};
        for (const int flip : {0, 3, 5, 6}) {
            const Preview u = upright(placed(pl, 10, 5, flip));
            const bool turned = flip & 4;
            CHECK(u.width == (turned ? 8 : 12) && u.height == (turned ? 12 : 8));
            // the JPEG's (0, 0) is at stored (1, 2); flip_index maps stored (x, y) of a W x H frame like this
            int x = 1, y = 2;
            const int W = 12, H = 8;
            if (flip == 3) x = W - 1 - x, y = H - 1 - y;
            if (flip == 5) std::swap(x, y), y = W - 1 - y;
            if (flip == 6) std::swap(x, y), x = H - 1 - x;
            CHECK(px(u, x, y) == (0u | 0u << 8 | 0u << 16 | 255u << 24));
        }
    }
    {   // F2's rule
        LensFileInfo f;
        f.profile = sony(0.02);
        f.tags.sony_dist_set = 0;
        CHECK(jpeg_uncorrected(f));
        for (const int v : {1, 17, 255}) {
            f.tags.sony_dist_set = v;
            CHECK(!jpeg_uncorrected(f));
        }
        f.tags.sony_dist_set.reset();
        CHECK(!jpeg_uncorrected(f));
        f.tags.sony_dist_set = 0;
        LensProfile o = *f.profile;
        o.source = LensSource::Olympus;
        f.profile = std::make_shared<const LensProfile>(o);
        CHECK(!jpeg_uncorrected(f));
        LensProfile v{};   // vignetting only: nothing to straighten
        v.source = LensSource::SonyEmbedded;
        v.vignetting = Radial{{0, 1}, {1, 2}};
        f.profile = std::make_shared<const LensProfile>(v);
        CHECK(!jpeg_uncorrected(f));
        f.profile = nullptr;
        CHECK(!jpeg_uncorrected(f));
    }
    {   // F2's picture: lens_geometry_fill<uint8_t> of R,G,B, rounded, bit for bit; over 256 rows (two strips), a crop and a transform
        const int w = 300, h = 520;
        Preview u;
        u.width = w, u.height = h;
        u.bgra.resize(size_t(w) * size_t(h) * 4);
        std::vector<uint8_t> rgb(size_t(w) * size_t(h) * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * size_t(w) + size_t(x);
                const uint8_t r = uint8_t((x * 7 + y * 3) & 255), g = uint8_t((x * x + y) & 255), b = uint8_t((y * 5) & 255);
                u.bgra[4 * i] = b, u.bgra[4 * i + 1] = g, u.bgra[4 * i + 2] = r, u.bgra[4 * i + 3] = 255;
                rgb[3 * i] = r, rgb[3 * i + 1] = g, rgb[3 * i + 2] = b;
            }
        const auto map = lens_map(sony(-0.03), LensCorrection{.vignetting = 0}, w, h);
        CHECK(map.has_value());
        Geometry g;
        g.angle = 1.5, g.cx = 0.45, g.cy = 0.55, g.w = 0.9, g.h = 0.8;
        Transform t;
        t.rotate = 2;
        for (const bool with : {false, true}) {
            const Geometry gg = with ? g : Geometry{};
            const Transform tt = with ? t : Transform{};
            const Preview p = app::lens_preview(u, *map, gg, tt);
            const PxSize o = geometry_size(w, h, gg);
            std::vector<float> want(size_t(o.w) * size_t(o.h) * 3);
            lens_geometry_fill<uint8_t>(Samples<uint8_t>{rgb, nullptr}, w, h, &*map, gg, tt, 0, want.size() / 3, want.data());
            bool same = p.width == o.w && p.height == o.h && p.bgra.size() == size_t(o.w) * size_t(o.h) * 4;
            const auto byte = [](float v) { return uint8_t(std::clamp(std::lround(v), 0L, 255L)); };
            for (size_t i = 0; same && i < want.size() / 3; ++i)
                same = p.bgra[4 * i] == byte(want[3 * i + 2]) && p.bgra[4 * i + 1] == byte(want[3 * i + 1]) &&
                       p.bgra[4 * i + 2] == byte(want[3 * i]) && p.bgra[4 * i + 3] == 255;
            CHECK(same);
        }
    }
    {   // plan 22d fix: reduce_preview = reduce_rgb's area average of B,G,R (within its 8-bit rounding), A 255; with a flip: upright() of
        // that, bit for bit; small enough: upright() of a copy
        const int w = 301, h = 203;
        Preview u;
        u.width = w, u.height = h;
        u.bgra.resize(size_t(w) * size_t(h) * 4);
        std::vector<float> f(size_t(w) * size_t(h) * 3);
        for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
            const uint8_t v[3] = {uint8_t((i * 7) & 255), uint8_t((i * i) & 255), uint8_t((i / 3) & 255)};
            for (int c = 0; c < 3; ++c) u.bgra[4 * i + c] = v[c], f[3 * i + c] = v[c];
            u.bgra[4 * i + 3] = 255;
        }
        const Preview r = app::reduce_preview(u, 97);
        const auto [w2, h2] = preview_size(w, h, 97);
        CHECK(r.width == w2 && r.height == h2 && r.flip == 0 && r.bgra.size() == size_t(w2) * size_t(h2) * 4);
        const std::vector<float> want = app::reduce_rgb(f, w, h, w2, h2);
        bool close = true;
        for (size_t i = 0; close && i < size_t(w2) * size_t(h2); ++i) {
            for (int c = 0; c < 3; ++c) close = close && std::abs(float(r.bgra[4 * i + c]) - want[3 * i + c]) <= 0.501f;
            close = close && r.bgra[4 * i + 3] == 255;
        }
        CHECK(close);
        for (const int flip : {1, 2, 3, 4, 5, 6, 7}) {
            Preview t = u, rf = r;
            t.flip = rf.flip = flip;
            const Preview turned = app::reduce_preview(t, 97), want_t = upright(rf);
            CHECK(turned.flip == 0 && turned.width == want_t.width && turned.height == want_t.height && turned.bgra == want_t.bgra);
            const Preview small = app::reduce_preview(t, 301), want_s = upright(t);
            CHECK(small.width == want_s.width && small.height == want_s.height && small.bgra == want_s.bgra);
        }
        const Preview same = app::reduce_preview(u, 301);
        CHECK(same.width == w && same.height == h && same.bgra == u.bgra);
    }
    {   // F2's cost on an FX3-sized JPEG (4256 x 2848 placed), printed only: whole, and reduced to a 2560 Fit first (plan 22d fix)
        Preview u;
        u.width = 4256, u.height = 2848;
        u.bgra.assign(size_t(u.width) * size_t(u.height) * 4, 128);
        const auto map = lens_map(sony(-0.03), LensCorrection{.vignetting = 0}, u.width, u.height);
        auto t0 = std::chrono::steady_clock::now();
        const Preview p = app::lens_preview(u, *map, Geometry{}, Transform{});
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("lens_preview 4256x2848: %.1f ms (%d x %d)\n", ms, p.width, p.height);
        t0 = std::chrono::steady_clock::now();
        const Preview s = app::reduce_preview(u, 2560);
        const auto small = lens_map(sony(-0.03), LensCorrection{.vignetting = 0}, s.width, s.height);
        const Preview q = app::lens_preview(s, *small, Geometry{}, Transform{});
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("reduce_preview 2560 + lens_preview: %.1f ms (%d x %d)\n", ms, q.width, q.height);
    }
    return check_result();
}
