#include "engine/lens.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>

#include "engine/parallel.hpp"
#include "engine/settings_json.hpp"

namespace otaru {
namespace {
using Json = nlohmann::json;
}

Defringe Defringe::effective() const {
    if (!on()) return Defringe{};
    Defringe e = *this;
    const Defringe d;
    if (e.purple == 0) e.purple_lo = d.purple_lo, e.purple_hi = d.purple_hi;
    if (e.green == 0) e.green_lo = d.green_lo, e.green_hi = d.green_hi;
    return e;
}

LensCorrection LensCorrection::effective() const {
    LensCorrection e = *this;
    if (!profile) {
        const LensCorrection d;
        e.ca = d.ca, e.distortion = d.distortion, e.vignetting = d.vignetting;
    }
    if (e.manual_vignetting == 0) e.manual_midpoint = LensCorrection{}.manual_midpoint;
    e.defringe = defringe.effective();
    return e;
}

LensCorrection LensCorrection::effective(const LensProfile* p) const {
    LensCorrection e = effective();
    e.defringe = Defringe{};
    const LensCorrection d;
    if (!p) e.ca = d.ca, e.distortion = d.distortion, e.vignetting = d.vignetting;   // no profile: its amounts act on nothing
    if (!p || !e.profile) return e;
    if (!p->distortion) e.distortion = d.distortion;
    if (!p->red && !p->blue) e.ca = d.ca;
    if (!p->vignetting) e.vignetting = d.vignetting;
    return e;
}

void check_lens(const LensCorrection& l) {
    const auto check = [](const char* key, double v, double lo, double hi) {
        const std::string at = std::string("lens.") + key + ": ";
        if (!std::isfinite(v)) throw std::invalid_argument(at + "not a finite number");
        if (v < lo || v > hi) throw std::invalid_argument(at + "out of range");
    };
    check("distortion", l.distortion, 0, 200);
    check("vignetting", l.vignetting, 0, 200);
    check("manual_distortion", l.manual_distortion, -100, 100);
    check("manual_vignetting", l.manual_vignetting, -100, 100);
    check("manual_midpoint", l.manual_midpoint, 0, 100);
    const Defringe& f = l.defringe;
    check("defringe_purple", f.purple, 0, 20);
    check("defringe_purple_lo", f.purple_lo, 0, 100);
    check("defringe_purple_hi", f.purple_hi, 0, 100);
    check("defringe_green", f.green, 0, 20);
    check("defringe_green_lo", f.green_lo, 0, 100);
    check("defringe_green_hi", f.green_hi, 0, 100);
    if (f.purple_lo > f.purple_hi - kDefringeHueGap) throw std::invalid_argument("lens.defringe_purple_lo: above defringe_purple_hi minus the gap");
    if (f.green_lo > f.green_hi - kDefringeHueGap) throw std::invalid_argument("lens.defringe_green_lo: above defringe_green_hi minus the gap");
}

Json lens_json(const LensCorrection& l) {
    const Defringe& f = l.defringe;
    return Json{{"profile", l.profile},
                {"ca", l.ca},
                {"distortion", l.distortion},
                {"vignetting", l.vignetting},
                {"manual_distortion", l.manual_distortion},
                {"manual_vignetting", l.manual_vignetting},
                {"manual_midpoint", l.manual_midpoint},
                {"defringe_purple", f.purple},
                {"defringe_purple_lo", f.purple_lo},
                {"defringe_purple_hi", f.purple_hi},
                {"defringe_green", f.green},
                {"defringe_green_lo", f.green_lo},
                {"defringe_green_hi", f.green_hi}};
}

// SpektraLab LensProfile.swift:56-90 (GPL-3.0), ported as it is: Radial.at, its tangents, Radial.sampled.
std::vector<double> Radial::tangents() const {
    const size_t n = r.size();
    if (n < 2 || v.size() != n) return {};
    // tangents: the secants' mean (0 at a turn), then Fritsch-Carlson's limit
    std::vector<double> d(n - 1), m(n);
    for (size_t i = 0; i + 1 < n; ++i) d[i] = (v[i + 1] - v[i]) / (r[i + 1] - r[i]);
    m[0] = d[0];
    m[n - 1] = d[n - 2];
    for (size_t i = 1; i + 1 < n; ++i) m[i] = d[i - 1] * d[i] <= 0 ? 0 : (d[i - 1] + d[i]) / 2;
    for (size_t i = 0; i + 1 < n; ++i)
        if (d[i] == 0) m[i] = 0, m[i + 1] = 0;
    for (size_t i = 0; i + 1 < n; ++i) {
        if (d[i] == 0) continue;
        const double a = m[i] / d[i], b = m[i + 1] / d[i], s = a * a + b * b;
        if (s > 9) {
            const double k = 3 / std::sqrt(s);
            m[i] = k * a * d[i];
            m[i + 1] = k * b * d[i];
        }
    }
    return m;
}

double Radial::at(double x) const {
    const size_t n = r.size();
    if (n < 2 || v.size() != n) return v.empty() ? 1 : v[0];
    assert((this->m.empty() || this->m.size() == n) && "Radial: cache_tangents() again after v or r changed");
    std::vector<double> local;   // not cached (a Radial built by hand): worked out here
    if (this->m.size() != n) local = tangents();
    const std::vector<double>& m = this->m.size() == n ? this->m : local;
    if (x <= r[0]) return v[0] + m[0] * (x - r[0]);
    if (x >= r[n - 1]) return v[n - 1] + m[n - 1] * (x - r[n - 1]);
    size_t lo = 0, hi = n - 1;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (r[mid] <= x) lo = mid;
        else hi = mid;
    }
    const double h = r[hi] - r[lo], t = (x - r[lo]) / h;
    const double t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * v[lo] + (t3 - 2 * t2 + t) * h * m[lo] + (-2 * t3 + 3 * t2) * v[hi] + (t3 - t2) * h * m[hi];
}

Radial Radial::sampled(const std::function<double(double)>& f, int count, double end) {
    Radial out;
    for (int i = 0; i < count; ++i) {
        const double x = end * double(i) / double(count - 1);
        out.r.push_back(x);
        out.v.push_back(f(x));
    }
    out.cache_tangents();
    return out;
}

bool LensProfile::corrects() const { return distortion || red || blue || vignetting; }

LensCorrection lens_from(const Json& j, const std::string& where) {
    const std::string at = where + ": lens";
    if (!j.is_object()) throw std::runtime_error(at + ": not an object");
    constexpr const char* required[] = {"profile", "ca", "distortion", "vignetting"};
    for (const char* k : required)
        if (!j.contains(k)) throw std::runtime_error(at + ": no \"" + k + "\"");
    // plan 20b (P20b-R2): the nine Manual and Defringe keys may be missing (neutral), as the plan 20 object has only the four above
    LensCorrection l;
    const std::pair<const char*, double*> numbers[] = {
        {"distortion", &l.distortion},
        {"vignetting", &l.vignetting},
        {"manual_distortion", &l.manual_distortion},
        {"manual_vignetting", &l.manual_vignetting},
        {"manual_midpoint", &l.manual_midpoint},
        {"defringe_purple", &l.defringe.purple},
        {"defringe_purple_lo", &l.defringe.purple_lo},
        {"defringe_purple_hi", &l.defringe.purple_hi},
        {"defringe_green", &l.defringe.green},
        {"defringe_green_lo", &l.defringe.green_lo},
        {"defringe_green_hi", &l.defringe.green_hi}};
    for (const auto& [k, v] : j.items()) {
        bool known = k == "profile" || k == "ca";
        for (const auto& [name, to] : numbers) known = known || k == name;
        if (!known) throw std::runtime_error(at + ": unknown key \"" + k + "\"");
    }
    for (const char* k : {"profile", "ca"})
        if (!j.at(k).is_boolean()) throw std::runtime_error(at + "." + k + ": not true or false");
    l.profile = j.at("profile").get<bool>();
    l.ca = j.at("ca").get<bool>();
    for (const auto& [name, to] : numbers) {
        const auto it = j.find(name);
        if (it == j.end()) continue;
        if (!it->is_number()) throw std::runtime_error(at + "." + name + ": not a number");
        *to = it->get<double>();
    }
    try {
        check_lens(l);
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return l;
}

// ---- plan 20 task 3: the map (P20-R5) and the lens + geometry resample (P20-R4) ----

namespace {

// plan 20b (P20b-R10): a photo with no profile (or the profile switched off) takes the Manual tab about the frame's centre
const LensProfile& no_profile() {
    static const LensProfile none{};
    return none;
}

// The profile at the settings' amounts on one w x h upright frame, read directly (Radial::at): what the tables hold and the zoom uses.
// Plan 20b (P20b-R9): with the Manual tab: D times 1 + km r^2 and the second gain G(rho); an amount of 0 multiplies nothing.
struct Model {
    Vec2 c;
    double norm, corner;                       // the profile's norm; the farthest corner's distance (the Manual tab's)
    std::optional<Radial> d, red, blue, vig;   // the ones in use, their tangents cached
    double a, v;
    double km = 0;                             // Manual Distortion: k (norm / corner)^2, so 1 + k r_m^2 = 1 + km r^2
    double stops = 0, from = 0;                // Manual Vignetting: the corner's stops, smoothstep's start
    bool gain_at_source;
    Model(const LensProfile& prof, const LensCorrection& eff, int w, int h) {
        if (w <= 0 || h <= 0) throw std::invalid_argument("LensMap: need w, h > 0");
        const LensProfile& p = eff.profile ? prof : no_profile();
        c = {p.centre[0] * w, p.centre[1] * h};
        norm = 0;
        for (const Vec2 k : {Vec2{0, 0}, Vec2{double(w), 0}, Vec2{0, double(h)}, Vec2{double(w), double(h)}})
            norm = std::max(norm, std::hypot(k[0] - c[0], k[1] - c[1]));
        corner = norm;
        if (p.radius > 0) norm = p.radius * std::hypot(double(w), double(h)) / 2;   // plan 20b (P20b-R8)
        if (eff.manual_distortion != 0) km = -kManualDistortionK * eff.manual_distortion / 100 * (norm / corner) * (norm / corner);
        if (eff.manual_vignetting != 0) stops = kManualVignetteStops * eff.manual_vignetting / 100, from = 0.9 * eff.manual_midpoint / 100;
        a = eff.distortion / 100;
        v = eff.vignetting / 100;
        const auto use = [](const std::optional<Radial>& f, bool on) {
            std::optional<Radial> out;
            if (f && on) {
                out = *f;
                out->cache_tangents();
            }
            return out;
        };
        d = use(p.distortion, a != 0);
        red = use(p.red, eff.ca);
        blue = use(p.blue, eff.ca);
        vig = use(p.vignetting, v != 0);
        gain_at_source = p.gain_at_source;
    }
    double green(double r) const {   // D_a(r), times the Manual factor
        const double da = d ? 1 + a * (d->at(r) - 1) : 1;
        return km != 0 ? da * (1 + km * r * r) : da;
    }
    double gain(double rho) const { return vig ? std::pow(std::max(vig->at(rho), 1e-3), v) : 1; }
    // the Manual gain at rho = the output point's distance from c over the corner's (before the zoom; 1 = the visible corner)
    double manual_gain(double rho) const {
        const double t = std::clamp((rho - from) / (1 - from), 0.0, 1.0);
        return std::exp2(stops * t * t * (3 - 2 * t));
    }
};

// Every source point of the four edges (257 points each) inside [0, w] x [0, h] at zoom z (P20-R5); 1e-9 of the side's slack for the
// rounding of c + (p - c) at z = 1 (a share of each side, so the zoom stays the same at any size of the frame)
bool hides(const Model& m, int w, int h, double z) {
    const double ex = 1e-9 * w, ey = 1e-9 * h;
    for (int edge = 0; edge < 4; ++edge)
        for (int i = 0; i <= 256; ++i) {
            const double t = i / 256.0;
            const Vec2 p = edge == 0 ? Vec2{w * t, 0} : edge == 1 ? Vec2{w * t, double(h)} : edge == 2 ? Vec2{0, h * t} : Vec2{double(w), h * t};
            const double qx = (p[0] - m.c[0]) / z, qy = (p[1] - m.c[1]) / z;
            const double r = std::sqrt(qx * qx + qy * qy) / m.norm, da = m.green(r);
            const double f[3] = {da, m.red ? da * m.red->at(r) : da, m.blue ? da * m.blue->at(r) : da};
            for (double k : f) {
                const double sx = m.c[0] + qx * k, sy = m.c[1] + qy * k;
                if (!(sx >= -ex && sx <= w + ex && sy >= -ey && sy <= h + ey)) return false;
            }
        }
    return true;
}

// SpektraLab's hideZoom on continuous points (P20-R5): 1 when it hides, else the smallest z in [1, kLensMaxZoom] (bisection, 40
// steps), kLensMaxZoom when even that does not
double hide_zoom(const Model& m, int w, int h) {
    if (hides(m, w, h, 1)) return 1;
    if (!hides(m, w, h, kLensMaxZoom)) return kLensMaxZoom;
    double lo = 1, hi = kLensMaxZoom;
    for (int i = 0; i < 40; ++i) {
        const double mid = (lo + hi) / 2;
        (hides(m, w, h, mid) ? hi : lo) = mid;
    }
    return hi;
}

constexpr double kStep = (kLensTable - 1) / kLensTableEnd;   // table entries per unit radius

double lookup(const std::vector<double>& t, double x) {   // x in entries; linear between, the end value beyond
    if (!(x < kLensTable - 1)) return t.back();
    const int i = int(x);
    return t[size_t(i)] + (x - i) * (t[size_t(i) + 1] - t[size_t(i)]);   // a + f (b - a): equal entries give that entry exactly
}

}  // namespace

LensMap::LensMap(const LensProfile& p, const LensCorrection& eff, int w, int h) {
    const Model m(p, eff, w, h);
    c_ = m.c;
    norm_ = m.norm;
    z_ = hide_zoom(m, w, h);
    gain_at_source_ = m.gain_at_source;
    for (auto* t : {&green_, &red_, &blue_, &gain_}) t->resize(kLensTable);
    for (int i = 0; i < kLensTable; ++i) {
        const double r = kLensTableEnd * i / (kLensTable - 1), da = m.green(r);
        green_[size_t(i)] = da;
        red_[size_t(i)] = m.red ? da * m.red->at(r) : da;
        blue_[size_t(i)] = m.blue ? da * m.blue->at(r) : da;
        gain_[size_t(i)] = m.gain(r);
    }
    // plan 20 final review I1: the readers bound the profile (raw/lens_read.cpp), so this holds only for a profile built by hand: an
    // entry that is not a finite number reads as 1 (no shift, no gain), so no NaN reaches the bilinear's float-to-int cast
    for (auto* t : {&green_, &red_, &blue_, &gain_})
        for (double& x : *t)
            if (!std::isfinite(x)) x = 1;
    // no distortion (and no CA): c + (p - c) / 1 * 1 need not give p back to the last bit, so the points are not shifted at all (task 3 review)
    const auto ones = [](const std::vector<double>& t) { return std::all_of(t.begin(), t.end(), [](double x) { return x == 1; }); };
    identity_points_ = z_ == 1 && ones(green_) && ones(red_) && ones(blue_);
    // plan 20b (P20b-R9): the Manual gain over rho in [0, 1] (constant beyond: the smoothstep ends at 1); none at Manual Vignetting 0
    if (m.stops != 0) {
        manual_gain_.resize(kLensTable);
        for (int i = 0; i < kLensTable; ++i) manual_gain_[size_t(i)] = m.manual_gain(double(i) / (kLensTable - 1));
        manual_step_ = z_ * norm_ / m.corner * (kLensTable - 1);   // r (the table's radius) to entries of rho
    }
}

LensMap::Sample LensMap::at(Vec2 p) const {
    const double qx = (p[0] - c_[0]) / z_, qy = (p[1] - c_[1]) / z_;
    const double r = std::sqrt(qx * qx + qy * qy) / norm_, x = r * kStep;
    Sample s;
    if (identity_points_) s = {p, p, p, lookup(gain_, r * kStep)};
    else {
        const double kg = lookup(green_, x), kr = lookup(red_, x), kb = lookup(blue_, x);
        const double rho = gain_at_source_ ? r * kg : r;
        s = {{c_[0] + qx * kg, c_[1] + qy * kg}, {c_[0] + qx * kr, c_[1] + qy * kr}, {c_[0] + qx * kb, c_[1] + qy * kb}, lookup(gain_, rho * kStep)};
    }
    if (!manual_gain_.empty()) s.gain *= lookup(manual_gain_, r * manual_step_);   // plan 20b: Manual Vignetting 0 multiplies nothing
    return s;
}

bool lens_acts(const LensProfile* p, const LensCorrection& s) {
    if (s.manual_acts()) return true;   // plan 20b (P20b-R10): the Manual tab acts on any photo, a profile or none
    if (!p || !s.profile) return false;
    const bool d = s.distortion != 0 && p->distortion, ca = s.ca && (p->red || p->blue), v = s.vignetting != 0 && p->vignetting;
    return d || ca || v;
}

std::optional<LensInfo> lens_info(const LensProfile* p) {
    if (!p) return std::nullopt;
    return LensInfo{p->source, p->distortion.has_value(), p->red.has_value() || p->blue.has_value(), p->vignetting.has_value()};
}

std::optional<LensMap> lens_map(const std::shared_ptr<const LensProfile>& p, const LensCorrection& s, int w, int h) {
    if (!lens_acts(p.get(), s)) return std::nullopt;
    return LensMap(p ? *p : no_profile(), s, w, h);
}

LensMap::Sample lens_point_exact(const LensProfile& p, const LensCorrection& eff, int w, int h, Vec2 point) {
    const Model m(p, eff, w, h);
    // the map's zoom; tests call this per point, so the last frame's zoom is kept (one entry, this thread)
    // ponytail: one-entry cache for a tests-only reference; key it wider if a test ever interleaves two maps
    thread_local struct { LensProfile p; LensCorrection eff; int w = 0, h = 0; double z = 1; } last{LensProfile{}, {}, 0, 0, 1};
    if (!(last.w == w && last.h == h && last.eff == eff && last.p == p)) last = {p, eff, w, h, hide_zoom(m, w, h)};
    const double z = last.z;
    const double qx = (point[0] - m.c[0]) / z, qy = (point[1] - m.c[1]) / z;
    const double r = std::sqrt(qx * qx + qy * qy) / m.norm, da = m.green(r);
    const double kr = m.red ? da * m.red->at(r) : da, kb = m.blue ? da * m.blue->at(r) : da;
    double gain = m.gain(m.gain_at_source ? r * da : r);
    if (m.stops != 0) gain *= m.manual_gain(std::hypot(point[0] - m.c[0], point[1] - m.c[1]) / m.corner);
    return {{m.c[0] + qx * da, m.c[1] + qy * da}, {m.c[0] + qx * kr, m.c[1] + qy * kr}, {m.c[0] + qx * kb, m.c[1] + qy * kb}, gain};
}

namespace {

// plan 21 (P21-R5): no lens and no transform is apply_geometry's path, not this resample's
void need_work(const LensMap* map, const Transform& t, const char* who) {
    if (!map && !t.acts()) throw std::invalid_argument(std::string(who) + ": no lens map and no transform (that is apply_geometry's path)");
}

// plan 21 (P21-R3): the point's sample, or false for no light (the transform acts and p is behind or outside the w x h frame)
bool sample_at(const LensMap* map, bool empty_rule, Vec2 p, int w, int h, LensMap::Sample& s) {
    if (empty_rule && !(p[0] >= 0 && p[0] <= w && p[1] >= 0 && p[1] <= h)) return false;   // NaN fails too
    s = map ? map->at(p) : LensMap::Sample{p, p, p, 1.0};
    return true;
}

}  // namespace

template <class T>
void lens_geometry_fill(Samples<T> px, int w, int h, const LensMap* map, const Geometry& g, const Transform& t, size_t first,
                        size_t count, float* out, int threads) {
    need_work(map, t, "lens_geometry_fill");
    if (w <= 0 || h <= 0 || px.size() != size_t(w) * size_t(h) * 3)
        throw std::invalid_argument("lens_geometry_fill: need w, h > 0 and w*h*3 values");
    const PxSize o = geometry_size(w, h, g);
    const size_t ow = size_t(o.w);
    if (count == 0) return;
    if (first + count > ow * size_t(o.h)) throw std::invalid_argument("lens_geometry_fill: the strip runs past the output");
    const UprightPoints up(w, h, g, t);
    const bool empty_rule = t.acts();
    const int row0 = int(first / ow), rows = int((first + count - 1) / ow) + 1 - row0;
    // channel k of the source at s, bilinear, indices clamped (geometry_of's rule)
    const auto bilinear = [&](Vec2 s, size_t k) {
        const double fx = s[0] - 0.5, fy = s[1] - 0.5;
        const double ix = std::clamp(std::floor(fx), -1.0, double(w)), iy = std::clamp(std::floor(fy), -1.0, double(h));
        const double tx = std::clamp(fx - ix, 0.0, 1.0), ty = std::clamp(fy - iy, 0.0, 1.0);
        const int xa = std::clamp(int(ix), 0, w - 1), xb = std::clamp(int(ix) + 1, 0, w - 1);
        const int ya = std::clamp(int(iy), 0, h - 1), yb = std::clamp(int(iy) + 1, 0, h - 1);
        const size_t ra = size_t(ya) * size_t(w), rb = size_t(yb) * size_t(w);
        const double top = px[(ra + size_t(xa)) * 3 + k] * (1 - tx) + px[(ra + size_t(xb)) * 3 + k] * tx;
        const double bot = px[(rb + size_t(xa)) * 3 + k] * (1 - tx) + px[(rb + size_t(xb)) * 3 + k] * tx;
        return top * (1 - ty) + bot * ty;
    };
    // plan 21 task 4b: the lens-only loop (no transform acts, so map is set) is its own instance, the loop of plan 20. With the transform's
    // branches in the one loop, GCC -O3 made the uint16_t instance (a RAW's codes, the open's full input) 3.5 times as slow (measured: 89
    // against 300 ms on 7028 x 4688); float was not affected
    const auto fill_rows = [&](auto transform_acts) {
        parallel_chunks(rows, threads, [&](int a, int b) {
            for (int row = row0 + a; row < row0 + b; ++row) {
                const size_t i0 = std::max(first, size_t(row) * ow), i1 = std::min(first + count, size_t(row + 1) * ow);
                for (size_t i = i0; i < i1; ++i) {
                    float* d = out + (i - first) * 3;
                    LensMap::Sample s;
                    const Vec2 p = up.at(double(i - size_t(row) * ow), row);
                    if constexpr (transform_acts) {
                        if (!sample_at(map, empty_rule, p, w, h, s)) {
                            d[0] = d[1] = d[2] = 0;
                            continue;
                        }
                    } else s = map->at(p);
                    d[0] = float(bilinear(s.r, 0) * s.gain);
                    d[1] = float(bilinear(s.g, 1) * s.gain);
                    d[2] = float(bilinear(s.b, 2) * s.gain);
                }
            }
        });
    };
    if (empty_rule) fill_rows(std::true_type{});
    else fill_rows(std::false_type{});
}

template <class T>
std::vector<float> apply_lens_geometry(Samples<T> px, int w, int h, const LensMap* map, const Geometry& g, const Transform& t, int threads) {
    need_work(map, t, "apply_lens_geometry");
    const PxSize o = geometry_size(w, h, g);
    std::vector<float> out(size_t(o.w) * size_t(o.h) * 3);
    lens_geometry_fill(px, w, h, map, g, t, 0, size_t(o.w) * size_t(o.h), out.data(), threads);
    return out;
}

std::vector<float> apply_lens_geometry_from(Samples<float> px, int sw, int sh, int w, int h, const LensMap* map, const Geometry& g,
                                            const Transform& t, int threads) {
    need_work(map, t, "apply_lens_geometry_from");
    if (w <= 0 || h <= 0 || sw <= 0 || sh <= 0 || px.size() != size_t(sw) * size_t(sh) * 3)
        throw std::invalid_argument("apply_lens_geometry_from: need w, h, sw, sh > 0 and sw*sh*3 values");
    const PxSize o = geometry_size(w, h, g);
    const size_t ow = size_t(o.w);
    std::vector<float> out(ow * size_t(o.h) * 3);
    const UprightPoints up(w, h, g, t);
    const bool empty_rule = t.acts();
    const double kx = double(sw) / w, ky = double(sh) / h;
    // lens_geometry_fill's bilinear at the point scaled into px
    const auto bilinear = [&](Vec2 s, size_t k) {
        const double fx = s[0] * kx - 0.5, fy = s[1] * ky - 0.5;
        const double ix = std::clamp(std::floor(fx), -1.0, double(sw)), iy = std::clamp(std::floor(fy), -1.0, double(sh));
        const double tx = std::clamp(fx - ix, 0.0, 1.0), ty = std::clamp(fy - iy, 0.0, 1.0);
        const int xa = std::clamp(int(ix), 0, sw - 1), xb = std::clamp(int(ix) + 1, 0, sw - 1);
        const int ya = std::clamp(int(iy), 0, sh - 1), yb = std::clamp(int(iy) + 1, 0, sh - 1);
        const size_t ra = size_t(ya) * size_t(sw), rb = size_t(yb) * size_t(sw);
        const double top = px[(ra + size_t(xa)) * 3 + k] * (1 - tx) + px[(ra + size_t(xb)) * 3 + k] * tx;
        const double bot = px[(rb + size_t(xa)) * 3 + k] * (1 - tx) + px[(rb + size_t(xb)) * 3 + k] * tx;
        return top * (1 - ty) + bot * ty;
    };
    parallel_chunks(o.h, threads, [&](int a, int b) {
        for (int row = a; row < b; ++row)
            for (size_t u = 0; u < ow; ++u) {
                float* d = out.data() + (size_t(row) * ow + u) * 3;
                LensMap::Sample s;
                if (!sample_at(map, empty_rule, up.at(double(u), row), w, h, s)) {
                    d[0] = d[1] = d[2] = 0;
                    continue;
                }
                d[0] = float(bilinear(s.r, 0) * s.gain);
                d[1] = float(bilinear(s.g, 1) * s.gain);
                d[2] = float(bilinear(s.b, 2) * s.gain);
            }
    });
    return out;
}

template void lens_geometry_fill<float>(Samples<float>, int, int, const LensMap*, const Geometry&, const Transform&, size_t, size_t, float*, int);
template void lens_geometry_fill<uint16_t>(Samples<uint16_t>, int, int, const LensMap*, const Geometry&, const Transform&, size_t, size_t, float*,
                                           int);
template void lens_geometry_fill<uint8_t>(Samples<uint8_t>, int, int, const LensMap*, const Geometry&, const Transform&, size_t, size_t, float*,
                                          int);
template std::vector<float> apply_lens_geometry<float>(Samples<float>, int, int, const LensMap*, const Geometry&, const Transform&, int);
template std::vector<float> apply_lens_geometry<uint16_t>(Samples<uint16_t>, int, int, const LensMap*, const Geometry&, const Transform&, int);
template std::vector<float> apply_lens_geometry<uint8_t>(Samples<uint8_t>, int, int, const LensMap*, const Geometry&, const Transform&, int);

}  // namespace otaru
