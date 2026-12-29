// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-12-16 (NOTICE).
#pragma once
// Masks (plan 24, M11; P24-R2..R4): the model, the formulas and the frame S. A mask is vectors: gradients by their values, a
// brush by its strokes' points. Coordinates are S's, the upright photo after EXIF and the lens and before Transform and the crop,
// normalised to [0, 1]; distances (a radius, the radial's semi-axes) are metric, units of S's long side: p = (x W / L, y H / L),
// so a circle is a circle on any aspect (SpektraLab's MaskBaker.swift and LocalLayers.swift). Here: the CPU references the GPU
// passes are checked against (plan 24 tasks 4, 5) and the 3 x 3 from an output pixel to S (mask_frame).
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "engine/colormath.hpp"
#include "engine/curves.hpp"
#include "engine/edit_layer.hpp"

namespace otaru {

struct RenderSettings;   // engine/settings.hpp (it includes this file)

inline constexpr int kMaxMasks = 8, kMaxParts = 16;
// All strokes of all masks: far over what a hand paints (2,000 ways across the photo with the smallest brush), under what fills the memory.
inline constexpr double kMaxDabs = 1e7;

enum class Join { add, subtract, intersect };
enum class PartKind { brush, linear, radial };

// A stroke's point: S normalised, 16 bits a coordinate, as SpektraLab packs it (clamped to [0, 1], round(v * 65535)). Points are
// quantised when a stroke is made, so the value in memory is the value a record reads back.
using StrokePoint = std::array<uint16_t, 2>;
StrokePoint pack_point(Vec2 s);
Vec2 unpack_point(StrokePoint p);   // v / 65535

// One stroke, one History step (P24-R2). Immutable once made: shared through StrokeRef. feather, flow and density outside 0..100
// are clamped by stroke_dabs (SpektraLab's drawn()).
struct Stroke {
    double r = 0.05;       // radius, S long-side units (the brush setting's size)
    double feather = 50;   // 0..100: hardness h = 1 - feather / 100
    double flow = 100;     // 0..100: one pass of a hard brush leaves flow / 100 on its centre line
    double density = 100;  // 0..100: D = density / 100, the most a stroke's painting reaches
    bool erase = false;
    std::vector<StrokePoint> pts;
    friend bool operator==(const Stroke&, const Stroke&) = default;
};

// std::shared_ptr<const Stroke> wrapped: copies share the stroke (History keeps one object per stroke). == is the same pointer or
// equal content.
class StrokeRef {
public:
    explicit StrokeRef(Stroke s) : p_(std::make_shared<const Stroke>(std::move(s))) {}
    const Stroke& operator*() const { return *p_; }
    const Stroke* operator->() const { return p_.get(); }
    const Stroke* get() const { return p_.get(); }
    friend bool operator==(const StrokeRef& a, const StrokeRef& b) { return a.p_ == b.p_ || *a.p_ == *b.p_; }
private:
    std::shared_ptr<const Stroke> p_;
};

// One part of a mask; the fields of its kind are used, the others keep their defaults.
struct MaskPart {
    int id = 0;   // unique in the photo
    PartKind kind = PartKind::brush;
    Join join = Join::add;
    bool invert = false;                 // c -> 1 - c before the join
    Vec2 a{}, b{};                       // linear: full at a, none at b (S normalised)
    Vec2 centre{0.5, 0.5};               // radial: S normalised
    double rx = 0.25, ry = 0.25;         // radial: semi-axes, S long-side units
    double angle = 0;                    // radial: degrees, + clockwise (y down)
    double feather = 0.5;                // radial: 0..1
    std::vector<StrokeRef> strokes;      // brush, in the order drawn
    friend bool operator==(const MaskPart&, const MaskPart&) = default;
};

struct Mask {
    int id = 0;          // unique in the photo
    std::string name;    // "" until renamed: the screen shows the localised "Mask N"
    bool show = true;
    double amount = 100;   // 0..100: k = amount / 100 * m
    double moire = 0;      // 0..100 (P25b-R2): the chroma low-pass before the film; JSON "moire", written only when not 0 (R11)
    double exposure_ev = 0;   // -4..4 (plan 29 task 5b): the light before the film times 2^(exposure_ev k); JSON "exposure", written only when not 0
    EditLayer edit;        // its points always empty
    CurveSet tone_curve;
    std::vector<MaskPart> parts;   // folded in this order from m = 0
    friend bool operator==(const Mask&, const Mask&) = default;
};

// std::invalid_argument for more than kMaxMasks masks, more than kMaxDabs brush dabs, a mask with more than kMaxParts parts, a mask id twice, or a part id twice
// in the whole list (a brush plane's key is its part id), or a value out of its range (amount and moire 0..100, exposure_ev -4..4, ...).
void check_masks(const std::vector<Mask>& masks);

// One dab of a stroke: x, y, r in S long-side units (metric), hard = h = 1 - feather / 100, flow = F = flow / 100 (the stroke's
// strength, plan 29 decision 9), density = D; F, h and D each clamped to [0, 1]. start: the stroke's first dab.
struct Dab {
    double x, y;
    double r;
    float flow, hard, density;
    bool erase;
    bool start = false;
    friend bool operator==(const Dab&, const Dab&) = default;
};

// A CPU brush plane, S aligned, row-major: texel (i, j) centred at S ((i + 0.5) / w, (j + 0.5) / h).
struct Plane {
    int w = 0, h = 0;
    std::vector<float> v;
};
using PlaneSet = std::map<int, const Plane*>;   // brush part id -> its plane

// aspect: S's W / H. The linear gradient: t = (p - a).(b - a) / |b - a|^2 in metric, c = 1 - s(clamp(t, 0, 1)), s(t) = t^2 (3 - 2t);
// a = b gives 0. The radial: d = |R(-angle)(p - centre) / (rx, ry)|, c = 1 - smoothstep(1 - feather, 1, d), feather 0 a step at 1.
double linear_value(const MaskPart& linear, Vec2 s, double aspect);
double radial_value(const MaskPart& radial, Vec2 s, double aspect);
// A dab at the first point (start), then one every 0.1 r along the stroke's length (metric). aspect: the plane's w / h, so a dab
// lands on its texel exactly (stamp_cpu maps metric to texels by the plane's long side). The dabs of a stroke are a prefix of the
// dabs of a stroke whose points begin with its points and whose brush is the same.
std::vector<Dab> stroke_dabs(const Stroke& s, double aspect);
// Plan 29 decision 9: a stroke covers a texel by c = the largest a of its dabs there, a = F (1 - smoothstep(h, 1, rho)), rho =
// |texel centre - dab| / r in texels (metric x max(w, h)), rho >= 1 none: the feather curve of the distance to the stroke's path,
// no build-up within a stroke. Strokes fold in order as one dab did before: paint v <- v + c max(D - v, 0), erase v <- v (1 - c D).
// Done dab by dab, so a stroke stamped in any split of its dabs is the same: a dab whose a is above the c so far (c' = a) takes v
// on by paint v + (a - c) / (1 - c) max(D - v, 0), erase v (1 - (a - c) D / (1 - c D)) (the fold with c' from the fold with c).
// Float, as the GPU's plane; a dab with start begins a stroke (c = 0 everywhere), so `dabs` begins at a stroke's first dab. The GPU
// plane (MaskPlanes) equals it within 1e-5 except on edge texels, where some dab with h >= 0.95 has |rho - 1| < 1e-5 (rho in
// double): there the two sides' float rho may fall either side of the hard step, a difference up to F D.
void stamp_cpu(Plane& p, std::span<const Dab> dabs);
// invert: c -> 1 - c first; add m + c - mc, subtract m (1 - c), intersect mc.
double join(double m, double c, Join j, bool invert);
// The mask's m at S point s (all parts folded from 0; not amount): 0 outside [0, 1]^2 (NaN too). A brush part samples its plane
// (planes.at(part id)) bilinear between texel centres, edges clamped.
float mask_value_cpu(const Mask& m, const PlaneSet& planes, Vec2 s, double aspect);

// P24-R3: output normalised -> S normalised, projective. Output o = ((u + 0.5) / W_out, (v + 0.5) / H_out) for output pixel
// (u, v) of the render of settings' geometry (uncropped_view: view_geometry, crop mode's) with its transform; S = (x / w, y / h) of
// upright_point(w, h, ...). upright_w, upright_h: the photo's full upright size. Made of the crop (UprightPoints' integer rounding
// at angle 0), the angle, the transform's inverse (TransformMap's matrix), the turn and the mirror taken back.
Mat3 mask_frame(const RenderSettings& settings, int upright_w, int upright_h, bool uncropped_view);
// f (o, 1) divided by its w; {NaN, NaN} when w <= kTfMinW (behind the transform: outside the picture, m = 0).
Vec2 mask_frame_point(const Mat3& f, Vec2 o);

}  // namespace otaru
