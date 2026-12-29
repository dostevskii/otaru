#pragma once
// Transform (plan 21, M10b): Lightroom's Transform panel (Upright and the manual sliders), on the host input in the one resample with the lens and
// the crop (P21-R3); defined on the turned frame (the screen's axes), so Vertical is always the screen's vertical. This file holds the setting
// (plan 21 task 1), the homography and its map, the rotate and flip conjugates, Constrain Crop and the Guided solve (plan 21 task 2).
#include <optional>
#include <vector>

#include "engine/colormath.hpp"

namespace otaru {

struct Geometry;          // engine/geometry.hpp (it includes this file)
struct LensProfile;       // engine/lens.hpp
struct LensCorrection;

// plan 21b (P21b-R2): the panel's chip order (Lightroom's); JSON "off" "auto" "guided" "level" "vertical" "full"
enum class Upright { Off, Auto, Guided, Level, Vertical, Full };
// Auto, Level, Vertical, Full: U from the lines found in the photo (P21b-R5)
bool found_mode(Upright u);

struct GuideLine {   // a Guided guide: its ends as shares of the turned frame's W', H' BEFORE the transform (on the picture)
    Vec2 a, b;
    friend bool operator==(const GuideLine&, const GuideLine&) = default;
};
inline constexpr int kMaxGuides = 4;

// a found mode's U = diag(s, s, 1) . Rot(theta) . K(k) . P(ph, pv), s = 1 / sqrt(1 - k^2): plan 21's Guided form (P21b-R2)
struct UprightSolve {
    double theta = 0, k = 0, ph = 0, pv = 0;   // theta in degrees (+ clockwise); normalised turned-frame coordinates
    friend bool operator==(const UprightSolve&, const UprightSolve&) = default;
};
// finite, |theta| <= 45, 1 - k^2 > 0.1, |ph| <= 10, |pv| <= 10
bool solve_in_range(const UprightSolve& u);

// plan 21 (P21-R2): the setting; JSON "transform" (transform_json / transform_from in settings_json.hpp), not in a LUT
struct Transform {
    Upright upright = Upright::Off;
    std::vector<GuideLine> guides;          // Guided's, at most kMaxGuides; kept while another mode is on (not used)
    UprightSolve solved;                    // the found mode's; kept while another mode is on (not used; the app clears it on Off and Guided, P21b-R7). JSON "solved": [theta, k, ph, pv]; a missing key reads {}
    double vertical = 0, horizontal = 0;    // -100..100
    double rotate = 0;                      // -10..10 degrees, + clockwise
    double aspect = 0;                      // -100..100
    double scale = 100;                     // 50..150 (%)
    double x_offset = 0, y_offset = 0;      // -100..100
    bool constrain = false;                 // Constrain Crop: the crop is fitted when a value commits (P21-R7); not in the picture
    // constrain false (it is not in the picture, P21-R7); guides cleared unless Guided, solved cleared unless a found mode (an idle field does not move a key)
    Transform effective() const;
    // the picture may change (plan 21 task 2): a slider off its default, or Guided with at least two guides that can be usable on some frame
    // (a side of 2 % of the frame or more, not the same line). !acts() makes transform_matrix the identity on every frame. Guided's U
    // depends on the frame's aspect, which a setting does not hold, so a Guided whose guides do not solve on THIS frame acts with the
    // identity matrix: its map is the identity and UprightPoints reads the points of before (see TransformMap::identity). A found mode acts
    // when solved != {} (P21b-R2).
    bool acts() const;
    friend bool operator==(const Transform&, const Transform&) = default;
};

// std::invalid_argument("transform.<key>: <why>") for a non-finite or out-of-range number, or more than kMaxGuides guides or an end outside [0, 1].
void check_transform(const Transform& t);

// plan 21 task 2 (P21-R4): normalised turned-frame coordinates x^ = (x - W'/2) / n, y^ = (y - H'/2) / n, n = max(W', H') / 2; the forward
// T = Tr . S . A . Rot . P . U (before the transform -> after): P's last row (-kTfPerspective horizontal / 100, -kTfPerspective vertical / 100, 1),
// Rot(rotate degrees, + clockwise), A = diag(2^(kTfAspectStops aspect / 100), its inverse), S = scale / 100, Tr = kTfOffset (x_offset, y_offset) / 100,
// U Guided's (P21-R8), a found mode's from its solved values (P21b-R6; {}: the identity), Off: the identity.
inline constexpr double kTfPerspective = 0.4, kTfAspectStops = 0.5, kTfOffset = 1.0;
inline constexpr double kTfMinW = 1e-6;   // a homogeneous w at or below it is "behind": outside the picture
// forward, turned-frame px (continuous); the identity when !t.acts() or T is the identity
Mat3 transform_matrix(const Transform& t, int tw, int th);
// T^-1 on one tw x th turned frame, made once. It is made from the inverses of T's factors (no general inverse) about the frame's centre, so a
// 90 degree turn or a mirror of the frame with the conjugate transform (rotate_right and the rest) gives the same points exactly.
class TransformMap {
public:
    TransformMap(const Transform& t, int tw, int th);
    // the turned-frame point before the transform that output point q shows; {NaN, NaN}: behind (w <= kTfMinW). The identity: q itself.
    Vec2 source(Vec2 q) const;
    // the same about the frame's centre: d = q - (tw, th) / 2 in, source(q) - (tw, th) / 2 out (UprightPoints' form)
    Vec2 centred(Vec2 d) const;
    bool identity() const { return identity_; }
    const Mat3& matrix() const { return m_; }   // centred()'s homogeneous map (plan 24: mask_frame); identity(): the identity
private:
    Mat3 m_;   // T^-1 on centred px: diag(n, n, 1) . T_norm^-1 . diag(1 / n, 1 / n, 1)
    double cx_, cy_;
    bool identity_;
};
// tests: long double, from the parameters, no inverse matrix (the forward T in long double, then the 2 x 2 system back); {NaN, NaN}: behind
Vec2 transform_point_exact(const Transform& t, int tw, int th, Vec2 q);
// every resample's branch (P21-R5): lens_acts(p, lens) || t.acts()
bool warp_acts(const LensProfile* p, const LensCorrection& lens, const Transform& t);
// P21-R6: the transform the picture keeps after the same step on the geometry (rotate_right(g) with rotate_right(t) renders the old render
// turned); the guides' ends move as Geometry's cx, cy do; solved (P21b-R6): rotate_right (theta, k, ph, pv) -> (theta, -k, -pv, ph),
// flip_horizontal -> (-theta, -k, -ph, pv), bit for bit like the sliders. rotate_left = rotate_right three times, flip_vertical =
// flip_horizontal then two rotate_right.
Transform rotate_left(const Transform&);
Transform rotate_right(const Transform&);
Transform flip_horizontal(const Transform&);
Transform flip_vertical(const Transform&);
// P21-R7: g's box (its angle kept) scaled about its centre by the largest k in [kMinConstrain, 1] that keeps it inside the transformed picture
// (257 points per edge through T^-1, w > kTfMinW, inside the turned frame; bisection, 40 steps); the centre first moved to T(the frame's
// centre) when it lies outside; then fit_inside and clamped_geometry. !t.acts(): fit_inside(g) only. w, h: the upright photo's size.
// ponytail: the centre stays (not darktable's CROP_LARGEST); move it too if the area falls short.
inline constexpr double kMinConstrain = 0.05;
Geometry constrain_crop(const Geometry& g, const Transform& t, int w, int h);
// P21-R8: U from the guides (shares of the tw x th turned frame, before the transform), in normalised coordinates; nullopt: fewer than 2
// usable guides (>= 2 % of the long side, the same line counted once), a guide left more than 0.05 degrees off after the solve, or w <= 0.1
// at a frame corner. Deterministic (a fixed Gauss-Newton). Off's guides are not looked at by transform_matrix.
std::optional<Mat3> guided_upright(const std::vector<GuideLine>& guides, int tw, int th);

// plan 21b (P21b-R5): the found modes' fit, plan 21's Guided model and Gauss-Newton with a table of the free unknowns and a weight per line.
// A line within kLineAxisDeg of the vertical (px) is a vertical, of the horizontal a horizontal, else unused; the kMaxFitLines longest; the
// residual is the angle off its axis x sqrt(length / long side). Level solves theta from the horizontals while two or more remain, else from
// the verticals (two or more; final review I1), Vertical theta and pv (verticals, two or more), Full all four (two verticals and two horizontals
// or more; left with fewer than two horizontals, at the start or after a trim, it is Vertical's fit, chosen Vertical: final review M2); an
// unknown not solved is exactly 0. After a solve the lines (both families) over max(kTrimMinDeg, kTrimMedians x the median) degrees off are
// dropped and it solves again from there, kTrimRounds times. Auto: the first of Full, Vertical whose constrain_crop(Geometry{}, ...).w is
// kAutoMinKeep or more, else Level whenever it solves (no keep test).
// Hand-tuned later (H1, H2).
inline constexpr double kLineAxisDeg = 30, kTrimMinDeg = 1, kTrimMedians = 3, kAutoMinKeep = 0.8;
inline constexpr int kMaxFitLines = 200, kTrimRounds = 2;
struct UprightFound {
    UprightSolve solved;
    Upright chosen;   // Auto: the mode it took (Full, Vertical or Level); Full that fell back: Vertical; else the mode asked
    int lines = 0;    // the lines the last fit used (after the trim)
};
// lines: shares of the tw x th turned frame before the transform (find_lines' on upright_grey). nullopt: too few lines of the mode's
// families, no finite fit, w <= 0.1 at a frame corner, or !solve_in_range. std::invalid_argument for a mode that is not found_mode.
std::optional<UprightFound> solve_upright(const std::vector<GuideLine>& lines, Upright mode, int tw, int th);

}  // namespace otaru
