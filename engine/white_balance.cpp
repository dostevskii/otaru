// neutral_target, patch_mean: from SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6 (NeutralPick.swift),
// GPL-3.0-or-later; modified 2026-12-03 (NOTICE).
#include "engine/white_balance.hpp"

#include "engine/code_value.hpp"

#include <algorithm>
#include <cmath>

namespace otaru {

namespace {

// Robertson (1968) isotemperature lines (mired, u, v, slope t), as colour-science 0.4.7 (325 mired row corrected).
struct Iso {
    double r, u, v, t;
};
constexpr Iso kRob[31] = {
    {0, 0.18006, 0.26352, -0.24341},   {10, 0.18066, 0.26589, -0.25479},  {20, 0.18133, 0.26846, -0.26876},
    {30, 0.18208, 0.27119, -0.28539},  {40, 0.18293, 0.27407, -0.3047},   {50, 0.18388, 0.27709, -0.32675},
    {60, 0.18494, 0.28021, -0.35156},  {70, 0.18611, 0.28342, -0.37915},  {80, 0.1874, 0.28668, -0.40955},
    {90, 0.1888, 0.28997, -0.44278},   {100, 0.19032, 0.29326, -0.47888}, {125, 0.19462, 0.30141, -0.58204},
    {150, 0.19962, 0.30921, -0.70471}, {175, 0.20525, 0.31647, -0.84901}, {200, 0.21142, 0.32312, -1.0182},
    {225, 0.21807, 0.32909, -1.2168},  {250, 0.22511, 0.33439, -1.4512},  {275, 0.23247, 0.33904, -1.7298},
    {300, 0.2401, 0.34308, -2.0637},   {325, 0.24792, 0.34655, -2.4681},  {350, 0.25591, 0.34951, -2.9641},
    {375, 0.264, 0.352, -3.5814},      {400, 0.27218, 0.35407, -4.3633},  {425, 0.28039, 0.35577, -5.3762},
    {450, 0.28863, 0.35714, -6.7262},  {475, 0.29685, 0.35823, -8.5955},  {500, 0.30505, 0.35907, -11.324},
    {525, 0.3132, 0.35968, -15.628},   {550, 0.32129, 0.36011, -23.325},  {575, 0.32931, 0.36038, -40.77},
    {600, 0.33724, 0.36051, -116.45}};

Vec2 xy_to_uv(Vec2 xy) {   // CIE 1960 UCS
    const double d = -2 * xy[0] + 12 * xy[1] + 3;
    return {4 * xy[0] / d, 6 * xy[1] / d};
}
Vec2 uv_to_xy(Vec2 uv) {
    const double d = 2 * uv[0] - 8 * uv[1] + 4;
    return {3 * uv[0] / d, 2 * uv[1] / d};
}
Vec2 iso_dir(int k) {   // unit direction of isotemperature line k
    const double len = std::hypot(1.0, kRob[k].t);
    return {1.0 / len, kRob[k].t / len};
}
// signed distance of uv from line k (colour-science's di)
double iso_dist(Vec2 uv, int k) {
    const Vec2 d = iso_dir(k);
    return -(uv[0] - kRob[k].u) * d[1] + (uv[1] - kRob[k].v) * d[0];
}

}  // namespace

CctDuv xy_to_cct_duv(Vec2 xy) {
    const Vec2 uv = xy_to_uv(xy);
    int i = 30;
    for (int k = 1; k <= 30; ++k)
        if (iso_dist(uv, k) <= 0) {
            i = k;
            break;
        }
    const double cur = -std::min(iso_dist(uv, i), 0.0), prev = iso_dist(uv, i - 1);
    const double f = i == 1 ? 0.0 : cur / (prev + cur);
    const double T = 1e6 / (kRob[i - 1].r * f + kRob[i].r * (1 - f));
    const double ui = kRob[i - 1].u * f + kRob[i].u * (1 - f), vi = kRob[i - 1].v * f + kRob[i].v * (1 - f);
    const Vec2 di = iso_dir(i), dp = iso_dir(i - 1);
    double du = di[0] * (1 - f) + dp[0] * f, dv = di[1] * (1 - f) + dp[1] * f;
    const double len = std::hypot(du, dv);
    du /= len;
    dv /= len;
    return {T, -((uv[0] - ui) * du + (uv[1] - vi) * dv)};
}

Vec2 cct_duv_to_xy(double cct, double duv) {
    const double r = 1e6 / cct;
    int i = 29;
    for (int k = 1; k <= 30; ++k)
        if (r < kRob[k].r) {
            i = k - 1;
            break;
        }
    const double f = (kRob[i + 1].r - r) / (kRob[i + 1].r - kRob[i].r);
    double u = kRob[i].u * f + kRob[i + 1].u * (1 - f), v = kRob[i].v * f + kRob[i + 1].v * (1 - f);
    const Vec2 a = iso_dir(i), b = iso_dir(i + 1);
    const double du = a[0] * f + b[0] * (1 - f), dv = a[1] * f + b[1] * (1 - f);
    const double len = std::hypot(du, dv);
    u += du / len * -duv;
    v += dv / len * -duv;
    return uv_to_xy({u, v});
}

Mat3 wb_matrix(const Baked& baked, Vec2 as_shot_xy, Vec2 target_xy) {
    return baked.aces.xyz_to_rgb * von_kries(baked.cat02, xy_to_XYZ(target_xy), xy_to_XYZ(as_shot_xy)) * baked.aces.rgb_to_xyz;
}

namespace {

// (log R/G, log B/G) of the patch through the renderer's W for (cct, duv); its size max(|.|, |.|) is the residual
Vec2 grey_error(const Baked& baked, Vec2 as_shot_xy, Vec3 aces, CctDuv t) {
    const Vec3 o = wb_matrix(baked, as_shot_xy, cct_duv_to_xy(t.cct, t.duv)) * aces;
    return {std::log(o[0] / o[1]), std::log(o[2] / o[1])};
}
double size_of(Vec2 f) { return std::max(std::abs(f[0]), std::abs(f[1])); }   // NaN when f is

}  // namespace

std::optional<CctDuv> neutral_target(const Baked& baked, Vec2 as_shot_xy, Vec3 aces) {
    if (!std::isfinite(aces[0]) || !std::isfinite(aces[1]) || !std::isfinite(aces[2])) return std::nullopt;
    // SpektraLab's threshold: too dark to have a colour (the noise would be balanced)
    if (aces[1] <= 0.002 || aces[0] <= 0 || aces[2] <= 0) return std::nullopt;
    // M A W c = diag(LMS(as_shot) / LMS(target)) M A c must be k M A 1: LMS(target) ∝ LMS(as_shot) ∘ p ⊘ q
    const Vec3 p = baked.cat02 * (baked.aces.rgb_to_xyz * aces), q = baked.cat02 * (baked.aces.rgb_to_xyz * Vec3{1, 1, 1});
    const Vec3 a = baked.cat02 * xy_to_XYZ(as_shot_xy);
    Vec3 lms;
    for (int i = 0; i < 3; ++i) {
        lms[i] = a[i] * p[i] / q[i];
        if (!(lms[i] > 0)) return std::nullopt;   // no light makes this patch grey
    }
    CctDuv t = xy_to_cct_duv(XYZ_to_xy(inverse(baked.cat02) * lms));
    if (!std::isfinite(t.cct) || !(t.cct > 0) || !std::isfinite(t.duv)) return std::nullopt;
    // Robertson's round trip is not exact: Newton on (cct, duv), the Jacobian by small steps (as SpektraLab's decodeBalance).
    // At most 4 steps (T5-R2: down to 1e-8); a step that is not finite or does not lower the residual ends it, and the
    // best light so far (never worse than the closed form's) is the result.
    Vec2 f = grey_error(baked, as_shot_xy, aces, t);
    for (int step = 0; step < 4 && size_of(f) > 1e-8; ++step) {
        const double dk = t.cct * 1e-5, dd = 1e-6;
        const Vec2 fk = grey_error(baked, as_shot_xy, aces, {t.cct + dk, t.duv});
        const Vec2 fd = grey_error(baked, as_shot_xy, aces, {t.cct, t.duv + dd});
        const double j11 = (fk[0] - f[0]) / dk, j21 = (fk[1] - f[1]) / dk, j12 = (fd[0] - f[0]) / dd, j22 = (fd[1] - f[1]) / dd;
        const double det = j11 * j22 - j12 * j21;
        const CctDuv n{t.cct - (j22 * f[0] - j12 * f[1]) / det, t.duv - (j11 * f[1] - j21 * f[0]) / det};
        if (!std::isfinite(n.cct) || !(n.cct > 0) || !std::isfinite(n.duv)) break;
        const Vec2 nf = grey_error(baked, as_shot_xy, aces, n);
        if (!(size_of(nf) < size_of(f))) break;
        t = n;
        f = nf;
    }
    return t;
}

// patch_mean of any samples: one code, so floats and codes read as code_value (P17c-R5) or through a picture's transform (P17d-R3)
// are bit for bit the same
template <class T>
Vec3 patch_mean(Samples<T> rgb, int w, int h, Vec2 p, int radius) {
    const int cx = int(std::floor(p[0])), cy = int(std::floor(p[1]));
    Vec3 sum{};
    for (int y = cy - radius; y <= cy + radius; ++y)
        for (int x = cx - radius; x <= cx + radius; ++x) {
            const size_t i = (size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))) * 3;
            for (int c = 0; c < 3; ++c) sum[c] += double(rgb[i + size_t(c)]);
        }
    const double n = double(2 * radius + 1) * double(2 * radius + 1);
    return {sum[0] / n, sum[1] / n, sum[2] / n};
}

template Vec3 patch_mean<float>(Samples<float>, int, int, Vec2, int);
template Vec3 patch_mean<uint16_t>(Samples<uint16_t>, int, int, Vec2, int);
template Vec3 patch_mean<uint8_t>(Samples<uint8_t>, int, int, Vec2, int);

Vec3 patch_mean(std::span<const float> rgb, int w, int h, Vec2 p, int radius) { return patch_mean(Samples<float>{rgb}, w, h, p, radius); }
Vec3 patch_mean(std::span<const uint16_t> codes, int w, int h, Vec2 p, int radius) {
    return patch_mean(Samples<uint16_t>{codes}, w, h, p, radius);
}

}  // namespace otaru
