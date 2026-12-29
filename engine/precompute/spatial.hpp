#pragma once
#include "engine/colormath.hpp"
#include "engine/settings.hpp"

#include <vector>

namespace otaru {

// boost_highlights (research B.2) for the image maximum max_raw (over all pixels and channels), CPU double in
// spektrafilm's order. Curve: y = x for x <= x0r, else x + scale * (exp(a dx) - a dx - 1) with dx = (x - x0r) * inv_m.
// Throws std::runtime_error where spektrafilm raises (denominator of k <= 0).
struct BoostCurve {
    enum class Kind { Copy, Zero, Curve } kind = Kind::Copy;
    double x0r = 0, inv_m = 0, a = 0, scale = 0;
};
BoostCurve boost_curve(double boost_ev, double boost_range, double protect_ev, double max_raw);

// The film-exposure blurs (research B.4, B.5) in px for pixel_size_um, CPU double in spektrafilm's order.
struct ExposeEffects {
    double lens_sigma = 0;                 // camera lens blur (all channels) when > 0
    bool scatter = false;                  // raw = (1 - s) raw + s ((1 - w) G(raw; core) + w Exp(raw; tail))
    double scatter_amount = 0;             // s
    Vec3 core_sigma{}, tail_lambda{}, tail_weight{};   // max(., 1e-6) applied; w
    bool halation = false;                 // raw = (raw + a H) / (1 + a) (no division without renormalize)
    Vec3 halation_a{};
    bool renormalize = false;
    std::vector<double> bounce_weight;     // d_k, k = 1..N
    std::vector<Vec3> bounce_sigma;        // max(sigma_h sqrt(k), 1e-6); 0 (copy) for a channel with a = 0 (P3-R8)
};
ExposeEffects expose_effects(const SpatialDigest& sp, double pixel_size_um);

// The DIR-coupler diffusion (research B.6) in px for pixel_size_um, CPU double in spektrafilm's order
// (couplers.py:112-118): active only for diffusion_size_um > 0; one sigma for all channels.
struct DirDiffusion {
    bool active = false;      // corr = (1 - w) G(corr; sigma) + Exp(corr; tail_lambda) w; otherwise corr is kept as is
    double sigma = 0, tail_lambda = 0, tail_weight = 0;
};
DirDiffusion dir_diffusion(const SpatialDigest& sp, double pixel_size_um);

}  // namespace otaru
