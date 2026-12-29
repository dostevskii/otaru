// neutral_target, patch_mean, pick_radius: from SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6
// (NeutralPick.swift), GPL-3.0-or-later; modified 2026-12-03 (NOTICE).
#pragma once
#include "engine/baked.hpp"
#include "engine/code_value.hpp"
#include "engine/colormath.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace otaru {

// White-balance shift (plan 6, P6-R8): the scene light was `target`, not the as-shot light. A CAT02 von Kries matrix on
// the ACES2065-1 image, folded into the expose matrix. K is the Robertson (1968) CCT, tint = kTintScale * Duv.
struct CctDuv { double cct = 0, duv = 0; };
// Robertson 1968 with colour-science 0.4.7's isotemperature table (corrected 325-mired row). Duv > 0 is above the locus.
CctDuv xy_to_cct_duv(Vec2 xy);
Vec2 cct_duv_to_xy(double cct, double duv);
inline constexpr double kTintScale = 3000.0;                // tint = kTintScale * duv
inline constexpr Vec2 kDaylightXy{0.3127, 0.3290};          // daylight = D65
inline constexpr Vec2 kTungstenXy{0.447524, 0.407640};      // spektrafilm 'tungsten' (2850 K, Kang 2002)
// W in ACES2065-1: aces.xyz_to_rgb * von_kries(cat02, XYZ(target), XYZ(as_shot)) * aces.rgb_to_xyz, whites at Y = 1.
// Raising the target temperature above the as-shot one warms the image.
Mat3 wb_matrix(const Baked& baked, Vec2 as_shot_xy, Vec2 target_xy);

// The WB eyedropper (plan 16a, P16-R10; after SpektraLab NeutralPick.swift's decode side, modified).
// The target light whose wb_matrix(baked, as_shot_xy, cct_duv_to_xy(cct, duv)) makes `aces` (ACES2065-1, the host input's
// patch mean) R = G = B: the closed form LMS_target ∝ LMS(as_shot) ∘ p ⊘ q, p = cat02 · aces.rgb_to_xyz · aces, q = the
// same of (1, 1, 1); then Newton on (cct, duv) up to 4 times while max(|log R/G|, |log B/G|) > 1e-8 (plan 16a T5-R2), a step kept only when
// it lowers that. nullopt when G <= 0.002, R <= 0, B <= 0, a value is not finite or no positive light makes it grey.
std::optional<CctDuv> neutral_target(const Baked& baked, Vec2 as_shot_xy, Vec3 aces);
// The mean of the (2r+1)^2 square about p (px, continuous; floor(p) is its centre pixel), its pixels clamped to the picture. rgb: w*h*3.
Vec3 patch_mean(std::span<const float> rgb, int w, int h, Vec2 p, int radius);
// Plan 17c (P17c-R5): the same of a RAW's codes, bit for bit the float one of code_value of each code.
Vec3 patch_mean(std::span<const uint16_t> codes, int w, int h, Vec2 p, int radius);
// Plan 17d (P17d-R3): the same of any samples (T float, uint16_t or uint8_t; a picture's codes through its transform), bit for bit
// the float one of s[i] of each sample. The span overloads call it.
template <class T>
Vec3 patch_mean(Samples<T> s, int w, int h, Vec2 p, int radius);
inline int pick_radius(int long_side) { return std::max(1, int(std::lround(3.0 * long_side / 1600))); }   // 7x7 at 1600 px

}  // namespace otaru
