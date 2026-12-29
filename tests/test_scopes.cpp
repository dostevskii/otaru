// scopes (P8-R15): the scopes pass on the GPU without a window. Synthetic Encoded pictures (float H*W*3 in a Device
// buffer, as the engine's output()) are counted and the counts read back against the layout display/scopes.hpp states.
// At the end the validation layer has seen no error, and three timing medians are printed (a record, no verdict).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "app/scopes.hpp"
#include "check.hpp"
#include "display/scopes.hpp"

using namespace otaru;
using namespace otaru::display;

namespace {

using Counts = std::vector<uint32_t>;

std::unique_ptr<gpu::Buffer> upload(gpu::Context& ctx, const std::vector<float>& px) {
    const VkDeviceSize bytes = px.size() * sizeof(float);
    gpu::Buffer host(ctx, bytes, gpu::Memory::Host);
    std::memcpy(host.data(), px.data(), bytes);
    auto dev = std::make_unique<gpu::Buffer>(ctx, bytes, gpu::Memory::Device);
    gpu::copy_buffer(ctx, host, *dev, bytes);
    ctx.flush();   // before the staging buffer goes
    return dev;
}

std::vector<float> solid(int w, int h, float r, float g, float b) {
    std::vector<float> px;
    px.reserve(size_t(w) * h * 3);
    for (int i = 0; i < w * h; ++i) px.insert(px.end(), {r, g, b});
    return px;
}

Counts count(Scopes& s, const gpu::Buffer& src, int w, int h, ScopePass p) {
    s.count(src, w, h, p);
    const std::span<const uint32_t> c = s.counts();
    return {c.begin(), c.end()};
}

uint64_t sum(const Counts& c, size_t from, size_t n) {
    return std::accumulate(c.begin() + std::ptrdiff_t(from), c.begin() + std::ptrdiff_t(from + n), uint64_t(0));
}

constexpr size_t kPlane = size_t(kWaveLevels) * kWaveColumns;
size_t cell(int plane, int level, int column) {
    return (size_t(plane) * kWaveLevels + size_t(level)) * kWaveColumns + size_t(column);
}

void test_sizes() {
    CHECK_EQ(scope_stride(640, 480), 1);
    CHECK_EQ(scope_stride(641, 10), 2);
    CHECK_EQ(scope_stride(1281, 1), 3);
    CHECK_EQ(scope_stride(6000, 4000), 10);
    CHECK_EQ(scope_size(ScopePass::Histogram), size_t(1024));
    CHECK_EQ(scope_size(ScopePass::WaveLuma), size_t(32768));
    CHECK_EQ(scope_size(ScopePass::WaveRgb), size_t(98304));
    CHECK_EQ(scope_size(ScopePass::Vector), size_t(128 * 128));
    CHECK_EQ(scope_size(ScopePass::None), size_t(0));
}

// 64x48 pure red: R at the top bin, G and B at the bottom, Y at round(0.2126 x 255) = 54; the waveform's R plane at
// level 127 alone, G and B at 0, every fourth column (64 samples across 256 columns) holding the 48 of its column.
void test_red(gpu::Context& ctx, Scopes& s) {
    const int w = 64, h = 48, n = w * h;
    const auto src = upload(ctx, solid(w, h, 1, 0, 0));
    const Counts hist = count(s, *src, w, h, ScopePass::Histogram);
    CHECK_EQ(hist.size(), size_t(1024));
    size_t bad = 0;
    for (size_t i = 0; i < hist.size(); ++i) {
        const bool hit = i == 255 || i == 256 || i == 512 || i == 768 + 54;
        bad += hist[i] != (hit ? uint32_t(n) : 0u);
    }
    CHECK_EQ(bad, size_t(0));
    const Counts wave = count(s, *src, w, h, ScopePass::WaveRgb);
    CHECK_EQ(wave.size(), 3 * kPlane);
    bad = 0;
    for (int plane = 0; plane < 3; ++plane) {
        CHECK_EQ(sum(wave, size_t(plane) * kPlane, kPlane), uint64_t(n));
        for (int level = 0; level < kWaveLevels; ++level)
            for (int column = 0; column < kWaveColumns; ++column) {
                const bool hit = level == (plane == 0 ? 127 : 0) && column % 4 == 0;
                bad += wave[cell(plane, level, column)] != (hit ? uint32_t(h) : 0u);
            }
    }
    CHECK_EQ(bad, size_t(0));
}

// 1280x720, R = G = B = floor(x / 10) / 127: stride 2, 640 x 360 samples; the Luma waveform is the diagonal (column k
// at level floor(k / 2) alone).
void test_ramp(gpu::Context& ctx, Scopes& s) {
    const int w = 1280, h = 720;
    std::vector<float> px(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) px[(size_t(y) * w + x) * 3 + c] = float(x / 10) / 127.f;
    const auto src = upload(ctx, px);
    CHECK_EQ(scope_stride(w, h), 2);
    const Counts wave = count(s, *src, w, h, ScopePass::WaveLuma);
    CHECK_EQ(wave.size(), kPlane);
    CHECK_EQ(sum(wave, 0, kPlane), uint64_t(230400));
    size_t off = 0, empty = 0;
    for (int column = 0; column < kWaveColumns; ++column) {
        empty += wave[cell(0, column / 2, column)] == 0;
        for (int level = 0; level < kWaveLevels; ++level) off += level != column / 2 && wave[cell(0, level, column)] != 0;
    }
    CHECK_EQ(off, size_t(0));
    CHECK_EQ(empty, size_t(0));
}

// 100x50 of (0.2, 0.6, 0.8): R at level 25, G 76, B 102; bins 51, 153, 204 and the luma's.
void test_solid(gpu::Context& ctx, Scopes& s) {
    const int w = 100, h = 50, n = w * h;
    const auto src = upload(ctx, solid(w, h, 0.2f, 0.6f, 0.8f));
    const Counts wave = count(s, *src, w, h, ScopePass::WaveRgb);
    const int levels[] = {25, 76, 102};
    size_t off = 0;
    for (int plane = 0; plane < 3; ++plane) {
        CHECK_EQ(sum(wave, size_t(plane) * kPlane, kPlane), uint64_t(n));
        for (int level = 0; level < kWaveLevels; ++level)
            for (int column = 0; column < kWaveColumns; ++column)
                off += level != levels[plane] && wave[cell(plane, level, column)] != 0;
    }
    CHECK_EQ(off, size_t(0));
    const Counts hist = count(s, *src, w, h, ScopePass::Histogram);
    const double y = 0.2126 * 0.2 + 0.7152 * 0.6 + 0.0722 * 0.8;
    const size_t yb = size_t(std::floor(y * 255 + 0.5));
    CHECK_EQ(hist[51], uint32_t(n));
    CHECK_EQ(hist[256 + 153], uint32_t(n));
    CHECK_EQ(hist[512 + 204], uint32_t(n));
    CHECK_EQ(hist[768 + yb], uint32_t(n));
    for (int row = 0; row < 4; ++row) CHECK_EQ(sum(hist, size_t(row) * 256, 256), uint64_t(n));
}

void test_stride(gpu::Context& ctx, Scopes& s) {
    const auto src = upload(ctx, solid(1281, 1, 0.5f, 0.5f, 0.5f));
    CHECK_EQ(sum(count(s, *src, 1281, 1, ScopePass::Histogram), 0, 256), uint64_t(427));
}

// Out-of-range values and NaN land in a bin (the shader's min()s): every row and plane still sums to the samples;
// -1 counts in bin 0, 2 in bin 255.
void test_edges(gpu::Context& ctx, Scopes& s) {
    const int w = 37, h = 29, n = w * h;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float cycle[] = {-1.f, 2.f, nan, 0.5f, -1e30f, 1e30f, 0.f, 1.f, nan, -0.25f, 1.5f};
    std::vector<float> px(size_t(n) * 3);
    for (size_t i = 0; i < px.size(); ++i) px[i] = cycle[(i * 7) % std::size(cycle)];
    const auto src = upload(ctx, px);
    const Counts hist = count(s, *src, w, h, ScopePass::Histogram);
    for (int row = 0; row < 4; ++row) CHECK_EQ(sum(hist, size_t(row) * 256, 256), uint64_t(n));
    const Counts rgb = count(s, *src, w, h, ScopePass::WaveRgb);
    for (int plane = 0; plane < 3; ++plane) CHECK_EQ(sum(rgb, size_t(plane) * kPlane, kPlane), uint64_t(n));
    CHECK_EQ(sum(count(s, *src, w, h, ScopePass::WaveLuma), 0, kPlane), uint64_t(n));

    const auto low = upload(ctx, solid(w, h, -1, -1, -1)), high = upload(ctx, solid(w, h, 2, 2, 2));
    const Counts lo = count(s, *low, w, h, ScopePass::Histogram), hi = count(s, *high, w, h, ScopePass::Histogram);
    for (int row = 0; row < 4; ++row) {
        CHECK_EQ(lo[size_t(row) * 256], uint32_t(n));
        CHECK_EQ(hi[size_t(row) * 256 + 255], uint32_t(n));
    }
}

// The counts are cleared before each count: a histogram after a waveform is the histogram before it.
void test_reuse(gpu::Context& ctx, Scopes& s) {
    const int w = 333, h = 217;
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> px(size_t(w) * h * 3);
    for (float& v : px) v = uni(rng);
    const auto src = upload(ctx, px);
    const Counts first = count(s, *src, w, h, ScopePass::Histogram);
    (void)count(s, *src, w, h, ScopePass::WaveRgb);
    CHECK(count(s, *src, w, h, ScopePass::Histogram) == first);
}

// Plan 15 task 7 (P15-R9): the vectorscope's 128 x 128 chroma count against app::vector_bin, its CPU reference.
size_t vcell(int cb, int cr) { return size_t(cr) * kVecSide + size_t(cb); }
std::vector<float> rgb_of(const std::vector<std::array<float, 3>>& v) {
    std::vector<float> px;
    for (const auto& c : v) px.insert(px.end(), c.begin(), c.end());
    return px;
}

void test_vector(gpu::Context& ctx, Scopes& s) {
    // gray_center: every gray in bin (64, 64)
    {
        std::vector<std::array<float, 3>> v;
        for (int i = 0; i < 256; ++i) v.push_back({i / 255.f, i / 255.f, i / 255.f});
        const auto src = upload(ctx, rgb_of(v));
        const Counts c = count(s, *src, 16, 16, ScopePass::Vector);
        CHECK_EQ(c.size(), size_t(kVecSide) * kVecSide);
        CHECK_EQ(c[vcell(64, 64)], uint32_t(256));
        CHECK_EQ(sum(c, 0, c.size()), uint64_t(256));
    }
    // primaries: each lands in the bin vector_bin gives; the six are different; R is the clamped cr 127 at cb 49
    {
        const std::vector<std::array<float, 3>> v = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 1, 1}, {1, 0, 1}, {1, 1, 0}};
        std::vector<std::array<int, 2>> seen;
        for (const auto& c : v) {
            const auto src = upload(ctx, rgb_of({c}));
            const Counts k = count(s, *src, 1, 1, ScopePass::Vector);
            const std::array<int, 2> b = app::vector_bin(c);
            CHECK_EQ(k[vcell(b[0], b[1])], uint32_t(1));
            CHECK_EQ(sum(k, 0, k.size()), uint64_t(1));
            CHECK(std::find(seen.begin(), seen.end(), b) == seen.end());
            seen.push_back(b);
        }
        CHECK((app::vector_bin({1, 0, 0}) == std::array<int, 2>{49, 127}));
        CHECK((app::vector_bin({0, 0, 1}) == std::array<int, 2>{127, 58}));
        CHECK((app::vector_bin({0, 1, 0}) == std::array<int, 2>{14, 5}));
    }
    // clamp: -0.5, 1.7 and NaN count as clamped colours; every sample lands inside the 16384 counts
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const std::vector<std::array<float, 3>> v = {{-0.5f, 1.7f, -0.5f}, {1.7f, -0.5f, 1.7f}, {nan, 0.5f, nan}, {nan, nan, nan}};
        const auto src = upload(ctx, rgb_of(v));
        const Counts k = count(s, *src, 4, 1, ScopePass::Vector);
        CHECK_EQ(sum(k, 0, k.size()), uint64_t(4));
        for (const auto& c : v) {
            if (std::isnan(c[0]) || std::isnan(c[1]) || std::isnan(c[2])) continue;   // a GPU NaN clamp is its own
            const std::array<int, 2> b = app::vector_bin(c);
            CHECK(k[vcell(b[0], b[1])] >= 1u);
        }
    }
    // matches_cpu: 256 x 256 noise, stride 1 .. the samples are every pixel (scope_stride 1 up to 640)
    {
        const int w = 256, h = 256;
        std::mt19937 rng(21);
        std::uniform_real_distribution<float> uni(-0.05f, 1.05f);
        std::vector<float> px(size_t(w) * h * 3);
        for (float& v : px) v = uni(rng);
        const auto src = upload(ctx, px);
        const Counts k = count(s, *src, w, h, ScopePass::Vector);
        Counts want(size_t(kVecSide) * kVecSide, 0);
        const int stride = scope_stride(w, h);
        for (int y = 0; y < h; y += stride)
            for (int x = 0; x < w; x += stride) {
                const float* p = &px[(size_t(y) * w + x) * 3];
                const std::array<int, 2> b = app::vector_bin({p[0], p[1], p[2]});
                ++want[vcell(b[0], b[1])];
            }
        size_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += k[i] != want[i];
        CHECK_EQ(bad, size_t(0));
    }
    // none_of_others: Histogram -> Vector -> Histogram brings the first back bit for bit
    {
        std::mt19937 rng(5);
        std::uniform_real_distribution<float> uni(0.f, 1.f);
        std::vector<float> px(size_t(97) * 61 * 3);
        for (float& v : px) v = uni(rng);
        const auto src = upload(ctx, px);
        const Counts first = count(s, *src, 97, 61, ScopePass::Histogram);
        (void)count(s, *src, 97, 61, ScopePass::Vector);
        CHECK(count(s, *src, 97, 61, ScopePass::Histogram) == first);
    }
}

void test_throws(gpu::Context& ctx, Scopes& s) {
    const auto src = upload(ctx, solid(4, 4, 0, 0, 0));
    const auto throws = [&](int w, int h, ScopePass p) {
        try {
            s.count(*src, w, h, p);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    CHECK(throws(4, 4, ScopePass::None));
    CHECK(throws(0, 4, ScopePass::Histogram));
    CHECK(throws(4, -1, ScopePass::Histogram));
    CHECK(throws(5, 4, ScopePass::Histogram));   // a source smaller than its size
}

// Wall clock of count + counts() on a picture the size of the drag-free preview of a 4256x2848 photo; 21 runs a pass.
void timing(gpu::Context& ctx, Scopes& s) {
    const int w = 3069, h = 2054;
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> uni(0.f, 1.f);
    std::vector<float> px(size_t(w) * h * 3);
    for (float& v : px) v = uni(rng);
    const auto src = upload(ctx, px);
    const std::pair<ScopePass, const char*> passes[] = {
        {ScopePass::Histogram, "histogram"}, {ScopePass::WaveLuma, "wave_luma"}, {ScopePass::WaveRgb, "wave_rgb"}};
    for (const auto& [p, name] : passes) {
        std::vector<double> t;
        for (int i = 0; i < 21; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            s.count(*src, w, h, p);
            (void)s.counts();
            t.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(t.begin(), t.end());
        std::cout << "scopes " << name << " 3069x2054: " << t[10]
                  << " ms (median of 21, count + counts(), printed only)\n";
    }
}

}  // namespace

int main() {
    test_sizes();
    gpu::Context ctx(true);
    Scopes s(ctx);
    test_red(ctx, s);
    test_ramp(ctx, s);
    test_solid(ctx, s);
    test_stride(ctx, s);
    test_edges(ctx, s);
    test_reuse(ctx, s);
    test_vector(ctx, s);
    test_throws(ctx, s);
    timing(ctx, s);
    CHECK_EQ(ctx.validation_errors(), 0u);
    return check_result();
}
