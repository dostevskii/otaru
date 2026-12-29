#include "engine/autoexposure.hpp"

#include "engine/code_value.hpp"
#include "engine/parallel.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace otaru {

namespace {

using Index = std::ptrdiff_t;   // 64-bit; long is 32-bit on Windows
constexpr Index kMaxSize = 256;   // _compute_small_preview max_size

// scipy.ndimage mode 'mirror' (skimage 'reflect'): reflect about the edge samples, d c b | a b c d | c b a.
Index mirror(Index i, Index n) {
    if (n == 1) return 0;
    const Index period = 2 * (n - 1);
    i %= period;
    if (i < 0) i += period;
    return i < n ? i : period - i;
}

// scipy.ndimage.gaussian_filter1d(truncate=4.0) weights: radius int(4 sigma + 0.5), exp(-0.5 / sigma^2 * x^2) / sum.
// gaussian_filter skips an axis with sigma <= 1e-15: weights {1}.
std::vector<double> gauss_weights(double sigma) {
    if (!(sigma > 1e-15)) return {1.0};
    const Index r = Index(4.0 * sigma + 0.5);
    const double k = -0.5 / (sigma * sigma);
    std::vector<double> w(size_t(2 * r + 1));
    double sum = 0;
    for (Index x = -r; x <= r; ++x) sum += w[size_t(x + r)] = std::exp(k * double(x * x));
    for (double& v : w) v /= sum;
    return w;
}

// ndi.zoom(order=0, grid_mode=True) source index of output sample o: floor(((o + 0.5) f - 0.5) + 0.5), f = in / out.
Index nearest(Index o, double f, Index n) {
    const double cc = (double(o) + 0.5) * f - 0.5;
    return std::clamp(Index(std::floor(cc + 0.5)), Index(0), n - 1);
}

// Image rows for small_preview: row(y, buf) returns the W*3 doubles of row y (buf is scratch of that size).
struct DoubleRows {
    const double* img;
    Index W;
    const double* row(Index y, double*) const { return img + y * W * 3; }
};
template <class T>   // float, a RAW's codes read as code_value (P17c-R5), or a picture's codes through its transform (P17d-R3)
struct AcesRows {   // the same doubles `aces_to_prophoto * aces` gives, one row at a time
    Samples<T> s;
    Index W;
    const Mat3* m;
    const double* row(Index y, double* buf) const {
        const size_t a = size_t(y * W * 3);
        for (Index j = 0; j < W * 3; j += 3) {
            const size_t k = a + size_t(j);
            const Vec3 v = *m * Vec3{double(s[k]), double(s[k + 1]), double(s[k + 2])};
            buf[j] = v[0];
            buf[j + 1] = v[1];
            buf[j + 2] = v[2];
        }
        return buf;
    }
};

// skimage.transform.rescale(img, 256 / max(H, W), channel_axis=2, order=0) (skimage 0.26 resize): Gaussian
// anti-aliasing with sigma = max(0, (f - 1) / 2) per spatial axis (axis 0, then axis 1), nearest sampling, clip to the
// input's [lo, hi] (NaN ignored). The filter is evaluated only at the sampled pixels; each value is the one the full
// filter gives there. Output rows are independent: they run on `threads` threads with identical per-value sums.
template <class Rows>
std::vector<double> small_preview(const Rows& src, double lo, double hi, Index W, Index H, Index& ow, Index& oh,
                                  int threads) {
    const double s = double(kMaxSize) / double(std::max(W, H));
    oh = std::max(Index(std::nearbyint(s * double(H))), Index(1));   // np.round: half to even
    ow = std::max(Index(std::nearbyint(s * double(W))), Index(1));
    const double fh = double(H) / double(oh), fw = double(W) / double(ow);
    const std::vector<double> wh = gauss_weights(std::max(0.0, (fh - 1) / 2));
    const std::vector<double> ww = gauss_weights(std::max(0.0, (fw - 1) / 2));
    const Index rh = Index(wh.size() / 2), rw = Index(ww.size() / 2);

    std::vector<double> out(size_t(oh * ow * 3));
    parallel_chunks(oh, threads, [&](Index y0, Index y1) {
        std::vector<double> row(size_t(W * 3)), buf(size_t(W * 3));
        for (Index oy = y0; oy < y1; ++oy) {
            const Index y = nearest(oy, fh, H);
            std::fill(row.begin(), row.end(), 0.0);   // row y filtered along axis 0
            for (Index k = 0; k <= 2 * rh; ++k) {
                const double* p = src.row(mirror(y + k - rh, H), buf.data());
                for (Index j = 0; j < W * 3; ++j) row[size_t(j)] += wh[size_t(k)] * p[j];
            }
            for (Index ox = 0; ox < ow; ++ox) {
                const Index x = nearest(ox, fw, W);
                for (Index c = 0; c < 3; ++c) {
                    double v = 0;
                    for (Index k = 0; k <= 2 * rw; ++k)
                        v += ww[size_t(k)] * row[size_t(mirror(x + k - rw, W) * 3 + c)];
                    out[size_t((oy * ow + ox) * 3 + c)] = v < lo ? lo : (v > hi ? hi : v);   // np.clip keeps NaN
                }
            }
        }
    });
    return out;
}

// The mean of one ProPhoto pixel's three film raw channels (np.mean(raw, axis=2), utils/autoexposure.py:122@28bf883).
// rgb_to_raw_hanatos2025 (utils/spectral_upsampling.py:125-150, 438-455@28bf883): XYZ = m_first . rgb, b = X+Y+Z,
// raw = tc_lut(tri2quad(XY / fmax(b, 1e-10))) * nan_to_num(b), as engine/shaders/expose.comp.
double raw_mean(const FilmingConstants& film, const double* p) {
    const Vec3 xyz = film.m_first * Vec3{p[0], p[1], p[2]};
    const double b = xyz[0] + xyz[1] + xyz[2];
    const Vec2 tc = tri2quad({xyz[0] / std::fmax(b, 1e-10), xyz[1] / std::fmax(b, 1e-10)});
    // An infinite pixel whose tc tri2quad clamps to the LUT edge gets a LUT value and raw 0 when b is NaN (inf - inf:
    // nan_to_num(b) = 0), as in Python. A NaN tc (a NaN pixel, or inf / inf in xy or in tri2quad's y; std::clamp keeps
    // NaN) has no LUT cell: its index would be undefined (Python's numba lookup reads outside the LUT with weights 0).
    // Ours returns NaN, so the weighted mean is NaN and the EV 0.
    if (std::isnan(tc[0]) || std::isnan(tc[1])) return std::numeric_limits<double>::quiet_NaN();
    const Vec3 raw = lookup_tc_lut(film.tc_lut, tc);
    const double s = std::isnan(b) ? 0.0 : b;
    return (raw[0] * s + raw[1] * s + raw[2] * s) / 3;
}

// center_weighted (utils/autoexposure.py:10-15, 28-34@28bf883) of the film raw mean of a preview-sized ProPhoto image:
// the long edge spans [-0.5, 0.5), Gaussian sigma 0.2; target 1 (:99-123).
double weighted_ev(std::span<const double> prophoto, Index w, Index h, const FilmingConstants& film) {
    const double m = double(std::max(w, h)), nw = double(w) / m, nh = double(h) / m;
    const double two_s2 = 2 * (0.2 * 0.2);
    double sum_m = 0, sum_fm = 0;
    for (Index j = 0; j < h; ++j) {
        const double y = (double(j) / double(h) - 0.5) * nh;
        for (Index i = 0; i < w; ++i) {
            const double x = (double(i) / double(w) - 0.5) * nw;
            const double mask = std::exp(-(x * x + y * y) / two_s2);
            sum_m += mask;
            sum_fm += raw_mean(film, prophoto.data() + (j * w + i) * 3) * mask;
        }
    }
    const double metered = sum_fm / sum_m;   // / target 1
    if (!(metered > 0) || !std::isfinite(metered)) return 0;   // Python: ev +-inf -> 0; metered < 0 or NaN: ours
    return -std::log2(metered);
}

}  // namespace

double measure_raw_autoexposure_ev(std::span<const double> prophoto, int width, int height,
                                   const FilmingConstants& film) {
    if (width <= 0 || height <= 0 || prophoto.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("measure_raw_autoexposure_ev: need width, height > 0 and width*height*3 values");
    Index w = width, h = height;
    std::vector<double> preview;
    if (std::max(w, h) > kMaxSize) {
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        for (double v : prophoto) {
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        preview = small_preview(DoubleRows{prophoto.data(), w}, lo, hi, w, h, w, h, 1);
        prophoto = preview;
    }
    return weighted_ev(prophoto, w, h, film);
}

// ae_preview of any samples: one code, so the code overload is the float one of code_value of each code (P17c-R5) and a
// picture's the float one of picture_value of each sample (P17d-R3)
template <class T>
AePreview ae_preview(Samples<T> aces, int width, int height, const Mat3& aces_to_prophoto, int threads) {
    if (width <= 0 || height <= 0 || aces.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("ae_preview: need width, height > 0 and width*height*3 values");
    if (threads <= 0) threads = int(std::max(1u, std::thread::hardware_concurrency()));
    Index w = width, h = height;
    const AcesRows<T> src{aces, w, &aces_to_prophoto};
    std::vector<double> preview;
    if (std::max(w, h) > kMaxSize) {
        // pass 1: min/max of the converted values (order-free, so per-thread results combine exactly)
        const double inf = std::numeric_limits<double>::infinity();
        std::vector<double> los(size_t(threads), inf), his(size_t(threads), -inf);
        std::atomic<int> slot{0};
        parallel_chunks(h, threads, [&](Index y0, Index y1) {
            const size_t t = size_t(slot++);
            double lo = inf, hi = -inf;
            std::vector<double> buf(size_t(w * 3));
            for (Index y = y0; y < y1; ++y) {
                const double* p = src.row(y, buf.data());
                for (Index j = 0; j < w * 3; ++j) {
                    if (p[j] < lo) lo = p[j];
                    if (p[j] > hi) hi = p[j];
                }
            }
            los[t] = lo;
            his[t] = hi;
        });
        double lo = inf, hi = -inf;
        for (size_t i = 0; i < los.size(); ++i) {
            if (los[i] < lo) lo = los[i];
            if (his[i] > hi) hi = his[i];
        }
        // pass 2: only the source rows of each sampled output row are converted
        preview = small_preview(src, lo, hi, w, h, w, h, threads);
    } else {
        preview.resize(aces.size());
        std::vector<double> buf(size_t(w * 3));
        for (Index y = 0; y < h; ++y) {
            const double* p = src.row(y, buf.data());
            std::copy(p, p + w * 3, preview.begin() + y * w * 3);
        }
    }
    return {std::move(preview), int(w), int(h)};
}

template AePreview ae_preview<float>(Samples<float>, int, int, const Mat3&, int);
template AePreview ae_preview<uint16_t>(Samples<uint16_t>, int, int, const Mat3&, int);
template AePreview ae_preview<uint8_t>(Samples<uint8_t>, int, int, const Mat3&, int);

AePreview ae_preview(std::span<const float> aces, int width, int height, const Mat3& aces_to_prophoto, int threads) {
    return ae_preview(Samples<float>{aces}, width, height, aces_to_prophoto, threads);
}

AePreview ae_preview(std::span<const uint16_t> codes, int width, int height, const Mat3& aces_to_prophoto, int threads) {
    return ae_preview(Samples<uint16_t>{codes}, width, height, aces_to_prophoto, threads);
}

double auto_exposure_ev(std::span<const float> aces, int width, int height, const Mat3& aces_to_prophoto,
                        const FilmingConstants& film, int threads) {
    const AePreview p = ae_preview(aces, width, height, aces_to_prophoto, threads);
    return weighted_ev(p.prophoto, p.width, p.height, film);
}

double auto_exposure_ev(std::span<const uint16_t> codes, int width, int height, const Mat3& aces_to_prophoto,
                        const FilmingConstants& film, int threads) {
    const AePreview p = ae_preview(codes, width, height, aces_to_prophoto, threads);
    return weighted_ev(p.prophoto, p.width, p.height, film);
}

}  // namespace otaru
