#include "engine/scene_adjust.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/baked.hpp"
#include "engine/blur.hpp"
#include "engine/lens.hpp"
#include "engine/settings_json.hpp"
#include "engine/white_balance.hpp"

namespace otaru {
namespace {

using Json = nlohmann::json;

constexpr SceneNumber kNumbers[] = {
    {"shadows_tint", -100, 100, 0},
    {"red_hue", -100, 100, 0},
    {"red_saturation", -100, 100, 0},
    {"green_hue", -100, 100, 0},
    {"green_saturation", -100, 100, 0},
    {"blue_hue", -100, 100, 0},
    {"blue_saturation", -100, 100, 0},
    {"dehaze", -100, 100, 0},
    {"nr_luminance", 0, 100, 0},
    {"nr_luminance_detail", 0, 100, 50},
    {"nr_luminance_contrast", 0, 100, 0},
    {"nr_color", 0, 100, 0},
    {"nr_color_detail", 0, 100, 50},
    {"nr_color_smoothness", 0, 100, 50},
};

constexpr SceneNumber kSharpNumbers[] = {   // plan 19 (P19-R2): the order of Sharpen's fields
    {"amount", 0, 150, 0},
    {"radius", 0.5, 3.0, 1.0},
    {"detail", 0, 100, 25},
    {"masking", 0, 100, 0},
};

}  // namespace

bool SceneAdjust::calibration_identity() const {
    return shadows_tint == 0 && red_hue == 0 && red_saturation == 0 && green_hue == 0 && green_saturation == 0 &&
           blue_hue == 0 && blue_saturation == 0;
}

SceneAdjust SceneAdjust::effective() const {
    SceneAdjust e = *this;
    const SceneAdjust d;
    if (e.nr_luminance == 0) e.nr_luminance_detail = d.nr_luminance_detail, e.nr_luminance_contrast = d.nr_luminance_contrast;
    if (e.nr_color == 0) e.nr_color_detail = d.nr_color_detail, e.nr_color_smoothness = d.nr_color_smoothness;
    return e;
}

std::span<const SceneNumber> scene_numbers() { return kNumbers; }

double* scene_number(SceneAdjust& a, std::string_view key) {
    if (key == "shadows_tint") return &a.shadows_tint;
    if (key == "red_hue") return &a.red_hue;
    if (key == "red_saturation") return &a.red_saturation;
    if (key == "green_hue") return &a.green_hue;
    if (key == "green_saturation") return &a.green_saturation;
    if (key == "blue_hue") return &a.blue_hue;
    if (key == "blue_saturation") return &a.blue_saturation;
    if (key == "dehaze") return &a.dehaze;
    if (key == "nr_luminance") return &a.nr_luminance;
    if (key == "nr_luminance_detail") return &a.nr_luminance_detail;
    if (key == "nr_luminance_contrast") return &a.nr_luminance_contrast;
    if (key == "nr_color") return &a.nr_color;
    if (key == "nr_color_detail") return &a.nr_color_detail;
    if (key == "nr_color_smoothness") return &a.nr_color_smoothness;
    return nullptr;
}
const double* scene_number(const SceneAdjust& a, std::string_view key) {
    return scene_number(const_cast<SceneAdjust&>(a), key);
}

Sharpen Sharpen::effective() const { return on() ? *this : Sharpen{}; }

std::span<const SceneNumber> sharpen_numbers() { return kSharpNumbers; }

double* sharpen_number(Sharpen& s, std::string_view key) {
    if (key == "amount") return &s.amount;
    if (key == "radius") return &s.radius;
    if (key == "detail") return &s.detail;
    if (key == "masking") return &s.masking;
    return nullptr;
}
const double* sharpen_number(const Sharpen& s, std::string_view key) {
    return sharpen_number(const_cast<Sharpen&>(s), key);
}

void check_sharpen(const Sharpen& s) {
    for (const SceneNumber& n : sharpen_numbers()) {
        const double v = *sharpen_number(s, n.key);
        const std::string at = "sharpen." + std::string(n.key) + ": ";
        if (!std::isfinite(v)) throw std::invalid_argument(at + "not a finite number");
        if (v < n.min || v > n.max) throw std::invalid_argument(at + "out of range");
    }
}

SharpParams sharpen_params(const Sharpen& s, double k) {
    if (!s.on()) return {0, 0, 0, 0, 0};
    return {s.radius / k, s.amount / 100, kSharpTau * std::exp2((s.detail - 25) / 12.5), kSharpMaskEdge * s.masking / 100, 1 / k};
}

void apply_sharpen_cpu(std::span<float> aces, int width, int height, const Sharpen& s, double k) {
    if (width <= 0 || height <= 0 || aces.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("apply_sharpen_cpu: need width, height > 0 and width*height*3 values");
    if (!s.on()) return;
    const SharpParams p = sharpen_params(s, k);
    const size_t w = size_t(width), n = w * size_t(height);
    std::vector<double> y(n), t(n), b(n);
    for (size_t i = 0; i < n; ++i) {
        double sum = 0;
        for (size_t c = 0; c < 3; ++c) {
            const double v = aces[3 * i + c];
            sum += std::copysign(std::sqrt(std::abs(v)), v);
        }
        y[i] = sum / 3;
    }
    const auto reflect = [](long i, long m) {   // blur_fir.comp's reflect_idx: half-sample symmetric over any number of periods
        const long j = (i < 0 ? -i - 1 : i) % (2 * m);
        return size_t(j < m ? j : 2 * m - 1 - j);
    };
    const std::vector<double> g = fir_kernel(p.sigma);   // vertical, then horizontal (blur_fir.comp's order)
    const long r = long(g.size() / 2);
    for (long py = 0; py < height; ++py)
        for (long px = 0; px < width; ++px) {
            double sum = 0;
            for (long j = -r; j <= r; ++j) sum += y[reflect(py + j, height) * w + size_t(px)] * g[size_t(j + r)];
            t[size_t(py) * w + size_t(px)] = sum;
        }
    for (long py = 0; py < height; ++py)
        for (long px = 0; px < width; ++px) {
            double sum = 0;
            for (long j = -r; j <= r; ++j) sum += t[size_t(py) * w + reflect(px + j, width)] * g[size_t(j + r)];
            b[size_t(py) * w + size_t(px)] = sum;
        }
    const auto at = [&](long px, long py) {   // B with the border pixel read again
        return b[size_t(std::clamp(py, 0L, long(height) - 1)) * w + size_t(std::clamp(px, 0L, long(width) - 1))];
    };
    for (long py = 0; py < height; ++py)
        for (long px = 0; px < width; ++px) {
            const size_t i = size_t(py) * w + size_t(px);
            double m = 1;
            if (p.theta > 0) {
                const double e = std::hypot(at(px + 1, py) - at(px - 1, py), at(px, py + 1) - at(px, py - 1)) / 2 * p.inv_k;
                const double u = std::clamp((e - p.theta / 2) / (p.theta / 2), 0.0, 1.0);
                m = u * u * (3 - 2 * u);
            }
            const double yp = y[i] + p.amount * m * p.tau * std::tanh((y[i] - b[i]) / p.tau);
            if (y[i] <= kSharpYMin || yp == y[i]) continue;
            const double f = std::min(std::max(yp, 0.0) / y[i], kSharpGainMax);
            for (size_t c = 0; c < 3; ++c) aces[3 * i + c] = float(aces[3 * i + c] * (f * f));
        }
}

void check_scene_adjust(const SceneAdjust& a) {
    for (const SceneNumber& n : scene_numbers()) {
        const double v = *scene_number(a, n.key);
        const std::string at = "scene." + std::string(n.key) + ": ";
        if (!std::isfinite(v)) throw std::invalid_argument(at + "not a finite number");
        if (v < n.min || v > n.max) throw std::invalid_argument(at + "out of range");
    }
}

Mat3 calibration_matrix(const SceneAdjust& a, const Baked& b) {
    const double hue[3] = {a.red_hue, a.green_hue, a.blue_hue}, sat[3] = {a.red_saturation, a.green_saturation, a.blue_saturation};
    if (hue[0] == 0 && hue[1] == 0 && hue[2] == 0 && sat[0] == 0 && sat[1] == 0 && sat[2] == 0)
        return Mat3{{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
    const Vec2 w = b.aces.whitepoint, ap1[3] = {kAp1Red, kAp1Green, kAp1Blue};
    Vec2 moved[3];
    for (int k = 0; k < 3; ++k) {   // turn and scale primary k about the white
        const double vx = ap1[k][0] - w[0], vy = ap1[k][1] - w[1];
        const double t = std::atan2(vy, vx) + hue[k] / 100 * kCalHueDeg * std::numbers::pi / 180;
        const double r = std::hypot(vx, vy) * (1 + kCalSaturation * sat[k] / 100);
        moved[k] = {w[0] + r * std::cos(t), w[1] + r * std::sin(t)};
    }
    const Mat3& a0 = b.aces.rgb_to_xyz;
    return inverse(a0) * rgb_to_xyz(moved[0], moved[1], moved[2], w) * inverse(rgb_to_xyz(ap1[0], ap1[1], ap1[2], w)) * a0;
}

Vec3 apply_calibration(const SceneAdjust& a, const Mat3& m, const Baked& b, Vec3 aces) {
    const Vec3 mx = m * aces;
    const auto& y_row = b.aces.rgb_to_xyz.m[1];
    const double y = std::max(y_row[0] * mx[0] + y_row[1] * mx[1] + y_row[2] * mx[2], 0.0);
    const double t = a.shadows_tint / 100 * (kTintKnee / (kTintKnee + y));   // + magenta, - green
    const double rb = std::exp2(t / 2), g = std::exp2(-t / 2);
    return {mx[0] * rb, mx[1] * g, mx[2] * rb};
}

NrParams nr_params(const SceneAdjust& a, double k) {
    NrParams p{};
    if (a.nr_luminance > 0) {
        const double e = kNrLumaEps * a.nr_luminance / 100;
        p.luma_sigma = (kNrLumaSigma0 + kNrLumaSigma1 * a.nr_luminance / 100) / k;
        p.luma_eps = e * e * std::pow(4.0, (50 - a.nr_luminance_detail) / 50);
        p.luma_contrast = a.nr_luminance_contrast / 100;
    }
    if (a.nr_color > 0) {
        const double e = kNrColorEps * a.nr_color / 100;
        p.color_sigma = (kNrColorSigma0 + kNrColorSigma1 * a.nr_color / 100) * std::exp2((a.nr_color_smoothness - 50) / 50) / k;
        p.color_eps = e * e * std::pow(4.0, (50 - a.nr_color_detail) / 50);
    }
    return p;
}

int dehaze_radius(int width, int height) { return std::max(1, int(std::lround(kHazeRadius * std::max(width, height)))); }

Vec3 haze_light(std::span<const float> small, int width, int height) {
    if (width <= 0 || height <= 0 || small.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("haze_light: need width, height > 0 and width*height*3 values");
    const size_t n = size_t(width) * size_t(height);
    std::vector<double> m(n), dc(n);   // min_c max(v_c, 0), then its 3x3 minimum (edges clamped)
    for (size_t i = 0; i < n; ++i)
        m[i] = std::max(std::min({small[i * 3], small[i * 3 + 1], small[i * 3 + 2]}), 0.0f);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            double v = m[size_t(y) * width + x];
            for (int j = std::max(y - 1, 0); j <= std::min(y + 1, height - 1); ++j)
                for (int i = std::max(x - 1, 0); i <= std::min(x + 1, width - 1); ++i) v = std::min(v, m[size_t(j) * width + i]);
            dc[size_t(y) * width + x] = v;
        }
    std::vector<size_t> order(n);
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return dc[a] > dc[b]; });   // ties: the smaller index first
    const size_t top = std::max<size_t>(1, size_t(std::ceil(kHazeTop * double(n))));
    Vec3 a{};
    for (size_t k = 0; k < top; ++k)
        for (size_t c = 0; c < 3; ++c) a[c] += std::max(double(small[order[k] * 3 + c]), 0.0);
    for (double& v : a) v = std::max(v / double(top), kHazeLightMin);
    return a;
}

int defringe_radius(double k) { return std::max(1, int(std::lround(kDefringeRadius / k))); }

Mat3 defringe_to_lms(const Baked& b) {
    return kOklabM1 * von_kries(b.cat02, xy_to_XYZ(b.aces.whitepoint), xy_to_XYZ(kDaylightXy)) * b.aces.rgb_to_xyz;
}

namespace {
// a hue band [lo, hi] (degrees, hi - lo <= 180, any turn): 1 inside, falling linearly to 0 over kDefringeHueSoft outside
double hue_weight(double h, double lo, double hi) {
    double d = std::fmod(h - lo, 360.0);
    if (d < 0) d += 360;
    if (d <= hi - lo) return 1;
    return std::max(0.0, 1 - std::min(d - (hi - lo), 360 - d) / kDefringeHueSoft);
}
}  // namespace

void apply_defringe_cpu(std::vector<float>& rgb, int w, int h, const Defringe& d, int radius, const Mat3& to_lms, Vec3 luma) {
    if (w <= 0 || h <= 0 || rgb.size() != size_t(w) * size_t(h) * 3)
        throw std::invalid_argument("apply_defringe_cpu: need w, h > 0 and w*h*3 values");
    if (!d.on()) return;
    const double p_lo = kPurpleHueFrom + d.purple_lo / 100 * kDefringeHueSpan, p_hi = kPurpleHueFrom + d.purple_hi / 100 * kDefringeHueSpan;
    const double g_lo = kGreenHueFrom + d.green_lo / 100 * kDefringeHueSpan, g_hi = kGreenHueFrom + d.green_hi / 100 * kDefringeHueSpan;
    const auto y_of = [&](const float* x) { return luma[0] * x[0] + luma[1] * x[1] + luma[2] * x[2]; };
    const std::vector<float> in = rgb;
    for (int py = 0; py < h; ++py)
        for (int px = 0; px < w; ++px) {
            double ymin = INFINITY, ymax = 0;
            for (int j = -radius; j <= radius; ++j)
                for (int i = -radius; i <= radius; ++i) {
                    const size_t q = (size_t(std::clamp(py + j, 0, h - 1)) * size_t(w) + size_t(std::clamp(px + i, 0, w - 1))) * 3;
                    const double y = std::max(y_of(&in[q]), kDefringeYMin);
                    ymin = std::min(ymin, y), ymax = std::max(ymax, y);
                }
            const double t = std::clamp((std::log2(ymax / ymin) - kDefringeEdgeLo) / (kDefringeEdgeHi - kDefringeEdgeLo), 0.0, 1.0);
            const double e = t * t * (3 - 2 * t);
            if (e <= 0) continue;
            const size_t k = (size_t(py) * size_t(w) + size_t(px)) * 3;
            const Vec3 x{in[k], in[k + 1], in[k + 2]};
            const Vec3 lms = to_lms * x;
            const Vec3 lab = kOklabM2 * Vec3{std::cbrt(lms[0]), std::cbrt(lms[1]), std::cbrt(lms[2])};
            const double hue = std::atan2(lab[2], lab[1]) * 180 / std::numbers::pi;
            const double s = std::clamp(e * (d.purple / 20 * hue_weight(hue, p_lo, p_hi) + d.green / 20 * hue_weight(hue, g_lo, g_hi)), 0.0, 1.0);
            if (s <= 0) continue;   // k == 0: the pixel's bits
            const double y = y_of(&in[k]);
            for (size_t c = 0; c < 3; ++c) rgb[k + c] = float(y + (1 - s) * (x[c] - y));
        }
}

namespace {
// One channel (w*h, double) blurred as Blur::gaussian blurs it (P25b-R14): sigma >= 3 the Young-van Vliet IIR in cascade form (rows, then
// columns; causal from the first sample, anti-causal from the last output: blur_iir.comp), else fir_kernel with blur_fir.comp's reflected
// edges (columns, then rows). In place.
void gaussian_cpu(std::vector<double>& v, int w, int h, double sigma) {
    if (sigma >= 3) {
        const IirCascade c = iir_cascade(sigma);
        const double A = 1 - c.p, G = 1 - c.c1 - c.c2, C2 = c.c2;
        const auto line = [&](size_t first, size_t stride, size_t n) {
            double u1 = v[first], w1 = u1, w2 = u1;
            const auto step = [&](double x) {
                const double u = u1 + A * (x - u1), y = w1 + G * (u - w1) - C2 * (w1 - w2);
                u1 = u, w2 = w1, w1 = y;
                return y;
            };
            for (size_t i = 0; i < n; ++i) v[first + i * stride] = step(v[first + i * stride]);
            u1 = w2 = w1;
            for (size_t i = n; i-- > 0;) v[first + i * stride] = step(v[first + i * stride]);
        };
        for (int y = 0; y < h; ++y) line(size_t(y) * size_t(w), 1, size_t(w));
        for (int x = 0; x < w; ++x) line(size_t(x), size_t(w), size_t(h));
        return;
    }
    const auto reflect = [](long i, long m) {   // blur_fir.comp's reflect_idx: half-sample symmetric over any number of periods
        const long j = (i < 0 ? -i - 1 : i) % (2 * m);
        return size_t(j < m ? j : 2 * m - 1 - j);
    };
    const std::vector<double> k = fir_kernel(sigma);
    const long r = long(k.size() / 2);
    const size_t W = size_t(w);
    std::vector<double> t(v.size());
    for (long y = 0; y < h; ++y)
        for (long x = 0; x < w; ++x) {
            double sum = 0;
            for (long j = -r; j <= r; ++j) sum += v[reflect(y + j, h) * W + size_t(x)] * k[size_t(j + r)];
            t[size_t(y) * W + size_t(x)] = sum;
        }
    for (long y = 0; y < h; ++y)
        for (long x = 0; x < w; ++x) {
            double sum = 0;
            for (long j = -r; j <= r; ++j) sum += t[size_t(y) * W + reflect(x + j, w)] * k[size_t(j + r)];
            v[size_t(y) * W + size_t(x)] = sum;
        }
}
}  // namespace

double moire_sigma(double moire, double k) { return moire > 0 ? kMoireSigma * moire / 100 / k : 0; }

void apply_moire_cpu(std::vector<float>& rgb, int w, int h, std::span<const float> weight, double sigma, Vec3 luma) {
    if (w <= 0 || h <= 0 || rgb.size() != size_t(w) * size_t(h) * 3 || weight.size() != size_t(w) * size_t(h))
        throw std::invalid_argument("apply_moire_cpu: need w, h > 0, w*h*3 values and w*h weights");
    if (!(sigma >= kMoireSigmaMin)) return;
    const size_t n = size_t(w) * size_t(h);
    std::vector<double> c[3], g[3];
    for (auto& v : c) v.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const float* x = &rgb[3 * i];
        const double y = luma[0] * x[0] + luma[1] * x[1] + luma[2] * x[2];
        for (size_t k = 0; k < 3; ++k) c[k][i] = x[k] - y;
    }
    for (size_t k = 0; k < 3; ++k) {
        g[k] = c[k];
        gaussian_cpu(g[k], w, h, sigma);
    }
    for (size_t i = 0; i < n; ++i) {
        if (weight[i] == 0) continue;   // its bits
        for (size_t k = 0; k < 3; ++k) rgb[3 * i + k] = float(rgb[3 * i + k] + weight[i] * (g[k][i] - c[k][i]));
    }
}

Json scene_adjust_json(const SceneAdjust& a) {
    Json j = Json::object();
    for (const SceneNumber& n : scene_numbers()) j[std::string(n.key)] = *scene_number(a, n.key);
    return j;
}

SceneAdjust scene_adjust_from(const Json& j, const std::string& where) {
    const std::string at = where + ": scene";
    if (!j.is_object()) throw std::runtime_error(at + ": not an object");
    for (const SceneNumber& n : scene_numbers())
        if (!j.contains(std::string(n.key))) throw std::runtime_error(at + ": no \"" + std::string(n.key) + "\"");
    for (const auto& [k, v] : j.items())
        if (!scene_number(SceneAdjust{}, k)) throw std::runtime_error(at + ": unknown key \"" + k + "\"");
    SceneAdjust a;
    for (const SceneNumber& n : scene_numbers()) {
        const Json& v = j.at(std::string(n.key));
        if (!v.is_number()) throw std::runtime_error(at + "." + std::string(n.key) + ": not a number");
        *scene_number(a, n.key) = v.get<double>();
    }
    try {
        check_scene_adjust(a);
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return a;
}

Json sharpen_json(const Sharpen& s) {
    Json j = Json::object();
    for (const SceneNumber& n : sharpen_numbers()) j[std::string(n.key)] = *sharpen_number(s, n.key);
    return j;
}

Sharpen sharpen_from(const Json& j, const std::string& where) {
    const std::string at = where + ": sharpen";
    if (!j.is_object()) throw std::runtime_error(at + ": not an object");
    for (const SceneNumber& n : sharpen_numbers())
        if (!j.contains(std::string(n.key))) throw std::runtime_error(at + ": no \"" + std::string(n.key) + "\"");
    for (const auto& [k, v] : j.items())
        if (!sharpen_number(Sharpen{}, k)) throw std::runtime_error(at + ": unknown key \"" + k + "\"");
    Sharpen s;
    for (const SceneNumber& n : sharpen_numbers()) {
        const Json& v = j.at(std::string(n.key));
        if (!v.is_number()) throw std::runtime_error(at + "." + std::string(n.key) + ": not a number");
        *sharpen_number(s, n.key) = v.get<double>();
    }
    try {
        check_sharpen(s);
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return s;
}

}  // namespace otaru
