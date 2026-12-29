#include "engine/geometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

#include "engine/code_value.hpp"
#include "engine/parallel.hpp"
#include "engine/settings_json.hpp"

namespace otaru {

namespace {

constexpr double kRad = std::numbers::pi / 180;

// The pixel of the upright photo that turned-frame pixel (X, Y) shows: undo the turn, then the mirror.
size_t source_index(int w, int h, const Geometry& g, int X, int Y) {
    int mx, my;
    switch (g.turn & 3) {
    case 1: mx = Y; my = h - 1 - X; break;
    case 2: mx = w - 1 - X; my = h - 1 - Y; break;
    case 3: mx = w - 1 - Y; my = X; break;
    default: mx = X; my = Y; break;
    }
    return size_t(my) * size_t(w) + size_t(g.mirror ? w - 1 - mx : mx);
}

template <class T>
T to_sample(double v) {
    if constexpr (std::is_integral_v<T>) return T(std::lround(v));
    else return T(v);
}

}  // namespace

std::array<int, 2> crop_origin(int w, int h, const Geometry& g) {
    const Geometry f = fit_inside(g, w, h);
    const PxSize t = turned_size(w, h, g), o = geometry_size(w, h, g);
    return {std::clamp(int(std::lround(f.cx * t.w - o.w / 2.0)), 0, t.w - o.w),
            std::clamp(int(std::lround(f.cy * t.h - o.h / 2.0)), 0, t.h - o.h)};
}

PxSize turned_size(int w, int h, const Geometry& g) { return g.turn & 1 ? PxSize{h, w} : PxSize{w, h}; }

Geometry view_geometry(const Geometry& g) {
    Geometry v;
    v.turn = g.turn;
    v.mirror = g.mirror;
    return v;
}

double fit_scale(int w, int h, const Geometry& g) {
    const PxSize t = turned_size(w, h, g);
    const double c = std::abs(std::cos(g.angle * kRad)), s = std::abs(std::sin(g.angle * kRad));
    // the rotated box scaled by k reaches k * (w W'/2 |cos| + h H'/2 |sin|) sideways, k * (w W'/2 |sin| + h H'/2 |cos|) up and down
    const double dx = g.w * t.w / 2 * c + g.h * t.h / 2 * s, dy = g.w * t.w / 2 * s + g.h * t.h / 2 * c;
    const double inf = std::numeric_limits<double>::infinity();
    const double kx = dx > 0 ? std::min(g.cx, 1 - g.cx) * t.w / dx : inf;
    const double ky = dy > 0 ? std::min(g.cy, 1 - g.cy) * t.h / dy : inf;
    return std::min(kx, ky);
}

Geometry fit_inside(const Geometry& g, int w, int h) {
    const double k = fit_scale(w, h, g);
    if (k >= 1 - 1e-12) return g;   // rounding must not shrink a box that fits
    Geometry r = g;
    r.w *= k;
    r.h *= k;
    return r;
}

bool inside(int w, int h, const Geometry& g, double eps) { return fit_scale(w, h, g) >= 1 - eps; }

PxSize geometry_size(int w, int h, const Geometry& g) {
    const Geometry f = fit_inside(g, w, h);
    const PxSize t = turned_size(w, h, g);
    return {std::max(1, int(std::lround(f.w * t.w))), std::max(1, int(std::lround(f.h * t.h)))};
}

Vec2 source_point(int w, int h, const Geometry& g, double u, double v) {
    const Geometry f = fit_inside(g, w, h);
    const PxSize t = turned_size(w, h, g), o = geometry_size(w, h, g);
    const double dx = u + 0.5 - o.w / 2.0, dy = v + 0.5 - o.h / 2.0;
    const double c = std::cos(g.angle * kRad), s = std::sin(g.angle * kRad);
    return {f.cx * t.w + c * dx + s * dy, f.cy * t.h - s * dx + c * dy};
}

Vec2 upright_point(int w, int h, const Geometry& g, const Transform& t, double u, double v) { return UprightPoints(w, h, g, t).at(u, v); }

UprightPoints::UprightPoints(int w, int h, const Geometry& g, const Transform& t)
    : w_(w), h_(h), turn_(g.turn & 3), mirror_(g.mirror), angle0_(g.angle == 0), x0_(0), y0_(0), fx_(0), fy_(0), hw_(0), hh_(0),
      cos_(0), sin_(0) {
    if (t.acts()) {   // plan 21: the transform's inverse on the turned frame
        const PxSize f = turned_size(w, h, g);
        TransformMap m(t, f.w, f.h);
        if (!m.identity()) {
            tf_ = m;
            tcx_ = f.w / 2.0;
            tcy_ = f.h / 2.0;
        }
    }
    if (angle0_) {
        const std::array<int, 2> c0 = crop_origin(w, h, g);
        x0_ = c0[0];
        y0_ = c0[1];
    } else {   // source_point's values
        const Geometry f = fit_inside(g, w, h);
        const PxSize t = turned_size(w, h, g), o = geometry_size(w, h, g);
        fx_ = f.cx * t.w;
        fy_ = f.cy * t.h;
        hw_ = o.w / 2.0;
        hh_ = o.h / 2.0;
        cos_ = std::cos(g.angle * kRad);
        sin_ = std::sin(g.angle * kRad);
    }
}

Vec2 UprightPoints::at(double u, double v) const {
    Vec2 q;   // the turned-frame point: at angle 0 the centre of the pixel apply_geometry copies, else source_point
    if (angle0_) {
        q = {x0_ + u + 0.5, y0_ + v + 0.5};
    } else {   // source_point, the same expressions
        const double dx = u + 0.5 - hw_, dy = v + 0.5 - hh_;
        q = {fx_ + cos_ * dx + sin_ * dy, fy_ - sin_ * dx + cos_ * dy};
    }
    if (tf_) {   // plan 21: before the transform, about the turned frame's centre; the turn and the mirror taken back about the photo's
        const Vec2 s = tf_->centred({q[0] - tcx_, q[1] - tcy_});
        double ex, ey;   // source_index's turn on centred points: exact sign changes
        switch (turn_) {
        case 1: ex = s[1]; ey = -s[0]; break;
        case 2: ex = -s[0]; ey = -s[1]; break;
        case 3: ex = -s[1]; ey = s[0]; break;
        default: ex = s[0]; ey = s[1]; break;
        }
        return {w_ / 2.0 + (mirror_ ? -ex : ex), h_ / 2.0 + ey};
    }
    double mx, my;   // source_index's turn taken back, on continuous points (pixel X covers [X, X + 1))
    switch (turn_) {
    case 1: mx = q[1]; my = h_ - q[0]; break;
    case 2: mx = w_ - q[0]; my = h_ - q[1]; break;
    case 3: mx = w_ - q[1]; my = q[0]; break;
    default: mx = q[0]; my = q[1]; break;
    }
    return {mirror_ ? w_ - mx : mx, my};
}

namespace {

// apply_geometry from samples of type In into Out (In = Out = float or uint8_t; In = uint16_t codes read as code_value into
// float, P17c-R5; a picture's codes through its transform into float, P17d-R3): one code, so the codes' result is
// apply_geometry<float> of s[i] of each sample, bit for bit.
template <class In, class Out>
std::vector<Out> geometry_of(Samples<In> px, int w, int h, int channels, const Geometry& g, int threads) {
    if (w <= 0 || h <= 0 || channels <= 0 || px.size() != size_t(w) * size_t(h) * size_t(channels))
        throw std::invalid_argument("apply_geometry: need w, h, channels > 0 and w*h*channels values");
    const PxSize t = turned_size(w, h, g), o = geometry_size(w, h, g);
    const size_t ch = size_t(channels);
    std::vector<Out> out(size_t(o.w) * size_t(o.h) * ch);
    if (g.angle == 0) {
        const std::array<int, 2> c0 = crop_origin(w, h, g);
        const int x0 = c0[0], y0 = c0[1];
        parallel_chunks(o.h, threads, [&](int v0, int v1) {
            for (int v = v0; v < v1; ++v)
                for (int u = 0; u < o.w; ++u) {
                    const size_t s = source_index(w, h, g, x0 + u, y0 + v) * ch, d = (size_t(v) * size_t(o.w) + size_t(u)) * ch;
                    for (size_t c = 0; c < ch; ++c) out[d + c] = Out(px[s + c]);
                }
        });
        return out;
    }
    parallel_chunks(o.h, threads, [&](int v0, int v1) {
        for (int v = v0; v < v1; ++v)
            for (int u = 0; u < o.w; ++u) {
                const Vec2 p = source_point(w, h, g, u, v);
                const double fx = p[0] - 0.5, fy = p[1] - 0.5;
                const double ix = std::floor(fx), iy = std::floor(fy), tx = fx - ix, ty = fy - iy;
                const int xa = std::clamp(int(ix), 0, t.w - 1), xb = std::clamp(int(ix) + 1, 0, t.w - 1);
                const int ya = std::clamp(int(iy), 0, t.h - 1), yb = std::clamp(int(iy) + 1, 0, t.h - 1);
                const size_t aa = source_index(w, h, g, xa, ya) * ch, ab = source_index(w, h, g, xb, ya) * ch;
                const size_t ba = source_index(w, h, g, xa, yb) * ch, bb = source_index(w, h, g, xb, yb) * ch;
                for (size_t c = 0; c < ch; ++c) {
                    const double top = px[aa + c] * (1 - tx) + px[ab + c] * tx, bot = px[ba + c] * (1 - tx) + px[bb + c] * tx;
                    out[(size_t(v) * size_t(o.w) + size_t(u)) * ch + c] = to_sample<Out>(top * (1 - ty) + bot * ty);
                }
            }
    });
    return out;
}

}  // namespace

template <class T>
std::vector<T> apply_geometry(std::span<const T> px, int w, int h, int channels, const Geometry& g, int threads) {
    return geometry_of<T, T>(Samples<T>{px}, w, h, channels, g, threads);
}

template std::vector<float> apply_geometry<float>(std::span<const float>, int, int, int, const Geometry&, int);
template std::vector<uint8_t> apply_geometry<uint8_t>(std::span<const uint8_t>, int, int, int, const Geometry&, int);

std::vector<float> apply_geometry_codes(std::span<const uint16_t> codes, int w, int h, const Geometry& g, int threads) {
    return geometry_of<uint16_t, float>(Samples<uint16_t>{codes}, w, h, 3, g, threads);
}

template <class T>
std::vector<float> apply_geometry_samples(Samples<T> s, int w, int h, const Geometry& g, int threads) {
    return geometry_of<T, float>(s, w, h, 3, g, threads);
}

template std::vector<float> apply_geometry_samples<float>(Samples<float>, int, int, const Geometry&, int);
template std::vector<float> apply_geometry_samples<uint16_t>(Samples<uint16_t>, int, int, const Geometry&, int);
template std::vector<float> apply_geometry_samples<uint8_t>(Samples<uint8_t>, int, int, const Geometry&, int);

Geometry rotate_right(const Geometry& g) {
    Geometry r = g;
    r.turn = (g.turn + 1) & 3;
    r.cx = 1 - g.cy;
    r.cy = g.cx;
    r.w = g.h;
    r.h = g.w;
    return r;
}

Geometry rotate_left(const Geometry& g) {
    Geometry r = g;
    r.turn = (g.turn + 3) & 3;
    r.cx = g.cy;
    r.cy = 1 - g.cx;
    r.w = g.h;
    r.h = g.w;
    return r;
}

Geometry flip_horizontal(const Geometry& g) {
    Geometry r = g;
    r.mirror = !g.mirror;
    r.turn = (4 - g.turn) & 3;
    r.angle = -g.angle;
    r.cx = 1 - g.cx;
    return r;
}

Geometry flip_vertical(const Geometry& g) { return rotate_right(rotate_right(flip_horizontal(g))); }   // + 180 degrees

double geometry_pixel_size_um(double film_format_mm, int frame_long_side, int crop_long_side, int input_long_side) {
    // film * 1000 / frame * crop / input, ordered so an identity geometry is bit-equal to pixel_size_um
    return film_format_mm * 1000 * crop_long_side / (double(frame_long_side) * input_long_side);
}

namespace {

[[noreturn]] void bad_geometry(const char* key, const char* why) { throw std::invalid_argument(std::string("geometry.") + key + ": " + why); }
void check_in(double v, double lo, double hi, const char* key) {
    if (!std::isfinite(v)) bad_geometry(key, "not a finite number");
    if (v < lo || v > hi) bad_geometry(key, "out of range");
}

}  // namespace

Geometry clamped_geometry(Geometry g) {
    const auto pick = [](double v, double lo, double hi, double identity) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : identity;
    };
    g.turn = ((g.turn % 4) + 4) % 4;
    g.angle = pick(g.angle, -45, 45, 0);
    g.cx = pick(g.cx, 0, 1, 0.5);
    g.cy = pick(g.cy, 0, 1, 0.5);
    g.w = pick(g.w, std::numeric_limits<double>::min(), 1, 1);
    g.h = pick(g.h, std::numeric_limits<double>::min(), 1, 1);
    return g;
}

void check_geometry(const Geometry& g) {
    if (g.turn < 0 || g.turn > 3) bad_geometry("turn", "out of range");
    check_in(g.angle, -45, 45, "angle");
    check_in(g.cx, 0, 1, "cx");
    check_in(g.cy, 0, 1, "cy");
    check_in(g.w, std::numeric_limits<double>::min(), 1, "w");   // 0 < w
    check_in(g.h, std::numeric_limits<double>::min(), 1, "h");
}

nlohmann::json geometry_json(const Geometry& g) {
    return {{"turn", g.turn}, {"mirror", g.mirror}, {"angle", g.angle}, {"cx", g.cx}, {"cy", g.cy}, {"w", g.w}, {"h", g.h}};
}

Geometry geometry_from(const nlohmann::json& j, const std::string& where) {
    const std::string at = where + ": geometry";
    if (!j.is_object()) throw std::runtime_error(at + ": not an object");
    constexpr const char* keys[] = {"turn", "mirror", "angle", "cx", "cy", "w", "h"};
    for (const char* k : keys)
        if (!j.contains(k)) throw std::runtime_error(at + ": no \"" + k + "\"");
    for (const auto& [k, v] : j.items())
        if (std::none_of(std::begin(keys), std::end(keys), [&](const char* x) { return k == x; }))
            throw std::runtime_error(at + ": unknown key \"" + k + "\"");
    const auto number = [&](const char* k) {
        if (!j.at(k).is_number()) throw std::runtime_error(at + "." + k + ": not a number");
        return j.at(k).get<double>();
    };
    Geometry g;
    if (!j.at("turn").is_number_integer()) throw std::runtime_error(at + ".turn: not a whole number");
    if (!j.at("mirror").is_boolean()) throw std::runtime_error(at + ".mirror: not true or false");
    const double turn = j.at("turn").get<double>();
    g.turn = turn < 0 || turn > 3 ? int(turn < 0 ? -1 : 4) : int(turn);   // out of range stays out for check_geometry
    g.mirror = j.at("mirror").get<bool>();
    g.angle = number("angle");
    g.cx = number("cx");
    g.cy = number("cy");
    g.w = number("w");
    g.h = number("h");
    try {
        check_geometry(g);
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return g;
}

}  // namespace otaru
