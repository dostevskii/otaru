#pragma once
// .cube LUT baking (plan 15 task 2, P15-R2, P15-R3, P15-R12): a grid of encoded input code values, decoded with the input
// space's transfer function and taken to ACES2065-1, rendered through the Pipeline with the per-photo trims neutralised
// (spektrafilm's lut_mode, runtime/params_builder.py:103-138@28bf883), written as an Adobe .cube 1.0 text. No Qt.
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace otaru {

// The six LUT spaces (P15-R12). The first four are the export spaces; Rec709G24 is BT.709 primaries, D65, a pure 2.4
// power (the oracle's "Rec.709" = BT.1886 with L_B = 0); DwgIntermediate is DaVinci Wide Gamut / DaVinci Intermediate,
// an input only.
enum class LutSpace { Srgb, DisplayP3, AdobeRgb, ProPhoto, Rec709G24, DwgIntermediate };
// app.json names: srgb, display_p3, adobe_rgb, prophoto, rec709_g24, dwg_intermediate.
std::string_view lut_space_name(LutSpace s);
LutSpace lut_space_from(std::string_view name);   // std::invalid_argument for another name
// The space's primaries and white: the baked export space for the first four, the normalised primary matrix of the
// primaries for Rec709G24 and DwgIntermediate. std::invalid_argument for a value outside the enum.
ColourSpace lut_colour_space(LutSpace s, const Baked& baked);
// Code value -> linear (the inverse transfer function) and back, sign-symmetric where the curve has no linear segment:
// sRGB and Display P3 the sRGB piecewise curve, Adobe RGB the 563/256 power, ProPhoto the ROMM curve with its linear toe
// below 1/32, Rec709G24 the 2.4 power, DwgIntermediate the DaVinci Intermediate log (linear below LOG_CUT).
double lut_decode(LutSpace s, double code);
double lut_encode(LutSpace s, double linear);
// The RenderSettings::output_space the Pipeline renders for an output space: the export space's colour name, "sRGB" for
// Rec709G24 (same primaries and white; bake_lut re-encodes it on the CPU). std::invalid_argument for DwgIntermediate.
std::string lut_render_space(LutSpace output);

struct LutSpec {
    LutSpace input_space = LutSpace::Srgb, output_space = LutSpace::Srgb;
    int size = 33;              // 17 | 33 | 65 in the app; anything in [2, 129] is accepted (the CPU tests use 2..9)
    double exposure_ev = 0.0;   // the only exposure of a LUT: a linear 2^ev before the film (P15-R2)
    friend bool operator==(const LutSpec&, const LutSpec&) = default;
};
// std::invalid_argument naming the field: size outside [2, 129], a space outside the enum, an output DwgIntermediate,
// a non-finite exposure_ev or |exposure_ev| > 20.
void check_lut_spec(const LutSpec& spec);

struct Lut {
    int size = 0;
    std::string title;
    std::vector<float> rgb;   // size^3 triplets, R fastest (Adobe)
};

// The settings side of P15-R2: s with spatial and stochastic effects, auto exposure (ae_ev 0), film exposure, print
// exposure (1), the Y and M filter shifts, the highlight boost, the custom white balance, both curves, the edit layer, the
// marks, the geometry and the masks (plan 24) neutral; exposure_ev = spec.exposure_ev and output_space = lut_render_space(spec.output_space). Everything
// else (film, print, scan_film, paper_grade, development times, camera_filter, the DIR couplers) flows through.
// Idempotent. Throws as check_lut_spec.
RenderSettings lut_settings(const RenderSettings& s, const LutSpec& spec);
// The digest side of P15-R2: print_exposure_compensation = false, preflash_exposure = 0.
void lut_digest(Digested& d);
// Linear input RGB -> ACES2065-1 such that the Pipeline's own first matrix sees the input as spektrafilm sees it.
// film: inverse(aces_to_prophoto) . inverse(ProPhoto RGB -> XYZ) . CAT16(input white -> ProPhoto white) . input RGB -> XYZ,
// so expose's m_first (CAT16 to the film's reference light) completes spektrafilm's CAT16 input adaptation exactly
// (Task 2 Step 5: CAT02 here, P15-R3's first rule, gave the oracle dE2000 mean 0.28..1.18). Film None: the inverse of
// neutral.comp's chain, ACES RGB <- XYZ . CAT02(input white -> ACES white) . input RGB -> XYZ (bypass_matrix's CAT02).
// std::invalid_argument for a space outside the enum.
Mat3 lut_input_matrix(LutSpace input, const Baked& baked, bool film);
// size^3 ACES2065-1 triplets of the encoded grid (code i / (size - 1) on each axis, R fastest): lut_decode, then
// lut_input_matrix. The exposure is not in it (the Pipeline's gain). Throws as check_lut_spec.
std::vector<float> lut_grid_aces(const LutSpec& spec, const Baked& baked, bool film);
// The last step of bake_lut on the rendered values: Rec709G24 re-encoded from the sRGB render on the CPU, every
// non-finite value (NaN, +-Inf) -> 0; finite values outside [0, 1] are kept. `output`: the spec's output space.
void lut_finish(std::vector<float>& rgb, LutSpace output);
// configure(lut_digest(digest(lut_settings(s, spec)))), set_output_gamut(gamut), render the grid as a size x size^2
// image, lut_finish (Rec709G24 re-encoded, non-finite -> 0); values outside [0, 1] are kept. title: the
// TITLE of the cube. Leaves the pipeline configured with the LUT settings and the gamut set. Throws as check_lut_spec
// and as Pipeline::configure / render.
Lut bake_lut(Pipeline& pipe, const RenderSettings& s, const LutSpec& spec, const Baked& baked, OutputGamut gamut,
             std::string_view title);
// The '#' comment lines of P15-R3 (without the '#'): the app version, film, print and paper grade, the two spaces, the
// exposure, the output gamut and what is not baked. s: the photo's settings (before lut_settings).
std::string lut_comment(const RenderSettings& s, const LutSpec& spec, OutputGamut gamut, std::string_view app_version);
// The .cube text (P15-R3): each line of comment_lines as "# <line>", TITLE "<title>", DOMAIN_MIN 0 0 0, DOMAIN_MAX 1 1 1,
// LUT_3D_SIZE N, then one "r g b" line per entry ("{:.10g}"), every line ending in "\n". The same Lut and comment give
// the same bytes. std::invalid_argument when rgb.size() != 3 size^3.
std::string cube_text(const Lut& lut, std::string_view comment_lines);

}  // namespace otaru
