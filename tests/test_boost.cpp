// test_boost <units_root>: otaru::Boost (engine/pipeline.hpp) on every boost_<n> folder of
// tools/oracle/dump_spatial_units.py against spektrafilm's boost_highlights (float64 ref.npy). Prints each folder's
// max |d| relative to max |ref|, its (y, x, c) and both values; fails above 1e-5 of max |ref|, when a copy or
// all-zero reference (ref == in or ref == 0 everywhere) is not matched bit for bit, on any non-finite output, on a
// Vulkan validation error, or when no folder is found.
// test_boost near_onset: images whose maximum lies just above the onset 0.184 * 2^protect_ev (by 1.5e-2, 1e-3, 1e-5;
// ev 2, range 0.3, protect 4), where exp(u) - u - 1 cancels and scale = k * m is large, against a CPU double reference
// from boost_curve()'s constants and the double kernel formula (numba_boost_hightlights.py:18-24); same 1e-5 of the
// peak, non-finite and validation checks.
#include "check.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/pipeline.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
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

namespace {

int near_onset() {
    constexpr double ev = 2, range = 0.3, protect = 4;
    const double onset = 0.184 * std::pow(2.0, protect);
    constexpr int w = 64, h = 64;
    constexpr size_t n = size_t(w) * h * 3;
    try {
        Context ctx(true);
        {   // Boost and its buffers are destroyed before the validation check
            otaru::Boost boost(ctx);
            Buffer stage(ctx, n * sizeof(float)), buf(ctx, n * sizeof(float), Memory::Device);
            for (double delta : {1.5e-2, 1e-3, 1e-5}) {
                const double m = float(onset * (1 + delta));
                // even indices ramp over [0, m], odd ones over [onset - (m - onset), m]; both end exactly at m
                const double lo = onset - (m - onset);
                std::vector<float> x(n);
                for (size_t i = 0; i < n; ++i) {
                    const double f = double(i / 2) / double(n / 2 - 1);
                    x[i] = float(i % 2 ? lo + (m - lo) * f : m * f);
                }
                const otaru::BoostCurve b = otaru::boost_curve(ev, range, protect, m);
                CHECK(b.kind == otaru::BoostCurve::Kind::Curve);
                std::vector<double> ref(n);
                for (size_t i = 0; i < n; ++i) {
                    const double xi = x[i], dx = (xi - b.x0r) * b.inv_m;
                    ref[i] = xi <= b.x0r ? xi : xi + b.scale * (std::exp(b.a * dx) - b.a * dx - 1.0);
                }

                std::memcpy(stage.data(), x.data(), n * sizeof(float));
                otaru::gpu::copy_buffer(ctx, stage, buf, n * sizeof(float));
                boost.apply(buf, w, h, ev, range, protect);
                otaru::gpu::copy_buffer(ctx, buf, stage, n * sizeof(float));
                const auto* out = static_cast<const float*>(stage.data());
                double worst = -1, peak = 0;
                size_t at = 0, nonfinite = 0;
                for (size_t k = 0; k < n; ++k) {
                    if (!std::isfinite(out[k])) ++nonfinite;
                    const double d = std::abs(double(out[k]) - ref[k]);
                    if (!std::isnan(worst) && !(d <= worst)) {   // a NaN difference sticks as the worst
                        worst = d;
                        at = k;
                    }
                    peak = std::max(peak, std::abs(ref[k]));
                }
                std::printf("near_onset max = onset * (1 + %g) = %.9g (t = a (1 - x0) = %.3e): max |d| = %.3e = %.3e of "
                            "peak %.6g (tol 1e-05) at index %zu: in %.9g ours %.9g ref %.17g; non-finite %zu\n",
                            delta, m, b.a * (1 - b.x0r / m), worst, worst / peak, peak, at, double(x[at]),
                            double(out[at]), ref[at], nonfinite);
                CHECK_EQ(nonfinite, size_t(0));
                CHECK(worst <= 1e-5 * peak);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: test_boost <units_root> | near_onset\n";
        return 1;
    }
    if (std::string(argv[1]) == "near_onset") return near_onset();
    try {
        Context ctx(true);
        {   // Boost and its buffers are destroyed before the validation check
            std::map<int, fs::path> dirs;   // by unit number
            for (const auto& e : fs::directory_iterator(argv[1])) {
                const auto u8 = e.path().filename().u8string();
                const std::string name(u8.begin(), u8.end());
                if (e.is_directory() && name.rfind("boost_", 0) == 0) dirs[std::stoi(name.substr(6))] = e.path();
            }
            CHECK(!dirs.empty());
            otaru::Boost boost(ctx);
            for (const auto& [num, dir] : dirs) {
                std::ifstream f(dir / "params.json");
                const auto j = nlohmann::json::parse(f);
                const auto in = otaru::read_npy(dir / "in.npy");
                const auto ref = otaru::read_npy(dir / "ref.npy");
                CHECK(in.shape.size() == 3 && in.shape[2] == 3 && ref.shape == in.shape);
                if (in.shape.size() != 3 || in.shape[2] != 3 || ref.shape != in.shape) continue;
                const int h = int(in.shape[0]), w = int(in.shape[1]);
                const size_t n = in.size();

                const std::vector<float> x(in.data.begin(), in.data.end());
                Buffer stage(ctx, n * sizeof(float)), buf(ctx, n * sizeof(float), Memory::Device);
                std::memcpy(stage.data(), x.data(), n * sizeof(float));
                otaru::gpu::copy_buffer(ctx, stage, buf, n * sizeof(float));
                boost.apply(buf, w, h, j.at("boost_ev").get<double>(), j.at("boost_range").get<double>(),
                            j.at("protect_ev").get<double>());
                otaru::gpu::copy_buffer(ctx, buf, stage, n * sizeof(float));
                const auto* out = static_cast<const float*>(stage.data());

                double worst = -1, peak = 0;
                size_t at = 0, nonfinite = 0, unequal = 0;
                bool copy = true, zero = true;
                for (size_t k = 0; k < n; ++k) {
                    if (!std::isfinite(out[k])) ++nonfinite;
                    if (double(out[k]) != ref.data[k]) ++unequal;
                    copy = copy && ref.data[k] == double(x[k]);
                    zero = zero && ref.data[k] == 0;
                    const double d = std::abs(double(out[k]) - ref.data[k]);
                    if (!std::isnan(worst) && !(d <= worst)) {   // a NaN difference sticks as the worst
                        worst = d;
                        at = k;
                    }
                    peak = std::max(peak, std::abs(ref.data[k]));
                }
                const bool exact = copy || zero;
                const size_t c = at % 3, xx = at / 3 % size_t(w), y = at / 3 / size_t(w);
                std::printf("boost_%d %s %dx%d (ev %g, range %g, protect %g)%s: max |d| = %.3e = %.3e of peak %.6g "
                            "(tol 1e-05) at (y, x, c) = (%zu, %zu, %zu) ours %.9g ref %.17g; unequal %zu; non-finite %zu\n",
                            num, j.at("image").get<std::string>().c_str(), w, h, j.at("boost_ev").get<double>(),
                            j.at("boost_range").get<double>(), j.at("protect_ev").get<double>(),
                            exact ? (copy ? " [copy: bit-exact]" : " [zero: bit-exact]") : "", worst,
                            peak > 0 ? worst / peak : worst, peak, y, xx, c, double(out[at]), ref.data[at], unequal,
                            nonfinite);
                CHECK_EQ(nonfinite, size_t(0));
                CHECK(worst <= 1e-5 * peak);
                if (exact) CHECK_EQ(unequal, size_t(0));
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
