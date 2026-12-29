#pragma once
// The B&W print scene of P13b-R8 and R9 (SpektraLab engine/tests/bw_checks.py@87de3b6), shared by tools/fit_paper_grades
// and test_bw_checks: linear sRGB patches kP px wide in one row, grain / glare / halation / DIR / auto exposure off,
// sRGB output; a cell's mean inside an 8 px margin; the displayed density of an encoded value.
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace bw_scene {

constexpr int kP = 64;
// the chart: 18 % grey, a red, a green, a sky blue, a deep blue (linear sRGB)
inline const std::vector<otaru::Vec3> kChart = {
    {.184, .184, .184}, {.45, .04, .03}, {.08, .25, .06}, {.15, .28, .55}, {.03, .05, .35}};
enum Patch { Grey, Red, Green, Sky, Blue };

inline otaru::RenderSettings quiet(const std::string& film) {
    otaru::RenderSettings s;
    s.film = film;
    s.print = "ilford_multigrade_iv_rc";
    s.grain_active = s.glare_active = s.halation_active = s.dir_couplers_active = s.auto_exposure = false;
    s.output_space = "sRGB";
    return s;
}

// the seven-stop ramp 0.184 * 2^k, k = -3..3 (cell 3 is 18 % grey)
inline std::vector<otaru::Vec3> ramp() {
    std::vector<otaru::Vec3> r;
    for (int k = -3; k <= 3; ++k) r.push_back({0.184 * std::exp2(k), 0.184 * std::exp2(k), 0.184 * std::exp2(k)});
    return r;
}

// The patches side by side as an ACES2065-1 image (kP high, kP * n wide): linear sRGB -> XYZ -> CAT02 to the ACES
// white -> ACES2065-1.
inline std::vector<float> image(const otaru::Baked& b, const std::vector<otaru::Vec3>& lin) {
    const otaru::ColourSpace& srgb = b.outputs.at("sRGB").space;
    const otaru::Mat3 m = b.aces.xyz_to_rgb *
                          otaru::von_kries(b.cat02, otaru::xy_to_XYZ(srgb.whitepoint), otaru::xy_to_XYZ(b.aces.whitepoint)) *
                          srgb.rgb_to_xyz;
    const int w = kP * int(lin.size());
    std::vector<float> img(size_t(w) * kP * 3);
    for (int y = 0; y < kP; ++y)
        for (int x = 0; x < w; ++x) {
            const otaru::Vec3 a = m * lin[size_t(x / kP)];
            for (int c = 0; c < 3; ++c) img[(size_t(y) * w + x) * 3 + c] = float(a[c]);
        }
    return img;
}

// Each cell's mean (R, G, B) of the encoded output, inside an 8 px margin.
inline std::vector<otaru::Vec3> render_cells(otaru::Pipeline& p, const otaru::Baked& b, const std::vector<otaru::Vec3>& lin) {
    const int n = int(lin.size()), w = kP * n;
    const std::vector<float> out = p.render(image(b, lin), w, kP).rgb_out;
    std::vector<otaru::Vec3> cells(size_t(n), otaru::Vec3{0, 0, 0});
    for (int i = 0; i < n; ++i) {
        for (int y = 8; y < kP - 8; ++y)
            for (int x = i * kP + 8; x < (i + 1) * kP - 8; ++x)
                for (int c = 0; c < 3; ++c) cells[size_t(i)][c] += out[(size_t(y) * w + x) * 3 + c];
        for (int c = 0; c < 3; ++c) cells[size_t(i)][c] /= double(kP - 16) * (kP - 16);
    }
    return cells;
}

// Reflection density of an sRGB-encoded grey (bw_checks.py:73-76).
inline double density(double enc) {
    const double lin = enc <= 0.04045 ? enc / 12.92 : std::pow((enc + 0.055) / 1.055, 2.4);
    return -std::log10(std::max(lin, 1e-6));
}

// The ramp's displayed mid-grey density (cell 3) and span S = D(cell 0) - D(cell 6), on the green channel.
struct RampDensity {
    double d_mid, span;
};
inline RampDensity ramp_density(otaru::Pipeline& p, const otaru::Baked& b) {
    const auto c = render_cells(p, b, ramp());
    return {density(c[3][1]), density(c[0][1]) - density(c[6][1])};
}

}  // namespace bw_scene
