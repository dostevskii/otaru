#include "engine/precompute/filming.hpp"

#include "engine/camera_filter.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace otaru {

namespace {

// spektrafilm _quad2tri / _tri2quad (utils/spectral_upsampling.py:48-67@28bf883).
Vec2 quad2tri(Vec2 tc) {
    const double r = std::sqrt(tc[0]);
    return {1 - r, tc[1] * r};
}

// compress_xy_radial (utils/gamut_compression.py:386-422@28bf883) with InputGamutCompressSpec's knee (0.815, 1, 1.2)
// (:90) and the ray-polygon intersection of _ray_polygon_distance (:330-383), edge parameter s within [-1e-9, 1 + 1e-9]
// (:380). polygon is closed: {N+1, 2}, first vertex repeated; every edge is tried (P10-R14).
Vec2 compress_xy_radial(Vec2 xy, Vec2 white, const NdArray& polygon) {
    const double dx = xy[0] - white[0], dy = xy[1] - white[1];
    const double dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 1e-9) return xy;   // at-white: undefined direction, unchanged
    const double safe = std::fmax(dist, 1e-12);
    const double ux = dx / safe, uy = dy / safe;
    double boundary = INFINITY;
    for (size_t k = 0; k + 1 < polygon.shape[0]; ++k) {
        const double ax = polygon.at(k, 0), ay = polygon.at(k, 1);
        const double ex = polygon.at(k + 1, 0) - ax, ey = polygon.at(k + 1, 1) - ay;
        const double den = ux * ey - uy * ex;
        if (!(std::abs(den) > 1e-12)) continue;
        const double ox = white[0] - ax, oy = white[1] - ay;
        const double t = (-ox * ey + oy * ex) / den;
        const double s = (-ox * uy + oy * ux) / den;
        // The 1e-9 slack on s never decides on the fixed 192x192 grid: no ray from D65 through a cell hits a hull
        // vertex (plan 10 task 3, break b5). Kept as upstream's :380.
        if (t > 1e-9 && s >= -1e-9 && s <= 1.0 + 1e-9 && t < boundary) boundary = t;
    }
    const double d = reinhard_knee(dist / std::fmax(boundary, 1e-12), 0.815, 1.0, 1.2);
    return {white[0] + ux * (d * boundary), white[1] + uy * (d * boundary)};
}

// One axis of scipy map_coordinates(order=1, mode='nearest'): the coordinate is clamped to [0, n-1],
// weights are (1 - f, 1 - (1 - f)) as scipy computes them, the upper tap is clamped to n-1.
struct Taps {
    size_t i0, i1;
    double w0, w1;
};
Taps taps(double c, size_t n) {
    c = std::clamp(c, 0.0, double(n - 1));
    const double f = std::floor(c);
    const double w0 = 1.0 - (c - f);
    const size_t i0 = size_t(f);
    return {i0, std::min(i0 + 1, n - 1), w0, 1.0 - w0};
}

// remap_tc_lut_for_compression's sample point of each n x n cell (i, j): the taps of tri2quad(compress(quad2tri(tc))).
// They depend only on D65, the CMFs and the baked hull, not on the film (P10-R14): made once per process (P11-R8 (4),
// about 48 of precompute_filming's 54 ms). ponytail: the first Baked's; the process loads one Baked.
struct RemapTaps {
    Taps i, j;
};
const std::vector<RemapTaps>& remap_taps(const Baked& b, size_t n) {
    static std::once_flag once;
    static std::vector<RemapTaps> cells;
    std::call_once(once, [&] {
        // centred on D65 whatever the film's reference illuminant (spectral_upsampling.py:433-434), against the hull
        const Vec2 d65 = spd_xy(b.illuminants.at("D65"), b.cmfs);
        const double last = double(n - 1);
        cells.resize(n * n);
        for (size_t i = 0; i < n; ++i)
            for (size_t j = 0; j < n; ++j) {
                const Vec2 xy = compress_xy_radial(quad2tri({double(i) / last, double(j) / last}), d65, b.locus_hull_xy);
                const Vec2 tc = tri2quad(xy);
                cells[i * n + j] = {taps(tc[0] * last, n), taps(tc[1] * last, n)};
            }
    });
    if (cells.size() != n * n) throw std::logic_error("precompute_filming: remap coordinates made for another LUT size");
    return cells;
}

}  // namespace

Vec2 tri2quad(Vec2 xy) {
    const double y = xy[1] / std::fmax(1.0 - xy[0], 1e-10);
    const double x = (1.0 - xy[0]) * (1.0 - xy[0]);
    return {std::clamp(x, 0.0, 1.0), std::clamp(y, 0.0, 1.0)};
}

// apply_lut_cubic_2d for one coordinate, every channel (utils/fast_interp_lut.py:601-634, 647-690@28bf883, research D.3), double.
std::vector<double> lookup_tc(const NdArray& lut, Vec2 tc) {
    const size_t L = lut.shape[0], C = lut.shape[2];
    const double Ld = double(L - 1);
    auto base_frac = [&](double c, long& base, double& frac) {
        c = std::clamp(c, 0.0, Ld);
        if (c >= Ld) {
            base = long(L) - 2;
            frac = 1.0;
        } else {
            base = long(std::floor(c));
            frac = c - double(base);
        }
    };
    auto mitchell = [](double t) {
        const double x = std::abs(t);
        if (x < 1) return (1.0 / 6) * (7 * x * x * x - 12 * x * x + 16.0 / 3);
        if (x < 2) return (1.0 / 6) * ((-7.0 / 3) * x * x * x + 12 * x * x - 20 * x + 32.0 / 3);
        return 0.0;
    };
    auto refl = [&](long i) { return size_t(i < 0 ? -i : (i >= long(L) ? 2 * long(L - 1) - i : i)); };
    long bx, by;
    double fx, fy;
    base_frac(tc[0] * Ld, bx, fx);
    base_frac(tc[1] * Ld, by, fy);
    const double wx[4] = {mitchell(fx + 1), mitchell(fx), mitchell(fx - 1), mitchell(fx - 2)};
    const double wy[4] = {mitchell(fy + 1), mitchell(fy), mitchell(fy - 1), mitchell(fy - 2)};
    std::vector<double> out(C, 0.0);
    double ws = 0;
    for (int i = 0; i < 4; ++i) {
        const size_t xi = refl(bx - 1 + i);
        for (int j = 0; j < 4; ++j) {
            const size_t yj = refl(by - 1 + j);
            const double w = wx[i] * wy[j];
            ws += w;
            for (size_t c = 0; c < C; ++c) out[c] += w * lut.at(xi, yj, c);
        }
    }
    for (double& v : out) v /= ws;
    return out;
}

Vec3 lookup_tc_lut(const NdArray& lut, Vec2 tc) {
    const std::vector<double> v = lookup_tc(lut, tc);
    return {v[0], v[1], v[2]};
}

FilmingConstants precompute_filming(const Digested& d, const Baked& b) {
    FilmingConstants f;
    const auto& ref = d.film.info.reference_illuminant;
    const auto it = b.illuminants.find(ref);
    if (it == b.illuminants.end()) throw std::runtime_error("reference illuminant not baked: " + ref);
    const NdArray& illum = it->second;
    f.xy_ref = spd_xy(illum, b.cmfs);
    f.m_first = von_kries(b.cat16, xy_to_XYZ(b.prophoto.whitepoint), xy_to_XYZ(f.xy_ref)) * b.prophoto.rgb_to_xyz;
    f.film_gain = std::pow(2.0, d.s.film_exposure_ev);

    // compute_hanatos2025_tc_lut (utils/spectral_upsampling.py:373-436@28bf883), window on, surface off, no blur.
    // A BW film (P13-R2) has no window (its params are null): raw_lut = spectra . S (:414-415), no white normalisation;
    // its sensitivity already puts mid-grey at raw 1 (:456-457). Its three lanes hold the same S.
    const bool bw = is_bw(d.film);
    const NdArray& logS = d.film.data.log_sensitivity;          // {81,3}
    const NdArray& p = d.film.data.hanatos2025_adaptation_window_params;
    const NdArray& spectra = b.irradiance_xy_tc;                // {n,n,81}
    const size_t nl = b.wavelengths.size(), n = spectra.shape[0];
    if ((!bw && p.size() != 4) || logS.shape != std::vector<size_t>{nl, 3} || illum.size() != nl ||
        spectra.shape != std::vector<size_t>{n, n, nl})
        throw std::runtime_error("precompute_filming: unexpected shapes for film '" + d.film.info.stock + "'");

    // S = nan_to_num(10**log_sensitivity)
    std::vector<double> S(nl * 3), weights(nl * 3);
    for (size_t k = 0; k < nl * 3; ++k) {
        const double s = std::pow(10.0, logS.data[k]);
        S[k] = std::isnan(s) ? 0.0 : s;
    }
    // The camera filter's transmittance multiplies the sensitivity (filming.py:117-123@28bf883), after the nan_to_num and
    // before everything that reads S: the colour white normalisation below (:398-412) then runs on the filtered S, as
    // upstream's compute_hanatos2025_tc_lut gets it. No renormalisation. "none": S untouched (bit-identical).
    if (d.s.camera_filter != "none") {
        const NdArray T = camera_filter_transmittance(d.filters_dir, d.s.camera_filter, b.wavelengths);
        for (size_t l = 0; l < nl; ++l)
            for (size_t c = 0; c < 3; ++c) S[l * 3 + c] *= T.data[l];
    }
    if (bw) {
        weights = S;
    } else {
        // eval_erf4_spectral_bandpass (:269-280)
        const double sqrt2 = std::sqrt(2.0);
        std::vector<double> window(nl);
        for (size_t l = 0; l < nl; ++l) {
            const double wl = b.wavelengths.data[l];
            const double edge_uv = 0.5 * (1.0 + std::erf((wl - p.data[0]) / (p.data[1] * sqrt2)));
            const double edge_ir = 0.5 * (1.0 - std::erf((wl - p.data[2]) / (p.data[3] * sqrt2)));
            window[l] = edge_uv * edge_ir;
        }
        // White balance on the white the LUT reconstructs, not the bare illuminant (:398-412): N = the spectra at
        // tri2quad(xy_ref) by the runtime's cubic sampler; n_c = sum S N w / sum S N; weights = S * (w / n_c)
        const std::vector<double> neutral = lookup_tc(spectra, tri2quad(f.xy_ref));
        for (size_t c = 0; c < 3; ++c) {
            double num = 0, den = 0;
            for (size_t l = 0; l < nl; ++l) {
                num += S[l * 3 + c] * neutral[l] * window[l];
                den += S[l * 3 + c] * neutral[l];
            }
            const double norm = num / den;
            for (size_t l = 0; l < nl; ++l) weights[l * 3 + c] = S[l * 3 + c] * (window[l] / norm);
        }
    }
    // raw_lut[i,j,c] = sum_l spectra[i,j,l] * weights[l,c]
    std::vector<double> raw(n * n * 3, 0.0);
    for (size_t ij = 0; ij < n * n; ++ij)
        for (size_t l = 0; l < nl; ++l) {
            const double v = spectra.data[ij * nl + l];
            for (size_t c = 0; c < 3; ++c) raw[ij * 3 + c] += v * weights[l * 3 + c];
        }

    // remap_tc_lut_for_compression (utils/gamut_compression.py:1264-1358@28bf883): new[tc] = raw[tri2quad(compress(quad2tri(tc)))],
    // the sample points from remap_taps.
    const std::vector<RemapTaps>& remap = remap_taps(b, n);
    f.tc_lut.shape = {n, n, 3};
    f.tc_lut.data.resize(n * n * 3);
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j < n; ++j) {
            const Taps& ti = remap[i * n + j].i;
            const Taps& tj = remap[i * n + j].j;
            for (size_t c = 0; c < 3; ++c) {
                auto at = [&](size_t a, size_t bb) { return raw[(a * n + bb) * 3 + c]; };
                double v = 0.0;   // scipy's sum order: (i0,j0), (i0,j1), (i1,j0), (i1,j1)
                v += at(ti.i0, tj.i0) * ti.w0 * tj.w0;
                v += at(ti.i0, tj.i1) * ti.w0 * tj.w1;
                v += at(ti.i1, tj.i0) * ti.w1 * tj.w0;
                v += at(ti.i1, tj.i1) * ti.w1 * tj.w1;
                f.tc_lut.data[(i * n + j) * 3 + c] = v;
            }
        }
    return f;
}

const FilmingConstants& shared_filming(const Digested& d, const Baked& b) {
    static std::mutex m;
    static std::map<std::pair<std::string, std::string>, FilmingConstants> films;   // std::map: references stay valid as it grows
    const std::lock_guard<std::mutex> lock(m);
    const auto key = std::make_pair(d.s.film, d.s.camera_filter);   // P13-R4: the filter is in the tc_lut
    auto it = films.find(key);
    if (it == films.end()) {
        // ponytail: a new film is computed while the lock is held (~2.5 ms, the process's first ~50 ms with the remap
        // taps), so a caller wanting another, cached film waits for it; a per-film once / shared_future made outside
        // the lock if that wait ever shows in the app's timing (P11-R9 G2).
        FilmingConstants f = precompute_filming(d, b);
        f.film_gain = std::numeric_limits<double>::quiet_NaN();   // per settings, not per film: never read from here
        it = films.emplace(key, std::move(f)).first;
    }
    return it->second;
}

}  // namespace otaru
