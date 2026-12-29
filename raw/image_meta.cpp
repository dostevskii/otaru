#include "raw/image_meta.hpp"
#include "engine/neutral_curve.hpp"
#include "engine/parallel.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace otaru::raw {

const M3 kXyzToAp0{1.0498110175, 0.0, -9.74845e-05, -0.4959030231, 1.3733130458, 0.0982400361, 0.0, 0.0, 0.9912520182};
const M3 kCat02{0.7328, 0.4296, -0.1624, -0.7036, 1.6975, 0.0061, 0.003, 0.0136, 0.9834};
const M3 kBradford{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};

int flip_from_orientation(int orientation) {
    constexpr int kFlip[] = {0, 0, 1, 3, 2, 4, 6, 7, 5};
    return orientation >= 1 && orientation <= 8 ? kFlip[orientation] : 0;
}

namespace {

struct TagId {
    bool ifd0;
    uint16_t id;
};
// The EXIF allow-list (date, camera, lens, exposure). Everything else is dropped.
constexpr TagId kCopy[] = {
    {true, 0x010F}, {true, 0x0110},
    {false, 0x829A}, {false, 0x829D}, {false, 0x8822}, {false, 0x8827}, {false, 0x8830},
    {false, 0x8832}, {false, 0x9003}, {false, 0x9004}, {false, 0x9010}, {false, 0x9011},
    {false, 0x9012}, {false, 0x9204}, {false, 0x9205}, {false, 0x9207}, {false, 0x9208},
    {false, 0x9209}, {false, 0x920A}, {false, 0x9291}, {false, 0x9292}, {false, 0xA402},
    {false, 0xA403}, {false, 0xA405}, {false, 0xA406}, {false, 0xA432}, {false, 0xA433},
    {false, 0xA434}};

}  // namespace

size_t type_size(int type) {
    switch (type) {
    case 3: case 8: return 2;
    case 4: case 9: case 11: return 4;
    case 5: case 10: case 12: return 8;
    default: return 1;
    }
}

bool exif_allowed(bool ifd0, uint16_t id) {
    bool wanted = false;
    for (const TagId& k : kCopy) wanted = wanted || (k.ifd0 == ifd0 && k.id == id);
    return wanted;
}

bool held_tag(bool ifd0, uint16_t id) { return !ifd0 && (id == 0xA431 || id == 0xA435); }

void sort_by_allow_list(ExifTags& tags) {
    ExifTags out;
    for (const TagId& k : kCopy)
        for (ExifTag& t : tags)
            if (t.ifd0 == k.ifd0 && t.id == k.id) out.push_back(std::move(t));
    tags = std::move(out);
}

namespace {
struct SpanSource : detail::ByteSource {
    std::span<const uint8_t> b;
    explicit SpanSource(std::span<const uint8_t> s) : b(s) {}
    uint64_t size() const override { return b.size(); }
    void read(uint64_t off, size_t len, uint8_t* out) const override { if (len) std::memcpy(out, b.data() + off, len); }
};
}  // namespace

ExifBlock parse_exif(std::span<const uint8_t> b) { return parse_exif_from(SpanSource(b)); }

// Plan 17 final review I1: positioned, bounded reads (the header, each IFD's entry table, each wanted value of <= 4096 bytes) instead of
// the whole file; the same walk and the same bounds as the span version had.
ExifBlock parse_exif_from(const detail::ByteSource& s) {
    ExifBlock out;
    const uint64_t total = s.size();
    if (total < 8) return out;
    auto rd = [&](uint64_t off, size_t len) {
        std::vector<uint8_t> v(len);
        if (len) s.read(off, len, v.data());
        return v;
    };
    const std::vector<uint8_t> hd = rd(0, 8);
    const bool le = std::memcmp(hd.data(), "II*\0", 4) == 0;
    if (!le && std::memcmp(hd.data(), "MM\0*", 4) != 0) return out;
    auto u16 = [&](const uint8_t* p) -> uint32_t { return le ? p[0] | p[1] << 8 : p[0] << 8 | p[1]; };
    auto u32 = [&](const uint8_t* p) -> uint32_t { return le ? u16(p) | u16(p + 2) << 16 : u16(p) << 16 | u16(p + 2); };
    auto number = [&](uint16_t type, const uint8_t* p) -> uint32_t { return type == 3 ? u16(p) : type == 4 ? u32(p) : 0; };
    std::vector<uint32_t> seen;
    // f(tag, type, count, value size, value()) for each entry of the IFD at `at` whose value lies inside the file; value() reads the
    // first min(size, 4096) bytes (an inline value: the entry's 4 value bytes) and is called only for the tags that are used
    auto walk = [&](uint32_t at, auto&& f) {
        if (at == 0 || std::find(seen.begin(), seen.end(), at) != seen.end()) return;
        seen.push_back(at);
        if (uint64_t(at) + 2 > total) return;
        const uint32_t n = u16(rd(at, 2).data());
        const uint64_t fit = (total - at - 2) / 12;
        const std::vector<uint8_t> tab = rd(uint64_t(at) + 2, size_t(12 * std::min<uint64_t>(n, fit)));
        for (size_t i = 0; i + 12 <= tab.size(); i += 12) {
            const uint8_t* p = &tab[i];
            const uint16_t type = uint16_t(u16(p + 2));
            const uint32_t count = u32(p + 4);
            const uint64_t size = uint64_t(count) * type_size(type);
            const uint64_t off = size <= 4 ? 0 : u32(p + 8);
            if (size > 4 && off + size > total) continue;
            auto value = [&] { return size <= 4 ? std::vector<uint8_t>(p + 8, p + 12) : rd(off, size_t(std::min<uint64_t>(size, 4096))); };
            f(uint16_t(u16(p)), type, count, size_t(size), value);
        }
    };
    auto keep = [&](bool ifd0, uint16_t id, uint16_t type, uint32_t count, size_t size, auto&& value) {
        if (!exif_allowed(ifd0, id) || size > 4096) return;
        for (const ExifTag& t : out.tags)
            if (t.ifd0 == ifd0 && t.id == id) return;   // first occurrence wins
        const std::vector<uint8_t> v = value();
        out.tags.push_back({ifd0, id, type, count, std::vector<uint8_t>(v.begin(), v.begin() + long(size)), le});
    };
    // P30-R10: the two serial numbers of the EXIF IFD and every entry of the GPS IFD, apart from `tags`; first occurrence, <= 4096 bytes
    auto keep_held = [&](bool gps, bool ifd0, uint16_t id, uint16_t type, uint32_t count, size_t size, auto&& value) {
        if ((!gps && !held_tag(ifd0, id)) || size > 4096) return;
        for (const ExifTag& t : out.held)
            if (t.gps == gps && t.ifd0 == ifd0 && t.id == id) return;
        const std::vector<uint8_t> v = value();
        out.held.push_back({ifd0, id, type, count, std::vector<uint8_t>(v.begin(), v.begin() + long(size)), le, gps});
    };
    uint32_t exif_at = 0, interop_at = 0, gps_at = 0;
    walk(u32(&hd[4]), [&](uint16_t id, uint16_t type, uint32_t count, size_t size, auto&& value) {
        if (id == 0x0112) out.orientation = int(number(type, value().data()));
        if (id == 0x8769) exif_at = u32(value().data());   // a LONG or IFD pointer: always the 4 bytes of the entry's value
        if (id == 0x8825) gps_at = u32(value().data());
        keep(true, id, type, count, size, value);
    });
    walk(exif_at, [&](uint16_t id, uint16_t type, uint32_t count, size_t size, auto&& value) {
        if (id == 0xA001) out.colour_space = uint16_t(number(type, value().data()));
        if (id == 0xA005) interop_at = u32(value().data());
        keep(false, id, type, count, size, value);
        keep_held(false, false, id, type, count, size, value);
    });
    walk(interop_at, [&](uint16_t id, uint16_t, uint32_t, size_t size, auto&& value) {
        if (id == 0x0001 && size >= 3 && std::memcmp(value().data(), "R03", 3) == 0) out.interop_r03 = true;
    });
    walk(gps_at, [&](uint16_t id, uint16_t type, uint32_t count, size_t size, auto&& value) {
        keep_held(true, false, id, type, count, size, value);
    });
    sort_by_allow_list(out.tags);
    return out;
}

namespace {

using V3 = std::array<double, 3>;

M3 mul(const M3& a, const M3& b) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) r[size_t(3 * i + j)] += a[size_t(3 * i + k)] * b[size_t(3 * k + j)];
    return r;
}

V3 mul(const M3& a, const V3& v) {
    V3 r{};
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) r[size_t(i)] += a[size_t(3 * i + k)] * v[size_t(k)];
    return r;
}

M3 inverse(const M3& m) {
    const M3 c{m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
               m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
               m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    const double det = m[0] * c[0] + m[1] * c[3] + m[2] * c[6];
    M3 r{};
    for (int i = 0; i < 9; ++i) r[size_t(i)] = c[size_t(i)] / det;
    return r;
}

V3 xyz(std::array<double, 2> xy) { return {xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]}; }

// inv(cat) . diag(cat.dst / cat.src) . cat
M3 von_kries(const M3& cat, const V3& src, const V3& dst) {
    const V3 s = mul(cat, src), d = mul(cat, dst);
    const M3 diag{d[0] / s[0], 0, 0, 0, d[1] / s[1], 0, 0, 0, d[2] / s[2]};
    return mul(inverse(cat), mul(diag, cat));
}

// primaries + white (Y = 1) -> XYZ
M3 rgb_to_xyz(std::array<double, 2> r, std::array<double, 2> g, std::array<double, 2> b, std::array<double, 2> w) {
    const V3 c[3] = {xyz(r), xyz(g), xyz(b)};
    M3 p{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) p[size_t(3 * i + j)] = c[j][size_t(i)];
    const V3 s = mul(inverse(p), xyz(w));
    for (int i = 0; i < 9; ++i) p[size_t(i)] *= s[size_t(i % 3)];
    return p;
}

constexpr std::array<double, 2> kD65{0.3127, 0.3290}, kAcesWhite{0.32168, 0.33767};
const V3 kPcsD50{63190 / 65536.0, 1.0, 54061 / 65536.0};   // the ICC PCS illuminant as profiles store it (s15Fixed16)

[[noreturn]] void refuse(const char* why) { throw std::invalid_argument(std::string("unsupported colour profile: ") + why); }

using Curve = std::function<double(double)>;

// An ICC profile: big-endian, tags looked up in the tag table, every one read checked against the profile's size.
struct Icc {
    std::span<const uint8_t> b;
    uint32_t u16(size_t o) const { return b[o] << 8 | b[o + 1]; }
    uint32_t u32(size_t o) const { return u16(o) << 16 | u16(o + 2); }
    double s15(size_t o) const { return int32_t(u32(o)) / 65536.0; }
    bool is(size_t o, const char* sig) const { return std::memcmp(&b[o], sig, 4) == 0; }
    // the tag's bytes, empty when the profile has no such tag
    std::span<const uint8_t> tag(const char* sig) const {
        const uint64_t n = u32(128);
        if (132 + 12 * n > b.size()) refuse("malformed");
        for (size_t i = 0; i < n; ++i) {
            const size_t e = 132 + 12 * i;
            if (!is(e, sig)) continue;
            const uint64_t off = u32(e + 4), size = u32(e + 8);
            if (off + size > b.size()) refuse("malformed");
            return b.subspan(size_t(off), size_t(size));
        }
        return {};
    }
    V3 xyz_tag(const char* sig) const {
        const auto t = tag(sig);
        if (t.size() < 20 || std::memcmp(t.data(), "XYZ ", 4) != 0) refuse("malformed");
        const Icc x{t};
        return {x.s15(8), x.s15(12), x.s15(16)};
    }
    // tools/oracle/icc_decode.py curve(): curv (identity, gamma u8.8, table interpolated linearly), para types 0..4
    Curve trc(const char* sig) const {
        const auto t = tag(sig);
        const Icc c{t};
        if (t.size() >= 12 && c.is(0, "curv")) {
            const size_t n = c.u32(8);
            if (12 + 2 * uint64_t(n) > t.size()) refuse("malformed");
            if (n == 0) return [](double x) { return x; };
            if (n == 1) {
                const double g = c.u16(12) / 256.0;
                return [g](double x) { return std::pow(x, g); };
            }
            std::vector<double> v(n);
            for (size_t i = 0; i < n; ++i) v[i] = c.u16(12 + 2 * i) / 65535.0;
            return [v](double x) {
                const double p = std::clamp(x, 0.0, 1.0) * double(v.size() - 1);
                const size_t i = std::min(size_t(p), v.size() - 2);
                return v[i] + (p - double(i)) * (v[i + 1] - v[i]);
            };
        }
        if (t.size() >= 12 && c.is(0, "para")) {
            const uint32_t type = c.u16(8);
            constexpr size_t kCount[] = {1, 3, 4, 5, 7};
            if (type > 4 || t.size() < 12 + 4 * kCount[type]) refuse("malformed");
            double p[7] = {};
            for (size_t i = 0; i < kCount[type]; ++i) p[i] = c.s15(12 + 4 * i);
            const double g = p[0], a = p[1], bb = p[2], cc = p[3], d = p[4], e = p[5], f = p[6];
            if (g < 0 || ((type == 1 || type == 2) && a == 0)) refuse("malformed");   // inf / NaN codes (plan 17 final review M2)
            switch (type) {
            case 0: return [=](double x) { return std::pow(x, g); };
            case 1: return [=](double x) { return x >= -bb / a ? std::pow(std::max(a * x + bb, 0.0), g) : 0.0; };
            case 2: return [=](double x) { return x >= -bb / a ? std::pow(std::max(a * x + bb, 0.0), g) + cc : cc; };
            case 3: return [=](double x) { return x >= d ? std::pow(std::max(a * x + bb, 0.0), g) : cc * x; };
            default: return [=](double x) { return x >= d ? std::pow(std::max(a * x + bb, 0.0), g) + e : cc * x + f; };
            }
        }
        refuse("malformed");
    }
};

}  // namespace

InputTransform input_transform(std::span<const uint8_t> icc, int bits, uint16_t colour_space, bool interop_r03) {
    std::array<Curve, 3> trc;
    M3 to_xyz{1, 0, 0, 0, 1, 0, 0, 0, 1};   // linear RGB -> XYZ at the file's own white
    V3 white = xyz(kD65);
    bool gray = false;
    if (icc.empty()) {   // P17-R3 2 and 3: Adobe RGB (1998) or sRGB, their D65 primaries as they are
        if (colour_space == 2 || interop_r03) {
            to_xyz = rgb_to_xyz({0.64, 0.33}, {0.21, 0.71}, {0.15, 0.06}, kD65);
            trc.fill([](double x) { return std::pow(x, 563 / 256.0); });
        } else {
            to_xyz = rgb_to_xyz({0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, kD65);
            trc.fill([](double x) { return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4); });
        }
    } else {
        const Icc p{icc};
        if (icc.size() < 132 || !p.is(36, "acsp")) refuse("malformed");
        if (p.is(16, "CMYK")) refuse("CMYK");
        if (p.is(16, "Lab ") || p.is(20, "Lab ")) refuse("Lab");
        gray = p.is(16, "GRAY");
        if ((!gray && !p.is(16, "RGB ")) || !p.is(20, "XYZ ")) refuse("malformed");
        const bool matrix_trc = gray ? !p.tag("kTRC").empty()
                                     : std::ranges::none_of(std::array{"rXYZ", "gXYZ", "bXYZ", "rTRC", "gTRC", "bTRC"},
                                                            [&](const char* s) { return p.tag(s).empty(); });
        if (!matrix_trc) refuse(p.tag("A2B0").empty() ? "malformed" : "LUT-based");
        // A: PCS D50 -> the file's own white (P17-R3): inv(chad), else Bradford(D50 -> wtpt), else identity
        M3 a{1, 0, 0, 0, 1, 0, 0, 0, 1};
        if (const auto chad = p.tag("chad"); !chad.empty()) {
            if (chad.size() < 44 || std::memcmp(chad.data(), "sf32", 4) != 0) refuse("malformed");
            const Icc c{chad};
            M3 m;
            for (size_t i = 0; i < 9; ++i) m[i] = c.s15(8 + 4 * i);
            a = inverse(m);
        } else if (!p.tag("wtpt").empty()) {
            a = von_kries(kBradford, kPcsD50, p.xyz_tag("wtpt"));
        }
        white = mul(a, kPcsD50);
        if (gray) {
            trc.fill(p.trc("kTRC"));
        } else {
            const V3 r = p.xyz_tag("rXYZ"), g = p.xyz_tag("gXYZ"), b = p.xyz_tag("bXYZ");
            to_xyz = mul(a, M3{r[0], g[0], b[0], r[1], g[1], b[1], r[2], g[2], b[2]});
            trc = {p.trc("rTRC"), p.trc("gTRC"), p.trc("bTRC")};
        }
    }
    InputTransform t;
    t.bits = bits;
    const size_t n = size_t(1) << bits;
    for (size_t c = 0; c < 3; ++c) {
        t.lut[c].resize(n);
        for (size_t i = 0; i < n; ++i) {
            t.lut[c][i] = float(trc[c](double(i) / double(n - 1)));
            if (!std::isfinite(t.lut[c][i])) refuse("malformed");   // a curve that gives inf / NaN: refused (plan 17 final review M2)
        }
    }
    // Gray: R = G = B, a neutral at the file's white, which CAT02 takes to the ACES white: (v, v, v) stays (v, v, v)
    t.to_aces = gray ? M3{1, 0, 0, 0, 1, 0, 0, 0, 1} : mul(kXyzToAp0, mul(von_kries(kCat02, white, xyz(kAcesWhite)), to_xyz));
    const double s = white[0] + white[1] + white[2];
    // a zero white or a singular chad gives inf / NaN: refused, never silently wrong colour
    if (!(s > 0) || !std::ranges::all_of(t.to_aces, [](double v) { return std::isfinite(v); })) refuse("malformed");
    t.white_xy = icc.empty() ? kD65 : std::array<double, 2>{white[0] / s, white[1] / s};
    return t;
}

bool undo_tone(PictureTransform& t) {
    const auto linear = [](const std::vector<float>& lut) { return std::abs(lut[lut.size() / 2] - 0.5f) < 0.01f; };   // sRGB's is 0.22, gamma 1.8's 0.29
    if (std::ranges::all_of(t.lut, linear)) return false;
    for (std::vector<float>& lut : t.lut)
        for (float& v : lut) v = float(neutral::light(v));
    return true;
}

std::vector<float> to_aces(std::span<const uint16_t> codes, const InputTransform& t) {
    std::vector<float> out(codes.size());
    to_aces_into(codes, t, 0, codes.size() / 3, out.data(), 1);
    return out;
}

template <class T>
void to_aces_into(std::span<const T> codes, const PictureTransform& t, size_t first, size_t count, float* out, int threads) {
    const auto run = [&](size_t a, size_t b) {   // pixels [first + a, first + b) into out[a * 3, b * 3)
        for (size_t i = a; i < b; ++i) {
            const T* p = codes.data() + (first + i) * 3;
            for (int c = 0; c < 3; ++c) out[i * 3 + size_t(c)] = picture_value(t, p, c);
        }
    };
    parallel_chunks(count, threads, run);
}

template void to_aces_into<uint8_t>(std::span<const uint8_t>, const PictureTransform&, size_t, size_t, float*, int);
template void to_aces_into<uint16_t>(std::span<const uint16_t>, const PictureTransform&, size_t, size_t, float*, int);

}  // namespace otaru::raw
