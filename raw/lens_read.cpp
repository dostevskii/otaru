#include "raw/lens_read.hpp"

#include <bit>
#include <cmath>
#include <vector>

// Ported from SpektraLab's LensProfileReader.swift (GPL-3.0, app/SpektraLab/Sources/Engine): Sony's knots (sonyKnots, sonyProfile) and
// the DNG opcodes (opcodes, profile(warp:vignette:)). OTARU's changes (P20-R3, P20-R5): the entries come from LibRaw's open (exif_cb,
// rawopcodes[2]), not a TIFF walk; the checks below; DNG radials sampled to 1.6, not 1.25; the gain's radius by the opcodes' order; the
// centre turned upright by LibRaw's flip.
namespace otaru::raw {
namespace {

// Plan 20 final review I1: the bounds of a radial the profile may hold, over [0, 1.6]. A damaged DNG can carry any double, so finite and
// above 0 is not enough: inf or NaN would reach the input's pixels. Each bound is the meaning of the value, wide enough for any real lens:
//  - kDist: D is the source radius over the corrected one; a lens bends the picture by tens of percent at most, the warp stays near identity
//    (Sony's int16 gives 1 + v / 16384 in [0, 3]; real values lie within a few percent of 1)
//  - kCa: red's or blue's radius over green's; lateral CA is a fraction of a percent (Sony: 1 + v / 2^21, within 0.016)
//  - kGain: the vignetting gain; 0.2 .. 5 is over two stops either way, still finite at 200 % (5^2) (Sony: 2^(+-1) at the int16 ends)
struct Bounds { double lo, hi; };
constexpr Bounds kDist{0.5, 2}, kCa{0.9, 1.1}, kGain{0.2, 5};

// P20-R3: a radial the profile may hold is finite and within `b` over [0, 1.6] (its knots, the ends and 161 points between)
bool usable(const Radial& f, Bounds b) {
    if (f.r.size() < 2 || f.v.size() != f.r.size()) return false;
    for (size_t i = 0; i < f.r.size(); ++i) {
        if (!std::isfinite(f.r[i]) || !std::isfinite(f.v[i])) return false;
        if (i > 0 && !(f.r[i] > f.r[i - 1])) return false;
    }
    const auto ok = [&](double x) {
        const double y = f.at(x);
        return std::isfinite(y) && y >= b.lo && y <= b.hi;
    };
    for (int i = 0; i <= 160; ++i)
        if (!ok(1.6 * i / 160)) return false;
    for (double x : f.r)
        if (x >= 0 && x <= 1.6 && !ok(x)) return false;
    return true;
}

std::optional<Radial> checked(Radial f, Bounds b) {
    f.cache_tangents();   // a profile's radial is read per sample (the lens map): no allocation in at()
    if (!usable(f, b)) return std::nullopt;
    return f;
}

// Sony: n = the first value, 2 <= n <= 32, at least n values after it; all zero is none (SpektraLab's knots and radial)
std::optional<std::vector<int>> knots(const std::vector<int16_t>& a) {
    if (a.empty()) return std::nullopt;
    const int n = a[0];
    if (n < 2 || n > 32 || int(a.size()) < n + 1) return std::nullopt;
    return std::vector<int>(a.begin() + 1, a.begin() + 1 + n);
}

std::optional<Radial> sony_radial(const std::vector<int>& k, double offset, double (*value)(int), Bounds b) {
    bool any = false;
    for (int x : k) any = any || x != 0;
    if (k.size() < 2 || !any) return std::nullopt;
    Radial f;
    const double n = double(k.size());
    for (size_t i = 0; i < k.size(); ++i) {
        f.r.push_back((double(i) + offset) / (n - 1));
        f.v.push_back(value(k[i]));
    }
    return checked(std::move(f), b);
}

std::shared_ptr<const LensProfile> sony_of(const LensTags& t, double offset, bool ca, bool vig) {
    LensProfile p{};
    p.source = LensSource::SonyEmbedded;
    if (const auto d = knots(t.sony_dist)) p.distortion = sony_radial(*d, offset, [](int v) { return 1 + v / 16384.0; }, kDist);
    if (const auto c = knots(t.sony_ca); ca && c && c->size() % 2 == 0 && c->size() >= 4) {
        const size_t h = c->size() / 2;
        const auto scale = [](int v) { return 1 + v / 2097152.0; };   // 2^21
        p.red = sony_radial(std::vector<int>(c->begin(), c->begin() + h), offset, scale, kCa);
        p.blue = sony_radial(std::vector<int>(c->begin() + h, c->end()), offset, scale, kCa);
    }
    if (const auto v = knots(t.sony_vig); vig && v) p.vignetting = sony_radial(*v, offset, [](int x) { return std::pow(2.0, 0.5 * x / 8192); }, kGain);
    if (!p.corrects()) return nullptr;
    return std::make_shared<const LensProfile>(std::move(p));
}

// The DNG opcode lists are big-endian whatever the file's order (DNG 1.4 section 6)
struct Bytes {
    std::span<const uint8_t> b;
    uint64_t u32(uint64_t o) const {
        return uint64_t(b[o]) << 24 | uint64_t(b[o + 1]) << 16 | uint64_t(b[o + 2]) << 8 | uint64_t(b[o + 3]);
    }
    double f64(uint64_t o) const {
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i) u = u << 8 | b[o + i];
        return std::bit_cast<double>(u);
    }
};

bool finite_all(const std::vector<double>& v) {
    for (double x : v)
        if (!std::isfinite(x)) return false;
    return true;
}
bool in_unit(double c) { return c >= 0 && c <= 1; }

// plan 20b: a Radial of the knots (r, v) as read; nullopt unless r strictly increases (checked() then bounds it)
std::optional<Radial> knotted(std::vector<double> r, std::vector<double> v, Bounds b) {
    if (r.size() < 2 || r.size() != v.size() || !finite_all(r) || !finite_all(v)) return std::nullopt;
    for (size_t i = 1; i < r.size(); ++i)
        if (!(r[i] > r[i - 1])) return std::nullopt;
    return checked(Radial{std::move(r), std::move(v)}, b);
}

// One DNG opcode list (P20-R3: at most 64 opcodes; a size past the list's end stops the walk there)
struct DngWarp { std::vector<std::vector<double>> planes; double cx, cy; };
struct DngVignette { std::vector<double> k; double cx, cy; };
struct DngList {
    std::optional<DngWarp> warp;
    std::optional<DngVignette> vignette;
    bool vignette_first = false;   // opcodes apply in order: before the warp, the gain is at the source's radius
    std::vector<uint32_t> ids;     // every opcode walked, in order
    size_t vignette_at = 0;        // the index in ids of the vignette taken
};
DngList dng_list(std::span<const uint8_t> list) {
    DngList out;
    const Bytes b{list};
    const uint64_t len = list.size();
    if (len < 4) return out;
    const uint64_t count = b.u32(0);
    if (count > 64) return out;
    uint64_t o = 4;
    for (uint64_t i = 0; i < count; ++i) {
        if (o + 16 > len) break;
        const uint64_t id = b.u32(o), size = b.u32(o + 12), p = o + 16;
        if (size > len - p) break;   // the size runs past the list: stop there
        out.ids.push_back(uint32_t(id));
        if (id == 1 && size >= 4 && !out.warp) {   // WarpRectilinear
            const uint64_t n = b.u32(p);
            if ((n == 1 || n == 3) && size >= 4 + 48 * n + 16) {
                DngWarp w;
                for (uint64_t pl = 0; pl < n; ++pl) {
                    std::vector<double> k(6);
                    for (int j = 0; j < 6; ++j) k[j] = b.f64(p + 4 + 48 * pl + 8 * j);
                    w.planes.push_back(std::move(k));
                }
                w.cx = b.f64(p + 4 + 48 * n), w.cy = b.f64(p + 12 + 48 * n);
                bool ok = std::isfinite(w.cx) && std::isfinite(w.cy) && in_unit(w.cx) && in_unit(w.cy);
                for (const auto& k : w.planes) ok = ok && finite_all(k);
                if (ok) out.warp = std::move(w);
            }
        } else if (id == 3 && size >= 56 && !out.vignette) {   // FixVignetteRadial
            DngVignette v;
            for (int j = 0; j < 5; ++j) v.k.push_back(b.f64(p + 8 * j));
            v.cx = b.f64(p + 40), v.cy = b.f64(p + 48);
            if (finite_all(v.k) && std::isfinite(v.cx) && std::isfinite(v.cy) && in_unit(v.cx) && in_unit(v.cy)) {
                out.vignette = std::move(v);
                out.vignette_first = !out.warp;
                out.vignette_at = out.ids.size() - 1;
            }
        }
        o = p + size;
    }
    return out;
}

std::optional<Radial> dng_gain(const DngVignette& v) {
    const auto k = v.k;
    return checked(Radial::sampled([k](double r) {
        const double r2 = r * r;
        return 1 + r2 * (k[0] + r2 * (k[1] + r2 * (k[2] + r2 * (k[3] + r2 * k[4]))));
    }), kGain);
}

}  // namespace

Vec2 upright_share(Vec2 s, int flip) {
    // upright(Preview): the upright pixel (row, col) takes the stored pixel at (row, col) with the axes swapped (4), then the rows
    // mirrored (2) and the columns (1); taken back for a continuous share
    const double col = (flip & 1) ? 1 - s[0] : s[0];
    const double row = (flip & 2) ? 1 - s[1] : s[1];
    return (flip & 4) ? Vec2{row, col} : Vec2{col, row};
}

std::shared_ptr<const LensProfile> sony_profile_for_test(const LensTags& t, double knot_offset, bool ca, bool vignetting) {
    return sony_of(t, knot_offset, ca, vignetting);
}

std::shared_ptr<const LensProfile> sony_profile(const LensTags& t) {
    return sony_of(t, kSonyKnotOffset, kSonyCaVerified, kSonyVignettingVerified);
}

std::shared_ptr<const LensProfile> dng_profile(std::span<const uint8_t> list1, std::span<const uint8_t> list2,
                                               std::span<const uint8_t> list3, int flip, bool& tangential,
                                               std::vector<std::string>& ignored) {
    tangential = false;
    ignored.clear();
    const DngList l3 = dng_list(list3), l2 = dng_list(list2), l1 = dng_list(list1);

    LensProfile prof{};
    prof.source = LensSource::DngOpcodes;
    Vec2 centre{0.5, 0.5};
    if (l3.warp) {
        const auto poly = [](const std::vector<double>& k) {
            return [k](double r) {
                const double r2 = r * r;
                return k[0] + r2 * (k[1] + r2 * (k[2] + r2 * k[3]));
            };
        };
        for (const auto& k : l3.warp->planes) tangential = tangential || std::abs(k[4]) > 1e-4 || std::abs(k[5]) > 1e-4;
        const auto& green = l3.warp->planes.size() == 3 ? l3.warp->planes[1] : l3.warp->planes[0];
        const auto g = poly(green);
        prof.distortion = checked(Radial::sampled(g), kDist);
        if (l3.warp->planes.size() == 3) {
            const auto ratio = [&](const std::vector<double>& k) -> std::optional<Radial> {
                const auto c = poly(k);
                Radial f = Radial::sampled([&](double r) { return c(r) / g(r); });
                bool differs = false;
                for (double v : f.v) differs = differs || !(std::abs(v - 1) <= 1e-7);
                if (!differs) return std::nullopt;
                return checked(std::move(f), kCa);
            };
            prof.red = ratio(l3.warp->planes[0]);
            prof.blue = ratio(l3.warp->planes[2]);
        }
        centre = {l3.warp->cx, l3.warp->cy};
    }
    bool used2 = false;
    if (l3.vignette) {
        prof.vignetting = dng_gain(*l3.vignette);
        prof.gain_at_source = l3.vignette_first;
        if (!l3.warp) centre = {l3.vignette->cx, l3.vignette->cy};
    } else if (l2.vignette && (!l3.warp || (l2.vignette->cx == l3.warp->cx && l2.vignette->cy == l3.warp->cy))) {
        // P20b-R7: List 2 is the active area's frame before the demosaic, the frame List 3 and LibRaw's output use (no DefaultCrop);
        // it comes before every List 3 warp, so the gain is at the source's radius. One centre per profile: another centre than
        // List 3's warp is not used (listed as ignored)
        prof.vignetting = dng_gain(*l2.vignette);
        prof.gain_at_source = true;
        used2 = prof.vignetting.has_value();
        if (!l3.warp) centre = {l2.vignette->cx, l2.vignette->cy};
    }
    const auto name = [](uint32_t id) {
        return id == 1 ? "WarpRectilinear" : id == 2 ? "WarpFisheye" : id == 3 ? "FixVignetteRadial" : "GainMap";
    };
    for (int n = 1; n <= 3; ++n) {
        const DngList& l = n == 1 ? l1 : n == 2 ? l2 : l3;
        for (size_t j = 0; j < l.ids.size(); ++j) {
            const uint32_t id = l.ids[j];
            const bool skip = id == 9 || (n < 3 && (id == 1 || id == 2)) || (n < 3 && id == 3 && !(n == 2 && used2 && j == l.vignette_at));
            if (skip) ignored.push_back("list " + std::to_string(n) + " id " + std::to_string(id) + " (" + name(id) + ")");
        }
    }
    if (!prof.corrects()) return nullptr;
    prof.centre = upright_share(centre, flip);
    return std::make_shared<const LensProfile>(std::move(prof));
}

std::shared_ptr<const LensProfile> dng_profile(std::span<const uint8_t> list, int flip, bool& tangential) {
    std::vector<std::string> ignored;
    return dng_profile({}, {}, list, flip, tangential, ignored);
}

std::shared_ptr<const LensProfile> dng_profile(std::span<const uint8_t> list, int flip) {
    bool tangential = false;
    return dng_profile(list, flip, tangential);
}

// Plan 20b (P20b-R4): the formula of findings §2 (darktable src/iop/lens.cc _init_coeffs_md_v2, GPL-3.0-or-later, as the research
// fitted it: .superpowers/sdd/2026-12-14-otaru-plan20b-research/analyze.py models('olympus')). OTARU's change: centre and radius from
// the camera crop (the research's fitted centre and nu).
std::optional<LensProfile> olympus_profile(const LensTags& t, CropRect crop, int frame_w, int frame_h, int flip) {
    if (t.olympus_dist.size() != 4 || !finite_all(t.olympus_dist)) return std::nullopt;
    const double dk2 = t.olympus_dist[0], dk4 = t.olympus_dist[1], dk6 = t.olympus_dist[2], drs = t.olympus_dist[3];
    LensProfile p{};
    p.source = LensSource::Olympus;
    p.distortion = checked(Radial::sampled([=](double r) {
        const double rs2 = (r * drs) * (r * drs);
        return drs * (1 + rs2 * (dk2 + rs2 * (dk4 + rs2 * dk6)));
    }), kDist);
    if (!p.distortion) return std::nullopt;
    if (kOlympusCaVerified && t.olympus_ca.size() == 6 && finite_all(t.olympus_ca)) {   // RawTherapee's reading; the order is unverified
        const auto& c = t.olympus_ca;
        p.red = checked(Radial::sampled([&](double r) { return 1 + (c[0] + r * r * (c[2] + r * r * c[4])); }), kCa);
        p.blue = checked(Radial::sampled([&](double r) { return 1 + (c[1] + r * r * (c[3] + r * r * c[5])); }), kCa);
    }
    if (frame_w > 0 && frame_h > 0 && crop.width > 0 && crop.height > 0 && crop.left >= 0 && crop.top >= 0 &&
        int64_t(crop.left) + crop.width <= frame_w && int64_t(crop.top) + crop.height <= frame_h) {
        p.centre = upright_share({(crop.left + crop.width / 2.0) / frame_w, (crop.top + crop.height / 2.0) / frame_h}, flip);
        p.radius = std::hypot(double(crop.width), double(crop.height)) / std::hypot(double(frame_w), double(frame_h));
    }
    return p;
}

std::optional<LensProfile> panasonic_profile(const LensTags& t, int flip) {
    (void)flip;   // the decode's centre: the same at any flip
    const auto& v = t.pana_dist;
    if (v.size() != 16 || (v[7] & 0xF) != 1) return std::nullopt;
    const double a = v[8] / 32768.0, b = v[4] / 32768.0, c = v[11] / 32768.0;
    const auto slope = [&](double rd) { const double r2 = rd * rd; return 1 + r2 * (3 * a + r2 * (5 * b + r2 * 7 * c)); };   // dRu/dRd
    Radial f;
    double last = 0;
    for (int i = 0; i < 65; ++i) {
        const double ru = 1.6 * i / 64;
        double rd = ru;
        bool done = ru == 0;
        for (int k = 0; k < 20 && !done; ++k) {   // P20b-R5: Newton from Ru, 20 steps, |step| < 1e-12
            const double r2 = rd * rd, g = rd + rd * r2 * (a + r2 * (b + r2 * c)) - ru, dg = slope(rd);
            if (!(dg > 0)) return std::nullopt;
            const double step = g / dg;
            rd -= step;
            done = std::abs(step) < 1e-12;
        }
        if (!done || !std::isfinite(rd)) return std::nullopt;
        last = rd;
        f.r.push_back(ru);
        f.v.push_back(i == 0 ? 1 : rd / ru);
    }
    for (int i = 0; i <= 160; ++i)   // monotone: Ru grows with Rd over all the radii the samples reach
        if (!(slope(last * i / 160) > 0)) return std::nullopt;
    LensProfile p{};
    p.source = LensSource::Panasonic;
    p.distortion = checked(std::move(f), kDist);
    if (!p.distortion) return std::nullopt;
    return p;
}

// Plan 20b (P20b-R6): the layouts from darktable src/common/exif.cc _check_lens_correction_data (GPL-3.0-or-later): the first value is
// not used; 19/29/19 (9 knots): knots [1, 9], distortion and vignetting [10, 18], CA red [10, 18] and blue [19, 27]; 23/31/23 (11
// knots, the first 0): knots [1, 11], distortion and vignetting [12, 22], CA's knots [1, 10] (no knot 0), red [11, 20], blue [21, 30].
// The knots of the three must agree. OTARU's changes: the knots are source radii (findings §2), so D's radius is the corrected rs / D.
std::optional<LensProfile> fuji_profile(const LensTags& t, int crop_mode, int flip) {
    (void)flip;   // the decode's centre: the same at any flip
    const auto &d = t.fuji_dist, &c = t.fuji_ca, &v = t.fuji_vig;
    size_t nc = 0;
    if (d.size() == 19 && c.size() == 29 && v.size() == 19) nc = 9;
    else if (d.size() == 23 && c.size() == 31 && v.size() == 23) nc = 11;
    else return std::nullopt;
    const bool old = nc == 11;
    const double cropf = crop_mode == 2 || crop_mode == 4 ? 1.25 : 1;
    std::vector<double> rs, dist, gain, red, blue;
    for (size_t i = 0; i < nc; ++i) {
        const double kd = d[i + 1], kc = old ? (i == 0 ? 0 : c[i]) : c[i + 1], kv = v[i + 1];
        if (!(kd == kc && kd == kv)) return std::nullopt;   // NaN fails too
        rs.push_back(kd * cropf);
        dist.push_back(1 + d[i + nc + 1] / 100);
        gain.push_back(100 / v[i + nc + 1]);
        red.push_back(old ? (i == 0 ? 1 : 1 + c[i + 10]) : 1 + c[i + 10]);
        blue.push_back(old ? (i == 0 ? 1 : 1 + c[i + 20]) : 1 + c[i + 19]);
    }
    if (!finite_all(rs) || !finite_all(dist)) return std::nullopt;
    if (rs[0] != 0) {   // the (0, 1) knot (darktable v2); the 23 layout has its own knot 0
        rs.insert(rs.begin(), 0), dist.insert(dist.begin(), 1), gain.insert(gain.begin(), 1);
        red.insert(red.begin(), 1), blue.insert(blue.begin(), 1);
    }
    std::vector<double> rc(rs.size());   // the corrected radius of each knot: must grow with the source's
    for (size_t i = 0; i < rs.size(); ++i) {
        if (!(dist[i] > 0) || (i > 0 && !(rs[i] > rs[i - 1]))) return std::nullopt;
        rc[i] = rs[i] / dist[i];
        if (i > 0 && !(rc[i] > rc[i - 1])) return std::nullopt;
    }
    LensProfile p{};
    p.source = LensSource::Fujifilm;
    p.distortion = knotted(rc, dist, kDist);
    if (!p.distortion) return std::nullopt;
    p.vignetting = knotted(rs, gain, kGain);   // P20b-R6: 100 % of 100 / v, at the source radius
    p.gain_at_source = true;
    if (kFujiCaVerified) p.red = knotted(rc, red, kCa), p.blue = knotted(rc, blue, kCa);
    return p;
}

}  // namespace otaru::raw
