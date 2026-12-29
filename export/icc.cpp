#include "export/icc.hpp"

#include "engine/colormath.hpp"
#include "engine/paths.hpp"

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

namespace otaru {
namespace {

struct Bytes {
    std::vector<uint8_t> b;
    void u8(unsigned v) { b.push_back(uint8_t(v)); }
    void u16(unsigned v) { u8(v >> 8), u8(v); }
    void u32(uint32_t v) { u16(v >> 16), u16(v & 0xFFFF); }
    void s15(double v) { u32(uint32_t(int32_t(std::lround(v * 65536.0)))); }
    void sig(const char* s) { for (int i = 0; i < 4; ++i) u8(uint8_t(s[i])); }
    void pad4() { while (b.size() % 4) u8(0); }
};

double srgb_decode(double e) { return e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4); }

// a display profile with BT.709's primaries and white and the curve `decode`
std::vector<uint8_t> icc_bt709(const char* desc, double (*decode)(double)) {
    const Vec2 white{0.3127, 0.3290};
    const Vec3 d50{0.9642, 1.0, 0.8249};   // ICC PCS illuminant
    const Mat3 bradford{{{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}}};
    const Mat3 m = von_kries(bradford, xy_to_XYZ(white), d50) * rgb_to_xyz({0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, white);
    std::vector<std::pair<std::string, Bytes>> tags;
    {   // desc: textDescriptionType
        Bytes t;
        t.sig("desc"), t.u32(0), t.u32(uint32_t(std::strlen(desc) + 1));
        for (const char* p = desc; *p; ++p) t.u8(uint8_t(*p));
        t.u8(0), t.u32(0), t.u32(0), t.u16(0), t.u8(0);
        for (int i = 0; i < 67; ++i) t.u8(0);
        tags.emplace_back("desc", t);
    }
    {
        Bytes t;
        t.sig("text"), t.u32(0);
        for (const char* p = "No copyright, use freely"; *p; ++p) t.u8(uint8_t(*p));
        t.u8(0);
        tags.emplace_back("cprt", t);
    }
    auto xyz = [](Vec3 v) {
        Bytes t;
        t.sig("XYZ "), t.u32(0), t.s15(v[0]), t.s15(v[1]), t.s15(v[2]);
        return t;
    };
    tags.emplace_back("wtpt", xyz(xy_to_XYZ(white)));   // v2 convention (HP, Elle Stone, saucecontrol): the actual white
    // Colorants rounded to s15Fixed16 so that each row sums exactly to the PCS D50 (RGB white -> D50), as Adobe's and
    // lcms's profiles do: the rounding remainder goes to the largest entry of the row.
    long q[3][3];
    for (int i = 0; i < 3; ++i) {
        long sum = 0;
        int big = 0;
        for (int j = 0; j < 3; ++j) {
            q[i][j] = std::lround(m.m[i][j] * 65536.0), sum += q[i][j];
            if (std::abs(m.m[i][j]) > std::abs(m.m[i][big])) big = j;
        }
        q[i][big] += std::lround(d50[i] * 65536.0) - sum;
    }
    for (int c = 0; c < 3; ++c) tags.emplace_back(std::string(1, "rgb"[c]) + "XYZ", xyz({q[0][c] / 65536.0, q[1][c] / 65536.0, q[2][c] / 65536.0}));
    Bytes curv;
    curv.sig("curv"), curv.u32(0);
    const int n = 1024;
    curv.u32(n);
    for (int i = 0; i < n; ++i) curv.u16(unsigned(std::lround(65535.0 * decode(i / double(n - 1)))));
    // layout: header, tag table, then data (TRC once, shared by rTRC/gTRC/bTRC)
    const uint32_t ntags = uint32_t(tags.size() + 3);
    const uint32_t off = 128 + 4 + 12 * ntags;
    Bytes table, data;
    table.u32(ntags);
    for (auto& [sig, t] : tags) {   // each element starts on a 4-byte boundary; the recorded size excludes the padding
        table.sig(sig.c_str()), table.u32(off + uint32_t(data.b.size())), table.u32(uint32_t(t.b.size()));
        data.b.insert(data.b.end(), t.b.begin(), t.b.end());
        data.pad4();
    }
    const uint32_t curv_off = off + uint32_t(data.b.size()), curv_len = uint32_t(curv.b.size());
    for (const char* sig : {"rTRC", "gTRC", "bTRC"}) table.sig(sig), table.u32(curv_off), table.u32(curv_len);
    data.b.insert(data.b.end(), curv.b.begin(), curv.b.end());
    data.pad4();
    Bytes h;
    h.u32(128 + uint32_t(table.b.size() + data.b.size()));
    h.u32(0), h.u32(0x02100000), h.sig("mntr"), h.sig("RGB "), h.sig("XYZ ");
    for (unsigned v : {2026u, 11u, 14u, 0u, 0u, 0u}) h.u16(v);   // fixed date: identical bytes on every run
    h.sig("acsp"), h.u32(0), h.u32(0), h.u32(0), h.u32(0), h.u32(0), h.u32(0), h.u32(0);
    h.s15(d50[0]), h.s15(d50[1]), h.s15(d50[2]);
    while (h.b.size() < 128) h.u8(0);
    h.b.insert(h.b.end(), table.b.begin(), table.b.end());
    h.b.insert(h.b.end(), data.b.begin(), data.b.end());
    return h.b;
}

constexpr std::string_view kColourNames[] = {"sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB", "Rec.709 Gamma 2.4"};   // ExportSpace order
}  // namespace

std::vector<uint8_t> icc_srgb_v2() { return icc_bt709("sRGB IEC61966-2.1", srgb_decode); }

std::string_view colour_name(ExportSpace s) { return kColourNames[size_t(s)]; }

std::optional<ExportSpace> export_space_from(std::string_view name) {
    for (size_t i = 0; i < std::size(kColourNames); ++i)
        if (kColourNames[i] == name) return ExportSpace(i);
    return std::nullopt;
}

std::vector<uint8_t> export_icc(ExportSpace s, const std::filesystem::path& icc_dir) {
    const char* file = nullptr;
    switch (s) {
        case ExportSpace::sRGB: return icc_srgb_v2();
        case ExportSpace::DisplayP3: file = "saucecontrol/DisplayP3-v2-micro.icc"; break;
        case ExportSpace::AdobeRGB: file = "ellelstone/ClayRGB-elle-V2-g22.icc"; break;
        case ExportSpace::ProPhotoRGB: file = "saucecontrol/ProPhoto-v2-micro.icc"; break;
        case ExportSpace::Rec709G24: return icc_bt709("Rec.709 Gamma 2.4", [](double e) { return std::pow(e, 2.4); });
    }
    const std::filesystem::path p = icc_dir / file;
    std::ifstream in(p, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!in.is_open() || bytes.empty()) {
        throw std::runtime_error("cannot read the ICC profile " + utf8_of(p.native()));
    }
    return bytes;
}

}  // namespace otaru
