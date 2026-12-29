// app_reduce (plan 14b task 1, P14b-R3): reduce_aces, the CPU area average of a full decode to a thumbnail's input. Pure.
#include <cmath>
#include <cstdint>
#include <array>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

#include "app/reduce.hpp"
#include "engine/downscale.hpp"
#include "engine/lens.hpp"
#include "raw/image_decode.hpp"
#include "raw/image_meta.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

raw::LinearImage image(int w, int h) {   // a pattern with no two pixels alike
    raw::LinearImage im;
    im.width = w, im.height = h;
    im.as_shot_xy = {0.3127, 0.3290};
    im.rgb.resize(size_t(w) * h * 3);
    for (size_t i = 0; i < im.rgb.size(); ++i) im.rgb[i] = float(0.01 * double(i % 97) + 0.001 * double(i / 97));
    return im;
}

bool throws_invalid(int w, int h, int long_side) {
    raw::LinearImage im;
    im.width = w, im.height = h;
    if (w > 0 && h > 0) im.rgb.assign(size_t(w) * h * 3, 0.5f);
    try {
        reduce_aces(im, long_side);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

raw::LinearImage code_image(int w, int h, uint32_t seed) {   // a RAW's codes, random over the whole 16-bit range
    raw::LinearImage im;
    im.width = w, im.height = h;
    im.as_shot_xy = {0.3127, 0.3290};
    std::mt19937 g(seed);
    im.codes.resize(size_t(w) * h * 3);
    for (uint16_t& c : im.codes) c = uint16_t(g());
    return im;
}

raw::LinearImage float_twin(const raw::LinearImage& codes) {   // the same picture as floats
    raw::LinearImage f;
    f.width = codes.width, f.height = codes.height, f.as_shot_xy = codes.as_shot_xy;
    f.rgb = raw::aces_floats(codes);
    return f;
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

double mean(const raw::LinearImage& im, int c) {
    double s = 0;
    for (size_t i = size_t(c); i < im.rgb.size(); i += 3) s += im.rgb[i];
    return s / (double(im.width) * im.height);
}

// plan 17d task 3: a picture file's own codes (8 or 16 bit) with a made-up transform (tables of 2^bits entries, a mixing 3x3)
raw::InputTransform picture_transform(int bits) {
    raw::InputTransform t;
    const size_t n = size_t(1) << bits;
    for (size_t k = 0; k < 3; ++k) {
        t.lut[k].resize(n);
        for (size_t c = 0; c < n; ++c) t.lut[k][c] = float(std::pow(double(c) / double(n - 1), 2.2 + 0.1 * double(k)) * 1.7 - 0.01);
    }
    t.to_aces = {0.71, 0.2, 0.09, -0.04, 1.03, 0.01, 0.02, -0.11, 1.09};
    t.bits = bits;
    return t;
}

raw::LinearImage picture_image(int w, int h, int bits, uint32_t seed) {
    raw::LinearImage im;
    im.width = w, im.height = h;
    im.as_shot_xy = {0.3127, 0.3290};
    im.picture = std::make_shared<const PictureTransform>(static_cast<const PictureTransform&>(picture_transform(bits)));
    std::mt19937 g(seed);
    const size_t n = size_t(w) * h * 3;
    if (bits == 8) {
        im.codes8.resize(n);
        for (uint8_t& c : im.codes8) c = uint8_t(g());
    } else {
        im.codes.resize(n);
        for (uint16_t& c : im.codes) c = uint16_t(g());
    }
    return im;
}

// plan 21b task 4 (P21b-R4): the grey picture Upright's lines are found on. The expected values are worked out here from the same picture the other way round
// (whole sorted percentile, the Y row written out).
std::vector<float> grey_of(const raw::LinearImage& small) {
    const size_t n = size_t(small.width) * small.height;
    std::vector<double> y(n);
    for (size_t i = 0; i < n; ++i) y[i] = 0.3439664498 * double(small.rgb[3 * i]) + 0.7281660966 * double(small.rgb[3 * i + 1]) - 0.0721325464 * double(small.rgb[3 * i + 2]);
    std::vector<float> sorted(n);
    for (size_t i = 0; i < n; ++i) sorted[i] = float(y[i]);
    std::sort(sorted.begin(), sorted.end());
    const double y99 = std::max(double(sorted[size_t(0.99 * double(n - 1))]), 1e-9);
    std::vector<float> g(n);
    for (size_t i = 0; i < n; ++i) g[i] = float(255.0 * std::pow(std::min(1.0, std::max(0.0, float(y[i]) / y99)), 1.0 / 2.2));
    return g;
}

void check_grey_range(const GreyImage& r) {
    CHECK(r.v.size() == size_t(r.width) * r.height);
    float lo = 1e9f, hi = -1e9f;
    for (float v : r.v) lo = std::min(lo, v), hi = std::max(hi, v);
    CHECK(lo >= 0 && hi <= 255);
    std::vector<float> s = r.v;
    std::sort(s.begin(), s.end());
    CHECK(s[size_t(0.99 * double(s.size() - 1))] >= 254);   // the 99th percentile is the white
}

void test_upright_grey() {
    {   // upright_grey_lens: the profile's correction is in the pixels, the turned and mirrored frame at long side 1536
        auto prof = std::make_shared<LensProfile>();
        prof->source = LensSource::DngOpcodes;
        prof->centre = {0.48, 0.53};
        prof->distortion = Radial::sampled([](double r) { return 1 - 0.04 * r * r + 0.01 * r * r * r * r; });
        prof->red = Radial::sampled([](double r) { return 1 + 4e-4 * r; });
        prof->blue = Radial::sampled([](double r) { return 1 - 4e-4 * r; });
        prof->vignetting = Radial::sampled([](double r) { return 1 + 0.5 * r * r; });
        prof->gain_at_source = true;
        raw::LinearImage img = image(2048, 1365);
        img.lens = prof;
        const LensCorrection lc;
        const Geometry g{1, true, 12, 0.4, 0.6, 0.5, 0.5};   // only the turn and the mirror count
        const GreyImage r = upright_grey(img, g, lc);
        const std::optional<WarpedImage> w = reduce_aces_warped(img, 1536, Geometry{1, true}, lc, Transform{});
        CHECK(w.has_value());
        if (w) {
            const auto [w2, h2] = preview_size(1365, 2048, 1536);   // the turned frame
            CHECK(r.width == w2 && r.height == h2 && r.width == w->image.width && r.height == w->image.height);
            CHECK(std::max(r.width, r.height) == 1536 && r.height > r.width);
            CHECK(same_bits(r.v, grey_of(w->image)));
        }
        check_grey_range(r);
    }
    {   // upright_grey_plain: no profile: reduce_aces, then the turn and the mirror
        const raw::LinearImage img = image(2048, 1365);
        const GreyImage r = upright_grey(img, Geometry{1, true}, LensCorrection{});
        raw::LinearImage small = reduce_aces(img, 1536);
        const PxSize o = geometry_size(small.width, small.height, Geometry{1, true});
        small.rgb = apply_geometry<float>(small.rgb, small.width, small.height, 3, Geometry{1, true});
        small.width = o.w, small.height = o.h;
        CHECK(r.width == small.width && r.height == small.height && r.height > r.width);
        CHECK(same_bits(r.v, grey_of(small)));
        check_grey_range(r);
        const GreyImage up = upright_grey(img, Geometry{}, LensCorrection{});   // no turn: the reduced picture itself
        const auto [uw, uh] = preview_size(2048, 1365, 1536);
        CHECK(up.width == uw && up.height == uh && uw == 1536);
        CHECK(same_bits(up.v, grey_of(reduce_aces(img, 1536))));
    }
    {   // a small picture is not enlarged or reduced
        const GreyImage r = upright_grey(image(300, 200), Geometry{}, LensCorrection{});
        CHECK(r.width == 300 && r.height == 200);
        check_grey_range(r);
        const GreyImage t = upright_grey(image(300, 200), Geometry{3, false}, LensCorrection{});
        CHECK(t.width == 200 && t.height == 300);
    }
}

}  // namespace

// --bench <picture file> [long side]: the film thumbnail's CPU reduce of a picture file, median of 3 (plan 17d final review, M5):
// old = aces_floats then reduce_rgb on the floats (the 17c way), now = reduce_aces on the codes.
int bench(const char* file, int long_side) {
    using clk = std::chrono::steady_clock;
    const auto ms = [](clk::time_point a) { return std::chrono::duration<double, std::milli>(clk::now() - a).count(); };
    const auto median = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
    const raw::LinearImage img = raw::decode_image(file);
    const auto [w2, h2] = preview_size(img.width, img.height, long_side);
    std::vector<double> ta, tf, tp;
    bool same = false;
    for (int i = 0; i < 3; ++i) {
        auto t0 = clk::now();
        const std::vector<float> f = raw::aces_floats(img);
        ta.push_back(ms(t0));
        t0 = clk::now();
        const std::vector<float> old = reduce_rgb(f, img.width, img.height, w2, h2);
        tf.push_back(ms(t0));
        t0 = clk::now();
        const raw::LinearImage now = reduce_aces(img, long_side);
        tp.push_back(ms(t0));
        same = same_bits(old, now.rgb);
    }
    std::printf("bench %s %dx%d -> %dx%d: aces_floats %.0f ms, reduce_rgb(floats) %.0f ms (old total %.0f), reduce_aces(picture) %.0f ms, bit-identical %d\n",
                file, img.width, img.height, w2, h2, median(ta), median(tf), median(ta) + median(tf), median(tp), same ? 1 : 0);
    return same ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc > 2 && std::strcmp(argv[1], "--bench") == 0) return bench(argv[2], argc > 3 ? std::atoi(argv[3]) : 404);
    test_upright_grey();
    {   // reduced_long_side (plan 15c task 3 fix round 1): the CROP gets the thumbnail's long side, never more than the photo has
        const Geometry crop{0, false, 0, 0.5, 0.5, 0.3, 0.3};   // 0.3 x 0.3 of 4000 x 3000: 1200 x 900
        CHECK_EQ(reduced_long_side(4000, 3000, Geometry{}, 404), 404);
        CHECK_EQ(reduced_long_side(4000, 3000, crop, 404), int(std::lround(404.0 * 4000 / 1200)));   // 1347
        CHECK_EQ(reduced_long_side(4000, 3000, crop, 2048), 4000);   // capped at the photo's own long side
        CHECK_EQ(reduced_long_side(3000, 4000, Geometry{1, false, 0, 0.5, 0.5, 0.3, 0.3}, 404), int(std::lround(404.0 * 4000 / 1200)));
        const raw::LinearImage r = reduce_aces(image(40, 30), reduced_long_side(40, 30, Geometry{0, false, 0, 0.5, 0.5, 0.5, 0.5}, 10));
        CHECK_EQ(std::max(r.width, r.height), 20);   // the crop (20 x 15 of it) then has the long side 10
    }
    {   // 6x4 to long side 3: 3x2, each pixel the mean of its 2x2 block (by hand)
        raw::LinearImage src = image(6, 4);
        src.flip = 5;
        const raw::LinearImage r = reduce_aces(src, 3);
        CHECK_EQ(r.flip, 5);   // the date stamp needs it
        CHECK_EQ(r.width, 3);
        CHECK_EQ(r.height, 2);
        CHECK(r.rgb.size() == size_t(3 * 2 * 3));
        CHECK(r.as_shot_xy == src.as_shot_xy);
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 3; ++x)
                for (int c = 0; c < 3; ++c) {
                    const auto at = [&](int sx, int sy) { return double(src.rgb[(size_t(sy) * 6 + sx) * 3 + c]); };
                    const double want =
                        (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) / 4;
                    CHECK_NEAR(double(r.rgb[(size_t(y) * 3 + x) * 3 + c]), want, 1e-6);
                }
    }
    {   // long side >= the source's: the same image (a copy); the source long side is 6
        const raw::LinearImage src = image(6, 4);
        for (int ls : {6, 7, 1000}) {
            const raw::LinearImage r = reduce_aces(src, ls);
            CHECK_EQ(r.width, 6);
            CHECK_EQ(r.height, 4);
            CHECK(r.rgb == src.rgb);
            CHECK(r.as_shot_xy == src.as_shot_xy);
            CHECK(r.rgb.data() != src.rgb.data());
        }
        CHECK_EQ(std::max(src.width, src.height), 6);
    }
    {   // plan 20 (P20-R3): the file's lens profile goes with the reduced picture, the same pointer (floats, codes, the same size)
        raw::LinearImage img = image(1024, 683);
        auto prof = std::make_shared<LensProfile>();
        prof->source = LensSource::SonyEmbedded;
        prof->distortion = Radial{{0, 1}, {1, 0.99}};
        img.lens = prof;
        CHECK(reduce_aces(img, 512).lens == img.lens);
        CHECK(reduce_aces(code_image(64, 48, 7), 32).lens == nullptr);
        raw::LinearImage codes = code_image(64, 48, 7);
        codes.lens = prof;
        CHECK(reduce_aces(codes, 32).lens == img.lens);
        CHECK(reduce_aces(codes, 64).lens == img.lens);
    }
    {   // plan 20 final suites: reduce_lens_geometry / reduce_aces_warped. Strip by strip == the whole warp reduced, bit for bit, at any strip size
        auto prof = std::make_shared<LensProfile>();
        prof->source = LensSource::SonyEmbedded;
        prof->distortion = Radial::sampled([](double r) { return 1 + 0.06 * r * r; });
        prof->vignetting = Radial::sampled([](double r) { return 1 + 0.4 * r * r; });
        const LensCorrection lc;
        const std::vector<Geometry> geos = {Geometry{}, Geometry{1, true, 7.5, 0.45, 0.55, 0.8, 0.7}};
        for (const Geometry& g : geos) {
            raw::LinearImage img = image(131, 89);   // not a multiple of any strip or of the reduced size
            img.lens = prof;
            const std::optional<LensMap> map = lens_map(img.lens, lc, img.width, img.height);
            CHECK(map.has_value());
            if (!map) continue;
            const PxSize o = geometry_size(img.width, img.height, g);
            const std::vector<float> warped = apply_lens_geometry(Samples<float>{img.rgb}, img.width, img.height, &*map, g, Transform{});
            for (const auto [w2, h2] : {std::pair{o.w, o.h}, std::pair{o.w / 3, o.h / 3}, std::pair{17, 11}, std::pair{1, 1}, std::pair{o.w, 5}}) {
                const std::vector<float> whole = reduce_rgb(warped, o.w, o.h, w2, h2);
                const size_t row_bytes = size_t(o.w) * 3 * sizeof(float);
                // a strip of 1 row (0 bytes asks for the minimum), 1.5 rows, 7 rows, every row but one, the whole frame, the default budget
                for (const size_t bytes : {size_t(0), row_bytes * 3 / 2, row_bytes * 7, row_bytes * size_t(o.h - 1), row_bytes * size_t(o.h), kWarpStripBytes})
                    CHECK(same_bits(reduce_lens_geometry(Samples<float>{img.rgb}, img.width, img.height, &*map, g, Transform{}, w2, h2, bytes), whole));
            }
            bool bad = false;
            try {
                reduce_lens_geometry(Samples<float>{img.rgb}, img.width, img.height, &*map, g, Transform{}, o.w + 1, o.h);
            } catch (const std::invalid_argument&) {
                bad = true;
            }
            CHECK(bad);
            // reduce_aces_warped: the corrected frame's preview_size, lens null (applied), the key of what it was made through
            const std::optional<WarpedImage> r = reduce_aces_warped(img, 40, g, lc, Transform{});
            CHECK(r.has_value());
            if (r) {
                const auto [w2, h2] = preview_size(o.w, o.h, 40);
                CHECK(r->image.width == w2 && r->image.height == h2 && r->image.lens == nullptr);
                CHECK(r->image.as_shot_xy == img.as_shot_xy);
                CHECK(r->made.geometry == g && r->made.lens == lc && r->made.crop_long == std::max(o.w, o.h));
                CHECK(same_bits(r->image.rgb, reduce_rgb(warped, o.w, o.h, w2, h2)));
            }
            LensCorrection off = lc;
            off.profile = false;
            CHECK(!reduce_aces_warped(img, 40, g, off, Transform{}).has_value());   // the lens does not act: the caller's old code
            raw::LinearImage plain = img;
            plain.lens = nullptr;
            CHECK(!reduce_aces_warped(plain, 40, g, lc, Transform{}).has_value());
        }
    }
    {   // plan 20b task 3 no_profile_paths (P20b-R10): a picture with no profile (a JPEG's: lens null) takes the Manual tab in every route
        raw::LinearImage img = image(1200, 800);
        LensCorrection m;
        m.manual_distortion = 30, m.manual_vignetting = -40;
        const std::optional<LensMap> map = lens_map(img.lens, m, img.width, img.height);
        CHECK(map.has_value());
        bool finite = true;
        if (map)
            for (float v : apply_lens_geometry(Samples<float>{img.rgb}, img.width, img.height, &*map, Geometry{}, Transform{})) finite = finite && std::isfinite(v);
        CHECK(finite);
        const std::optional<WarpedImage> r = reduce_aces_warped(img, 64, Geometry{}, m, Transform{});
        CHECK(r.has_value() && r->image.lens == nullptr && r->made.lens == m);
        CHECK(ae_lens_key(img, m) == m.effective(nullptr));
        CHECK(!reduce_aces_warped(img, 64, Geometry{}, LensCorrection{}, Transform{}).has_value());   // Manual 0: the old route
        CHECK(!ae_lens_key(img, LensCorrection{}).profile);
    }
    {   // 7x5 to long side 3: the engine's preview_size; finite; the means kept (fractional edge weights)
        const raw::LinearImage src = image(7, 5);
        const raw::LinearImage r = reduce_aces(src, 3);
        const auto [w2, h2] = preview_size(7, 5, 3);
        CHECK_EQ(r.width, w2);
        CHECK_EQ(r.height, h2);
        CHECK(r.rgb.size() == size_t(w2) * h2 * 3);
        bool finite = true;
        for (float v : r.rgb) finite = finite && std::isfinite(v);
        CHECK(finite);
        for (int c = 0; c < 3; ++c) {
            const double a = mean(src, c), b = mean(r, c);
            CHECK(std::abs(a - b) <= 1e-6 * std::abs(a));
        }
        const auto [pw, ph] = preview_size(5, 7, 3);   // portrait
        const raw::LinearImage p = reduce_aces(image(5, 7), 3);
        CHECK_EQ(p.width, pw);
        CHECK_EQ(p.height, ph);
    }
    {   // a larger odd reduction keeps the means too
        const raw::LinearImage src = image(1001, 667);
        const raw::LinearImage r = reduce_aces(src, 404);
        CHECK_EQ(r.width, 404);
        for (int c = 0; c < 3; ++c) {
            const double a = mean(src, c), b = mean(r, c);
            CHECK(std::abs(a - b) <= 1e-6 * std::abs(a));
        }
    }
    {   // a 1x1 image
        const raw::LinearImage src = image(1, 1);
        const raw::LinearImage r = reduce_aces(src, 1);
        CHECK_EQ(r.width, 1);
        CHECK_EQ(r.height, 1);
        CHECK(r.rgb == src.rgb);
        const raw::LinearImage line = reduce_aces(image(5, 1), 1);   // 5x1 to 1x1: the mean
        CHECK_EQ(line.width, 1);
        CHECK_EQ(line.height, 1);
        CHECK_NEAR(double(line.rgb[0]), mean(image(5, 1), 0), 1e-6);
    }
    // a bad size
    CHECK(throws_invalid(0, 4, 3));
    CHECK(throws_invalid(6, 0, 3));
    CHECK(throws_invalid(-1, 4, 3));
    CHECK(throws_invalid(6, 4, 0));
    CHECK(throws_invalid(6, 4, -5));
    {   // pixels missing
        raw::LinearImage im = image(6, 4);
        im.rgb.pop_back();
        bool threw = false;
        try {
            reduce_aces(im, 3);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    {   // plan 17c task 3: codes in, reduce_aces gives the float of the widened picture, bit for bit, and no codes
        const raw::LinearImage c = code_image(1000, 700, 1);
        const raw::LinearImage want = reduce_aces(float_twin(c), 404), got = reduce_aces(c, 404);
        CHECK(got.codes.empty());
        CHECK_EQ(got.width, want.width);
        CHECK_EQ(got.height, want.height);
        CHECK(same_bits(got.rgb, want.rgb));
        CHECK(got.as_shot_xy == c.as_shot_xy);
    }
    {   // reduce_codes_small: nothing to reduce; the codes come back widened
        const raw::LinearImage c = code_image(300, 200, 2);
        const raw::LinearImage got = reduce_aces(c, 404);
        CHECK(got.codes.empty());
        CHECK_EQ(got.width, 300);
        CHECK_EQ(got.height, 200);
        CHECK(same_bits(got.rgb, raw::aces_floats(c)));
    }
    {   // reduce_rgb_codes
        for (const auto& [w, h, w2, h2] : {std::array<int, 4>{1000, 700, 333, 233}, {7, 5, 7, 5}, {7, 5, 1, 1}}) {
            const raw::LinearImage c = code_image(w, h, uint32_t(w));
            CHECK(same_bits(reduce_rgb(std::span<const uint16_t>(c.codes), w, h, w2, h2),
                            reduce_rgb(std::span<const float>(raw::aces_floats(c)), w, h, w2, h2)));
        }
    }
    {   // helpers: ae_preview_of and patch_mean_of read both representations alike
        const raw::LinearImage c = code_image(300, 200, 3);
        const raw::LinearImage f = float_twin(c);
        const Mat3 m{{{{0.9, 0.05, 0.05}, {0.1, 0.8, 0.1}, {0.02, 0.08, 0.9}}}};
        const AePreview a = ae_preview_of(c, m), b = ae_preview_of(f, m);
        CHECK_EQ(a.width, b.width);
        CHECK_EQ(a.height, b.height);
        CHECK(a.prophoto.size() == b.prophoto.size() &&
              std::memcmp(a.prophoto.data(), b.prophoto.data(), a.prophoto.size() * sizeof(double)) == 0);
        const Vec3 pa = patch_mean_of(c, {120.5, 80.5}, 7), pb = patch_mean_of(f, {120.5, 80.5}, 7);
        CHECK(std::memcmp(&pa, &pb, sizeof pa) == 0);
    }
    {   // pixel_bytes: 2 a code, 4 a float
        CHECK_EQ(code_image(7, 5, 4).pixel_bytes(), size_t(7 * 5 * 3 * 2));
        CHECK_EQ(image(7, 5).pixel_bytes(), size_t(7 * 5 * 3 * 4));
    }
    for (const int bits : {8, 16}) {   // reduce_picture: the floats of aces_floats, reduced; the picture's codes gone
        const raw::LinearImage c = picture_image(1000, 700, bits, 10u + uint32_t(bits));
        const raw::LinearImage want = reduce_aces(float_twin(c), 404), got = reduce_aces(c, 404);
        CHECK(got.codes.empty() && got.codes8.empty() && !got.picture);
        CHECK_EQ(got.width, want.width);
        CHECK_EQ(got.height, want.height);
        CHECK(same_bits(got.rgb, want.rgb));
        // reduce_picture_small: nothing to reduce
        const raw::LinearImage s = picture_image(300, 200, bits, 20u + uint32_t(bits));
        const raw::LinearImage gs = reduce_aces(s, 404);
        CHECK(gs.codes.empty() && gs.codes8.empty() && !gs.picture);
        CHECK(same_bits(gs.rgb, raw::aces_floats(s)));
        // helpers_picture
        const raw::LinearImage f = float_twin(s);
        const Mat3 m{{{{0.9, 0.05, 0.05}, {0.1, 0.8, 0.1}, {0.02, 0.08, 0.9}}}};
        const AePreview a = ae_preview_of(s, m), b = ae_preview_of(f, m);
        CHECK(a.prophoto.size() == b.prophoto.size() &&
              std::memcmp(a.prophoto.data(), b.prophoto.data(), a.prophoto.size() * sizeof(double)) == 0);
        const Vec3 pa = patch_mean_of(s, {120.5, 80.5}, 7), pb = patch_mean_of(f, {120.5, 80.5}, 7);
        CHECK(std::memcmp(&pa, &pb, sizeof pa) == 0);
        // aces_floats_picture: raw::to_aces of the same codes
        std::vector<uint16_t> wide;
        if (bits == 8) wide.assign(s.codes8.begin(), s.codes8.end());
        else wide = s.codes;
        CHECK(same_bits(raw::aces_floats(s), raw::to_aces(wide, picture_transform(bits))));
    }
    {   // pixel_bytes8: 1 a 8-bit code, 2 a code, 4 a float
        raw::LinearImage c8;
        c8.codes8.resize(35);
        CHECK_EQ(c8.pixel_bytes(), size_t(35));
        CHECK_EQ(code_image(7, 5, 4).pixel_bytes(), size_t(7 * 5 * 3 * 2));
        CHECK_EQ(image(7, 5).pixel_bytes(), size_t(7 * 5 * 3 * 4));
    }
    return check_result();
}
