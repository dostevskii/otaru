#include "export/png.hpp"

#include "export/image_writer.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace otaru {

void write_png8(const fs::path& path, std::span<const float> rgb, int width, int height) {
    if (width <= 0 || height <= 0 || rgb.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("write_png8: bad size");
    wic::require_absent(path);

    std::vector<uint8_t> bgr(rgb.size());
    for (size_t i = 0; i < rgb.size(); i += 3)
        for (size_t c = 0; c < 3; ++c) {
            const float v = rgb[i + c];
            bgr[i + 2 - c] = uint8_t((v > 0.0f ? std::min(v, 1.0f) : 0.0f) * 255.0f);   // clip, NaN -> 0, truncate
        }
    wic::write_file(path, bgr.data(), bgr.size(), width, height, {});
}

}  // namespace otaru
