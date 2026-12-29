#pragma once
#include "engine/gpu/vk.hpp"

#include <memory>
#include <utility>

namespace otaru {

// Exact area (box) average of an H*W*3 float32 Device buffer (pixel-interleaved RGB) to w2 x h2 (w2 <= W, h2 <= H),
// separable: each output pixel averages the input interval [x*W/w2, (x+1)*W/w2) with fractional edge weights.
// downscale.comp, rows then columns through an h x w2 intermediate (Memory::Device, grow-only by byte capacity).
// Recorded, not submitted. Throws std::invalid_argument for a bad size, width * w2 or height * h2 >= 2^32 (the
// shader's integer interval ends) or a buffer smaller than its image.
class Downscale {
public:
    explicit Downscale(gpu::Context& ctx);   // ctx must outlive the Downscale
    // Checks the sizes (as apply) and grows the intermediate for them, so a caller can fail before it changes its own
    // state; apply() calls it first.
    void reserve(int width, int height, int w2, int h2);
    // scratch (plan 16b task 3b): a free Device buffer of at least height * w2 * 3 floats, used as the intermediate instead of the own
    // (nothing is allocated); std::invalid_argument when it is smaller.
    void apply(const gpu::Buffer& in, int width, int height, gpu::Buffer& out, int w2, int h2, gpu::Buffer* scratch = nullptr);

private:
    gpu::Context& ctx_;
    gpu::Kernel kernel_;
    std::unique_ptr<gpu::Buffer> tmp_;   // the h x w2 intermediate
};

// Long side L, short side std::lround(short * L / long) (at least 1); L >= long side gives the full size.
// Throws std::invalid_argument for a width, height or L <= 0.
std::pair<int, int> preview_size(int width, int height, int long_side);
inline constexpr int kPreviewMinLongSide = 3000;   // P5-R7: the preview's long side, at most the photo's

}  // namespace otaru
