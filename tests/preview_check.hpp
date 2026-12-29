#pragma once
// Checks shared by the raw tests: a turn written apart from the library, and a box-average difference.
#include "check.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

// Turns a preview upright by its LibRaw flip, written apart from the library's turn: 0 as is, 3 = 180 degrees,
// 5 = 90 degrees counter-clockwise (the FX3 portrait), 6 = 90 degrees clockwise (the iPhone sample).
inline otaru::raw::Preview turn_by_hand(const otaru::raw::Preview& s) {
    if (s.flip == 0) return s;
    CHECK(s.flip == 3 || s.flip == 5 || s.flip == 6);
    otaru::raw::Preview d;
    d.width = s.flip == 3 ? s.width : s.height;
    d.height = s.flip == 3 ? s.height : s.width;
    d.bgra.resize(s.bgra.size());
    for (int y = 0; y < d.height; ++y)
        for (int x = 0; x < d.width; ++x) {
            int sx = s.width - 1 - x, sy = s.height - 1 - y;     // 3
            if (s.flip == 5) sx = s.width - 1 - y, sy = x;
            if (s.flip == 6) sx = y, sy = s.height - 1 - x;
            std::memcpy(&d.bgra[(size_t(y) * d.width + x) * 4], &s.bgra[(size_t(sy) * s.width + sx) * 4], 4);
        }
    return d;
}

// Mean |difference| over B, G, R between t and s box-averaged to t's size: each output pixel is the mean of the source
// area it covers, partly covered pixels weighted by the part covered (at a ratio of exactly 4: the 4x4 box). Separable.
inline double box_diff(const otaru::raw::Preview& t, const otaru::raw::Preview& s) {
    const int w = t.width, h = t.height;
    const double fx = double(s.width) / w, fy = double(s.height) / h;
    std::vector<double> rows(size_t(w) * s.height * 3);
    for (int y = 0; y < s.height; ++y)
        for (int x = 0; x < w; ++x)
            for (int sx = int(x * fx); sx < std::min(s.width, int((x + 1) * fx) + 1); ++sx) {
                const double wx = std::min((x + 1) * fx, sx + 1.0) - std::max(x * fx, double(sx));
                if (wx > 0)
                    for (int c = 0; c < 3; ++c) rows[(size_t(y) * w + x) * 3 + c] += wx * s.bgra[(size_t(y) * s.width + sx) * 4 + c];
            }
    double d = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) {
                double acc = 0;
                for (int sy = int(y * fy); sy < std::min(s.height, int((y + 1) * fy) + 1); ++sy) {
                    const double wy = std::min((y + 1) * fy, sy + 1.0) - std::max(y * fy, double(sy));
                    if (wy > 0) acc += wy * rows[(size_t(sy) * w + x) * 3 + c];
                }
                d += std::abs(t.bgra[(size_t(y) * w + x) * 4 + c] - acc / (fx * fy));
            }
    return d / (double(w) * h * 3);
}
