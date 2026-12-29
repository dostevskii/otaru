#include "engine/fft.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace otaru {

namespace {

// fft_stockham.comp push constants (std430).
struct FftPush {
    uint32_t n, lines, stride, line_stride, ns, radix, tw_offset, columns, groups_x;
    float scale;
};
static_assert(sizeof(FftPush) == 40 && sizeof(FftPush) <= 128);
// fft_line.comp push constants.
struct LinePush {
    uint32_t n, lines, per_group, c5, c3, c2;
    float scale;
};
static_assert(sizeof(LinePush) == 28);
// transpose.comp push constants: src has `rows` rows of `cols`.
struct TransposePush {
    uint32_t rows, cols;
};
static_assert(sizeof(TransposePush) == 8);

constexpr uint32_t kLocal = 256;   // fft_stockham.comp local_size_x
constexpr uint32_t kHeader = 3;    // the DFT roots at the head of a twiddle table (fft_stockham.comp)

// The radices of n >= 1 in stage order (5s, then 3s, then 2s); false when n has another prime factor.
bool radices(int n, std::vector<int>& out) {
    out.clear();
    for (int r : {5, 3, 2})
        for (; n % r == 0; n /= r) out.push_back(r);
    return n == 1;
}

}  // namespace

int fft_size(int n) {
    if (n < 1 || n > (1 << 30)) throw std::invalid_argument("fft_size: n must be in [1, 2^30]");
    int64_t best = int64_t(1) << 30;   // 2^30 >= n
    for (int64_t p5 = 1; p5 < best; p5 *= 5)
        for (int64_t p = p5; p < best; p *= 3) {
            int64_t v = p;
            while (v < n) v *= 2;
            best = std::min(best, v);
        }
    return int(best);
}

Fft2d::Fft2d(gpu::Context& ctx)
    : ctx_(ctx), stage_(ctx, gpu::shader_path("fft_stockham"), 3, sizeof(FftPush)),
      transpose_(ctx, gpu::shader_path("transpose"), 2, sizeof(TransposePush)) {
    if (ctx.max_compute_shared_memory() >= kLineMax * 2 * sizeof(float) && ctx.max_compute_invocations() >= 512 &&
        ctx.max_compute_size_x() >= 512)   // fft_line.comp: local_size_x = 512
        line_ = std::make_unique<gpu::Kernel>(ctx, gpu::shader_path("fft_line"), 3, sizeof(LinePush));
}

void Fft2d::forward(gpu::Buffer& data, int nx, int ny) { run(data, nx, ny, false); }

void Fft2d::inverse(gpu::Buffer& data, int nx, int ny) { run(data, nx, ny, true); }

void Fft2d::forward_t(gpu::Buffer& data, int nx, int ny) { run_t(data, nx, ny, false); }

void Fft2d::inverse_t(gpu::Buffer& data, int nx, int ny) { run_t(data, nx, ny, true); }

// Table of an axis of length n: the roots exp(-2 pi i / 5), exp(-4 pi i / 5), exp(-2 pi i / 3), then per stage (radix
// r, ns = product of the radices before it) exp(-2 pi i k q / (ns r)) at k (r - 1) + q - 1 for k < ns, 1 <= q < r.
// Conjugated for the inverse.
gpu::Buffer& Fft2d::table(int n, const std::vector<int>& rad, bool inverse) {
    for (Table& t : tw_)
        if (t.n == n && t.inverse == inverse) return *t.buf;
    std::vector<float> v;
    const auto put = [&](int num, int den) {   // exp(-2 pi i num / den): angle and cos / sin in double, then float
        const double a = -2.0 * std::numbers::pi * num / den;
        const float s = float(std::sin(a));
        v.push_back(float(std::cos(a)));
        v.push_back(inverse ? -s : s);
    };
    put(1, 5);
    put(2, 5);
    put(1, 3);
    for (int ns = 1; int r : rad) {
        for (int k = 0; k < ns; ++k)
            for (int q = 1; q < r; ++q) put(k * q, ns * r);
        ns *= r;
    }
    const VkDeviceSize bytes = v.size() * sizeof(float);
    auto buf = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
    {
        gpu::Buffer stage(ctx_, bytes);
        std::memcpy(stage.data(), v.data(), bytes);
        gpu::copy_buffer(ctx_, stage, *buf, bytes);
        ctx_.flush();   // ~Buffer would only defer a failed submit; the table counts once the copy has run
    }
    tw_.push_back({n, inverse, std::move(buf)});
    return *tw_.back().buf;
}

gpu::Buffer& Fft2d::scratch(VkDeviceSize bytes) {
    if (!tmp_ || tmp_->size() < bytes) {
        tmp_.reset();   // free the smaller one before allocating
        tmp_ = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
    }
    return *tmp_;
}

// One dispatch per stage. The out-of-place stages alternate between src and the other buffer (dst, or partner when
// src == dst); the last stage of an axis writes exactly what it reads, so it runs in place when that makes the result
// land in dst: when the stage count is odd and src == dst, or even and src != dst. Without stages (n == 1) a copy.
void Fft2d::stages(gpu::Buffer& src, gpu::Buffer& dst, gpu::Buffer& partner, int n, int lines, bool columns,
                   const std::vector<int>& rad, gpu::Buffer& tw, float scale) {
    const VkDeviceSize bytes = VkDeviceSize(n) * VkDeviceSize(lines) * 2 * sizeof(float);
    if (rad.empty()) {
        if (&src != &dst) gpu::copy_buffer(ctx_, src, dst, bytes);
        return;
    }
    const bool in_place_last = (rad.size() % 2 == 1) == (&src == &dst);
    const uint64_t cells = uint64_t(n) * uint64_t(lines);
    gpu::Buffer* a = &src;
    gpu::Buffer* b = &src == &dst ? &partner : &dst;
    uint32_t ns = 1, off = kHeader;
    for (size_t i = 0; i < rad.size(); ++i) {
        const uint32_t r = uint32_t(rad[i]);
        const bool last = i + 1 == rad.size();
        gpu::Buffer* out = last && in_place_last ? a : b;
        const uint32_t groups = uint32_t((cells / r + kLocal - 1) / kLocal);   // one per r-point DFT
        // 2D grid to stay within 65535 groups per axis; rows of 1024 so the 2048x1024 fft unit already runs gy > 1
        const uint32_t gx = std::min(groups, 1024u), gy = (groups + gx - 1) / gx;
        const FftPush push{uint32_t(n), uint32_t(lines), columns ? uint32_t(lines) : 1u, columns ? 1u : uint32_t(n),
                           ns, r, off, uint32_t(columns), gx, last ? scale : 1.0f};
        gpu::Buffer* bufs[] = {a, out, &tw};
        stage_.dispatch(bufs, &push, gx, gy);
        if (out == b) std::swap(a, b);
        off += ns * (r - 1);
        ns *= r;
    }
}

void Fft2d::rows(gpu::Buffer& src, gpu::Buffer& dst, int n, int lines, const std::vector<int>& rad, gpu::Buffer& tw,
                 float scale) {
    if (rad.empty() || !line_ || n > kLineMax) return stages(src, dst, *tmp_, n, lines, false, rad, tw, scale);
    const uint32_t per = uint32_t(kLineMax / n);
    uint32_t c[3] = {};
    for (int r : rad) ++c[r == 5 ? 0 : r == 3 ? 1 : 2];
    const LinePush push{uint32_t(n), uint32_t(lines), per, c[0], c[1], c[2], scale};
    gpu::Buffer* bufs[] = {&src, &dst, &tw};
    line_->dispatch(bufs, &push, (uint32_t(lines) + per - 1) / per);
}

namespace {

void check_size(const gpu::Buffer& data, int nx, int ny, std::vector<int>& rx, std::vector<int>& ry) {
    if (nx < 1 || ny < 1 || !radices(nx, rx) || !radices(ny, ry))
        throw std::invalid_argument("Fft2d: nx and ny must be 2^a 3^b 5^c >= 1");
    if (data.size() < VkDeviceSize(nx) * VkDeviceSize(ny) * 2 * sizeof(float))
        throw std::invalid_argument("Fft2d: buffer smaller than nx*ny complex64");
}

}  // namespace

void Fft2d::run(gpu::Buffer& data, int nx, int ny, bool inverse) {
    std::vector<int> rx, ry;
    check_size(data, nx, ny, rx, ry);
    if (rx.empty() && ry.empty()) return;   // 1x1: the identity

    // ponytail: bounded by dropping every table once more than 16 are cached: Mist's two slots (camera and enlarger)
    // x full and small (drag) grids x 2 axis lengths x 2 directions stay; LRU if sizes churn
    if (tw_.size() > 16) tw_.clear();   // this call adds at most two
    gpu::Buffer& tx = table(nx, rx, inverse);
    gpu::Buffer& ty = table(ny, ry, inverse);
    gpu::Buffer& tmp = scratch(VkDeviceSize(nx) * VkDeviceSize(ny) * 2 * sizeof(float));
    const float s = inverse ? float(1.0 / (double(nx) * double(ny))) : 1.0f;   // on the last stage
    stages(data, data, tmp, nx, ny, false, rx, tx, ry.empty() ? s : 1.0f);   // rows (along x), then columns (along y)
    stages(data, data, tmp, ny, nx, true, ry, ty, s);
}

void Fft2d::run_t(gpu::Buffer& data, int nx, int ny, bool inverse) {
    std::vector<int> rx, ry;
    check_size(data, nx, ny, rx, ry);
    if (rx.empty() && ry.empty()) return;   // 1x1: the identity, its own transpose

    if (tw_.size() > 16) tw_.clear();   // as in run
    // forward: along x (a = nx) on ny rows, transpose, along y (b = ny) on nx rows; inverse: the other way round
    const int a = inverse ? ny : nx, b = inverse ? nx : ny;
    const std::vector<int>& ra = inverse ? ry : rx;
    const std::vector<int>& rb = inverse ? rx : ry;
    gpu::Buffer& ta = table(a, ra, inverse);
    gpu::Buffer& tb = table(b, rb, inverse);
    gpu::Buffer& tmp = scratch(VkDeviceSize(nx) * VkDeviceSize(ny) * 2 * sizeof(float));
    const float s = inverse ? float(1.0 / (double(nx) * double(ny))) : 1.0f;   // on the last pass with stages
    rows(data, tmp, a, b, ra, ta, rb.empty() ? s : 1.0f);
    const TransposePush tp{uint32_t(b), uint32_t(a)};
    gpu::Buffer* bufs[] = {&tmp, &data};
    transpose_.dispatch(bufs, &tp, (uint32_t(a) + 31) / 32, (uint32_t(b) + 31) / 32);
    rows(data, data, b, a, rb, tb, s);
}

}  // namespace otaru
