#include "engine/transform.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>

#include "engine/geometry.hpp"
#include "engine/lens.hpp"
#include "engine/settings_json.hpp"

namespace otaru {
namespace {
using Json = nlohmann::json;
constexpr const char* kKeys[] = {"upright", "guides", "solved", "vertical", "horizontal", "rotate", "aspect", "scale", "x_offset", "y_offset", "constrain"};

// P21-R8: a guide shorter than this share of the frame's long side is not used
constexpr double kGuideMinShare = 0.02;

// the same line: both ends of b on a's line (shares; a collinearity test that the frame's anisotropic scaling keeps)
bool same_line(const GuideLine& a, const GuideLine& b) {
    const double dx = a.b[0] - a.a[0], dy = a.b[1] - a.a[1], len = std::hypot(dx, dy);
    const auto off = [&](Vec2 p) { return std::abs(dx * (p[1] - a.a[1]) - dy * (p[0] - a.a[0])); };
    return off(b.a) <= 1e-9 * len && off(b.b) <= 1e-9 * len;
}
}  // namespace

Transform Transform::effective() const {
    Transform e = *this;
    e.constrain = false;
    if (upright != Upright::Guided) e.guides.clear();
    if (!found_mode(upright)) e.solved = {};
    return e;
}

bool found_mode(Upright u) { return u == Upright::Auto || u == Upright::Level || u == Upright::Vertical || u == Upright::Full; }

bool solve_in_range(const UprightSolve& u) {
    return std::isfinite(u.theta) && std::isfinite(u.k) && std::isfinite(u.ph) && std::isfinite(u.pv) && std::abs(u.theta) <= 45 &&
           1 - u.k * u.k > 0.1 && std::abs(u.ph) <= 10 && std::abs(u.pv) <= 10;
}

bool Transform::acts() const {
    Transform sliders = effective();
    sliders.upright = Upright::Off;
    sliders.guides.clear();
    sliders.solved = {};
    if (!(sliders == Transform{})) return true;
    if (found_mode(upright)) return solved != UprightSolve{};   // P21b-R2
    if (upright != Upright::Guided) return false;
    // at least two guides that a frame could use: long enough on the square frame (where a share is longest) and not the same line
    std::vector<const GuideLine*> kept;
    for (const GuideLine& g : guides)
        if (std::hypot(g.b[0] - g.a[0], g.b[1] - g.a[1]) >= kGuideMinShare &&
            std::none_of(kept.begin(), kept.end(), [&](const GuideLine* k) { return same_line(*k, g); }))
            kept.push_back(&g);
    return kept.size() >= 2;
}

void check_transform(const Transform& t) {
    const auto check = [](const char* key, double v, double lo, double hi) {
        const std::string at = std::string("transform.") + key + ": ";
        if (!std::isfinite(v)) throw std::invalid_argument(at + "not a finite number");
        if (v < lo || v > hi) throw std::invalid_argument(at + "out of range");
    };
    check("vertical", t.vertical, -100, 100);
    check("horizontal", t.horizontal, -100, 100);
    check("rotate", t.rotate, -10, 10);
    check("aspect", t.aspect, -100, 100);
    check("scale", t.scale, 50, 150);
    check("x_offset", t.x_offset, -100, 100);
    check("y_offset", t.y_offset, -100, 100);
    if (t.guides.size() > size_t(kMaxGuides)) throw std::invalid_argument("transform.guides: more than " + std::to_string(kMaxGuides));
    for (const GuideLine& g : t.guides)
        for (const Vec2& p : {g.a, g.b})
            for (const double c : p) check("guides", c, 0, 1);
    if (!solve_in_range(t.solved)) throw std::invalid_argument("transform.solved: not finite or out of range");
}

namespace {
// the six upright names, the chip order
constexpr const char* kUprightNames[] = {"off", "auto", "guided", "level", "vertical", "full"};
}  // namespace

Json transform_json(const Transform& t) {
    Json guides = Json::array();
    for (const GuideLine& g : t.guides) guides.push_back(Json::array({g.a[0], g.a[1], g.b[0], g.b[1]}));
    return Json{{"upright", kUprightNames[int(t.upright)]},
                {"guides", guides},
                {"solved", Json::array({t.solved.theta, t.solved.k, t.solved.ph, t.solved.pv})},
                {"vertical", t.vertical},
                {"horizontal", t.horizontal},
                {"rotate", t.rotate},
                {"aspect", t.aspect},
                {"scale", t.scale},
                {"x_offset", t.x_offset},
                {"y_offset", t.y_offset},
                {"constrain", t.constrain}};
}

Transform transform_from(const Json& j, const std::string& where) {
    const std::string at = where + ": transform";
    if (!j.is_object()) throw std::runtime_error(at + ": not an object");
    for (const char* k : kKeys)
        if (std::string(k) != "solved" && !j.contains(k)) throw std::runtime_error(at + ": no \"" + k + "\"");
    for (const auto& [k, v] : j.items()) {
        bool known = false;
        for (const char* x : kKeys) known = known || k == x;
        if (!known) throw std::runtime_error(at + ": unknown key \"" + k + "\"");
    }
    Transform t;
    const Json& up = j.at("upright");
    bool upright_known = false;
    if (up.is_string())
        for (int i = 0; i < 6; ++i)
            if (up.get<std::string>() == kUprightNames[i]) {
                t.upright = Upright(i);
                upright_known = true;
            }
    if (!upright_known) throw std::runtime_error(at + ".upright: not \"off\", \"auto\", \"guided\", \"level\", \"vertical\" or \"full\"");
    const Json& guides = j.at("guides");
    if (!guides.is_array()) throw std::runtime_error(at + ".guides: not a list");
    if (guides.size() > size_t(kMaxGuides)) throw std::runtime_error(at + ".guides: more than " + std::to_string(kMaxGuides));
    for (const Json& g : guides) {
        if (!g.is_array() || g.size() != 4) throw std::runtime_error(at + ".guides: not a list of [x0, y0, x1, y1]");
        for (const Json& c : g)
            if (!c.is_number()) throw std::runtime_error(at + ".guides: not a number");
        t.guides.push_back({{g[0].get<double>(), g[1].get<double>()}, {g[2].get<double>(), g[3].get<double>()}});
    }
    for (const char* k : {"vertical", "horizontal", "rotate", "aspect", "scale", "x_offset", "y_offset"})
        if (!j.at(k).is_number()) throw std::runtime_error(at + "." + k + ": not a number");
    if (!j.at("constrain").is_boolean()) throw std::runtime_error(at + ".constrain: not true or false");
    t.vertical = j.at("vertical").get<double>();
    t.horizontal = j.at("horizontal").get<double>();
    t.rotate = j.at("rotate").get<double>();
    t.aspect = j.at("aspect").get<double>();
    t.scale = j.at("scale").get<double>();
    t.x_offset = j.at("x_offset").get<double>();
    t.y_offset = j.at("y_offset").get<double>();
    t.constrain = j.at("constrain").get<bool>();
    if (j.contains("solved")) {   // the one key that may be missing (settings of plan 21 and version-16 records read as {})
        const Json& sv = j.at("solved");
        if (!sv.is_array() || sv.size() != 4) throw std::runtime_error(at + ".solved: not a list of [theta, k, ph, pv]");
        for (const Json& c : sv)
            if (!c.is_number()) throw std::runtime_error(at + ".solved: not a number");
        t.solved = {sv[0].get<double>(), sv[1].get<double>(), sv[2].get<double>(), sv[3].get<double>()};
    }
    try {
        check_transform(t);
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return t;
}

// ---- plan 21 task 2: the homography (P21-R4), its map, the conjugates (P21-R6), Constrain Crop (P21-R7), the Guided solve (P21-R8) ----

namespace {

constexpr double kRad = std::numbers::pi / 180;
const double kNaN = std::numeric_limits<double>::quiet_NaN();

Mat3 mat(double a, double b, double c, double d, double e, double f, double g, double h, double i) {
    Mat3 r;
    r.m = {{{a, b, c}, {d, e, f}, {g, h, i}}};
    return r;
}
const Mat3 kIdentity = mat(1, 0, 0, 0, 1, 0, 0, 0, 1);
double neg(double x) { return 0.0 - x; }   // -x, but 0 stays +0 (a conjugate of a default stays the default, also in its JSON)

// The factors. Every one is affine in its first two rows with the last row (p, q, 1), and a 90 degree turn or a mirror of the frame
// permutes or negates only indices 0 and 1, so each conjugate factor is the factor's entries moved, and operator*'s (t0 + t1) + t2 only swaps
// t0 and t1: a conjugate product is the product's entries moved, bit for bit (TransformMap's promise).
Mat3 translate(double x, double y) { return mat(1, 0, x, 0, 1, y, 0, 0, 1); }
Mat3 scaled(double x, double y) { return mat(x, 0, 0, 0, y, 0, 0, 0, 1); }
Mat3 perspective(double px, double py) { return mat(1, 0, 0, 0, 1, 0, px, py, 1); }
Mat3 rotation(double degrees) {   // + clockwise (y down); cos and sin of |angle| so that -angle gives exactly the transposed entries
    const double r = std::abs(degrees) * kRad, c = std::cos(r), s = std::copysign(std::sin(r), degrees);
    return mat(c, -s, 0, s, c, 0, 0, 0, 1);
}
Mat3 shear(double k) { return mat(1, k, 0, k, 1, 0, 0, 0, 1); }   // K(k): symmetric, closed under the turn (k -> -k) and the mirror

// Guided's solution: U = diag(sigma, sigma, 1) . Rot(theta) . K(k) . P(ph, pv) (normalised; the frame's centre stays, see guided_fit)
struct UprightFit {
    double theta = 0, k = 0, ph = 0, pv = 0, sigma = 1;
    Mat3 forward() const { return scaled(sigma, sigma) * rotation(theta) * shear(k) * perspective(ph, pv); }
    Mat3 inverse() const {
        const double d = 1 - k * k;
        return perspective(-ph, -pv) * mat(1 / d, -k / d, 0, -k / d, 1 / d, 0, 0, 0, 1) * rotation(-theta) * scaled(1 / sigma, 1 / sigma);
    }
};

struct Guide {   // normalised ends, and the axis it straightens to
    Vec2 a, b;
    bool vertical;
};

double frame_n(int tw, int th) { return std::max(tw, th) / 2.0; }

// P21-R8: the guides a tw x th frame uses: at least 2 % of the long side, the same line once; vertical when within 45 degrees of it (px)
std::vector<Guide> usable_guides(const std::vector<GuideLine>& guides, int tw, int th) {
    const double n = frame_n(tw, th), lng = std::max(tw, th);
    std::vector<Guide> out;
    std::vector<const GuideLine*> kept;
    for (const GuideLine& g : guides) {
        const double dx = (g.b[0] - g.a[0]) * tw, dy = (g.b[1] - g.a[1]) * th;
        if (!(std::hypot(dx, dy) >= kGuideMinShare * lng)) continue;
        if (std::any_of(kept.begin(), kept.end(), [&](const GuideLine* k) { return same_line(*k, g); })) continue;
        kept.push_back(&g);
        const auto norm = [&](Vec2 p) { return Vec2{(p[0] * tw - tw / 2.0) / n, (p[1] * th - th / 2.0) / n}; };
        out.push_back({norm(g.a), norm(g.b), std::abs(dy) >= std::abs(dx)});
    }
    return out;
}

// the angle (radians) a guide is off its axis after U; false: an end behind
bool guide_off(const Mat3& u, const Guide& g, double& off) {
    const auto map = [&](Vec2 p, Vec2& q) {
        const double w = u.m[2][0] * p[0] + u.m[2][1] * p[1] + u.m[2][2];
        if (!(w > kTfMinW)) return false;
        q = {(u.m[0][0] * p[0] + u.m[0][1] * p[1] + u.m[0][2]) / w, (u.m[1][0] * p[0] + u.m[1][1] * p[1] + u.m[1][2]) / w};
        return true;
    };
    Vec2 a, b;
    if (!map(g.a, a) || !map(g.b, b)) return false;
    double dx = b[0] - a[0], dy = b[1] - a[1];
    if (g.vertical) {
        if (dy < 0) dx = -dx, dy = -dy;
        off = std::atan2(dx, dy);
    } else {
        if (dx < 0) dx = -dx, dy = -dy;
        off = std::atan2(dy, dx);
    }
    return std::isfinite(off);
}

// P21-R8, P21b-R5: Gauss-Newton on the free ones of (theta, k, ph, pv) from x: each line's angle off its axis times its weight, and 1e-3 x
// each free unknown (the 1e-6 weight of the squares), so the smallest correction wins when the lines leave unknowns free. An unknown that is
// not free gets no Jacobian column and keeps its value. A numeric Jacobian (central, 1e-7), the step halved until the cost falls, at most 100
// steps: the same input gives the same bits. With all four free and every weight 1 the operations are Guided's of plan 21 (x * 1 is x).
using Unknowns = std::array<double, 4>;
struct Solved {
    Unknowns x;
    std::vector<double> r;   // the weighted angles (radians), then the free unknowns' 1e-3 x
};
std::optional<Solved> fit(const std::vector<Guide>& gs, const std::array<bool, 4>& free, const std::vector<double>& weight, Unknowns x) {
    constexpr int kU = 4;
    int fi[kU], nf = 0;
    for (int j = 0; j < kU; ++j)
        if (free[size_t(j)]) fi[nf++] = j;
    const size_t m = gs.size() + size_t(nf);
    using X = Unknowns;
    const auto residuals = [&](const X& x, std::vector<double>& r) {
        UprightFit f{x[0], x[1], x[2], x[3], 1};
        if (!(1 - f.k * f.k > 0.1)) return false;   // the shear stays far from singular
        const Mat3 u = f.forward();
        r.resize(m);
        for (size_t i = 0; i < gs.size(); ++i) {
            if (!guide_off(u, gs[i], r[i])) return false;
            r[i] *= weight[i];
        }
        for (int j = 0; j < nf; ++j) r[gs.size() + size_t(j)] = 1e-3 * x[size_t(fi[j])];
        return true;
    };
    const auto cost = [](const std::vector<double>& r) {
        double c = 0;
        for (double v : r) c += v * v;
        return c;
    };
    std::vector<double> r, rp, rm;
    if (!residuals(x, r)) return std::nullopt;
    for (int it = 0; it < 100; ++it) {
        std::vector<std::array<double, kU>> jac(m);
        for (int j = 0; j < nf; ++j) {
            X xp = x, xm = x;
            xp[size_t(fi[j])] += 1e-7, xm[size_t(fi[j])] -= 1e-7;
            if (!residuals(xp, rp) || !residuals(xm, rm)) return std::nullopt;
            for (size_t i = 0; i < m; ++i) jac[i][size_t(j)] = (rp[i] - rm[i]) / 2e-7;
        }
        double a[kU][kU + 1] = {};   // J^T J | -J^T r (the right side in column nf), solved with partial pivoting
        for (int p = 0; p < nf; ++p) {
            for (int q = 0; q < nf; ++q)
                for (size_t i = 0; i < m; ++i) a[p][q] += jac[i][size_t(p)] * jac[i][size_t(q)];
            for (size_t i = 0; i < m; ++i) a[p][nf] -= jac[i][size_t(p)] * r[i];
        }
        for (int c = 0; c < nf; ++c) {
            int piv = c;
            for (int i = c + 1; i < nf; ++i)
                if (std::abs(a[i][c]) > std::abs(a[piv][c])) piv = i;
            if (!(std::abs(a[piv][c]) > 0)) return std::nullopt;
            for (int j = 0; j <= nf; ++j) std::swap(a[c][j], a[piv][j]);
            for (int i = c + 1; i < nf; ++i) {
                const double f = a[i][c] / a[c][c];
                for (int j = c; j <= nf; ++j) a[i][j] -= f * a[c][j];
            }
        }
        X step{};
        for (int c = nf - 1; c >= 0; --c) {
            double s = a[c][nf];
            for (int j = c + 1; j < nf; ++j) s -= a[c][j] * step[size_t(j)];
            step[size_t(c)] = s / a[c][c];
        }
        const double c0 = cost(r);
        bool taken = false;
        double t = 1;
        for (int half = 0; half < 40 && !taken; ++half, t /= 2) {
            X xn = x;
            for (int j = 0; j < nf; ++j) xn[size_t(fi[j])] += t * step[size_t(j)];
            if (residuals(xn, rp) && cost(rp) < c0) {
                x = xn;
                r = rp;
                taken = true;
            }
        }
        double big = 0;
        for (double s : step) big = std::max(big, std::abs(t * 2 * s));   // the step taken (t was halved once more after it)
        if (!taken || big < 1e-15) break;
    }
    return Solved{x, std::move(r)};
}

// w at the frame's corners above 0.1 (P's last row (ph, pv, 1); the later factors keep it), then sigma: the frame's centre stays (Rot . K . P
// has no translation) and its local area scale there, det(K) = 1 - k^2, is made 1
std::optional<UprightFit> finish(const Unknowns& x, int tw, int th) {
    UprightFit f{x[0], x[1], x[2], x[3], 1};
    const double n = frame_n(tw, th), hx = tw / 2.0 / n, hy = th / 2.0 / n;
    for (const double sx : {-hx, hx})
        for (const double sy : {-hy, hy})
            if (!(1 + f.ph * sx + f.pv * sy > 0.1)) return std::nullopt;
    f.sigma = 1 / std::sqrt(1 - f.k * f.k);
    if (!std::isfinite(f.sigma)) return std::nullopt;
    return f;
}

// P21-R8: Guided: all four unknowns, every guide weight 1, from 0; every guide within 0.05 degrees after the solve
std::optional<UprightFit> guided_fit(const std::vector<GuideLine>& guides, int tw, int th) {
    if (tw <= 0 || th <= 0) return std::nullopt;
    const std::vector<Guide> gs = usable_guides(guides, tw, th);
    if (gs.size() < 2) return std::nullopt;
    const std::optional<Solved> s = fit(gs, {true, true, true, true}, std::vector<double>(gs.size(), 1.0), {0, 0, 0, 0});
    if (!s) return std::nullopt;
    for (size_t i = 0; i < gs.size(); ++i)
        if (!(std::abs(s->r[i]) <= 0.05 * kRad)) return std::nullopt;
    return finish(s->x, tw, th);
}

UprightFit fit_of(const UprightSolve& s) { return {s.theta, s.k, s.ph, s.pv, 1 / std::sqrt(1 - s.k * s.k)}; }

// T in normalised coordinates and its inverse, from the inverses of its factors (P21-R4)
struct Normalised {
    Mat3 fwd, inv;
};
Normalised normalised(const Transform& t, int tw, int th) {
    const double px = -kTfPerspective * t.horizontal / 100, py = -kTfPerspective * t.vertical / 100;
    const double ea = std::exp2(kTfAspectStops * t.aspect / 100), eb = std::exp2(-kTfAspectStops * t.aspect / 100);
    const double s = t.scale / 100, tx = kTfOffset * t.x_offset / 100, ty = kTfOffset * t.y_offset / 100;
    Normalised r;
    r.fwd = translate(tx, ty) * scaled(s, s) * scaled(ea, eb) * rotation(t.rotate) * perspective(px, py);
    r.inv = perspective(neg(px), neg(py)) * rotation(neg(t.rotate)) * scaled(eb, ea) * scaled(1 / s, 1 / s) * translate(neg(tx), neg(ty));
    if (t.upright == Upright::Guided) {
        if (const std::optional<UprightFit> u = guided_fit(t.guides, tw, th)) {
            r.fwd = r.fwd * u->forward();
            r.inv = u->inverse() * r.inv;
        }
    } else if (found_mode(t.upright) && t.solved != UprightSolve{}) {   // P21b-R6: the written values only (no finding or solving here)
        const UprightFit u = fit_of(t.solved);
        r.fwd = r.fwd * u.forward();
        r.inv = u.inverse() * r.inv;
    }
    return r;
}

// diag(n, n, 1) . m . diag(1 / n, 1 / n, 1): normalised -> px about the frame's centre, written out (no rounding of n / n)
Mat3 to_centred_px(const Mat3& m, double n) {
    return mat(m.m[0][0], m.m[0][1], n * m.m[0][2], m.m[1][0], m.m[1][1], n * m.m[1][2], m.m[2][0] / n, m.m[2][1] / n, m.m[2][2]);
}

}  // namespace

Mat3 transform_matrix(const Transform& t, int tw, int th) {
    if (!t.acts()) return kIdentity;
    const Normalised nm = normalised(t, tw, th);
    if (nm.fwd == kIdentity) return kIdentity;
    const double cx = tw / 2.0, cy = th / 2.0;
    return translate(cx, cy) * to_centred_px(nm.fwd, frame_n(tw, th)) * translate(-cx, -cy);
}

TransformMap::TransformMap(const Transform& t, int tw, int th) : m_(kIdentity), cx_(tw / 2.0), cy_(th / 2.0), identity_(true) {
    if (!t.acts()) return;
    const Normalised nm = normalised(t, tw, th);
    if (nm.fwd == kIdentity) return;
    m_ = to_centred_px(nm.inv, frame_n(tw, th));
    identity_ = false;
}

Vec2 TransformMap::centred(Vec2 d) const {
    if (identity_) return d;
    const auto& m = m_.m;
    const double w = m[2][0] * d[0] + m[2][1] * d[1] + m[2][2];
    if (!(w > kTfMinW)) return {kNaN, kNaN};
    const double iw = 1 / w;
    return {(m[0][0] * d[0] + m[0][1] * d[1] + m[0][2]) * iw, (m[1][0] * d[0] + m[1][1] * d[1] + m[1][2]) * iw};
}

Vec2 TransformMap::source(Vec2 q) const {
    if (identity_) return q;
    const Vec2 s = centred({q[0] - cx_, q[1] - cy_});
    return {s[0] + cx_, s[1] + cy_};
}

Vec2 transform_point_exact(const Transform& t, int tw, int th, Vec2 q) {
    using L = long double;
    using M = std::array<std::array<L, 3>, 3>;
    const auto mul = [](const M& a, const M& b) {
        M r{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                for (int k = 0; k < 3; ++k) r[size_t(i)][size_t(j)] += a[size_t(i)][size_t(k)] * b[size_t(k)][size_t(j)];
        return r;
    };
    const auto make = [](L a, L b, L c, L d, L e, L f, L g, L h, L i) { return M{{{a, b, c}, {d, e, f}, {g, h, i}}}; };
    const L pi = 3.141592653589793238462643383279502884L, rad = L(t.rotate) * pi / 180;
    const L s = L(t.scale) / 100, ea = std::exp2(L(kTfAspectStops) * L(t.aspect) / 100);
    const L px = -L(kTfPerspective) * L(t.horizontal) / 100, py = -L(kTfPerspective) * L(t.vertical) / 100;
    M T = make(1, 0, L(kTfOffset) * L(t.x_offset) / 100, 0, 1, L(kTfOffset) * L(t.y_offset) / 100, 0, 0, 1);
    T = mul(T, make(s * ea, 0, 0, 0, s / ea, 0, 0, 0, 1));
    T = mul(T, make(std::cos(rad), -std::sin(rad), 0, std::sin(rad), std::cos(rad), 0, 0, 0, 1));
    T = mul(T, make(1, 0, 0, 0, 1, 0, px, py, 1));
    if (t.acts() && t.upright == Upright::Guided)
        if (const std::optional<Mat3> u = guided_upright(t.guides, tw, th)) {
            M um{};
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) um[size_t(i)][size_t(j)] = u->m[size_t(i)][size_t(j)];
            T = mul(T, um);
        }
    if (t.acts() && found_mode(t.upright) && t.solved != UprightSolve{}) {   // sigma . Rot(theta) . K(k) . P(ph, pv) in long double
        const UprightSolve& u = t.solved;
        const L ur = L(u.theta) * pi / 180, k = L(u.k), sg = 1 / std::sqrt(1 - k * k);
        T = mul(T, make(sg, 0, 0, 0, sg, 0, 0, 0, 1));
        T = mul(T, make(std::cos(ur), -std::sin(ur), 0, std::sin(ur), std::cos(ur), 0, 0, 0, 1));
        T = mul(T, make(1, k, 0, k, 1, 0, 0, 0, 1));
        T = mul(T, make(1, 0, 0, 0, 1, 0, L(u.ph), L(u.pv), 1));
    }
    if (!t.acts()) T = make(1, 0, 0, 0, 1, 0, 0, 0, 1);
    // to px: x^ = (x - W'/2) / n
    const L n = L(std::max(tw, th)) / 2, cx = L(tw) / 2, cy = L(th) / 2;
    T = mul(mul(make(n, 0, cx, 0, n, cy, 0, 0, 1), T), make(1 / n, 0, -cx / n, 0, 1 / n, -cy / n, 0, 0, 1));
    // q = (A s + b) / (c . s + d): (A - q c^T) s = q d - b
    const L q0 = q[0], q1 = q[1];
    const L a00 = T[0][0] - q0 * T[2][0], a01 = T[0][1] - q0 * T[2][1], b0 = q0 * T[2][2] - T[0][2];
    const L a10 = T[1][0] - q1 * T[2][0], a11 = T[1][1] - q1 * T[2][1], b1 = q1 * T[2][2] - T[1][2];
    const L det = a00 * a11 - a01 * a10;
    if (det == 0) return {kNaN, kNaN};
    const L s0 = (b0 * a11 - a01 * b1) / det, s1 = (a00 * b1 - b0 * a10) / det;
    const L wf = T[2][0] * s0 + T[2][1] * s1 + T[2][2];   // T^-1's w at q is 1 / wf
    if (!(wf > 0) || !(1 / wf > L(kTfMinW))) return {kNaN, kNaN};
    return {double(s0), double(s1)};
}

bool warp_acts(const LensProfile* p, const LensCorrection& lens, const Transform& t) { return lens_acts(p, lens) || t.acts(); }

Transform rotate_right(const Transform& t) {
    Transform r = t;
    r.vertical = t.horizontal;   // P's last row (px, py) -> (-py, px), px = -k horizontal, py = -k vertical
    r.horizontal = neg(t.vertical);
    r.x_offset = neg(t.y_offset);   // (tx, ty) -> (-ty, tx)
    r.y_offset = t.x_offset;
    r.aspect = neg(t.aspect);   // A(a) -> A(-a); Rot and S commute with the turn
    r.solved = {t.solved.theta, neg(t.solved.k), neg(t.solved.pv), t.solved.ph};   // P21b-R6: K(k) -> K(-k), P's (ph, pv) -> (-pv, ph)
    for (GuideLine& g : r.guides)
        for (Vec2* p : {&g.a, &g.b}) *p = {1 - (*p)[1], (*p)[0]};   // Geometry's (cx, cy) -> (1 - cy, cx)
    return r;
}

Transform rotate_left(const Transform& t) { return rotate_right(rotate_right(rotate_right(t))); }

Transform flip_horizontal(const Transform& t) {
    Transform r = t;
    r.horizontal = neg(t.horizontal);
    r.rotate = neg(t.rotate);
    r.x_offset = neg(t.x_offset);
    r.solved = {neg(t.solved.theta), neg(t.solved.k), neg(t.solved.ph), t.solved.pv};   // P21b-R6
    for (GuideLine& g : r.guides)
        for (Vec2* p : {&g.a, &g.b}) (*p)[0] = 1 - (*p)[0];
    return r;
}

Transform flip_vertical(const Transform& t) { return rotate_right(rotate_right(flip_horizontal(t))); }

Geometry constrain_crop(const Geometry& g, const Transform& t, int w, int h) {
    if (!t.acts()) return fit_inside(g, w, h);
    const PxSize f = turned_size(w, h, g);
    const TransformMap map(t, f.w, f.h);
    // a point of the turned frame the transformed picture covers: its source in front and inside the frame
    const auto covered = [&](Vec2 q) {
        const Vec2 s = map.source(q);
        return s[0] >= 0 && s[0] <= f.w && s[1] >= 0 && s[1] <= f.h;   // NaN: false
    };
    Geometry r = g;
    Vec2 c{g.cx * f.w, g.cy * f.h};
    if (!covered(c)) {   // the centre first moves to T(the frame's centre)
        const Vec3 v = transform_matrix(t, f.w, f.h) * Vec3{f.w / 2.0, f.h / 2.0, 1};
        c = {v[0] / v[2], v[1] / v[2]};
        r.cx = c[0] / f.w;
        r.cy = c[1] / f.h;
    }
    const double cs = std::cos(g.angle * kRad), sn = std::sin(g.angle * kRad), ex = g.w * f.w / 2, ey = g.h * f.h / 2;
    const auto fits = [&](double k) {   // 257 points on each edge of the box scaled by k, through source_point's rotation
        for (int edge = 0; edge < 4; ++edge)
            for (int i = 0; i <= 256; ++i) {
                const double u = -1 + 2 * (i / 256.0);
                const double dx = k * (edge < 2 ? u * ex : (edge == 2 ? -ex : ex)), dy = k * (edge < 2 ? (edge == 0 ? -ey : ey) : u * ey);
                if (!covered({c[0] + cs * dx + sn * dy, c[1] - sn * dx + cs * dy})) return false;
            }
        return true;
    };
    double k = 1;
    if (!fits(1)) {
        if (!fits(kMinConstrain)) {
            k = kMinConstrain;
        } else {
            double lo = kMinConstrain, hi = 1;
            for (int i = 0; i < 40; ++i) {
                const double mid = (lo + hi) / 2;
                (fits(mid) ? lo : hi) = mid;
            }
            k = lo;
        }
    }
    r.w = g.w * k;
    r.h = g.h * k;
    return clamped_geometry(fit_inside(r, w, h));
}

std::optional<Mat3> guided_upright(const std::vector<GuideLine>& guides, int tw, int th) {
    const std::optional<UprightFit> f = guided_fit(guides, tw, th);
    if (!f) return std::nullopt;
    return f->forward();
}

namespace {
// P21b-R5: one of Level, Vertical, Full. The cone of 30 degrees and trimming stray lines borrow darktable ashift.c's ideas (no code taken).
std::optional<UprightFound> solve_mode(const std::vector<GuideLine>& lines, Upright mode, int tw, int th) {
    if (tw <= 0 || th <= 0) return std::nullopt;
    const bool use_h = mode != Upright::Vertical;
    const double n = frame_n(tw, th), lng = std::max(tw, th);
    struct Cand {
        Guide g;
        double len;
    };
    std::vector<Cand> cs;
    for (const GuideLine& l : lines) {
        const double dx = (l.b[0] - l.a[0]) * tw, dy = (l.b[1] - l.a[1]) * th, len = std::hypot(dx, dy);
        if (!(len > 0) || !std::isfinite(len)) continue;   // a finite length > 0 has finite ends
        const bool v = std::atan2(std::abs(dx), std::abs(dy)) <= kLineAxisDeg * kRad, h = std::atan2(std::abs(dy), std::abs(dx)) <= kLineAxisDeg * kRad;
        if (!v && !(h && use_h)) continue;
        const auto norm = [&](Vec2 p) { return Vec2{(p[0] * tw - tw / 2.0) / n, (p[1] * th - th / 2.0) / n}; };
        cs.push_back({{norm(l.a), norm(l.b), v}, len});
    }
    std::stable_sort(cs.begin(), cs.end(), [](const Cand& a, const Cand& b) { return a.len > b.len; });
    if (cs.size() > size_t(kMaxFitLines)) cs.resize(size_t(kMaxFitLines));
    const auto horizontals = [](const std::vector<Cand>& c) {
        size_t h = 0;
        for (const Cand& x : c) h += !x.g.vertical;
        return h;
    };
    const auto enough = [&](const std::vector<Cand>& c) {
        const size_t h = horizontals(c), v = c.size() - h;
        return mode == Upright::Level ? h >= 2 || v >= 2 : mode == Upright::Vertical ? v >= 2 : v >= 2 && h >= 2;
    };
    // the lines a fit reads: Level the horizontals while two or more remain, else the verticals (final review I1: a keystone leans the
    // verticals, not the horizontals); the other modes every line
    const auto fitted = [&](const std::vector<Cand>& c) {
        if (mode != Upright::Level) return c;
        const bool vert = horizontals(c) < 2;
        std::vector<Cand> o;
        for (const Cand& x : c)
            if (x.g.vertical == vert) o.push_back(x);
        return o;
    };
    const std::array<bool, 4> free = mode == Upright::Level      ? std::array<bool, 4>{true, false, false, false}
                                     : mode == Upright::Vertical ? std::array<bool, 4>{true, false, false, true}
                                                                 : std::array<bool, 4>{true, true, true, true};
    const auto solve = [&](const Unknowns& from) -> std::optional<Solved> {
        if (!enough(cs)) return std::nullopt;
        std::vector<Guide> gs;
        std::vector<double> wt;
        for (const Cand& c : fitted(cs)) gs.push_back(c.g), wt.push_back(std::sqrt(c.len / lng));
        return fit(gs, free, wt, from);
    };
    std::optional<Solved> s = solve({0, 0, 0, 0});
    for (int round = 0; round < kTrimRounds && s; ++round) {
        // the unweighted angles; drop those over max(1 degree, 3 x their median) and solve again from here
        const Mat3 u = UprightFit{s->x[0], s->x[1], s->x[2], s->x[3], 1}.forward();
        std::vector<double> off(cs.size());
        for (size_t i = 0; i < cs.size(); ++i) {
            if (!guide_off(u, cs[i].g, off[i])) return std::nullopt;   // not reached: the fit read every line at x (Level's U is a rotation)
            off[i] = std::abs(off[i]);
        }
        std::vector<double> sorted = off;
        std::sort(sorted.begin(), sorted.end());
        const size_t h = sorted.size() / 2;
        const double med = sorted.size() % 2 ? sorted[h] : (sorted[h - 1] + sorted[h]) / 2;
        const double cut = std::max(kTrimMinDeg * kRad, kTrimMedians * med);
        std::vector<Cand> kept;
        for (size_t i = 0; i < cs.size(); ++i)
            if (off[i] <= cut) kept.push_back(cs[i]);
        if (kept.size() == cs.size()) break;
        cs = std::move(kept);
        s = solve(s->x);
    }
    // final review M2: Full left with fewer than two horizontals (at the start or after a trim) is Vertical's fit
    if (!s) return mode == Upright::Full && horizontals(cs) < 2 ? solve_mode(lines, Upright::Vertical, tw, th) : std::nullopt;
    const std::optional<UprightFit> f = finish(s->x, tw, th);
    if (!f) return std::nullopt;
    const UprightSolve out{f->theta, f->k, f->ph, f->pv};
    if (!solve_in_range(out)) return std::nullopt;
    return UprightFound{out, mode, int(fitted(cs).size())};
}
}  // namespace

std::optional<UprightFound> solve_upright(const std::vector<GuideLine>& lines, Upright mode, int tw, int th) {
    if (!found_mode(mode)) throw std::invalid_argument("solve_upright: not Auto, Level, Vertical or Full");
    if (mode != Upright::Auto) return solve_mode(lines, mode, tw, th);
    // Auto: Full, then Vertical, when its centred crop keeps kAutoMinKeep of the frame's sides; else Level whenever it solves (coordinator
    // 2026-12-13: a rotate-only straighten beats no result)
    for (const Upright m : {Upright::Full, Upright::Vertical})
        if (const std::optional<UprightFound> f = solve_mode(lines, m, tw, th)) {
            Transform t;
            t.upright = m;
            t.solved = f->solved;
            if (constrain_crop(Geometry{}, t, tw, th).w >= kAutoMinKeep) return f;
        }
    return solve_mode(lines, Upright::Level, tw, th);
}

}  // namespace otaru
