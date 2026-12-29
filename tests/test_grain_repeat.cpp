// test_grain_repeat: film grain reproducibility (Review Focus 3, 4), oracle-free, on a synthetic ACES image 160x96 at
// the plan-3 pixel size 35000/4256 um, default settings (grain on):
// - the same seed twice gives bit-identical taps; a 96x64 render in between changes nothing (Philox counters are
//   pixel coordinates of the rendered image, no state carries over);
// - seeds 1 and 2 give different cmy_film;
// - grain on: cmy_film differs from cmy_pre_grain; the multiplicative unsharp mask runs (grain_usm != grain_pre_usm);
// - nospatial (spatial_effects=false): no unsharp mask, the sub-tap grain_usm equals grain_pre_usm bit for bit;
// - stochastic_effects=false takes no grain path: cmy_film == cmy_pre_grain bit for bit, and rgb_out is the same as
//   with other seeds and grain settings, and as with stochastic effects on but grain and glare off.
// Fails on any non-finite output or a Vulkan validation error.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iostream>
#include <optional>
#include <vector>

namespace {

std::vector<float> synth(int w, int h) {   // smooth gradients from deep shadow to highlight
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float fx = float(x) / float(w), fy = float(y) / float(h);
            float* p = &v[(size_t(y) * size_t(w) + size_t(x)) * 3];
            p[0] = 0.002f + 2.0f * fx * fx;
            p[1] = 0.002f + 1.5f * fy;
            p[2] = 0.002f + fx * fy;
        }
    return v;
}

long nonfinite(const otaru::Pipeline::Result& r) {
    long n = 0;
    for (const auto& [name, v] : r.taps) n += std::count_if(v.begin(), v.end(), [](float x) { return !std::isfinite(x); });
    return n;
}

}  // namespace

int main() {
    try {
        constexpr int W = 160, H = 96;
        const double px = 35000.0 / 4256;   // P3-R7
        const auto a = synth(W, H), b = synth(96, 64);
        const auto baked = otaru::load_baked(otaru::data_root());
        otaru::gpu::Context ctx(true);
        {
            otaru::Pipeline pipe(ctx, baked);
            const auto run = [&](const otaru::RenderSettings& s, const std::vector<float>& img, int w, int h) {
                pipe.configure(s);
                auto r = pipe.render(img, w, h, true, px);
                CHECK_EQ(nonfinite(r), 0L);
                return r;
            };
            otaru::RenderSettings s;
            s.auto_exposure = false;
            s.grain_seed = 1;
            const auto r1 = run(s, a, W, H);
            run(s, b, 96, 64);
            const auto r1b = run(s, a, W, H);
            CHECK(r1.taps == r1b.taps);
            CHECK(r1.taps.at("cmy_film") != r1.taps.at("cmy_pre_grain"));
            const auto usm_changed = [](const otaru::Pipeline::Result& r) {   // nullopt: a grain sub-tap is missing
                const auto u = r.taps.find("grain_usm"), p = r.taps.find("grain_pre_usm");
                return u == r.taps.end() || p == r.taps.end() ? std::optional<bool>{} : std::optional<bool>{u->second != p->second};
            };
            CHECK(usm_changed(r1) == true);
            otaru::RenderSettings nospatial = s;
            nospatial.spatial_effects = false;
            const auto ns = run(nospatial, a, W, H);
            CHECK(usm_changed(ns) == false);
            std::printf("unsharp mask: spatial on %s, nospatial %s (grain_usm against grain_pre_usm)\n",
                        usm_changed(r1) == true ? "changes" : "NO CHANGE OR MISSING",
                        usm_changed(ns) == false ? "bit-identical" : "DIFFERENT OR MISSING");
            s.grain_seed = 2;
            const auto r2 = run(s, a, W, H);
            const auto& f1 = r1.taps.at("cmy_film");
            const auto& f2 = r2.taps.at("cmy_film");
            size_t differ = 0;
            for (size_t k = 0; k < f1.size(); ++k) differ += f1[k] != f2[k];
            std::printf("seed 1 vs 2: cmy_film differs in %zu of %zu values; repeat with a 96x64 render between: %s\n",
                        differ, f1.size(), r1.taps == r1b.taps ? "identical" : "DIFFERENT");
            CHECK(differ > f1.size() / 2);

            otaru::RenderSettings gl = s;   // grain off, glare on: the seed keys glare too
            gl.grain_active = false;
            gl.glare_active = true;
            gl.grain_seed = 1;
            const auto g1 = run(gl, a, W, H), g1b = run(gl, a, W, H);
            gl.grain_seed = 2;
            const auto g2 = run(gl, a, W, H);
            CHECK(g1.taps.at("xyz_glare") == g1b.taps.at("xyz_glare"));
            CHECK(g1.taps.at("xyz_glare") != g2.taps.at("xyz_glare"));

            otaru::RenderSettings off = s;
            off.stochastic_effects = false;
            const auto o1 = run(off, a, W, H);
            CHECK(o1.taps.at("cmy_film") == o1.taps.at("cmy_pre_grain"));
            CHECK(o1.taps.at("cmy_pre_grain") == r1.taps.at("cmy_pre_grain"));   // grain leaves develop_b alone
            off.grain_seed = 7;
            off.grain_rms_scale = 2.0;
            off.grain_blur = 2;
            const auto o2 = run(off, a, W, H);
            CHECK(o2.rgb_out == o1.rgb_out);
            otaru::RenderSettings parts = s;   // stochastic on, both effects off
            parts.grain_active = false;
            parts.glare_active = false;
            const auto o3 = run(parts, a, W, H);
            CHECK(o3.rgb_out == o1.rgb_out);
            CHECK(o1.rgb_out != r1.rgb_out);
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
