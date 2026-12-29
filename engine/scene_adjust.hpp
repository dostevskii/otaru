#pragma once
// The pre-film scene adjustments (plan 18, P18-R2): Lightroom's Calibration, Dehaze and Noise Reduction on the linear scene
// before the film, each where Lightroom applies it (P18-R3): Noise Reduction on the input before the white balance,
// Calibration after it and before the exposure, Dehaze after Calibration (scale-equivariant, so at gain 1 it equals
// Lightroom's after-exposure place). The pipeline's scene stage applies them (engine/pipeline.hpp). scene_numbers() is
// the only place the fields' keys, ranges and defaults live: the JSON, the checks, the panel and the tests use it.
// Sharpen (plan 19, P19-R2, P19-R3) lives here too: Lightroom's Detail sharpening, on the scene stage after the noise reduction.
#include "engine/colormath.hpp"

#include <span>
#include <string_view>
#include <vector>

namespace otaru {

struct Baked;
struct Defringe;   // engine/lens.hpp

struct SceneAdjust {
    double shadows_tint = 0;                                    // -100..100, + magenta
    double red_hue = 0, red_saturation = 0, green_hue = 0, green_saturation = 0, blue_hue = 0, blue_saturation = 0;   // -100..100
    double dehaze = 0;                                          // -100..100, - adds haze
    double nr_luminance = 0, nr_luminance_detail = 50, nr_luminance_contrast = 0;   // 0..100
    double nr_color = 0, nr_color_detail = 50, nr_color_smoothness = 50;            // 0..100
    bool calibration_identity() const;                          // the seven calibration fields 0
    bool nr_on() const { return nr_luminance > 0 || nr_color > 0; }
    // noise reduction or Dehaze: the passes with a cache of their own (K0, KT; P18-R7)
    bool spatial_on() const { return nr_on() || dehaze != 0; }
    SceneAdjust effective() const;                              // a field its amount's 0 makes idle back to its default
    bool identity() const { return effective() == SceneAdjust{}; }
    friend bool operator==(const SceneAdjust&, const SceneAdjust&) = default;
};

struct SceneNumber {
    std::string_view key;
    double min, max, def;
};
std::span<const SceneNumber> scene_numbers();                   // the 14 fields, JSON order = the struct's order
double* scene_number(SceneAdjust& a, std::string_view key);     // nullptr for an unknown key
const double* scene_number(const SceneAdjust& a, std::string_view key);

// The JSON, scene_adjust_json and scene_adjust_from, is declared in settings_json.hpp: the only header that includes nlohmann.
// std::invalid_argument("scene.<key>: <why>") for a non-finite or out-of-range number.
void check_scene_adjust(const SceneAdjust& a);

// plan 19 (P19-R2): Lightroom's Detail sharpening; on the scene stage after the noise reduction (P19-R3)
struct Sharpen {
    double amount = 0;     // 0..150
    double radius = 1.0;   // 0.5..3.0, px of the original
    double detail = 25;    // 0..100
    double masking = 0;    // 0..100
    bool on() const { return amount > 0; }
    Sharpen effective() const;   // amount 0: Sharpen{} (the other three are idle)
    friend bool operator==(const Sharpen&, const Sharpen&) = default;
};
std::span<const SceneNumber> sharpen_numbers();               // the 4 fields, JSON order = the struct's order
double* sharpen_number(Sharpen& s, std::string_view key);     // nullptr for an unknown key
const double* sharpen_number(const Sharpen& s, std::string_view key);
// The JSON, sharpen_json and sharpen_from, is declared in settings_json.hpp. std::invalid_argument("sharpen.<key>: <why>") for a
// non-finite or out-of-range number.
void check_sharpen(const Sharpen& s);

// The sharpening's math (P19-R4; OTARU's own, Lightroom's is not published): an unsharp mask of the square-root luma on the scene
// stage's input x (after the noise reduction, before W, gain 1). s_c = sgn(x_c) sqrt|x_c|, Y = mean(s), B = G_sigma(Y), h = Y - B;
// Detail limits the overshoot, h' = tau tanh(h / tau); Masking keeps flat areas, m = smoothstep(theta / 2, theta, |grad B| / k)
// (central differences, the border pixel read again; 1 with Masking 0); Y' = Y + amount m h'; x'_c = x_c (max(Y', 0) / Y)^2 when
// Y > kSharpYMin, else x_c (one factor for the three channels: the chromaticity stays, no sign flips; Y' == Y keeps the bits).
// Hand check H1 may change the constants.
// The factor Y' / Y is capped at kSharpGainMax (final review M2: a pixel just above kSharpYMin next to negative-luma
// neighbours would otherwise get an unbounded gain; with non-negative input it is at most 2.5, so the cap changes nothing).
inline constexpr double kSharpTau = 0.02, kSharpMaskEdge = 0.05, kSharpYMin = 1e-4, kSharpGainMax = 3;
// sigma = radius / k (0: off), amount = amount / 100, tau = kSharpTau 2^((detail - 25) / 12.5), theta = kSharpMaskEdge masking / 100
// (0: no mask), inv_k = 1 / k
struct SharpParams { double sigma, amount, tau, theta, inv_k; };
SharpParams sharpen_params(const Sharpen& s, double k);   // k: the pipeline input's downscale factor; all 0 when !s.on()
// The CPU reference (double) of SHARP_LUMA + blur + CALIBRATE's sharpening, in place on H*W*3 ACES at gain 1 before W: the
// square-root luma, its Gaussian (fir_kernel, blur_fir.comp's reflected edges), the tanh limit, the edge mask, x . (Y'/Y)^2.
// Nothing happens when !s.on(). std::invalid_argument when aces.size() != width * height * 3.
void apply_sharpen_cpu(std::span<float> aces, int width, int height, const Sharpen& s, double k);

// Calibration (P18-R4). The primaries a hue or saturation moves are ACES AP1's (ACEScg), about the ACES white.
inline constexpr Vec2 kAp1Red{0.713, 0.293}, kAp1Green{0.165, 0.830}, kAp1Blue{0.128, 0.044};
// a hue of +-100 turns its primary by +-kCalHueDeg about the white (+: counter-clockwise, R -> G -> B -> R); a saturation of
// +-100 scales its distance from the white by 1 +- kCalSaturation; Shadows Tint's weight is kTintKnee / (kTintKnee + Y) (half
// two stops below mid grey 0.184, at gain 1)
inline constexpr double kCalHueDeg = 30, kCalSaturation = 0.5, kTintKnee = 0.046;
// C, AP0 -> AP0: inverse(A0) . P' . inverse(P) . A0 (A0 = b.aces.rgb_to_xyz, P = AP1 -> XYZ, P' = the moved primaries -> XYZ,
// one white, so a grey stays grey); the identity literal when the six hue/sat are 0.
Mat3 calibration_matrix(const SceneAdjust& a, const Baked& b);
// m . aces, then the Shadows Tint, in double: scene_adjust.comp CALIBRATE's CPU reference (also Dehaze's haze light, task 4).
// m = calibration_matrix(a, b) . W in the scene stage (P18-R3: after the white balance, before the gain).
Vec3 apply_calibration(const SceneAdjust& a, const Mat3& m, const Baked& b, Vec3 aces);

// Noise Reduction (P18-R5): guided filters (He, Sun, Tang 2010) with a Gaussian window in the square-root domain
// s = sgn(x) sqrt|x|, on the input before W (P18-R3). Colour first: d_c = s_c - Y (Y = the mean of s), d_r and d_g guided by Y,
// d_b = -d_r - d_g (Y stays). Then the luminance: Y guided by itself, with Contrast giving back luma_contrast . G_{2 sigma}(Y - Y^).
// sigma = (kNr*Sigma0 + kNr*Sigma1 . amount / 100) / k (colour: times 2^((Smoothness - 50) / 50)), eps = (kNr*Eps . amount / 100)^2 .
// 4^((50 - Detail) / 50). Hand check H3 may change the constants.
// kNrLumaEps 0.03: L 60 halves luminance noise std (measured 0.43 predicted; 0.02 gave 0.62) - ruling T3-R1, tuned by hand check
inline constexpr double kNrLumaSigma0 = 0.5, kNrLumaSigma1 = 1.5, kNrLumaEps = 0.03;
inline constexpr double kNrColorSigma0 = 1, kNrColorSigma1 = 4, kNrColorEps = 0.03;
struct NrParams { double luma_sigma, luma_eps, luma_contrast, color_sigma, color_eps; };   // px of this input (/ k); 0 sigma: off
// k: the pipeline input's downscale factor (sigma is in the original's px). Fields of an amount of 0 are all 0.
NrParams nr_params(const SceneAdjust& a, double k);

// Dehaze (P18-R6): the dark channel prior (He, Sun, Tang 2009) on the scene stage's X (after W and Calibration, gain 1). The haze
// light A comes from the input's kHazeSmall-px area average after the same W and Calibration: the mean of max(v, 0) over the top
// kHazeTop of its pixels by dark channel (3x3 window), each channel at least kHazeLightMin. Per pixel: D = the (2r+1)^2 window's
// min_c max(x_c, 0) / A_c, t~ = 1 - kHazeOmega D, t = clamp(GF(t~; g, sigma r, kHazeEps), 0, 1) with the guide
// g = max(y.x, 0) / max(y.A, kHazeLightMin), T = max(t, kHazeT0); x'_c = max(A_c + (x_c - A_c) T^(-dehaze / 100), 0).
// r = dehaze_radius: kHazeRadius of the long side, so a preview and the original get the same picture. x -> g x gives A -> g A
// and x' -> g x' (scale-equivariant): at gain 1 it equals Lightroom's after-exposure place. Hand check H2 may change the constants.
inline constexpr int kHazeSmall = 64;
inline constexpr double kHazeTop = 0.01, kHazeOmega = 0.95, kHazeT0 = 0.1, kHazeEps = 1e-3, kHazeRadius = 0.01;
inline constexpr double kHazeLightMin = 1e-4;   // A's floor (gain-1 value); also y.A's in the guide (an all-blue A)
int dehaze_radius(int width, int height);                                // max(1, lround(kHazeRadius * max(w, h)))
// A from W-and-calibrated ACES at gain 1 (width * height * 3 floats; P18-R6); std::invalid_argument for a bad size
Vec3 haze_light(std::span<const float> small, int width, int height);

// Defringe (plan 20b, P20b-R11; the setting is LensCorrection::defringe, engine/lens.hpp): on the scene stage's input x after the
// noise reduction, before the sharpening (before W, gain 1). Per pixel: e = smoothstep(kDefringeEdgeLo, kDefringeEdgeHi,
// log2(max Y / min Y)) over the (2R+1)^2 window (edges clamped; Y = max(luma . x, 1e-6)); the pixel's Oklab hue h (to_lms, then
// spow 1/3 and kOklabM2's a, b rows); a band [from + lo / 100 span, from + hi / 100 span] weighs 1 inside, falling linearly to 0
// over kDefringeHueSoft outside; k = clamp(e (purple / 20 w_purple + green / 20 w_green), 0, 1); k > 0: x' = Y + (1 - k)(x - Y)
// with Y = luma . x (luminance kept, chroma pulled), k == 0: x unchanged (its bits). OTARU's own (darktable's defringe.c pulls to
// the window's mean; ponytail: pulling to Y is shorter and leaves greys alone, switch to the window mean if fringes stay after H3).
// tuning knobs, H2
inline constexpr double kDefringeRadius = 2;       // source pixels; scaled to the input as the sharpening's radius
inline constexpr double kDefringeEdgeLo = 1, kDefringeEdgeHi = 3;   // stops of the window's luminance range
inline constexpr double kPurpleHueFrom = 220, kGreenHueFrom = 60, kDefringeHueSpan = 180, kDefringeHueSoft = 10;   // Oklab degrees
inline constexpr double kDefringeYMin = 1e-6;      // the window's luminance floor
int defringe_radius(double k);                     // R = max(1, lround(kDefringeRadius / k)); k: the input's downscale factor
// to_lms of the scene stage's ACES2065-1: kOklabM1 . von_kries(cat02, ACES white -> D65) . aces.rgb_to_xyz
Mat3 defringe_to_lms(const Baked& b);
// rgb: the stage's linear RGB, w*h*3, changed in place. to_lms: the stage's RGB -> Oklab's LMS (M1 . CAT . RGB_to_XYZ); luma: Y's weights
// The CPU reference (double) of scene_adjust.comp DEFRINGE. Nothing happens when !d.on(). std::invalid_argument for a bad size.
void apply_defringe_cpu(std::vector<float>& rgb, int w, int h, const Defringe& d, int radius, const Mat3& to_lms, Vec3 luma);

// Moire (plan 25b, P25b-R4, R5; the setting is Mask::moire, engine/mask.hpp): a chroma low-pass on the scene stage's input x (before W,
// gain 1), weighted by a mask. sigma = kMoireSigma moire / 100 / k (px of this input; k its downscale factor), so a preview and the
// original get the same picture.
inline constexpr double kMoireSigma = 32;      // px of the original at moire 100 (R5); hand check H3 may change it
inline constexpr double kMoireSigmaMin = 0.5;  // px of this input: below it the mask's pass is skipped
double moire_sigma(double moire, double k);    // kMoireSigma * moire / 100 / k; 0 when moire <= 0
// R4 on rgb (w*h*3, the input domain), in place: c = x - (luma.x)(1,1,1), g = Blur's Gaussian of c at sigma (its edges and FIR/IIR
// choice), x += w (g - c) with w = weight[i] (w*h, already amount/100 * m); a pixel with w == 0 keeps its bits; nothing happens when
// sigma < kMoireSigmaMin. std::invalid_argument for a bad size.
void apply_moire_cpu(std::vector<float>& rgb, int w, int h, std::span<const float> weight, double sigma, Vec3 luma);

}  // namespace otaru
