#pragma once
// Lens correction (plan 20, M10): Lightroom's Lens Corrections > Profile, from the photo's own profile (the camera values inside the
// file); applied on the host input with the crop (P20-R4). This file holds the setting, the profile model, the map and the resample.
// The profile model (Radial, LensProfile) and the hide zoom are ported from SpektraLab's LensProfile.swift (GPL-3.0,
// app/SpektraLab/Sources/Engine).
#include "engine/code_value.hpp"
#include "engine/colormath.hpp"
#include "engine/geometry.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace otaru {

struct LensProfile;

// plan 20b (P20b-R2): the constants of the Manual tab (H2: the owner's knobs, not measured) and the Defringe hue gap
inline constexpr double kManualDistortionK = 0.1;    // k = -K * amount / 100 (P20b-R9, H2)
inline constexpr double kManualVignetteStops = 1.0;  // the gain at the corner for amount 100 (P20b-R9, H2)
inline constexpr double kDefringeHueGap = 10;        // lo <= hi - gap (Lightroom's, unverified)

// Lightroom Manual's Defringe (plan 20b, P20b-R2); the scene stage's DEFRINGE (P20b-R11)
struct Defringe {
    double purple = 0, purple_lo = 30, purple_hi = 70;   // amount 0..20, hue 0..100
    double green = 0, green_lo = 40, green_hi = 60;
    bool on() const { return purple > 0 || green > 0; }
    // a colour whose amount is 0 has its default hue range (an idle field does not move a key); Defringe{} when !on()
    Defringe effective() const;
    friend bool operator==(const Defringe&, const Defringe&) = default;
};

// plan 20 (P20-R2): the setting; JSON "lens" (lens_json / lens_from in settings_json.hpp), not in a LUT
struct LensCorrection {
    bool profile = true;       // Enable Profile Corrections (owner 2026-11-16: on when the file has values, can be turned off)
    bool ca = true;            // Remove Chromatic Aberration: the profile's lateral CA
    double distortion = 100;   // 0..200 (%)
    double vignetting = 100;   // 0..200 (%)
    // plan 20b (P20b-R2): the Manual tab
    double manual_distortion = 0, manual_vignetting = 0, manual_midpoint = 50;   // -100..100, -100..100, 0..100
    Defringe defringe{};
    bool manual_acts() const { return manual_distortion != 0 || manual_vignetting != 0; }
    // !profile: the profile's own values (ca, distortion, vignetting) back to their defaults, the Manual tab and Defringe kept; the
    // midpoint at 50 while the vignetting amount is 0 and the idle Defringe hues at their defaults (an idle field does not move a key)
    LensCorrection effective() const;
    // final review M2: and an amount the profile has nothing for (no distortion, no CA, no vignetting) back to its default, so it moves no
    // key (the input's, the AE preview's); the profile null: all three amounts (ca, distortion, vignetting) back to their defaults. Plan 20b: defringe = Defringe{}, so a Defringe drag does
    // not move the input's key and the input is not made again
    LensCorrection effective(const LensProfile* p) const;
    friend bool operator==(const LensCorrection&, const LensCorrection&) = default;
};

// std::invalid_argument("lens.<key>: <why>") for a non-finite or out-of-range number (distortion, vignetting 0..200; the Manual keys and
// Defringe's as in the plan 20b range table; a Defringe hue lo above hi - kDefringeHueGap).
void check_lens(const LensCorrection& l);

// engine/lens.hpp (P20-R5): SpektraLab LensProfile.swift (GPL-3.0), ported
struct Radial {   // knots r (increasing, >= 2) and values v; a monotone cubic (Fritsch-Carlson) between, the end tangent beyond
    std::vector<double> r, v;
    // The knots' tangents (tangents()), kept by cache_tangents() so at() allocates nothing; empty: at() works them out on each call.
    // Either way at() gives the same bits. Not part of ==. Whoever changes v (or r) must call cache_tangents() again: a cache of the
    // old values would give the old curve (at() asserts, in a debug build, that a cache has one entry per knot).
    std::vector<double> m = {};
    double at(double x) const;
    std::vector<double> tangents() const;   // of r and v (n >= 2 and v.size() == n; else empty)
    void cache_tangents() { m = tangents(); }
    static Radial sampled(const std::function<double(double)>& f, int count = 65, double end = 1.6);   // tangents cached
    friend bool operator==(const Radial& a, const Radial& b) { return a.r == b.r && a.v == b.v; }
};
enum class LensSource { SonyEmbedded, DngOpcodes, Olympus, Panasonic, Fujifilm };
// Radii are normalised: the distance from the centre over the distance from it to the farthest corner of the upright frame (radius 0),
// or over radius x hypot(W, H) / 2 (plan 20b, P20b-R8).
struct LensProfile {
    LensSource source;
    Vec2 centre{0.5, 0.5};               // the optical centre, a share of the upright frame's width and height
    double radius = 0;                   // 0: the farthest corner from centre (plan 20); else a share of hypot(W, H) / 2 (Olympus's crop)
    std::optional<Radial> distortion;    // green's source radius over the corrected radius
    std::optional<Radial> red, blue;     // red's and blue's source radius over green's
    std::optional<Radial> vignetting;    // the gain
    bool gain_at_source = true;          // the gain's radius: the source's, or the corrected one (a DNG whose FixVignetteRadial follows the warp)
    bool corrects() const;               // any of the four
    friend bool operator==(const LensProfile&, const LensProfile&) = default;
};
// What a photo's profile corrects (plan 20 task 4: PhotoInfo carries it, the Lens Corrections section's info line and greyed rows read it)
struct LensInfo {
    LensSource source;
    bool distortion, ca, vignetting;
    friend bool operator==(const LensInfo&, const LensInfo&) = default;
};
std::optional<LensInfo> lens_info(const LensProfile* p);   // nullopt: no profile
// Whether the profile at these amounts has anything to do: lens_map would be a map (a profile, eff.profile, and one component on and present),
// or (plan 20b, P20b-R10) the Manual tab acts (s.manual_acts(), any photo)
bool lens_acts(const LensProfile* p, const LensCorrection& s);
inline constexpr double kSonyKnotOffset = 0;      // knot i at (i + offset) / (n - 1) of the half-diagonal; Task 3 Step 4 may make it 0.5
inline constexpr bool kSonyCaVerified = false, kSonyVignettingVerified = false;   // Task 3 Step 4 (P20-R5)
// plan 20b (P20b-R4, R6): the tags' CA is read, not applied (findings: the decodes show no lateral CA; applying it adds fringes)
inline constexpr bool kOlympusCaVerified = false, kFujiCaVerified = false;

// engine/lens.hpp (P20-R4, P20-R5): the map from an upright corrected point to its source points and gain.
// c = centre * (W, H); norm = the largest distance from c to a corner; q = c + (p - c) / z; r = |q - c| / norm;
// D_a(r) = 1 + a (D(r) - 1), a = distortion / 100; s_g = c + (q - c) D_a(r), s_r = c + (q - c) D_a(r) C_r(r) (C = 1 when ca is off
// or the profile has none), s_b alike; the gain V(rho)^v (V >= 1e-3), v = vignetting / 100, rho = r D_a(r) (gain_at_source) or r.
// Plan 20b (P20b-R9): every channel's D times 1 + k r_m^2, k = -kManualDistortionK manual_distortion / 100, r_m = r norm / the farthest
// corner's distance; the gain times G = 2^(kManualVignetteStops manual_vignetting / 100 smoothstep(0.9 midpoint / 100, 1, rho_o)), rho_o =
// |p - c| / the farthest corner's distance. An amount of 0 multiplies nothing (plan 20's bits). The zoom is the whole D's. eff.profile off:
// the profile is not used (as no profile).
inline constexpr int kLensTable = 4096;
inline constexpr double kLensTableEnd = 1.6, kLensMaxZoom = 2;
class LensMap {   // a profile at the settings' amounts on one w x h upright frame
public:
    LensMap(const LensProfile& p, const LensCorrection& eff, int w, int h);
    struct Sample { Vec2 g, r, b; double gain; };   // where green, red and blue of upright corrected point p come from, and the gain
    Sample at(Vec2 p) const;                        // tables, linear between entries
    double zoom() const { return z_; }              // the hide zoom z (>= 1, <= kLensMaxZoom)
private:
    Vec2 c_;
    double norm_ = 1, z_ = 1;
    bool gain_at_source_ = true;
    bool identity_points_ = false;   // z = 1 and every table entry of D_a, D_a C_r, D_a C_b is exactly 1: at() reads p itself
    // kLensTable entries over [0, kLensTableEnd]: D_a, D_a C_r and D_a C_b at r (times the Manual factor); the gain at rho
    std::vector<double> green_, red_, blue_, gain_;
    // plan 20b (P20b-R9): the Manual gain, kLensTable entries over rho in [0, 1], empty at Manual Vignetting 0; r times manual_step_ is
    // its entry (rho = r z norm / the corner's distance)
    std::vector<double> manual_gain_;
    double manual_step_ = 0;
};
// nullopt: nothing to do (lens_acts false): the caller keeps today's path (P20-R12). Plan 20b (P20b-R10): p null (no profile) or the
// profile switched off with the Manual tab acting: the map of the Manual tab alone about the frame's centre (an empty LensProfile)
std::optional<LensMap> lens_map(const std::shared_ptr<const LensProfile>& p, const LensCorrection& s, int w, int h);
// the CPU reference (tests only): LensMap::at without tables, Radial::at directly, the same zoom
LensMap::Sample lens_point_exact(const LensProfile& p, const LensCorrection& eff, int w, int h, Vec2 point);
// lens + transform + geometry in one resample (plan 20; plan 21 P21-R3, R5 adds the transform, the names stay): output pixel i of
// geometry_size(w, h, g) (row-major) for i in [first, first + count), RGB floats into out; p = upright_point(w, h, g, t, u, v), map->at(p)
// (map null: no lens, green, red and blue at p, gain 1), each channel bilinear at its own point (indices clamped), times the gain.
// t.acts(): a NaN p or p outside [0, w] x [0, h] gives 0 in every channel (no light, P21-R3); else the rule of before (edges clamped).
// std::invalid_argument when !map && !t.acts(): that is apply_geometry's path. Rows of the strip split over `threads` (0:
// hardware_concurrency); a pixel's value never depends on the split. No default for map or t: a caller that forgets the transform does not build.
template <class T>
void lens_geometry_fill(Samples<T> px, int w, int h, const LensMap* map, const Geometry& g, const Transform& t, size_t first,
                        size_t count, float* out, int threads = 0);
template <class T>
std::vector<float> apply_lens_geometry(Samples<T> px, int w, int h, const LensMap* map, const Geometry& g, const Transform& t,
                                       int threads = 0);
// a lens Drag frame (plan 20 task 5b, P20-R9): apply_lens_geometry's resample on the frame w x h (the map and g made for that size) read from
// px, the same picture at sw x sh: each channel's point times (sw / w, sh / h), bilinear there (indices clamped to sw x sh), times the gain.
// sw = w and sh = h give apply_lens_geometry's values (the factors are exactly 1). The empty rule judges p on the w x h frame.
std::vector<float> apply_lens_geometry_from(Samples<float> px, int sw, int sh, int w, int h, const LensMap* map, const Geometry& g,
                                            const Transform& t, int threads = 0);

}  // namespace otaru
