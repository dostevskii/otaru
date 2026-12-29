#pragma once
// grain_counts.npy of tools/oracle/dump_taps.py (uint16 H x W x 3 x C [y, x, sub-layer l, channel c]) as the
// StochasticInjection counts H*W*9 [y][x][l][c]. C is 3, or 1 for a BW film: its one channel is repeated in the three
// lanes (P13-R2). Empty when the shape is neither.
#include "engine/npy.hpp"

#include <cstdint>
#include <filesystem>
#include <vector>

inline std::vector<uint16_t> read_grain_counts(const std::filesystem::path& file, size_t h, size_t w) {
    const auto k = otaru::read_npy(file);
    if (k.shape.size() != 4 || k.shape[0] != h || k.shape[1] != w || k.shape[2] != 3 ||
        (k.shape[3] != 3 && k.shape[3] != 1))
        return {};
    const size_t nc = k.shape[3];
    std::vector<uint16_t> out(h * w * 9);
    for (size_t i = 0; i < out.size(); ++i) out[i] = uint16_t(k.data[i / 3 * nc + (nc == 3 ? i % 3 : 0)]);
    return out;
}
