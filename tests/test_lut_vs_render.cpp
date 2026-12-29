// lut_vs_render (plan 15 task 8, P15-R2, P15-R11; release, LABELS slow, a CC0 photo, one GPU): the .cube LUT of the default
// film and paper (Portra 400 -> Portra Endura, sRGB in and out, 33 and 65 points) applied by trilinear interpolation to the
// photo's 8-bit sRGB version, against the Pipeline's own render of the same decoded input with lut_settings. The two differ
// by the grid's interpolation alone (the same stages made both), so it is the error of the table's size on a real picture.
// Both are taken as sRGB codes (not rounded) to CIELAB D65 and compared with CIEDE2000 (display_metrics.hpp).
// argv[1]: the photo (CC0). The decode is reduced by a box of 4 x 4 (a 7028 x 4688 photo gives 1757 x 1172).
#include "check.hpp"
#include "display_metrics.hpp"
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/lut_bake.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <iostream>
#include <vector>

namespace {

using namespace otaru;

// sRGB code (0..1) -> CIELAB with the D65 white
void srgb_lab(const double* code, double* lab) {
    double l[3];
    for (int c = 0; c < 3; ++c) l[c] = lut_decode(LutSpace::Srgb, std::clamp(code[c], 0.0, 1.0));
    const double x = 0.4124564 * l[0] + 0.3575761 * l[1] + 0.1804375 * l[2];
    const double y = 0.2126729 * l[0] + 0.7151522 * l[1] + 0.0721750 * l[2];
    const double z = 0.0193339 * l[0] + 0.1191920 * l[1] + 0.9503041 * l[2];
    const auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
    const double fx = f(x / 0.95047), fy = f(y), fz = f(z / 1.08883);
    lab[0] = 116 * fy - 16;
    lab[1] = 500 * (fx - fy);
    lab[2] = 200 * (fy - fz);
}

// The table at the input codes (0..1), trilinear; the cube's order: R fastest.
void lut_apply(const Lut& l, const double* in, double* out) {
    const int n = l.size;
    int i0[3], i1[3];
    double t[3];
    for (int c = 0; c < 3; ++c) {
        const double x = std::clamp(in[c], 0.0, 1.0) * (n - 1);
        i0[c] = std::min(int(x), n - 2);
        i1[c] = i0[c] + 1;
        t[c] = x - i0[c];
    }
    for (int c = 0; c < 3; ++c) out[c] = 0;
    for (int corner = 0; corner < 8; ++corner) {
        const int r = (corner & 1) ? i1[0] : i0[0], g = (corner & 2) ? i1[1] : i0[1], b = (corner & 4) ? i1[2] : i0[2];
        const double w = ((corner & 1) ? t[0] : 1 - t[0]) * ((corner & 2) ? t[1] : 1 - t[1]) * ((corner & 4) ? t[2] : 1 - t[2]);
        const size_t k = size_t(((b * n + g) * n + r) * 3);
        for (int c = 0; c < 3; ++c) out[c] += w * double(l.rgb[k + size_t(c)]);
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "usage: test_lut_vs_render <photo>\n";
            return 2;
        }
        gpu::Context ctx(false);
        const Baked baked = load_baked(data_root());
        Pipeline pipe(ctx, baked);

        // the photo's 8-bit sRGB version, and the same values as the Pipeline's input (ACES2065-1)
        const raw::LinearImage im = raw::decode_as_shot(argv[1]);
        const std::vector<float> imf = raw::aces_floats(im);
        constexpr int k = 4;
        const int w = im.width / k, h = im.height / k;
        const ColourSpace& cs = baked.outputs.at("sRGB").space;
        const Mat3 to_srgb = cs.xyz_to_rgb * von_kries(baked.cat02, xy_to_XYZ(baked.aces.whitepoint), xy_to_XYZ(cs.whitepoint)) *
                             baked.aces.rgb_to_xyz;
        const Mat3 to_aces = lut_input_matrix(LutSpace::Srgb, baked, true);
        std::vector<double> code(size_t(w) * h * 3);   // the 8-bit codes / 255
        std::vector<float> aces(size_t(w) * h * 3);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                Vec3 sum{0, 0, 0};
                for (int dy = 0; dy < k; ++dy)
                    for (int dx = 0; dx < k; ++dx)
                        for (int c = 0; c < 3; ++c)
                            sum[size_t(c)] += imf[(size_t(y * k + dy) * size_t(im.width) + size_t(x * k + dx)) * 3 + size_t(c)] / (k * k);
                const Vec3 lin = to_srgb * sum;
                Vec3 dec;
                for (size_t c = 0; c < 3; ++c) {
                    const double q = std::round(255 * lut_encode(LutSpace::Srgb, std::clamp(lin[c], 0.0, 1.0))) / 255;
                    code[(size_t(y) * w + x) * 3 + c] = q;
                    dec[c] = lut_decode(LutSpace::Srgb, q);
                }
                const Vec3 a = to_aces * dec;
                for (size_t c = 0; c < 3; ++c) aces[(size_t(y) * w + x) * 3 + c] = float(a[c]);
            }
        std::cout << "photo " << w << " x " << h << "\n";

        RenderSettings s;   // Portra 400 -> Portra Endura
        struct Limit { int size; double mean, p99; };
        // first limits 1.0 / 3.0 (33) and 0.5 / 1.5 (65); measured 2026-11-30 (plan 15 task 8): 33: mean 0.104, p99 0.443, max 0.625; 65: mean 0.031,
        // p99 0.117, max 0.196; tightened to about twice the measured
        for (const Limit lim : {Limit{33, 0.2, 0.9}, Limit{65, 0.06, 0.25}}) {
            LutSpec spec;
            spec.size = lim.size;
            const auto t0 = std::chrono::steady_clock::now();
            const Lut lut = bake_lut(pipe, s, spec, baked, OutputGamut::Oklch, "t");
            const double bake_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            Digested d = digest(lut_settings(s, spec), data_dir());
            lut_digest(d);
            pipe.configure(std::move(d));
            pipe.set_output_gamut(OutputGamut::Oklch);
            const auto r = pipe.render(aces, w, h);
            CHECK_EQ(r.rgb_out.size(), aces.size());
            std::vector<double> de(size_t(w) * h);
            for (size_t i = 0; i < de.size(); ++i) {
                double got[3], want[3] = {r.rgb_out[i * 3], r.rgb_out[i * 3 + 1], r.rgb_out[i * 3 + 2]}, a[3], b[3];
                lut_apply(lut, &code[i * 3], got);
                srgb_lab(got, a);
                srgb_lab(want, b);
                de[i] = dm::de2000(a, b);
            }
            const dm::Stats st = dm::stats(de);
            std::cout << "lut " << lim.size << ": dE2000 mean " << st.mean << " p99 " << st.p99 << " max " << st.max << " (limits "
                      << lim.mean << " / " << lim.p99 << "; bake " << bake_ms << " ms)\n";
            CHECK(st.mean <= lim.mean);
            CHECK(st.p99 <= lim.p99);
        }
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
