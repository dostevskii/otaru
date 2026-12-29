#include "engine/blur.hpp"

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>

namespace otaru {

namespace {

// blur_fir.comp push constants (std430).
struct FirPush {
    uint32_t wv;   // width | vertical << 31
    uint32_t hr;   // height | radii << 20: 4 bits per channel, channel c at bit 20 + 4c; 15 = channel not filtered
    float w[30];   // channel c: w[10c + j] = tap j of the symmetric kernel (j = |k|); sigma < 3 -> radius <= 9
};
static_assert(sizeof(FirPush) == 128);

// blur_iir.comp push constants (std430): one vec4 slot per coefficient, element c for channel c (the fourth unused).
struct IirPush {
    uint32_t width, height, vertical, mask;   // mask bit c set: channel c is filtered
    float a[4], g[4], c2[4];                  // 1 - p, 1 - c1 - c2, c2 (rounded from double)
};
static_assert(sizeof(IirPush) == 64 && sizeof(IirPush) <= 128);

// axpby.comp push constants (std430).
struct AxpbyPush {
    float a[3], b[3];
    uint32_t width, height;
};
static_assert(sizeof(AxpbyPush) == 32);

uint32_t groups(int n) { return uint32_t((n + 15) / 16); }   // 16x16 workgroups

// Bytes of an H*W*3 float32 image; throws for a bad size or a buffer too small for it.
VkDeviceSize image_bytes(int width, int height, std::initializer_list<const gpu::Buffer*> bufs) {
    if (width <= 0 || height <= 0) throw std::invalid_argument("Blur: width and height must be > 0");
    const VkDeviceSize bytes = VkDeviceSize(width) * VkDeviceSize(height) * 3 * sizeof(float);
    for (const gpu::Buffer* b : bufs)
        if (b->size() < bytes) throw std::invalid_argument("Blur: buffer smaller than width*height*3 floats");
    return bytes;
}

}  // namespace

std::vector<double> fir_kernel(double sigma) {   // _gaussian_kernel_1d with truncate 3
    const int r = int(3.0 * sigma + 0.5);
    std::vector<double> k(size_t(2 * r + 1));
    double total = 0;
    for (int i = 0; i <= 2 * r; ++i) {
        const double x = double(i - r) / sigma;
        k[size_t(i)] = std::exp(-0.5 * (x * x));
        total += k[size_t(i)];
    }
    for (double& v : k) v /= total;
    return k;
}

IirCascade iir_cascade(double sigma) {
    const double q = 0.98711 * sigma - 0.96330, q2 = q * q, q3 = q2 * q;   // _yvv_coeffs, sigma >= 2.5
    const double b0 = 1.57825 + 2.44413 * q + 1.4281 * q2 + 0.422205 * q3;
    const double B1 = (2.44413 * q + 2.85619 * q2 + 1.26661 * q3) / b0;
    const double B2 = -(1.4281 * q2 + 1.26661 * q3) / b0;
    const double B3 = 0.422205 * q3 / b0;
    // p = the real root of z^3 - B1 z^2 - B2 z - B3 (the other two are a complex pair). f(0) = -B3 < 0 and
    // f(1) = B > 0, so bisect [0, 1] down to adjacent doubles.
    const auto f = [&](double z) { return ((z - B1) * z - B2) * z - B3; };
    double lo = 0, hi = 1;
    for (double mid = 0.5; mid > lo && mid < hi; mid = 0.5 * (lo + hi)) (f(mid) < 0 ? lo : hi) = mid;
    const double p = std::abs(f(lo)) <= std::abs(f(hi)) ? lo : hi;
    return {p, B1 - p, -B3 / p};
}

Blur::Blur(gpu::Context& ctx)
    : ctx_(ctx), fir_(ctx, gpu::shader_path("blur_fir"), 2, sizeof(FirPush)),
      iir_(ctx, gpu::shader_path("blur_iir"), 2, sizeof(IirPush)),
      axpby_(ctx, gpu::shader_path("axpby"), 3, sizeof(AxpbyPush)) {}

void Blur::end_frame() {
    if (!used_) free_scratch();
}

gpu::Buffer& Blur::scratch(std::unique_ptr<gpu::Buffer>& b, VkDeviceSize bytes) {
    used_ = true;
    if (!b || b->size() < bytes) {
        b.reset();   // free the smaller one before allocating
        b = std::make_unique<gpu::Buffer>(ctx_, bytes, gpu::Memory::Device);
    }
    return *b;
}

void Blur::gaussian(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Vec3& sigma) {
    if (&in == &out) throw std::invalid_argument("Blur: in and out must differ");
    gpu::Buffer& tmp = scratch(tmp_, image_bytes(width, height, {&in, &out}));
    const uint32_t w = uint32_t(width), h = uint32_t(height);
    // research C.3, G.2: the channels with sigma >= 3 together, horizontal pass, then vertical. Channels touch disjoint
    // elements, so filtering them in one dispatch gives the same bits as one dispatch each.
    IirPush iir{w, h, 0, 0, {}, {}, {}};
    for (uint32_t c = 0; c < 3; ++c)
        if (sigma[c] >= 3.0) {
            const IirCascade k = iir_cascade(sigma[c]);
            iir.mask |= 1u << c;
            iir.a[c] = float(1 - k.p);
            iir.g[c] = float(1 - k.c1 - k.c2);
            iir.c2[c] = float(k.c2);
        }
    if (iir.mask) {   // workgroups of 64 lines x 3 channels
        gpu::Buffer* rows[] = {&in, &tmp};
        iir_.dispatch(rows, &iir, (h + 63) / 64);
        iir.vertical = 1;
        gpu::Buffer* cols[] = {&tmp, &out};
        iir_.dispatch(cols, &iir, (w + 63) / 64);
    }
    // research C.2: the channels with 0 <= sigma < 3 together, vertical pass then horizontal; sigma 0 copies through the
    // one-tap identity. Channels with sigma >= 3 (left to the IIR dispatches above) or < 0 (not touched) are marked 15.
    if (h >= 1u << 20) throw std::invalid_argument("Blur: height must be < 2^20");   // packed into 20 bits
    FirPush fir{w, h, {}};
    fir.hr |= 0xfffu << 20;
    bool any_fir = false;
    for (uint32_t c = 0; c < 3; ++c) {
        if (sigma[c] >= 3.0 || sigma[c] < 0) continue;
        any_fir = true;
        const std::vector<double> k = sigma[c] > 0 ? fir_kernel(sigma[c]) : std::vector<double>{1.0};
        const uint32_t r = uint32_t(k.size() / 2);
        fir.hr = (fir.hr & ~(15u << (20 + 4 * c))) | r << (20 + 4 * c);
        for (uint32_t j = 0; j <= r; ++j) fir.w[10 * c + j] = float(k[r + j]);
    }
    if (any_fir) {
        fir.wv = w | 1u << 31;
        gpu::Buffer* cols[] = {&in, &tmp};
        fir_.dispatch(cols, &fir, groups(width), groups(height));
        fir.wv = w;
        gpu::Buffer* rows[] = {&tmp, &out};
        fir_.dispatch(rows, &fir, groups(width), groups(height));
    }
}

void Blur::exponential(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Vec3& lambda) {
    if (&in == &out) throw std::invalid_argument("Blur: in and out must differ");
    gpu::Buffer& comp = scratch(comp_, image_bytes(width, height, {&in, &out}));
    constexpr double fit[3][2] = {{0.1633, 0.5360}, {0.6496, 1.5236}, {0.1870, 2.7684}};   // (amplitude, sigma/lambda)
    for (int k = 0; k < 3; ++k) {
        const double a = fit[k][0], r = fit[k][1];
        gaussian(in, comp, width, height, {r * lambda[0], r * lambda[1], r * lambda[2]});
        if (k == 0) axpby(comp, comp, out, width, height, {a, a, a}, {0, 0, 0});   // out = a0 c0
        else axpby(out, comp, out, width, height, {1, 1, 1}, {a, a, a});           // out += ak ck
    }
}

void Blur::axpby(gpu::Buffer& x, gpu::Buffer& y, gpu::Buffer& out, int width, int height, const Vec3& a, const Vec3& b) {
    image_bytes(width, height, {&x, &y, &out});
    AxpbyPush push{{float(a[0]), float(a[1]), float(a[2])}, {float(b[0]), float(b[1]), float(b[2])}, uint32_t(width),
                   uint32_t(height)};
    gpu::Buffer* bufs[] = {&x, &y, &out};
    axpby_.dispatch(bufs, &push, groups(width), groups(height));
}

}  // namespace otaru
