#include "engine/lines.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <stdexcept>

namespace otaru {

// The comments name the paper's sections by their titles (von Gioi et al., IPOL 2012).
std::vector<GuideLine> find_lines(std::span<const float> grey, int w, int h) {
    if (w <= 0 || h <= 0 || grey.size() != size_t(w) * size_t(h)) throw std::invalid_argument("find_lines: the picture's size is wrong");
    std::vector<GuideLine> out;
    const int gw = w - 1, gh = h - 1;   // the 2 x 2 mask does not use the last column and row
    if (gw <= 0 || gh <= 0) return out;
    const size_t n = size_t(gw) * size_t(gh);
    constexpr double kPi = std::numbers::pi;
    const double tau = kLineTauDeg * kPi / 180;
    const double rho = kLineQuant / std::sin(tau);   // "Gradient threshold": |g| below q / sin(tau) gives an angle error above tau

    // "Gradient computation": the 2 x 2 mask and the level-line angle (the gradient turned a quarter); the mask at (x, y) sits on the corner
    // (x + 1, y + 1) of picture coordinates where pixel i covers [i, i + 1)
    std::vector<float> mag(n), ang(n);
    std::vector<uint8_t> used(n);   // 1: below rho or in a region ("Region growing": NOT USABLE / USED)
    float gmax = 0;
    auto I = [&](int x, int y) { return double(grey[size_t(y) * size_t(w) + size_t(x)]); };
    for (int y = 0; y < gh; ++y)
        for (int x = 0; x < gw; ++x) {
            const double gx = (I(x + 1, y) + I(x + 1, y + 1) - I(x, y) - I(x, y + 1)) / 2;
            const double gy = (I(x, y + 1) + I(x + 1, y + 1) - I(x, y) - I(x + 1, y)) / 2;
            const size_t i = size_t(y) * size_t(gw) + size_t(x);
            mag[i] = float(std::sqrt(gx * gx + gy * gy));
            ang[i] = float(std::atan2(gx, -gy));
            used[i] = !(mag[i] >= rho);   // a NaN is not usable and never reaches bin()
            if (!used[i]) gmax = std::max(gmax, mag[i]);
        }
    if (gmax <= 0) return out;

    // "Gradient pseudo-ordering": seeds from the largest |g| down, 1024 bins (row-major order inside a bin)
    constexpr int kBins = 1024;
    auto bin = [&](size_t i) { return std::min(kBins - 1, int(double(mag[i]) * kBins / gmax)); };
    std::vector<size_t> start(kBins + 1, 0), seeds;
    for (size_t i = 0; i < n; ++i)
        if (!used[i]) ++start[size_t(kBins - 1 - bin(i)) + 1];
    for (int b = 0; b < kBins; ++b) start[size_t(b) + 1] += start[size_t(b)];
    seeds.resize(start[kBins]);
    for (size_t i = 0; i < n; ++i)
        if (!used[i]) seeds[start[size_t(kBins - 1 - bin(i))]++] = i;

    auto px = [&](size_t i) { return double(i % size_t(gw) + 1); };
    auto py = [&](size_t i) { return double(i / size_t(gw) + 1); };
    auto off = [&](double a, double b) {   // the angle between a and b, both atan2 results (|a - b| <= 2 pi): 0..pi
        const double d = std::abs(a - b);
        return d > kPi ? std::abs(2 * kPi - d) : d;
    };
    std::vector<size_t> reg;
    double theta = 0;   // the region's angle

    // "Region growing": from the seed over 8 neighbours whose angle is within tol of the region's angle, updated on every pixel added
    auto grow = [&](size_t seed, double tol) {
        reg.assign(1, seed);
        used[seed] = 1;
        theta = ang[seed];
        double sx = std::cos(theta), sy = std::sin(theta);
        for (size_t k = 0; k < reg.size(); ++k) {
            const int x = int(reg[k] % size_t(gw)), y = int(reg[k] / size_t(gw));
            for (int qy = std::max(0, y - 1); qy <= std::min(gh - 1, y + 1); ++qy)
                for (int qx = std::max(0, x - 1); qx <= std::min(gw - 1, x + 1); ++qx) {
                    const size_t q = size_t(qy) * size_t(gw) + size_t(qx);
                    if (used[q] || off(ang[q], theta) > tol) continue;
                    used[q] = 1;
                    reg.push_back(q);
                    sx += std::cos(double(ang[q]));
                    sy += std::sin(double(ang[q]));
                    theta = std::atan2(sy, sx);
                }
        }
    };

    // "Rectangular approximation": |g|-weighted centre; the direction is the eigenvector of the inertia matrix's smaller eigenvalue (the
    // weighted spread's main axis), turned by pi when it disagrees with the region's angle; the ends and the width are the projections' extremes
    struct Rect { double cx, cy, ux, uy, lmin, lmax, width; double len() const { return lmax - lmin; } };
    auto fit = [&]() {
        double sg = 0, cx = 0, cy = 0;
        for (const size_t i : reg) {
            sg += mag[i];
            cx += mag[i] * px(i);
            cy += mag[i] * py(i);
        }
        cx /= sg;
        cy /= sg;
        double sxx = 0, syy = 0, sxy = 0;
        for (const size_t i : reg) {
            const double dx = px(i) - cx, dy = py(i) - cy;
            sxx += mag[i] * dx * dx;
            syy += mag[i] * dy * dy;
            sxy += mag[i] * dx * dy;
        }
        double phi = 0.5 * std::atan2(2 * sxy, sxx - syy);
        if (off(phi, theta) > tau) phi += kPi;
        Rect r{cx, cy, std::cos(phi), std::sin(phi), 0, 0, 0};
        double wmin = 0, wmax = 0;
        for (const size_t i : reg) {
            const double dx = px(i) - cx, dy = py(i) - cy;
            const double l = dx * r.ux + dy * r.uy, t = -dx * r.uy + dy * r.ux;
            r.lmin = std::min(r.lmin, l), r.lmax = std::max(r.lmax, l), wmin = std::min(wmin, t), wmax = std::max(wmax, t);
        }
        r.width = std::max(1.0, wmax - wmin);
        return r;
    };
    auto dense = [&](const Rect& r) { return double(reg.size()) / (r.len() * r.width) >= kLineDensity; };

    struct Found { GuideLine g; double len; };
    std::vector<Found> found;
    const double min_len = kLineMinShare * std::max(w, h);
    for (const size_t seed : seeds) {
        if (used[seed]) continue;
        grow(seed, tau);
        // n 8-connected pixels span at most (n - 1) sqrt 2: a region that cannot reach the length is not fitted
        if (double(reg.size() - 1) * std::numbers::sqrt2 < min_len) continue;
        Rect r = fit();
        // P21b-R3 step 6: accept when dense and long enough, else refine. Refining never lengthens a region, so a short one is rejected now.
        if (r.len() < min_len) continue;
        if (!dense(r)) {
            // "Region refinement", first try: grow again from the seed with tau' = the spread (standard deviation around their mean) of the
            // angles of the region's pixels within the rectangle's width of the seed; the old region's pixels are free again before the regrowth
            const double sxs = px(seed), sys = py(seed);
            double s1 = 0, s2 = 0, cnt = 0;
            for (const size_t i : reg)
                if (std::hypot(px(i) - sxs, py(i) - sys) <= r.width) {
                    const double d = std::remainder(double(ang[i]) - theta, 2 * kPi);
                    s1 += d, s2 += d * d, cnt += 1;
                }
            const double mean = s1 / cnt, tau2 = std::sqrt(std::max(0.0, s2 / cnt - mean * mean));
            for (const size_t i : reg) used[i] = 0;
            grow(seed, tau2);
            r = fit();
            // second try: shrink the region's radius around the seed by 0.75 at a time, dropping the farthest pixels (free again), until it
            // is dense or too short. theta stays the regrown region's angle; harmless: fit() uses it only to choose between phi and phi + pi,
            // which only orders the two ends
            double rad = 0;
            for (const size_t i : reg) rad = std::max(rad, std::hypot(px(i) - sxs, py(i) - sys));
            while (reg.size() > 1 && r.len() >= min_len && !dense(r)) {
                rad *= 0.75;
                const size_t dropped = std::erase_if(reg, [&](size_t i) {
                    if (std::hypot(px(i) - sxs, py(i) - sys) <= rad) return false;
                    used[i] = 0;
                    return true;
                });
                if (dropped && reg.size() > 1) r = fit();
            }
            if (reg.size() < 2 || r.len() < min_len || !dense(r)) continue;
        }
        found.push_back({{{(r.cx + r.lmin * r.ux) / w, (r.cy + r.lmin * r.uy) / h}, {(r.cx + r.lmax * r.ux) / w, (r.cy + r.lmax * r.uy) / h}},
                         r.len()});
    }
    std::stable_sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.len > b.len; });
    out.reserve(found.size());
    for (const Found& f : found) out.push_back(f.g);
    return out;
}

}  // namespace otaru
