#include "engine/precompute/develop.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace otaru {

namespace {

// numpy's binary_search_with_guess (numpy/_core/src/multiarray/compiled_base.c): the index j with arr[j] <= key <
// arr[j + 1] when arr increases, -1 below arr[0], len above arr[len - 1]; on an axis that does not increase, whatever
// these same comparisons find, starting from the guess.
std::ptrdiff_t search_with_guess(double key, const double* arr, std::ptrdiff_t len, std::ptrdiff_t guess) {
    constexpr std::ptrdiff_t kLikelyInCache = 8;   // LIKELY_IN_CACHE_SIZE
    std::ptrdiff_t imin = 0, imax = len;
    if (key > arr[len - 1]) return len;
    if (key < arr[0]) return -1;
    if (len <= 4) {   // linear search; key >= arr[0] here
        std::ptrdiff_t i = 1;
        while (i < len && key >= arr[i]) ++i;
        return i - 1;
    }
    guess = std::max<std::ptrdiff_t>(std::min(guess, len - 3), 1);
    // most likely: guess - 1, guess, guess + 1. numpy's comparisons as written (a NaN in arr fails every one of them)
    if (key < arr[guess]) {
        if (!(key < arr[guess - 1])) return guess - 1;
        imax = guess - 1;
        if (guess > kLikelyInCache && key >= arr[guess - kLikelyInCache]) imin = guess - kLikelyInCache;
    } else {
        if (key < arr[guess + 1]) return guess;
        if (key < arr[guess + 2]) return guess + 1;
        imin = guess + 2;
        if (guess < len - kLikelyInCache - 1 && key < arr[guess + kLikelyInCache]) imax = guess + kLikelyInCache;
    }
    while (imin < imax) {
        const std::ptrdiff_t imid = imin + ((imax - imin) >> 1);
        if (key >= arr[imid]) imin = imid + 1;
        else imax = imid;
    }
    return imin - 1;
}

}  // namespace

std::vector<double> np_interp(const std::vector<double>& x, const std::vector<double>& xp,
                              const std::vector<double>& fp) {
    if (xp.empty() || xp.size() != fp.size()) throw std::invalid_argument("np_interp: xp and fp differ or are empty");
    const std::ptrdiff_t n = std::ptrdiff_t(xp.size());
    const double* dx = xp.data();
    const double* dy = fp.data();
    const double lval = dy[0], rval = dy[n - 1];
    std::vector<double> r(x.size());
    if (n == 1) {   // no NaN test here (numpy's): a NaN x gets fp[0]
        for (size_t i = 0; i < x.size(); ++i) r[i] = x[i] < dx[0] ? lval : x[i] > dx[0] ? rval : dy[0];
        return r;
    }
    std::ptrdiff_t j = 0;   // the guess, carried from one x to the next
    for (size_t i = 0; i < x.size(); ++i) {
        const double xv = x[i];
        if (std::isnan(xv)) {
            r[i] = xv;
            continue;
        }
        j = search_with_guess(xv, dx, n, j);
        if (j == -1) r[i] = lval;
        else if (j == n) r[i] = rval;
        else if (j == n - 1) r[i] = dy[j];
        else if (dx[j] == xv) r[i] = dy[j];   // avoids a non-finite interpolation
        else {
            const double slope = (dy[j + 1] - dy[j]) / (dx[j + 1] - dx[j]);
            r[i] = slope * (xv - dx[j]) + dy[j];
            if (std::isnan(r[i])) {   // NaN in one direction: the other
                r[i] = slope * (xv - dx[j + 1]) + dy[j + 1];
                if (std::isnan(r[i]) && dy[j] == dy[j + 1]) r[i] = dy[j];
            }
        }
    }
    return r;
}

DevelopConstants precompute_develop(const Digested& d) {
    DevelopConstants r;
    const NdArray& curves = d.film.data.density_curves;
    r.log_exposure = d.film.data.log_exposure;
    const size_t n = r.log_exposure.size();
    if (curves.shape != std::vector<size_t>{n, 3})
        throw std::runtime_error("precompute_develop: unexpected density_curves shape for film '" + d.film.info.stock + "'");
    r.positive = d.film.info.type == "positive";

    // D1: dcn = curves - nanmin(curves, axis 0); dmax = nanmax(dcn, axis 0)
    r.dcn = curves;
    for (size_t c = 0; c < 3; ++c) {
        double lo = INFINITY, hi = -INFINITY;
        for (size_t i = 0; i < n; ++i) {
            const double v = curves.at(i, c);
            if (!std::isnan(v)) lo = std::min(lo, v);
        }
        for (size_t i = 0; i < n; ++i) r.dcn.data[i * 3 + c] = curves.at(i, c) - lo;
        for (size_t i = 0; i < n; ++i) {
            const double v = r.dcn.at(i, c);
            if (!std::isnan(v)) hi = std::max(hi, v);
        }
        r.dmax[c] = hi;
    }

    // compute_dir_couplers_matrix (model/couplers.py:143-175@28bf883): M_unit, then m_dir = M_unit * amount (:269)
    Mat3 self{}, inter{}, unit{};
    for (size_t k = 0; k < 3; ++k) self.m[k][k] = d.gamma_samelayer[k] * d.inhibition_samelayer;
    inter.m[0][1] = d.gamma_r_to_gb[0];
    inter.m[0][2] = d.gamma_r_to_gb[1];
    inter.m[1][0] = d.gamma_g_to_rb[0];
    inter.m[1][2] = d.gamma_g_to_rb[1];
    inter.m[2][0] = d.gamma_b_to_rg[0];
    inter.m[2][1] = d.gamma_b_to_rg[1];
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) {
            unit.m[i][j] = self.m[i][j] + inter.m[i][j] * d.inhibition_interlayer;
            r.m_dir.m[i][j] = unit.m[i][j] * d.dir_amount;
        }

    // Langmuir constants (apply_density_correction_dir_couplers, couplers.py:252-267@28bf883): the donor side
    // (langmuir_donor_params :27-30) on a negative, the receiver side (receiver_langmuir_params :76-80) on a positive.
    r.donor_langmuir = !r.positive;
    r.receiver_langmuir = r.positive;
    if (!d.dir_active) {   // apply_density_correction_dir_couplers returns density_cmy (:241-242): no correction at all
        r.m_dir = Mat3{};
        r.donor_langmuir = r.receiver_langmuir = false;
    }
    for (size_t c = 0; c < 3; ++c) {
        r.donor_d_ref[c] = 0.5 * r.dmax[c];
        r.donor_k[c] = d.langmuir_donor_k[c] * r.dmax[c];
    }
    for (size_t m = 0; m < 3; ++m) {
        double c_ref = 0;
        for (size_t k = 0; k < 3; ++k) c_ref += r.donor_d_ref[k] * unit.m[k][m];
        r.receiver_c_ref[m] = c_ref;
        r.receiver_kr[m] = d.langmuir_receiver_k[m] * (2.0 * c_ref);
    }

    // compute_density_curves_before_dir_couplers (model/couplers.py:101-140@28bf883). np.interp of the positive case
    // with -dcn is the same numbers as np.interp with dcn negated twice, so both use one path. The axis le0 need not
    // increase (a high amount folds it back, P11-R23): np_interp searches it as numpy does, so the result is upstream's.
    r.dc0.shape = {n, 3};
    r.dc0.data.assign(n * 3, 0.0);
    std::vector<std::vector<double>> le0(3, std::vector<double>(n)), col(3, std::vector<double>(n));
    for (size_t i = 0; i < n; ++i) {
        Vec3 donor;
        for (size_t k = 0; k < 3; ++k) {
            const double silver = r.positive ? r.dmax[k] - r.dcn.at(i, k) : r.dcn.at(i, k);
            donor[k] = r.donor_langmuir ? silver * (r.donor_k[k] + r.donor_d_ref[k]) / (r.donor_k[k] + silver) : silver;
        }
        for (size_t m = 0; m < 3; ++m) {
            double amount = 0;
            for (size_t k = 0; k < 3; ++k) amount += donor[k] * r.m_dir.m[k][m];
            if (r.receiver_langmuir)
                amount = amount * (r.receiver_kr[m] + r.receiver_c_ref[m]) / (r.receiver_kr[m] + amount);
            le0[m][i] = r.log_exposure.at(i) - amount;
            col[m][i] = r.dcn.at(i, m);
        }
    }
    for (size_t c = 0; c < 3; ++c) {
        const std::vector<double> dc0 = np_interp(r.log_exposure.data, le0[c], col[c]);
        for (size_t i = 0; i < n; ++i) r.dc0.data[i * 3 + c] = dc0[i];
    }
    return r;
}

}  // namespace otaru
