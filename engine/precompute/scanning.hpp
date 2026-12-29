#pragma once
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/ndarray.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/settings.hpp"
#include <string>

namespace otaru {

// CAM16 viewing-condition constants of the output white (colour/appearance/cam16.py), L_A = 64, Y_b = 20, surround Average.
struct Cam16 { double D, F_L, n, z, N_bb, N_cb, A_w; Vec3 D_RGB; Vec3 XYZ_w; double Jp_w; };
// The output encoding curve by output_space (P10-R23), colour's cctf_encoding of each, negatives included: sRGB and
// "Display P3" -> sRGB (eotf_inverse_sRGB), "Adobe RGB (1998)" -> AdobeRGB (gamma 563/256), "ProPhoto RGB" -> ProPhotoRGB
// (cctf_encoding_ROMMRGB). encode.comp's tf ids 0, 1, 2.
enum class TransferFunction { sRGB, AdobeRGB, ProPhotoRGB };

// Plan 29 task 4, the Paper "Invert": scan_b inverts each channel of the scan's linear output RGB (after m_scan):
//   t = max(rgb / base, tmin),   out = k (t^-g - 1)
// base is the scan of the unexposed film (cmy 0: its base density alone), so t is the transmittance over the base and -log10 t the
// density over the base D; t^-g = 10^(D / gamma) undoes the film's gamma (g = 1 / gamma), and - 1 puts the base at 0: black. gamma
// and k per channel come from two greys of the film's own curves (dcn, the developed result of a uniform patch): the film raw of
// sRGB 0.184 (midgrey_raw, scaled to mean 1 as the auto exposure does) and 4 times it; gamma is the density slope between them per
// log10 exposure, k makes the 0.184 grey come out 0.184 in every channel (no orange base, grey stays grey). tmin (fix round 1) is the
// film's D-max over the base: t of the scan of each dcn column's largest value (the densest the film develops), so a channel scanned
// darker than that (or at <= 0, out of the space) comes out no brighter than the film's own densest patch; 1e-4 (4 over the base) when
// that scan is not a positive finite t.
struct InvertConstants {
    bool on = false;   // d.s.scan_film && d.s.invert && a negative film
    Vec3 base{1, 1, 1}, k{}, g{}, tmin{1e-4, 1e-4, 1e-4};
};

// Per-(film, print, settings) constants of scanning.scan and the output stage (research A.3 S1, S3, A.5 "Output").
struct ScanConstants {
    std::string output_space;         // d.s.output_space. The matrices, CAM16 and C_max below are all for this colour space
    NdArray weights;                  // {81,3} V.cmf/N (no NaN)
    NdArray channel_density;          // {81,3} of the scanned medium (print; the film when scan_film)
    NdArray base_density;             // {81}
    int lo, hi;                       // inclusive valid wavelength range of the scanned medium
    Vec2 illuminant_xy;               // XYZ_to_xy(sum V.cmf / N)
    Vec3 illuminant_xyz;              // sum V.cmf / N of the scanned medium (Y = 1): the glare adds its multiple
    Mat3 m_scan;                      // XYZ -> linear output RGB: M_out_xyz2rgb . CAT02(illuminant_xy -> output white)
    Mat3 m_out_to_out;                // baked outputs[output_space].out_to_out
    Mat3 m_rgb_to_xyz_w, m_xyz_w_to_rgb;   // gamut compression in/out: output RGB <-> XYZ incl. CAT02(w -> w)
    Mat3 m_rgb_to_lms, m_lms_to_rgb;   // output RGB <-> OkLab LMS (compress_rgb_oklch_chroma's chain, :887@28bf883)
    Cam16 cam16;                      // cam16_classic
    CmaxTable cmax_oklch;             // baked outputs[output_space].cmax_oklch
    CmaxTable cmax_cam16;             // baked outputs[output_space].cmax_cam16 (cam16_classic)
    TransferFunction oetf;
    InvertConstants invert;           // off from precompute_scanning; the Pipeline sets it (precompute_invert)
};
// Throws std::invalid_argument("output space not supported yet: <name>") for a name that is not baked.
ScanConstants precompute_scanning(const Digested& d, const Baked& b);
// The scan of one cmy on the CPU (scan_a then scan_b without glare): linear output RGB.
Vec3 scan_rgb(const ScanConstants& sc, Vec3 cmy);
// InvertConstants for d (off unless d.s.scan_film, d.s.invert and a negative film); sc = precompute_scanning(d, b), dev =
// precompute_develop(d), raw_mid = midgrey_raw(b, filming, 0.184). std::runtime_error if a gamma is not a finite positive number.
InvertConstants precompute_invert(const Digested& d, const ScanConstants& sc, const DevelopConstants& dev, Vec3 raw_mid);
// The OETF of an output space name (the list above); std::invalid_argument("output space not supported yet: <name>").
TransferFunction output_oetf(const std::string& name);

}  // namespace otaru
