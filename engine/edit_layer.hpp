#pragma once
// The post-print edit layer (plan 12, P12-R2): Basic, the HSL mixer, the grading wheels, Texture, Clarity and the Point
// Color points. The data and its JSON only; the passes that apply it come with later tasks. One table, edit_numbers(),
// is the only place the number fields' names, ranges and defaults live: the JSON, the checks and the panel use it.
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/colormath.hpp"

namespace otaru {

enum class TransferFunction;   // precompute/scanning.hpp: sRGB, AdobeRGB, ProPhotoRGB

struct HslBand {
    double hue = 0, saturation = 0, luminance = 0;   // -100..100
    friend bool operator==(const HslBand&, const HslBand&) = default;
};

struct GradeWheel {
    double hue = 0, saturation = 0, luminance = 0;   // 0..360 degrees, 0..1, -1..1
    friend bool operator==(const GradeWheel&, const GradeWheel&) = default;
};

struct PointColor {
    Vec3 rgb{};   // the picked colour, output encoding, each 0..1
    double hue = 0, saturation = 0, luminance = 0;   // -100..100
    double hue_range = 50, saturation_range = 50, luminance_range = 50;   // 0..100
    friend bool operator==(const PointColor&, const PointColor&) = default;
};

inline constexpr size_t kMaxPoints = 8;
inline constexpr std::string_view kHslNames[8] = {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"};

struct EditLayer {
    double contrast = 0, brightness = 0, whites = 0, blacks = 0;   // -50..50
    double highlights = 0, shadows = 0, saturation = 0, vibrance = 0, texture = 0, clarity = 0;   // -100..100
    std::array<HslBand, 8> hsl{};   // kHslNames order
    GradeWheel grade_global, grade_shadows, grade_midtones, grade_highlights;
    double blending = 50, balance = 0;   // 0..100, -100..100
    std::vector<PointColor> points;      // at most kMaxPoints

    bool basic_identity() const;      // contrast, brightness, highlights, shadows, whites, blacks, saturation, vibrance
    bool hsl_identity() const;
    bool grading_identity() const;    // the four wheels' saturation and luminance (hue alone changes nothing)
    bool points_identity() const;     // no points
    bool pointwise_identity() const;  // the four above
    bool detail_identity() const;     // texture, clarity
    bool identity() const;            // all of them; blending and balance alone change nothing
    friend bool operator==(const EditLayer&, const EditLayer&) = default;
};

struct EditNumber {
    std::string_view key;   // the JSON key
    double min, max, def;
};
std::span<const EditNumber> edit_numbers();   // every number field, in JSON order
double* edit_number(EditLayer& e, std::string_view key);              // nullptr for an unknown key
const double* edit_number(const EditLayer& e, std::string_view key);

// The JSON, edit_layer_json and edit_layer_from, is declared in settings_json.hpp: the only header that includes nlohmann.
// std::invalid_argument("<field>.<key>: <why>") for a non-finite or out-of-range number, a point's rgb outside [0, 1],
// or more than kMaxPoints points.
void check_edit_layer(const EditLayer& e, std::string_view field);

// The encoded value of linear 0.18 in the output space: the tone position's and the contrast's grey (P12-R4).
// sRGB and Display P3 0.4614, Adobe RGB 0.4585, ProPhoto 0.3857.
double edit_mid_grey(TransferFunction oetf);

// The colour balance's zone weights {shadows, midtones, highlights} at the tone position ls in [0, 1] (P12-R5):
// wS = (1 - ls)^e, wH = ls^e, wM = max(1 - wS - wH, 0), e = 2^((150 - blending) / 100) (blending 50: e = 2, SpektraLab).
std::array<double, 3> grade_weights(double ls, double blending);
// The grey the colour balance measures the tone position from: mid grey at balance 0, lower at balance > 0 (the highlight
// zone widens), higher at balance < 0 (P12-R5).
double balance_pivot(double mid, double balance);

// The pointwise pass (P12-R3 1, P12-R4) on one pixel of encoded values, in double: the CPU reference of
// edit_layer.comp. Contrast, brightness, highlights, shadows, black and white point, saturation, vibrance, HSL, the
// Point Color points in order (after HSL), the colour balance, then the result clamped to [0, 1]. A zero adjustment is
// skipped.
Vec3 apply_edit_pointwise(Vec3 encoded, const EditLayer& e, double mid_grey);

// Point Color (P12-R7): the weight 0..1 of one point on a pixel of encoded values, the product of three axes' weights
// 1 - smoothstep(a, 2a, d): hue (d = the angle between the two hues, degrees, a = hue_range / 50 * 15), saturation (d =
// the chroma difference as a share of the picked chroma, a = saturation_range / 50 * 0.15) and luminance (d = the luma
// difference, a = luminance_range / 50 * 0.15). The picked colour weighs 1, a range of 0 only it; a grey pixel or a grey
// pick (chroma < 1e-6) weighs 0, so a pixel outside 2a on any axis is left as it was.
double point_weight(const PointColor& p, Vec3 encoded);
// Whether a rendered pixel is coloured enough to pick (chroma >= 0.02, the chroma of l2Hsl): the eyedropper adds no point
// for a grey.
bool is_pickable(Vec3 rgb);

// Texture and Clarity (P12-R6), on the encoded values' Rec.709 luma Y: B = the picture blurred by a Gaussian of sigma,
// d = Y - Y_B, each channel c -> c * (Y + a * d * w) / Y (Y > 1e-4, else unchanged), then clamped to [0, 1]. Texture: sigma
// = texture_sigma, a = texture / 100, w = 1; then Clarity: sigma = clarity_sigma, a = clarity / 100 * 0.8, w = 4 Y (1 - Y).
// Both sigmas are a share of the long side (0.15 %, 1.2 %; at least 1 px), so every size of the picture gets the same look.
double texture_sigma(int width, int height);
double clarity_sigma(int width, int height);
// The CPU reference of edit_detail.comp, in double, in place on H*W*3 encoded values: NaN read as 0 and every value
// clamped to [0, 1] first (what the pointwise pass's end leaves), then Texture, then Clarity, each skipped at 0. The
// Gaussian is fir_kernel(sigma) with blur_fir.comp's reflected edges (the GPU's FIR, sigma < 3; from 3 the GPU uses the
// Young-van Vliet IIR, which this does not model). Nothing happens when both are 0 or the long side is < 8 px.
// std::invalid_argument when rgb.size() != width * height * 3.
void apply_edit_detail_cpu(std::span<float> rgb, int width, int height, const EditLayer& e);

// edit_layer.comp's uniform block: all float (std430), so the same bytes are the shader's buffer. points: per point
// {r, g, b, hue (radians, as hsl_hue), saturation / 100, luminance / 100, hue half-width (degrees), saturation half-width,
// luminance half-width, the picked colour's hue (degrees), chroma and luma}; point_count of them. hsl_hue is in radians, hsl_sat and hsl_lum value / 100;
// wheel is per wheel (global, shadows, midtones, highlights) the rgb offset and 0.25 * luminance; blend_exp is e of
// grade_weights, balance_pivot the grey of balance_pivot().
struct EditUniforms {
    float contrast, brightness, highlights, shadows;   // value / 100 (the Swift model's units)
    float black_point, white_point;                    // -blacks / 100, whites / 100
    float saturation;                                  // 1 + value / 100
    float vibrance;                                    // value / 100
    float mid_grey;
    float hsl_active, grade_active, point_count;
    float hsl_hue[8], hsl_sat[8], hsl_lum[8];
    float wheel[16];                                   // global, shadows, midtones, highlights: r, g, b offset, luminance
    float blend_exp, balance_pivot, pad0, pad1;
    float points[96];                                  // 8 x 12, see above
};
static_assert(sizeof(EditUniforms) == 152 * sizeof(float));
EditUniforms make_edit_uniforms(const EditLayer& e, double mid_grey);

}  // namespace otaru
