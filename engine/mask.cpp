// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-12-16 (NOTICE).
#include "engine/mask.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <set>
#include <stdexcept>
#include <string_view>

#include "engine/geometry.hpp"
#include "engine/settings.hpp"
#include "engine/settings_json.hpp"
#include "engine/transform.hpp"

namespace otaru {

namespace {

constexpr double kRad = std::numbers::pi / 180;

// metric = S x (W / L, H / L)
Vec2 metric_axes(double aspect) { return aspect >= 1 ? Vec2{1, 1 / aspect} : Vec2{aspect, 1}; }

double s01(double t) { return t * t * (3 - 2 * t); }
// smoothstep(e0, e1, x); equal edges a step at the edge, by a branch (MaskBaker.swift smooth_edges)
template <class T>
T smooth_edges(T e0, T e1, T x) {
    if (e0 == e1) return x < e0 ? T(0) : T(1);
    const T t = std::clamp((x - e0) / (e1 - e0), T(0), T(1));
    return t * t * (T(3) - T(2) * t);
}

// Layer2Local.swift l2MaskSample on a float plane: bilinear between texel centres, edges clamped (s inside [0, 1]^2)
double sample(const Plane& p, Vec2 s) {
    const double x = std::clamp(s[0] * p.w - 0.5, 0.0, p.w - 1.0), y = std::clamp(s[1] * p.h - 0.5, 0.0, p.h - 1.0);
    const int x0 = int(x), y0 = int(y), x1 = std::min(x0 + 1, p.w - 1), y1 = std::min(y0 + 1, p.h - 1);
    const double tx = x - x0, ty = y - y0;
    const auto at = [&](int i, int j) { return double(p.v[size_t(j) * size_t(p.w) + size_t(i)]); };
    const double top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx, bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
    return top + (bot - top) * ty;
}

Mat3 mat(double a, double b, double c, double d, double e, double f, double g, double h, double i) {
    Mat3 r;
    r.m = {{{a, b, c}, {d, e, f}, {g, h, i}}};
    return r;
}

}  // namespace

StrokePoint pack_point(Vec2 s) {
    const auto q = [](double v) { return uint16_t(std::lround((v > 0 ? std::min(v, 1.0) : 0.0) * 65535)); };   // NaN: 0
    return {q(s[0]), q(s[1])};
}

Vec2 unpack_point(StrokePoint p) { return {p[0] / 65535.0, p[1] / 65535.0}; }

void check_masks(const std::vector<Mask>& masks) {
    if (masks.size() > size_t(kMaxMasks)) throw std::invalid_argument("masks: more than " + std::to_string(kMaxMasks));
    double dabs = 0;            // stroke_dabs' count at most: a file's few points can lie far apart
    std::set<int> mids, pids;   // part ids unique over all masks: a brush plane's key is its part id
    for (const Mask& m : masks) {
        if (m.parts.size() > size_t(kMaxParts))
            throw std::invalid_argument("masks: mask " + std::to_string(m.id) + " has more than " + std::to_string(kMaxParts) + " parts");
        if (!mids.insert(m.id).second) throw std::invalid_argument("masks: mask id " + std::to_string(m.id) + " twice");
        // value ranges (plan R2, R12): NaN fails every test; rx, ry > 0 keep R4's division whole, r >= 0.002 bounds the dabs
        const auto in = [](double v, double lo, double hi, const std::string& what) {
            if (!(v >= lo && v <= hi)) throw std::invalid_argument("masks: " + what + " " + std::to_string(v) + " out of range");
        };
        const auto finite = [](double v, const std::string& what) {
            if (!std::isfinite(v)) throw std::invalid_argument("masks: " + what + " not finite");
        };
        const std::string mn = "mask " + std::to_string(m.id);
        in(m.amount, 0, 100, mn + " amount");
        in(m.moire, 0, 100, mn + " moire");   // P25b-R2
        in(m.exposure_ev, -4, 4, mn + " exposure");   // plan 29 task 5b
        check_edit_layer(m.edit, "masks: " + mn + " edit");          // as settings.edit and tone_curve (the pipeline's tables need them)
        check_curves(m.tone_curve, "masks: " + mn + " tone_curve");
        for (const MaskPart& p : m.parts) {
            if (!pids.insert(p.id).second) throw std::invalid_argument("masks: part id " + std::to_string(p.id) + " twice");
            const std::string pn = "part " + std::to_string(p.id);
            in(p.feather, 0, 1, pn + " feather");
            for (const double v : {p.rx, p.ry}) {
                finite(v, pn + " rx/ry");
                if (!(v > 0)) throw std::invalid_argument("masks: " + pn + " rx/ry " + std::to_string(v) + " not above 0");
            }
            for (const double v : {p.angle, p.a[0], p.a[1], p.b[0], p.b[1], p.centre[0], p.centre[1]}) finite(v, pn + " angle/a/b/centre");
            for (const StrokeRef& s : p.strokes) {
                in(s->r, 0.002, 0.5, pn + " stroke r");
                in(s->feather, 0, 100, pn + " stroke feather");
                in(s->flow, 0, 100, pn + " stroke flow");
                in(s->density, 0, 100, pn + " stroke density");
                double len = 0;
                for (size_t i = 1; i < s->pts.size(); ++i) {
                    const Vec2 a = unpack_point(s->pts[i - 1]), b = unpack_point(s->pts[i]);
                    len += std::hypot(b[0] - a[0], b[1] - a[1]);
                }
                dabs += 1 + len / (0.1 * s->r);
                if (dabs > kMaxDabs) throw std::invalid_argument("masks: too much brush painting");
            }
        }
    }
}

double linear_value(const MaskPart& p, Vec2 s, double aspect) {
    const Vec2 k = metric_axes(aspect);
    const double ax = p.a[0] * k[0], ay = p.a[1] * k[1], dx = p.b[0] * k[0] - ax, dy = p.b[1] * k[1] - ay;
    const double l2 = dx * dx + dy * dy;
    if (!(l2 > 0)) return 0;   // a = b
    const double t = ((s[0] * k[0] - ax) * dx + (s[1] * k[1] - ay) * dy) / l2;
    return 1 - s01(std::clamp(t, 0.0, 1.0));
}

double radial_value(const MaskPart& p, Vec2 s, double aspect) {
    const Vec2 k = metric_axes(aspect);
    const double qx = s[0] * k[0] - p.centre[0] * k[0], qy = s[1] * k[1] - p.centre[1] * k[1];
    const double c = std::cos(p.angle * kRad), sn = std::sin(p.angle * kRad);
    const double u = qx * c + qy * sn, v = -qx * sn + qy * c;   // R(-angle) q, + clockwise with y down
    const double d = std::hypot(u / std::max(p.rx, 1e-9), v / std::max(p.ry, 1e-9));
    return 1 - smooth_edges(1 - std::clamp(p.feather, 0.0, 1.0), 1.0, d);
}

std::vector<Dab> stroke_dabs(const Stroke& s, double aspect) {
    std::vector<Dab> out;
    if (s.pts.empty()) return out;
    const Vec2 k = metric_axes(aspect);
    // clamped to [0, 1] as SpektraLab's drawn() clamps flow and hardness
    const double F = std::clamp(s.flow / 100, 0.0, 1.0), h = std::clamp(1 - s.feather / 100, 0.0, 1.0),
                 D = std::clamp(s.density / 100, 0.0, 1.0);
    const Dab brush{0, 0, s.r, float(F), float(h), float(D), s.erase};
    const auto metric = [&](StrokePoint q) {
        const Vec2 u = unpack_point(q);
        return Vec2{u[0] * k[0], u[1] * k[1]};
    };
    const auto put = [&](double x, double y) {
        Dab d = brush;
        d.x = x, d.y = y;
        out.push_back(d);
    };
    const double step = std::max(0.1 * s.r, 1e-6);
    Vec2 a = metric(s.pts[0]);
    put(a[0], a[1]);
    out[0].start = true;
    double carried = 0;   // length since the last dab
    for (size_t i = 1; i < s.pts.size(); ++i) {
        const Vec2 b = metric(s.pts[i]);
        const double sx = b[0] - a[0], sy = b[1] - a[1], len = std::sqrt(sx * sx + sy * sy);
        if (len > 0) {
            double t = step - carried;
            for (; t <= len; t += step) put(a[0] + sx * (t / len), a[1] + sy * (t / len));
            carried = len - (t - step);
        }
        a = b;
    }
    return out;
}

void stamp_cpu(Plane& p, std::span<const Dab> dabs) {
    const double L = std::max(p.w, p.h);
    // each texel's c and the stroke it belongs to (1, 2, ... in this call), as MaskPlanes' scratch: another stroke's c reads 0
    std::vector<float> cov(p.v.size(), 0.f);
    std::vector<uint32_t> tag(p.v.size(), 0);
    uint32_t stroke = 1;
    for (const Dab& d : dabs) {
        if (d.start && &d != dabs.data()) ++stroke;
        const double cx = d.x * L, cy = d.y * L, rt = d.r * L;
        if (!(rt > 0)) continue;
        // the rectangle clamped as doubles, then made int (a huge r must not overflow an int)
        const int i0 = int(std::clamp(std::floor(cx - rt), 0.0, p.w - 1.0)), i1 = int(std::clamp(std::ceil(cx + rt), 0.0, p.w - 1.0));
        const int j0 = int(std::clamp(std::floor(cy - rt), 0.0, p.h - 1.0)), j1 = int(std::clamp(std::ceil(cy + rt), 0.0, p.h - 1.0));
        for (int j = j0; j <= j1; ++j)
            for (int i = i0; i <= i1; ++i) {
                const float rho = float(std::hypot(i + 0.5 - cx, j + 0.5 - cy) / rt);
                if (!(rho < 1)) continue;   // alpha 0 there: v as it was, either way
                const size_t k = size_t(j) * size_t(p.w) + size_t(i);
                if (tag[k] != stroke) tag[k] = stroke, cov[k] = 0;
                const float a = d.flow * (1.0f - smooth_edges(d.hard, 1.0f, rho)), c = cov[k];
                if (!(a > c)) continue;   // not above the stroke's c here: no change
                float& v = p.v[k];
                v = d.erase ? v * (1.0f - (a - c) * d.density / (1.0f - c * d.density)) : v + (a - c) / (1.0f - c) * std::max(d.density - v, 0.0f);
                cov[k] = a;
            }
    }
}

double join(double m, double c, Join j, bool invert) {
    if (invert) c = 1 - c;
    switch (j) {
    case Join::add: return m + c - m * c;
    case Join::subtract: return m * (1 - c);
    case Join::intersect: return m * c;
    }
    return m;
}

float mask_value_cpu(const Mask& mask, const PlaneSet& planes, Vec2 s, double aspect) {
    if (!(s[0] >= 0 && s[0] <= 1 && s[1] >= 0 && s[1] <= 1)) return 0;   // outside the picture (NaN too)
    double m = 0;
    for (const MaskPart& p : mask.parts) {
        double c = 0;
        switch (p.kind) {
        case PartKind::linear: c = linear_value(p, s, aspect); break;
        case PartKind::radial: c = radial_value(p, s, aspect); break;
        case PartKind::brush: c = sample(*planes.at(p.id), s); break;
        }
        m = join(m, c, p.join, p.invert);
    }
    return float(m);
}

Mat3 mask_frame(const RenderSettings& settings, int w, int h, bool uncropped_view) {
    const Geometry g = uncropped_view ? view_geometry(settings.geometry) : settings.geometry;
    const Geometry f = fit_inside(g, w, h);
    const PxSize t = turned_size(w, h, g), o = geometry_size(w, h, g);
    // output px (pixel centres at + 0.5) -> the turned-frame point: UprightPoints::at's two forms, its integer crop origin at angle 0
    Mat3 crop;
    if (g.angle == 0) {
        const std::array<int, 2> c0 = crop_origin(w, h, g);
        crop = mat(1, 0, c0[0], 0, 1, c0[1], 0, 0, 1);
    } else {
        const double fx = f.cx * t.w, fy = f.cy * t.h, hw = o.w / 2.0, hh = o.h / 2.0;
        const double c = std::cos(g.angle * kRad), s = std::sin(g.angle * kRad);
        crop = mat(c, s, fx - c * hw - s * hh, -s, c, fy + s * hw - c * hh, 0, 0, 1);
    }
    Mat3 tf = mat(1, 0, 0, 0, 1, 0, 0, 0, 1);   // the transform's inverse about the turned frame's centre
    if (settings.transform.acts()) tf = TransformMap(settings.transform, t.w, t.h).matrix();
    Mat3 turn;   // the turn taken back about the centres (UprightPoints::at's sign changes)
    switch (g.turn & 3) {
    case 1: turn = mat(0, 1, 0, -1, 0, 0, 0, 0, 1); break;
    case 2: turn = mat(-1, 0, 0, 0, -1, 0, 0, 0, 1); break;
    case 3: turn = mat(0, -1, 0, 1, 0, 0, 0, 0, 1); break;
    default: turn = mat(1, 0, 0, 0, 1, 0, 0, 0, 1); break;
    }
    const Mat3 mirror = mat(g.mirror ? -1 : 1, 0, 0, 0, 1, 0, 0, 0, 1);
    return mat(1.0 / w, 0, 0, 0, 1.0 / h, 0, 0, 0, 1) * mat(1, 0, w / 2.0, 0, 1, h / 2.0, 0, 0, 1) * mirror * turn * tf *
           mat(1, 0, -t.w / 2.0, 0, 1, -t.h / 2.0, 0, 0, 1) * crop * mat(o.w, 0, 0, 0, o.h, 0, 0, 0, 1);
}

Vec2 mask_frame_point(const Mat3& f, Vec2 o) {
    const Vec3 v = f * Vec3{o[0], o[1], 1};
    if (!(v[2] > kTfMinW)) return {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
    return {v[0] / v[2], v[1] / v[2]};
}

// ---- JSON (plan 24 task 3, P24-R7)

namespace {

using Json = nlohmann::json;

constexpr const char* kKinds[] = {"brush", "linear", "radial"};   // PartKind order
constexpr const char* kJoins[] = {"add", "subtract", "intersect"};   // Join order
constexpr std::string_view kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

[[noreturn]] void bad(const std::string& at, const std::string& why) { throw std::runtime_error(at + ": " + why); }

// SpektraLab's pack (LocalLayers.swift): x then y, uint16 little-endian, base64 with padding
std::string pts_base64(std::span<const StrokePoint> pts) {
    std::string bytes;
    bytes.reserve(pts.size() * 4);
    for (const StrokePoint& p : pts)
        for (const uint16_t v : p) {
            bytes += char(v & 0xff);
            bytes += char(v >> 8);
        }
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const size_t n = std::min<size_t>(3, bytes.size() - i);
        uint32_t w = 0;
        for (size_t k = 0; k < 3; ++k) w = w << 8 | (k < n ? uint8_t(bytes[i + k]) : 0u);
        for (size_t k = 0; k < 4; ++k) out += k <= n ? kB64[w >> (18 - 6 * k) & 63] : '=';
    }
    return out;
}

// pts_base64's text back; only the text pts_base64 writes is taken (whole points, padding, no stray bits)
std::vector<StrokePoint> pts_from(const Json& v, const std::string& at) {
    if (!v.is_string()) bad(at, "not text");
    const std::string& s = v.get_ref<const std::string&>();
    std::string bytes;
    uint32_t w = 0;
    int bits = 0;
    for (const char c : s) {
        if (c == '=') break;
        const size_t x = kB64.find(c);
        if (x == std::string_view::npos) bad(at, "not base64");
        w = w << 6 | uint32_t(x);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes += char(w >> bits & 0xff);
        }
    }
    if (bytes.size() % 4) bad(at, "not whole points");
    std::vector<StrokePoint> pts(bytes.size() / 4);
    const auto u16 = [&](size_t i) { return uint16_t(uint8_t(bytes[i]) | uint8_t(bytes[i + 1]) << 8); };
    for (size_t i = 0; i < pts.size(); ++i) pts[i] = {u16(4 * i), u16(4 * i + 2)};
    if (pts_base64(pts) != s) bad(at, "not base64 as written");
    return pts;
}

// o has exactly `keys`, and of `optional` any
void exact(const Json& o, std::initializer_list<const char*> keys, const std::string& at, std::initializer_list<const char*> optional = {}) {
    if (!o.is_object()) bad(at, "not an object");
    for (const char* k : keys)
        if (!o.contains(k)) bad(at, std::string("no \"") + k + "\"");
    const auto known = [&](const std::string& k) {
        const auto is = [&](const char* x) { return k == x; };
        return std::any_of(keys.begin(), keys.end(), is) || std::any_of(optional.begin(), optional.end(), is);
    };
    for (const auto& [k, v] : o.items())
        if (!known(k)) bad(at, "unknown key \"" + k + "\"");
}
double number(const Json& v, const std::string& at) {
    if (!v.is_number()) bad(at, "not a number");
    return v.get<double>();
}
bool boolean(const Json& v, const std::string& at) {
    if (!v.is_boolean()) bad(at, "not true or false");
    return v.get<bool>();
}
int id_of(const Json& v, const std::string& at) {
    if (!v.is_number_integer() || v.get<double>() < std::numeric_limits<int>::min() || v.get<double>() > std::numeric_limits<int>::max())
        bad(at, "not a whole number");
    return int(v.get<int64_t>());
}
Vec2 vec2(const Json& v, const std::string& at) {
    if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number()) bad(at, "not [x, y]");
    return {v[0].get<double>(), v[1].get<double>()};
}
template <size_t N>
int name_of(const Json& v, const char* const (&names)[N], const std::string& at) {
    if (v.is_string())
        for (size_t i = 0; i < N; ++i)
            if (v.get_ref<const std::string&>() == names[i]) return int(i);
    bad(at, "not a known name");
}
std::vector<int> ids(const Json& v, const std::string& at) {
    if (!v.is_array()) bad(at, "not a list");
    std::vector<int> out;
    for (const Json& x : v) out.push_back(id_of(x, at));
    return out;
}

Json stroke_json(const Stroke& s) {
    return {{"r", s.r}, {"feather", s.feather}, {"flow", s.flow}, {"density", s.density}, {"erase", s.erase}, {"pts", pts_base64(s.pts)}};
}
Json strokes_json(std::span<const StrokeRef> v) {
    Json out = Json::array();
    for (const StrokeRef& s : v) out.push_back(stroke_json(*s));
    return out;
}
Stroke stroke_from(const Json& j, const std::string& at) {
    exact(j, {"r", "feather", "flow", "density", "erase", "pts"}, at);
    Stroke s;
    s.r = number(j.at("r"), at + ".r");
    s.feather = number(j.at("feather"), at + ".feather");
    s.flow = number(j.at("flow"), at + ".flow");
    s.density = number(j.at("density"), at + ".density");
    s.erase = boolean(j.at("erase"), at + ".erase");
    s.pts = pts_from(j.at("pts"), at + ".pts");
    return s;
}
std::vector<StrokeRef> strokes_from(const Json& v, const std::string& at) {
    if (!v.is_array()) bad(at, "not a list");
    std::vector<StrokeRef> out;
    for (size_t i = 0; i < v.size(); ++i) out.emplace_back(stroke_from(v[i], at + "[" + std::to_string(i) + "]"));
    return out;
}

// A part's keys but "id" and "strokes"; a mask's but "id" and "parts" (the keys a step compares one by one). "moire" and "exposure" are
// always here, so a step's "d" holds them whenever they changed, back to 0 too; masks_json leaves a 0 out (P25b-R11, plan 29 task 5b).
Json part_head_json(const MaskPart& p) {
    return {{"kind", kKinds[int(p.kind)]}, {"join", kJoins[int(p.join)]}, {"invert", p.invert}, {"a", {p.a[0], p.a[1]}}, {"b", {p.b[0], p.b[1]}},
            {"centre", {p.centre[0], p.centre[1]}}, {"rx", p.rx}, {"ry", p.ry}, {"angle", p.angle}, {"feather", p.feather}};
}
Json mask_head_json(const Mask& m) {
    return {{"name", m.name}, {"show", m.show}, {"amount", m.amount}, {"moire", m.moire}, {"exposure", m.exposure_ev},
            {"edit", edit_layer_json(m.edit)}, {"tone_curve", curve_set_json(m.tone_curve)}};
}
// One key of part_head_json, or "strokes" as a whole list
void part_key(MaskPart& p, const std::string& k, const Json& v, const std::string& at) {
    const std::string a = at + "." + k;
    if (k == "kind") p.kind = PartKind(name_of(v, kKinds, a));
    else if (k == "join") p.join = Join(name_of(v, kJoins, a));
    else if (k == "invert") p.invert = boolean(v, a);
    else if (k == "a") p.a = vec2(v, a);
    else if (k == "b") p.b = vec2(v, a);
    else if (k == "centre") p.centre = vec2(v, a);
    else if (k == "rx") p.rx = number(v, a);
    else if (k == "ry") p.ry = number(v, a);
    else if (k == "angle") p.angle = number(v, a);
    else if (k == "feather") p.feather = number(v, a);
    else if (k == "strokes") p.strokes = strokes_from(v, a);
    else bad(at, "unknown key \"" + k + "\"");
}
// One key of mask_head_json
void mask_key(Mask& m, const std::string& k, const Json& v, const std::string& at) {
    const std::string a = at + "." + k;
    if (k == "name") {
        if (!v.is_string()) bad(a, "not text");
        m.name = v.get<std::string>();
    } else if (k == "show") {
        m.show = boolean(v, a);
    } else if (k == "amount") {
        m.amount = number(v, a);
    } else if (k == "moire") {
        m.moire = number(v, a);
    } else if (k == "exposure") {
        m.exposure_ev = number(v, a);
    } else if (k == "edit") {
        m.edit = edit_layer_from(v, at);
        if (!m.edit.points.empty()) bad(a, "a mask's edit has no points");   // P24-R2
    } else if (k == "tone_curve") {
        m.tone_curve = curve_set_from(v, at, "tone_curve");
    } else {
        bad(at, "unknown key \"" + k + "\"");
    }
}

void checked(const std::vector<Mask>& masks) {
    try {
        check_masks(masks);
    } catch (const std::invalid_argument& e) {
        throw std::runtime_error(e.what());
    }
}

template <class T>
const T* by_id(const std::vector<T>& v, int id) {
    const auto it = std::find_if(v.begin(), v.end(), [&](const T& x) { return x.id == id; });
    return it == v.end() ? nullptr : &*it;
}
// The members of now that differ from before's, by their text (a zero's sign too, as edits.cpp's same_value)
Json changed(const Json& before, const Json& now) {
    Json c = Json::object();
    for (const auto& [k, v] : now.items())
        if (before.at(k).dump() != v.dump()) c[k] = v;
    return c;
}
// Every key of `entries` is the text of one of `order`
void entries_in(const Json& entries, const std::vector<int>& order, const std::string& at) {
    for (const auto& [k, v] : entries.items())
        if (std::none_of(order.begin(), order.end(), [&](int id) { return std::to_string(id) == k; })) bad(at, "\"" + k + "\" is not in the order");
}

// ponytail: a mask or part that is == (a zero's sign aside, and strokes of equal content) is not written; reread it has before's values.
Json parts_step_json(const std::vector<MaskPart>& before, const std::vector<MaskPart>& now) {
    static const MaskPart kNew{};
    Json order = Json::array(), p = Json::object();
    for (const MaskPart& n : now) {
        order.push_back(n.id);
        const MaskPart* b = by_id(before, n.id);
        if (b && *b == n) continue;
        const MaskPart& base = b ? *b : kNew;
        Json c = changed(part_head_json(base), part_head_json(n));
        if (!(base.strokes == n.strokes)) {
            const bool add = n.strokes.size() > base.strokes.size() && std::equal(base.strokes.begin(), base.strokes.end(), n.strokes.begin());
            c["strokes"] = add ? Json{{"add", strokes_json(std::span(n.strokes).subspan(base.strokes.size()))}} : strokes_json(n.strokes);
        }
        if (!c.empty()) p[std::to_string(n.id)] = std::move(c);
    }
    return {{"order", std::move(order)}, {"p", std::move(p)}};
}

std::vector<MaskPart> parts_step_from(const std::vector<MaskPart>& before, const Json& d, const std::string& at) {
    exact(d, {"order", "p"}, at);
    const Json& p = d.at("p");
    if (!p.is_object()) bad(at + ".p", "not an object");
    const std::vector<int> order = ids(d.at("order"), at + ".order");
    entries_in(p, order, at + ".p");
    std::vector<MaskPart> out;
    for (const int id : order) {
        const MaskPart* b = by_id(before, id);
        MaskPart x = b ? *b : MaskPart{};
        x.id = id;
        if (const auto e = p.find(std::to_string(id)); e != p.end()) {
            const std::string pa = at + ".p." + std::to_string(id);
            if (!e->is_object()) bad(pa, "not an object");
            if (e->empty()) bad(pa, "holds no key");
            for (const auto& [k, v] : e->items()) {
                if (k == "strokes" && v.is_object()) {   // {"add": [...]}: after before's, the same objects
                    exact(v, {"add"}, pa + ".strokes");
                    if (v.at("add").empty()) bad(pa + ".strokes.add", "no stroke");
                    for (StrokeRef& s : strokes_from(v.at("add"), pa + ".strokes.add")) x.strokes.push_back(std::move(s));
                } else {
                    part_key(x, k, v, pa);
                }
            }
        }
        out.push_back(std::move(x));
    }
    return out;
}

}  // namespace

Json masks_json(const std::vector<Mask>& masks) {
    Json out = Json::array();
    for (const Mask& m : masks) {
        Json mj = mask_head_json(m);
        if (m.moire == 0) mj.erase("moire");   // P25b-R11: a mask without moire has the bytes of before plan 25b
        if (m.exposure_ev == 0) mj.erase("exposure");   // plan 29 task 5b: the same for its Exposure
        mj["id"] = m.id;
        Json parts = Json::array();
        for (const MaskPart& p : m.parts) {
            Json pj = part_head_json(p);
            pj["id"] = p.id;
            pj["strokes"] = strokes_json(p.strokes);
            parts.push_back(std::move(pj));
        }
        mj["parts"] = std::move(parts);
        out.push_back(std::move(mj));
    }
    return out;
}

std::vector<Mask> masks_from_json(const Json& j) {
    try {
        if (!j.is_array()) bad("masks", "not a list");
        std::vector<Mask> out;
        for (size_t i = 0; i < j.size(); ++i) {
            const std::string at = "masks[" + std::to_string(i) + "]";
            const Json& mj = j[i];
            exact(mj, {"id", "name", "show", "amount", "edit", "tone_curve", "parts"}, at, {"moire", "exposure"});   // none: 0
            Mask m;
            m.id = id_of(mj.at("id"), at + ".id");
            for (const auto& [k, v] : mj.items())
                if (k != "id" && k != "parts") mask_key(m, k, v, at);
            const Json& parts = mj.at("parts");
            if (!parts.is_array()) bad(at + ".parts", "not a list");
            for (size_t n = 0; n < parts.size(); ++n) {
                const std::string pa = at + ".parts[" + std::to_string(n) + "]";
                exact(parts[n], {"id", "kind", "join", "invert", "a", "b", "centre", "rx", "ry", "angle", "feather", "strokes"}, pa);
                MaskPart p;
                p.id = id_of(parts[n].at("id"), pa + ".id");
                for (const auto& [k, v] : parts[n].items())
                    if (k != "id") part_key(p, k, v, pa);
                m.parts.push_back(std::move(p));
            }
            out.push_back(std::move(m));
        }
        checked(out);
        return out;
    } catch (const Json::exception& e) {   // a curve value of the wrong type (curve_set_from)
        throw std::runtime_error(std::string("masks: ") + e.what());
    }
}

Json masks_step_json(const std::vector<Mask>& before, const std::vector<Mask>& now) {
    if (now == before) return nullptr;
    if (now.empty()) return Json::array();   // B2: without it a reopened record brings the deleted masks back
    static const Mask kNew{};
    Json order = Json::array(), m = Json::object();
    for (const Mask& n : now) {
        order.push_back(n.id);
        const Mask* b = by_id(before, n.id);
        if (b && *b == n) continue;
        const Mask& base = b ? *b : kNew;
        Json c = changed(mask_head_json(base), mask_head_json(n));
        if (!(base.parts == n.parts)) c["parts"] = parts_step_json(base.parts, n.parts);
        if (!c.empty()) m[std::to_string(n.id)] = std::move(c);
    }
    return {{"order", std::move(order)}, {"m", std::move(m)}};
}

std::vector<Mask> masks_step_from(const std::vector<Mask>& before, const Json& d, const std::string& where) {
    try {
        if (d.is_array()) return masks_from_json(d);
        exact(d, {"order", "m"}, "masks");
        const Json& m = d.at("m");
        if (!m.is_object()) bad("masks.m", "not an object");
        const std::vector<int> order = ids(d.at("order"), "masks.order");
        entries_in(m, order, "masks.m");
        std::vector<Mask> out;
        for (const int id : order) {
            const Mask* b = by_id(before, id);
            Mask x = b ? *b : Mask{};
            x.id = id;
            if (const auto e = m.find(std::to_string(id)); e != m.end()) {
                const std::string at = "masks.m." + std::to_string(id);
                if (!e->is_object()) bad(at, "not an object");
                if (e->empty()) bad(at, "holds no key");
                for (const auto& [k, v] : e->items()) {
                    if (k == "parts") x.parts = parts_step_from(x.parts, v, at + ".parts");
                    else mask_key(x, k, v, at);
                }
            }
            out.push_back(std::move(x));
        }
        if (out.empty()) bad("masks", "no mask: an emptied list is []");
        checked(out);
        return out;
    } catch (const std::exception& e) {
        throw std::runtime_error(where + ": " + e.what());
    }
}

}  // namespace otaru
