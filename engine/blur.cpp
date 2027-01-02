#include "engine/blur.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

#include "engine/paths.hpp"

namespace otaru {

namespace {

// blur_fir.comp push constants (std430).
struct FirPush {
    uint32_t wv;   // width | slot of the sum << 20 | vertical << 31
    uint32_t hr;   // height | radii << 20: 4 bits per channel, channel c at bit 20 + 4c; 15 = channel not filtered
    float w[30];   // channel c: w[10c + j] = tap j of the symmetric kernel (j = |k|); sigma < 3 -> radius <= 9
};
static_assert(sizeof(FirPush) == 128);

// blur_fir_add.comp's Sum (std430): the weights and flags of gaussian_add, as IirPush's.
struct Sum {
    float ka, kb;
    uint32_t add, blend;
    float ba[3], bb[3];
};
static_assert(sizeof(Sum) == 40);
constexpr uint32_t kSums = 256;

// blur_iir.comp push constants (std430): one vec4 slot per coefficient, element c for channel c (the fourth unused).
struct IirPush {
    uint32_t width, height, vertical, mask;   // mask bit c set: channel c is filtered
    float a[4], g[4], c2[4];                  // 1 - p, 1 - c1 - c2, c2 (rounded from double)
    float ka, kb;                             // with add != 0: the weights of the sum (gaussian_add)
    uint32_t add, blend;
    float ba[3], bb[3];                       // with blend != 0
};
static_assert(sizeof(IirPush) == 104 && sizeof(IirPush) <= 128);

// The channels with sigma >= 3 of a pass over w x h.
IirPush iir_push(uint32_t w, uint32_t h, const Vec3& sigma) {
    IirPush iir{w, h, 0, 0, {}, {}, {}, 0, 0, 0, 0, {}, {}};
    for (uint32_t c = 0; c < 3; ++c)
        if (sigma[c] >= 3.0) {
            const IirCascade k = iir_cascade(sigma[c]);
            iir.mask |= 1u << c;
            iir.a[c] = float(1 - k.p);
            iir.g[c] = float(1 - k.c1 - k.c2);
            iir.c2[c] = float(k.c2);
        }
    return iir;
}

// The channels with 0 <= sigma < 3 of a pass over w x h; sigma 0 copies through the one-tap identity. Channels with sigma >= 3 (left to the
// IIR dispatches) or < 0 (not touched) are marked 15; all three: nothing to do.
FirPush fir_push(uint32_t w, uint32_t h, const Vec3& sigma) {
    if (w >= 1u << 20 || h >= 1u << 20) throw std::invalid_argument("Blur: width and height must be < 2^20");   // packed into 20 bits
    FirPush fir{w, h | 0xfffu << 20, {}};
    for (uint32_t c = 0; c < 3; ++c) {
        if (sigma[c] >= 3.0 || sigma[c] < 0) continue;
        const std::vector<double> k = sigma[c] > 0 ? fir_kernel(sigma[c]) : std::vector<double>{1.0};
        const uint32_t r = uint32_t(k.size() / 2);
        fir.hr = (fir.hr & ~(15u << (20 + 4 * c))) | r << (20 + 4 * c);
        for (uint32_t j = 0; j <= r; ++j) fir.w[10 * c + j] = float(k[r + j]);
    }
    return fir;
}

uint32_t iir_kind(uint32_t channels) { return channels + (kMac ? 4 : 0); }   // blur_iir.comp's KIND: a Mac takes the rows another way

// One pass of blur_iir.comp over n groups of 32 lines. A Mac takes a big picture in strips of about 75 groups, one after the other: with all of
// it at once the columns of 7028 x 4688 took 34 ms on an M3 Pro, in three strips 11.6; up to 3200 lines one go is the fastest. Every line is
// its own sum, so the bits are the same. (Never inside a DispatchArea of the caller's: the wide blurs take the whole picture.)
void dispatch_lines(gpu::Context& ctx, gpu::Kernel& kernel, std::span<gpu::Buffer* const> buffers, const IirPush& push, uint32_t n) {
    const uint32_t parts = kMac && n > 100 ? (n + 74) / 75 : 1, strip = (n + parts - 1) / parts;
    if (parts == 1) return kernel.dispatch(buffers, &push, n);
    for (uint32_t x = 0; x < n; x += strip) {
        const gpu::DispatchArea part(ctx, x, 0, std::min(strip, n - x), 1);
        kernel.dispatch(buffers, &push, n);
    }
}

Sum sum_of(double weight, bool first, const Blur::Blend* blend) {
    Sum s{first ? float(weight) : 1.0f, first ? 0.0f : float(weight), first ? 1u : 2u, blend ? 1u : 0u, {}, {}};
    for (size_t c = 0; blend && c < 3; ++c) s.ba[c] = float(blend->a[c]), s.bb[c] = float(blend->b[c]);
    return s;
}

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
      fir_add_(ctx, gpu::shader_path("blur_fir_add"), 5, sizeof(FirPush)),
      iir_(ctx, gpu::shader_path("blur_iir"), 4, sizeof(IirPush), iir_kind(3)),
      iir1_(ctx, gpu::shader_path("blur_iir"), 4, sizeof(IirPush), iir_kind(1)),
      iir2_(ctx, gpu::shader_path("blur_iir"), 4, sizeof(IirPush), iir_kind(2)),
      axpby_(ctx, gpu::shader_path("axpby"), 3, sizeof(AxpbyPush)), sums_(ctx, kSums * sizeof(Sum), gpu::Memory::Host), sums_at_(sums_.data()) {}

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

void Blur::gaussian(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Vec3& sigma, int channels) {
    if (&in == &out) throw std::invalid_argument("Blur: in and out must differ");
    gpu::Buffer& tmp = scratch(tmp_, image_bytes(width, height, {&in, &out}));
    const uint32_t w = uint32_t(width), h = uint32_t(height);
    // research C.3, G.2: the channels with sigma >= 3 together, horizontal pass, then vertical. Channels touch disjoint
    // elements, so filtering them in one dispatch gives the same bits as one dispatch each.
    if (channels != 3 && (channels < 1 || channels > 2 || !(sigma[0] >= 3.0)))
        throw std::invalid_argument("Blur: 1 or 2 channels need sigma >= 3");
    IirPush iir = iir_push(w, h, channels == 3 ? sigma : Vec3{sigma[0], sigma[0], sigma[0]});
    gpu::Kernel& kernel = channels == 1 ? iir1_ : channels == 2 ? iir2_ : iir_;
    if (iir.mask) {   // workgroups of 32 lines x 3 channels
        gpu::Buffer* rows[] = {&in, &tmp, &tmp, &tmp};
        dispatch_lines(ctx_, kernel, rows, iir, (h + 31) / 32);
        iir.vertical = 1;
        gpu::Buffer* cols[] = {&tmp, &out, &out, &out};
        dispatch_lines(ctx_, kernel, cols, iir, ((w * uint32_t(channels) + 2) / 3 + 31) / 32);
    }
    if (channels != 3) return;
    // research C.2: the channels with 0 <= sigma < 3 together, vertical pass then horizontal
    if (FirPush fir = fir_push(w, h, sigma); fir.hr >> 20 != 0xfffu) {
        fir.wv = w | 1u << 31;
        gpu::Buffer* cols[] = {&in, &tmp};
        fir_.dispatch(cols, &fir, groups(width), groups(height));
        fir.wv = w;
        gpu::Buffer* rows[] = {&tmp, &out};
        fir_.dispatch(rows, &fir, groups(width), groups(height));
    }
}

void Blur::gaussian_add(gpu::Buffer& in, gpu::Buffer& sum, gpu::Buffer& work, int width, int height, const Vec3& sigma, double weight,
                        bool first, const Blend* blend) {
    if (&in == &sum || &in == &work || &sum == &work) throw std::invalid_argument("Blur: in, sum and work must differ");
    if (blend && (&blend->with == &sum || &blend->with == &work)) throw std::invalid_argument("Blur: with must differ from sum and work");
    if (sigma[0] < 0 || sigma[1] < 0 || sigma[2] < 0) throw std::invalid_argument("Blur: a sum takes every channel");
    const uint32_t w = uint32_t(width), h = uint32_t(height);
    gpu::Buffer& tmp = scratch(tmp_, image_bytes(width, height, {&in, &sum, &work}));
    gpu::Buffer& with = blend ? blend->with : tmp;
    const Sum numbers = sum_of(weight, first, blend);
    if (IirPush iir = iir_push(w, h, sigma); iir.mask) {
        gpu::Buffer* rows[] = {&in, &tmp, &tmp, &tmp};
        dispatch_lines(ctx_, iir_, rows, iir, (h + 31) / 32);
        iir.vertical = 1;
        iir.ka = numbers.ka, iir.kb = numbers.kb, iir.add = numbers.add, iir.blend = numbers.blend;
        std::copy_n(numbers.ba, 3, iir.ba), std::copy_n(numbers.bb, 3, iir.bb);
        gpu::Buffer* cols[] = {&tmp, &work, &sum, &with};
        dispatch_lines(ctx_, iir_, cols, iir, (w + 31) / 32);
    }
    if (FirPush fir = fir_push(w, h, sigma); fir.hr >> 20 != 0xfffu) {   // other channels than the ones above: other elements of each buffer
        fir.wv = w | 1u << 31;
        gpu::Buffer* cols[] = {&in, &tmp};
        fir_.dispatch(cols, &fir, groups(width), groups(height));
        if (next_sum_ == kSums) {   // the recorded passes still read them
            ctx_.flush();
            next_sum_ = 0;
        }
        std::memcpy(static_cast<Sum*>(sums_at_) + next_sum_, &numbers, sizeof numbers);
        fir.wv = w | next_sum_++ << 20;
        gpu::Buffer* rows[] = {&tmp, &tmp, &sum, &with, &sums_};
        fir_add_.dispatch(rows, &fir, groups(width), groups(height));
    }
}

void Blur::exponential(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Vec3& lambda, const Blend* blend) {
    if (&in == &out) throw std::invalid_argument("Blur: in and out must differ");
    gpu::Buffer& comp = scratch(comp_, image_bytes(width, height, {&in, &out}));
    constexpr double fit[3][2] = {{0.1633, 0.5360}, {0.6496, 1.5236}, {0.1870, 2.7684}};   // (amplitude, sigma/lambda)
    for (int k = 0; k < 3; ++k) {
        const double a = fit[k][0], r = fit[k][1];
        gaussian_add(in, out, comp, width, height, {r * lambda[0], r * lambda[1], r * lambda[2]}, a, k == 0,
                     k == 2 ? blend : nullptr);   // out = a0 c0, then += ak ck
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
