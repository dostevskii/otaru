#pragma once
// Test-only ruler for display colour: a monitor profile's matrix/TRC part -> D50 Lab, and dE2000 (research m6-display-scripts).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace dm {

inline uint32_t be32(const unsigned char* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
inline uint16_t be16(const unsigned char* p) { return uint16_t((p[0] << 8) | p[1]); }

// RGB (encoded) -> PCS XYZ (D50) from rXYZ/gXYZ/bXYZ and rTRC/gTRC/bTRC ('curv' only). ok is false when a tag is missing.
struct MtxModel {
    double m[3][3] = {};
    std::vector<double> trc[3];   // curv table, or one gamma value (stored negative)
    bool ok = false;

    explicit MtxModel(const std::filesystem::path& icc) {
        std::ifstream f(icc, std::ios::binary);
        std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (d.size() < 132) return;
        auto tag = [&](const char* sig) -> const unsigned char* {
            uint32_t n = be32(&d[128]);
            for (uint32_t i = 0; i < n && 132 + 12 * (i + 1) <= d.size(); ++i) {
                const unsigned char* e = &d[132 + 12 * i];
                if (std::memcmp(e, sig, 4) == 0 && size_t(be32(e + 4)) + be32(e + 8) <= d.size()) return &d[be32(e + 4)];
            }
            return nullptr;
        };
        const char* xyz[3] = {"rXYZ", "gXYZ", "bXYZ"};
        const char* tr[3] = {"rTRC", "gTRC", "bTRC"};
        for (int c = 0; c < 3; ++c) {
            const unsigned char* b = tag(xyz[c]);
            const unsigned char* t = tag(tr[c]);
            if (!b || !t || std::memcmp(t, "curv", 4) != 0) return;
            for (int r = 0; r < 3; ++r) m[r][c] = double(int32_t(be32(b + 8 + 4 * r))) / 65536.0;
            uint32_t n = be32(t + 8);
            if (n == 0) trc[c] = {1.0};
            else if (n == 1) trc[c] = {-be16(t + 12) / 256.0};
            else
                for (uint32_t i = 0; i < n; ++i) trc[c].push_back(be16(t + 12 + 2 * i) / 65535.0);
        }
        ok = true;
    }
    double lin(int c, double v) const {
        const auto& t = trc[c];
        v = std::clamp(v, 0.0, 1.0);
        if (t.size() == 1) return t[0] < 0 ? std::pow(v, -t[0]) : v;
        double x = v * double(t.size() - 1);
        size_t i = std::min(size_t(x), t.size() - 2);
        return t[i] + (x - double(i)) * (t[i + 1] - t[i]);
    }
    void to_lab(const float* rgb, double* lab) const {
        double l[3] = {lin(0, rgb[0]), lin(1, rgb[1]), lin(2, rgb[2])}, X[3];
        for (int r = 0; r < 3; ++r) X[r] = m[r][0] * l[0] + m[r][1] * l[1] + m[r][2] * l[2];
        const double w[3] = {0.9642, 1.0, 0.8249};
        auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
        double fx = f(X[0] / w[0]), fy = f(X[1] / w[1]), fz = f(X[2] / w[2]);
        lab[0] = 116 * fy - 16;
        lab[1] = 500 * (fx - fy);
        lab[2] = 200 * (fy - fz);
    }
};

inline double de2000(const double* a, const double* b) {
    const double d2r = 3.14159265358979323846 / 180;
    double C1 = std::hypot(a[1], a[2]), C2 = std::hypot(b[1], b[2]), Cm = (C1 + C2) / 2;
    double G = 0.5 * (1 - std::sqrt(std::pow(Cm, 7) / (std::pow(Cm, 7) + std::pow(25.0, 7))));
    double a1 = (1 + G) * a[1], a2 = (1 + G) * b[1];
    double c1 = std::hypot(a1, a[2]), c2 = std::hypot(a2, b[2]);
    auto hue = [&](double x, double y) { double h = std::atan2(y, x) / d2r; return h < 0 ? h + 360 : h; };
    double h1 = (c1 == 0) ? 0 : hue(a1, a[2]), h2 = (c2 == 0) ? 0 : hue(a2, b[2]);
    double dL = b[0] - a[0], dC = c2 - c1, dh = 0;
    if (c1 * c2 != 0) { dh = h2 - h1; if (dh > 180) dh -= 360; else if (dh < -180) dh += 360; }
    double dH = 2 * std::sqrt(c1 * c2) * std::sin(dh / 2 * d2r);
    double Lm = (a[0] + b[0]) / 2, cm = (c1 + c2) / 2, hm = h1 + h2;
    if (c1 * c2 != 0) { if (std::fabs(h1 - h2) <= 180) hm /= 2; else hm = (h1 + h2 < 360) ? (hm + 360) / 2 : (hm - 360) / 2; }
    double T = 1 - 0.17 * std::cos((hm - 30) * d2r) + 0.24 * std::cos(2 * hm * d2r) + 0.32 * std::cos((3 * hm + 6) * d2r) -
               0.20 * std::cos((4 * hm - 63) * d2r);
    double dTheta = 30 * std::exp(-std::pow((hm - 275) / 25, 2));
    double Rc = 2 * std::sqrt(std::pow(cm, 7) / (std::pow(cm, 7) + std::pow(25.0, 7)));
    double Sl = 1 + 0.015 * std::pow(Lm - 50, 2) / std::sqrt(20 + std::pow(Lm - 50, 2)), Sc = 1 + 0.045 * cm,
           Sh = 1 + 0.015 * cm * T;
    double Rt = -std::sin(2 * dTheta * d2r) * Rc;
    return std::sqrt(std::pow(dL / Sl, 2) + std::pow(dC / Sc, 2) + std::pow(dH / Sh, 2) + Rt * (dC / Sc) * (dH / Sh));
}

struct Stats { double mean, p99, max; };
inline Stats stats(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    double s = 0;
    for (double x : v) s += x;
    return {s / double(v.size()), v[size_t(0.99 * double(v.size() - 1))], v.back()};
}

}  // namespace dm
