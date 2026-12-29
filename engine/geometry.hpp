#pragma once
#include "engine/code_value.hpp"
#include "engine/colormath.hpp"
#include "engine/transform.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace otaru {

// Crop & rotate on the host input (plan 15c, P15c-R2..R4). The picture is the upright photo (EXIF applied); order:
// mirror (left-right), turn (clockwise quarter turns), straighten by `angle` about the crop centre, crop.
struct Geometry {
    int turn = 0;          // 0..3 clockwise quarter turns, after mirror
    bool mirror = false;   // left-right mirror of the upright photo, first
    double angle = 0;      // straighten, degrees, [-45, 45]; + turns the picture clockwise
    double cx = 0.5, cy = 0.5, w = 1, h = 1;   // crop centre and size, fractions of the turned frame's width, height
    bool identity() const { return *this == Geometry{}; }
    friend bool operator==(const Geometry&, const Geometry&) = default;
};

// Plan 15c task 3 (T2-M1): g with every value brought into check_geometry's range, for a producer to commit (a float round trip such
// as w = 1.0000000000000002 must not make a record unreadable): turn mod 4, angle in [-45, 45], cx, cy in [0, 1], w, h in (0, 1];
// a non-finite value becomes the identity's. A geometry in range is returned unchanged.
Geometry clamped_geometry(Geometry g);

// Plan 15c task 2: the settings' range check, std::invalid_argument("geometry.<key>: ...") for turn outside 0..3, |angle| > 45,
// cx or cy outside [0, 1], w or h outside (0, 1] or any non-finite value. Not a check of "unchanged": use identity().
void check_geometry(const Geometry& g);

struct PxSize { int w = 0, h = 0; };

PxSize turned_size(int w, int h, const Geometry& g);      // swapped for odd turn
Geometry view_geometry(const Geometry& g);                // turn and mirror only (crop mode's render)
double fit_scale(int w, int h, const Geometry& g);        // largest k: the crop scaled by k about (cx, cy) lies in the turned frame
Geometry fit_inside(const Geometry& g, int w, int h);     // w, h times min(1, fit_scale); else g unchanged
bool inside(int w, int h, const Geometry& g, double eps = 1e-9);
PxSize geometry_size(int w, int h, const Geometry& g);    // of fit_inside: max(1, lround(w' * W')), max(1, lround(h' * H'))
std::array<int, 2> crop_origin(int w, int h, const Geometry& g);   // apply_geometry's angle-0 pixel rect origin (turned-frame px)
// The turned-frame point (px, continuous, pixel centres at +0.5) output pixel centre (u + 0.5, v + 0.5) samples:
// C + R * ((u + 0.5, v + 0.5) - (W_out, H_out) / 2), R = [[cos a, sin a], [-sin a, cos a]] (y down).
Vec2 source_point(int w, int h, const Geometry& g, double u, double v);
// Plan 16a task 5 (P16-R10): the upright photo's point (px, continuous) that output pixel (u, v) of apply_geometry(.., g)
// samples: source_point (at angle 0 the centre of the pixel the exact copy takes), then the turn and the mirror taken back
// (fit_inside first, as apply_geometry). Plan 21 (P21-R3, R5): the transform's inverse between the two (TransformMap on the turned
// frame); {NaN, NaN} when the transform leaves the picture there. !t.acts() (or its map the identity): the points of before, bit for bit.
Vec2 upright_point(int w, int h, const Geometry& g, const Transform& t, double u, double v);
// Plan 20 task 3: upright_point with its per-geometry values worked out once (the lens resample asks it per pixel);
// at(u, v) == upright_point(w, h, g, t, u, v), bit for bit (upright_point is this). With a transform the turn and the mirror are taken
// back about the frames' centres (exact sign changes, so a turned or mirrored geometry with the conjugate transform gives the same points).
class UprightPoints {
public:
    UprightPoints(int w, int h, const Geometry& g, const Transform& t);
    Vec2 at(double u, double v) const;
private:
    int w_, h_, turn_;
    bool mirror_, angle0_;
    double x0_, y0_;           // angle 0: crop_origin
    double fx_, fy_, hw_, hh_, cos_, sin_;   // else: source_point's f.cx * W', f.cy * H', W_out / 2, H_out / 2, cos a, sin a
    std::optional<TransformMap> tf_;         // plan 21: t.acts() and its map not the identity
    double tcx_ = 0, tcy_ = 0;               // the turned frame's centre
};
// fit_inside first. angle 0: an exact copy of the pixel rect x0 = clamp(lround(cx * W' - W_out / 2.0), 0, W' - W_out) (y alike);
// else bilinear at source_point, edges clamped. Rows split over `threads` (0: hardware_concurrency). T = float or uint8_t.
// Throws std::invalid_argument for a bad size.
template <class T>
std::vector<T> apply_geometry(std::span<const T> px, int w, int h, int channels, const Geometry& g, int threads = 0);
// Plan 17c (P17c-R5): apply_geometry<float> of code_value of each code, bit for bit, without the widened copy (angle 0: the
// pixel rect copied and widened; else bilinear reading code_value). channels is 3.
std::vector<float> apply_geometry_codes(std::span<const uint16_t> codes, int w, int h, const Geometry& g, int threads = 0);
// Plan 17d (P17d-R3): apply_geometry<float> of s[i] of each sample (T float, uint16_t or uint8_t; a picture's codes through its
// transform), bit for bit, without the float copy of the whole picture. channels is 3. apply_geometry and apply_geometry_codes
// read Samples with picture null.
template <class T>
std::vector<float> apply_geometry_samples(Samples<T> s, int w, int h, const Geometry& g, int threads = 0);
// Dihedral steps on the turned frame (the crop and angle follow the picture): rotate_right (cx, cy) -> (1 - cy, cx), (w, h) -> (h, w);
// flip_horizontal cx -> 1 - cx, angle -> -angle, mirror toggled, turn -> (4 - turn) % 4; flip_vertical = flip_horizontal then turn + 2.
Geometry rotate_left(const Geometry&);
Geometry rotate_right(const Geometry&);
Geometry flip_horizontal(const Geometry&);
Geometry flip_vertical(const Geometry&);
// P15c-R2: film_format_mm * 1000 / frame_long_side * crop_long_side / input_long_side. frame: the uncropped upright photo's long side
// at full size; crop: geometry_size's long side at full size; input: this pipeline's own input long side.
double geometry_pixel_size_um(double film_format_mm, int frame_long_side, int crop_long_side, int input_long_side);

}  // namespace otaru
