#include "engine/precompute/spatial.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace otaru {

BoostCurve boost_curve(double boost_ev, double boost_range, double protect_ev, double max_raw) {
    BoostCurve b;   // utils/numba_boost_hightlights.py:94-119
    if (boost_ev == 0) return b;
    const double m = max_raw;
    if (m == 0.0) {
        b.kind = BoostCurve::Kind::Zero;
        return b;
    }
    const double x0r = std::min(std::max(0.184 * std::pow(2.0, protect_ev), 0.0), m);   // np.clip(., 0, m)
    if (x0r == m) return b;
    const double a = std::pow(28.0, 1.0 - boost_range);
    const double x0 = x0r / m;
    const double denom = std::exp(a * (1.0 - x0)) - a * (1.0 - x0) - 1.0;
    if (denom <= 0.0) throw std::runtime_error("boost: denominator for k is non-positive");
    const double k = (std::pow(2.0, boost_ev) - 1.0) / denom;
    b.kind = BoostCurve::Kind::Curve;
    b.x0r = x0r;
    b.inv_m = 1.0 / m;
    b.a = a;
    b.scale = k * m;
    return b;
}

ExposeEffects expose_effects(const SpatialDigest& sp, double pixel_size_um) {
    ExposeEffects e;
    const double px = pixel_size_um;
    if (sp.lens_blur_um > 0) e.lens_sigma = sp.lens_blur_um / px;   // apply_gaussian_blur_um, diffusion.py:90-101
    if (!sp.halation_active) return e;                               // apply_halation_um, diffusion.py:24-79
    const auto any_pos = [](const Vec3& v) { return v[0] > 0 || v[1] > 0 || v[2] > 0; };
    Vec3 sc, st;
    for (int c = 0; c < 3; ++c) {
        sc[c] = sp.scatter_core_um[c] * sp.scatter_spatial_scale / px;
        st[c] = sp.scatter_tail_um[c] * sp.scatter_spatial_scale / px;
    }
    if (sp.scatter_amount > 0 && (any_pos(sc) || any_pos(st))) {
        e.scatter = true;
        e.scatter_amount = sp.scatter_amount;
        e.tail_weight = sp.scatter_tail_weight;
        for (int c = 0; c < 3; ++c) {
            e.core_sigma[c] = std::max(sc[c], 1e-6);
            e.tail_lambda[c] = std::max(st[c], 1e-6);
        }
    }
    Vec3 a, sh;
    for (int c = 0; c < 3; ++c) {
        a[c] = sp.halation_strength[c] * sp.halation_amount;
        sh[c] = sp.halation_first_sigma_um[c] * sp.halation_spatial_scale / px;
    }
    const int n = sp.halation_n_bounces;
    if (n >= 1 && any_pos(a) && any_pos(sh)) {
        e.halation = true;
        e.halation_a = a;
        e.renormalize = sp.halation_renormalize;
        double total = 0;   // numpy sum: sequential below 8 terms
        for (int k = 1; k <= n; ++k) total += e.bounce_weight.emplace_back(std::pow(sp.halation_bounce_decay, k - 1));
        for (double& d : e.bounce_weight) d /= total;
        for (int k = 1; k <= n; ++k) {
            Vec3& s = e.bounce_sigma.emplace_back();
            for (int c = 0; c < 3; ++c) s[c] = a[c] != 0 ? std::max(sh[c] * std::sqrt(double(k)), 1e-6) : 0.0;
        }
    }
    return e;
}

DirDiffusion dir_diffusion(const SpatialDigest& sp, double pixel_size_um) {
    DirDiffusion d;
    if (sp.dir_diffusion_size_um <= 0) return d;
    d.active = true;
    d.sigma = sp.dir_diffusion_size_um / pixel_size_um;
    d.tail_lambda = sp.dir_diffusion_tail_um / pixel_size_um;
    d.tail_weight = sp.dir_diffusion_tail_weight;
    return d;
}

}  // namespace otaru
