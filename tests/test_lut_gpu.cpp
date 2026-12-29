// lut_gpu (plan 15 task 2, P15-R2, P15-R3): bake_lut through the real Pipeline on small grids - Film None against the
// neutral tone curve, a neutral print's grey axis, the table against a direct render of the same points, no NaN at
// +-8 EV, repeatable bakes, the Rec.709 Gamma 2.4 re-encode. Oracle-free; the oracle comparison is oracle_lut_*.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/lut_bake.hpp"
#include "engine/neutral_curve.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <iostream>
#include <vector>

namespace {

using namespace otaru;

double srgb_encode(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; }

// neutral.comp's tone(): the default tone curve from its float table of 4096 entries over [0, w] (pipeline.cpp
// kNeutralTableSize), linear between two entries; the table's own interpolation error is ~3e-4 in sRGB code near black.
double table_tone(double x) {
    constexpr int n = 4096;
    const auto t = [](int i) { return double(float(neutral::tone(i * neutral::w / (n - 1)))); };
    const double s = std::clamp(x * ((n - 1) / neutral::w), 0.0, double(n - 1));
    const int i = std::min(int(s), n - 2);
    return std::clamp(t(i) + (t(i + 1) - t(i)) * (s - i), 0.0, 1.0);
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// Along each axis the entries do not fall (tol: float noise).
bool monotone(const Lut& l, double tol) {
    const int n = l.size;
    const auto at = [&](int r, int g, int b, int c) { return double(l.rgb[size_t(((b * n + g) * n + r) * 3 + c)]); };
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r)
                for (int c = 0; c < 3; ++c) {
                    const double v = at(r, g, b, c);
                    const double next[3] = {r + 1 < n ? at(r + 1, g, b, c) : v, g + 1 < n ? at(r, g + 1, b, c) : v,
                                            b + 1 < n ? at(r, g, b + 1, c) : v};
                    for (int axis = 0; axis < 3; ++axis)
                        if (next[axis] < v - tol) {
                            std::cerr << "not monotone at (" << r << ", " << g << ", " << b << ") channel " << c
                                      << " axis " << axis << ": " << v << " -> " << next[axis] << "\n";
                            return false;
                        }
                }
    return true;
}

void identity_chain(Pipeline& pipe, const Baked& baked) {
    RenderSettings s;
    s.film = "";   // Film None: neutral.comp, the default tone curve, then the OETF
    LutSpec spec;
    spec.size = 5;
    const Lut l = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "none");
    CHECK_EQ(l.size, 5);
    CHECK_EQ(l.rgb.size(), size_t(125 * 3));
    CHECK_EQ(l.title, std::string("none"));
    // The chain is the identity up to colour's sRGB pair: the published 4-digit RGB -> XYZ (the input) and XYZ -> RGB
    // (neutral.comp's output) are not exact inverses (~1e-4), so the expected value goes through both.
    const ColourSpace& cs = baked.outputs.at("sRGB").space;
    const Vec3 aw = xy_to_XYZ(baked.aces.whitepoint), sw = xy_to_XYZ(cs.whitepoint);
    const Mat3 chain = cs.xyz_to_rgb * von_kries(baked.cat02, aw, sw) * baked.aces.rgb_to_xyz * baked.aces.xyz_to_rgb *
                       von_kries(baked.cat02, sw, aw) * cs.rgb_to_xyz;
    double worst = 0, worst_identity = 0;
    for (size_t i = 0; i < 125; ++i) {
        const int idx[3] = {int(i % 5), int(i / 5 % 5), int(i / 25)};
        Vec3 lin;
        for (int c = 0; c < 3; ++c) lin[size_t(c)] = lut_decode(LutSpace::Srgb, idx[c] / 4.0);
        const Vec3 out = chain * lin;
        for (int c = 0; c < 3; ++c) {
            const double got = l.rgb[3 * i + size_t(c)];
            worst = std::max(worst, std::abs(got - srgb_encode(table_tone(out[size_t(c)]))));
            worst_identity = std::max(worst_identity, std::abs(got - srgb_encode(neutral::tone(lin[size_t(c)]))));
        }
    }
    std::cout << "identity_chain: max |table - tone curve through the matrices| = " << worst
              << ", against the bare tone curve = " << worst_identity << "\n";
    CHECK(worst <= 1e-4);
    CHECK(worst_identity <= 1e-3);
    CHECK(monotone(l, 1e-4));   // the cross-talk of the sRGB pair is ~1e-5
}

void gray_axis(Pipeline& pipe, const Baked& baked) {
    RenderSettings s;   // Portra 400 -> Portra Endura
    LutSpec spec;
    spec.size = 9;
    const Lut l = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "grey");
    double spread = 0, prev = -1;
    bool rising = true;
    for (int i = 0; i < 9; ++i) {
        const size_t k = size_t((i * 81 + i * 9 + i) * 3);
        const double r = l.rgb[k], g = l.rgb[k + 1], b = l.rgb[k + 2];
        spread = std::max(spread, std::max({r, g, b}) - std::min({r, g, b}));
        const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        std::cout << "  grey " << i << ": " << r << " " << g << " " << b << "\n";
        if (y < prev) rising = false;
        prev = y;
    }
    std::cout << "gray_axis: max channel spread " << spread << "\n";
    // measured in plan 15 task 8: 0.0185 over the nine entries (the printed rows above show where); 0.02 keeps 8 % of room over it
    CHECK(spread < 0.02);
    CHECK(rising);
}

void same_as_render(Pipeline& pipe, const Baked& baked) {
    RenderSettings s;
    s.auto_exposure = true;   // neutralised in both
    s.ae_ev = 1.5;
    s.y_filter_shift = 4;
    LutSpec spec;
    spec.size = 9;
    spec.exposure_ev = 0.5;
    const Lut l = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "t");
    Digested d = digest(lut_settings(s, spec), data_dir());
    lut_digest(d);
    pipe.configure(std::move(d));
    pipe.set_output_gamut(OutputGamut::Oklch);
    const std::vector<float> grid = lut_grid_aces(spec, baked, true);
    const auto r = pipe.render(grid, 27, 27);   // another image shape: the stages are per pixel with the effects off
    CHECK(same_bits(r.rgb_out, l.rgb));
    // the Cam16 gamut reaches the bake
    const Lut c = bake_lut(pipe, s, spec, baked, OutputGamut::Cam16Classic, "t");
    CHECK(!same_bits(c.rgb, l.rgb));
    CHECK(pipe.output_gamut() == OutputGamut::Cam16Classic);
}

void no_nan(Pipeline& pipe, const Baked& baked) {
    for (double ev : {8.0, -8.0})
        for (LutSpace out : {LutSpace::Srgb, LutSpace::AdobeRgb, LutSpace::Rec709G24}) {
            RenderSettings s;
            LutSpec spec;
            spec.size = 17;
            spec.exposure_ev = ev;
            spec.output_space = out;
            const Lut l = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "ev");
            CHECK(std::all_of(l.rgb.begin(), l.rgb.end(), [](float v) { return std::isfinite(v); }));
        }
}

void repeatable(Pipeline& pipe, const Baked& baked) {
    RenderSettings s;
    s.film = "kodak_vision3_250d";
    s.print = "kodak_2383";
    s.grain_seed = 5;   // stochastic effects are off: the seed does not matter
    LutSpec spec;
    spec.size = 9;
    spec.input_space = LutSpace::DwgIntermediate;
    spec.output_space = LutSpace::Rec709G24;
    const Lut a = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "a");
    s.grain_seed = 6;
    const Lut b = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "a");
    CHECK(same_bits(a.rgb, b.rgb));
    // Rec.709 Gamma 2.4 = the sRGB render decoded and raised to 1/2.4
    LutSpec srgb = spec;
    srgb.output_space = LutSpace::Srgb;
    const Lut c = bake_lut(pipe, s, srgb, baked, OutputGamut::Oklch, "a");
    double worst = 0;
    for (size_t i = 0; i < c.rgb.size(); ++i) {
        const double want = lut_encode(LutSpace::Rec709G24, lut_decode(LutSpace::Srgb, c.rgb[i]));
        worst = std::max(worst, std::abs(double(a.rgb[i]) - want));
    }
    std::cout << "rec709_g24: max |table - encode(decode(sRGB table))| = " << worst << "\n";
    CHECK(worst <= 1e-6);
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(false);
        const Baked baked = load_baked(data_root());
        Pipeline pipe(ctx, baked);
        identity_chain(pipe, baked);
        gray_axis(pipe, baked);
        same_as_render(pipe, baked);
        no_nan(pipe, baked);
        repeatable(pipe, baked);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
