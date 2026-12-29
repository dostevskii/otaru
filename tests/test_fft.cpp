// test_fft basic | <units_root>
// basic: fft_size (1, 7, 4698, 6106, 4096 -> 1, 8, 4800, 6144, 4096: the smallest 2^a 3^b 5^c >= n; 0 and 2^30 + 1
// throw), and std::invalid_argument from Fft2d::forward / inverse for sizes that are not 2^a 3^b 5^c >= 1 (7, 14) and
// for a buffer smaller than nx*ny complex64.
// basic, the transposed path (plan 23 task 4): forward_t / inverse_t throw like forward / inverse; on a uniform complex
// grid per shape, forward_t against forward (transposed back) and inverse_t(forward_t(x)) against x, each within 1e-5 of
// the peak, and the dispatch count of each pass pins the path: one fft_line dispatch for a line <= line_max(), the
// per-stage fallback (one dispatch per radix) for a longer one (6250 = 2 5^5 > 6144, either axis), none for a length-1
// axis, plus the transpose. line_max() is 6144 when the device's shared memory holds 48 KiB.
// <units_root>: otaru::Fft2d on every fft_<n> folder of tools/oracle/dump_spatial_units.py (uniform complex in [-1, 1],
// (ny, nx, 2) = (re, im)). Prints each folder's forward error max |ours - ref| / max |ref| against numpy.fft.fft2 in
// float64 and round-trip error max |inverse(forward(x)) - x| / max |x| (|.| the complex modulus), each with its (y, x)
// and both values, and the same for forward_t (transposed back) and inverse_t(forward_t(x)); fails above 1e-5 of any,
// on any non-finite output, on a Vulkan validation error, or when no folder is found.
#include "check.hpp"
#include "engine/fft.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using otaru::gpu::Buffer;
using otaru::gpu::Context;
using otaru::gpu::Memory;

namespace {

template <class F>
bool throws_invalid(F f) {
    try {
        f();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

void basic(Context& ctx) {
    for (const auto& [n, want] : {std::pair{1, 1}, {7, 8}, {4698, 4800}, {6106, 6144}, {4096, 4096}})
        CHECK_EQ(otaru::fft_size(n), want);
    CHECK(throws_invalid([] { otaru::fft_size(0); }));
    CHECK(throws_invalid([] { otaru::fft_size((1 << 30) + 1); }));
    otaru::Fft2d fft(ctx);
    Buffer buf(ctx, 64 * 2 * sizeof(float), Memory::Device);   // 64 complex64
    // {nx, ny}: not 2^a 3^b 5^c >= 1 (all fit the buffer), then {16, 8} = 128 complex > 64
    const int bad[][2] = {{7, 4}, {4, 7}, {14, 1}, {1, 14}, {0, 4}, {4, 0}, {-4, 4}, {16, 8}};
    for (const auto& s : bad) {
        CHECK(throws_invalid([&] { fft.forward(buf, s[0], s[1]); }));
        CHECK(throws_invalid([&] { fft.inverse(buf, s[0], s[1]); }));
        CHECK(throws_invalid([&] { fft.forward_t(buf, s[0], s[1]); }));
        CHECK(throws_invalid([&] { fft.inverse_t(buf, s[0], s[1]); }));
    }
}

// Prints max |ours - ref| / max |ref| over the complex values (re, im interleaved) of an nx-wide grid with its (y, x),
// both values and the non-finite count of ours; checks it against 1e-5.
void compare(const std::string& label, const std::vector<float>& ours, const std::vector<double>& ref, int nx) {
    double worst = -1, peak = 0;
    size_t at = 0, nonfinite = 0;
    for (size_t k = 0; k < ref.size() / 2; ++k) {
        const double re = ours[2 * k], im = ours[2 * k + 1];
        if (!std::isfinite(re) || !std::isfinite(im)) ++nonfinite;
        const double d = std::hypot(re - ref[2 * k], im - ref[2 * k + 1]);
        if (!std::isnan(worst) && !(d <= worst)) {   // a NaN difference sticks as the worst
            worst = d;
            at = k;
        }
        peak = std::max(peak, std::hypot(ref[2 * k], ref[2 * k + 1]));
    }
    std::printf("%s: max |d| = %.3e = %.3e of peak %.6g (tol 1e-05) at (y, x) = (%zu, %zu) ours (%.9g, %.9g) "
                "ref (%.17g, %.17g); non-finite %zu\n",
                label.c_str(), worst, worst / peak, peak, at / size_t(nx), at % size_t(nx), double(ours[2 * at]),
                double(ours[2 * at + 1]), ref[2 * at], ref[2 * at + 1], nonfinite);
    CHECK_EQ(nonfinite, size_t(0));
    CHECK(worst <= 1e-5 * peak);
}

// The natural ny x nx layout of a transposed (nx rows of ny) complex grid.
std::vector<float> untranspose(const std::vector<float>& t, int nx, int ny) {
    std::vector<float> out(t.size());
    for (size_t y = 0; y < size_t(ny); ++y)
        for (size_t x = 0; x < size_t(nx); ++x)
            for (size_t c = 0; c < 2; ++c) out[2 * (y * nx + x) + c] = t[2 * (x * ny + y) + c];
    return out;
}

// x into buf, f(buf), buf out (complex64 interleaved).
template <class F>
std::vector<float> on_gpu(Context& ctx, Buffer& buf, const std::vector<float>& x, F f) {
    const size_t bytes = x.size() * sizeof(float);
    Buffer stage(ctx, bytes);
    std::memcpy(stage.data(), x.data(), bytes);
    otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
    f();
    otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
    const auto* p = static_cast<const float*>(stage.data());
    return {p, p + x.size()};
}

// The transposed path against the natural one, its round trip, and the dispatches of each shape's passes.
void transposed(Context& ctx) {
    otaru::Fft2d fft(ctx);
    CHECK_EQ(fft.line_max(), ctx.max_compute_shared_memory() >= 6144 * 8 && ctx.max_compute_invocations() >= 512 &&
                                     ctx.max_compute_size_x() >= 512
                                 ? 6144
                                 : 0);
    std::printf("line_max %d (device shared memory %u B)\n", fft.line_max(), ctx.max_compute_shared_memory());
    const auto pass = [&](int n) {   // dispatches of one row pass of length n
        int r = 0;
        for (int m = n; m > 1; ++r) m /= m % 5 == 0 ? 5 : m % 3 == 0 ? 3 : 2;
        return r == 0 ? 0 : n <= fft.line_max() ? 1 : r;
    };
    // {nx, ny}: lines per workgroup > 1 with a partial last group; the longest line; a length-1 axis; the fallback on
    // the rows, then on the columns (6250 = 2 5^5 > 6144)
    const int shapes[][2] = {{360, 240}, {6144, 3}, {1, 30}, {30, 1}, {6250, 8}, {8, 6250}};
    uint32_t seed = 12345;
    for (const auto& [nx, ny] : shapes) {
        std::vector<float> x(size_t(nx) * size_t(ny) * 2);
        for (float& v : x) v = float((seed = seed * 1664525u + 1013904223u) >> 8) / float(1 << 23) - 1.0f;
        Buffer buf(ctx, x.size() * sizeof(float), Memory::Device);
        const auto natural = on_gpu(ctx, buf, x, [&] { fft.forward(buf, nx, ny); });
        const std::vector<double> ref(natural.begin(), natural.end());
        ctx.flush();
        const uint64_t d0 = ctx.counters().dispatches;
        const auto t = on_gpu(ctx, buf, x, [&] { fft.forward_t(buf, nx, ny); });
        const uint64_t d1 = ctx.counters().dispatches;
        const auto back = on_gpu(ctx, buf, t, [&] { fft.inverse_t(buf, nx, ny); });
        const uint64_t d2 = ctx.counters().dispatches;
        const std::string name = "transposed " + std::to_string(ny) + "x" + std::to_string(nx);
        compare(name + " forward_t vs forward", untranspose(t, nx, ny), ref, nx);
        compare(name + " round trip", back, std::vector<double>(x.begin(), x.end()), nx);
        const uint64_t want = uint64_t(pass(nx) + pass(ny) + 1);
        std::printf("%s: dispatches forward_t %llu inverse_t %llu (want %llu)\n", name.c_str(),
                    (unsigned long long)(d1 - d0), (unsigned long long)(d2 - d1), (unsigned long long)want);
        CHECK_EQ(d1 - d0, want);
        CHECK_EQ(d2 - d1, want);
    }
}

void units(Context& ctx, const fs::path& root) {
    std::map<int, fs::path> dirs;   // by unit number
    for (const auto& e : fs::directory_iterator(root)) {
        const auto u8 = e.path().filename().u8string();
        const std::string name(u8.begin(), u8.end());
        if (e.is_directory() && name.rfind("fft_", 0) == 0) dirs[std::stoi(name.substr(4))] = e.path();
    }
    CHECK(!dirs.empty());
    otaru::Fft2d fft(ctx);
    for (const auto& [num, dir] : dirs) {
        const auto in = otaru::read_npy(dir / "in.npy");
        const auto ref = otaru::read_npy(dir / "ref.npy");
        CHECK(in.shape.size() == 3 && in.shape[2] == 2 && ref.shape == in.shape);
        if (in.shape.size() != 3 || in.shape[2] != 2 || ref.shape != in.shape) continue;
        const int ny = int(in.shape[0]), nx = int(in.shape[1]);
        const size_t n = in.size(), bytes = n * sizeof(float);

        const std::vector<float> x(in.data.begin(), in.data.end());
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        std::memcpy(stage.data(), x.data(), bytes);
        otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
        fft.forward(buf, nx, ny);
        otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
        auto out = static_cast<const float*>(stage.data());   // taken after each copy: copies are only recorded until data()
        const std::vector<float> f(out, out + n);
        fft.inverse(buf, nx, ny);
        otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
        out = static_cast<const float*>(stage.data());
        const std::vector<float> back(out, out + n);

        const std::string name = "fft_" + std::to_string(num) + " " + std::to_string(ny) + "x" + std::to_string(nx);
        compare(name + " forward", f, ref.data, nx);
        compare(name + " round trip", back, in.data, nx);
        const auto t = on_gpu(ctx, buf, x, [&] { fft.forward_t(buf, nx, ny); });
        compare(name + " forward_t", untranspose(t, nx, ny), ref.data, nx);
        compare(name + " round trip _t", on_gpu(ctx, buf, t, [&] { fft.inverse_t(buf, nx, ny); }), in.data, nx);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: test_fft basic | <units_root>\n";
        return 1;
    }
    try {
        Context ctx(true);
        if (std::string(argv[1]) == "basic") {
            basic(ctx);
            transposed(ctx);
        } else units(ctx, argv[1]);   // Fft2d and buffers are destroyed before the validation check
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
