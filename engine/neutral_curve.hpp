#pragma once
#include <algorithm>
#include <cmath>

namespace otaru::neutral {

// The default tone curve of a photo opened with no film (P-N6), on linear output-space values, per channel:
// T(x) = f(k x) / f(k w), f(x) = x (a x + b) / (x (c x + d) + e), x < 0 -> 0, x > 1 values clip to 1.
// Fitted (least squares, encoded sRGB, 12 CC0 RAWs against their embedded camera JPEGs, w = 16 fixed, k = median of
// the per-photo gains) by tools/fit_neutral_curve.cpp; the table and the picture are in
// docs/superpowers/research/2026-11-26-otaru-film-none.md. a = e = 1 is the gauge of the fit (T does not depend on it).
inline constexpr double a = 1.0;
inline constexpr double b = 0.641041844;
inline constexpr double c = 0.0564991099;
inline constexpr double d = 0.212973952;
inline constexpr double e = 1.0;
inline constexpr double w = 16.0;
inline constexpr double k = 22.6984929;

inline double f(double x) { return x * (a * x + b) / (x * (c * x + d) + e); }

// Linear in, linear out in [0, 1]; monotone; tone(0) = 0, tone(w) = 1.
inline double tone(double x) {
    if (x <= 0) return 0;
    return std::min(1.0, f(k * x) / f(k * w));
}

// A picture file (JPEG, PNG, TIFF, HEIC) already has a camera's tone curve in it: the light a RAW of the same scene would hold.
// light(y) = h / sqrt(1 + h^2), h the x with tone(x) = y. The root holds the light below 1, a RAW's own top: tone's inverse alone
// puts white at w = 16, and blown skies then pull the auto exposure and the halation far from the RAW's (measured 2026-12-24).
// y linear in [0, 1] (clamped); monotone; light(0) = 0.
inline double light(double y) {
    const double v = std::clamp(y, 0.0, 1.0) * f(k * w);
    const double qa = a - v * c, qb = b - v * d, root = std::sqrt(qb * qb + 4 * qa * v * e);   // f(z) = v: qa z^2 + qb z - v e = 0
    const double h = (qb > 0 ? 2 * v * e / (qb + root) : (root - qb) / (2 * qa)) / k;
    return h / std::sqrt(1 + h * h);
}

// The default tone curve on such light: tone_of_light(light(y)) = y, so film None shows the file as it is. 1 from x = 1 on.
inline double tone_of_light(double x) {
    if (x >= 1) return 1;
    return x <= 0 ? 0 : tone(x / std::sqrt(1 - x * x));
}

}  // namespace otaru::neutral
