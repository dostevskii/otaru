#pragma once
// The scopes pass (P8-R15): the shown output picture counted on the GPU for the scopes card, a histogram or a
// waveform. It only reads the picture. Headless: it only needs a gpu::Context.
#include <cstddef>
#include <cstdint>
#include <span>

#include "engine/gpu/vk.hpp"

namespace otaru::display {

enum class ScopePass { None, Histogram, WaveLuma, WaveRgb, Vector };
inline constexpr int kScopeSide = 640, kHistBins = 256, kWaveColumns = 256, kWaveLevels = 128, kVecSide = 128;
int scope_stride(int w, int h);   // max(1, ceil(max(w, h) / 640.0))
size_t scope_size(ScopePass p);   // uint32 values: 4*256, 128*256, 3*128*256, 128*128; None: 0
// Samples: pixel (i*stride, j*stride), i < sw = ceil(w/stride), j < sh = ceil(h/stride). c = clamp(rgb, 0, 1),
// y = clamp(dot(c, (0.2126, 0.7152, 0.0722)), 0, 1). Histogram: rows R, G, B, Y at 0, 256, 512, 768, bin
// min(uint(v*255 + 0.5), 255). Waveform: column i*256/sw, level min(uint(v*127 + 0.5), 127), index
// (plane*128 + level)*256 + column; WaveLuma plane 0 = y, WaveRgb planes R, G, B. Vector (P15-R9): cb = (c.b - y) / 1.8556,
// cr = (c.r - y) / 1.5748 (BT.709, each -0.5..0.5; computed as (c.b - c.g - (y - c.g)) etc. so a gray is exactly 0), index cr_bin*128 + cb_bin, bin min(uint((v + 0.5)*128), 127); cr_bin
// 127 is the most red. The min()s keep a NaN inside.
struct ScopeSamples {
    uint32_t sw = 0, sh = 0;   // sw * sh samples
};
ScopeSamples scope_samples(int w, int h);
class Scopes {
public:
    explicit Scopes(gpu::Context& ctx);   // a Device count buffer and a Host copy, scope_size(WaveRgb) each
    // Records zeroing (a first dispatch of the same shader), the count (16x16 groups over sw x sh, atomicAdd) and the
    // copy of scope_size(p) values to the Host buffer; not flushed. std::invalid_argument: None, sizes <= 0, short src.
    // src: Encoded, float H*W*3 (engine output()).
    void count(const gpu::Buffer& src, int w, int h, ScopePass p);
    std::span<const uint32_t> counts();   // the last count's values (Buffer::data() flushes)

private:
    gpu::Context& ctx_;
    gpu::Kernel kernel_;
    gpu::Buffer device_, host_;
    size_t last_ = 0;   // values of the last count
};

}  // namespace otaru::display
