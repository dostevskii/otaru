#include "display/display_color.hpp"

#include <algorithm>
#include <cmath>

namespace otaru::display {

DisplayLut identity_lut(int n) {
    DisplayLut lut;
    lut.n = n;
    lut.rgba.assign(size_t(n) * n * n * 4, 1.f);
    size_t k = 0;
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r, k += 4) {
                lut.rgba[k] = float(r) / float(n - 1);
                lut.rgba[k + 1] = float(g) / float(n - 1);
                lut.rgba[k + 2] = float(b) / float(n - 1);
            }
    return lut;
}

std::array<float, 3> lut_lookup(const DisplayLut& lut, std::array<float, 3> rgb) {
    const int n = lut.n;
    float f[3];
    int i0[3];
    for (int c = 0; c < 3; ++c) {
        float x = std::clamp(rgb[c], 0.f, 1.f) * float(n - 1);
        i0[c] = std::min(int(x), n - 2);
        f[c] = x - float(i0[c]);
    }
    auto at = [&](int dr, int dg, int db, int c) {
        return lut.rgba[(size_t(((i0[2] + db) * n + i0[1] + dg) * n + i0[0] + dr)) * 4 + c];
    };
    const float fr = f[0], fg = f[1], fb = f[2];
    std::array<float, 3> o;
    for (int c = 0; c < 3; ++c) {
        float c000 = at(0, 0, 0, c), c111 = at(1, 1, 1, c);
        float a, b, w0, w1, w2;   // the two inner vertices of the tetrahedron, entered along the largest then the middle fraction
        if (fr >= fg) {
            if (fg >= fb) { a = at(1, 0, 0, c); b = at(1, 1, 0, c); w0 = fr; w1 = fg; w2 = fb; }
            else if (fr >= fb) { a = at(1, 0, 0, c); b = at(1, 0, 1, c); w0 = fr; w1 = fb; w2 = fg; }
            else { a = at(0, 0, 1, c); b = at(1, 0, 1, c); w0 = fb; w1 = fr; w2 = fg; }
        } else {
            if (fb >= fg) { a = at(0, 0, 1, c); b = at(0, 1, 1, c); w0 = fb; w1 = fg; w2 = fr; }
            else if (fb >= fr) { a = at(0, 1, 0, c); b = at(0, 1, 1, c); w0 = fg; w1 = fb; w2 = fr; }
            else { a = at(0, 1, 0, c); b = at(1, 1, 0, c); w0 = fg; w1 = fr; w2 = fb; }
        }
        o[c] = c000 + w0 * (a - c000) + w1 * (b - a) + w2 * (c111 - b);
    }
    return o;
}

std::optional<Mat3> icc_primaries(std::span<const uint8_t> icc) {
    const auto be32 = [&](uint64_t at) {
        return uint32_t(icc[at]) << 24 | uint32_t(icc[at + 1]) << 16 | uint32_t(icc[at + 2]) << 8 | icc[at + 3];
    };
    if (icc.size() < 132) return std::nullopt;   // the header and the tag count
    const uint64_t count = be32(128);
    if (132 + 12 * count > icc.size()) return std::nullopt;
    constexpr uint32_t kTags[3] = {0x7258595A, 0x6758595A, 0x6258595A}, kXyz = 0x58595A20;   // rXYZ gXYZ bXYZ, 'XYZ '
    Mat3 m;
    for (int c = 0; c < 3; ++c) {
        uint64_t e = 132;   // the first table entry with the tag's signature
        while (e < 132 + 12 * count && be32(e) != kTags[c]) e += 12;
        if (e == 132 + 12 * count) return std::nullopt;
        const uint64_t at = be32(e + 4);
        if (be32(e + 8) < 20 || at + 20 > icc.size() || be32(at) != kXyz) return std::nullopt;
        for (int r = 0; r < 3; ++r) m.m[r][c] = int32_t(be32(at + 8 + 4 * uint64_t(r))) / 65536.0;   // s15Fixed16
    }
    return m;
}

Mat3 ui_matrix(const Mat3& monitor_xyz_d50) {
    static const Mat3 kSrgbD50{
        {{{0.4360747, 0.3850649, 0.1430804}, {0.2225045, 0.7168786, 0.0606169}, {0.0139322, 0.0971045, 0.7141733}}}};
    return inverse(monitor_xyz_d50) * kSrgbD50;
}

uint32_t to_monitor(uint32_t rgb, const Mat3& m) {
    Vec3 lin;
    for (int k = 0; k < 3; ++k) {
        const double c = double((rgb >> (16 - 8 * k)) & 255u) / 255.0;
        lin[size_t(k)] = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }
    const Vec3 out = m * lin;
    uint32_t o = 0;
    for (int k = 0; k < 3; ++k) {
        const double l = out[size_t(k)] > 0 ? std::min(out[size_t(k)], 1.0) : 0.0;   // NaN (a degenerate profile): 0
        const double e = l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055;
        o |= uint32_t(std::lround(e * 255)) << (16 - 8 * k);
    }
    return o;
}

}  // namespace otaru::display
