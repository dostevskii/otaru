#include "display/scopes.hpp"

#include <algorithm>
#include <stdexcept>

namespace otaru::display {

namespace {

struct ScopesPush {   // scopes.comp's push constants
    uint32_t w, h, stride, sw, sh, pass, clear, n;
};
static_assert(sizeof(ScopesPush) == 32);

constexpr uint32_t kClearGroups = 64;   // the zeroing dispatch: 64 groups of 256 walk the n values

}  // namespace

int scope_stride(int w, int h) { return std::max(1, (std::max(w, h) + kScopeSide - 1) / kScopeSide); }

ScopeSamples scope_samples(int w, int h) {
    const int s = scope_stride(w, h);
    return {uint32_t((w + s - 1) / s), uint32_t((h + s - 1) / s)};
}

size_t scope_size(ScopePass p) {
    switch (p) {
        case ScopePass::Histogram: return 4 * kHistBins;
        case ScopePass::WaveLuma: return size_t(kWaveLevels) * kWaveColumns;
        case ScopePass::WaveRgb: return 3 * size_t(kWaveLevels) * kWaveColumns;
        case ScopePass::Vector: return size_t(kVecSide) * kVecSide;
        case ScopePass::None: break;
    }
    return 0;
}

Scopes::Scopes(gpu::Context& ctx)
    : ctx_(ctx), kernel_(ctx, gpu::shader_path("scopes"), 2, sizeof(ScopesPush)),
      device_(ctx, scope_size(ScopePass::WaveRgb) * sizeof(uint32_t), gpu::Memory::Device),
      host_(ctx, scope_size(ScopePass::WaveRgb) * sizeof(uint32_t), gpu::Memory::Host) {}

void Scopes::count(const gpu::Buffer& src, int w, int h, ScopePass p) {
    if (p == ScopePass::None) throw std::invalid_argument("Scopes::count: no pass");
    if (w <= 0 || h <= 0) throw std::invalid_argument("Scopes::count: sizes must be positive");
    if (src.size() < VkDeviceSize(w) * VkDeviceSize(h) * 3 * sizeof(float))
        throw std::invalid_argument("Scopes::count: source buffer smaller than its size");
    const int stride = scope_stride(w, h);
    const ScopeSamples g = scope_samples(w, h);
    const size_t n = scope_size(p);
    ScopesPush push{uint32_t(w), uint32_t(h), uint32_t(stride), g.sw, g.sh, uint32_t(p), 1, uint32_t(n)};
    gpu::Buffer* bufs[] = {const_cast<gpu::Buffer*>(&src), &device_};   // readonly in the shader
    kernel_.dispatch(bufs, &push, kClearGroups);   // its barrier puts the zeroing before the count
    push.clear = 0;
    kernel_.dispatch(bufs, &push, (g.sw + 15) / 16, (g.sh + 15) / 16);
    gpu::copy_buffer(ctx_, device_, host_, n * sizeof(uint32_t));
    last_ = n;
}

std::span<const uint32_t> Scopes::counts() { return {static_cast<const uint32_t*>(host_.data()), last_}; }

}  // namespace otaru::display
