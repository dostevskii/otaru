// lens_profile (plan 20 task 2, P20-R3, P20-R5): the lens profile model (Radial, SpektraLab's monotone cubic), Sony's raw SubIFD
// entries and a DNG's OpcodeList3 read into a LensProfile, the centre turned upright by the flip, and broken input (Review Focus 2):
// that component is left out or there is no profile, nothing throws. CPU, no files.
#include "check.hpp"
#include "engine/lens.hpp"
#include "raw/lens_read.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace otaru;
using namespace otaru::raw;

namespace {

// SpektraLab LensProfile.swift:57-84, written out again here on its own (not the engine's code): the reference of radial_spektralab.
double spektralab_at(const std::vector<double>& radii, const std::vector<double>& values, double r) {
    const int n = int(radii.size());
    std::vector<double> d(n - 1), m(n);
    for (int i = 0; i < n - 1; ++i) d[i] = (values[i + 1] - values[i]) / (radii[i + 1] - radii[i]);
    m[0] = d[0];
    m[n - 1] = d[n - 2];
    for (int i = 1; i < n - 1; ++i) m[i] = d[i - 1] * d[i] <= 0 ? 0 : (d[i - 1] + d[i]) / 2;
    for (int i = 0; i < n - 1; ++i)
        if (d[i] == 0) {
            m[i] = 0;
            m[i + 1] = 0;
        }
    for (int i = 0; i < n - 1; ++i)
        if (d[i] != 0) {
            const double a = m[i] / d[i], b = m[i + 1] / d[i], s = a * a + b * b;
            if (s > 9) {
                const double k = 3 / std::sqrt(s);
                m[i] = k * a * d[i];
                m[i + 1] = k * b * d[i];
            }
        }
    if (r <= radii[0]) return values[0] + m[0] * (r - radii[0]);
    if (r >= radii[n - 1]) return values[n - 1] + m[n - 1] * (r - radii[n - 1]);
    int lo = 0, hi = n - 1;
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        if (radii[mid] <= r) lo = mid;
        else hi = mid;
    }
    const double h = radii[hi] - radii[lo], t = (r - radii[lo]) / h, t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * values[lo] + (t3 - 2 * t2 + t) * h * m[lo] + (-2 * t3 + 3 * t2) * values[hi] +
           (t3 - t2) * h * m[hi];
}

// A big-endian opcode list (DNG 1.4 section 6: the lists are big-endian whatever the file's order)
struct Ops {
    std::vector<uint8_t> b{0, 0, 0, 0};
    uint32_t count = 0;
    void u32(uint32_t x) {
        for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(x >> s));
    }
    void f64(double x) {
        const uint64_t u = std::bit_cast<uint64_t>(x);
        for (int s = 56; s >= 0; s -= 8) b.push_back(uint8_t(u >> s));
    }
    void head(uint32_t id, uint32_t size) {
        u32(id);
        u32(0x01030000);   // DNGSpecVersion 1.3
        u32(0);            // flags
        u32(size);
        ++count;
    }
    // WarpRectilinear (id 1): per plane kr0..kr3, kt0, kt1; then cx, cy
    void warp(const std::vector<std::vector<double>>& planes, double cx, double cy) {
        head(1, uint32_t(4 + 48 * planes.size() + 16));
        u32(uint32_t(planes.size()));
        for (const auto& p : planes)
            for (double x : p) f64(x);
        f64(cx);
        f64(cy);
    }
    // FixVignetteRadial (id 3): k0..k4, cx, cy
    void vignette(const std::vector<double>& k, double cx, double cy) {
        head(3, 56);
        for (double x : k) f64(x);
        f64(cx);
        f64(cy);
    }
    std::vector<uint8_t> list() const {
        std::vector<uint8_t> out = b;
        for (int i = 0; i < 4; ++i) out[i] = uint8_t(count >> (24 - 8 * i));
        return out;
    }
};

double poly(const std::vector<double>& k, double r) {   // kr0 + kr1 r^2 + kr2 r^4 + kr3 r^6
    const double r2 = r * r;
    return k[0] + r2 * (k[1] + r2 * (k[2] + r2 * k[3]));
}
double vig(const std::vector<double>& k, double r) {    // 1 + k0 r^2 + k1 r^4 + ... + k4 r^10
    double g = 1, p = 1;
    for (double x : k) p *= r * r, g += x * p;
    return g;
}

const std::vector<double> kRed{1.0004, -0.03, 0.001, 0, 0, 0}, kGreen{1, -0.03, 0.001, 0, 0, 0}, kBlue{0.9996, -0.03, 0.001, 0, 0, 0};
const std::vector<double> kVig{0.3, 0.05, 0, 0, 0};

// No throw, whatever the bytes
std::shared_ptr<const LensProfile> dng(const std::vector<uint8_t>& list, int flip = 0) {
    try {
        return dng_profile(list, flip);
    } catch (...) {
        CHECK(!"dng_profile threw");
        return nullptr;
    }
}
std::shared_ptr<const LensProfile> sony(const LensTags& t, bool all = false) {
    try {
        return all ? sony_profile_for_test(t, 0, true, true) : sony_profile(t);
    } catch (...) {
        CHECK(!"sony_profile threw");
        return nullptr;
    }
}

// plan 20b: the three makers' readers, no throw whatever the values
std::optional<LensProfile> olympus(const LensTags& t, CropRect crop, int w, int h, int flip) {
    try {
        return olympus_profile(t, crop, w, h, flip);
    } catch (...) {
        CHECK(!"olympus_profile threw");
        return std::nullopt;
    }
}
std::optional<LensProfile> panasonic(const LensTags& t) {
    try {
        return panasonic_profile(t, 0);
    } catch (...) {
        CHECK(!"panasonic_profile threw");
        return std::nullopt;
    }
}
std::optional<LensProfile> fuji(const LensTags& t, int crop_mode) {
    try {
        return fuji_profile(t, crop_mode, 0);
    } catch (...) {
        CHECK(!"fuji_profile threw");
        return std::nullopt;
    }
}

LensTags sony_tags() {
    LensTags t;
    t.sony_dist = {11, 0, -20, -45, -80, -120, -170, -230, -300, -380, -470, -570};
    t.sony_ca = {32};
    for (int i = 0; i < 16; ++i) t.sony_ca.push_back(int16_t(40 * i));    // red
    for (int i = 0; i < 16; ++i) t.sony_ca.push_back(int16_t(-25 * i));   // blue
    t.sony_vig = {16};
    for (int i = 0; i < 16; ++i) t.sony_vig.push_back(int16_t(-10 * i * i));   // a gentle fall: the end tangent stays above 0 to 1.6
    t.sony_vig_set = 2, t.sony_ca_set = 2, t.sony_dist_set = 0;
    return t;
}

}  // namespace

int main() {
    {   // radial_spektralab
        Radial f{{0, 0.25, 0.5, 1}, {1, 1.01, 1.02, 0.99}};
        double worst = 0;
        for (int i = -20; i <= 260; ++i) {
            const double x = i / 200.0;
            worst = std::max(worst, std::abs(f.at(x) - spektralab_at(f.r, f.v, x)));
        }
        std::printf("radial_spektralab: max |engine - SpektraLab| = %.3e\n", worst);
        CHECK(worst <= 1e-12);
        // beyond the ends: the end's tangent line (the end secants here: 0.04 at 0, -0.06 at 1)
        CHECK_NEAR(f.at(-0.1), 1 + 0.04 * -0.1, 1e-12);
        CHECK_NEAR(f.at(1.3), 0.99 + -0.06 * 0.3, 1e-12);
        // monotone pieces do not overshoot: rising on [0, 0.5] within [1, 1.02], falling on [0.5, 1] within [0.99, 1.02]
        bool mono = true;
        for (int i = 0; i < 500; ++i) {
            const double a = f.at(i / 1000.0), b = f.at((i + 1) / 1000.0);
            mono = mono && b >= a - 1e-15 && a >= 1 - 1e-15 && b <= 1.02 + 1e-15;
        }
        for (int i = 500; i < 1000; ++i) {
            const double a = f.at(i / 1000.0), b = f.at((i + 1) / 1000.0);
            mono = mono && b <= a + 1e-15 && b >= 0.99 - 1e-15 && a <= 1.02 + 1e-15;
        }
        CHECK(mono);
        const Radial s = Radial::sampled([](double x) { return 2 * x; });
        CHECK(s.r.size() == 65 && s.r.front() == 0 && s.r.back() == 1.6 && s.v.back() == 3.2);
        // plan 20 task 2 review: the cached tangents give the same bits as the per-call ones, and as SpektraLab
        CHECK(s.m.size() == 65 && f.m.empty());
        Radial c = f;
        c.cache_tangents();
        CHECK(c.m.size() == 4 && c == f);
        bool same = true;
        double worst_c = 0;
        for (int i = -20; i <= 260; ++i) {
            const double x = i / 200.0;
            same = same && c.at(x) == f.at(x);
            worst_c = std::max(worst_c, std::abs(c.at(x) - spektralab_at(f.r, f.v, x)));
        }
        std::printf("radial_spektralab: cached tangents, max |engine - SpektraLab| = %.3e\n", worst_c);
        CHECK(same && worst_c <= 1e-12);
    }
    {   // lens_cb_bad (plan 20 task 2 review): exif_cb's lens branch on malformed entries; each leaves no profile, nothing crashes
        const auto le = [](const std::vector<int16_t>& v) {   // little-endian bytes of v
            std::vector<uint8_t> b;
            for (int16_t x : v) b.push_back(uint8_t(x & 0xFF)), b.push_back(uint8_t(uint16_t(x) >> 8));
            return b;
        };
        const std::vector<int16_t> dist = sony_tags().sony_dist;   // 11 knots: a profile when read whole
        const std::vector<uint8_t> bytes = le(dist);
        LensTags ok;
        lens_cb_for_test(ok, 0x7037, 3, int(dist.size()), 0x4949, bytes);
        CHECK(ok.sony_dist == dist && sony(ok) != nullptr);   // the hook reads a good entry
        std::vector<int16_t> big(2049, 3);                     // oversized: 2049 SHORTs = 4098 bytes > 4096
        big[0] = 16;
        LensTags t1;
        lens_cb_for_test(t1, 0x7037, 3, int(big.size()), 0x4949, le(big));
        CHECK(t1.sony_dist.empty() && sony(t1) == nullptr);
        LensTags t2;                                           // wrong type: LONG (4)
        lens_cb_for_test(t2, 0x7037, 4, int(dist.size()), 0x4949, bytes);
        CHECK(t2.sony_dist.empty() && sony(t2) == nullptr);
        LensTags t3;                                           // short read: the stream ends 3 bytes early
        lens_cb_for_test(t3, 0x7037, 3, int(dist.size()), 0x4949, std::span<const uint8_t>(bytes.data(), bytes.size() - 3));
        CHECK(t3.sony_dist.empty() && sony(t3) == nullptr);
        LensTags t4;                                           // duplicate: a bad first entry (n = 40) wins over a good second
        std::vector<int16_t> bad = dist;
        bad[0] = 40;
        lens_cb_for_test(t4, 0x7037, 3, int(bad.size()), 0x4949, le(bad));
        lens_cb_for_test(t4, 0x7037, 3, int(dist.size()), 0x4949, bytes);
        CHECK(t4.sony_dist == bad && sony(t4) == nullptr);
        LensTags t5;                                           // a zero or negative count, an empty stream
        lens_cb_for_test(t5, 0x7037, 3, 0, 0x4949, bytes);
        lens_cb_for_test(t5, 0x7037, 3, -1, 0x4949, bytes);
        lens_cb_for_test(t5, 0x7036, 3, 1, 0x4949, {});
        CHECK(t5.sony_dist.empty() && !t5.sony_dist_set && sony(t5) == nullptr);
    }
    {   // sony_parse
        const LensTags t = sony_tags();
        const auto p = sony(t);
        CHECK(p != nullptr);
        if (p) {
            CHECK(p->source == LensSource::SonyEmbedded);
            CHECK(p->centre == (Vec2{0.5, 0.5}));
            CHECK(p->distortion.has_value());
            if (p->distortion) {
                CHECK(p->distortion->r.size() == 11);
                for (int i = 0; i <= 10; ++i) CHECK_NEAR(p->distortion->at(i / 10.0), 1 + t.sony_dist[1 + i] / 16384.0, 1e-12);
            }
            CHECK(!p->red && !p->blue && !p->vignetting);   // kSonyCaVerified, kSonyVignettingVerified are false
            CHECK(p->gain_at_source);
        }
        const auto q = sony(t, true);
        CHECK(q && q->red && q->blue && q->vignetting && q->distortion);
        if (q && q->red && q->blue && q->vignetting) {
            CHECK(q->red->r.size() == 16 && q->blue->r.size() == 16 && q->vignetting->r.size() == 16);
            for (int i = 0; i < 16; ++i) {
                CHECK_NEAR(q->red->at(i / 15.0), 1 + t.sony_ca[1 + i] / 2097152.0, 1e-12);
                CHECK_NEAR(q->blue->at(i / 15.0), 1 + t.sony_ca[17 + i] / 2097152.0, 1e-12);
                CHECK_NEAR(q->vignetting->at(i / 15.0), std::pow(2.0, 0.5 * t.sony_vig[1 + i] / 8192.0), 1e-12);
            }
        }
        const auto h = sony_profile_for_test(t, 0.5, false, false);   // hypothesis B (darktable): knot i at (i + 0.5) / (n - 1)
        CHECK(h && h->distortion && !h->red && !h->vignetting);
        if (h && h->distortion) CHECK_NEAR(h->distortion->r[3], 3.5 / 10, 1e-15);
    }
    {   // sony_all_zero
        LensTags t;
        t.sony_dist.assign(12, 0), t.sony_dist[0] = 11;
        t.sony_ca.assign(33, 0), t.sony_ca[0] = 32;
        t.sony_vig.assign(17, 0), t.sony_vig[0] = 16;
        CHECK(sony(t) == nullptr && sony(t, true) == nullptr);
        CHECK(sony(LensTags{}) == nullptr);
    }
    {   // dng_parse: FixVignetteRadial then WarpRectilinear (3 planes)
        Ops o;
        o.vignette(kVig, 0.48, 0.52);
        o.warp({kRed, kGreen, kBlue}, 0.48, 0.52);
        const auto p = dng(o.list());
        CHECK(p && p->distortion && p->red && p->blue && p->vignetting);
        if (p && p->distortion && p->red && p->blue && p->vignetting) {
            CHECK(p->source == LensSource::DngOpcodes);
            CHECK(p->centre == (Vec2{0.48, 0.52}));
            CHECK(p->gain_at_source);   // the gain came first: the source's radius
            CHECK(p->distortion->r.size() == 65 && p->distortion->r.back() == 1.6);
            double worst_mid = 0;
            for (size_t i = 0; i < p->distortion->r.size(); ++i) {
                const double r = p->distortion->r[i];
                CHECK_NEAR(p->distortion->at(r), poly(kGreen, r), 1e-12);
                CHECK_NEAR(p->red->at(r), poly(kRed, r) / poly(kGreen, r), 1e-9);
                CHECK_NEAR(p->blue->at(r), poly(kBlue, r) / poly(kGreen, r), 1e-9);
                CHECK_NEAR(p->vignetting->at(r), vig(kVig, r), 1e-12);
                if (i + 1 < p->distortion->r.size()) {
                    const double m = (r + p->distortion->r[i + 1]) / 2;
                    worst_mid = std::max(worst_mid, std::abs(p->distortion->at(m) - poly(kGreen, m)));
                }
            }
            std::printf("dng_parse: D between the knots, max |D - polynomial| = %.3e\n", worst_mid);
            CHECK(worst_mid <= 1e-5);
        }
        Ops w;   // the other order: the gain at the corrected radius
        w.warp({kRed, kGreen, kBlue}, 0.48, 0.52);
        w.vignette(kVig, 0.48, 0.52);
        const auto q = dng(w.list());
        CHECK(q && q->vignetting && !q->gain_at_source);
        Ops one;   // one plane: no red, no blue
        one.warp({kGreen}, 0.5, 0.5);
        const auto r = dng(one.list());
        CHECK(r && r->distortion && !r->red && !r->blue && !r->vignetting);
        Ops same;   // three equal planes: |C - 1| <= 1e-7 everywhere, no red, no blue
        same.warp({kGreen, kGreen, kGreen}, 0.5, 0.5);
        const auto s = dng(same.list());
        CHECK(s && s->distortion && !s->red && !s->blue);
        Ops vo;   // a gain alone: centred at its own (cx, cy)
        vo.vignette(kVig, 0.4, 0.6);
        const auto v = dng(vo.list());
        CHECK(v && v->vignetting && !v->distortion && v->centre == (Vec2{0.4, 0.6}));
        Ops tan;   // a tangential term is dropped, and said
        tan.warp({{1, -0.03, 0, 0, 0.001, 0}}, 0.5, 0.5);
        bool tangential = false;
        const auto tp = dng_profile(tan.list(), 0, tangential);
        CHECK(tp && tp->distortion && tangential);
        bool none = true;
        dng_profile(one.list(), 0, none);
        CHECK(!none);
    }
    {   // flip_centre (P20-R5's table): the stored frame's (0.3, 0.4) in the upright frame
        Ops o;
        o.warp({kGreen}, 0.3, 0.4);
        const auto list = o.list();
        const struct { int flip; Vec2 want; } cases[] = {{0, {0.3, 0.4}}, {3, {0.7, 0.6}}, {5, {0.4, 0.7}}, {6, {0.6, 0.3}}};
        for (const auto& c : cases) {
            const auto p = dng(list, c.flip);
            CHECK(p != nullptr);
            if (p) {
                CHECK_NEAR(p->centre[0], c.want[0], 1e-15);
                CHECK_NEAR(p->centre[1], c.want[1], 1e-15);
            }
        }
        // the mirrored flips follow upright(Preview): 1 mirrors the columns, 2 the rows, 4 swaps the axes
        CHECK(upright_share({0.25, 0.375}, 1) == (Vec2{0.75, 0.375}));
        CHECK(upright_share({0.25, 0.375}, 2) == (Vec2{0.25, 0.625}));
        CHECK(upright_share({0.25, 0.375}, 4) == (Vec2{0.375, 0.25}));
        CHECK(upright_share({0.25, 0.375}, 7) == (Vec2{0.625, 0.75}));
    }
    {   // bad_* (Review Focus 2): that component out, or no profile; nothing throws
        const LensTags good = sony_tags();
        LensTags t;
        t.sony_dist = {1, 5};   // bad_sony_one_knot
        CHECK(sony(t) == nullptr);
        t.sony_dist.assign(34, 3), t.sony_dist[0] = 33;   // bad_sony_33_knots
        CHECK(sony(t) == nullptr);
        t.sony_dist = {11, 1, 2, 3, 4, 5};   // bad_sony_short
        CHECK(sony(t) == nullptr);
        t.sony_dist = {3, 0, -16384, -100};   // bad_sony_not_positive: D = 0 at a knot
        CHECK(sony(t) == nullptr);
        t = good;   // bad_sony_ca_odd: 15 knots cannot be red's and blue's halves
        t.sony_ca.resize(16), t.sony_ca[0] = 15;
        const auto p = sony(t, true);
        CHECK(p && p->distortion && !p->red && !p->blue && p->vignetting);
        t = good;   // bad_sony_gain_end: a steep fall whose end tangent reaches 0 before 1.6 (P20-R3: above 0 over [0, 1.6])
        t.sony_vig = {16};
        for (int i = 0; i < 16; ++i) t.sony_vig.push_back(int16_t(-100 * i * i));
        const auto pg = sony(t, true);
        CHECK(pg && pg->distortion && pg->red && !pg->vignetting);
        t.sony_ca = {2, 5, 5};   // bad_sony_ca_two: CA needs at least 4
        const auto p2 = sony(t, true);
        CHECK(p2 && !p2->red && !p2->blue);

        CHECK(dng({}) == nullptr);              // bad_dng_empty
        CHECK(dng({0, 0, 1}) == nullptr);       // bad_dng_length_3
        Ops ok;
        ok.warp({kRed, kGreen, kBlue}, 0.5, 0.5);
        auto list = ok.list();
        list[3] = 65;                           // bad_dng_65_opcodes
        CHECK(dng(list) == nullptr);
        list[0] = list[1] = list[2] = list[3] = 0xFF;   // bad_dng_count_huge
        CHECK(dng(list) == nullptr);
        list = ok.list();
        list.resize(list.size() - 1);           // bad_dng_truncated: the size runs past the list
        CHECK(dng(list) == nullptr);
        Ops ov;                                 // bad_dng_size_huge: the second opcode's size (0xFFFFFFFF) stops the walk there
        ov.warp({kGreen}, 0.5, 0.5);
        ov.head(3, 0xFFFFFFFF);
        for (int i = 0; i < 7; ++i) ov.f64(0.1);
        const auto pv = dng(ov.list());
        CHECK(pv && pv->distortion && !pv->vignetting);
        Ops two;                                // bad_dng_two_planes
        two.warp({kGreen, kGreen}, 0.5, 0.5);
        CHECK(dng(two.list()) == nullptr);
        Ops hp;                                 // bad_dng_planes_huge: n = 0xFFFFFFFF
        hp.head(1, 4 + 48 + 16);
        hp.u32(0xFFFFFFFF);
        for (int i = 0; i < 8; ++i) hp.f64(0.5);
        CHECK(dng(hp.list()) == nullptr);
        Ops nan;                                // bad_dng_nan
        nan.warp({{1, std::numeric_limits<double>::quiet_NaN(), 0, 0, 0, 0}}, 0.5, 0.5);
        nan.vignette(kVig, 0.5, 0.5);
        const auto pn = dng(nan.list());
        CHECK(pn && !pn->distortion && pn->vignetting);
        Ops cx;                                 // bad_dng_centre: cx 1.5
        cx.warp({kGreen}, 1.5, 0.5);
        CHECK(dng(cx.list()) == nullptr);
        Ops neg;                                // bad_dng_gain_not_positive: V(1.6) < 0
        neg.vignette({-1, 0, 0, 0, 0}, 0.5, 0.5);
        CHECK(dng(neg.list()) == nullptr);
        // Plan 20 final review I1: finite but absurd coefficients (a damaged file) are "no profile", never inf or NaN input pixels
        for (const double big : {1e300, 1e30, 1e6, 10.0}) {
            Ops hw;                             // bad_dng_huge_coeff: WarpRectilinear kr0 or kr1, green, red, blue
            hw.warp({kGreen}, 0.5, 0.5);
            CHECK(dng(hw.list()) != nullptr);
            for (int which = 0; which < 2; ++which) {
                std::vector<double> k = kGreen;
                k[size_t(which)] = big;
                Ops w1;
                w1.warp({k}, 0.5, 0.5);
                CHECK(dng(w1.list()) == nullptr);
            }
            Ops w3;                             // a huge red plane only: the ratio is out of bounds, green stays
            std::vector<double> r = kRed;
            r[0] = big;
            w3.warp({r, kGreen, kBlue}, 0.5, 0.5);
            const auto p3 = dng(w3.list());
            CHECK(p3 && p3->distortion && !p3->red && p3->blue);
            Ops hv;                             // bad_dng_huge_vignette: FixVignetteRadial k0, k4
            hv.vignette({big, 0, 0, 0, 0}, 0.5, 0.5);
            CHECK(dng(hv.list()) == nullptr);
            Ops hv4;
            hv4.vignette({0, 0, 0, 0, -big}, 0.5, 0.5);
            CHECK(dng(hv4.list()) == nullptr);
        }
        Ops vk;                                 // the real values still pass: kVig gain 1.4 at the end
        vk.vignette(kVig, 0.5, 0.5);
        CHECK(dng(vk.list()) != nullptr);
        t = LensTags{};                         // bad_sony_huge: an int16 end value out of the bounds
        t.sony_dist = {3, 0, 30000, 30000};
        CHECK(sony(t) == nullptr);
        Ops small;                              // bad_dng_vignette_short: size 48 < 56
        small.head(3, 48);
        for (int i = 0; i < 6; ++i) small.f64(0.1);
        CHECK(dng(small.list()) == nullptr);
    }

    // ---- plan 20b task 2 (P20b-R4..R7): Olympus, Panasonic, Fujifilm, DNG OpcodeList2 ----
    {   // olympus_form: the E-M1 III sample's 0x150A, its crop {12, 12, 5184, 3888} in the frame 5240 x 3912 (LibRaw's margins 0)
        LensTags t;
        t.olympus_dist = {0.00701907, 0.00615245, -0.0027516, 0.989775};
        const auto p = olympus(t, {12, 12, 5184, 3888}, 5240, 3912, 0);
        CHECK(p && p->source == LensSource::Olympus && p->distortion && !p->vignetting && !p->red && !p->blue);
        if (p && p->distortion) {
            CHECK_NEAR(p->centre[0], 2604.0 / 5240, 1e-15);
            CHECK_NEAR(p->centre[1], 1956.0 / 3912, 1e-15);
            // the brief's 0.9907 is findings' 3240 / 3270.3; hypot(5184, 3888) / hypot(5240, 3912) = 6480 / 6539.21 = 0.990945
            CHECK_NEAR(p->radius, 6480 / std::hypot(5240.0, 3912.0), 1e-15);
            CHECK_NEAR(p->radius, 0.9909, 1e-4);
            const auto D = [](double r) {
                const double rs2 = (r * 0.989775) * (r * 0.989775);
                return 0.989775 * (1 + rs2 * (0.00701907 + rs2 * (0.00615245 + rs2 * -0.0027516)));
            };
            double knots = 0, between = 0;
            for (double r : p->distortion->r) knots = std::max(knots, std::abs(p->distortion->at(r) - D(r)));
            for (int i = 0; i <= 1600; ++i) between = std::max(between, std::abs(p->distortion->at(i / 1000.0) - D(i / 1000.0)));
            std::printf("olympus_form: radius %.6f, |D - formula| knots %.3e, every 0.001 %.3e\n", p->radius, knots, between);
            CHECK(knots <= 1e-9);
            // between the 65 samples (as a DNG warp's, plan 20): the monotone cubic, measured 1.413e-05 (debug, 2026-12-14; 0.05 px at the
            // corner of the 3270 px half-diagonal); limit about 1.5 x
            CHECK(between <= 2e-5);
        }
        const auto q = olympus(t, {12, 12, 5184, 3888}, 5240, 3912, 6);   // flip 6: the stored share turned upright
        CHECK(q && q->centre == upright_share({2604.0 / 5240, 1956.0 / 3912}, 6) && q->radius == p->radius);
    }
    {   // panasonic_form: the DC-S5 sample's 0x0119
        LensTags t;
        t.pana_dist = {-31563, -7736, 27, 29, -596, -1154, 518, -16639, -1052, 102, 344, 526, 3605, 602, 14339, 13677};
        const double a = t.pana_dist[8] / 32768.0, b = t.pana_dist[4] / 32768.0, c = t.pana_dist[11] / 32768.0;
        CHECK_NEAR(a, -0.0321045, 1e-7);
        CHECK_NEAR(b, -0.0181885, 1e-7);
        CHECK_NEAR(c, 0.0160522, 1e-7);
        const auto p = panasonic(t);
        CHECK(p && p->source == LensSource::Panasonic && p->distortion && !p->vignetting && !p->red && p->centre == (Vec2{0.5, 0.5}) &&
              p->radius == 0);
        if (p && p->distortion) {
            double worst = 0;   // Newton's Rd = D(Ru) Ru gives Ru back
            for (double ru : p->distortion->r) {
                const double rd = p->distortion->at(ru) * ru;
                worst = std::max(worst, std::abs(rd + a * rd * rd * rd + b * std::pow(rd, 5) + c * std::pow(rd, 7) - ru));
            }
            std::printf("panasonic_form: D(0.85) %.6f, |Ru(Rd) - Ru| %.3e\n", p->distortion->at(0.85), worst);
            CHECK(worst <= 1e-12);
            CHECK_NEAR(p->distortion->at(0.85), 1.0288, 0.0005);
            CHECK(p->distortion->at(0) == 1);
        }
        t.pana_dist[7] = 0;
        CHECK(!panasonic(t));
    }
    const std::vector<double> knots9{0.353521, 0.5, 0.612676, 0.707042, 0.790845, 0.866197, 0.935211, 1, 1.06056};
    const auto fuji_tags = [&] {   // the X-T5 sample's 0xF00B, 0xF00F, 0xF010 (findings §1)
        LensTags t;
        t.fuji_dist = {515.889};
        t.fuji_dist.insert(t.fuji_dist.end(), knots9.begin(), knots9.end());
        for (double v : {-0.772568, -1.67043, -2.57953, -3.49666, -4.48286, -5.54776, -6.70905, -8.00845, -9.30786}) t.fuji_dist.push_back(v);
        t.fuji_ca = {515.889};
        t.fuji_ca.insert(t.fuji_ca.end(), knots9.begin(), knots9.end());
        for (double v : {0.000793457, 0.000701904, 0.000640869, 0.000610352, 0.000579834, 0.000610352, 0.000671387, 0.000823975, 0.000823975,
                         0.000305176, 0.000549316, 0.000701904, 0.000854492, 0.000915527, 0.00088501, 0.000701904, 0.000579834, 0.000579834, 515.889})
            t.fuji_ca.push_back(v);
        t.fuji_vig = {515.889};
        t.fuji_vig.insert(t.fuji_vig.end(), knots9.begin(), knots9.end());
        for (double v : {94.9023, 90.6191, 87.0747, 84.3145, 81.5933, 79.6265, 77.2827, 74.9082, 74.9082}) t.fuji_vig.push_back(v);
        return t;
    };
    {   // fuji_form
        const LensTags t = fuji_tags();
        for (int k = 1; k <= 9; ++k) CHECK_NEAR(knots9[size_t(k - 1)], std::sqrt(k / 8.0), 5e-4);   // the file's values: within 3.1e-4
        for (const int mode : {0, 2}) {
            const double f = mode == 2 ? 1.25 : 1;
            const auto p = fuji(t, mode);
            CHECK(p && p->source == LensSource::Fujifilm && p->distortion && p->vignetting && p->gain_at_source && p->radius == 0 &&
                  p->centre == (Vec2{0.5, 0.5}));
            if (!(p && p->distortion && p->vignetting)) continue;
            CHECK(p->distortion->r.size() == 10 && p->distortion->r[0] == 0 && p->distortion->v[0] == 1);
            CHECK(p->vignetting->r.size() == 10 && p->vignetting->r[0] == 0 && p->vignetting->v[0] == 1);
            for (size_t i = 0; i < 9; ++i) {
                const double d = 1 + t.fuji_dist[10 + i] / 100;
                CHECK(p->distortion->v[i + 1] == d);
                CHECK(p->distortion->r[i + 1] == knots9[i] * f / d);   // the corrected radius rs / D
                CHECK(p->vignetting->r[i + 1] == knots9[i] * f);       // the gain at the source radius
                CHECK(p->vignetting->v[i + 1] == 100 / t.fuji_vig[10 + i]);
            }
        }
        LensTags o;   // the 23/31/23 layout (X-Trans I/II/III, darktable's): 11 knots, the first 0; CA has no knot 0
        o.fuji_dist = {1}, o.fuji_ca = {1}, o.fuji_vig = {1};
        for (int i = 0; i <= 10; ++i) o.fuji_dist.push_back(i / 10.0), o.fuji_vig.push_back(i / 10.0);
        for (int i = 0; i <= 10; ++i) o.fuji_dist.push_back(-0.5 * i), o.fuji_vig.push_back(100 - 2 * i);
        for (int i = 1; i <= 10; ++i) o.fuji_ca.push_back(i / 10.0);
        for (int i = 0; i < 20; ++i) o.fuji_ca.push_back(1e-4);
        CHECK(o.fuji_dist.size() == 23 && o.fuji_ca.size() == 31 && o.fuji_vig.size() == 23);
        const auto q = fuji(o, 0);
        CHECK(q && q->distortion && q->vignetting && q->distortion->r.size() == 11 && q->vignetting->r.size() == 11);
        if (q && q->distortion && q->vignetting) {
            CHECK(q->distortion->r[0] == 0 && q->distortion->v[0] == 1 && q->vignetting->v[0] == 1);
            for (int i = 1; i <= 10; ++i) {
                CHECK(q->distortion->v[size_t(i)] == 1 + -0.5 * i / 100);
                CHECK(q->distortion->r[size_t(i)] == (i / 10.0) / (1 + -0.5 * i / 100));
                CHECK(q->vignetting->v[size_t(i)] == 100.0 / (100 - 2 * i));
            }
        }
        o.fuji_ca[3] = 0.31;   // a CA knot that disagrees: no profile (darktable)
        CHECK(!fuji(o, 0));
    }
    {   // ca_unverified: the flags are false, so the tags' CA is read but not in the profile
        CHECK(!kOlympusCaVerified && !kFujiCaVerified);
        LensTags t = fuji_tags();
        t.olympus_dist = {0.00701907, 0.00615245, -0.0027516, 0.989775};
        t.olympus_ca = {-0.000177847, 1.24795e-05, 9.19751e-05, 0.000369685, -0.000198269, -0.00017192};
        const auto o = olympus(t, {}, 5240, 3912, 0), f = fuji(t, 0);
        CHECK(o && !o->red && !o->blue && f && !f->red && !f->blue);
    }
    {   // olympus_bad (Review Focus 2): the count, NaN, inf, 0; a crop outside the frame gives the frame's centre and radius 0
        const std::vector<double> good{0.00701907, 0.00615245, -0.0027516, 0.989775};
        LensTags t;
        t.olympus_dist = {0.007, 0.006, -0.003};
        CHECK(!olympus(t, {}, 100, 100, 0));
        for (const double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 0.0, 1e30}) {
            t.olympus_dist = good;
            t.olympus_dist[3] = bad;
            CHECK(!olympus(t, {}, 100, 100, 0));
        }
        t.olympus_dist = good;
        for (const CropRect c : {CropRect{12, 12, 5300, 3888}, CropRect{-1, 12, 5184, 3888}, CropRect{12, 30, 5184, 3888}, CropRect{12, 12, 0, 3888},
                                 CropRect{}}) {
            const auto p = olympus(t, c, 5240, 3912, 0);
            CHECK(p && p->centre == (Vec2{0.5, 0.5}) && p->radius == 0);
        }
        CHECK(olympus(t, {12, 12, 5184, 3888}, 0, 0, 0) && olympus(t, {12, 12, 5184, 3888}, 0, 0, 0)->radius == 0);
        // the tag: a wrong type or count is not captured; the first wins; a short read leaves nothing
        const auto floats = [](std::vector<float> v) {
            std::vector<uint8_t> b;
            for (float x : v)
                for (int i = 0; i < 4; ++i) b.push_back(uint8_t(std::bit_cast<uint32_t>(x) >> (8 * i)));
            return b;
        };
        const auto bytes = floats({0.00701907f, 0.00615245f, -0.0027516f, 0.989775f});
        LensTags k;
        lens_tag_for_test(k, 0x2040150A, 11, 3, 0x4949, bytes, true);   // count 3
        lens_tag_for_test(k, 0x2040150A, 4, 4, 0x4949, bytes, true);     // LONG
        lens_tag_for_test(k, 0x2040150A, 11, 4, 0x4949, std::span(bytes).first(10), true);   // short read
        lens_tag_for_test(k, 0x2040150A, 11, 4, 0x4949, bytes, false);   // through exif_cb: not this tag
        CHECK(k.olympus_dist.empty());
        lens_tag_for_test(k, 0x2040150A, 11, 4, 0x4949, bytes, true);
        lens_tag_for_test(k, 0x2040150A, 11, 4, 0x4949, floats({1, 1, 1, 1}), true);   // the second is ignored
        CHECK(k.olympus_dist.size() == 4 && k.olympus_dist[3] == double(0.989775f) && olympus(k, {}, 100, 100, 0));
        lens_tag_for_test(k, 0x2040150C, 11, 6, 0x4949, floats({1, 2, 3, 4, 5, 6}), true);
        CHECK(k.olympus_ca.size() == 6 && k.olympus_ca[5] == 6);
        LensTags n;
        lens_tag_for_test(n, 0x2040150A, 11, 4, 0x4949, floats({0.007f, std::numeric_limits<float>::quiet_NaN(), 0, 0.99f}), true);
        CHECK(n.olympus_dist.size() == 4 && !olympus(n, {}, 100, 100, 0));
    }
    {   // panasonic_bad: the count, the switch, Newton that cannot go on (dRu/dRd <= 0), the tag's type and count
        LensTags t;
        t.pana_dist = {-31563, -7736, 27, 29, -596, -1154, 518, -16639, -1052, 102, 344, 526, 3605, 602, 14339, 13677};
        const auto good = t.pana_dist;
        t.pana_dist.pop_back();
        CHECK(!panasonic(t));
        t.pana_dist = good;
        t.pana_dist[7] = 2;   // & 0xF != 1
        CHECK(!panasonic(t));
        t.pana_dist[7] = 0x11;   // & 0xF == 1: on
        CHECK(panasonic(t));
        t.pana_dist = good;
        t.pana_dist[8] = -32768;   // a = -1: Ru = Rd - Rd^3 + ... turns back below 1.6
        CHECK(!panasonic(t));
        t.pana_dist = good;
        t.pana_dist[11] = -32768;   // c = -1: turns back too
        CHECK(!panasonic(t));
        std::vector<uint8_t> b;
        for (int v : good) b.push_back(uint8_t(v & 0xFF)), b.push_back(uint8_t((v >> 8) & 0xFF));
        LensTags k;
        lens_tag_for_test(k, 0x30119, 7, 30, 0x4949, b, false);   // 30 bytes
        lens_tag_for_test(k, 0x30119, 4, 8, 0x4949, b, false);    // LONG
        lens_tag_for_test(k, 0x30119, 7, 32, 0x4949, b, true);    // through makernotes_cb: not this tag
        lens_tag_for_test(k, 0x0119 | 1 << 20, 7, 32, 0x4949, b, false);   // an ordinary TIFF IFD's 0x0119 (not a Panasonic RAW)
        CHECK(k.pana_dist.empty());
        lens_tag_for_test(k, 0x30119, 7, 32, 0x4949, b, false);
        CHECK(k.pana_dist == good && panasonic(k));
        LensTags s;
        lens_tag_for_test(s, 0x30119, 8, 16, 0x4949, b, false);   // 16 SSHORT
        CHECK(s.pana_dist == good);
    }
    {   // fuji_bad: the counts, NaN (a 0 denominator), knots that do not grow, corrected knots that do not grow, a 0 vignetting value
        const LensTags good = fuji_tags();
        LensTags t = good;
        t.fuji_dist.pop_back();
        CHECK(!fuji(t, 0));
        t = good;
        t.fuji_ca.pop_back();
        CHECK(!fuji(t, 0));
        t = good;
        t.fuji_dist[12] = std::numeric_limits<double>::quiet_NaN();
        CHECK(!fuji(t, 0));
        t = good;   // knot 3 and 4 swapped in all three
        for (auto* v : {&t.fuji_dist, &t.fuji_ca, &t.fuji_vig}) std::swap((*v)[3], (*v)[4]);
        CHECK(!fuji(t, 0));
        t = good;   // D grows faster than the radius: rs / D falls at the last knot
        t.fuji_dist[18] = 60;
        CHECK(!fuji(t, 0));
        t = good;
        t.fuji_vig[14] = 0;   // a gain of 100 / 0: the vignetting is left out, the distortion stays
        const auto p = fuji(t, 0);
        CHECK(p && p->distortion && !p->vignetting);
        // the tag: SRATIONAL only; a 0 denominator reads NaN; at most 4096 bytes
        std::vector<uint8_t> b;
        const auto put = [&](int32_t x) {
            for (int i = 0; i < 4; ++i) b.push_back(uint8_t(uint32_t(x) >> (8 * i)));
        };
        put(-772568), put(1000000), put(5), put(0);
        LensTags k;
        lens_tag_for_test(k, 0xF00B | 2 << 20, 5, 2, 0x4949, b, false);   // RATIONAL
        lens_tag_for_test(k, 0xF00B | 2 << 20, 10, 513, 0x4949, b, false);   // 4104 bytes
        lens_tag_for_test(k, 0xF00B, 10, 2, 0x4949, b, false);   // the EXIF IFD (no IFD number): not FujiIFD's
        CHECK(k.fuji_dist.empty());
        lens_tag_for_test(k, 0xF00B | 2 << 20, 10, 2, 0x4949, b, false);
        CHECK(k.fuji_dist.size() == 2 && k.fuji_dist[0] == -0.772568 && std::isnan(k.fuji_dist[1]));
        lens_tag_for_test(k, 0xF010 | 3 << 20, 10, 1, 0x4949, b, false);
        lens_tag_for_test(k, 0xF00F | 3 << 20, 10, 1, 0x4949, b, false);
        CHECK(k.fuji_vig.size() == 1 && k.fuji_ca.size() == 1);
    }
    {   // dng_list2_vignette (P20b-R7): FixVignetteRadial and a GainMap in List 2, no List 3: the vignetting alone, at the source radius
        Ops l2;
        l2.vignette(kVig, 0.45, 0.55);
        l2.head(9, 8);   // GainMap (its parameters are not read)
        l2.u32(0), l2.u32(0);
        bool tangential = true;
        std::vector<std::string> ignored{"stale"};
        const auto list2 = l2.list();
        const auto p = dng_profile({}, list2, {}, 0, tangential, ignored);
        CHECK(p && p->vignetting && !p->distortion && !p->red && !p->blue && p->gain_at_source && !tangential);
        if (p && p->vignetting) {
            CHECK(p->centre == (Vec2{0.45, 0.55}));
            for (double r : p->vignetting->r) CHECK_NEAR(p->vignetting->at(r), vig(kVig, r), 1e-12);
        }
        CHECK((ignored == std::vector<std::string>{"list 2 id 9 (GainMap)"}));
        // List 3 has its own vignette: List 2's is not used (ignored); List 3's warp at another centre: List 2's is not used
        Ops l3;
        l3.vignette({0.1, 0, 0, 0, 0}, 0.5, 0.5);
        const auto list3 = l3.list();
        const auto q = dng_profile({}, list2, list3, 0, tangential, ignored);
        CHECK(q && q->vignetting);
        if (q && q->vignetting) CHECK_NEAR(q->vignetting->at(1), vig({0.1, 0, 0, 0, 0}, 1), 1e-12);
        CHECK((ignored == std::vector<std::string>{"list 2 id 3 (FixVignetteRadial)", "list 2 id 9 (GainMap)"}));
        Ops w3;
        w3.warp({kGreen}, 0.5, 0.5);
        const auto warp3 = w3.list();
        const auto r = dng_profile({}, list2, warp3, 0, tangential, ignored);
        CHECK(r && r->distortion && !r->vignetting && r->centre == (Vec2{0.5, 0.5}));
        CHECK(ignored.size() == 2 && ignored[0] == "list 2 id 3 (FixVignetteRadial)");
        Ops w2;   // the same centre: used, the gain at the source radius
        w2.vignette(kVig, 0.5, 0.5);
        const auto same = w2.list();
        const auto s = dng_profile({}, same, warp3, 6, tangential, ignored);
        CHECK(s && s->distortion && s->vignetting && s->gain_at_source && ignored.empty() && s->centre == (Vec2{0.5, 0.5}));
        Ops l1;   // List 1: warps, vignettes and gain maps are all ignored
        l1.warp({kGreen}, 0.5, 0.5);
        l1.vignette(kVig, 0.5, 0.5);
        l1.head(2, 0);   // WarpFisheye, empty
        const auto list1 = l1.list();
        const auto u = dng_profile(list1, {}, {}, 0, tangential, ignored);
        CHECK(!u);
        CHECK((ignored == std::vector<std::string>{"list 1 id 1 (WarpRectilinear)", "list 1 id 3 (FixVignetteRadial)", "list 1 id 2 (WarpFisheye)"}));
    }
    {   // dng_list2_bad: a List 2 cut inside its FixVignetteRadial, and one of 65 opcodes: no profile, nothing throws
        Ops l2;
        l2.vignette(kVig, 0.5, 0.5);
        std::vector<uint8_t> cut = l2.list();
        cut.resize(cut.size() - 9);
        bool tangential = false;
        std::vector<std::string> ignored;
        try {
            CHECK(dng_profile({}, cut, {}, 0, tangential, ignored) == nullptr && ignored.empty());
            Ops many;
            for (int i = 0; i < 65; ++i) many.vignette(kVig, 0.5, 0.5);
            CHECK(dng_profile({}, many.list(), {}, 0, tangential, ignored) == nullptr && ignored.empty());
            for (size_t n = 0; n < 24; ++n) dng_profile({}, std::span(l2.b).first(n), {}, 0, tangential, ignored);
        } catch (...) {
            CHECK(!"dng_profile threw");
        }
    }
    return check_result();
}
