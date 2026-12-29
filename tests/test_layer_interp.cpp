// test_layer_interp <units_root>: engine/shaders/layer_interp.glsl (through tests/shaders/layer_interp_probe.comp) with
// the table of otaru::layer_interp_table() for the film of every layer_interp_<n> folder of
// tools/oracle/dump_spatial_units.py, against spektrafilm's interp_density_cmy_layers (float64 ref.npy). The table
// comes from the engine's own path (digest, whose film curves and sub-layer curves are refresh_curves_from_model's ->
// precompute_develop's dcn -> layer_interp_table). Prints each folder's max
// |d|, its (point, l, c) and both values; fails above 1e-6 absolute (float32 axis and table, research E.3), on any
// non-finite output, on a Vulkan validation error, or when no folder is found.
#include "check.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/precompute/grain.hpp"
#include "engine/settings.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using otaru::gpu::Buffer;
using otaru::gpu::Context;
using otaru::gpu::Memory;

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: test_layer_interp <units_root>\n";
        return 1;
    }
    try {
        std::map<int, fs::path> dirs;   // by unit number
        for (const auto& e : fs::directory_iterator(argv[1])) {
            const auto u8 = e.path().filename().u8string();
            const std::string name(u8.begin(), u8.end()), prefix = "layer_interp_";
            if (e.is_directory() && name.rfind(prefix, 0) == 0) dirs[std::stoi(name.substr(prefix.size()))] = e.path();
        }
        CHECK(!dirs.empty());
        Context ctx(true);
        {   // kernel and buffers are destroyed before the validation check
            otaru::gpu::Kernel probe(ctx, otaru::gpu::shader_path("layer_interp_probe"), 3, sizeof(uint32_t));
            for (const auto& [num, dir] : dirs) {
                std::ifstream f(dir / "params.json");
                const auto j = nlohmann::json::parse(f);
                otaru::RenderSettings s;
                s.film = j.at("film").get<std::string>();
                const otaru::Digested d = otaru::digest(s, otaru::data_dir());
                const otaru::DevelopConstants dev = otaru::precompute_develop(d);
                CHECK_EQ(dev.positive, j.at("positive").get<bool>());
                const std::vector<float> tab = otaru::layer_interp_table(dev.dcn, d.film.data.density_curves_layers, dev.positive);

                const auto in = otaru::read_npy(dir / "in.npy");   // N x 1 x 3
                const auto ref = otaru::read_npy(dir / "ref.npy");  // N x 1 x 3 x 3 [point, 0, l, c]
                const bool shape_ok = in.shape.size() == 3 && in.shape[1] == 1 && in.shape[2] == 3 && ref.size() == in.size() * 3;
                CHECK(shape_ok);
                if (!shape_ok) continue;
                const size_t n = in.size();
                const std::vector<float> x(in.data.begin(), in.data.end());
                Buffer xs(ctx, n * 4), xd(ctx, n * 4, Memory::Device), od(ctx, n * 12, Memory::Device),
                    os(ctx, n * 12), ts(ctx, tab.size() * 4), td(ctx, tab.size() * 4, Memory::Device);
                std::memcpy(xs.data(), x.data(), n * 4);
                std::memcpy(ts.data(), tab.data(), tab.size() * 4);
                otaru::gpu::copy_buffer(ctx, xs, xd, n * 4);
                otaru::gpu::copy_buffer(ctx, ts, td, tab.size() * 4);
                Buffer* bufs[] = {&xd, &od, &td};
                const uint32_t pn = uint32_t(n);
                probe.dispatch(bufs, &pn, uint32_t((n + 255) / 256));
                otaru::gpu::copy_buffer(ctx, od, os, n * 12);
                const auto* out = static_cast<const float*>(os.data());

                double worst = -1;
                size_t at = 0, nonfinite = 0;
                for (size_t k = 0; k < ref.size(); ++k) {
                    if (!std::isfinite(out[k])) ++nonfinite;
                    const double dd = std::abs(double(out[k]) - ref.data[k]);
                    if (!std::isnan(worst) && !(dd <= worst)) {   // a NaN difference sticks as the worst
                        worst = dd;
                        at = k;
                    }
                }
                std::printf("layer_interp_%d %s (%s, %zu points x 3 channels): max |d| = %.3e (tol 1e-06) at "
                            "(point, l, c) = (%zu, %zu, %zu) ours %.9g ref %.17g; non-finite %zu\n",
                            num, s.film.c_str(), dev.positive ? "positive" : "negative", n / 3, worst, at / 9,
                            at / 3 % 3, at % 3, double(out[at]), ref.data[at], nonfinite);
                CHECK_EQ(nonfinite, size_t(0));
                CHECK(worst <= 1e-6);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
