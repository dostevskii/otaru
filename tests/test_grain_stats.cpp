// test_grain_stats <case_dir> <out_dir>: the OTARU renders for the grain/glare statistics test (P4-R7, research D.5).
// <case_dir> is written by tools/oracle/grain_stats.py: aces_in.npy, settings.json (AE off, exposure_ev = the input's
// AE), pixel.json. Renders with Philox draws (no injection) and writes, as float32 H x W x 3 npy, cmy_film and rgb_out of
//   nf       stochastic_effects, grain and glare off (the noise-free render)
//   grain<s> grain on, glare off, grain_seed s = 1, 2
//   glare<s> glare on, grain off, grain_seed s = 1, 2
// to <out_dir>/<run>_<tap>.npy. tools/oracle/compare_grain_stats.py turns them into noise statistics.
// Fails on any non-finite output or a Vulkan validation error.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: test_grain_stats <case_dir> <out_dir>\n";
        return 1;
    }
    const fs::path dir = argv[1], out_dir = argv[2];
    const auto base = otaru::load_render_settings(dir / "settings.json");
    const auto in = otaru::read_npy(dir / "aces_in.npy");
    CHECK(in.shape.size() == 3 && in.shape[2] == 3);
    if (check_result() != 0) return check_result();
    const int h = int(in.shape[0]), w = int(in.shape[1]);
    const std::vector<float> aces(in.data.begin(), in.data.end());
    std::ifstream f(dir / "pixel.json");
    const double px = nlohmann::json::parse(f).at("pixel_size_um").get<double>();
    fs::create_directories(out_dir);

    {
        otaru::gpu::Context ctx(true);
        {
            const auto baked = otaru::load_baked(otaru::data_root());
            otaru::Pipeline pipe(ctx, baked);
            const auto run = [&](const std::string& name, bool stochastic, bool grain, bool glare, int seed) {
                auto s = base;
                s.stochastic_effects = stochastic;
                s.grain_active = grain;
                s.glare_active = glare;
                s.grain_seed = seed;
                pipe.configure(s);
                const auto r = pipe.render(aces, w, h, true, px);
                for (const char* tap : {"cmy_film", "rgb_out"}) {
                    const auto& v = tap[0] == 'c' ? r.taps.at(tap) : r.rgb_out;
                    CHECK_EQ(v.size(), aces.size());
                    const auto bad = std::count_if(v.begin(), v.end(), [](float x) { return !std::isfinite(x); });
                    CHECK_EQ(bad, 0);
                    otaru::write_npy(out_dir / (name + "_" + tap + ".npy"), {size_t(h), size_t(w), 3}, v);
                }
                std::printf("%s: %dx%d rendered\n", name.c_str(), w, h);
            };
            run("nf", false, false, false, 0);   // stochastic off: no grain, no glare (the digest clears both anyway)
            for (int seed : {1, 2}) {
                run("grain" + std::to_string(seed), true, true, false, seed);
                run("glare" + std::to_string(seed), true, false, true, seed);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    }
    return check_result();
}
