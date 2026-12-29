#pragma once
#include "engine/code_value.hpp"
#include "engine/colormath.hpp"
#include "engine/lens.hpp"
#include "engine/precompute/filming.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace otaru {

// spektrafilm's auto-exposure of 28bf883 (P10-R17), CPU double: small_preview = skimage rescale(order=0, anti_aliasing)
// of the whole image to a long edge of 256 (_compute_small_preview, runtime/services/resize.py:42-52@28bf883), each
// pixel to film raw through film.m_first and film.tc_lut (rgb_to_raw_hanatos2025, utils/spectral_upsampling.py:125-150,
// 438-455@28bf883), then measure_raw_autoexposure_ev(raw, 'center_weighted', target 1) (utils/autoexposure.py:99-123):
// the mean of the three raw channels, centre-weighted.
// prophoto: linear ProPhoto RGB, H*W*3, pixel-interleaved. Returns the EV to add (image * 2^ev).
// Returns 0 when the weighted raw is <= 0 or not finite (Python maps +-inf to 0; a negative or NaN stays NaN there).
// Throws std::invalid_argument for a bad size.
double measure_raw_autoexposure_ev(std::span<const double> prophoto, int width, int height,
                                   const FilmingConstants& film);

// The small_preview of aces_to_prophoto . aces in double (long side <= 256; an image already that small is its own
// preview), without the full-frame copy: pass 1 converts and takes min/max in parallel; pass 2 converts only the source
// rows of each sampled row. The same doubles for every thread count (P11-R8: made once per photo, metered per film).
struct AePreview {
    std::vector<double> prophoto;   // width*height*3, pixel-interleaved linear ProPhoto RGB
    int width = 0, height = 0;
    // plan 20 task 4 review: the lens the picture was corrected with (app::ae_lens_key); {profile = false}: none (ae_preview itself)
    LensCorrection lens = LensCorrection{.profile = false};
};
// threads <= 0: std::thread::hardware_concurrency(). Throws std::invalid_argument for a bad size.
AePreview ae_preview(std::span<const float> aces, int width, int height, const Mat3& aces_to_prophoto, int threads = 0);

// measure_raw_autoexposure_ev(aces_to_prophoto . aces in double, width, height, film), i.e. the metering of
// ae_preview(aces, width, height, aces_to_prophoto, threads): the same EV bit for bit. Throws std::invalid_argument for a
// bad size.
double auto_exposure_ev(std::span<const float> aces, int width, int height, const Mat3& aces_to_prophoto,
                        const FilmingConstants& film, int threads = 0);

// Plan 17c (P17c-R5): the same from a RAW's codes (width*height*3 uint16): the same doubles / EV bit for bit as the float
// overloads of code_value of each code, without the widened copy. Throws as those.
AePreview ae_preview(std::span<const uint16_t> codes, int width, int height, const Mat3& aces_to_prophoto, int threads = 0);
double auto_exposure_ev(std::span<const uint16_t> codes, int width, int height, const Mat3& aces_to_prophoto,
                        const FilmingConstants& film, int threads = 0);

// Plan 17d (P17d-R3): ae_preview of any samples (T float, uint16_t or uint8_t; a picture's codes read through its transform): the
// doubles of the float overload of s[i] of each sample, bit for bit. The span overloads call it. Throws as those.
template <class T>
AePreview ae_preview(Samples<T> s, int width, int height, const Mat3& aces_to_prophoto, int threads = 0);

}  // namespace otaru
