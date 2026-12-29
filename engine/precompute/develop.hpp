#pragma once
#include "engine/colormath.hpp"
#include "engine/ndarray.hpp"
#include "engine/settings.hpp"

namespace otaru {

// Per-film constants of filming.develop (research A.3 D1-D3, DIR couplers).
struct DevelopConstants {
    NdArray log_exposure;   // {256}
    NdArray dcn, dc0;       // {256,3}: curves minus their nanmin; curves before the DIR couplers
    Mat3 m_dir;             // row = donor layer, column = receiving layer, times dir_amount (M_unit before it)
    Vec3 dmax;              // nanmax(dcn, axis 0): positive film uses silver = dmax - d
    bool positive;
    // DIR Langmuir (P10-R15, model/couplers.py:11-99, 246-269@28bf883); the side a film does not use stays linear.
    bool donor_langmuir;      // negative film: g(D) = D (K + D_ref) / (K + D) on the silver (develop_a)
    Vec3 donor_k, donor_d_ref;           // K = langmuir_donor_k * dmax, D_ref = dmax / 2
    bool receiver_langmuir;   // positive film: S(c) = c (K_r + c_ref) / (K_r + c) on dir_corr_blur (develop_b)
    Vec3 receiver_kr, receiver_c_ref;    // c_ref = D_ref . M_unit, K_r = langmuir_receiver_k * 2 c_ref
};
// A new input read here must also be added to Pipeline::K2Key (engine/pipeline.hpp, the stage cache of cmy_film).
// d.dir_active false: m_dir zero and both Langmuir sides off (no correction; dc0 = dcn).
DevelopConstants precompute_develop(const Digested& d);

// np.interp(x, xp, fp) as numpy 2 computes it (numpy/_core/src/multiarray/compiled_base.c, arr_interp with
// binary_search_with_guess, the guess carried from one x to the next), so the same bits also on an xp that does not
// increase (P11-R23): ends held, x on a point gives its fp, a NaN x gives itself, numpy's NaN fallbacks.
// std::invalid_argument for an empty xp or one of another length than fp.
std::vector<double> np_interp(const std::vector<double>& x, const std::vector<double>& xp,
                              const std::vector<double>& fp);

}  // namespace otaru
