// test_fft basic | <units_root>
// basic: fft_size (1, 7, 4698, 6106, 4096 -> 1, 8, 4800, 6144, 4096: the smallest 2^a 3^b 5^c >= n; 0 and 2^30 + 1
// throw), and std::invalid_argument from Fft2d::forward / inverse for sizes that are not 2^a 3^b 5^c >= 1 (7, 14) and
// for a buffer smaller than nx*ny complex64.
// basic, lines (the mist's): throws for a length that is not 2^a 3^b 5^c >= 2, a count below 1 and a small buffer. Uniform
// complex rows per length (even, odd, the longest shared-memory line, and longer ones, even and odd, that take the per-stage
// fallback a band of rows at a time, two bands): the first row, the first of the last band and the last row against the
// DFT in double, the round trip of all, each within 1e-5 of the peak; the dispatch count pins the path (one fft_line
// dispatch for n <= line_max(), else one per radix and band). line_max() is 6144 when the device's shared memory holds 48 KiB.
// <units_root>: otaru::Fft2d on every fft_<n> folder of tools/oracle/dump_spatial_units.py (uniform complex in [-1, 1],
// (ny, nx, 2) = (re, im)). Prints each folder's forward error max |ours - ref| / max |ref| against numpy.fft.fft2 in
// float64 and round-trip error max |inverse(forward(x)) - x| / max |x| (|.| the complex modulus), each with its (y, x)
// and both values, and the same for lines along x, then along y (transposed on the CPU between); fails above 1e-5 of any,
// on any non-finite output, on a Vulkan validation error, or when no folder is found.
#include "check.hpp"
#include "engine/fft.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <numbers>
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
    }
    const int bad_lines[][2] = {{7, 4}, {14, 1}, {1, 4}, {0, 4}, {-4, 4}, {4, 0}, {16, 8}};   // {n, count}
    for (const auto& s : bad_lines) CHECK(throws_invalid([&] { fft.lines(buf, s[0], s[1], false); }));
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

// The ny x nx transpose of nx rows of ny complex values.
std::vector<float> transpose(const std::vector<float>& t, int nx, int ny) {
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

// Fft2d::lines against the DFT in double, its round trip, and its dispatches.
void lines(Context& ctx) {
    otaru::Fft2d fft(ctx);
    CHECK_EQ(fft.line_max(), ctx.max_compute_shared_memory() >= 6144 * 8 && ctx.max_compute_invocations() >= 512 &&
                                     ctx.max_compute_size_x() >= 512
                                 ? 6144
                                 : 0);
    std::printf("line_max %d (device shared memory %u B)\n", fft.line_max(), ctx.max_compute_shared_memory());
    uint32_t seed = 12345;
    // up to 6144 = the longest shared-memory line: several rows a workgroup and a partial last group; 6250 = 2 5^5 and
    // 10935 = 3^7 5: the fallback
    for (const int n : {2, 45, 360, 375, 6144, 6250, 10935}) {
        const bool line = n <= fft.line_max();
        const int band = otaru::Fft2d::band_rows(n), count = line ? 6144 / n * 2 + 1 : band + 3, bands = line ? 1 : 2;
        std::vector<float> x(size_t(n) * size_t(count) * 2);
        for (float& v : x) v = float((seed = seed * 1664525u + 1013904223u) >> 8) / float(1 << 23) - 1.0f;
        Buffer buf(ctx, x.size() * sizeof(float), Memory::Device);
        ctx.flush();
        const uint64_t d0 = ctx.counters().dispatches;
        const auto f = on_gpu(ctx, buf, x, [&] { fft.lines(buf, n, count, false); });
        const uint64_t d1 = ctx.counters().dispatches;
        const auto back = on_gpu(ctx, buf, f, [&] { fft.lines(buf, n, count, true, float(1.0 / n)); });
        const uint64_t d2 = ctx.counters().dispatches;
        const std::string name = "lines " + std::to_string(count) + " of " + std::to_string(n);
        std::vector<std::complex<double>> root(static_cast<size_t>(n));   // exp(-2 pi i k / n)
        for (int k = 0; k < n; ++k) root[size_t(k)] = std::polar(1.0, -2.0 * std::numbers::pi * k / n);
        for (const int y : {0, line ? count / 2 : band, count - 1}) {
            const size_t at = size_t(y) * size_t(n) * 2;
            std::vector<double> ref(size_t(n) * 2);
            for (int k = 0; k < n; ++k) {
                std::complex<double> sum = 0;
                for (int j = 0, w = 0; j < n; ++j, w = (w + k) % n)
                    sum += std::complex<double>(x[at + 2 * size_t(j)], x[at + 2 * size_t(j) + 1]) * root[size_t(w)];
                ref[2 * size_t(k)] = sum.real(), ref[2 * size_t(k) + 1] = sum.imag();
            }
            compare(name + " row " + std::to_string(y), {f.begin() + ptrdiff_t(at), f.begin() + ptrdiff_t(at) + 2 * n}, ref, n);
        }
        compare(name + " round trip", back, std::vector<double>(x.begin(), x.end()), n);
        int radices = 0;
        for (int m = n; m > 1; ++radices) m /= m % 5 == 0 ? 5 : m % 3 == 0 ? 3 : 2;
        const uint64_t want = line ? 1 : uint64_t(radices * bands);
        std::printf("%s: dispatches forward %llu inverse %llu (want %llu)\n", name.c_str(), (unsigned long long)(d1 - d0),
                    (unsigned long long)(d2 - d1), (unsigned long long)want);
        CHECK_EQ(d1 - d0, want);
        CHECK_EQ(d2 - d1, want);
        CHECK(fft.scratch_bytes() <= otaru::Fft2d::kBand);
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
        if (nx < 2 || ny < 2) continue;   // lines are of 2 and up
        // the rows, then the columns as rows, each with its half of the inverse's scale
        const auto by_lines = [&](const std::vector<float>& v, bool inverse) {
            const auto rows = on_gpu(ctx, buf, v, [&] { fft.lines(buf, nx, ny, inverse, inverse ? 1.0f / float(nx) : 1.0f); });
            return transpose(on_gpu(ctx, buf, transpose(rows, ny, nx), [&] { fft.lines(buf, ny, nx, inverse, inverse ? 1.0f / float(ny) : 1.0f); }), nx, ny);
        };
        const auto t = by_lines(x, false);
        compare(name + " by lines", t, ref.data, nx);
        compare(name + " round trip by lines", by_lines(t, true), in.data, nx);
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
            lines(ctx);
        } else units(ctx, argv[1]);   // Fft2d and buffers are destroyed before the validation check
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
