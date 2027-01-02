// test_blur basic | gauss <units_root> | expo <units_root>
// basic: fir_kernel and iir_cascade on the CPU (research C.2, C.3, G.2), Blur::axpby on a small buffer.
// gauss / expo: Blur on every <kind>_<n> folder of tools/oracle/dump_spatial_units.py against spektrafilm's float64
// ref.npy. Prints each folder's max |d| relative to max |ref|, its (y, x, c) and both values; fails above the folder's
// tolerance (by the largest sigma: all < 3 -> 2e-6, < 20 -> 1e-5, < 100 -> 5e-5, else 2e-4), on any non-finite output,
// on a Vulkan validation error, or when no folder is found.
#include "check.hpp"
#include "engine/blur.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"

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
using otaru::Vec3;
using otaru::gpu::Buffer;
using otaru::gpu::Context;
using otaru::gpu::Memory;

namespace {

void upload(Context& ctx, Buffer& dst, const std::vector<float>& v) {
    Buffer stage(ctx, v.size() * sizeof(float));
    std::memcpy(stage.data(), v.data(), v.size() * sizeof(float));
    otaru::gpu::copy_buffer(ctx, stage, dst, v.size() * sizeof(float));
}

std::vector<float> download(Context& ctx, Buffer& src, size_t n) {
    Buffer stage(ctx, n * sizeof(float));
    otaru::gpu::copy_buffer(ctx, src, stage, n * sizeof(float));
    const auto* p = static_cast<const float*>(stage.data());
    return std::vector<float>(p, p + n);
}

void basic(Context& ctx) {
    // research C.3 written out here, independently of blur.cpp
    for (double s : {3.0, 7.9, 67.3}) {
        const double q = 0.98711 * s - 0.96330, q2 = q * q, q3 = q2 * q;
        const double b0 = 1.57825 + 2.44413 * q + 1.4281 * q2 + 0.422205 * q3;
        const double b1 = 2.44413 * q + 2.85619 * q2 + 1.26661 * q3, b2 = -(1.4281 * q2 + 1.26661 * q3);
        const double b3 = 0.422205 * q3;
        const double B = 1.0 - (b1 + b2 + b3) / b0, B1 = b1 / b0, B2 = b2 / b0;
        const otaru::IirCascade c = otaru::iir_cascade(s);
        CHECK_NEAR((1 - c.p) * (1 - c.c1 - c.c2), B, 1e-12);
        CHECK_NEAR(c.c2 - c.p * c.c1, B2, 1e-12);
        CHECK_NEAR(c.p + c.c1, B1, 1e-12);   // with the two above: the whole factorisation (research G.2)
    }
    CHECK_EQ(otaru::fir_kernel(2.999).size(), size_t(19));
    CHECK(otaru::fir_kernel(0.1) == std::vector<double>{1.0});
    for (double s : {0.2, 0.7, 1.7, 2.4, 2.999}) {
        double sum = 0;
        for (double v : otaru::fir_kernel(s)) sum += v;
        CHECK_NEAR(sum, 1.0, 1e-15);
    }

    const int w = 5, h = 3;
    const size_t n = size_t(w) * h * 3;
    std::vector<float> x(n), y(n);
    for (size_t i = 0; i < n; ++i) {
        x[i] = float(0.37 * double(i) - 2.1);
        y[i] = float(1.0 + 0.11 * double(i * i));
    }
    const Vec3 a{0.1633, -1.5, 2.0}, b{0.6496, 0.25, -3.0};
    {
        otaru::Blur blur(ctx);
        Buffer bx(ctx, n * sizeof(float), Memory::Device), by(ctx, n * sizeof(float), Memory::Device),
            bz(ctx, n * sizeof(float), Memory::Device);
        upload(ctx, bx, x);
        upload(ctx, by, y);
        blur.axpby(bx, by, bz, w, h, a, b);
        const std::vector<float> z = download(ctx, bz, n);
        blur.axpby(bx, by, bx, w, h, a, b);   // out aliases x
        const std::vector<float> zx = download(ctx, bx, n);
        size_t bad = 0, bad_alias = 0;
        for (size_t i = 0; i < n; ++i) {
            const double ax = double(float(a[i % 3])) * x[i], by_ = double(float(b[i % 3])) * y[i];
            const double tol = 1e-6 * (std::abs(ax) + std::abs(by_));
            if (!(std::abs(z[i] - (ax + by_)) <= tol)) ++bad;
            if (!(std::abs(zx[i] - (ax + by_)) <= tol)) ++bad_alias;
        }
        CHECK_EQ(bad, size_t(0));
        CHECK_EQ(bad_alias, size_t(0));
        // plan 18 task 4: a channel with sigma < 0 is not touched (out keeps y there), sigma 0 copies x, others blur
        upload(ctx, bz, y);
        blur.gaussian(bx, bz, w, h, {-1, 0, 3.5});
        const std::vector<float> g = download(ctx, bz, n), xa = download(ctx, bx, n);
        size_t kept = 0, copied = 0;
        for (size_t i = 0; i < n; i += 3) kept += g[i] == y[i], copied += g[i + 1] == xa[i + 1];
        CHECK_EQ(kept, n / 3);
        CHECK_EQ(copied, n / 3);
    }
    {   // gaussian_add with its blend, and 1 or 2 channels in memory: the same bits as the plain passes
        const int W = 131, H = 77;
        const size_t N = size_t(W) * H, bytes = N * 3 * sizeof(float);
        std::vector<float> v(N * 3), u(N * 3);
        for (size_t i = 0; i < N * 3; ++i) v[i] = float((i * 7919) % 1009) / 1009.0f, u[i] = float((i * 104729) % 997) / 997.0f;
        otaru::Blur blur(ctx);
        Buffer in(ctx, bytes, Memory::Device), with(ctx, bytes, Memory::Device), sum(ctx, bytes, Memory::Device), work(ctx, bytes, Memory::Device);
        upload(ctx, with, u);
        for (const Vec3& s2 : {Vec3{4, 9, 20}, Vec3{1, 4, 9}}) {
            const Vec3 s1{3.5, 6, 11}, one{1, 1, 1}, w1{0.3, 0.3, 0.3}, w2{0.7, 0.7, 0.7};
            upload(ctx, in, v);
            blur.gaussian(in, work, W, H, s1);
            blur.axpby(work, work, sum, W, H, w1, {0, 0, 0});
            blur.gaussian(in, work, W, H, s2);
            blur.axpby(sum, work, sum, W, H, one, w2);
            blur.axpby(with, sum, sum, W, H, a, b);
            const std::vector<float> want = download(ctx, sum, N * 3);
            const otaru::Blur::Blend mix{with, a, b};
            blur.gaussian_add(in, sum, work, W, H, s1, 0.3, true);
            blur.gaussian_add(in, sum, work, W, H, s2, 0.7, false, &mix);
            CHECK(download(ctx, sum, N * 3) == want);
        }
        const Vec3 s{8, 8, 8};
        upload(ctx, in, v);
        blur.gaussian(in, sum, W, H, s);
        const std::vector<float> want = download(ctx, sum, N * 3);
        for (size_t nc : {size_t(1), size_t(2)}) {
            std::vector<float> t(N * 3, 0.0f);
            for (size_t i = 0; i < N; ++i)
                for (size_t c = 0; c < nc; ++c) t[i * nc + c] = v[i * 3 + c];
            upload(ctx, in, t);
            blur.gaussian(in, sum, W, H, s, int(nc));
            const std::vector<float> got = download(ctx, sum, N * 3);
            size_t bad = 0;
            for (size_t i = 0; i < N; ++i)
                for (size_t c = 0; c < nc; ++c) bad += got[i * nc + c] != want[i * 3 + c];
            CHECK_EQ(bad, size_t(0));
        }
    }
}

constexpr double kExpFit[3][2] = {{0.1633, 0.5360}, {0.6496, 1.5236}, {0.1870, 2.7684}};   // research C.4

void units(Context& ctx, const std::string& kind, const fs::path& root) {
    std::map<int, fs::path> dirs;   // by unit number
    for (const auto& e : fs::directory_iterator(root)) {
        const auto u8 = e.path().filename().u8string();
        const std::string name(u8.begin(), u8.end());
        if (e.is_directory() && name.size() > kind.size() + 1 && name.rfind(kind + "_", 0) == 0)
            dirs[std::stoi(name.substr(kind.size() + 1))] = e.path();
    }
    CHECK(!dirs.empty());
    double worst_ratio = 0;
    std::string worst_name;
    otaru::Blur blur(ctx);
    for (const auto& [num, dir] : dirs) {
        const std::string name = kind + "_" + std::to_string(num);
        std::ifstream f(dir / "params.json");
        const auto j = nlohmann::json::parse(f);
        const auto in = otaru::read_npy(dir / "in.npy");
        const auto ref = otaru::read_npy(dir / "ref.npy");
        CHECK(in.shape.size() == 3 && in.shape[2] == 3 && ref.shape == in.shape);
        if (in.shape.size() != 3 || in.shape[2] != 3 || ref.shape != in.shape) continue;
        const int h = int(in.shape[0]), w = int(in.shape[1]);
        const auto par = j.at(kind == "gauss" ? "sigma" : "lambda").get<std::vector<double>>();
        CHECK_EQ(par.size(), size_t(3));
        if (par.size() != 3) continue;
        const Vec3 v{par[0], par[1], par[2]};
        std::vector<double> sigmas(par);
        if (kind == "expo") {
            sigmas.clear();
            for (const auto& [amp, ratio] : kExpFit)
                for (double l : par) sigmas.push_back(ratio * l);
        }
        const double max_sigma = *std::max_element(sigmas.begin(), sigmas.end());
        // >= 100 -> 2e-4: ruling P3-R9, float32 limit of the exact cascade (numpy float32 1.50e-4 on gauss_32, sigma 137)
        const double tol = max_sigma < 3 ? 2e-6 : max_sigma < 20 ? 1e-5 : max_sigma < 100 ? 5e-5 : 2e-4;

        Buffer bin(ctx, in.size() * sizeof(float), Memory::Device), bout(ctx, in.size() * sizeof(float), Memory::Device);
        upload(ctx, bin, std::vector<float>(in.data.begin(), in.data.end()));
        if (kind == "gauss") blur.gaussian(bin, bout, w, h, v);
        else blur.exponential(bin, bout, w, h, v);
        const std::vector<float> out = download(ctx, bout, in.size());

        double worst = -1, peak = 0;
        size_t at = 0, nonfinite = 0;
        for (size_t k = 0; k < ref.size(); ++k) {
            if (!std::isfinite(out[k])) ++nonfinite;
            const double d = std::abs(double(out[k]) - ref.data[k]);
            if (!std::isnan(worst) && !(d <= worst)) {   // a NaN difference sticks as the worst
                worst = d;
                at = k;
            }
            peak = std::max(peak, std::abs(ref.data[k]));
        }
        const size_t c = at % 3, x = at / 3 % size_t(w), y = at / 3 / size_t(w);
        const double rel = worst / peak;
        std::printf("%s %s %dx%d %s (%g, %g, %g): max |d| = %.3e = %.3e of peak %.6g (tol %.0e) at (y, x, c) = "
                    "(%zu, %zu, %zu) ours %.9g ref %.17g; non-finite %zu\n",
                    name.c_str(), j.at("image").get<std::string>().c_str(), w, h,
                    kind == "gauss" ? "sigma" : "lambda", v[0], v[1], v[2], worst, rel, peak, tol, y, x, c,
                    double(out[at]), ref.data[at], nonfinite);
        CHECK_EQ(nonfinite, size_t(0));
        CHECK(worst <= tol * peak);
        if (!(rel / tol <= worst_ratio)) {
            worst_ratio = rel / tol;
            worst_name = name;
        }
    }
    std::printf("%s: %zu units, worst error / tolerance = %.3g (%s)\n", kind.c_str(), dirs.size(), worst_ratio,
                worst_name.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (!(mode == "basic" && argc == 2) && !((mode == "gauss" || mode == "expo") && argc == 3)) {
        std::cerr << "usage: test_blur basic | gauss <units_root> | expo <units_root>\n";
        return 1;
    }
    try {
        Context ctx(true);
        if (mode == "basic") basic(ctx);
        else units(ctx, mode, argv[2]);
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
