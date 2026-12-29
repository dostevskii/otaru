#include "app/reduce.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

#include "engine/code_value.hpp"
#include "engine/downscale.hpp"
#include "engine/lines.hpp"
#include "engine/parallel.hpp"
#include "raw/image_meta.hpp"

namespace otaru::app {

namespace {

// n -> m samples: output o covers [o n, o n + n) in units of 1/m input sample, input i is [i m, i m + m); input i weighs
// overlap / n (downscale.comp's rule). One entry per (output, input) pair, in output order.
struct Tap {
    int out, in;
    double w;
};
std::vector<Tap> taps(int n, int m) {
    std::vector<Tap> t;
    for (int o = 0; o < m; ++o) {
        const int64_t a = int64_t(o) * n, b = a + n;
        for (int64_t i = a / m; i * m < b; ++i)
            t.push_back({o, int(i), double(std::min(b, i * m + m) - std::max(a, i * m)) / double(n)});
    }
    return t;
}

}  // namespace

template <class T>
std::vector<float> reduce_samples(Samples<T> rgb, int w, int h, int w2, int h2) {
    if (w <= 0 || h <= 0 || w2 <= 0 || h2 <= 0 || w2 > w || h2 > h || rgb.size() != size_t(w) * size_t(h) * 3)
        throw std::invalid_argument("reduce_rgb: need 0 < w2 <= w, 0 < h2 <= h and w*h*3 values");
    std::vector<float> out(size_t(w2) * size_t(h2) * 3);
    const std::vector<Tap> tx = taps(w, w2), ty = taps(h, h2);
    // Rows then columns, as the GPU's: each source row reduced along x into `row`, added into its output rows' `acc`.
    // ponytail: the reduce is one thread; split the rows over threads if the batch measures it slow.
    // A picture file's codes (plan 17d final review, M5): kStrip source rows at a time are converted by picture_value on every core
    // (raw::to_aces_into) into `strip`, and the reduce below reads those floats in the same order, so the result is the same bits.
    constexpr int kStrip = 256;
    bool picture = false;
    if constexpr (!std::is_floating_point_v<T>) picture = rgb.picture != nullptr;
    std::vector<float> strip;
    int strip_lo = 0, strip_n = 0;   // the source rows [strip_lo, strip_lo + strip_n) in strip
    std::vector<double> row(size_t(w2) * 3), acc(size_t(w2) * 3);
    size_t k = 0;   // the first tap of output row y
    for (int y = 0; y < h2; ++y) {
        std::fill(acc.begin(), acc.end(), 0.0);
        for (; k < ty.size() && ty[k].out == y; ++k) {
            std::fill(row.begin(), row.end(), 0.0);
            const size_t s = size_t(ty[k].in) * size_t(w) * 3;   // the row's first sample
            const float* sp = nullptr;
            if constexpr (!std::is_floating_point_v<T>) {
                if (picture) {
                    if (ty[k].in < strip_lo || ty[k].in >= strip_lo + strip_n) {   // the rows only ever come in rising order
                        strip_lo = ty[k].in, strip_n = std::min(kStrip, h - strip_lo);
                        strip.resize(size_t(strip_n) * size_t(w) * 3);
                        raw::to_aces_into(rgb.px, *rgb.picture, size_t(strip_lo) * size_t(w), size_t(strip_n) * size_t(w), strip.data(), 0);
                    }
                    sp = strip.data() + size_t(ty[k].in - strip_lo) * size_t(w) * 3;
                }
            }
            if (sp) {
                for (const Tap& t : tx)
                    for (int c = 0; c < 3; ++c) row[size_t(t.out) * 3 + c] += t.w * double(sp[size_t(t.in) * 3 + c]);
            } else {
                for (const Tap& t : tx)
                    for (int c = 0; c < 3; ++c) row[size_t(t.out) * 3 + c] += t.w * double(rgb[s + size_t(t.in) * 3 + c]);
            }
            for (size_t i = 0; i < acc.size(); ++i) acc[i] += ty[k].w * row[i];
        }
        std::transform(acc.begin(), acc.end(), out.begin() + ptrdiff_t(size_t(y) * w2 * 3), [](double v) { return float(v); });
    }
    return out;
}

std::vector<float> reduce_rgb(std::span<const float> rgb, int w, int h, int w2, int h2) { return reduce_samples(Samples<float>{rgb}, w, h, w2, h2); }
std::vector<float> reduce_rgb(std::span<const uint16_t> codes, int w, int h, int w2, int h2) { return reduce_samples(Samples<uint16_t>{codes}, w, h, w2, h2); }

template <class T>
std::vector<float> reduce_lens_geometry(Samples<T> px, int w, int h, const LensMap* map, const Geometry& g, const Transform& t, int w2, int h2,
                                        size_t strip_bytes) {
    const PxSize o = geometry_size(w, h, g);
    if (w2 <= 0 || h2 <= 0 || w2 > o.w || h2 > o.h)
        throw std::invalid_argument("reduce_lens_geometry: need 0 < w2 <= the corrected width and 0 < h2 <= its height");
    const size_t row_floats = size_t(o.w) * 3;
    const int rows = int(std::min<size_t>(size_t(o.h), std::max<size_t>(1, strip_bytes / (row_floats * sizeof(float)))));
    const std::vector<Tap> tx = taps(o.w, w2), ty = taps(o.h, h2);
    std::vector<float> strip(size_t(rows) * row_floats);
    // reduce_samples' sums: each warped row reduced along x into `row`, added into its output rows' accumulators. The taps' inputs only
    // rise, so the rows may arrive strip by strip.
    std::vector<double> acc(size_t(w2) * size_t(h2) * 3, 0.0), row(size_t(w2) * 3);
    size_t k = 0;
    for (int r0 = 0; r0 < o.h; r0 += rows) {
        const int n = std::min(rows, o.h - r0);
        lens_geometry_fill(px, w, h, map, g, t, size_t(r0) * size_t(o.w), size_t(n) * size_t(o.w), strip.data());
        for (int r = r0; r < r0 + n; ++r) {
            std::fill(row.begin(), row.end(), 0.0);
            const float* sp = strip.data() + size_t(r - r0) * row_floats;
            for (const Tap& t : tx)
                for (int c = 0; c < 3; ++c) row[size_t(t.out) * 3 + c] += t.w * double(sp[size_t(t.in) * 3 + c]);
            for (; k < ty.size() && ty[k].in == r; ++k) {
                double* a = acc.data() + size_t(ty[k].out) * size_t(w2) * 3;
                for (size_t i = 0; i < row.size(); ++i) a[i] += ty[k].w * row[i];
            }
        }
    }
    std::vector<float> out(acc.size());
    std::transform(acc.begin(), acc.end(), out.begin(), [](double v) { return float(v); });
    return out;
}
template std::vector<float> reduce_lens_geometry<float>(Samples<float>, int, int, const LensMap*, const Geometry&, const Transform&, int, int, size_t);
template std::vector<float> reduce_lens_geometry<uint16_t>(Samples<uint16_t>, int, int, const LensMap*, const Geometry&, const Transform&, int, int,
                                                           size_t);
template std::vector<float> reduce_lens_geometry<uint8_t>(Samples<uint8_t>, int, int, const LensMap*, const Geometry&, const Transform&, int, int,
                                                          size_t);

namespace {

double lanczos3(double x) {
    x = std::abs(x);
    if (x < 1e-12) return 1;
    if (x >= 3) return 0;
    const double px = 3.14159265358979323846 * x;
    return 3 * std::sin(px) * std::sin(px / 3) / (px * px);
}

// For each output o of m: the first input and the normalised weights of the Lanczos-3 taps around (o + 0.5) n / m - 0.5.
struct Lanczos {
    std::vector<int> first, count;
    std::vector<size_t> at;
    std::vector<float> w;
};
Lanczos lanczos_taps(int n, int m) {
    Lanczos t;
    const double scale = double(n) / m, stretch = std::max(1.0, scale);
    for (int o = 0; o < m; ++o) {
        const double c = (o + 0.5) * scale - 0.5;
        const int lo = int(std::floor(c - 3 * stretch)) + 1, hi = int(std::ceil(c + 3 * stretch)) - 1;
        t.first.push_back(lo);
        t.at.push_back(t.w.size());
        double sum = 0;
        for (int j = lo; j <= hi; ++j) {
            const double v = lanczos3((j - c) / stretch);
            t.w.push_back(float(v));
            sum += v;
        }
        for (size_t k = t.at.back(); k < t.w.size(); ++k) t.w[k] = float(t.w[k] / sum);
        t.count.push_back(hi - lo + 1);
    }
    return t;
}

}  // namespace

std::vector<float> enlarge_rgb(std::span<const float> rgb, int w, int h, int w2, int h2) {
    if (w <= 0 || h <= 0 || w2 <= 0 || h2 <= 0 || rgb.size() != size_t(w) * size_t(h) * 3)
        throw std::invalid_argument("enlarge_rgb: need positive sizes and w*h*3 values");
    float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
    for (const float v : rgb)
        if (std::isfinite(v)) lo = std::min(lo, v), hi = std::max(hi, v);
    if (lo > hi) lo = hi = 0;
    const Lanczos tx = lanczos_taps(w, w2), ty = lanczos_taps(h, h2);
    // ponytail: one thread; split the rows over threads if the batch measures it slow.
    std::vector<float> mid(size_t(w2) * size_t(h) * 3);   // across first
    for (int y = 0; y < h; ++y) {
        const float* s = rgb.data() + size_t(y) * w * 3;
        for (int x = 0; x < w2; ++x) {
            double acc[3] = {0, 0, 0};
            for (int k = 0; k < tx.count[size_t(x)]; ++k) {
                const int j = std::clamp(tx.first[size_t(x)] + k, 0, w - 1);
                const double wt = tx.w[tx.at[size_t(x)] + size_t(k)];
                for (int c = 0; c < 3; ++c) acc[c] += wt * (std::isfinite(s[size_t(j) * 3 + c]) ? s[size_t(j) * 3 + c] : 0.0f);
            }
            for (int c = 0; c < 3; ++c) mid[(size_t(y) * w2 + x) * 3 + c] = float(acc[c]);
        }
    }
    std::vector<float> out(size_t(w2) * size_t(h2) * 3);
    std::vector<double> row(size_t(w2) * 3);
    for (int y = 0; y < h2; ++y) {
        std::fill(row.begin(), row.end(), 0.0);
        for (int k = 0; k < ty.count[size_t(y)]; ++k) {
            const int j = std::clamp(ty.first[size_t(y)] + k, 0, h - 1);
            const double wt = ty.w[ty.at[size_t(y)] + size_t(k)];
            const float* m = mid.data() + size_t(j) * w2 * 3;
            for (size_t i = 0; i < row.size(); ++i) row[i] += wt * m[i];
        }
        for (size_t i = 0; i < row.size(); ++i) out[size_t(y) * w2 * 3 + i] = std::clamp(float(row[i]), lo, hi);
    }
    return out;
}

int reduced_long_side(int w, int h, const Geometry& g, int long_side) {
    const PxSize crop = geometry_size(w, h, g);
    const int source = std::max(w, h);
    return int(std::min<double>(source, std::lround(double(long_side) * source / std::max(crop.w, crop.h))));
}

raw::LinearImage reduce_aces(const raw::LinearImage& src, int long_side) {
    const int w = src.width, h = src.height;
    const size_t n = size_t(w) * size_t(h) * 3;
    const bool sized = raw::with_samples(src, [&](auto s) { return s.size() == n; });
    if (w <= 0 || h <= 0 || long_side <= 0 || !sized)
        throw std::invalid_argument("reduce_aces: need width, height, long_side > 0 and width*height*3 values");
    const auto [w2, h2] = preview_size(w, h, long_side);
    const bool plain = src.codes.empty() && src.codes8.empty();
    if (w2 == w && h2 == h && plain) return src;
    raw::LinearImage r;   // the result is always floats: a source already small enough comes back widened
    r.width = w2, r.height = h2;
    r.as_shot_xy = src.as_shot_xy;
    r.toned = src.toned;
    r.exif = src.exif;
    r.flip = src.flip;
    r.held = src.held;   // P30-R10: only an export reads it
    r.lens = src.lens;   // plan 20 (P20-R3): the profile is normalised, so it holds at any size
    if (w2 == w && h2 == h) r.rgb = raw::aces_floats(src);
    else r.rgb = raw::with_samples(src, [&](auto s) { return reduce_samples(s, w, h, w2, h2); });
    return r;
}

std::optional<WarpedImage> reduce_aces_warped(const raw::LinearImage& src, int long_side, const Geometry& g, const LensCorrection& lens,
                                              const Transform& t) {
    if (src.width <= 0 || src.height <= 0 || long_side <= 0)
        throw std::invalid_argument("reduce_aces_warped: need width, height, long_side > 0");
    const std::optional<LensMap> map = lens_map(src.lens, lens, src.width, src.height);
    if (!map && !t.acts()) return std::nullopt;   // !warp_acts: lens_map is a map exactly when lens_acts
    const PxSize o = geometry_size(src.width, src.height, g);
    const auto [w2, h2] = preview_size(o.w, o.h, long_side);
    WarpedImage r;
    r.image.width = w2, r.image.height = h2;
    r.image.as_shot_xy = src.as_shot_xy;
    r.image.toned = src.toned;
    r.image.exif = src.exif;
    r.image.flip = src.flip;
    r.image.held = src.held;   // lens stays null: the correction is in the pixels
    const LensMap* m = map ? &*map : nullptr;
    r.image.rgb = raw::with_samples(src, [&](auto s) { return reduce_lens_geometry(s, src.width, src.height, m, g, t, w2, h2); });
    r.made = {g, lens, t, std::max(o.w, o.h)};
    return r;
}

GreyImage upright_grey(const raw::LinearImage& src, const Geometry& g, const LensCorrection& lens) {
    const Geometry turned{g.turn, g.mirror};
    raw::LinearImage small;
    if (std::optional<WarpedImage> w = reduce_aces_warped(src, kLineLongSide, turned, lens, Transform{})) {
        small = std::move(w->image);
    } else {
        small = reduce_aces(src, kLineLongSide);
        if (!turned.identity()) {
            const PxSize o = geometry_size(small.width, small.height, turned);
            small.rgb = apply_geometry<float>(small.rgb, small.width, small.height, 3, turned);
            small.width = o.w, small.height = o.h;
        }
    }
    GreyImage r;
    r.width = small.width, r.height = small.height;
    const size_t n = size_t(r.width) * r.height;
    std::vector<float> y(n);
    for (size_t i = 0; i < n; ++i)   // ACES AP0's Y row
        y[i] = float(0.3439664498 * small.rgb[3 * i] + 0.7281660966 * small.rgb[3 * i + 1] - 0.0721325464 * small.rgb[3 * i + 2]);
    std::vector<float> sorted = y;
    const size_t k = size_t(0.99 * double(n - 1));
    std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(k), sorted.end());
    const double y99 = std::max(double(sorted[k]), 1e-9);
    r.v.resize(n);
    for (size_t i = 0; i < n; ++i)
        r.v[i] = float(255.0 * std::pow(std::min(1.0, std::max(0.0, double(y[i]) / y99)), 1.0 / 2.2));
    return r;
}

AePreview ae_preview_of(const raw::LinearImage& img, const Mat3& aces_to_prophoto, int threads) {
    return raw::with_samples(img, [&](auto s) { return ae_preview(s, img.width, img.height, aces_to_prophoto, threads); });
}

LensCorrection ae_lens_key(const raw::LinearImage& img, const LensCorrection& lens) {
    return lens_acts(img.lens.get(), lens) ? lens.effective(img.lens.get()) : LensCorrection{.profile = false};
}

AePreview ae_preview_of(const raw::LinearImage& img, const Mat3& aces_to_prophoto, const LensCorrection& lens, int threads) {
    AePreview p = ae_preview_of(img, aces_to_prophoto, threads);
    p.lens = ae_lens_key(img, lens);
    const std::optional<LensMap> map = lens_map(img.lens, lens, p.width, p.height);
    if (!map) return p;
    std::vector<float> f(p.prophoto.begin(), p.prophoto.end());
    const std::vector<float> out = apply_lens_geometry(Samples<float>{f}, p.width, p.height, &*map, Geometry{}, Transform{});   // P21-R16: AE is lens-only
    p.prophoto.assign(out.begin(), out.end());
    return p;
}

Vec3 patch_mean_of(const raw::LinearImage& img, Vec2 p, int radius) {
    return raw::with_samples(img, [&](auto s) { return patch_mean(s, img.width, img.height, p, radius); });
}


raw::Preview reduce_preview(const raw::Preview& p, int long_side) {
    const int w = p.width, h = p.height;
    if (long_side <= 0 || std::max(w, h) <= long_side) return raw::upright(p);
    const auto [w2, h2] = preview_size(w, h, long_side);
    const int f = p.flip & 7, dw = (f & 4) ? h2 : w2;   // turned as raw::upright (flip_pixels' rule, inverted: stored (x, y) -> upright)
    raw::Preview r{dw, (f & 4) ? w2 : h2, 0, std::vector<uint8_t>(size_t(w2) * size_t(h2) * 4), p.jpeg_width, p.jpeg_height};
    const auto at = [&](int x, int y) {
        if (f & 1) x = w2 - 1 - x;
        if (f & 2) y = h2 - 1 - y;
        if (f & 4) std::swap(x, y);
        return r.bgra.data() + (size_t(y) * size_t(dw) + size_t(x)) * 4;
    };
    const std::vector<Tap> tx = taps(w, w2), ty = taps(h, h2);
    std::vector<size_t> first(size_t(h2) + 1, ty.size());   // output row y's taps: [first[y], first[y + 1])
    for (size_t k = ty.size(); k-- > 0;) first[size_t(ty[k].out)] = k;
    parallel_chunks(h2, 0, [&](int r0, int r1) {
        std::vector<float> row(size_t(w2) * 3), acc(size_t(w2) * 3);
        for (int y = r0; y < r1; ++y) {
            std::fill(acc.begin(), acc.end(), 0.0f);
            for (size_t k = first[size_t(y)]; k < first[size_t(y) + 1]; ++k) {
                std::fill(row.begin(), row.end(), 0.0f);
                const uint8_t* s = p.bgra.data() + size_t(ty[k].in) * size_t(w) * 4;
                for (const Tap& t : tx) {
                    float* d = row.data() + size_t(t.out) * 3;
                    const uint8_t* q = s + size_t(t.in) * 4;
                    const float tw = float(t.w);
                    d[0] += tw * q[0], d[1] += tw * q[1], d[2] += tw * q[2];
                }
                const float wy = float(ty[k].w);
                for (size_t i = 0; i < acc.size(); ++i) acc[i] += wy * row[i];
            }
            for (int x = 0; x < w2; ++x) {
                uint8_t* o = at(x, y);
                for (int c = 0; c < 3; ++c) o[c] = uint8_t(std::min(acc[3 * size_t(x) + c], 255.0f) + 0.5f);
                o[3] = 255;
            }
        }
    });
    return r;
}

raw::Preview lens_preview(const raw::Preview& upright, const LensMap& map, const Geometry& g, const Transform& t) {
    const int w = upright.width, h = upright.height;
    const PxSize o = geometry_size(w, h, g);
    raw::Preview p;
    p.width = o.w, p.height = o.h;
    p.jpeg_width = upright.jpeg_width, p.jpeg_height = upright.jpeg_height;
    std::vector<uint8_t> rgb(size_t(w) * size_t(h) * 3);
    p.bgra.resize(size_t(o.w) * size_t(o.h) * 4);
    // rows split over the cores (the conversions too, not only lens_geometry_fill's resample)
    parallel_chunks(h, 0, [&](int r0, int r1) {
        for (size_t i = size_t(r0) * size_t(w), e = size_t(r1) * size_t(w); i < e; ++i) {
            rgb[3 * i] = upright.bgra[4 * i + 2];
            rgb[3 * i + 1] = upright.bgra[4 * i + 1];
            rgb[3 * i + 2] = upright.bgra[4 * i];
        }
    });
    // lround, clamped to [0, 255] (v > 0: floor(v + 0.5), exact in double)
    const auto byte = [](float v) { return v > 0 ? uint8_t(std::min(double(v), 255.0) + 0.5) : uint8_t(0); };
    parallel_chunks(o.h, 0, [&](int r0, int r1) {
        constexpr int kRows = 32;
        std::vector<float> out(size_t(o.w) * kRows * 3);
        for (int r = r0; r < r1; r += kRows) {
            const size_t first = size_t(r) * size_t(o.w), count = size_t(std::min(kRows, r1 - r)) * size_t(o.w);
            lens_geometry_fill<uint8_t>(Samples<uint8_t>{rgb, nullptr}, w, h, &map, g, t, first, count, out.data(), 1);
            for (size_t i = 0; i < count; ++i) {
                uint8_t* d = p.bgra.data() + (first + i) * 4;
                d[0] = byte(out[3 * i + 2]), d[1] = byte(out[3 * i + 1]), d[2] = byte(out[3 * i]), d[3] = 255;
            }
        }
    });
    return p;
}

}  // namespace otaru::app
