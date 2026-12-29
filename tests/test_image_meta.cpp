// image_meta (plan 17 task 2): EXIF orientation, the EXIF block parser on the allow-list, ICC matrix/TRC to ACES2065-1.
// References independent of raw/image_meta.cpp: hand-made TIFF blocks and ICC profiles, hand-written pixel turns, the
// engine's colormath and baked colour-science matrices, the bundled ICC files (read only) and closed-form TRC formulas
// (tools/oracle/icc_decode.py curve()).
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "raw/image_meta.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <span>
#include <utility>
#include <stdexcept>
#include <string>
#include <vector>

using namespace otaru::raw;
using otaru::Mat3;
using otaru::Vec3;
using Bytes = std::vector<uint8_t>;

namespace {

// ---- TIFF/EXIF blocks -------------------------------------------------------------------------------------------------

struct Tiff {
    bool le;
    Bytes b;
    size_t data = 1024;   // out-of-line values go here
    Tiff(bool little, size_t size) : le(little), b(size, 0) {
        const char* h = le ? "II*\0" : "MM\0*";
        std::memcpy(b.data(), h, 4);
        u32(4, 8);
    }
    void u16(size_t o, uint32_t v) {
        if (le) b[o] = uint8_t(v), b[o + 1] = uint8_t(v >> 8);
        else b[o] = uint8_t(v >> 8), b[o + 1] = uint8_t(v);
    }
    void u32(size_t o, uint32_t v) {
        if (le) u16(o, v & 0xFFFF), u16(o + 2, v >> 16);
        else u16(o, v >> 16), u16(o + 2, v & 0xFFFF);
    }
    Bytes s16(uint32_t v) const { return le ? Bytes{uint8_t(v), uint8_t(v >> 8)} : Bytes{uint8_t(v >> 8), uint8_t(v)}; }
    Bytes s32(uint32_t v) const {
        return le ? Bytes{uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}
                  : Bytes{uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    }
    struct E {
        uint16_t tag, type;
        uint32_t count;
        Bytes value;   // in the block's byte order
    };
    void ifd(size_t at, const std::vector<E>& es) {
        u16(at, uint32_t(es.size()));
        for (size_t i = 0; i < es.size(); ++i) {
            const size_t e = at + 2 + 12 * i;
            u16(e, es[i].tag), u16(e + 2, es[i].type), u32(e + 4, es[i].count);
            if (es[i].value.size() <= 4) {
                std::copy(es[i].value.begin(), es[i].value.end(), b.begin() + long(e + 8));
            } else {
                u32(e + 8, uint32_t(data));
                std::copy(es[i].value.begin(), es[i].value.end(), b.begin() + long(data));
                data += (es[i].value.size() + 1) & ~size_t(1);
            }
        }
        u32(at + 2 + 12 * es.size(), 0);
    }
    // the entry of `tag` in the IFD at `at`
    size_t entry(size_t at, uint16_t tag) const {
        const size_t n = le ? b[at] | b[at + 1] << 8 : b[at] << 8 | b[at + 1];
        for (size_t i = 0; i < n; ++i) {
            const size_t e = at + 2 + 12 * i;
            if ((le ? b[e] | b[e + 1] << 8 : b[e] << 8 | b[e + 1]) == tag) return e;
        }
        return 0;
    }
};

Bytes ascii(const std::string& s) {
    Bytes v(s.begin(), s.end());
    v.push_back(0);
    return v;
}

struct Want {
    bool ifd0;
    uint16_t id, type;
    uint32_t count;
    Bytes raw;
};

// IFD0 at 8 (Make, Model, Orientation 6, ExifIFD -> 200, GPS -> 600), ExifIFD at 200, Interop at 400 ("R03"), GPS at 600
// (holding FNumber 0x829D as a trap: GPS must never be read). Returns the block and the allow-listed tags expected, kCopy order.
std::pair<Tiff, std::vector<Want>> make_block(bool le, const std::string& lens = "Lens 50mm") {
    Tiff t(le, 1024 + 8192);
    const Bytes make = ascii("TestCam"), model = ascii("X1"), date = ascii("2026:12:05 10:00:00"), lens_b = ascii(lens);
    Bytes exposure = t.s32(1);
    for (uint8_t c : t.s32(80)) exposure.push_back(c);
    t.ifd(8, {{0x010F, 2, uint32_t(make.size()), make},
              {0x0110, 2, uint32_t(model.size()), model},
              {0x0112, 3, 1, t.s16(6)},
              {0x8769, 4, 1, t.s32(200)},
              {0x8825, 4, 1, t.s32(600)}});
    t.ifd(200, {{0x829A, 5, 1, exposure},
                {0x8827, 3, 1, t.s16(400)},
                {0x9003, 2, uint32_t(date.size()), date},
                {0x927C, 7, 10, Bytes(10, 0xAB)},
                {0xA001, 3, 1, t.s16(0xFFFF)},
                {0xA005, 4, 1, t.s32(400)},
                {0xA431, 2, 9, ascii("SN123456")},
                {0xA434, 2, uint32_t(lens_b.size()), lens_b}});
    t.ifd(400, {{0x0001, 2, 4, ascii("R03")}});
    t.ifd(600, {{0x0001, 2, 2, ascii("N")}, {0x829D, 5, 1, exposure}});
    return {t, {{true, 0x010F, 2, uint32_t(make.size()), make},
                {true, 0x0110, 2, uint32_t(model.size()), model},
                {false, 0x829A, 5, 1, exposure},
                {false, 0x8827, 3, 1, t.s16(400)},
                {false, 0x9003, 2, uint32_t(date.size()), date},
                {false, 0xA434, 2, uint32_t(lens_b.size()), lens_b}}};
}

bool same(const ExifTag& t, const Want& w, bool le) {
    return t.ifd0 == w.ifd0 && t.id == w.id && t.type == w.type && t.count == w.count && t.raw == w.raw && t.little_endian == le;
}

bool tags_are(const ExifTags& got, const std::vector<Want>& want, bool le) {
    if (got.size() != want.size()) return false;
    for (size_t i = 0; i < got.size(); ++i)
        if (!same(got[i], want[i], le)) return false;
    return true;
}

// Every tag got is one of want with the same bytes (what was read before a fault, nothing else).
bool subset(const ExifTags& got, const std::vector<Want>& want, bool le) {
    for (const ExifTag& t : got)
        if (std::none_of(want.begin(), want.end(), [&](const Want& w) { return same(t, w, le); })) return false;
    return true;
}

std::vector<Want> without(std::vector<Want> w, uint16_t id) {
    std::erase_if(w, [&](const Want& x) { return x.id == id; });
    return w;
}

// ---- ICC profiles -----------------------------------------------------------------------------------------------------

void be16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
void be32(Bytes& b, uint32_t v) { be16(b, v >> 16), be16(b, v & 0xFFFF); }
void s15(Bytes& b, double v) { be32(b, uint32_t(int32_t(std::lround(v * 65536.0)))); }
double q(double v) { return std::lround(v * 65536.0) / 65536.0; }   // the s15Fixed16 value a profile holds
void sig(Bytes& b, const char* s) { b.insert(b.end(), s, s + 4); }

Bytes xyz_tag(double x, double y, double z) {
    Bytes t;
    sig(t, "XYZ "), be32(t, 0), s15(t, x), s15(t, y), s15(t, z);
    return t;
}
Bytes curv_tag(const std::vector<uint16_t>& v) {
    Bytes t;
    sig(t, "curv"), be32(t, 0), be32(t, uint32_t(v.size()));
    for (uint16_t x : v) be16(t, x);
    return t;
}
Bytes para_tag(int type, const std::vector<double>& p) {
    Bytes t;
    sig(t, "para"), be32(t, 0), be16(t, uint32_t(type)), be16(t, 0);
    for (double x : p) s15(t, x);
    return t;
}

using Tags = std::vector<std::pair<std::string, Bytes>>;
Bytes profile(const char* space, const char* pcs, const Tags& tags) {
    Bytes table, data;
    const uint32_t off = 128 + 4 + 12 * uint32_t(tags.size());
    be32(table, uint32_t(tags.size()));
    for (const auto& [s, t] : tags) {
        sig(table, s.c_str()), be32(table, off + uint32_t(data.size())), be32(table, uint32_t(t.size()));
        data.insert(data.end(), t.begin(), t.end());
        while (data.size() % 4) data.push_back(0);
    }
    Bytes h;
    be32(h, 128 + uint32_t(table.size() + data.size())), be32(h, 0), be32(h, 0x02100000), sig(h, "mntr"), sig(h, space), sig(h, pcs);
    while (h.size() < 36) h.push_back(0);
    sig(h, "acsp");
    while (h.size() < 68) h.push_back(0);
    s15(h, 0.9642), s15(h, 1.0), s15(h, 0.8249);
    while (h.size() < 128) h.push_back(0);
    h.insert(h.end(), table.begin(), table.end());
    h.insert(h.end(), data.begin(), data.end());
    return h;
}

// An RGB matrix/TRC profile (sRGB colorants at D50, wtpt D50) with one TRC for all three channels.
Bytes rgb_profile(const Bytes& trc) {
    return profile("RGB ", "XYZ ", {{"wtpt", xyz_tag(0.9642, 1.0, 0.8249)}, {"rXYZ", xyz_tag(0.4361, 0.2225, 0.0139)},
                                    {"gXYZ", xyz_tag(0.3851, 0.7169, 0.0971)}, {"bXYZ", xyz_tag(0.1431, 0.0606, 0.7141)},
                                    {"rTRC", trc}, {"gTRC", trc}, {"bTRC", trc}});
}

Bytes read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    Bytes b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(!b.empty());
    return b;
}

std::string refusal(const Bytes& icc) {
    try {
        input_transform(icc, 8, 0, false);
    } catch (const std::invalid_argument& e) {
        return e.what();
    }
    return "(accepted)";
}

Mat3 m3(const M3& a) {
    Mat3 r;
    for (int i = 0; i < 9; ++i) r.m[i / 3][i % 3] = a[size_t(i)];
    return r;
}

// primaries + white (Y = 1) -> XYZ, from the xy values alone
Mat3 rgb_to_xyz(otaru::Vec2 r, otaru::Vec2 g, otaru::Vec2 b, otaru::Vec2 w) {
    const Vec3 c[3] = {otaru::xy_to_XYZ(r), otaru::xy_to_XYZ(g), otaru::xy_to_XYZ(b)};
    Mat3 p;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) p.m[i][j] = c[j][i];
    const Vec3 s = otaru::inverse(p) * otaru::xy_to_XYZ(w);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) p.m[i][j] *= s[j];
    return p;
}

constexpr otaru::Vec2 kD65{0.3127, 0.3290}, kD50{0.3457, 0.3585}, kAcesWhite{0.32168, 0.33767};

// linear RGB in a space of white w -> ACES2065-1 by the engine's colormath and the baked matrices
Mat3 ref_to_aces(const otaru::Baked& b, const Mat3& to_xyz, otaru::Vec2 w) {
    return b.aces.xyz_to_rgb * otaru::von_kries(b.cat02, otaru::xy_to_XYZ(w), otaru::xy_to_XYZ(kAcesWhite)) * to_xyz;
}

// max |a - b| over the six primaries and secondaries (code 255 / 0) after to_aces, against the reference matrix on (0/1)
double primaries_error(const InputTransform& t, const Mat3& ref) {
    double e = 0;
    for (int k = 1; k < 8; ++k) {
        const uint16_t top = uint16_t((1 << t.bits) - 1);
        const std::vector<uint16_t> code{uint16_t(k & 1 ? top : 0), uint16_t(k & 2 ? top : 0), uint16_t(k & 4 ? top : 0)};
        const auto got = to_aces(code, t);
        const Vec3 want = ref * Vec3{double(k & 1), double(k >> 1 & 1), double(k >> 2 & 1)};
        for (int c = 0; c < 3; ++c) e = std::max(e, std::abs(double(got[size_t(c)]) - want[size_t(c)]));
    }
    return e;
}

double srgb_eotf(double e) { return e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4); }

// the loop of raw::to_aces up to plan 17c, copied (P17d-R4: the reference must not call the code under test)
std::vector<float> reference_to_aces(std::span<const uint16_t> codes, const InputTransform& t) {
    std::vector<float> out(codes.size());
    const M3& m = t.to_aces;
    const size_t top = t.lut[0].size() - 1;
    for (size_t i = 0; i + 2 < codes.size(); i += 3) {
        const double r = t.lut[0][std::min<size_t>(codes[i], top)], g = t.lut[1][std::min<size_t>(codes[i + 1], top)],
                     b = t.lut[2][std::min<size_t>(codes[i + 2], top)];
        for (size_t c = 0; c < 3; ++c) out[i + c] = float(m[3 * c] * r + m[3 * c + 1] * g + m[3 * c + 2] * b);
    }
    return out;
}

bool same_floats(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// plan 17d task 2 (P17d-R4): picture_value_exact, to_aces_into_split
void picture_values() {
    const auto icc_dir = otaru::data_dir() / "icc";
    const Bytes gray = profile("GRAY", "XYZ ", {{"wtpt", xyz_tag(0.9642, 1.0, 0.8249)}, {"kTRC", curv_tag({461})}});
    // every code in each channel: 8 bit (x, y, (x + y) % 256) at pixel (x, y); 16 bit sample i = i % 65536 (65,536 % 3 = 1)
    std::vector<uint16_t> c8(size_t(256) * 256 * 3), c16(c8.size());
    for (size_t y = 0; y < 256; ++y)
        for (size_t x = 0; x < 256; ++x) {
            uint16_t* p = &c8[(y * 256 + x) * 3];
            p[0] = uint16_t(x), p[1] = uint16_t(y), p[2] = uint16_t((x + y) % 256);
        }
    for (size_t i = 0; i < c16.size(); ++i) c16[i] = uint16_t(i % 65536);
    const std::vector<uint8_t> b8(c8.begin(), c8.end());
    const size_t n = c8.size() / 3;
    for (int bits : {8, 16}) {
        const std::vector<std::pair<const char*, InputTransform>> ts{
            {"srgb", input_transform({}, bits, 0, false)},
            {"adobe", input_transform({}, bits, 2, false)},
            {"p3", input_transform(otaru::export_icc(otaru::ExportSpace::DisplayP3, icc_dir), bits, 0, false)},
            {"adobe_icc", input_transform(otaru::export_icc(otaru::ExportSpace::AdobeRGB, icc_dir), bits, 0, false)},
            {"prophoto", input_transform(otaru::export_icc(otaru::ExportSpace::ProPhotoRGB, icc_dir), bits, 0, false)},
            {"gray", input_transform(gray, bits, 0, false)}};
        const std::vector<uint16_t>& codes = bits == 8 ? c8 : c16;
        for (const auto& [name, t] : ts) {
            const std::vector<float> want = reference_to_aces(codes, t);
            const bool whole = same_floats(to_aces(codes, t), want);
            if (!whole) std::cerr << "picture_value_exact: to_aces " << name << " bits " << bits << '\n';
            CHECK(whole);
            for (int threads : {1, 7, 0}) {
                std::vector<float> got(codes.size()), got8(codes.size());
                to_aces_into(std::span<const uint16_t>(codes), t, 0, n, got.data(), threads);
                CHECK(same_floats(got, want));
                if (bits == 8) {   // the uint8 codes of the same values: the same floats
                    to_aces_into(std::span<const uint8_t>(b8), t, 0, n, got8.data(), threads);
                    CHECK(same_floats(got8, want));
                }
            }
            // to_aces_into_split: five pieces (the first and the last pixel alone) put together = the whole
            const size_t cuts[] = {0, 1, 1001, n / 2, n - 1, n};
            std::vector<float> split(codes.size(), -1.0f), split8(codes.size(), -1.0f);
            for (size_t k = 0; k + 1 < std::size(cuts); ++k) {
                to_aces_into(std::span<const uint16_t>(codes), t, cuts[k], cuts[k + 1] - cuts[k], split.data() + cuts[k] * 3, 7);
                if (bits == 8)
                    to_aces_into(std::span<const uint8_t>(b8), t, cuts[k], cuts[k + 1] - cuts[k], split8.data() + cuts[k] * 3, 3);
            }
            CHECK(same_floats(split, want));
            if (bits == 8) CHECK(same_floats(split8, want));
            // picture_value of one sample is the reference's value of that sample
            int bad = 0;
            for (size_t i = 0; i < codes.size(); i += 997)
                if (std::bit_cast<uint32_t>(otaru::picture_value(t, codes.data() + (i - i % 3), int(i % 3))) !=
                    std::bit_cast<uint32_t>(want[i]))
                    ++bad;
            CHECK_EQ(bad, 0);
        }
    }
}

}  // namespace

int main() {
    const otaru::Baked baked = otaru::load_baked(otaru::data_root());

    // orientation_table: P17-R5
    {
        const int want[] = {0, 0, 1, 3, 2, 4, 6, 7, 5};
        for (int o = 1; o <= 8; ++o) CHECK_EQ(flip_from_orientation(o), want[o]);
        CHECK_EQ(flip_from_orientation(0), 0);
        CHECK_EQ(flip_from_orientation(9), 0);
        CHECK_EQ(flip_from_orientation(-1), 0);
        // a 3x2 numbered picture (rows "0 1 2" / "3 4 5"); 6 = 90 deg clockwise, 5 = counter-clockwise (hand-written)
        const std::vector<int> pic{0, 1, 2, 3, 4, 5};
        const std::vector<std::vector<int>> turned{{0, 1, 2, 3, 4, 5}, {2, 1, 0, 5, 4, 3}, {3, 4, 5, 0, 1, 2},
                                                   {5, 4, 3, 2, 1, 0}, {0, 3, 1, 4, 2, 5}, {2, 5, 1, 4, 0, 3},
                                                   {3, 0, 4, 1, 5, 2}, {5, 2, 4, 1, 3, 0}};
        for (int f = 0; f < 8; ++f) {
            CHECK(flip_pixels(pic, 3, 2, 1, f) == turned[size_t(f)]);
            Preview p;
            p.width = 3, p.height = 2, p.flip = f;
            for (int i = 0; i < 6; ++i) p.bgra.insert(p.bgra.end(), {uint8_t(i), uint8_t(i + 10), uint8_t(i + 20), 255});
            const std::vector<uint8_t> src = p.bgra;
            const Preview u = upright(p);
            CHECK(flip_pixels(src, 3, 2, 4, f) == u.bgra);
            CHECK_EQ(u.width, (f & 4) ? 2 : 3);
        }
    }

    // exif_le_be: the allow-listed tags, their bytes verbatim, orientation, ColorSpace, Interop "R03"; no serial, GPS, MakerNote
    for (bool le : {true, false}) {
        const auto [t, want] = make_block(le);
        const ExifBlock e = parse_exif(t.b);
        CHECK(tags_are(e.tags, want, le));
        CHECK_EQ(e.orientation, 6);
        CHECK_EQ(e.colour_space, 0xFFFF);
        CHECK(e.interop_r03);
    }

    // final review I1: the same result through positioned, bounded reads, never more than the IFDs and the wanted values
    for (bool le : {true, false}) {
        const auto [t, want] = make_block(le);
        struct Counting : detail::ByteSource {
            const Bytes& b;
            mutable size_t total = 0, largest = 0, oob = 0;
            explicit Counting(const Bytes& x) : b(x) {}
            uint64_t size() const override { return b.size(); }
            void read(uint64_t off, size_t len, uint8_t* out) const override {
                if (off + len > b.size()) { ++oob; return; }
                total += len, largest = std::max(largest, len);
                std::copy_n(b.begin() + long(off), len, out);
            }
        } src(t.b);
        const ExifBlock e = parse_exif_from(src);
        CHECK(tags_are(e.tags, want, le));
        CHECK_EQ(e.orientation, 6);
        CHECK_EQ(e.colour_space, 0xFFFF);
        CHECK(e.interop_r03);
        CHECK(src.oob == 0 && src.largest <= 4096 && src.total <= t.b.size() + 4096);
    }

    // exif_malformed: never throws, keeps what was read before the fault
    for (bool le : {true, false}) {
        const auto [full, want] = make_block(le);
        {   // half a block: IFD0 whole, the EXIF IFD cut in its last entry, every out-of-line value and the Interop IFD gone
            const Bytes half(full.b.begin(), full.b.begin() + 290);
            const ExifBlock e = parse_exif(half);
            CHECK(subset(e.tags, want, le));
            CHECK(e.tags.size() == 2);   // Model and ISO: the two inline values
            CHECK_EQ(e.orientation, 6);
            CHECK_EQ(e.colour_space, 0xFFFF);
            CHECK(!e.interop_r03);
        }
        {   // IFD0's EXIF pointer to IFD0 itself
            Tiff t = full;
            t.u32(t.entry(8, 0x8769) + 8, 8);
            const ExifBlock e = parse_exif(t.b);
            CHECK(tags_are(e.tags, {want[0], want[1]}, le));
            CHECK_EQ(e.colour_space, 0);
        }
        {   // the Interop pointer to the EXIF IFD itself
            Tiff t = full;
            t.u32(t.entry(200, 0xA005) + 8, 200);
            const ExifBlock e = parse_exif(t.b);
            CHECK(tags_are(e.tags, want, le));
            CHECK(!e.interop_r03);
        }
        {   // count 0xFFFFFFFF on Make
            Tiff t = full;
            t.u32(t.entry(8, 0x010F) + 4, 0xFFFFFFFF);
            CHECK(tags_are(parse_exif(t.b).tags, without(want, 0x010F), le));
        }
        {   // a 5000-byte LensModel is dropped
            const auto [big, big_want] = make_block(le, std::string(4999, 'L'));
            CHECK(tags_are(parse_exif(big.b).tags, without(big_want, 0xA434), le));
        }
    }
    // plan 30 task 3 (P30-R10): held = the GPS IFD's entries (gps true) and the EXIF IFD's 0xA431 / 0xA435, apart from tags
    for (bool le : {true, false}) {
        auto make_held = [&](uint32_t gps_at) {
            Tiff t(le, 1024 + 8192);
            Bytes lat, lon;   // degrees, minutes, seconds: three rationals, 24 bytes
            for (uint32_t v : {35u, 1u, 30u, 1u, 12u, 100u}) for (uint8_t c : t.s32(v)) lat.push_back(c);
            for (uint32_t v : {139u, 1u, 41u, 1u, 7u, 10u}) for (uint8_t c : t.s32(v)) lon.push_back(c);
            t.ifd(8, {{0x010F, 2, 5, ascii("Cam1")},
                      {0x013B, 2, 5, ascii("Anon")},       // Artist
                      {0x8298, 2, 6, ascii("(c) 1")},      // Copyright
                      {0x8769, 4, 1, t.s32(200)},
                      {0x8825, 4, 1, t.s32(gps_at)}});
            t.ifd(200, {{0x9003, 2, 20, ascii("2026:12:05 10:00:00")},
                        {0x927C, 7, 10, Bytes(10, 0xAB)},   // MakerNote
                        {0xA420, 2, 5, ascii("UID1")},      // ImageUniqueID
                        {0xA430, 2, 6, ascii("Owner")},     // CameraOwnerName
                        {0xA431, 2, 8, ascii("SN12345")},
                        {0xA435, 2, 8, ascii("LN12345")}});
            t.ifd(600, {{0x0001, 2, 2, ascii("N")}, {0x0002, 5, 3, lat}, {0x0003, 2, 2, ascii("E")}, {0x0004, 5, 3, lon}});
            return t;
        };
        const Tiff t = make_held(600);
        const ExifBlock e = parse_exif(t.b);
        // held_gps_ifd / held_serials: the four GPS entries and the two serial numbers, in the order read (EXIF IFD before GPS), none in tags
        CHECK_EQ(e.held.size(), size_t(6));
        if (e.held.size() == 6) {
            CHECK(!e.held[0].gps && !e.held[0].ifd0 && e.held[0].id == 0xA431 && e.held[0].type == 2 && e.held[0].raw == ascii("SN12345"));
            CHECK(!e.held[1].gps && !e.held[1].ifd0 && e.held[1].id == 0xA435 && e.held[1].raw == ascii("LN12345"));
            const uint16_t gps_ids[] = {1, 2, 3, 4};
            for (size_t i = 0; i < 4; ++i) {
                const ExifTag& g = e.held[2 + i];
                CHECK(g.gps && !g.ifd0 && g.id == gps_ids[i] && g.little_endian == le);
            }
            CHECK(e.held[2].type == 2 && e.held[2].count == 2 && e.held[2].raw == ascii("N"));
            CHECK(e.held[3].type == 5 && e.held[3].count == 3 && e.held[3].raw.size() == 24);
        }
        // held_not_in_tags: the allow-listed list is the same (Make, DateTimeOriginal), and none of the private tags is in it or in held
        CHECK_EQ(e.tags.size(), size_t(2));
        CHECK(e.tags.size() == 2 && e.tags[0].id == 0x010F && e.tags[0].ifd0 && e.tags[1].id == 0x9003 && !e.tags[1].ifd0);
        for (const ExifTag& g : e.tags) CHECK(!g.gps);
        auto in_any = [&](bool ifd0, uint16_t id) {
            const auto is = [&](const ExifTag& x) { return !x.gps && x.ifd0 == ifd0 && x.id == id; };
            return std::any_of(e.tags.begin(), e.tags.end(), is) || std::any_of(e.held.begin(), e.held.end(), is);
        };
        CHECK(!in_any(true, 0x013B) && !in_any(true, 0x8298) && !in_any(false, 0xA430) && !in_any(false, 0x927C) && !in_any(false, 0xA420));
        CHECK(!in_any(false, 0x8825) && !in_any(true, 0x8825));   // the GPS pointer itself is nobody's value
        CHECK(held_tag(false, 0xA431) && held_tag(false, 0xA435) && !held_tag(true, 0xA431) && !held_tag(false, 0xA430) && !held_tag(false, 0x927C));
        // held_bad_offsets: a GPS pointer outside the file, to IFD0 itself or to the EXIF IFD (loops), a cut file: no throw, the serials stay
        for (uint32_t at : {0x00FFFFFFu, 8u, 200u, 0u}) {
            const ExifBlock b = parse_exif(make_held(at).b);
            CHECK_EQ(b.held.size(), size_t(2));
            CHECK_EQ(b.tags.size(), size_t(2));
        }
        {
            Tiff c = make_held(600);   // the GPS entry's out-of-line value is outside the file: that entry is skipped
            c.u32(c.entry(600, 0x0002) + 8, 0x7FFFFFF0);
            const ExifBlock b = parse_exif(c.b);
            CHECK_EQ(b.held.size(), size_t(5));
        }
        {
            const Tiff c = make_held(600);
            const Bytes half(c.b.begin(), c.b.begin() + 620);   // cut inside the GPS table: what is whole is read, no throw
            const ExifBlock b = parse_exif(half);
            CHECK(b.held.size() <= 6);
            for (const ExifTag& g : b.held) CHECK(g.gps || held_tag(g.ifd0, g.id));
        }
        {   // a GPS value over 4096 bytes is left out, and the first of two equal ids wins
            Tiff c(le, 1024 + 16384);
            Bytes big(5000, 'x'), small = ascii("N");
            c.ifd(8, {{0x8825, 4, 1, c.s32(600)}});
            c.ifd(600, {{0x0001, 2, 2, small}, {0x0001, 2, 2, ascii("S")}, {0x0005, 1, 5000, big}});
            const ExifBlock b = parse_exif(c.b);
            CHECK_EQ(b.held.size(), size_t(1));
            CHECK(b.held.size() == 1 && b.held[0].raw == small);
        }
    }
    {
        const ExifBlock e = parse_exif({});
        CHECK(e.tags.empty() && e.held.empty() && e.orientation == 0 && e.colour_space == 0 && !e.interop_r03);
        const Bytes jfif{0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1};
        const ExifBlock j = parse_exif(jfif);
        CHECK(j.tags.empty() && j.orientation == 0);
    }

    // matrices_match_baked
    for (int i = 0; i < 9; ++i) {
        CHECK_NEAR(kXyzToAp0[size_t(i)], baked.aces.xyz_to_rgb.m[i / 3][i % 3], 1e-9);
        CHECK_NEAR(kCat02[size_t(i)], baked.cat02.m[i / 3][i % 3], 1e-9);
    }
    CHECK_NEAR(baked.aces.whitepoint[0], kAcesWhite[0], 1e-12);
    CHECK_NEAR(baked.aces.whitepoint[1], kAcesWhite[1], 1e-12);
    {   // Bradford: the matrix export/icc.cpp builds the sRGB profile with
        const double want[] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
        for (int i = 0; i < 9; ++i) CHECK_EQ(kBradford[size_t(i)], want[i]);
    }

    // trc_types: curv 0, 1, a 5-entry table; para 0..4 (formulas of tools/oracle/icc_decode.py curve())
    {
        const double g = q(2.2), g24 = q(2.4);
        const double a1 = q(1.1), b1 = q(-0.1), c2 = q(0.05);
        const double a3 = q(1 / 1.055), b3 = q(0.055 / 1.055), c3 = q(1 / 12.92), d3 = q(0.04045);
        const double a4 = q(0.9), b4 = q(0.1), c4 = q(0.5), d4 = q(0.1), e4 = q(0.02), f4 = q(0.01);
        const std::vector<uint16_t> table{0, 1000, 10000, 40000, 65535};
        struct Case {
            const char* name;
            Bytes tag;
            std::function<double(double)> f;
        };
        const std::vector<Case> cases{
            {"curv0", curv_tag({}), [](double x) { return x; }},
            {"curv1", curv_tag({563}), [](double x) { return std::pow(x, 563 / 256.0); }},
            {"curv5", curv_tag(table),
             [&](double x) {
                 const double p = x * 4;
                 const int i = std::min(int(p), 3);
                 return (table[size_t(i)] + (p - i) * (table[size_t(i) + 1] - table[size_t(i)])) / 65535.0;
             }},
            {"para0", para_tag(0, {2.2}), [&](double x) { return std::pow(x, g); }},
            {"para1", para_tag(1, {2.4, 1.1, -0.1}),
             [&](double x) { return x >= -b1 / a1 ? std::pow(std::max(a1 * x + b1, 0.0), g24) : 0.0; }},
            {"para2", para_tag(2, {2.4, 1.1, -0.1, 0.05}),
             [&](double x) { return x >= -b1 / a1 ? std::pow(std::max(a1 * x + b1, 0.0), g24) + c2 : c2; }},
            {"para3", para_tag(3, {2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045}),
             [&](double x) { return x >= d3 ? std::pow(std::max(a3 * x + b3, 0.0), g24) : c3 * x; }},
            {"para4", para_tag(4, {2.2, 0.9, 0.1, 0.5, 0.1, 0.02, 0.01}),
             [&](double x) { return x >= d4 ? std::pow(std::max(a4 * x + b4, 0.0), g) + e4 : c4 * x + f4; }},
        };
        for (const Case& c : cases)
            for (int bits : {8, 16}) {
                const InputTransform t = input_transform(rgb_profile(c.tag), bits, 0, false);
                const int top = (1 << bits) - 1;
                for (int ch = 0; ch < 3; ++ch) CHECK_EQ(t.lut[size_t(ch)].size(), size_t(top + 1));
                const std::vector<int> codes = bits == 8 ? std::vector<int>{0, 1, 128, 255} : std::vector<int>{0, 1, 32768, 65535};
                for (int code : codes)
                    for (int ch = 0; ch < 3; ++ch) {
                        if (t.lut[size_t(ch)].size() != size_t(top + 1)) continue;
                        const double got = t.lut[size_t(ch)][size_t(code)], want = c.f(code / double(top));
                        if (std::abs(got - want) > 1e-7) std::cerr << c.name << " bits " << bits << " code " << code << '\n';
                        CHECK_NEAR(got, want, 1e-7);
                    }
            }
    }

    // srgb_icc_equals_builtin: OTARU's own sRGB v2 profile = no profile (within quantisation); both against colormath and the engine
    {
        const InputTransform icc = input_transform(otaru::icc_srgb_v2(), 8, 0, false);
        const InputTransform none = input_transform({}, 8, 0, false);
        std::vector<uint16_t> codes;
        for (int v = 0; v < 256; ++v) codes.insert(codes.end(), {uint16_t(v), uint16_t(v), uint16_t(v)});
        for (int k = 1; k < 7; ++k) codes.insert(codes.end(), {uint16_t(k & 1 ? 255 : 0), uint16_t(k & 2 ? 255 : 0), uint16_t(k & 4 ? 255 : 0)});
        const auto a = to_aces(codes, icc), b = to_aces(codes, none);
        CHECK_EQ(a.size(), codes.size());
        double e = 0;
        for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) e = std::max(e, std::abs(double(a[i]) - b[i]));
        std::cout << "sRGB v2 profile vs built-in: max |d| " << e << '\n';
        CHECK(e <= 2e-4);
        for (const InputTransform* t : {&icc, &none}) {
            CHECK_NEAR(t->white_xy[0], kD65[0], 1e-4);
            CHECK_NEAR(t->white_xy[1], kD65[1], 1e-4);
        }
        // the built-in sRGB: IEC 61966-2-1 primaries and D65 through colormath's CAT02 (exact), and the engine's own sRGB matrix
        // (colour 0.4.7's 4-digit RGB_to_XYZ) to 1e-4
        const Mat3 srgb = rgb_to_xyz({0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, kD65);
        const Mat3 ref = ref_to_aces(baked, srgb, kD65);
        for (int i = 0; i < 9; ++i) CHECK_NEAR(none.to_aces[size_t(i)], ref.m[i / 3][i % 3], 1e-9);
        const double engine = primaries_error(none, ref_to_aces(baked, baked.outputs.at("sRGB").space.rgb_to_xyz, kD65));
        std::cout << "built-in sRGB vs the engine's sRGB matrix: max |d| " << engine << '\n';
        CHECK(engine <= 1e-4);
        for (int v : {0, 1, 10, 11, 128, 254, 255})   // the sRGB EOTF, piecewise
            CHECK_NEAR(none.lut[0][size_t(v)], srgb_eotf(v / 255.0), 1e-7);
        // P17-R3: an sRGB v4 file (wtpt D50, chad, para type 3) = no profile too; sGrey v4: its white is D65 through inv(chad)
        const auto icc_dir = otaru::data_dir() / "icc" / "saucecontrol";
        const InputTransform v4 = input_transform(read_file(icc_dir / "sRGB-v4.icc"), 8, 0, false);
        const auto c = to_aces(codes, v4);
        double e4 = 0;
        for (size_t i = 0; i < std::min(c.size(), b.size()); ++i) e4 = std::max(e4, std::abs(double(c[i]) - b[i]));
        std::cout << "sRGB v4 profile vs built-in: max |d| " << e4 << '\n';
        CHECK(e4 <= 2e-4);
        const InputTransform grey = input_transform(read_file(icc_dir / "sGrey-v4.icc"), 16, 0, false);
        for (const InputTransform* t : {&v4, &grey}) {
            CHECK_NEAR(t->white_xy[0], kD65[0], 1e-4);
            CHECK_NEAR(t->white_xy[1], kD65[1], 1e-4);
        }
        CHECK_NEAR(grey.lut[1][30000], srgb_eotf(30000 / 65535.0), 1e-4);
    }

    // bundled_profiles (data/spektrafilm/icc, read only)
    {
        const auto icc_dir = otaru::data_dir() / "icc";
        const InputTransform p3 = input_transform(read_file(icc_dir / "saucecontrol" / "DisplayP3-v2-micro.icc"), 8, 0, false);
        const InputTransform clay = input_transform(read_file(icc_dir / "ellelstone" / "ClayRGB-elle-V2-g22.icc"), 8, 0, false);
        const InputTransform pro = input_transform(read_file(icc_dir / "saucecontrol" / "ProPhoto-v2-micro.icc"), 8, 0, false);
        const InputTransform srgb = input_transform({}, 8, 0, false);
        for (const InputTransform* t : {&p3, &clay, &pro}) {
            const auto w = to_aces(std::vector<uint16_t>{255, 255, 255}, *t);
            for (float v : w) CHECK_NEAR(double(v), 1.0, 1e-6);
        }
        for (const InputTransform* t : {&p3, &clay}) {
            CHECK_NEAR(t->white_xy[0], kD65[0], 1e-4);
            CHECK_NEAR(t->white_xy[1], kD65[1], 1e-4);
        }
        CHECK_NEAR(pro.white_xy[0], kD50[0], 1e-4);
        CHECK_NEAR(pro.white_xy[1], kD50[1], 1e-4);
        const auto r_p3 = to_aces(std::vector<uint16_t>{255, 0, 0}, p3), r_srgb = to_aces(std::vector<uint16_t>{255, 0, 0}, srgb);
        CHECK(r_p3[0] / r_p3[1] > r_srgb[0] / r_srgb[1]);
        // primaries and white from their xy values: Display P3 (SMPTE EG 432-1, D65), Adobe RGB (1998) = ClayRGB, ProPhoto (ROMM,
        // D50); ProPhoto also against the engine's own ProPhoto -> ACES (inverse of colour.matrix_RGB_to_RGB('ACES2065-1',
        // 'ProPhoto RGB', 'CAT02')), whose RGB_to_XYZ is ROMM's published 4-digit matrix: 2.5e-4 from the xy one in ACES
        const double e_p3 = primaries_error(p3, ref_to_aces(baked, rgb_to_xyz({0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}, kD65), kD65));
        const double e_clay = primaries_error(clay, ref_to_aces(baked, rgb_to_xyz({0.64, 0.33}, {0.21, 0.71}, {0.15, 0.06}, kD65), kD65));
        const double e_pro = primaries_error(pro, ref_to_aces(baked, rgb_to_xyz({0.7347, 0.2653}, {0.1596, 0.8404}, {0.0366, 0.0001}, kD50), kD50));
        const double e_pro_engine = primaries_error(pro, otaru::inverse(baked.aces_to_prophoto));
        std::cout << "primaries vs xy: P3 " << e_p3 << ", Clay " << e_clay << ", ProPhoto " << e_pro << " (engine " << e_pro_engine << ")\n";
        CHECK(e_p3 <= 2e-4);
        CHECK(e_clay <= 2e-4);
        CHECK(e_pro <= 2e-4);
        CHECK(e_pro_engine <= 5e-4);
    }

    // adobe_fallback: no profile, EXIF ColorSpace 2 or Interop "R03" -> Adobe RGB (1998)
    {
        const Mat3 cat = otaru::von_kries(m3(kCat02), otaru::xy_to_XYZ(kD65), otaru::xy_to_XYZ(kAcesWhite));
        // The red column for D65 = xy (0.3127, 0.3290) (P17-R3, colour 0.4.7: colour.normalised_primary_matrix). The brief's
        // (0.5767309, 0.2973769, 0.0270343) is Lindbloom's, made with the D65 XYZ (0.95047, 1, 1.08883): within 2e-4 only.
        const Vec3 want = m3(kXyzToAp0) * (cat * Vec3{0.57666904, 0.29734498, 0.02703136});
        const Vec3 lindbloom = m3(kXyzToAp0) * (cat * Vec3{0.5767309, 0.2973769, 0.0270343});
        for (const InputTransform& t : {input_transform({}, 8, 2, false), input_transform({}, 8, 0, true)}) {
            const auto red = to_aces(std::vector<uint16_t>{255, 0, 0}, t);
            for (int c = 0; c < 3; ++c) CHECK_NEAR(double(red[size_t(c)]), want[size_t(c)], 1e-6);
            for (int c = 0; c < 3; ++c) CHECK_NEAR(double(red[size_t(c)]), lindbloom[size_t(c)], 2e-4);
            CHECK_NEAR(t.lut[1][128], std::pow(128 / 255.0, 563 / 256.0), 1e-7);
            CHECK_NEAR(t.white_xy[0], kD65[0], 1e-12);
        }
        const auto red = to_aces(std::vector<uint16_t>{255, 0, 0}, input_transform({}, 8, 1, false));
        CHECK(std::abs(double(red[0]) - want[0]) > 1e-3);   // ColorSpace 1: sRGB
    }

    // precision16: neighbouring 16-bit codes stay apart
    {
        const InputTransform t = input_transform({}, 16, 0, false);
        CHECK_EQ(t.lut[0].size(), size_t(65536));
        if (t.lut[0].size() == 65536) {
            CHECK(t.lut[0][1001] != t.lut[0][1000]);
            CHECK_NEAR(double(t.lut[0][1001]) - t.lut[0][1000], srgb_eotf(1001 / 65535.0) - srgb_eotf(1000 / 65535.0), 1e-9);
        }
    }

    // refusals
    {
        const Tags lut_only{{"wtpt", xyz_tag(0.9642, 1.0, 0.8249)}, {"A2B0", Bytes(32, 0)}};
        CHECK_EQ(refusal(profile("CMYK", "Lab ", lut_only)), std::string("unsupported colour profile: CMYK"));
        CHECK_EQ(refusal(profile("RGB ", "Lab ", lut_only)), std::string("unsupported colour profile: Lab"));
        CHECK_EQ(refusal(profile("RGB ", "XYZ ", lut_only)), std::string("unsupported colour profile: LUT-based"));
        Bytes outside = rgb_profile(curv_tag({}));
        outside[132 + 12 + 4] = 0x7F;   // rXYZ's offset (the second tag) far past the end
        CHECK_EQ(refusal(outside), std::string("unsupported colour profile: malformed"));
        CHECK_EQ(refusal(Bytes(100, 0)), std::string("unsupported colour profile: malformed"));
        CHECK_EQ(refusal(rgb_profile(para_tag(5, {2.2}))), std::string("unsupported colour profile: malformed"));
        // final review M2: a curve that gives inf / NaN codes is refused, not shown
        CHECK_EQ(refusal(rgb_profile(para_tag(0, {-2.2}))), std::string("unsupported colour profile: malformed"));
        CHECK_EQ(refusal(rgb_profile(para_tag(3, {-1.0, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045}))), std::string("unsupported colour profile: malformed"));
        CHECK_EQ(refusal(rgb_profile(para_tag(1, {2.4, 0.0, 0.0}))), std::string("unsupported colour profile: malformed"));
        const Bytes zero_white = profile("RGB ", "XYZ ", {{"wtpt", xyz_tag(0, 0, 0)}, {"rXYZ", xyz_tag(0.4361, 0.2225, 0.0139)},
                                                         {"gXYZ", xyz_tag(0.3851, 0.7169, 0.0971)}, {"bXYZ", xyz_tag(0.1431, 0.0606, 0.7141)},
                                                         {"rTRC", curv_tag({})}, {"gTRC", curv_tag({})}, {"bTRC", curv_tag({})}});
        CHECK_EQ(refusal(zero_white), std::string("unsupported colour profile: malformed"));
    }

    // gray_profile: kTRC gamma 1.8, R = G = B along it, the profile's white
    for (int bits : {8, 16}) {
        const InputTransform t = input_transform(profile("GRAY", "XYZ ", {{"wtpt", xyz_tag(0.9642, 1.0, 0.8249)}, {"kTRC", curv_tag({461})}}),
                                                 bits, 0, false);
        const int top = (1 << bits) - 1;
        CHECK(t.lut[0] == t.lut[1] && t.lut[1] == t.lut[2]);
        for (int code : {0, top / 3, top / 2 + 1, top}) {
            const uint16_t c = uint16_t(code);
            const auto v = to_aces(std::vector<uint16_t>{c, c, c}, t);
            for (int ch = 0; ch < 3; ++ch) CHECK_NEAR(double(v[size_t(ch)]), std::pow(code / double(top), 461 / 256.0), 1e-6);
        }
        CHECK_NEAR(t.white_xy[0], kD50[0], 1e-4);
        CHECK_NEAR(t.white_xy[1], kD50[1], 1e-4);
    }

    picture_values();
    return check_result();
}
