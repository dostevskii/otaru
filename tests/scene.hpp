#pragma once
// The bit-exact guard's synthetic scene and hash (P5-R10), shared by test_bitexact and test_stage_cache.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// FNV-1a 64 of the float bit patterns.
inline uint64_t fnv1a64(std::span<const float> v) {
    uint64_t h = 14695981039346656037ull;
    for (float f : v) {
        unsigned char b[sizeof f];
        std::memcpy(b, &f, sizeof f);
        for (unsigned char c : b) {
            h ^= c;
            h *= 1099511628211ull;
        }
    }
    return h;
}

// Deterministic scene: every value is a double formula of (x, y, channel), cast to float. Smooth grade
// 0.18 * 2^(4 sin(0.013x + a_c) cos(0.021y + b_c)), a few bright points (50..200, for halation / glare / mist) and a
// saturated band. No random numbers, no negative values.
inline std::vector<float> scene(int w, int h) {
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    constexpr double ph_a[3] = {0.0, 0.35, 0.8}, ph_b[3] = {0.0, -0.3, 0.5};
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c)
                v[(size_t(y) * w + x) * 3 + c] =
                    float(0.18 * std::exp2(4.0 * std::sin(0.013 * x + ph_a[c]) * std::cos(0.021 * y + ph_b[c])));
    // bright points: (fx, fy, value), a 3x3 square each, channels scaled 1, 0.9, 0.8
    constexpr double pts[5][3] = {{0.20, 0.30, 200.0}, {0.55, 0.25, 120.0}, {0.75, 0.70, 80.0}, {0.35, 0.80, 50.0}, {0.90, 0.15, 150.0}};
    for (const auto& p : pts) {
        const int cx = int(p[0] * w), cy = int(p[1] * h);
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= w || y >= h) continue;
                for (int c = 0; c < 3; ++c) v[(size_t(y) * w + x) * 3 + c] = float(p[2] * (1.0 - 0.1 * c));
            }
    }
    // saturated red-orange band over rows 55..60 percent, modulated along x
    for (int y = int(0.55 * h); y < int(0.60 * h); ++y)
        for (int x = 0; x < w; ++x) {
            const double m = 0.75 + 0.25 * std::sin(0.05 * x);
            float* q = &v[(size_t(y) * w + x) * 3];
            q[0] = float(2.0 * m);
            q[1] = float(0.25 * m);
            q[2] = float(0.01 * m);
        }
    return v;
}
