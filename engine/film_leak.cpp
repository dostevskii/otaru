// Light leaks (film_leak.hpp).
#include "engine/film_leak.hpp"
#include "engine/parallel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace otaru {
namespace {

struct Rng {   // splitmix64
    uint64_t s;
    uint64_t next() {
        s += 0x9e3779b97f4a7c15ull;
        uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    double u() { return double(next() >> 11) * 0x1p-53; }
    double in(double a, double b) { return a + (b - a) * u(); }
    bool chance(double p) { return u() < p; }
};

// Smooth noise, about -1..1, one feature per unit; n octaves, each half as strong and twice as fine.
struct Noise {
    uint32_t seed;
    double at(int x, int y) const {
        uint32_t h = seed ^ (uint32_t(x) * 0x8da6b343u) ^ (uint32_t(y) * 0xd8163841u);
        h = (h ^ (h >> 15)) * 0x2c1b3c6du;
        h = (h ^ (h >> 12)) * 0x297a2d39u;
        return double(h ^ (h >> 15)) * 0x1p-31 - 1;
    }
    double operator()(double x, double y = 0, int octaves = 1) const {
        double sum = 0, a = 1, all = 0;
        for (int o = 0; o < octaves; ++o, a /= 2, x = 2 * x + 17.3, y = 2 * y + 5.7) {
            const double fx = std::floor(x), fy = std::floor(y), tx = x - fx, ty = y - fy;
            const double sx = tx * tx * (3 - 2 * tx), sy = ty * ty * (3 - 2 * ty);
            const int ix = int(fx), iy = int(fy);
            const double top = std::lerp(at(ix, iy), at(ix + 1, iy), sx);
            sum += a * (y == 0 && octaves == 1 ? top : std::lerp(top, std::lerp(at(ix, iy + 1), at(ix + 1, iy + 1), sx), sy));
            all += a;
        }
        return sum / all;
    }
};

double smooth(double t) { return t <= 0 ? 0 : t >= 1 ? 1 : t * t * (3 - 2 * t); }

// The frame on the film: x along the film (its left is the roll's start), y across it, in mm.
struct Frame {
    double w, h, size;
    bool holes;
};
struct Light {   // linear, 18 % greys
    double front = 0, back = 0;
};
using Leak = std::function<Light(double x, double y)>;

// The roll's start (or end): everything up to a line across the film saw daylight while the film was loaded. The line is the shadow of the
// cassette's felt lips: nearly straight, rough at the scale of its fibres, with a fringe of a millimetre where the light crept under. Far more light
// than this fell there; at 7 stops it prints as white too, and stays so at a small Amount: the film is burnt.
Leak roll_end(Rng& r, const Frame& f) {
    const bool start = r.chance(0.8);
    const double at = r.in(0.10, 0.50) * f.w * std::min(1.8, f.size), tilt = r.in(-0.04, 0.04), bow = r.in(-0.6, 0.6);
    const double rough = r.in(0.10, 0.35), top = std::exp2(r.in(6.5, 8.5)), fringe = r.in(0.13, 0.29), veil = std::exp2(r.in(-2.5, 0.5)), reach = r.in(2, 7) * f.size;
    const Noise n{uint32_t(r.next())}, m{uint32_t(r.next())};
    return [=](double x, double y) {
        if (!start) x = f.w - x;
        const double v = 2 * y / f.h - 1;
        const double d = x - (at + tilt * (y - f.h / 2) + bow * v * v + rough * (n(y / 0.45, 7, 3) + 0.8 * m(y / 2.5)));
        if (d <= 0) return Light{top, top};
        return Light{top * std::exp(-d / (0.55 * fringe)), top * std::exp(-d / fringe) + veil * std::exp(-d / reach)};
    };
}

// A stripe across the film: a slit along the hinge or the latch, seen by the film on the take-up side. Its two sides differ, as one is the
// shadow of something close to the film: half of the real ones have a side at least 1.8 times sharper than the other. Where the seal ends,
// at the film's edges, more light comes in.
Leak bands(Rng& r, const Frame& f) {
    struct Band {
        double x, half, left, right, tilt, bow, wedge, ev, ends, slope;
        bool front;
        Noise n;
    };
    std::vector<Band> all;
    const int count = r.chance(0.55) ? 1 : r.chance(0.6) ? 2 : 3 + int(r.u() * 3);
    const double strong = r.in(1, 7.5), tilt = r.chance(0.25) ? r.in(-0.14, 0.14) : r.in(-0.02, 0.02), bow = r.chance(0.3) ? r.in(-0.8, 0.8) : 0;
    const bool in_front = r.chance(0.12);
    for (int i = 0; i < count; ++i) {
        Band b;
        b.x = r.in(-0.05, 1.05) * f.w;
        b.half = std::exp2(r.in(-0.5, 2.9) - (count > 2 ? 1.2 : 0)) * f.size;
        const double soft = std::exp2(r.in(-1.2, 1.4)) * f.size, sharp = soft * (r.chance(0.5) ? r.in(0.7, 1) : r.in(0.08, 0.5));
        const bool left = r.chance(0.5);
        b.left = left ? sharp : soft, b.right = left ? soft : sharp;
        b.tilt = tilt, b.bow = bow, b.wedge = r.in(-0.35, 0.35);
        b.ev = strong - (i ? r.in(0, 3) : 0);
        b.ends = r.chance(0.4) ? r.in(0.5, 2.5) : 0, b.slope = r.in(-1.5, 1.5);
        b.front = in_front;
        b.n = {uint32_t(r.next())};
        all.push_back(b);
    }
    return [=](double x, double y) {
        Light l;
        for (const Band& b : all) {
            const double v = 2 * y / f.h - 1, near = std::exp(-std::min(y, f.h - y) / 3.0);
            const double d = x - b.x - b.tilt * (y - f.h / 2) - b.bow * v * v, half = b.half * (1 + b.wedge * v + 0.4 * near * (b.ends > 0) + 0.08 * b.n(y / 6));
            const double out = std::max(0.0, d < 0 ? (-d - half) / b.left : (d - half) / b.right);
            // even inside, a Gaussian's side outside (the best fit of most real ones), and a little that creeps on
            const double e = std::exp2(b.ev + b.slope * v + b.ends * near + 0.35 * b.n(y / 7, 3, 2) + 0.25 * b.n(d / (0.7 * half + 1), 11, 2)) * (0.985 * std::exp(-0.5 * out * out) + 0.015 * std::exp(-out / 2.5));
            (b.front ? l.front : l.back) += e;
        }
        return l;
    };
}

// The back let light in over an area: a red wash from one side, broken by the round, out of focus shadows of what lay between the light
// and the film (the spool, a hand, the plate's edge).
Leak wash(Rng& r, const Frame& f) {
    const double ev = r.in(1.5, 6), angle = std::numbers::pi * 2 * r.u(), cx = std::cos(angle), sy = std::sin(angle);
    const double fall = r.in(0.10, 0.32) / f.size, blotch = r.in(0.4, 1.3), cell = r.in(9, 20);
    const Noise n{uint32_t(r.next())}, m{uint32_t(r.next())};
    const int shadows = r.chance(0.35) ? 0 : r.chance(0.6) ? 1 : 2;
    struct Shadow {
        double x, y, a, b, turn, soft, depth;
    };
    std::vector<Shadow> s;
    for (int i = 0; i < shadows; ++i)
        s.push_back({r.in(0.15, 0.85) * f.w, r.in(-0.1, 0.9) * f.h, r.in(0.12, 0.35) * f.w, r.in(0.4, 1.1) * f.h, r.in(-0.5, 0.5), r.in(0.05, 0.25), r.in(3, 9)});
    // from the side the light comes in
    const double far = std::abs(cx) * f.w / 2 + std::abs(sy) * f.h / 2;
    return [=](double x, double y) {
        const double px = x - f.w / 2, py = y - f.h / 2, d = far - (px * cx + py * sy);
        double e = ev - fall * d + blotch * n(x / cell, y / cell, 2);
        for (const Shadow& o : s) {
            const double dx = x - o.x, dy = y - o.y, u = (dx * std::cos(o.turn) + dy * std::sin(o.turn)) / o.a, v = (dy * std::cos(o.turn) - dx * std::sin(o.turn)) / o.b;
            const double edge = std::pow(std::pow(std::abs(u), 2.6) + std::pow(std::abs(v), 2.6), 1 / 2.6) + 0.07 * m(x / 9, y / 9) - 1;   // < 0 in the shadow
            e -= o.depth * smooth(0.5 - edge / o.soft);
        }
        return Light{0, std::exp2(e)};
    };
}

// The film wound on the spool: light through the holes of the turn above prints them, beside the frame's own and into the picture, a
// second turn's again, weaker and more out of focus; around them the glow from the edge.
Leak holes(Rng& r, const Frame& f) {
    const bool bottom = r.chance(0.5);
    const double ev = r.in(4, 9), centre = r.in(0, 1) * f.w, wide = r.in(8, 30) * f.size, glow = r.in(1.0, 3.0) * f.size, dim = r.in(2.5, 4.5);
    struct Row {
        double y, x, soft, ev, skew;
    };
    std::vector<Row> rows;
    const int count = 1 + int(r.chance(0.65)) + int(r.chance(0.35));
    double y = r.in(-0.6, 1.2);
    for (int i = 0; i < count; ++i, y += r.in(1.2, 3.4)) rows.push_back({y, r.in(0, 4.75), r.in(0.12, 0.35) * (1 + 0.8 * i), ev - i * r.in(1.5, 3), r.in(-0.01, 0.01)});
    const Noise n{uint32_t(r.next())};
    return [=](double x, double yy) {
        const double in = bottom ? f.h - yy : yy, away = (x - centre) / wide, env = -1.5 * away * away + 0.7 * n(x / 6, 1, 2);
        Light l;
        const double g = std::exp2(ev - dim + env) * std::exp(-in / glow);
        l.back = g, l.front = 0.02 * g;
        for (const Row& o : rows) {
            // a hole: 2.0 mm along the film, 2.8 mm across, corners of 0.5 mm; every 4.75 mm
            const double u = std::remainder(x - o.x, 4.75), v = in - o.y - o.skew * (x - f.w / 2), qx = std::abs(u) - 0.5, qy = std::abs(v) - 0.9;
            const double d = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - 0.5;
            const double e = std::exp2(o.ev + env) * (d < 0 ? 1 - 0.5 * std::exp(d / o.soft) : 0.5 * std::exp(-d / o.soft));
            l.back += e, l.front += 0.08 * e;
        }
        return l;
    };
}

// Along one of the film's long edges. 35 mm: a worn seal in the door's groove, an uneven glow. Roll film: a roll wound loosely; light
// creeps in between the turns from the ends of the spool as tongues, like flames, mostly onto the emulsion, and the backing paper's
// printed dots and numbers stay dark in it.
Leak edge(Rng& r, const Frame& f) {
    const int sides = r.chance(0.6) ? 1 : 2;
    struct Side {
        bool bottom;
        double ev, depth, cell, uneven, lean, lines, centre, wide;
        Noise n, m;
    };
    std::vector<Side> all;
    const bool first = r.chance(0.5), roll = !f.holes;
    for (int i = 0; i < sides; ++i)
        all.push_back({first != (i == 1), r.in(3, 8) - 1.5 * i, r.in(0.8, 2.6) * f.size * (roll ? 1.5 : 1), roll ? r.in(2.5, 6) : r.in(4, 12), roll ? r.in(0.9, 1.6) : r.in(0.3, 0.9),
                       r.in(-0.7, 0.7), r.chance(0.3) ? r.in(0.3, 0.9) : 0, r.u() * f.w, r.in(0.35, 1.5) * f.w, {uint32_t(r.next())}, {uint32_t(r.next())}});
    const double emulsion = roll ? r.in(0.5, 1) : r.in(0, 0.08), base = roll ? r.in(0.3, 1) : 1;
    const bool dots = roll && r.chance(0.45);
    const double dot_x = r.u() * f.w, dot_in = r.in(4, 10), dot_soft = r.in(0.3, 0.9), dot_dark = r.in(1, 3);
    return [=](double x, double y) {
        Light l;
        for (const Side& s : all) {
            const double in = s.bottom ? f.h - y : y, away = (x - s.centre) / s.wide;
            const double along = x + s.lean * in + 1.2 * s.m(x / 9, in / 9);   // the tongues lean and wave
            const double tongue = s.n(along / s.cell, in / 30, 2), depth = s.depth * std::exp2(1.5 * s.uneven * tongue);
            double ev = s.ev - 2 * away * away + s.uneven * s.n(along / (0.6 * s.cell), 9 + in / 25, 2) + s.lines * s.m(x / 14, y / 0.7, 2) * smooth(in / 3);
            if (dots && s.bottom == first)
                for (int k = 0; k < 8; ++k) {   // two rows of four, each larger than the last
                    const double size = 1.0 + 0.25 * (k % 4), dx = x - dot_x - 6.5 * (k % 4), dy = in - dot_in - 6 * (k / 4);
                    ev -= dot_dark * smooth(0.5 - (std::hypot(dx, dy) - size) / (2 * dot_soft));
                }
            const double e = std::exp2(ev) * (0.95 * std::exp(-in / depth) + 0.05 * std::exp(-in / (4 * depth)));
            l.back += base * e;
            l.front += emulsion * e;
        }
        return l;
    };
}

// The window for the film's name in the door, or a toy camera's red window: its disc, or slot, each time the film stood still, joined by
// the weak band of the winding.
Leak window(Rng& r, const Frame& f) {
    const bool disc = !f.holes || r.chance(0.35);
    const double radius = disc ? r.in(3.5, 6) * std::sqrt(f.size) : r.in(1.2, 2.6) * f.size, half = disc ? 0 : r.in(3, 9), y0 = r.in(0.1, 0.9) * f.h, soft = r.in(0.15, 1.2) * f.size;
    const double ev = r.in(1.5, 7), band = r.in(2, 5);
    std::array<std::pair<double, double>, 5> stops;   // where, and how much weaker
    const int count = 1 + int(r.u() * (disc ? 5 : 2));
    double x0 = r.u() * f.w;
    for (int i = 0; i < count; ++i, x0 += r.in(0.5, 2.4) * radius) stops[size_t(i)] = {x0, i ? r.in(0, 2.5) : 0};
    const Noise n{uint32_t(r.next())};
    return [=](double x, double y) {
        const double dy = y - y0, wob = 0.3 * n(x / 8, y / 8);
        const auto cover = [&](double d) { return d < 0 ? 1 - 0.5 * std::exp(d / soft) : 0.5 * std::exp(-d / soft); };
        double e = std::exp2(ev - band + 0.6 * n(x / 20, 4)) * cover(std::abs(dy) - 0.92 * radius);
        for (int i = 0; i < count; ++i) {
            const double dx = std::max(std::abs(x - stops[size_t(i)].first) - half, 0.0);
            e += std::exp2(ev - stops[size_t(i)].second + wob) * cover(std::hypot(dx, dy) - radius);
        }
        return Light{0, e};
    };
}

// Threads across the film: the cassette's felt or a seal with gaps, sun through a few points while the film stood still. Each has a sharp
// side and a soft one, all the same way, and dies out before the other edge.
Leak streaks(Rng& r, const Frame& f) {
    struct Streak {
        double x, sharp, soft, ev, from, to, bow;
        Noise n;
    };
    std::vector<Streak> all;
    const int count = 2 + int(r.u() * 5);
    const bool side = r.chance(0.5);
    const double strong = r.in(1.5, 6.5), bow = r.in(-1.5, 1.5), middle = r.u() * f.w, spread = r.in(0.25, 0.8) * f.w;
    for (int i = 0; i < count; ++i) {
        const bool whole = r.chance(0.45), top = r.chance(0.7);
        all.push_back({middle + (r.u() - 0.5) * 2 * spread, r.in(0.06, 0.2), r.in(0.3, 1.6) * f.size, strong - r.in(0, 3), whole || top ? -1 : r.in(0.2, 0.7), whole || !top ? 2 : r.in(0.3, 0.8), bow,
                       {uint32_t(r.next())}});
    }
    return [=](double x, double y) {
        Light l;
        const double v = y / f.h;
        for (const Streak& s : all) {
            double d = x - s.x - s.bow * (2 * v - 1) * (2 * v - 1) - 0.12 * s.n(y / 4);
            if (side) d = -d;
            const double along = smooth((v - s.from) / 0.25) * smooth((s.to - v) / 0.35);
            if (along <= 0) continue;
            l.back += std::exp2(s.ev + 0.8 * s.n(y / 5, 4, 2)) * along * along * (d < 0 ? std::exp(d / s.sharp) : std::exp(-d / s.soft));
        }
        return l;
    };
}

// From the front, inside the camera, so white: a beam past the mirror box, one side cut sharp; a hole in the shutter's curtain, which
// draws the bright points of the scene as thin curved trails under a veil that ends where the curtain stood; a crescent past the lens's ring
// in the corners.
Leak front(Rng& r, const Frame& f) {
    const double ev = r.in(0.5, 5.5), kind = r.u();
    const Noise n{uint32_t(r.next())};
    if (kind < 0.45) {   // the beam
        const bool top = r.chance(0.6), left = r.chance(0.5);
        const double px = r.in(-0.1, 1.1) * f.w, away = r.in(1, 5), py = top ? -away : f.h + away, dir = (r.in(0.15, 0.85) * f.w - px) / (f.h / 2 + away), open = r.in(0.06, 0.3) * f.size, soft = r.in(0.03, 0.15), reach = r.in(0.5, 1.6) * f.h;
        return [=](double x, double y) {
            const double dy = std::abs(y - py), a = (x - px) / dy - dir, sharp = left ? a + open : open - a, blur = left ? open - a : a + open;
            const double e = std::exp2(ev + 0.5 * n(a * 9, 2, 2)) * std::exp(-dy / reach) * smooth(sharp / 0.025 + 0.5) * smooth(blur / (2 * soft) + 0.5);
            return Light{e, 0.3 * e};
        };
    }
    if (kind < 0.7) {   // the shutter's hole
        const double at = r.in(0.1, 0.8) * f.w, tilt = r.in(-0.08, 0.08), veil = r.in(-2.5, 0.8), slope = r.in(-0.05, 0.05);
        const bool right = r.chance(0.5);
        const int trails = int(r.u() * 3);
        std::array<std::array<double, 4>, 2> t;   // the height, the lean, the bend, the width
        for (auto& q : t) q = {r.in(0.1, 0.9) * f.h, r.in(-0.4, 0.4), r.in(-0.01, 0.01), r.in(0.12, 0.4)};
        return [=](double x, double y) {
            double d = x - at - tilt * (y - f.h / 2);
            if (!right) d = -d;
            const double open = smooth(d / 0.6 + 0.5);
            double e = std::exp2(veil + slope * d + 0.3 * n(x / 15, y / 15));
            for (int i = 0; i < trails; ++i) {
                const auto& q = t[size_t(i)];
                const double off = (y - q[0] - q[1] * d - q[2] * d * d) / q[3];
                e += std::exp2(ev) * (std::exp(-0.5 * off * off) + 0.06 * std::exp(-std::abs(off) / 5));
            }
            return Light{open * e, 0.3 * open * e};
        };
    }
    const double radius = std::hypot(f.w, f.h) / 2 * r.in(0.80, 0.97), cx = f.w / 2 + r.in(-0.06, 0.06) * f.w, cy = f.h / 2 + r.in(-0.08, 0.08) * f.h, width = r.in(0.5, 2.5) * f.size, in = r.in(0.1, 0.5), side = r.in(0, 2 * std::numbers::pi);
    return [=](double x, double y) {
        const double d = std::hypot(x - cx, y - cy) - radius, angle = std::atan2(y - cy, x - cx);
        const double e = std::exp2(ev + 1.2 * std::cos(angle - side) + 0.6 * n(angle * 3, 5, 2)) * (d < 0 ? std::exp(d / in) : std::exp(-0.5 * d * d / (width * width)) + 0.08);
        return Light{e, 0.3 * e};
    };
}

struct Kind {
    std::string_view id;
    Leak (*make)(Rng&, const Frame&);
    double film35, roll120;   // how often
};
constexpr Kind kKinds[] = {{"roll_end", roll_end, 10, 5}, {"bands", bands, 30, 14},   {"wash", wash, 25, 18},   {"holes", holes, 5, 0},
                           {"edge", edge, 8, 40},          {"streaks", streaks, 8, 3}, {"window", window, 6, 10}, {"front", front, 8, 10}};

const Kind& pick(Rng& r, const LeakSettings& leak, bool roll120) {
    const double u = r.u();   // drawn always, so a kind chosen by hand is the one "auto" shows for its seed
    for (const Kind& k : kKinds)
        if (k.id == leak.kind) return k.id == "holes" && roll120 ? kKinds[4] : k;   // roll film has no holes
    double all = 0;
    for (const Kind& k : kKinds) all += roll120 ? k.roll120 : k.film35;
    double t = u * all;
    for (const Kind& k : kKinds)
        if (t -= roll120 ? k.roll120 : k.film35; t < 0) return k;
    return kKinds[0];
}

constexpr double kRollFilm = 50;   // mm: longer frames are roll film's

}  // namespace

std::string leak_kind_of(const LeakSettings& leak, double film_mm) {
    Rng r{leak.seed};
    return std::string(pick(r, leak, film_mm >= kRollFilm).id);
}

LeakField leak_field(const LeakSettings& leak, double aspect, double film_mm, int turn) {
    Rng r{leak.seed};
    const bool roll120 = film_mm >= kRollFilm;
    const Kind& kind = pick(r, leak, roll120);
    const double lies = turn % 2 ? 1 / aspect : aspect;   // the film's frame, along / across
    const double scale = film_mm < kRollFilm ? 36.0 : film_mm;
    const Frame f{lies >= 1 ? scale : scale * lies, lies >= 1 ? scale / lies : scale, leak.size, !roll120};
    std::vector<Leak> parts{kind.make(r, f)};
    double weak = 1;
    if (r.chance(0.3)) {   // a camera that leaks in one place often does in another
        Leak second = r.chance(0.6) ? wash(r, f) : edge(r, f);
        weak = std::exp2(-r.in(1.5, 4));
        parts.push_back(std::move(second));
    }
    LeakField out;
    constexpr int kLong = 600;   // points along the long side: 0.06 mm of 36
    out.w = aspect >= 1 ? kLong : std::max(1, int(std::lround(kLong * aspect)));
    out.h = aspect >= 1 ? std::max(1, int(std::lround(kLong / aspect))) : kLong;
    out.ev.resize(size_t(out.w) * size_t(out.h) * 2);
    parallel_chunks(out.h, 0, [&](int from, int to) {
        size_t i = size_t(from) * size_t(out.w) * 2;
        for (int py = from; py < to; ++py)
            for (int px = 0; px < out.w; ++px) {
                const double u = (px + 0.5) / out.w, v = (py + 0.5) / out.h;
                const std::array<double, 2> at = turn == 1 ? std::array{v, 1 - u} : turn == 2 ? std::array{1 - u, 1 - v} : turn == 3 ? std::array{1 - v, u} : std::array{u, v};
                Light sum = parts[0](at[0] * f.w, at[1] * f.h);
                if (parts.size() > 1) {
                    const Light l = parts[1](at[0] * f.w, at[1] * f.h);
                    sum.front += weak * l.front, sum.back += weak * l.back;
                }
                for (const double e : {sum.front, sum.back}) out.ev[i++] = e > 0 ? std::clamp(float(std::log2(e)), kLeakDark, 14.f) : kLeakDark;
            }
    });
    return out;
}

Vec3 leak_back_rgb(const Profile& film, const LeakSettings& leak) {
    // The base, the yellow filter and the layers in between keep most of it from the green and the blue layer. No data sheet has these
    // numbers: on real scans red over green is 1.8 stops (a half of them 0.8 to 3.5) and green over blue 1.3 (0 to 2.3), different from
    // leak to leak with its light and its slant. Without an antihalation layer more light arrives.
    const double k = film.info.antihalation == "no" ? 2.5 : film.info.antihalation == "weak" ? 1.3 : 1;
    if (is_bw(film)) return {k * 0.5, k * 0.5, k * 0.5};
    Rng r{leak.seed ^ 0x6c65616bull};
    const double g = std::exp2(-r.in(1.4, 3.8)), b = g * std::exp2(-r.in(1.3, 2.8));
    return {k, g * k, b * k};
}

}  // namespace otaru
