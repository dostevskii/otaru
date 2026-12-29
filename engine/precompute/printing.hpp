#pragma once
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/ndarray.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/settings.hpp"

namespace otaru {

// Per-(film, print, settings) constants of printing.expose / printing.develop (research A.3).
struct PrintConstants {
    NdArray i_print;        // {81} TH-KG3 enlarger light through the dichroic filters, incl. y/m shifts
    NdArray d_mid;          // {81} mid-grey spectral density: sRGB 0.184*2^film_exposure_ev, un-normalised film
                            // curves, no DIR. NaN outside the film's valid wavelengths. Without print exposure
                            // compensation Python has no such density; the plain 0.184 one is stored then. Its raw is
                            // x _midgray_autoexposure_scale when auto_exposure (P10-R17, printing.cpp).
    double f_mid;           // exposure factor (A.3 branch table)
    Vec3 preflash;          // 0 when preflash_exposure == 0
    NdArray print_weights;  // {81,3} i_print * nan_to_num(10^print.log_sensitivity)
    NdArray print_curves;   // {256,3} fitted print model, Phi(x) = 0.5 erfc(-x/sqrt2), inactive morph
    NdArray print_log_exposure;   // {256}
    int film_lo, film_hi;   // inclusive range where film channel_density and base_density are all finite
};
PrintConstants precompute_printing(const Digested& d, const Baked& b, const FilmingConstants& f);
// The film raw of the linear sRGB grey (grey, grey, grey) through the film's tc_lut (_rgb_to_film_raw(rgb_midgray),
// runtime/stages/filming.py:143-150@28bf883); the print balance uses grey 0.184.
Vec3 midgrey_raw(const Baked& b, const FilmingConstants& f, double grey);

}  // namespace otaru
