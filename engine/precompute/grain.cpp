#include "engine/precompute/grain.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>

namespace otaru {

namespace {

void require_layers_shape(const NdArray& dcl, size_t nodes) {
    if (dcl.shape != std::vector<size_t>{nodes, 3, 3})
        throw std::runtime_error("grain: density_curves_layers must be {" + std::to_string(nodes) + ",3,3}");
}

}  // namespace

GrainLayers grain_layers(const StochasticDigest& g, const NdArray& dcl) {
    require_layers_shape(dcl, dcl.shape.empty() ? 0 : dcl.shape[0]);
    GrainLayers r{};
    double dml[3][3];   // nanmax(density_curves_layers, axis=0)
    for (size_t l = 0; l < 3; ++l)
        for (size_t c = 0; c < 3; ++c) {
            double m = NAN;
            for (size_t i = 0; i < dcl.shape[0]; ++i) {
                const double v = dcl.at(i, l, c);
                if (!std::isnan(v) && !(v <= m)) m = v;
            }
            dml[l][c] = m;
        }
    for (size_t c = 0; c < 3; ++c) {
        const double total = dml[0][c] + dml[1][c] + dml[2][c];   // np.sum(axis=0): sequential over 3 rows
        for (size_t l = 0; l < 3; ++l) {
            r.frac[l][c] = dml[l][c] / total;
            r.dmin[l][c] = r.frac[l][c] * g.density_min[c];
            r.dmax[l][c] = dml[l][c] + r.dmin[l][c];
        }
    }
    // _coarsest_area_from_curves (grain.py:171-199@28bf883): the realized peak over the curves (NaN as 0, nan_to_num)
    // of S = sum_l (scale_l / frac_l) D_l (Dmax_l - u D_l), D_l = curve + dmin_l absolute; a = (rms / 1000)^2 A48 / S.
    const double a48 = std::numbers::pi * ((48.0 / 2.0) * (48.0 / 2.0));   // _RMS_APERTURE_AREA_UM2 = pi 24^2 (grain.py:40)
    for (size_t c = 0; c < 3; ++c) {
        double peak = NAN;   // np.nanmax over the nodes
        for (size_t i = 0; i < dcl.shape[0]; ++i) {
            double sum = 0;
            for (size_t l = 0; l < 3; ++l) {
                double v = dcl.at(i, l, c);
                if (std::isnan(v)) v = 0;
                else if (std::isinf(v)) v = v > 0 ? DBL_MAX : -DBL_MAX;
                const double d_abs = v + r.dmin[l][c];
                const double weight = g.particle_scale_sublayers[l] / r.frac[l][c];
                const double var = weight * d_abs * (r.dmax[l][c] - g.uniformity[c] * d_abs);
                sum = l == 0 ? var : sum + var;
            }
            if (!std::isnan(sum) && !(sum <= peak)) peak = sum;
        }
        const double sigma_in = g.rms_granularity[c] / 1000.0;
        r.a_coarsest[c] = sigma_in * sigma_in * a48 / std::max(peak, 1e-9);
    }
    return r;
}

GrainParticles grain_particles(const StochasticDigest& g, const GrainLayers& L, double pixel_size_um) {
    GrainParticles r{};
    const double pixel_area = pixel_size_um * pixel_size_um;
    for (size_t l = 0; l < 3; ++l)
        for (size_t c = 0; c < 3; ++c) {
            // _layer_grain_params (grain.py:243-246@28bf883)
            const double area = L.a_coarsest[c] * g.particle_scale_sublayers[l];
            r.n[l][c] = pixel_area * L.frac[l][c] / area;
            r.od[l][c] = L.dmax[l][c] / r.n[l][c];
            r.sigma_dye[l][c] = g.blur_dye_clouds_um * std::sqrt(r.od[l][c]);
        }
    return r;
}

std::vector<float> layer_interp_table(const NdArray& dcn, const NdArray& dcl, bool positive) {
    constexpr size_t N = 256;
    if (dcn.shape != std::vector<size_t>{N, 3}) throw std::runtime_error("grain: layer interpolation needs 256 curve nodes");
    require_layers_shape(dcl, N);
    const double sign = positive ? -1.0 : 1.0;
    std::vector<float> t(1 + 3 * 6 * N, 0.0f);
    t[0] = float(sign);
    for (size_t c = 0; c < 3; ++c) {
        float* hi = &t[1 + c * 6 * N];
        float *lo = hi + N, *inv = lo + N, *fp = inv + N;
        for (size_t i = 0; i < N; ++i) {
            const double a = sign * dcn.at(i, c);
            float h = float(a);
            if (double(h) < a) h = std::nextafter(h, INFINITY);   // rounded up: h <= x is a <= x for a float x
            hi[i] = h;
            lo[i] = float(a - double(h));
            if (i + 1 < N) {
                const double dx = sign * dcn.at(i + 1, c) - a;
                inv[i] = dx != 0 ? float(1.0 / dx) : 0.0f;
            }
            for (size_t l = 0; l < 3; ++l) fp[3 * i + l] = float(dcl.at(i, l, c));
        }
    }
    return t;
}

}  // namespace otaru
