// lens_sony_jpeg (plan 20 task 3 Step 4, P20-R5, P20-R7 reference 3): what Sony's lens entries mean, against the camera's own JPEG.
// The CC0 Sony A7 IV's embedded JPEG (camera settings 0x7031 = 272, 0x7034 = 1, 0x7036 = 17) is the answer key when the camera
// corrected it. Method (CPU):
//  - the JPEG (read_preview, upright) stretched to the RAW's size (bilinear), its luminance sRGB-encoded;
//  - the decode corrected by each hypothesis (none; knots at i/(n-1), A; at (i+0.5)/(n-1), B), its luminance sRGB-encoded (NCC is blind
//    to the tone);
//  - on eight rays at radii 0.2..0.95 of the half-diagonal, 64 x 64 patches of the decode matched in the JPEG by normalised cross
//    correlation (a 1/4 scale search, then full scale, the peak's sub-pixel by a parabola);
//  - a global scale and shift taken out by least squares; the RMS of the radial residual in % of the half-diagonal.
// Lateral CA (0x7034 non-zero: R and B against G per patch, JPEG against OTARU with CA on and off) and vignetting (0x7031 non-zero:
// 16 x 16 blocks, the camera's tone curve taken out, the residual by radius) are measured too. 2026-12-09: distortion A (0.0099 %;
// none 0.0311 %, B 0.0112 %); CA on 0.039 px against off 0.037 px (not better: unverified); vignetting at r >= 0.7 on -0.229 stop,
// off +0.056 stop (the JPEG is not corrected by this V: unverified). --explore prints every patch.
// argv: <Sony_ILCE-7M4_14bit_32.ARW> [--explore]; plan 20b: <RAW> --brand olympus|panasonic|fuji [--explore] [--vignetting-only] (run_brand)
#include "check.hpp"
#include "engine/lens.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

using namespace otaru;
using namespace otaru::raw;

namespace {

struct Plane {
    int w = 0, h = 0;
    std::vector<float> v;
    float at(int x, int y) const { return v[size_t(y) * size_t(w) + size_t(x)]; }
};

double srgb_encode(double y) {
    y = std::clamp(y, 0.0, 1.0);
    return y <= 0.0031308 ? 12.92 * y : 1.055 * std::pow(y, 1 / 2.4) - 0.055;
}
double srgb_decode(double e) { return e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4); }

// channel k (0 R, 1 G, 2 B, 3 luminance) of ACES2065-1 floats; luminance by AP0's Y row
Plane aces_plane(const std::vector<float>& rgb, int w, int h, int k, bool encode) {
    Plane p{w, h, std::vector<float>(size_t(w) * size_t(h))};
    for (size_t i = 0; i < p.v.size(); ++i) {
        const float* q = &rgb[i * 3];
        const double y = k < 3 ? q[k] : 0.3439664498 * q[0] + 0.7281660966 * q[1] - 0.0721325464 * q[2];
        p.v[i] = float(encode ? srgb_encode(y) : y);
    }
    return p;
}

struct Rect { double x0, y0, w, h; };   // what the JPEG covers, in decode px (plan 20b: the Olympus crop, an aspect that differs)

// channel k (0 R, 1 G, 2 B, 3 luminance) of the JPEG stretched to w x h (bilinear on pixel centres), sRGB-encoded or linear.
// cover (plan 20b): the JPEG stretched onto that rectangle of the w x h plane instead (outside it, its edge clamped)
Plane jpeg_plane(const Preview& j, int w, int h, int k, bool encode, const Rect* cover = nullptr) {
    const Rect c = cover ? *cover : Rect{0, 0, double(w), double(h)};
    const auto lin = [&](int x, int y, int c) { return srgb_decode(j.bgra[(size_t(y) * size_t(j.width) + size_t(x)) * 4 + size_t(2 - c)] / 255.0); };
    const auto value = [&](int x, int y) {
        return k < 3 ? lin(x, y, k) : 0.2126 * lin(x, y, 0) + 0.7152 * lin(x, y, 1) + 0.0722 * lin(x, y, 2);
    };
    std::vector<double> src(size_t(j.width) * size_t(j.height));
    for (int y = 0; y < j.height; ++y)
        for (int x = 0; x < j.width; ++x) src[size_t(y) * size_t(j.width) + size_t(x)] = value(x, y);
    Plane p{w, h, std::vector<float>(size_t(w) * size_t(h))};
    for (int y = 0; y < h; ++y) {
        const double fy = std::clamp((y + 0.5 - c.y0) * j.height / c.h - 0.5, 0.0, j.height - 1.0);
        const int y0 = std::min(int(fy), j.height - 2);
        const double ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const double fx = std::clamp((x + 0.5 - c.x0) * j.width / c.w - 0.5, 0.0, j.width - 1.0);
            const int x0 = std::min(int(fx), j.width - 2);
            const double tx = fx - x0;
            const double* r0 = &src[size_t(y0) * size_t(j.width) + size_t(x0)];
            const double* r1 = r0 + j.width;
            const double v = (r0[0] * (1 - tx) + r0[1] * tx) * (1 - ty) + (r1[0] * (1 - tx) + r1[1] * tx) * ty;
            p.v[size_t(y) * size_t(w) + size_t(x)] = float(encode ? srgb_encode(v) : v);
        }
    }
    return p;
}

Plane quarter(const Plane& a) {   // 4 x 4 box
    Plane q{a.w / 4, a.h / 4, {}};
    q.v.resize(size_t(q.w) * size_t(q.h));
    for (int y = 0; y < q.h; ++y)
        for (int x = 0; x < q.w; ++x) {
            double s = 0;
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) s += a.at(4 * x + i, 4 * y + j);
            q.v[size_t(y) * size_t(q.w) + size_t(x)] = float(s / 16);
        }
    return q;
}

// NCC of the n x n patch of a at (ax, ay) (top left) and of b at (bx, by); -2 outside b
double ncc(const Plane& a, int ax, int ay, const Plane& b, int bx, int by, int n) {
    if (bx < 0 || by < 0 || bx + n > b.w || by + n > b.h || ax < 0 || ay < 0 || ax + n > a.w || ay + n > a.h) return -2;
    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    for (int y = 0; y < n; ++y) {
        const float* pa = &a.v[size_t(ay + y) * size_t(a.w) + size_t(ax)];
        const float* pb = &b.v[size_t(by + y) * size_t(b.w) + size_t(bx)];
        for (int x = 0; x < n; ++x) {
            const double u = pa[x], v = pb[x];
            sa += u, sb += v, saa += u * u, sbb += v * v, sab += u * v;
        }
    }
    const double m = double(n) * n, va = saa - sa * sa / m, vb = sbb - sb * sb / m;
    if (va <= 0 || vb <= 0) return -2;
    return (sab - sa * sb / m) / std::sqrt(va * vb);
}

double patch_std(const Plane& a, int ax, int ay, int n) {
    double s = 0, ss = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const double u = a.at(ax + x, ay + y);
            s += u, ss += u * u;
        }
    const double m = double(n) * n;
    return std::sqrt(std::max(0.0, ss / m - (s / m) * (s / m)));
}

struct Match {
    bool ok = false;
    double dx = 0, dy = 0, score = 0;   // where the patch centred at (cx, cy) of a sits in b: (cx + dx, cy + dy)
};

// The patch of a centred at (cx, cy), n x n at full scale, in b: a search of +-range px at full scale, then sub-pixel.
// coarse: the 1/4-scale planes (null: search at full scale only, step 1)
Match match(const Plane& a, const Plane& b, const Plane* qa, const Plane* qb, int cx, int cy, int n, int range, Match hint = {}) {
    int bx = 0, by = 0;
    if (qa && qb) {
        const int qn = n / 4, qx = cx / 4 - qn / 2, qy = cy / 4 - qn / 2, qr = range / 4;
        double best = -3;
        for (int dy = -qr; dy <= qr; ++dy)
            for (int dx = -qr; dx <= qr; ++dx) {
                const double s = ncc(*qa, qx, qy, *qb, qx + dx, qy + dy, qn);
                if (s > best) best = s, bx = 4 * dx, by = 4 * dy;
            }
        range = 6;
    } else if (hint.ok) {
        bx = int(std::lround(hint.dx)), by = int(std::lround(hint.dy));
    }
    const int ax = cx - n / 2, ay = cy - n / 2;
    double best = -3;
    int fx = 0, fy = 0;
    for (int dy = by - range; dy <= by + range; ++dy)
        for (int dx = bx - range; dx <= bx + range; ++dx) {
            const double s = ncc(a, ax, ay, b, ax + dx, ay + dy, n);
            if (s > best) best = s, fx = dx, fy = dy;
        }
    Match m;
    if (best < -1) return m;
    const auto sub = [&](double l, double c, double r) {
        const double d = l - 2 * c + r;
        return d < 0 ? std::clamp(0.5 * (l - r) / d, -0.5, 0.5) : 0.0;
    };
    const double l = ncc(a, ax, ay, b, ax + fx - 1, ay + fy, n), r = ncc(a, ax, ay, b, ax + fx + 1, ay + fy, n);
    const double u = ncc(a, ax, ay, b, ax + fx, ay + fy - 1, n), d = ncc(a, ax, ay, b, ax + fx, ay + fy + 1, n);
    m.ok = l > -1 && r > -1 && u > -1 && d > -1;
    m.dx = fx + sub(l, best, r);
    m.dy = fy + sub(u, best, d);
    m.score = best;
    return m;
}

struct Point {
    double x, y;   // patch centre in the decode
    Match m;       // its place in the JPEG
};

constexpr int kN = 64, kRange = 256;   // patch side and search range, full-scale px
constexpr double kMinScore = 0.8, kMinStd = 0.02;

// Eight rays: the four sides' and the four corners' directions (so the far radii reach 0.95), radii 0.2..0.95 of the half-diagonal;
// a patch must lie inside the frame (the search skips places outside the JPEG)
std::vector<Point> patches(int w, int h) {
    std::vector<Point> out;
    const double cx = w / 2.0, cy = h / 2.0, half = std::hypot(cx, cy), pi = std::numbers::pi, k = std::atan2(h, w);
    for (const double a : {0.0, k, pi / 2, pi - k, pi, pi + k, 3 * pi / 2, 2 * pi - k}) {
        for (double rho : {0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95}) {
            const double x = cx + rho * half * std::cos(a), y = cy + rho * half * std::sin(a);
            const int m = kN / 2 + 4;
            if (x < m || y < m || x > w - m || y > h - m) continue;
            out.push_back({x, y, {}});
        }
    }
    return out;
}

struct Fit {
    int used = 0;
    double scale = 1, tx = 0, ty = 0, rms_pct = 0, max_pct = 0;
};

// y = s x + t (x, y about the centre) by least squares over the matched points; the radial residual's RMS in % of the half-diagonal
Fit fit(const std::vector<Point>& pts, int w, int h, bool print, const char* what) {
    const double cx = w / 2.0, cy = h / 2.0, half = std::hypot(cx, cy);
    std::vector<const Point*> ok;
    for (const Point& p : pts)
        if (p.m.ok && p.m.score >= kMinScore) ok.push_back(&p);
    Fit f;
    f.used = int(ok.size());
    if (ok.size() < 6) return f;
    double mx = 0, my = 0, nx = 0, ny = 0;
    for (const Point* p : ok) {
        mx += p->x - cx, my += p->y - cy;
        nx += p->x + p->m.dx - cx, ny += p->y + p->m.dy - cy;
    }
    const double n = double(ok.size());
    mx /= n, my /= n, nx /= n, ny /= n;
    double sxy = 0, sxx = 0;
    for (const Point* p : ok) {
        const double ax = p->x - cx - mx, ay = p->y - cy - my, bx = p->x + p->m.dx - cx - nx, by = p->y + p->m.dy - cy - ny;
        sxy += ax * bx + ay * by;
        sxx += ax * ax + ay * ay;
    }
    f.scale = sxy / sxx;
    f.tx = nx - f.scale * mx;
    f.ty = ny - f.scale * my;
    double ss = 0;
    for (const Point* p : ok) {
        const double x = p->x - cx, y = p->y - cy, r = std::hypot(x, y);
        const double ex = p->x + p->m.dx - cx - (f.scale * x + f.tx), ey = p->y + p->m.dy - cy - (f.scale * y + f.ty);
        const double radial = (ex * x + ey * y) / r;
        ss += radial * radial;
        f.max_pct = std::max(f.max_pct, std::abs(radial) / half * 100);
        if (print)
            std::printf("  %s r %.3f: radial residual %+8.3f px (score %.3f)\n", what, r / half, radial, p->m.score);
    }
    f.rms_pct = std::sqrt(ss / n) / half * 100;
    return f;
}

double median_of(std::vector<double> v) {
    if (v.empty()) return std::numeric_limits<double>::quiet_NaN();
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// Vignetting against the JPEG: 16 x 16 blocks of the decode's linear Y (o) and of the JPEG's linear Y (j, at the place the fit gives),
// fairly flat ones only (std under kFlat of the mean in both: a block mean must not hang on the alignment); the camera's tone curve T (log2 j against log2 o) from the blocks inside r 0.4
// (0.1-stop bins, their medians, linear between); per block log2 j - T(log2 o), 0 where the decode's gain matches the camera's.
// Prints the median per 0.1 of radius and returns the median over r >= 0.7.
// Plan 20b: the tone curve from inside r inner_r, the median returned over r >= outer_from; by_bin: the ten medians (NaN: under 10 blocks).
double vignetting_outer(const Plane& o, const Plane& j, const Fit& f, int w, int h, const char* what, double inner_r = 0.4,
                        double outer_from = 0.7, std::vector<double>* by_bin = nullptr) {
    constexpr int B = 16;
    constexpr double kBin = 0.25, kFlat = 0.25;   // stops; std over mean
    const double cx = w / 2.0, cy = h / 2.0, half = std::hypot(cx, cy);
    struct Block { double r, lo, lj; };
    std::vector<Block> blocks;
    const auto stats = [&](const Plane& p, int x0, int y0, double& mean) {
        double s = 0, ss = 0;
        for (int y = y0; y < y0 + B; ++y)
            for (int x = x0; x < x0 + B; ++x) {
                const double u = p.at(x, y);
                s += u, ss += u * u;
            }
        mean = s / (B * B);
        return std::sqrt(std::max(0.0, ss / (B * B) - mean * mean));
    };
    for (int y0 = 0; y0 + B <= h; y0 += B)
        for (int x0 = 0; x0 + B <= w; x0 += B) {
            const double x = x0 + B / 2.0 - cx, y = y0 + B / 2.0 - cy;
            const int jx = int(std::lround(cx + f.scale * x + f.tx - B / 2.0)), jy = int(std::lround(cy + f.scale * y + f.ty - B / 2.0));
            if (jx < 0 || jy < 0 || jx + B > w || jy + B > h) continue;
            double mo = 0, mj = 0;
            const double so = stats(o, x0, y0, mo), sj = stats(j, jx, jy, mj);
            if (!(mo > 1e-4 && mj > 1e-4 && so < kFlat * mo && sj < kFlat * mj)) continue;
            blocks.push_back({std::hypot(x, y) / half, std::log2(mo), std::log2(mj)});
        }
    double lo_min = 1e9, lo_max = -1e9;
    for (const Block& b : blocks) lo_min = std::min(lo_min, b.lo), lo_max = std::max(lo_max, b.lo);
    const int nb = int((lo_max - lo_min) / kBin) + 1;
    std::vector<std::vector<double>> bins(size_t(std::max(nb, 1)));
    size_t inner = 0;
    for (const Block& b : blocks)
        if (b.r < inner_r) bins[size_t((b.lo - lo_min) / kBin)].push_back(b.lj), ++inner;
    std::vector<std::pair<double, double>> curve;   // (log2 o at the bin's centre, median log2 j)
    for (int i = 0; i < nb; ++i)
        if (bins[size_t(i)].size() >= 10) curve.push_back({lo_min + (i + 0.5) * kBin, median_of(bins[size_t(i)])});
    std::printf("  vignetting %s: log2 OTARU %.2f..%.2f, %zu flat blocks inside r %.2f\n", what, lo_min, lo_max, inner, inner_r);
    const auto tone = [&](double x, double& t) {
        for (size_t i = 0; i + 1 < curve.size(); ++i)
            if (x >= curve[i].first && x <= curve[i + 1].first) {
                const double a = (x - curve[i].first) / (curve[i + 1].first - curve[i].first);
                t = curve[i].second + a * (curve[i + 1].second - curve[i].second);
                return true;
            }
        return false;
    };
    std::vector<std::vector<double>> rad(10);
    std::vector<double> outer;
    for (const Block& b : blocks) {
        double t = 0;
        if (!tone(b.lo, t)) continue;
        rad[size_t(std::min(9, int(b.r * 10)))].push_back(b.lj - t);
        if (b.r >= outer_from) outer.push_back(b.lj - t);
    }
    std::printf("  vignetting %s: %zu flat blocks, tone curve %zu bins; median log2(JPEG / T(OTARU)) by radius:", what, blocks.size(),
                curve.size());
    for (size_t i = 0; i < rad.size(); ++i)
        if (!rad[i].empty()) std::printf(" %.1f:%+.3f(%zu)", i / 10.0, median_of(rad[i]), rad[i].size());
    std::printf("\n");
    if (by_bin) {
        by_bin->clear();
        for (const auto& b : rad) by_bin->push_back(b.size() >= 10 ? median_of(b) : std::numeric_limits<double>::quiet_NaN());
    }
    return median_of(outer);
}

// zv1 (lens_sony_zv1, plan 20 Q2): the same measurement on strongly distorted ZV-1 files; the rulings are not coupled to the flags,
// the numbers are printed and only what the data supports is asserted.
void run(const std::string& file, bool explore, bool zv1) {
    std::printf("== %s\n", std::filesystem::path(file).filename().string().c_str());
    const LensFileInfo info = read_lens(file);
    const LensTags& t = info.tags;
    std::printf("settings 0x7031=%d 0x7034=%d 0x7036=%d; entries 0x7032=%zu 0x7035=%zu 0x7037=%zu\n", t.sony_vig_set.value_or(-1),
                t.sony_ca_set.value_or(-1), t.sony_dist_set.value_or(-1), t.sony_vig.size(), t.sony_ca.size(), t.sony_dist.size());
    const LinearImage img = decode_as_shot(file);
    const int w = img.width, h = img.height;
    const Preview jp = upright(read_preview(file));
    std::printf("decode %d x %d, JPEG %d x %d (upright)\n", w, h, jp.width, jp.height);
    const Plane jl = jpeg_plane(jp, w, h, 3, true), qj = quarter(jl);

    // one hypothesis: the decode through the profile (nullptr: as it is), its luminance matched in the JPEG
    const auto corrected = [&](const std::shared_ptr<const LensProfile>& p, const LensCorrection& s) {
        if (!p) return aces_floats(img);
        const LensMap m(*p, s, w, h);
        std::printf("  zoom %.6f\n", m.zoom());
        return apply_lens_geometry(Samples<uint16_t>{img.codes}, w, h, &m, Geometry{}, Transform{});
    };
    LensCorrection dist_only;
    dist_only.ca = false;
    dist_only.vignetting = 0;
    struct Hyp {
        const char* name;
        std::shared_ptr<const LensProfile> p;
    };
    const Hyp hyps[] = {{"none", nullptr},
                        {"A (i/(n-1))", sony_profile_for_test(t, 0, false, false)},
                        {"B ((i+0.5)/(n-1))", sony_profile_for_test(t, 0.5, false, false)}};
    double rms[3] = {};
    const int chosen = kSonyKnotOffset == 0 ? 1 : 2;   // the hypothesis engine/lens.hpp holds
    std::vector<Point> best_pts;
    Fit fit_c;
    for (int k = 0; k < 3; ++k) {
        std::printf("hypothesis %s\n", hyps[k].name);
        const std::vector<float> rgb = corrected(hyps[k].p, dist_only);
        const Plane l = aces_plane(rgb, w, h, 3, true), ql = quarter(l);
        std::vector<Point> pts = patches(w, h);
        int flat = 0;
        for (Point& p : pts) {
            const int px = int(std::lround(p.x)), py = int(std::lround(p.y));
            p.x = px, p.y = py;
            if (patch_std(l, px - kN / 2, py - kN / 2, kN) < kMinStd) {
                ++flat;
                continue;
            }
            p.m = match(l, jl, &ql, &qj, px, py, kN, kRange);
        }
        const Fit f = fit(pts, w, h, explore, hyps[k].name);
        rms[k] = f.rms_pct;
        std::printf("  patches %zu (flat %d), used %d; scale %.6f shift %.2f %.2f px; radial residual RMS %.4f %% (max %.4f %%) of the "
                    "half-diagonal\n", pts.size(), flat, f.used, f.scale, f.tx, f.ty, f.rms_pct, f.max_pct);
        CHECK(f.used >= (zv1 ? 15 : 30));   // the ZV-1's embedded JPEG is 1616 x 1080 (3.4 x smaller than the decode): fewer patches match
        if (k == chosen) best_pts = pts, fit_c = f;
    }
    // Step 4's ruling (2026-12-09, release): none 0.0311 %, A 0.0099 %, B 0.0112 % (50, 50, 49 patches): the camera corrected its
    // JPEG's distortion. The chosen constant: within 4 x its measured residual and 0.1 %, and under no correction. Final review M3: that is
    // all this data supports. A (SpektraLab's i / (n - 1)) and B differ by 0.0013 %, below the 50 patches' sub-pixel NCC noise (about 0.05
    // px), so they are not told apart here; a strongly distorted sample (a ZV-1 RAW with its JPEG) is needed to separate them.
    // 2026-12-09, three ZV-1 files (_DSC0523, _DSC0530, _DSC0545; none / A / B in %): 2.170 / 1.986 / 2.355, 0.671 / 0.283 / 0.217,
    // 1.740 / 0.589 / 0.583. A < none on all three; A and B do not separate (A wins one by 0.37, B wins two by 0.066 and 0.005, and the
    // residual floor of 0.2-0.6 % from the 1616 x 1080 JPEG is far above the differences): only A < none is asserted.
    if (zv1) {
        std::printf("ZV1 RESULT distortion RMS %%: none %.4f A %.4f B %.4f (A-B %+.4f)\n", rms[0], rms[1], rms[2], rms[1] - rms[2]);
        CHECK(rms[1] < rms[0]);
    } else {
        CHECK(rms[chosen] <= 4 * 0.0099 && rms[chosen] < 0.1);
        CHECK(rms[chosen] < rms[0]);
    }

    // Lateral CA (0x7034 = 1) and vignetting (0x7031 = 272), at the chosen knots. Neither met Step 4's bar on 2026-12-09, so
    // kSonyCaVerified and kSonyVignettingVerified stay false; these checks keep that ruling in step with the measurement.
    const auto radial_shift = [&](const Plane& a, const Plane& b, int cx, int cy) {   // b's patch against a's, radial px
        const Match m = match(a, b, nullptr, nullptr, cx, cy, kN, 3, Match{true, 0, 0, 0});
        const double x = cx - w / 2.0, y = cy - h / 2.0, r = std::hypot(x, y);
        return m.ok ? (m.dx * x + m.dy * y) / r : std::numeric_limits<double>::quiet_NaN();
    };
    LensCorrection ca_on = dist_only, vig_on = dist_only;
    ca_on.ca = true;
    vig_on.vignetting = 100;
    const auto p_ca = sony_profile_for_test(t, kSonyKnotOffset, true, false), p_vig = sony_profile_for_test(t, kSonyKnotOffset, false, true);
    // the P20-R3 rule (above 0 over [0, 1.6], the end tangent included) keeps the file's real entries
    if (zv1) std::printf("ZV1 profile entries kept: CA %d vignetting %d\n", int(p_ca && p_ca->red && p_ca->blue), int(p_vig && p_vig->vignetting));
    else CHECK(p_ca && p_ca->red && p_ca->blue && p_vig && p_vig->vignetting);
    if (!(p_ca && p_ca->red && p_vig && p_vig->vignetting)) return;
    std::vector<double> e_on, e_off, e_on_hi, e_off_hi;
    {
        const Plane jr = jpeg_plane(jp, w, h, 0, true), jg = jpeg_plane(jp, w, h, 1, true), jb = jpeg_plane(jp, w, h, 2, true);
        const std::vector<float> on = corrected(p_ca, ca_on), off = corrected(p_ca, dist_only);
        const Plane onr = aces_plane(on, w, h, 0, true), ong = aces_plane(on, w, h, 1, true), onb = aces_plane(on, w, h, 2, true);
        const Plane ofr = aces_plane(off, w, h, 0, true), ofg = aces_plane(off, w, h, 1, true), ofb = aces_plane(off, w, h, 2, true);
        for (const Point& p : best_pts) {
            if (!p.m.ok || p.m.score < kMinScore) continue;
            const int x = int(p.x), y = int(p.y), jx = int(std::lround(p.x + p.m.dx)), jy = int(std::lround(p.y + p.m.dy));
            for (int c = 0; c < 2; ++c) {
                const double sj = radial_shift(jg, c == 0 ? jr : jb, jx, jy);
                const double so = radial_shift(ong, c == 0 ? onr : onb, x, y), sf = radial_shift(ofg, c == 0 ? ofr : ofb, x, y);
                if (!std::isfinite(sj) || !std::isfinite(so) || !std::isfinite(sf)) continue;
                e_on.push_back(std::abs(so - sj)), e_off.push_back(std::abs(sf - sj));
                if (std::hypot(x - w / 2.0, y - h / 2.0) / std::hypot(w / 2.0, h / 2.0) >= 0.8)
                    e_on_hi.push_back(std::abs(so - sj)), e_off_hi.push_back(std::abs(sf - sj));
                if (explore)
                    std::printf("  CA %s r %.3f: JPEG %+6.3f, OTARU on %+6.3f, off %+6.3f px\n", c == 0 ? "R-G" : "B-G",
                                std::hypot(x - w / 2.0, y - h / 2.0) / std::hypot(w / 2.0, h / 2.0), sj, so, sf);
            }
        }
    }
    const double ca_on_px = median_of(e_on), ca_off_px = median_of(e_off);
    std::printf("CA: %zu channel patches; median |OTARU on - JPEG| %.3f px, |OTARU off - JPEG| %.3f px\n", e_on.size(), ca_on_px, ca_off_px);
    if (zv1)
        std::printf("ZV1 RESULT CA r>=0.8 (%zu channel patches): median |OTARU on - JPEG| %.3f px, off %.3f px; all radii on %.3f off %.3f\n",
                    e_on_hi.size(), median_of(e_on_hi), median_of(e_off_hi), ca_on_px, ca_off_px);
    else CHECK(!(ca_on_px <= 0.25 && ca_on_px < ca_off_px) == !kSonyCaVerified);
    {
        const std::vector<float> on = corrected(p_vig, vig_on), off = corrected(p_vig, dist_only);
        const Plane ol = aces_plane(on, w, h, 3, false), fl = aces_plane(off, w, h, 3, false), jlin = jpeg_plane(jp, w, h, 3, false);
        const double von = vignetting_outer(ol, jlin, fit_c, w, h, "on"), voff = vignetting_outer(fl, jlin, fit_c, w, h, "off");
        std::printf("vignetting: median log2(JPEG / T(OTARU)) at r >= 0.7: on %+.3f stop, off %+.3f stop\n", von, voff);
        CHECK(std::isfinite(von) && std::isfinite(voff));
        if (zv1) std::printf("ZV1 RESULT vignetting r>=0.7: on %+.3f stop, off %+.3f stop\n", von, voff);
        else CHECK(!(std::abs(von) <= 0.1 && std::abs(von) < std::abs(voff)) == !kSonyVignettingVerified);
    }
}

// Plan 20b task 2, the brand tests' measurement: the research's (analyze.py, findings "Geometry"), on this test's planes. A dense grid
// on the JPEG, its points found by a coarse 14 x 10 pass (the 1/4 search) whose free radial polynomial then predicts each point of the
// 34 x 24 pass (search +-10 px); the matches trimmed against that polynomial (MAD, four rounds); then j = c + mu q (the research's
// "none": scale and the centre free) over the kept points, the RMS of the 2D residual in % of the decode's half-diagonal.
struct Pair { double x, y, jx, jy; };   // a decode point and where it sits in the JPEG plane

// The free radial polynomial j - centre = (cx, cy) + q (a2 + a3 r^2 + a4 r^4 + a5 r^6), q = p - centre, r = |q| / N (linear least
// squares, a 6 x 6 normal system); the residual distance of every point
std::vector<double> poly_fit(const std::vector<Pair>& v, const std::vector<char>& keep, double cx, double cy, double N, double (&a)[6]) {
    double m[6][7] = {};
    const auto rows = [&](const Pair& p, double (&rx)[6], double (&ry)[6]) {
        const double qx = p.x - cx, qy = p.y - cy, r2 = (qx * qx + qy * qy) / (N * N);
        const double s[4] = {1, r2, r2 * r2, r2 * r2 * r2};
        rx[0] = 1, rx[1] = 0, ry[0] = 0, ry[1] = 1;
        for (int i = 0; i < 4; ++i) rx[2 + i] = qx * s[i], ry[2 + i] = qy * s[i];
    };
    for (size_t k = 0; k < v.size(); ++k) {
        if (!keep[k]) continue;
        double rx[6], ry[6];
        rows(v[k], rx, ry);
        for (int i = 0; i < 6; ++i) {
            for (int j = 0; j < 6; ++j) m[i][j] += rx[i] * rx[j] + ry[i] * ry[j];
            m[i][6] += rx[i] * (v[k].jx - cx) + ry[i] * (v[k].jy - cy);
        }
    }
    for (int c = 0; c < 6; ++c) {   // Gauss-Jordan, partial pivot
        int p = c;
        for (int r = c + 1; r < 6; ++r)
            if (std::abs(m[r][c]) > std::abs(m[p][c])) p = r;
        for (int j = 0; j < 7; ++j) std::swap(m[c][j], m[p][j]);
        for (int r = 0; r < 6; ++r) {
            if (r == c || m[c][c] == 0) continue;
            const double f = m[r][c] / m[c][c];
            for (int j = 0; j < 7; ++j) m[r][j] -= f * m[c][j];
        }
    }
    for (int i = 0; i < 6; ++i) a[i] = m[i][i] != 0 ? m[i][6] / m[i][i] : 0;
    std::vector<double> e(v.size());
    for (size_t k = 0; k < v.size(); ++k) {
        double rx[6], ry[6];
        rows(v[k], rx, ry);
        double px = 0, py = 0;
        for (int i = 0; i < 6; ++i) px += rx[i] * a[i], py += ry[i] * a[i];
        e[k] = std::hypot(cx + px - v[k].jx, cy + py - v[k].jy);
    }
    return e;
}

// Four rounds: the polynomial over the kept points, then keep those within 3 x 1.4826 x the median residual (at least 0.1 px)
std::vector<char> trimmed(const std::vector<Pair>& v, double cx, double cy, double N, double (&a)[6]) {
    std::vector<char> keep(v.size(), 1);
    for (int round = 0; round < 4 && v.size() >= 6; ++round) {
        const std::vector<double> e = poly_fit(v, keep, cx, cy, N, a);
        std::vector<double> ek;
        for (size_t k = 0; k < v.size(); ++k)
            if (keep[k]) ek.push_back(e[k]);
        const double cut = std::max(3 * 1.4826 * median_of(ek), 0.1);
        for (size_t k = 0; k < v.size(); ++k) keep[k] = e[k] < cut;
    }
    poly_fit(v, keep, cx, cy, N, a);
    return keep;
}

// The nx x ny grid over the JPEG's rectangle (the research's spans), each non-flat point of l matched in jl: by the 1/4 search when
// a is null, else +-10 px around where the polynomial a puts it
std::vector<Pair> grid_matches(const Plane& l, const Plane& jl, const Plane& ql, const Plane& qj, const Rect& cover, int nx, int ny,
                               const double* a, double cx, double cy, double N) {
    std::vector<Pair> out;
    for (int iy = 0; iy < ny; ++iy)
        for (int ix = 0; ix < nx; ++ix) {
            const int px = int(std::lround(cover.x0 + cover.w * (0.04 + 0.92 * ix / (nx - 1))));
            const int py = int(std::lround(cover.y0 + cover.h * (0.05 + 0.90 * iy / (ny - 1))));
            const int mg = kN / 2 + 4;
            if (px < mg || py < mg || px > l.w - mg || py > l.h - mg) continue;
            if (patch_std(l, px - kN / 2, py - kN / 2, kN) < kMinStd) continue;
            Match m;
            if (!a) {
                m = match(l, jl, &ql, &qj, px, py, kN, kRange);
            } else {
                const double qx = px - cx, qy = py - cy, r2 = (qx * qx + qy * qy) / (N * N);
                const double s = a[2] + a[3] * r2 + a[4] * r2 * r2 + a[5] * r2 * r2 * r2;
                Match hint;
                hint.ok = true, hint.dx = cx + a[0] + qx * s - px, hint.dy = cy + a[1] + qy * s - py;
                m = match(l, jl, nullptr, nullptr, px, py, kN, 10, hint);
            }
            if (m.ok && m.score >= kMinScore) out.push_back({double(px), double(py), px + m.dx, py + m.dy});
        }
    return out;
}

Fit brand_fit(const Plane& l, const Plane& jl, const Plane& qj, const Rect& cover, bool explore) {
    const double cx = l.w / 2.0, cy = l.h / 2.0, N = std::hypot(cx, cy);
    const Plane ql = quarter(l);
    double a[6];
    const std::vector<Pair> coarse = grid_matches(l, jl, ql, qj, cover, 14, 10, nullptr, cx, cy, N);
    const std::vector<char> ck = trimmed(coarse, cx, cy, N, a);
    const std::vector<Pair> dense = grid_matches(l, jl, ql, qj, cover, 34, 24, a, cx, cy, N);
    const std::vector<char> keep = trimmed(dense, cx, cy, N, a);
    std::vector<const Pair*> ok;
    for (size_t k = 0; k < dense.size(); ++k)
        if (keep[k]) ok.push_back(&dense[k]);
    Fit f;
    f.used = int(ok.size());
    std::printf("  coarse %zu matches, %zu kept; dense %zu matches, %d kept\n", coarse.size(),
                size_t(std::count(ck.begin(), ck.end(), 1)), dense.size(), f.used);
    if (ok.size() < 6) return f;
    double mx = 0, my = 0, nx = 0, ny = 0;   // j - centre = mu q + t: the research's "none" (scale, the centre free)
    for (const Pair* p : ok) mx += p->x - cx, my += p->y - cy, nx += p->jx - cx, ny += p->jy - cy;
    const double n = double(ok.size());
    mx /= n, my /= n, nx /= n, ny /= n;
    double sxy = 0, sxx = 0;
    for (const Pair* p : ok) {
        const double ax = p->x - cx - mx, ay = p->y - cy - my;
        sxy += ax * (p->jx - cx - nx) + ay * (p->jy - cy - ny);
        sxx += ax * ax + ay * ay;
    }
    f.scale = sxy / sxx;
    f.tx = nx - f.scale * mx;
    f.ty = ny - f.scale * my;
    double ss = 0, bin_ss[10] = {};
    int bin_n[10] = {};
    for (const Pair* p : ok) {
        const double x = p->x - cx, y = p->y - cy;
        const double e2 = std::pow(p->jx - cx - (f.scale * x + f.tx), 2) + std::pow(p->jy - cy - (f.scale * y + f.ty), 2);
        ss += e2;
        f.max_pct = std::max(f.max_pct, std::sqrt(e2) / N * 100);
        const int b = std::min(9, int(std::hypot(x, y) / N * 10));
        bin_ss[b] += e2, ++bin_n[b];
    }
    f.rms_pct = std::sqrt(ss / n) / N * 100;
    if (explore) {
        std::printf("  residual RMS px by radius:");
        for (int b = 0; b < 10; ++b)
            if (bin_n[b]) std::printf(" %.1f:%.3f(%d)", b / 10.0, std::sqrt(bin_ss[b] / bin_n[b]), bin_n[b]);
        std::printf("\n");
    }
    return f;
}

// Plan 20b task 2 (lens_olympus_jpeg, lens_panasonic_jpeg, lens_fuji_jpeg): the same method on the other makers' profiles (P20b-R4..R6).
// The JPEG is stretched onto what it covers: the Olympus E-M1 III's camera crop {12, 12, 5184, 3888} (its 3200 x 2400 JPEG covers the
// crop, not the frame), else the largest centred rectangle of the JPEG's own aspect (the X-T5's 3:2 JPEG on its 7752 x 5178 decode: no
// stretch of one axis against the other). Distortion (brand_fit: the research's grid, trim and fit, not the Sony rays above, whose few
// patches on these scenes let false matches decide: Task 2 Step 5): the profile's (CA and vignetting off) against none; the targets are 2 x the research's
// residual and under 0.25 x this test's own "none" (findings: Olympus 0.0076 / none 0.086, Panasonic 0.0229 / 0.39, Fujifilm 0.0381 /
// 0.644, in % of the half-diagonal). Fujifilm's vignetting too (findings' method: the tone map learnt inside r 0.35): |OTARU - JPEG| <=
// 0.1 stop per 0.1 of radius from 0.4 to 1, and nearer the JPEG than no vignetting at r >= 0.65.
// vignetting_only: the X-T1's 23/31/23 lens carries no distortion (all 0, Task 2 Step 5), so only its vignetting is checked.
void run_brand(const std::string& file, const std::string& brand, bool explore, bool vignetting_only) {
    struct Want { const char* brand; LensSource source; double target, research, none; };
    constexpr Want kWants[] = {{"olympus", LensSource::Olympus, 0.0152, 0.0076, 0.086},
                               {"panasonic", LensSource::Panasonic, 0.0458, 0.0229, 0.39},
                               {"fuji", LensSource::Fujifilm, 0.0762, 0.0381, 0.644}};
    const Want* want = nullptr;
    for (const Want& k : kWants)
        if (brand == k.brand) want = &k;
    if (!want) {
        std::printf("unknown brand %s\n", brand.c_str());
        CHECK(!"brand");
        return;
    }
    std::printf("== %s (%s)\n", std::filesystem::path(file).filename().string().c_str(), want->brand);
    const LensFileInfo info = read_lens(file);
    CHECK(info.profile && info.profile->source == want->source && info.profile->distortion);
    if (!(info.profile && info.profile->distortion)) return;
    const LinearImage img = decode_as_shot(file);
    const int w = img.width, h = img.height;
    const Preview jp = upright(read_preview(file));
    Rect cover{};
    if (want->source == LensSource::Olympus) {
        cover = {12, 12, 5184, 3888};   // the sample's crop (0x0612..0x0615); its profile is centred on it
        CHECK(w == 5240 && h == 3912 && info.profile->centre == (Vec2{2604.0 / 5240, 1956.0 / 3912}));
    } else if (double(jp.width) / jp.height > double(w) / h) {
        cover.w = w, cover.h = double(w) * jp.height / jp.width, cover.y0 = (h - cover.h) / 2;
    } else {
        cover.h = h, cover.w = double(h) * jp.width / jp.height, cover.x0 = (w - cover.w) / 2;
    }
    std::printf("decode %d x %d, JPEG %d x %d (upright) on %.1f %.1f %.1f x %.1f; centre %.6f %.6f radius %.6f\n", w, h, jp.width,
                jp.height, cover.x0, cover.y0, cover.w, cover.h, info.profile->centre[0], info.profile->centre[1], info.profile->radius);
    const Plane jl = jpeg_plane(jp, w, h, 3, true, &cover), qj = quarter(jl);
    LensCorrection dist_only;
    dist_only.ca = false;
    dist_only.vignetting = 0;
    const auto corrected = [&](const LensProfile* p, const LensCorrection& s) {
        if (!p) return aces_floats(img);
        const LensMap m(*p, s, w, h);
        std::printf("  zoom %.6f\n", m.zoom());
        return apply_lens_geometry(Samples<uint16_t>{img.codes}, w, h, &m, Geometry{}, Transform{});
    };
    double rms[2] = {};
    Fit fit_p;
    for (int k = 0; k < 2; ++k) {
        const char* name = k == 0 ? "none" : "profile";
        std::printf("hypothesis %s\n", name);
        const std::vector<float> rgb = corrected(k == 0 ? nullptr : info.profile.get(), dist_only);
        const Fit f = brand_fit(aces_plane(rgb, w, h, 3, true), jl, qj, cover, explore);
        rms[k] = f.rms_pct;
        if (k == 1) fit_p = f;
        std::printf("  used %d; scale %.6f shift %.2f %.2f px; residual RMS %.4f %% (max %.4f %%) of the half-diagonal\n", f.used, f.scale,
                    f.tx, f.ty, f.rms_pct, f.max_pct);
        CHECK(f.used >= 30);
    }
    std::printf("BRAND RESULT %s distortion RMS %%: none %.4f (findings %.4f, %+.0f %%), profile %.4f (findings %.4f; target <= %.4f and < "
                "0.25 x none = %.4f)%s\n", want->brand, rms[0], want->none, 100 * (rms[0] / want->none - 1), rms[1], want->research,
                want->target, 0.25 * rms[0], vignetting_only ? " - not checked (--vignetting-only)" : "");
    if (!vignetting_only) {
        CHECK(rms[1] <= want->target);
        CHECK(rms[1] < 0.25 * rms[0]);
    }
    if (want->source != LensSource::Fujifilm) return;
    CHECK(info.profile->vignetting.has_value());
    LensCorrection vig_on = dist_only;
    vig_on.vignetting = 100;
    const std::vector<float> on = corrected(info.profile.get(), vig_on), off = corrected(info.profile.get(), dist_only);
    const Plane ol = aces_plane(on, w, h, 3, false), fl = aces_plane(off, w, h, 3, false), jlin = jpeg_plane(jp, w, h, 3, false, &cover);
    std::vector<double> bins_on, bins_off;
    const double von = vignetting_outer(ol, jlin, fit_p, w, h, "on", 0.35, 0.65, &bins_on);
    const double voff = vignetting_outer(fl, jlin, fit_p, w, h, "off", 0.35, 0.65, &bins_off);
    std::printf("BRAND RESULT %s vignetting r >= 0.65: on %+.3f stop, off %+.3f stop; on by radius 0.4..1:", want->brand, von, voff);
    int bins = 0;
    double worst = 0;
    for (size_t i = 4; i < bins_on.size(); ++i) {
        std::printf(" %.1f:%+.3f", i / 10.0, bins_on[i]);
        if (std::isfinite(bins_on[i])) ++bins, worst = std::max(worst, std::abs(bins_on[i]));
    }
    std::printf(" (worst %.3f over %d bins)\n", worst, bins);
    CHECK(bins >= 4);
    CHECK(worst <= 0.1);
    CHECK(std::isfinite(von) && std::isfinite(voff) && std::abs(von) < std::abs(voff));
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> files;
    std::string brand;
    bool explore = false, zv1 = false, vignetting_only = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--explore")) explore = true;
        else if (!std::strcmp(argv[i], "--vignetting-only")) vignetting_only = true;
        else if (!std::strcmp(argv[i], "--zv1")) zv1 = true;
        else if (!std::strcmp(argv[i], "--brand") && i + 1 < argc) brand = argv[++i];
        else files.push_back(argv[i]);
    }
    if (files.empty()) {
        std::fprintf(stderr, "usage: test_lens_sony_jpeg <Sony ARW>... [--explore] [--zv1] | <RAW>... --brand olympus|panasonic|fuji [--explore] [--vignetting-only]\n");
        return 2;
    }
    for (const std::string& f : files) brand.empty() ? run(f, explore, zv1) : run_brand(f, brand, explore, vignetting_only);
    return check_result();
}
