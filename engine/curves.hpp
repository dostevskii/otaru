// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-20 (NOTICE).
#pragma once
// The curve model of the Scene Curve and the Tone Curve (plan 11, P11-R2): SpektraLab's Model/CurveMath.swift (a point
// curve through a Fritsch-Carlson monotone cubic, Lightroom's parametric regions applied before it, five channels, the
// tables the shaders read), and CPU references of the two GPU passes (scene_latitude.metal spk_scene_curve with c = 0,
// Layer2Kernel.swift l2Apply's curves). Pure, double.
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "engine/colormath.hpp"

namespace otaru {

struct ParametricCurve {   // Lightroom's: four region amounts under three splits
    double highlights = 0, lights = 0, darks = 0, shadows = 0;            // -100..100
    double shadow_split = 0.25, midtone_split = 0.5, highlight_split = 0.75;
    bool neutral() const { return highlights == 0 && lights == 0 && darks == 0 && shadows == 0; }
    friend bool operator==(const ParametricCurve&, const ParametricCurve&) = default;
};

struct ChannelCurve {
    std::vector<Vec2> points{{0, 0}, {1, 1}};   // sorted by x
    ParametricCurve parametric;
    bool identity() const;   // points == {{0,0},{1,1}} && parametric.neutral()
    friend bool operator==(const ChannelCurve&, const ChannelCurve&) = default;
};

enum class CurveChannel { Rgb, Luma, Red, Green, Blue };   // the table rows' order
inline constexpr CurveChannel kCurveChannels[] = {CurveChannel::Rgb, CurveChannel::Luma, CurveChannel::Red,
                                                  CurveChannel::Green, CurveChannel::Blue};
std::string_view curve_channel_name(CurveChannel c);   // "rgb", "luma", "red", "green", "blue" (the JSON keys)

struct CurveSet {
    ChannelCurve rgb, luma, red, green, blue;
    bool identity() const;
    ChannelCurve& operator[](CurveChannel c);
    const ChannelCurve& operator[](CurveChannel c) const;
    friend bool operator==(const CurveSet&, const CurveSet&) = default;
};

inline constexpr int kToneTableSize = 256, kSceneTableSize = 129;
inline constexpr double kSceneStops = 8.0, kSceneMidGrey = 0.184;
inline constexpr size_t kMaxCurvePoints = 64;

double evaluate_points(const std::vector<Vec2>& points, double x);   // Fritsch-Carlson, flat beyond the ends, in [0,1]
std::vector<Vec2> parametric_points(const ParametricCurve& p);       // ParametricCurve.curve: held non-decreasing
double evaluate(const ChannelCurve& c, double x);                    // points(parametric(x)); exactly x when identity
std::vector<float> curve_tables(const CurveSet& s, int n);           // 5 rows of n: row r entry i = evaluate(channel r, i/(n-1))
// std::invalid_argument("<field>.<channel>: <why>"): < 2 or > kMaxCurvePoints points, x not increasing by >= 0.01,
// a value outside [0,1] or not finite, an amount outside -100..100, splits not 0.05 apart from each other and the ends.
void check_curves(const CurveSet& s, std::string_view field);

// CPU references of the two GPU passes (Task 2), double; a table is read as the shaders read it (linear between two
// entries, the float entries as doubles). The row length is tables.size() / 5.
// spk_scene_curve with c = 0: each value's stops about kSceneMidGrey, read through a row over +-kSceneStops, scale the
// value by 2^(f(E) - E) (the end's gain held past the ends, clamped to 2^+-30; a value not > 0 or not finite passes).
// Luma first as one gain on Y = y_row . max(c, 0), then the rgb row on each channel, then each channel's own row.
Vec3 apply_scene_curve(Vec3 prophoto, std::span<const float> tables, const Vec3& y_row);
// Layer2Kernel l2Apply's curves: clamp to [0,1], the luma row as a gain on Rec.709 Y (when Y > 1e-4), clamp, the rgb
// row on each channel, then each channel's own row.
Vec3 apply_tone_curve(Vec3 encoded, std::span<const float> tables);

}  // namespace otaru
