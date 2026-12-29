#include "engine/downscale.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace otaru {

namespace {

// downscale.comp push constants (std430).
struct DownscalePush {
    uint32_t src_w, src_h, dst_w, dst_h, vertical;
};
static_assert(sizeof(DownscalePush) == 20);

uint32_t groups(int n) { return uint32_t((n + 15) / 16); }   // 16x16 workgroups

void check_sizes(int width, int height, int w2, int h2) {
    if (w2 <= 0 || h2 <= 0 || w2 > width || h2 > height)
        throw std::invalid_argument("Downscale: need 0 < w2 <= width and 0 < h2 <= height");
    if (uint64_t(width) * uint64_t(w2) >= (1ull << 32) || uint64_t(height) * uint64_t(h2) >= (1ull << 32))
        throw std::invalid_argument("Downscale: width * w2 and height * h2 must stay below 2^32");   // shader interval ends
}

}  // namespace

Downscale::Downscale(gpu::Context& ctx) : ctx_(ctx), kernel_(ctx, gpu::shader_path("downscale"), 2, sizeof(DownscalePush)) {}

void Downscale::reserve(int width, int height, int w2, int h2) {
    check_sizes(width, height, w2, h2);
    const VkDeviceSize tmp_bytes = VkDeviceSize(height) * VkDeviceSize(w2) * 3 * sizeof(float);
    if (!tmp_ || tmp_->size() < tmp_bytes) {
        tmp_.reset();   // free the smaller one before allocating
        tmp_ = std::make_unique<gpu::Buffer>(ctx_, tmp_bytes, gpu::Memory::Device);
    }
}

void Downscale::apply(const gpu::Buffer& in, int width, int height, gpu::Buffer& out, int w2, int h2, gpu::Buffer* scratch) {
    if (scratch) check_sizes(width, height, w2, h2);
    else reserve(width, height, w2, h2);
    gpu::Buffer* tmp = scratch ? scratch : tmp_.get();
    constexpr VkDeviceSize px = 3 * sizeof(float);
    if (in.size() < VkDeviceSize(width) * VkDeviceSize(height) * px || out.size() < VkDeviceSize(w2) * VkDeviceSize(h2) * px ||
        tmp->size() < VkDeviceSize(height) * VkDeviceSize(w2) * px)
        throw std::invalid_argument("Downscale: buffer smaller than its image");
    const DownscalePush rows{uint32_t(width), uint32_t(height), uint32_t(w2), uint32_t(height), 0};
    gpu::Buffer* pass1[] = {const_cast<gpu::Buffer*>(&in), tmp};   // binding 0 is readonly in the shader
    kernel_.dispatch(pass1, &rows, groups(w2), groups(height));
    const DownscalePush cols{uint32_t(w2), uint32_t(height), uint32_t(w2), uint32_t(h2), 1};
    gpu::Buffer* pass2[] = {tmp, &out};
    kernel_.dispatch(pass2, &cols, groups(w2), groups(h2));
}

std::pair<int, int> preview_size(int width, int height, int long_side) {
    if (width <= 0 || height <= 0 || long_side <= 0)
        throw std::invalid_argument("preview_size: need width, height and long_side > 0");
    if (long_side >= std::max(width, height)) return {width, height};
    const auto shorter = [&](int s, int l) { return std::max(1, int(std::lround(double(s) * long_side / l))); };
    return width >= height ? std::pair{long_side, shorter(height, width)} : std::pair{shorter(width, height), long_side};
}

}  // namespace otaru
