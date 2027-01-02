#pragma once
#include "engine/colormath.hpp"
#include "engine/gpu/vk.hpp"

#include <memory>
#include <vector>

namespace otaru {

// spektrafilm fast_gaussian_filter / fast_exponential_filter (research C.1-C.4) on H*W*3 float32 Device buffers,
// pixel-interleaved RGB. Scratch buffers are owned and grown on demand (Memory::Device). in and out must differ.
// Throws std::invalid_argument for width or height <= 0, a buffer smaller than W*H*3 floats, or in == out.
class Blur {
public:
    explicit Blur(gpu::Context& ctx);   // ctx must outlive the Blur
    // per channel c: sigma[c] < 0 not touched (out keeps what it held; plan 18 Dehaze: no copy of a channel nobody reads);
    // 0 copy; < 3 FIR; >= 3 Young-van Vliet IIR in cascade form (the IIR channels share one
    // dispatch per direction).
    // channels: the channels a pixel holds in memory. 1 or 2: all with sigma[0], which must be >= 3.
    void gaussian(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Vec3& sigma, int channels = 3);
    // sum = weight * G(in; sigma) (first) or sum += weight * G(in; sigma): gaussian() into work, then axpby(), bit for bit, in one
    // pass less over memory. Every sigma >= 0. work's contents are undefined afterwards.
    // blend (the last of a sum): then sum = blend.a * blend.with + blend.b * sum, as axpby(with, sum, sum); with may be in.
    struct Blend {
        gpu::Buffer& with;
        Vec3 a, b;
    };
    void gaussian_add(gpu::Buffer& in, gpu::Buffer& sum, gpu::Buffer& work, int width, int height, const Vec3& sigma, double weight,
                      bool first, const Blend* blend = nullptr);
    // 0.1633*G(0.5360*lambda) + 0.6496*G(1.5236*lambda) + 0.1870*G(2.7684*lambda), accumulated in that order
    void exponential(gpu::Buffer& in, gpu::Buffer& out, int width, int height, const Vec3& lambda, const Blend* blend = nullptr);
    // out = a[c]*x + b[c]*y per element; out may alias x or y.
    void axpby(gpu::Buffer& x, gpu::Buffer& y, gpu::Buffer& out, int width, int height, const Vec3& a, const Vec3& b);
    // Final review I1 (owner: memory only while a feature is on): begin_frame() before the passes of a render, end_frame()
    // after them; end_frame() frees the scratch buffers when the render used none of them.
    void begin_frame() { used_ = false; }
    void end_frame();
    void free_scratch() { tmp_.reset(), comp_.reset(); }   // now; the next blur makes them again
    VkDeviceSize scratch_bytes() const { return (tmp_ ? tmp_->size() : 0) + (comp_ ? comp_->size() : 0); }

private:
    gpu::Buffer& scratch(std::unique_ptr<gpu::Buffer>& b, VkDeviceSize bytes);
    gpu::Context& ctx_;
    gpu::Kernel fir_, fir_add_, iir_, iir1_, iir2_, axpby_;   // iir1_, iir2_: 1 and 2 channels in memory
    gpu::Buffer sums_;        // blur_fir_add.comp's numbers, kSums of them in turn
    void* sums_at_;           // its memory, asked for once: Buffer::data() flushes the context
    uint32_t next_sum_ = 0;
    std::unique_ptr<gpu::Buffer> tmp_;    // intermediate of the two separable passes
    std::unique_ptr<gpu::Buffer> comp_;   // one Gaussian component of exponential()
    bool used_ = false;                   // scratch() ran since begin_frame()
};

std::vector<double> fir_kernel(double sigma);   // taps exp(-0.5(x/s)^2), x = -r..r, r = int(3*sigma + 0.5), sum 1
struct IirCascade { double p, c1, c2; };          // research G.2
IirCascade iir_cascade(double sigma);            // from _yvv_coeffs (research C.3); sigma >= 3

}  // namespace otaru
