// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-26 (NOTICE).
// The pointwise maths (apply_edit_pointwise) is Sources/Engine/Layer2Kernel.swift l2Tone, 172-222, l2Vibrance, 135-140, and
// l2Hsl, 143-167; the value to uniform conversions are Sources/Model/Adjustments.swift 28-44, 626-651, 850-863.
// Blending and Balance (grade_weights, balance_pivot) are OTARU's own (P12-R5), and so are Texture and Clarity (P12-R6).
#include "engine/edit_layer.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <stdexcept>

#include "engine/blur.hpp"
#include "engine/settings.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/settings_json.hpp"

namespace otaru {
namespace {

using Json = nlohmann::json;

// The one table: each number field's name, range, default and where it lives in an EditLayer. Built once.
struct Table {
    std::deque<std::string> names;   // the keys of the generated rows live here
    std::vector<EditNumber> numbers;
    std::vector<std::function<double*(EditLayer&)>> slots;   // parallel to numbers

    void add(std::string key, double lo, double hi, double def, std::function<double*(EditLayer&)> slot) {
        numbers.push_back({names.emplace_back(std::move(key)), lo, hi, def});
        slots.push_back(std::move(slot));
    }
};

const Table& table() {
    static const Table t = [] {
        Table t;
        const auto basic = [&](const char* key, double lim, double EditLayer::*m) {
            t.add(key, -lim, lim, 0, [m](EditLayer& e) { return &(e.*m); });
        };
        basic("contrast", 50, &EditLayer::contrast);
        basic("brightness", 50, &EditLayer::brightness);
        basic("highlights", 100, &EditLayer::highlights);
        basic("shadows", 100, &EditLayer::shadows);
        basic("whites", 50, &EditLayer::whites);
        basic("blacks", 50, &EditLayer::blacks);
        basic("saturation", 100, &EditLayer::saturation);
        basic("vibrance", 100, &EditLayer::vibrance);
        basic("texture", 100, &EditLayer::texture);
        basic("clarity", 100, &EditLayer::clarity);
        for (size_t i = 0; i < 8; ++i) {
            const std::string p = "hsl_" + std::string(kHslNames[i]) + "_";
            t.add(p + "hue", -100, 100, 0, [i](EditLayer& e) { return &e.hsl[i].hue; });
            t.add(p + "saturation", -100, 100, 0, [i](EditLayer& e) { return &e.hsl[i].saturation; });
            t.add(p + "luminance", -100, 100, 0, [i](EditLayer& e) { return &e.hsl[i].luminance; });
        }
        const std::pair<const char*, GradeWheel EditLayer::*> wheels[] = {{"grade_global_", &EditLayer::grade_global},
                                                                          {"grade_shadows_", &EditLayer::grade_shadows},
                                                                          {"grade_midtones_", &EditLayer::grade_midtones},
                                                                          {"grade_highlights_", &EditLayer::grade_highlights}};
        for (const auto& [p, w] : wheels) {
            t.add(std::string(p) + "hue", 0, 360, 0, [w](EditLayer& e) { return &(e.*w).hue; });
            t.add(std::string(p) + "saturation", 0, 1, 0, [w](EditLayer& e) { return &(e.*w).saturation; });
            t.add(std::string(p) + "luminance", -1, 1, 0, [w](EditLayer& e) { return &(e.*w).luminance; });
        }
        t.add("blending", 0, 100, 50, [](EditLayer& e) { return &e.blending; });
        t.add("balance", -100, 100, 0, [](EditLayer& e) { return &e.balance; });
        return t;
    }();
    return t;
}

// The point's number fields, in JSON order: key, range, member.
struct PointNumber {
    const char* key;
    double lo, hi;
    double PointColor::*m;
};
constexpr PointNumber kPointNumbers[] = {
    {"hue", -100, 100, &PointColor::hue},
    {"saturation", -100, 100, &PointColor::saturation},
    {"luminance", -100, 100, &PointColor::luminance},
    {"hue_range", 0, 100, &PointColor::hue_range},
    {"saturation_range", 0, 100, &PointColor::saturation_range},
    {"luminance_range", 0, 100, &PointColor::luminance_range},
};

[[noreturn]] void bad(std::string_view field, const std::string& key, const char* why) {
    throw std::invalid_argument(std::string(field) + "." + key + ": " + why);
}
void check_in(double v, double lo, double hi, std::string_view field, const std::string& key) {
    if (!std::isfinite(v)) bad(field, key, "not a finite number");
    if (v < lo || v > hi) bad(field, key, "out of range");
}

// o has exactly `keys`; else std::runtime_error("<at>: no \"k\"" or "<at>: unknown key \"k\"").
void exact_keys(const Json& o, const std::vector<std::string_view>& keys, const std::string& at) {
    if (!o.is_object()) throw std::runtime_error(at + ": not an object");
    for (const auto k : keys)
        if (!o.contains(std::string(k))) throw std::runtime_error(at + ": no \"" + std::string(k) + "\"");
    for (const auto& [k, v] : o.items())
        if (std::find(keys.begin(), keys.end(), k) == keys.end()) throw std::runtime_error(at + ": unknown key \"" + k + "\"");
}

double number_at(const Json& o, std::string_view key, const std::string& at) {
    const Json& v = o.at(std::string(key));
    if (!v.is_number()) throw std::runtime_error(at + "." + std::string(key) + ": not a number");
    return v.get<double>();
}

}  // namespace

bool EditLayer::basic_identity() const {
    return contrast == 0 && brightness == 0 && highlights == 0 && shadows == 0 && whites == 0 && blacks == 0 &&
           saturation == 0 && vibrance == 0;
}
bool EditLayer::hsl_identity() const {
    return std::all_of(hsl.begin(), hsl.end(), [](const HslBand& b) { return b == HslBand{}; });
}
bool EditLayer::grading_identity() const {
    for (const GradeWheel* w : {&grade_global, &grade_shadows, &grade_midtones, &grade_highlights})
        if (w->saturation != 0 || w->luminance != 0) return false;
    return true;
}
bool EditLayer::points_identity() const { return points.empty(); }
bool EditLayer::pointwise_identity() const {
    return basic_identity() && hsl_identity() && grading_identity() && points_identity();
}
bool EditLayer::detail_identity() const { return texture == 0 && clarity == 0; }
bool EditLayer::identity() const { return pointwise_identity() && detail_identity(); }

std::span<const EditNumber> edit_numbers() { return table().numbers; }

double* edit_number(EditLayer& e, std::string_view key) {
    const Table& t = table();
    for (size_t i = 0; i < t.numbers.size(); ++i)
        if (t.numbers[i].key == key) return t.slots[i](e);
    return nullptr;
}
const double* edit_number(const EditLayer& e, std::string_view key) {
    return edit_number(const_cast<EditLayer&>(e), key);
}

Json edit_layer_json(const EditLayer& e) {
    Json j = Json::object();
    for (const EditNumber& n : edit_numbers()) j[std::string(n.key)] = *edit_number(e, n.key);
    Json points = Json::array();
    for (const PointColor& p : e.points) {
        Json o = {{"rgb", {p.rgb[0], p.rgb[1], p.rgb[2]}}};
        for (const PointNumber& n : kPointNumbers) o[n.key] = p.*n.m;
        points.push_back(std::move(o));
    }
    j["points"] = std::move(points);
    return j;
}

EditLayer edit_layer_from(const Json& j, const std::string& where) {
    const std::string at = where + ": edit";
    std::vector<std::string_view> keys;
    for (const EditNumber& n : edit_numbers()) keys.push_back(n.key);
    keys.push_back("points");
    exact_keys(j, keys, at);
    EditLayer e;
    for (const EditNumber& n : edit_numbers()) *edit_number(e, n.key) = number_at(j, n.key, at);
    const Json& points = j.at("points");
    if (!points.is_array()) throw std::runtime_error(at + ".points: not a list");
    if (points.size() > kMaxPoints) throw std::runtime_error(at + ".points: more than " + std::to_string(kMaxPoints));
    for (size_t i = 0; i < points.size(); ++i) {
        const std::string pat = at + ".points[" + std::to_string(i) + "]";
        const Json& o = points[i];
        std::vector<std::string_view> pkeys{"rgb"};
        for (const PointNumber& n : kPointNumbers) pkeys.push_back(n.key);
        exact_keys(o, pkeys, pat);
        PointColor p;
        const Json& rgb = o.at("rgb");
        if (!rgb.is_array() || rgb.size() != 3 || !std::all_of(rgb.begin(), rgb.end(), [](const Json& x) { return x.is_number(); }))
            throw std::runtime_error(pat + ".rgb: not three numbers");
        p.rgb = {rgb[0].get<double>(), rgb[1].get<double>(), rgb[2].get<double>()};
        for (const PointNumber& n : kPointNumbers) p.*n.m = number_at(o, n.key, pat);
        e.points.push_back(p);
    }
    try {
        check_edit_layer(e, "edit");
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return e;
}

void check_edit_layer(const EditLayer& e, std::string_view field) {
    for (const EditNumber& n : edit_numbers()) check_in(*edit_number(e, n.key), n.min, n.max, field, std::string(n.key));
    if (e.points.size() > kMaxPoints) bad(field, "points", "too many points");
    for (size_t i = 0; i < e.points.size(); ++i) {
        const std::string at = "points[" + std::to_string(i) + "].";
        for (size_t c = 0; c < 3; ++c) check_in(e.points[i].rgb[c], 0, 1, field, at + "rgb");
        for (const PointNumber& n : kPointNumbers) check_in(e.points[i].*n.m, n.lo, n.hi, field, at + n.key);
    }
}

double edit_mid_grey(TransferFunction oetf) {
    switch (oetf) {
        case TransferFunction::sRGB: return 1.055 * std::pow(0.18, 1 / 2.4) - 0.055;
        case TransferFunction::AdobeRGB: return std::pow(0.18, 256.0 / 563.0);
        case TransferFunction::ProPhotoRGB: return std::pow(0.18, 1 / 1.8);
    }
    return 0.5;
}

namespace {
double luma(const Vec3& c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
// Where an encoded value sits between black and white, mid grey at 0.5 (l2TonePosition).
double tone_position(double l, double mid) {
    const double m = std::clamp(mid, 0.0, 1.0);
    const double g = (m <= 0 || m >= 1) ? 0.5 : m;
    return l <= g ? 0.5 * l / g : 0.5 + 0.5 * (l - g) / (1 - g);
}
}  // namespace

namespace {
constexpr double kPi = 3.14159265358979323846;
double smooth(double t) { return t * t * (3 - 2 * t); }

// A colour of luma l and chroma vector (px, py), turned by `turn` radians, scaled by `scale` and lightened by `lift`.
Vec3 turn_scale_lift(double l, double px, double py, double chroma, double turn, double scale, double lift) {
    const double cs = std::cos(turn), sn = std::sin(turn);
    const double qx = (px * cs - py * sn) * scale, qy = (px * sn + py * cs) * scale;
    const double g_b = qy / 0.8660254037844386;                      // l2FromChroma
    const double s = -2.0 * 0.2126 * qx - (0.7152 - 0.0722) * g_b;   // g + b, so that the luma is zero
    const double f = 1 + 0.5 * lift * smooth(std::clamp(chroma / 0.2, 0.0, 1.0));   // luminance moves a colour, not a grey
    return {(l + qx + 0.5 * s) * f, (l + 0.5 * (s + g_b)) * f, (l + 0.5 * (s - g_b)) * f};
}

// l2Hsl: the pixel's colour, between two of the eight, turned, scaled and lightened by both.
Vec3 apply_hsl(Vec3 c, const EditLayer& e) {
    const double l = luma(c);
    const double dr = c[0] - l, dg = c[1] - l, db = c[2] - l;
    const double px = dr - 0.5 * (dg + db), py = 0.8660254037844386 * (dg - db);   // l2Chroma: red at 0 degrees
    const double chroma = std::hypot(px, py);
    if (chroma < 1e-6) return c;
    double h = std::atan2(py, px) * 180 / kPi;
    if (h < 0) h += 360;
    static constexpr double centres[9] = {0, 30, 60, 120, 180, 240, 270, 300, 360};
    size_t i = 0;
    while (i < 7 && h >= centres[i + 1]) ++i;
    const size_t j = (i + 1) % 8;
    const double t = smooth(std::clamp((h - centres[i]) / (centres[i + 1] - centres[i]), 0.0, 1.0));
    const auto turn_of = [](const HslBand& b) { return b.hue * 30 * kPi / 180 / 100; };
    const double turn = turn_of(e.hsl[i]) + (turn_of(e.hsl[j]) - turn_of(e.hsl[i])) * t;
    const double sat = e.hsl[i].saturation / 100 + (e.hsl[j].saturation / 100 - e.hsl[i].saturation / 100) * t;
    const double lift = e.hsl[i].luminance / 100 + (e.hsl[j].luminance / 100 - e.hsl[i].luminance / 100) * t;
    const double scale = std::max(1 + sat, 0.0);
    if (turn == 0 && scale == 1 && lift == 0) return c;   // this colour is between bands that stay put: bit for bit
    return turn_scale_lift(l, px, py, chroma, turn, scale, lift);
}

// A wheel's rgb offset (ColorZone.rgbOffset): 0.25 * saturation * (cos h, cos(h - 120), cos(h + 120)).
Vec3 wheel_offset(const GradeWheel& w) {
    const double h = w.hue * kPi / 180, s = 0.25 * w.saturation;
    return {s * std::cos(h), s * std::cos(h - 2 * kPi / 3), s * std::cos(h + 2 * kPi / 3)};
}
}  // namespace

std::array<double, 3> grade_weights(double ls, double blending) {
    const double ex = std::exp2((150 - blending) / 100);
    const double wS = std::pow(1 - ls, ex), wH = std::pow(ls, ex);
    return {wS, std::max(1 - wS - wH, 0.0), wH};
}

double balance_pivot(double mid, double balance) {
    return balance >= 0 ? mid - balance / 100 * 0.6 * mid : mid + -balance / 100 * 0.6 * (1 - mid);
}

namespace {
// A colour's luma, chroma vector (l2Chroma: red at 0 degrees), chroma and hue in degrees.
struct Feat {
    double l, px, py, chroma, hue;
};
Feat feat_of(const Vec3& c) {
    const double l = luma(c), dr = c[0] - l, dg = c[1] - l, db = c[2] - l;
    Feat f{l, dr - 0.5 * (dg + db), 0.8660254037844386 * (dg - db), 0, 0};
    f.chroma = std::hypot(f.px, f.py);
    f.hue = std::atan2(f.py, f.px) * 180 / kPi;
    if (f.hue < 0) f.hue += 360;
    return f;
}
// 1 - smoothstep(a, 2a, d); a = 0 leaves only d = 0
double axis_weight(double d, double a) { return a <= 0 ? (d <= 0 ? 1.0 : 0.0) : 1 - smooth(std::clamp((d - a) / a, 0.0, 1.0)); }
double hue_half(const PointColor& p) { return p.hue_range / 50 * 15; }
double sat_half(const PointColor& p) { return p.saturation_range / 50 * 0.15; }
double lum_half(const PointColor& p) { return p.luminance_range / 50 * 0.15; }
double weight_of(const PointColor& p, const Feat& k, const Feat& f) {
    if (f.chroma < 1e-6 || k.chroma < 1e-6) return 0;
    double dh = std::abs(f.hue - k.hue);
    if (dh > 180) dh = 360 - dh;
    return axis_weight(dh, hue_half(p)) * axis_weight(std::abs(f.chroma - k.chroma) / k.chroma, sat_half(p)) *
           axis_weight(std::abs(f.l - k.l), lum_half(p));
}
}  // namespace

double point_weight(const PointColor& p, Vec3 encoded) { return weight_of(p, feat_of(p.rgb), feat_of(encoded)); }
bool is_pickable(Vec3 rgb) { return feat_of(rgb).chroma >= 0.02; }

Vec3 apply_edit_pointwise(Vec3 c, const EditLayer& e, double mid) {
    for (double& v : c)
        if (std::isnan(v)) v = 0;   // as the shader: Adobe RGB's encode gives NaN below 0
    const double contrast = e.contrast / 100, brightness = e.brightness / 100, highlights = e.highlights / 100,
                 shadows = e.shadows / 100, bp = -e.blacks / 100, wp = e.whites / 100, sat = 1 + e.saturation / 100,
                 vib = e.vibrance / 100;
    if (contrast != 0)
        for (double& v : c) v = (v - mid) * (1 + contrast * 1.2) + mid;
    if (brightness != 0)
        for (double& v : c) v = std::pow(std::max(v, 0.0), 1 / (1 + brightness * 0.8));
    const double l = tone_position(luma(c), mid);
    if (shadows != 0)
        for (double& v : c) v += shadows * 0.25 * (1 - l) * (1 - l) * (1 - v);
    if (highlights != 0)
        for (double& v : c) v += highlights * 0.25 * l * l * (highlights > 0 ? 1 - v : v);
    if (bp != 0 || wp != 0)
        for (double& v : c) v = (v - bp) / std::max(1 - bp - wp, 0.05);
    double lg = luma(c);   // the luma the colour balance splits on, read again once vibrance or HSL moved the colour
    if (sat != 1) {
        const double y = luma(c);
        for (double& v : c) v = y + (v - y) * sat;
    }
    bool moved = false;
    if (vib != 0) {
        moved = true;
        const double mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]});
        if (mx != mn) {   // a grey stays bit for bit (l2Vibrance would move it by the luma sum's rounding)
            const double s = mx > 1e-4 ? std::clamp((mx - mn) / mx, 0.0, 1.0) : 0.0, y = luma(c);
            for (double& v : c) v = y + (v - y) * std::max(1 + vib * (1 - s), 0.0);
        }
    }
    if (!e.hsl_identity()) {
        c = apply_hsl(c, e);
        moved = true;
    }
    for (const PointColor& p : e.points) {   // Point Color, in order, on what the points before it left
        const Feat f = feat_of(c);
        const double w = weight_of(p, feat_of(p.rgb), f);
        if (w == 0) continue;
        const double turn = p.hue * 30 * kPi / 180 / 100 * w, scale = std::max(1 + p.saturation / 100 * w, 0.0),
                     lift = p.luminance / 100 * w;
        if (turn == 0 && scale == 1 && lift == 0) continue;
        c = turn_scale_lift(f.l, f.px, f.py, f.chroma, turn, scale, lift);
        moved = true;
    }
    if (moved) lg = luma(c);
    if (!e.grading_identity()) {
        const double ls = std::clamp(tone_position(lg, balance_pivot(mid, e.balance)), 0.0, 1.0);
        const auto w = grade_weights(ls, e.blending);
        const Vec3 og = wheel_offset(e.grade_global), os = wheel_offset(e.grade_shadows), om = wheel_offset(e.grade_midtones),
                   oh = wheel_offset(e.grade_highlights);
        const double lum = 0.25 * e.grade_global.luminance + 0.25 * e.grade_shadows.luminance * w[0] +
                           0.25 * e.grade_midtones.luminance * w[1] + 0.25 * e.grade_highlights.luminance * w[2];
        for (size_t k = 0; k < 3; ++k) c[k] = (c[k] + (og[k] + os[k] * w[0] + om[k] * w[1] + oh[k] * w[2])) * (1 + lum);
    }
    for (double& v : c) v = std::clamp(v, 0.0, 1.0);
    return c;
}

double texture_sigma(int width, int height) { return std::max(0.0015 * std::max(width, height), 1.0); }
double clarity_sigma(int width, int height) { return std::max(0.012 * std::max(width, height), 1.0); }

namespace {
size_t reflect(long i, long n) {   // blur_fir.comp's reflect_idx: half-sample symmetric over any number of periods
    const long j = (i < 0 ? -i - 1 : i) % (2 * n);
    return size_t(j < n ? j : 2 * n - 1 - j);
}

// One Texture or Clarity step on c (H*W*3, double): the luma blurred with fir_kernel(sigma), vertical then horizontal
// as blur_fir.comp (the luma of the blurred channels is the blurred luma), then c * (Y + a d w) / Y and the clamp.
void detail_step(std::vector<double>& c, int w, int h, double sigma, double a, bool clarity) {
    const size_t n = size_t(w) * size_t(h);
    std::vector<double> y(n), t(n), yb(n);
    for (size_t i = 0; i < n; ++i) y[i] = luma({c[3 * i], c[3 * i + 1], c[3 * i + 2]});
    const std::vector<double> k = fir_kernel(sigma);
    const long r = long(k.size() / 2);
    for (long py = 0; py < h; ++py)
        for (long px = 0; px < w; ++px) {
            double s = 0;
            for (long j = -r; j <= r; ++j) s += y[reflect(py + j, h) * size_t(w) + size_t(px)] * k[size_t(j + r)];
            t[size_t(py) * size_t(w) + size_t(px)] = s;
        }
    for (long py = 0; py < h; ++py)
        for (long px = 0; px < w; ++px) {
            double s = 0;
            for (long j = -r; j <= r; ++j) s += t[size_t(py) * size_t(w) + reflect(px + j, w)] * k[size_t(j + r)];
            yb[size_t(py) * size_t(w) + size_t(px)] = s;
        }
    for (size_t i = 0; i < n; ++i) {
        const double l = y[i];
        if (l > 1e-4) {
            const double f = (l + a * (l - yb[i]) * (clarity ? 4 * l * (1 - l) : 1.0)) / l;
            for (size_t ch = 0; ch < 3; ++ch) c[3 * i + ch] *= f;
        }
        for (size_t ch = 0; ch < 3; ++ch) c[3 * i + ch] = std::clamp(c[3 * i + ch], 0.0, 1.0);
    }
}
}  // namespace

void apply_edit_detail_cpu(std::span<float> rgb, int width, int height, const EditLayer& e) {
    if (width <= 0 || height <= 0 || rgb.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument("apply_edit_detail_cpu: need width, height > 0 and width*height*3 values");
    if (e.detail_identity() || std::max(width, height) < 8) return;
    std::vector<double> c(rgb.begin(), rgb.end());
    for (double& v : c) v = std::isnan(v) ? 0.0 : std::clamp(v, 0.0, 1.0);
    if (e.texture != 0) detail_step(c, width, height, texture_sigma(width, height), e.texture / 100, false);
    if (e.clarity != 0) detail_step(c, width, height, clarity_sigma(width, height), e.clarity / 100 * 0.8, true);
    for (size_t i = 0; i < c.size(); ++i) rgb[i] = float(c[i]);
}

EditUniforms make_edit_uniforms(const EditLayer& e, double mid_grey) {
    EditUniforms u{};
    u.contrast = float(e.contrast / 100);
    u.brightness = float(e.brightness / 100);
    u.highlights = float(e.highlights / 100);
    u.shadows = float(e.shadows / 100);
    u.black_point = float(-e.blacks / 100);
    u.white_point = float(e.whites / 100);
    u.saturation = float(1 + e.saturation / 100);
    u.vibrance = float(e.vibrance / 100);
    u.mid_grey = float(mid_grey);
    if (!e.hsl_identity()) {
        u.hsl_active = 1;
        for (size_t i = 0; i < 8; ++i) {
            u.hsl_hue[i] = float(e.hsl[i].hue * 30 * kPi / 180 / 100);
            u.hsl_sat[i] = float(e.hsl[i].saturation / 100);
            u.hsl_lum[i] = float(e.hsl[i].luminance / 100);
        }
    }
    u.point_count = float(e.points.size());
    for (size_t i = 0; i < e.points.size(); ++i) {
        const PointColor& p = e.points[i];
        const Feat k = feat_of(p.rgb);
        const double v[12] = {p.rgb[0], p.rgb[1], p.rgb[2], p.hue * 30 * kPi / 180 / 100, p.saturation / 100,
                              p.luminance / 100, hue_half(p), sat_half(p), lum_half(p), k.hue, k.chroma, k.l};
        for (size_t j = 0; j < 12; ++j) u.points[i * 12 + j] = float(v[j]);
    }
    if (!e.grading_identity()) {
        u.grade_active = 1;
        const GradeWheel* wheels[4] = {&e.grade_global, &e.grade_shadows, &e.grade_midtones, &e.grade_highlights};
        for (size_t k = 0; k < 4; ++k) {
            const Vec3 o = wheel_offset(*wheels[k]);
            for (size_t c = 0; c < 3; ++c) u.wheel[k * 4 + c] = float(o[c]);
            u.wheel[k * 4 + 3] = float(0.25 * wheels[k]->luminance);
        }
        u.blend_exp = float(std::exp2((150 - e.blending) / 100));
        u.balance_pivot = float(balance_pivot(mid_grey, e.balance));
    }
    return u;
}

}  // namespace otaru
