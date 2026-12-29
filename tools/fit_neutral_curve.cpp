// One-off fit of the default ("film None") tone curve of engine/neutral_curve.hpp to camera-maker JPEGs.
// Per CC0 RAW: the embedded JPEG (raw::read_thumbnail, 512 px long side, upright) against the same photo through OTARU's
// input path (ACES2065-1 as-shot decode x bypass_matrix, exposure 0 -> linear sRGB), area-averaged to the JPEG's size.
// Model per photo i, every pixel and channel: OETF(clip(f(g_i x) / f(k w), 0, 1)) ~ JPEG, f(x) = x (a x + b) / (x (c x + d) + e),
// w = 16 fixed, k = median(g_i). Two of the six numbers are gauge (f is unchanged by scaling a..e together, and by
// x -> s x with a, c -> a s^2, c s^2 and b, d -> b s, d s), so a = e = 1 is fixed. Least squares: Levenberg-Marquardt on
// (b, c, d, ln g_i), numeric Jacobian, a penalty while f is not monotone on [0, k w].
// usage: fit_neutral_curve <samples dir> <out png (curve picture, optional)>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "app/export_ui.hpp"
#include "engine/baked.hpp"
#include "export/png.hpp"
#include "raw/raw_decode.hpp"

using namespace otaru;
namespace fs = std::filesystem;

constexpr double kW = 16.0;

static double oetf(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; }
static double f(double x, double b, double c, double d) { return x * (x + b) / (x * (c * x + d) + 1); }

struct Photo {
    std::string name;
    std::vector<float> lin, jpg;   // 3 values per pixel (R, G, B), pixel-matched; linear sRGB, encoded JPEG 0..1
    int w = 0, h = 0;
    double g = 1, rmse = 0;
};

// The pairs of one RAW; false (with the reason) when it has no usable JPEG or the shapes differ by more than 2 %.
static bool load(const fs::path& file, const Baked& baked, Photo& p, std::string& why) {
    try {
        const raw::Preview jp = raw::read_thumbnail(file, 512);
        const raw::LinearImage li = raw::decode_as_shot(file);
        const std::vector<float> lif = raw::aces_floats(li);
        const double ra = double(li.width) / li.height, rb = double(jp.width) / jp.height;
        if (std::abs(ra / rb - 1) > 0.02) {
            why = "shape " + std::to_string(li.width) + "x" + std::to_string(li.height) + " vs JPEG " +
                  std::to_string(jp.width) + "x" + std::to_string(jp.height);
            return false;
        }
        const Mat3 identity{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
        const Mat3 m = app::bypass_matrix(baked, 1, identity);
        p.w = jp.width;
        p.h = jp.height;
        p.lin.assign(size_t(p.w) * p.h * 3, 0.f);
        p.jpg.resize(p.lin.size());
        for (int y = 0; y < p.h; ++y)
            for (int x = 0; x < p.w; ++x) {
                const int x0 = int(std::floor(double(x) * li.width / p.w)), x1 = std::max(x0 + 1, int(std::floor(double(x + 1) * li.width / p.w)));
                const int y0 = int(std::floor(double(y) * li.height / p.h)), y1 = std::max(y0 + 1, int(std::floor(double(y + 1) * li.height / p.h)));
                Vec3 s{0, 0, 0};
                for (int yy = y0; yy < y1; ++yy)
                    for (int xx = x0; xx < x1; ++xx)
                        for (int c = 0; c < 3; ++c) s[c] += lif[(size_t(yy) * li.width + xx) * 3 + c];
                const double n = double(y1 - y0) * (x1 - x0);
                const Vec3 o = m * Vec3{s[0] / n, s[1] / n, s[2] / n};
                const size_t i = (size_t(y) * p.w + x) * 3;
                for (int c = 0; c < 3; ++c) {
                    p.lin[i + c] = float(std::max(0.0, o[c]));
                    p.jpg[i + c] = jp.bgra[(size_t(y) * p.w + x) * 4 + (2 - c)] / 255.f;   // B,G,R,A -> R,G,B
                }
            }
        return true;
    } catch (const std::exception& e) {
        why = e.what();
        return false;
    }
}

// Residuals' sum of squares and (per photo) of each photo, for parameters q = (b, c, d, ln g_0 ...).
struct Fit {
    std::vector<Photo>* ph;
    std::vector<double> rbuf;
    static constexpr int kStep = 3;   // every 3rd pixel in both directions

    double kk(const std::vector<double>& q) const {
        std::vector<double> g;
        for (size_t i = 3; i < q.size(); ++i) g.push_back(std::exp(q[i]));
        std::sort(g.begin(), g.end());
        return g.size() % 2 ? g[g.size() / 2] : 0.5 * (g[g.size() / 2 - 1] + g[g.size() / 2]);
    }
    // Residual vector; penalty entries appended at the end.
    void residuals(const std::vector<double>& q, std::vector<double>& r) const {
        const double b = q[0], c = q[1], d = q[2], den = f(kk(q) * kW, b, c, d);
        r.clear();
        for (size_t i = 0; i < ph->size(); ++i) {
            const Photo& p = (*ph)[i];
            const double g = std::exp(q[3 + i]);
            for (int y = 0; y < p.h; y += kStep)
                for (int x = 0; x < p.w; x += kStep)
                    for (int ch = 0; ch < 3; ++ch) {
                        const size_t j = (size_t(y) * p.w + x) * 3 + ch;
                        const double t = std::clamp(f(g * p.lin[j], b, c, d) / den, 0.0, 1.0);
                        r.push_back(oetf(t) - p.jpg[j]);
                    }
        }
        // derivative numerator (d - b c) x^2 + 2 x + b must stay >= 0 on [0, k w] (f's own argument); b >= 0 too
        double worst = std::min(b, 1.0);
        for (int s = 0; s <= 256; ++s) {
            const double x = kk(q) * kW * s / 256;
            worst = std::min(worst, ((d - b * c) * x * x + 2 * x + b) / (1 + x * x));
        }
        r.push_back(worst < 0 ? 1000 * -worst : 0);
    }
};

static std::vector<double> solve(std::vector<std::vector<double>> A, std::vector<double> b) {   // Gaussian elimination
    const size_t n = b.size();
    for (size_t i = 0; i < n; ++i) {
        size_t piv = i;
        for (size_t r = i + 1; r < n; ++r)
            if (std::abs(A[r][i]) > std::abs(A[piv][i])) piv = r;
        std::swap(A[i], A[piv]);
        std::swap(b[i], b[piv]);
        for (size_t r = i + 1; r < n; ++r) {
            const double m = A[r][i] / A[i][i];
            for (size_t cI = i; cI < n; ++cI) A[r][cI] -= m * A[i][cI];
            b[r] -= m * b[i];
        }
    }
    std::vector<double> x(n);
    for (size_t i = n; i-- > 0;) {
        double s = b[i];
        for (size_t cI = i + 1; cI < n; ++cI) s -= A[i][cI] * x[cI];
        x[i] = s / A[i][i];
    }
    return x;
}

static double sumsq(const std::vector<double>& r) {
    double s = 0;
    for (double v : r) s += v * v;
    return s;
}

int main(int argc, char** argv) {
    if (argc < 2) return std::fprintf(stderr, "usage: fit_neutral_curve <samples dir> [curve png]\n"), 2;
    const Baked baked = load_baked(data_root());
    std::vector<Photo> photos;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(argv[1]))
        if (e.is_regular_file() && e.path().extension() != ".json") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        Photo p;
        std::string why;
        p.name = file.filename().string();
        if (load(file, baked, p, why)) photos.push_back(std::move(p));
        else std::printf("EXCLUDED %s: %s\n", p.name.c_str(), why.c_str());
    }
    std::printf("%zu photos used\n", photos.size());

    Fit fit{&photos, {}};
    std::vector<double> q(3 + photos.size(), 0.0);
    q[0] = 0.5, q[1] = 0.05, q[2] = 0.5;
    for (size_t i = 0; i < photos.size(); ++i) q[3 + i] = std::log(20.0);
    std::vector<double> r, r2;
    fit.residuals(q, r);
    double lambda = 1e-2, cost = sumsq(r);
    for (int it = 0; it < 60; ++it) {
        const size_t n = q.size(), m = r.size();
        std::vector<std::vector<double>> J(n, std::vector<double>(m));
        for (size_t k = 0; k < n; ++k) {
            std::vector<double> q2 = q;
            const double h = 1e-5;
            q2[k] += h;
            fit.residuals(q2, r2);
            for (size_t i = 0; i < m; ++i) J[k][i] = (r2[i] - r[i]) / h;
        }
        std::vector<std::vector<double>> A(n, std::vector<double>(n));
        std::vector<double> gvec(n);
        for (size_t a = 0; a < n; ++a) {
            for (size_t b = a; b < n; ++b) {
                double s = 0;
                for (size_t i = 0; i < m; ++i) s += J[a][i] * J[b][i];
                A[a][b] = A[b][a] = s;
            }
            double s = 0;
            for (size_t i = 0; i < m; ++i) s += J[a][i] * r[i];
            gvec[a] = -s;
        }
        bool better = false;
        for (int tries = 0; tries < 12 && !better; ++tries) {
            auto Ad = A;
            for (size_t k = 0; k < n; ++k) Ad[k][k] *= 1 + lambda;
            const std::vector<double> dq = solve(Ad, gvec);
            std::vector<double> q2 = q;
            for (size_t k = 0; k < n; ++k) q2[k] += dq[k];
            fit.residuals(q2, r2);
            if (sumsq(r2) < cost) {
                const double gain = cost - sumsq(r2);
                q = q2, r = r2, cost = sumsq(r2), lambda = std::max(lambda / 3, 1e-9), better = true;
                if (gain < 1e-9 * cost) it = 1000;
            } else lambda *= 4;
        }
        if (!better) break;
    }

    const double b = q[0], c = q[1], d = q[2], k = fit.kk(q), den = f(k * kW, b, c, d);
    std::printf("\nFIT a=1 b=%.9g c=%.9g d=%.9g e=1 w=%.0f k=%.9g  (cost %.4f, %zu residuals)\n", b, c, d, kW, k, cost, r.size());
    const auto T = [&](double x) { return std::clamp(f(k * x, b, c, d) / den, 0.0, 1.0); };
    bool mono = true;
    for (int s = 1; s <= 1024; ++s)
        if (f(k * kW * s / 1024, b, c, d) < f(k * kW * (s - 1) / 1024, b, c, d)) mono = false;   // unclamped
    std::printf("monotone on [0,w]: %s\n", mono ? "yes" : "NO");
    std::vector<double> rm;
    std::printf("\n%-52s %8s %8s %6s\n", "photo", "RMSE", "g_i", "g/k");
    for (size_t i = 0; i < photos.size(); ++i) {
        Photo& p = photos[i];
        p.g = std::exp(q[3 + i]);
        double s = 0;
        size_t n = 0;
        for (size_t j = 0; j < p.lin.size(); ++j) {
            const double e = oetf(std::clamp(f(p.g * p.lin[j], b, c, d) / den, 0.0, 1.0)) - p.jpg[j];
            s += e * e, ++n;
        }
        p.rmse = std::sqrt(s / n);
        rm.push_back(p.rmse);
        std::printf("%-52s %8.4f %8.4f %6.3f\n", p.name.c_str(), p.rmse, p.g, p.g / k);
    }
    std::sort(rm.begin(), rm.end());
    std::printf("median RMSE %.4f\n", rm.empty() ? 0.0 : 0.5 * (rm[(rm.size() - 1) / 2] + rm[rm.size() / 2]));
    std::printf("\nmid grey 0.18 -> linear %.5f, sRGB %.5f\n", T(0.18), oetf(T(0.18)));
    {   // where a 0.18 linear (JPEG mid grey) value sits in the app's decode: T(x) = oetf^-1(0.46) by bisection
        double lo = 0, hi = kW;
        for (int i = 0; i < 60; ++i) (T(0.5 * (lo + hi)) < 0.18 ? lo : hi) = 0.5 * (lo + hi);
        std::printf("T(x) = 0.18 linear at x = %.5f (%.2f stops below 0.18)\n", lo, std::log2(0.18 / lo));
    }
    for (int st : {2, 4}) std::printf("+%d stops (%.4f) -> linear %.5f, sRGB %.5f\n", st, 0.18 * std::pow(2, st), T(0.18 * std::pow(2, st)), oetf(T(0.18 * std::pow(2, st))));

    if (argc > 2) {   // 640 x 480: density of the JPEG pixels (all photos, each shifted by its g_i/k) and the fitted curve in red
        constexpr int W = 640, H = 480;
        std::vector<float> dens(size_t(W) * H, 0.f), img(size_t(W) * H * 3, 1.f);
        for (const Photo& p : photos)
            for (size_t j = 0; j < p.lin.size(); j += 9) {
                const double x = p.g / k * p.lin[j];
                if (x <= 1.0 / 4096) continue;
                const int px = int((std::log2(x) + 12) / 16 * (W - 1)), py = int((1 - p.jpg[j]) * (H - 1));
                if (px >= 0 && px < W && py >= 0 && py < H) dens[size_t(py) * W + px] += 1;
            }
        float mx = 1;
        for (float v : dens) mx = std::max(mx, v);
        for (size_t i = 0; i < dens.size(); ++i) {
            const float v = 1.f - std::min(1.f, std::log1p(dens[i]) / std::log1p(mx));
            img[i * 3] = img[i * 3 + 1] = img[i * 3 + 2] = v;
        }
        for (int px = 0; px < W; ++px) {   // x axis: stops from 2^-12 to 2^4 relative to the typical photo's linear
            const double x = std::pow(2.0, 16.0 * px / (W - 1) - 12) / 1.0;
            const int py = int((1 - oetf(T(x))) * (H - 1));
            for (int dy = -1; dy <= 1; ++dy)
                if (py + dy >= 0 && py + dy < H) {
                    float* o = &img[(size_t(py + dy) * W + px) * 3];
                    o[0] = 1, o[1] = 0, o[2] = 0;
                }
        }
        write_png8(argv[2], img, W, H);
        std::printf("picture: %s (x: log2 linear of g_i/k-normalised photo values, -12 .. +4; y: sRGB 0..1)\n", argv[2]);
    }
    return mono ? 0 : 1;
}
