// write_image (plan 30 task 2): JPEG, TIFF 8/16, PNG 8/16 with an XMP packet, GPS entries, serial numbers and the person's EXIF text, read back
// through WIC (wic::read_text / read_list / read_icc, and a few direct WIC reads). Pictures are synthetic; the files are only the ones this
// test makes in argv[1] (it empties that folder first). `--perf` as argv[2]: the speed lines of plan 30 R18 (slow, run alone).
#include "check.hpp"
#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "export/image_writer.hpp"
#include "export/png.hpp"
#include "export/xmp.hpp"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#else
#include "picture_mac.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using otaru::ExportSpace;
using otaru::ImageFormat;
using otaru::WriteSpec;
using otaru::raw::ExifTag;
using otaru::raw::ExifTags;
namespace wic = otaru::wic;

namespace {

fs::path g_dir;
int g_n = 0;

fs::path fresh(const char* ext) {
    fs::path p = g_dir / ("f" + std::to_string(++g_n) + ext);
    CHECK(!fs::exists(p));
    return p;
}

std::vector<uint8_t> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// ---- synthetic EXIF tags (little-endian)
void put(std::vector<uint8_t>& v, uint64_t x, int bytes) {
    for (int i = 0; i < bytes; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
ExifTag ascii(bool ifd0, uint16_t id, const std::string& s, bool gps = false) {
    ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 2, t.count = uint32_t(s.size() + 1), t.gps = gps;
    t.raw.assign(s.begin(), s.end());
    t.raw.push_back(0);
    return t;
}
ExifTag rationals(bool ifd0, uint16_t id, std::vector<std::pair<uint32_t, uint32_t>> v, bool gps = false) {
    ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 5, t.count = uint32_t(v.size()), t.gps = gps;
    for (auto [n, d] : v) put(t.raw, n, 4), put(t.raw, d, 4);
    return t;
}
ExifTag long_tag(bool ifd0, uint16_t id, uint32_t v) {
    ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 4, t.count = 1;
    put(t.raw, v, 4);
    return t;
}
ExifTag bytes_gps(uint16_t id, std::vector<uint8_t> b) {
    ExifTag t;
    t.ifd0 = false, t.gps = true, t.id = id, t.type = 1, t.count = uint32_t(b.size()), t.raw = std::move(b);
    return t;
}
ExifTags camera_exif() {   // what the allow-list lets through
    return {ascii(true, 0x010F, "TESTMAKE"), ascii(true, 0x0110, "TESTMODEL"), ascii(false, 0x9003, "2026:11:14 10:20:30"),
            rationals(false, 0x829A, {{1, 60}}), rationals(false, 0xA432, {{24, 1}, {70, 1}, {28, 10}, {28, 10}})};
}

// ---- WIC reads beyond wic::read_*
#ifdef _WIN32
template <class T>
struct Rel {
    T* p = nullptr;
    ~Rel() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() { return p; }
};

struct Opened {
    Rel<IWICImagingFactory> f;
    Rel<IWICBitmapDecoder> dec;
    Rel<IWICBitmapFrameDecode> fr;
    UINT w = 0, h = 0;
    GUID fmt{};
};
void open(Opened& o, const fs::path& p) {
    CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&o.f))));
    CHECK(SUCCEEDED(o.f->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &o.dec)));
    CHECK(SUCCEEDED(o.dec->GetFrame(0, &o.fr)));
    CHECK(SUCCEEDED(o.fr->GetSize(&o.w, &o.h)));
    CHECK(SUCCEEDED(o.fr->GetPixelFormat(&o.fmt)));
}
double dpi_of(const fs::path& p) {
    Opened o;
    open(o, p);
    double dx = 0, dy = 0;
    CHECK(SUCCEEDED(o.fr->GetResolution(&dx, &dy)));
    CHECK_NEAR(dx, dy, 0.01);
    return dx;
}
std::vector<uint8_t> pixels8(const fs::path& p, int w, int h) {   // 24bppBGR codes
    Opened o;
    open(o, p);
    CHECK(IsEqualGUID(o.fmt, GUID_WICPixelFormat24bppBGR));
    CHECK_EQ(int(o.w), w);
    CHECK_EQ(int(o.h), h);
    std::vector<uint8_t> px(size_t(w) * h * 3);
    CHECK(SUCCEEDED(o.fr->CopyPixels(nullptr, UINT(w) * 3, UINT(px.size()), px.data())));
    return px;
}
std::vector<uint16_t> pixels16(const fs::path& p, int w, int h) {   // 48bppRGB codes
    Opened o;
    open(o, p);
    CHECK(IsEqualGUID(o.fmt, GUID_WICPixelFormat48bppRGB));
    std::vector<uint16_t> px(size_t(w) * h * 3);
    CHECK(SUCCEEDED(o.fr->CopyPixels(nullptr, UINT(w) * 6, UINT(px.size() * 2), reinterpret_cast<BYTE*>(px.data()))));
    return px;
}
#else
double dpi_of(const fs::path& p) { return picture::read(p).dpi; }
std::vector<uint8_t> pixels8(const fs::path& p, int w, int h) {
    const picture::Codes c = picture::read(p);
    CHECK(c.bits == 8 && c.w == w && c.h == h);
    return c.px;
}
std::vector<uint16_t> pixels16(const fs::path& p, int w, int h) {
    const picture::Codes c = picture::read(p);
    CHECK(c.bits == 16 && c.w == w && c.h == h);
    std::vector<uint16_t> px(c.px.size() / 2);
    std::memcpy(px.data(), c.px.data(), c.px.size());
    return px;
}
#endif

// ---- the picture and the codes it must give
inline double clip01(float v) { return v > 0.0f ? std::min(double(v), 1.0) : 0.0; }
uint8_t code8(float v) { return uint8_t(clip01(v) * 255.0 + 0.5); }
uint16_t code16(float v) { return uint16_t(clip01(v) * 65535.0 + 0.5); }

constexpr int kW = 64, kH = 48;
std::vector<float> gradient() {
    std::vector<float> rgb(size_t(kW) * kH * 3);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            float* p = &rgb[(size_t(y) * kW + x) * 3];
            p[0] = float(x) / (kW - 1), p[1] = float(y) / (kH - 1), p[2] = float(x + y) / (kW + kH - 2);
        }
    const float half = 0.5f / 255.0f, one_half = 1.5f / 255.0f;   // either side of a rounding step
    const float edge[] = {half - 1e-6f, half + 1e-6f, one_half - 1e-6f, one_half + 1e-6f, 0.0f, 1.0f, -0.25f, 1.75f, std::nanf("")};
    std::copy(std::begin(edge), std::end(edge), rgb.begin());
    return rgb;
}

WriteSpec spec(ImageFormat f, int bits = 8) {
    WriteSpec s;
    s.format = f, s.bits = f == ImageFormat::Jpeg ? 8 : bits;
    s.icc_dir = otaru::data_dir() / "icc";
    return s;
}

template <class E, class F>
bool throws(F&& f) {
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
    }
    return false;
}

bool has_leftover(const fs::path& p) {
    return fs::exists(fs::path(p) += ".otaru-tmp") || fs::exists(fs::path(p) += ".otaru-tmp2");
}

otaru::XmpFields sample_fields() {
    otaru::XmpFields f;
    f.title = L"Kyoto 교토", f.caption = L"A < B & \"C\"", f.creator = L"Jung", f.copyright = L"(c) 2026 Jung";
    f.subject = {L"travel", L"kyoto", L"교토"};
    f.location = L"Fushimi", f.city = L"Kyoto", f.state = L"Kyoto Prefecture", f.country = L"Japan";
    f.date_created = L"2026-03-14T10:20:30";
    f.make = L"TESTMAKE", f.model = L"TESTMODEL";
    f.film = L"Portra 400", f.print = L"Endura";
    f.film_minutes = 6.5, f.print_minutes = 4.0;
    return f;
}

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// ------------------------------------------------------------------------------------------------ xmp_packet
void xmp_packet_text() {
    const std::string p = otaru::xmp_packet(sample_fields());
    CHECK(p.rfind("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>", 0) == 0);
    CHECK(contains(p, "<?xpacket end=\"w\"?>"));
    CHECK(contains(p, "<x:xmpmeta"));
    for (const char* ns : {"xmlns:dc=\"http://purl.org/dc/elements/1.1/\"", "xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\"",
                           "xmlns:Iptc4xmpCore=\"http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/\"",
                           "xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\"", "xmlns:otaru=\"urn:otaru:film:1.0/\""})
        CHECK(contains(p, ns));
    CHECK(contains(p, "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Kyoto \xEA\xB5\x90\xED\x86\xA0</rdf:li></rdf:Alt></dc:title>"));
    CHECK(contains(p, "<dc:creator><rdf:Seq><rdf:li>Jung</rdf:li></rdf:Seq></dc:creator>"));
    CHECK(contains(p, "<dc:subject><rdf:Bag>"));
    const size_t a = p.find("<rdf:li>travel</rdf:li>"), b = p.find("<rdf:li>kyoto</rdf:li>"), c = p.find("<rdf:li>\xEA\xB5\x90\xED\x86\xA0</rdf:li>");
    CHECK(a != std::string::npos && b != std::string::npos && c != std::string::npos);
    CHECK(a < b && b < c);
    CHECK(contains(p, "<otaru:FilmDevelopmentMinutes>6.5</otaru:FilmDevelopmentMinutes>"));
    CHECK(contains(p, "<otaru:PrintDevelopmentMinutes>4</otaru:PrintDevelopmentMinutes>"));
    CHECK(contains(p, "<photoshop:City>Kyoto</photoshop:City>"));
    CHECK(contains(p, "<Iptc4xmpCore:Location>Fushimi</Iptc4xmpCore:Location>"));
    CHECK(contains(p, "<photoshop:DateCreated>2026-03-14T10:20:30</photoshop:DateCreated>"));
    CHECK(contains(p, "<tiff:Make>TESTMAKE</tiff:Make>"));
    CHECK(contains(p, "<otaru:Film>Portra 400</otaru:Film>"));
    CHECK(contains(p, "<otaru:Print>Endura</otaru:Print>"));
    CHECK(p.size() < otaru::kXmpMax);
    // a field left empty is left out; one field is enough for a packet
    otaru::XmpFields one;
    one.city = L"Osaka";
    const std::string q = otaru::xmp_packet(one);
    CHECK(contains(q, "<photoshop:City>Osaka</photoshop:City>"));
    CHECK(!contains(q, "<dc:title>") && !contains(q, "<otaru:Film>") && !contains(q, "<dc:subject>"));
    CHECK(!one.empty());
    const otaru::XmpFields none;
    CHECK(none.empty());
    CHECK(otaru::xmp_packet(none).empty());
    otaru::XmpFields blank;   // a list of empty items and a text of control characters have nothing to write
    blank.subject = {L"", L""}, blank.title = L"\x01\x02";
    CHECK(blank.empty());
    CHECK(otaru::xmp_packet(blank).empty());
}

void xmp_escape() {
    otaru::XmpFields f;
    f.title = L"a<b & \"c\" 'd' >";
    f.caption = L"교토\x01\x1F" L"x\t\ny";
    const std::string p = otaru::xmp_packet(f);
    CHECK(contains(p, ">a&lt;b &amp; &quot;c&quot; &apos;d&apos; &gt;</rdf:li>"));
    CHECK(contains(p, ">\xEA\xB5\x90\xED\x86\xA0xy</rdf:li>"));   // UTF-8 as is; the control characters are out
    otaru::XmpFields g;   // U+FFFE and U+FFFF are not XML 1.0 characters: a strict reader would refuse the whole packet
    g.city = L"x\xFFFE\xFFFF" L"y";
    CHECK(contains(otaru::xmp_packet(g), "<photoshop:City>xy</photoshop:City>"));
}

// ------------------------------------------------------------------------------------------------ XMP read back
void check_xmp_read(const fs::path& f, const wchar_t* root) {
    const std::wstring r = root;
    CHECK(wic::read_text(f, r + L"dc:title") == std::optional<std::wstring>(L"Kyoto 교토"));
    CHECK(wic::read_list(f, r + L"dc:subject") == (std::vector<std::wstring>{L"travel", L"kyoto", L"교토"}));
    CHECK(wic::read_text(f, r + L"photoshop:City") == std::optional<std::wstring>(L"Kyoto"));
    CHECK(wic::read_text(f, r + L"dc:creator") == std::optional<std::wstring>(L"Jung"));
    CHECK(wic::read_text(f, r + L"dc:rights") == std::optional<std::wstring>(L"(c) 2026 Jung"));
    CHECK(wic::read_text(f, r + L"dc:description") == std::optional<std::wstring>(L"A < B & \"C\""));
    CHECK(wic::read_text(f, r + L"{wstr=urn:otaru:film:1.0/}:Film") == std::optional<std::wstring>(L"Portra 400"));
    CHECK(wic::read_text(f, r + L"{wstr=urn:otaru:film:1.0/}:FilmDevelopmentMinutes") == std::optional<std::wstring>(L"6.5"));
}

void jpeg_xmp_read_back() {
    const auto rgb = gradient();
    const ExifTags exif = {ascii(true, 0x010F, "TESTMAKE")};
    WriteSpec s = spec(ImageFormat::Jpeg);
    s.exif = &exif;
    s.xmp = otaru::xmp_packet(sample_fields());
    const fs::path f = fresh(".jpg");
    otaru::write_image(f, rgb, kW, kH, s);
    CHECK(!has_leftover(f));
    check_xmp_read(f, L"/xmp/");
    CHECK(wic::read_text(f, L"/app1/ifd/{ushort=271}") == std::optional<std::wstring>(L"TESTMAKE"));
    CHECK(wic::read_icc(f) == otaru::icc_srgb_v2());
    // the packet stands once in the file, after the EXIF segment and before the picture
    const auto bytes = read_file(f);
    const std::string all(bytes.begin(), bytes.end());
    const size_t at = all.find("http://ns.adobe.com/xap/1.0/");
    CHECK(at != std::string::npos && all.find("http://ns.adobe.com/xap/1.0/", at + 1) == std::string::npos);
    CHECK(at < all.find("\xFF\xDB") && all.find("Exif") < at);
    (void)pixels8(f, kW, kH);   // still a decodable picture
}

void tiff_xmp_read_back() {
    const auto rgb = gradient();
    for (int bits : {8, 16}) {
        const ExifTags exif = {ascii(true, 0x010F, "TESTMAKE")};
        WriteSpec s = spec(ImageFormat::Tiff, bits);
        s.exif = &exif;
        s.xmp = otaru::xmp_packet(sample_fields());
        const fs::path f = fresh(".tif");
        otaru::write_image(f, rgb, kW, kH, s);
        check_xmp_read(f, L"/ifd/xmp/");
        CHECK(wic::read_text(f, L"/ifd/{ushort=271}") == std::optional<std::wstring>(L"TESTMAKE"));
    }
}

void png_xmp_read_back() {
    const auto rgb = gradient();
    for (int bits : {8, 16}) {
        WriteSpec s = spec(ImageFormat::Png, bits);
        s.xmp = otaru::xmp_packet(sample_fields());
        const fs::path f = fresh(".png");
        otaru::write_image(f, rgb, kW, kH, s);
        CHECK(!has_leftover(f));
        // WIC's PNG reader has no /iTXt query: it parses the XMP chunk and gives the properties under /xmp (probe, plan 30 task 2)
        check_xmp_read(f, L"/xmp/");
        // the chunks themselves: every CRC right (a table-driven CRC-32, not the writer's), the iTXt chunk straight after IHDR, keyword and
        // text as written
        const auto bytes = read_file(f);
        CHECK(bytes.size() > 33 && std::memcmp(bytes.data(), "\x89PNG\r\n\x1A\n", 8) == 0);
        uint32_t table[256];
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        auto be32 = [&](size_t at) { return uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 | uint32_t(bytes[at + 2]) << 8 | bytes[at + 3]; };
        std::vector<std::string> kinds;
        bool itxt_ok = false;
        for (size_t at = 8; at + 12 <= bytes.size();) {
            const uint32_t len = be32(at);
            CHECK(at + 12 + len <= bytes.size());
            if (at + 12 + len > bytes.size()) break;
            uint32_t c = 0xFFFFFFFFu;
            for (size_t i = at + 4; i < at + 8 + len; ++i) c = table[(c ^ bytes[i]) & 0xFF] ^ (c >> 8);
            CHECK_EQ(~c, be32(at + 8 + len));
            kinds.emplace_back(reinterpret_cast<const char*>(&bytes[at + 4]), 4);
            if (kinds.back() == "iTXt") {
                const std::string data(reinterpret_cast<const char*>(&bytes[at + 8]), len);
                itxt_ok = data == std::string("XML:com.adobe.xmp") + std::string(5, '\0') + s.xmp;
            }
            at += 12 + len;
        }
        CHECK(itxt_ok);
        CHECK(kinds.size() > 3 && kinds[0] == "IHDR" && kinds[1] == "iTXt" && kinds.back() == "IEND");
        (void)(bits == 8 ? pixels8(f, kW, kH).size() : pixels16(f, kW, kH).size());
    }
}

// ------------------------------------------------------------------------------------------------ pixels
void tiff8_rounding() {
    const auto rgb = gradient();
    const fs::path t = fresh(".tif"), p = fresh(".png");
    otaru::write_image(t, rgb, kW, kH, spec(ImageFormat::Tiff, 8));
    otaru::write_image(p, rgb, kW, kH, spec(ImageFormat::Png, 8));
    const auto tp = pixels8(t, kW, kH), pp = pixels8(p, kW, kH);
    size_t bad = 0;
    for (size_t i = 0; i < rgb.size(); i += 3)
        for (size_t c = 0; c < 3; ++c)
            if (tp[i + 2 - c] != code8(rgb[i + c])) ++bad;   // BGR in the file
    CHECK_EQ(bad, size_t(0));
    CHECK(tp == pp);
    // the edge pixels one by one: 0.5/255 +- 1e-6 -> 0, 1; 1.5/255 +- 1e-6 -> 1, 2; 0; 1; clipped; NaN
    const int want[] = {0, 1, 1, 2, 0, 255, 0, 255, 0};
    for (size_t i = 0; i < 9; ++i) CHECK_EQ(int(tp[(i / 3) * 3 + 2 - i % 3]), want[i]);   // value i = pixel i / 3, channel i % 3, BGR in the file
}

void png8_rounding() {   // write_png8 (the CLI's, Python's) truncates; the export rounds: pixel 1 (0.5/255 + 1e-6) is 0 there and 1 here
    const auto rgb = gradient();
    const fs::path old = fresh(".png"), now = fresh(".png");
    otaru::write_png8(old, rgb, kW, kH);
    otaru::write_image(now, rgb, kW, kH, spec(ImageFormat::Png, 8));
    CHECK_EQ(int(pixels8(old, kW, kH)[1]), 0);   // the first pixel's G is 0.5/255 + 1e-6 (index 1 in BGR too)
    CHECK_EQ(int(pixels8(now, kW, kH)[1]), 1);
}

void png16_icc_dpi() {
    const auto rgb = gradient();
    WriteSpec s = spec(ImageFormat::Png, 16);
    s.space = ExportSpace::DisplayP3, s.dpi = 300;
    const fs::path p = fresh(".png"), t = fresh(".tif");
    otaru::write_image(p, rgb, kW, kH, s);
    s.format = ImageFormat::Tiff;
    otaru::write_image(t, rgb, kW, kH, s);
    CHECK(wic::read_icc(p) == otaru::export_icc(ExportSpace::DisplayP3, s.icc_dir));
    CHECK_NEAR(dpi_of(p), 300.0, 0.1);
    const auto pp = pixels16(p, kW, kH);
    CHECK(pp == pixels16(t, kW, kH));
    size_t bad = 0;
    for (size_t i = 0; i < rgb.size(); ++i)
        if (pp[i] != code16(rgb[i])) ++bad;
    CHECK_EQ(bad, size_t(0));
}

void tiff8_icc_dpi() {
    const auto rgb = gradient();
    WriteSpec s = spec(ImageFormat::Tiff, 8);
    s.space = ExportSpace::AdobeRGB, s.dpi = 240;
    const fs::path t = fresh(".tif");
    otaru::write_image(t, rgb, kW, kH, s);
    CHECK(wic::read_icc(t) == otaru::export_icc(ExportSpace::AdobeRGB, s.icc_dir));
    CHECK_NEAR(dpi_of(t), 240.0, 0.1);
    s.format = ImageFormat::Jpeg;   // JFIF density
    const fs::path j = fresh(".jpg");
    otaru::write_image(j, rgb, kW, kH, s);
    CHECK_NEAR(dpi_of(j), 240.0, 0.1);
}

void prophoto_8bit_refused() {
    const auto rgb = gradient();
    for (ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Tiff, ImageFormat::Png}) {
        WriteSpec s = spec(f, 8);
        s.space = ExportSpace::ProPhotoRGB;
        const fs::path p = fresh(".x");
        CHECK(throws<std::invalid_argument>([&] { otaru::write_image(p, rgb, kW, kH, s); }));
        CHECK(!fs::exists(p) && !has_leftover(p));
    }
    for (ImageFormat f : {ImageFormat::Tiff, ImageFormat::Png}) {
        WriteSpec s = spec(f, 16);
        s.space = ExportSpace::ProPhotoRGB;
        const fs::path p = fresh(".x");
        otaru::write_image(p, rgb, kW, kH, s);
        CHECK(wic::read_icc(p) == otaru::export_icc(ExportSpace::ProPhotoRGB, s.icc_dir));
    }
}

void invalid_args() {
    const auto rgb = gradient();
    const fs::path p = fresh(".x");
    auto bad = [&](WriteSpec s, std::span<const float> px = {}, int w = kW, int h = kH) {
        const bool t = throws<std::invalid_argument>([&] { otaru::write_image(p, px.empty() ? std::span<const float>(rgb) : px, w, h, s); });
        CHECK(!fs::exists(p) && !has_leftover(p));
        return t;
    };
    CHECK(bad(spec(ImageFormat::Jpeg), {}, 0, kH));
    CHECK(bad(spec(ImageFormat::Jpeg), std::span<const float>(rgb).first(10)));
    WriteSpec s = spec(ImageFormat::Jpeg);
    s.quality = 0;
    CHECK(bad(s));
    s.quality = 101;
    CHECK(bad(s));
    s = spec(ImageFormat::Jpeg);
    s.bits = 16;
    CHECK(bad(s));
    s = spec(ImageFormat::Tiff);
    s.bits = 12;
    CHECK(bad(s));
    s = spec(ImageFormat::Png);
    s.bits = 4;
    CHECK(bad(s));
    s = spec(ImageFormat::Png);
    s.xmp.assign(otaru::kXmpMax + 1, 'x');
    CHECK(bad(s));
    s.xmp.assign(otaru::kXmpMax, 'x');   // exactly the limit is accepted (not a packet, but the writer does not parse it)
    otaru::write_image(p, rgb, kW, kH, s);
    CHECK(fs::exists(p));
    // JPEG: the limit is the 16-bit segment length (2 + 29 + 65,000); a real packet of exactly that size is written and read back
    otaru::XmpFields big;
    big.title = L"x";
    std::string packet = otaru::xmp_packet(big);
    CHECK(packet.size() < otaru::kXmpMax);
    big.title.assign(packet.size() < otaru::kXmpMax ? otaru::kXmpMax - packet.size() + 1 : 1, L'x');
    packet = otaru::xmp_packet(big);
    CHECK_EQ(packet.size(), otaru::kXmpMax);
    WriteSpec j = spec(ImageFormat::Jpeg);
    j.xmp = packet;
    const fs::path jp = fresh(".jpg");
    otaru::write_image(jp, rgb, kW, kH, j);
    const auto bytes = read_file(jp);
    CHECK(contains(std::string(bytes.begin(), bytes.end()), packet));
    const auto t = wic::read_text(jp, L"/xmp/dc:title");
    CHECK(t && t->size() == big.title.size());
}

// ------------------------------------------------------------------------------------------------ EXIF
void gps_written() {
    const auto rgb = gradient();
    const ExifTags exif = {ascii(true, 0x010F, "TESTMAKE"),
                           bytes_gps(0x0000, {2, 3, 0, 0}),
                           ascii(false, 0x0001, "N", true),
                           rationals(false, 0x0002, {{35, 1}, {0, 1}, {1234, 100}}, true),
                           ascii(false, 0x0003, "E", true),
                           rationals(false, 0x0004, {{139, 1}, {45, 1}, {5000, 100}}, true)};
    WriteSpec s = spec(ImageFormat::Jpeg);
    s.exif = &exif;
    const fs::path j = fresh(".jpg");
    otaru::write_image(j, rgb, kW, kH, s);
    CHECK(wic::read_text(j, L"/app1/ifd/gps/{ushort=2}") == std::optional<std::wstring>(L"35/1,0/1,1234/100"));
    CHECK(wic::read_text(j, L"/app1/ifd/gps/{ushort=4}") == std::optional<std::wstring>(L"139/1,45/1,5000/100"));
    CHECK(wic::read_text(j, L"/app1/ifd/gps/{ushort=1}") == std::optional<std::wstring>(L"N"));
    CHECK(wic::read_text(j, L"/app1/ifd/gps/{ushort=3}") == std::optional<std::wstring>(L"E"));
    CHECK(wic::read_text(j, L"/app1/ifd/gps/{ushort=0}") == std::optional<std::wstring>(L"2,3,0,0"));
    CHECK(wic::read_text(j, L"/app1/ifd/{ushort=1}") == std::nullopt);   // a GPS id is never an IFD0 entry
    s.format = ImageFormat::Tiff;
    const fs::path t = fresh(".tif");
    otaru::write_image(t, rgb, kW, kH, s);
    CHECK(wic::read_text(t, L"/ifd/gps/{ushort=2}") == std::optional<std::wstring>(L"35/1,0/1,1234/100"));
    CHECK(wic::read_text(t, L"/ifd/gps/{ushort=1}") == std::optional<std::wstring>(L"N"));
    // PNG: no EXIF at all
    s.format = ImageFormat::Png;
    const fs::path p = fresh(".png");
    otaru::write_image(p, rgb, kW, kH, s);
    CHECK(wic::read_text(p, L"/ifd/gps/{ushort=2}") == std::nullopt);
    const auto bytes = read_file(p);
    CHECK(!contains(std::string(bytes.begin(), bytes.end()), "TESTMAKE"));
}

void serials_written() {
    const auto rgb = gradient();
    const ExifTags exif = {ascii(false, 0xA431, "1234567"), ascii(false, 0xA435, "LS-9")};
    WriteSpec s = spec(ImageFormat::Jpeg);
    s.exif = &exif;
    const fs::path j = fresh(".jpg");
    otaru::write_image(j, rgb, kW, kH, s);
    CHECK(wic::read_text(j, L"/app1/ifd/exif/{ushort=42033}") == std::optional<std::wstring>(L"1234567"));
    CHECK(wic::read_text(j, L"/app1/ifd/exif/{ushort=42037}") == std::optional<std::wstring>(L"LS-9"));
    s.format = ImageFormat::Tiff;
    const fs::path t = fresh(".tif");
    otaru::write_image(t, rgb, kW, kH, s);
    CHECK(wic::read_text(t, L"/ifd/exif/{ushort=42033}") == std::optional<std::wstring>(L"1234567"));
    CHECK(wic::read_text(t, L"/ifd/exif/{ushort=42037}") == std::optional<std::wstring>(L"LS-9"));
}

void artist_copyright_written() {
    const auto rgb = gradient();
    const ExifTags exif = {ascii(true, 0x013B, "Jung"), ascii(true, 0x8298, "(c) 2026 Jung"), ascii(true, 0x010E, "a caption")};
    WriteSpec s = spec(ImageFormat::Jpeg);
    s.exif = &exif;
    const fs::path j = fresh(".jpg");
    otaru::write_image(j, rgb, kW, kH, s);
    CHECK(wic::read_text(j, L"/app1/ifd/{ushort=315}") == std::optional<std::wstring>(L"Jung"));
    CHECK(wic::read_text(j, L"/app1/ifd/{ushort=33432}") == std::optional<std::wstring>(L"(c) 2026 Jung"));
    CHECK(wic::read_text(j, L"/app1/ifd/{ushort=270}") == std::optional<std::wstring>(L"a caption"));
    s.format = ImageFormat::Tiff;
    const fs::path t = fresh(".tif");
    otaru::write_image(t, rgb, kW, kH, s);
    CHECK(wic::read_text(t, L"/ifd/{ushort=315}") == std::optional<std::wstring>(L"Jung"));
    CHECK(wic::read_text(t, L"/ifd/{ushort=33432}") == std::optional<std::wstring>(L"(c) 2026 Jung"));
}

void private_still_blocked() {
    const auto rgb = gradient();
    const ExifTags exif = {ascii(true, 0x010F, "TESTMAKE"),
                           long_tag(true, 0x8825, 1234),   // GPSInfo: the original's IFD pointer value
                           ascii(false, 0xA420, "UNIQUEID0123456789"),
                           ascii(false, 0xA430, "CAMERA OWNER"),
                           ascii(false, 0x927C, "MAKERNOTEBYTES")};
    for (ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Tiff}) {
        WriteSpec s = spec(f);
        s.exif = &exif;
        const fs::path p = fresh(".x");
        otaru::write_image(p, rgb, kW, kH, s);
        const std::wstring root = f == ImageFormat::Jpeg ? L"/app1/ifd" : L"/ifd";
        CHECK(wic::read_text(p, root + L"/{ushort=271}") == std::optional<std::wstring>(L"TESTMAKE"));   // the rest went through
        CHECK(wic::read_text(p, root + L"/{ushort=34853}") == std::nullopt);
        for (int id : {42016, 42032, 37500}) CHECK(wic::read_text(p, root + L"/exif/{ushort=" + std::to_wstring(id) + L"}") == std::nullopt);
        CHECK(wic::read_text(p, root + L"/gps/{ushort=0}") == std::nullopt);
        const auto bytes = read_file(p);
        const std::string all(bytes.begin(), bytes.end());
        CHECK(!contains(all, "UNIQUEID") && !contains(all, "CAMERA OWNER") && !contains(all, "MAKERNOTEBYTES"));
    }
}

void no_exif_block() {
    const auto rgb = gradient();
    for (ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Tiff}) {
        WriteSpec s = spec(f, 8);
        s.dpi = 300;
        s.space = ExportSpace::DisplayP3;
        const fs::path p = fresh(".x");
        otaru::write_image(p, rgb, kW, kH, s);   // exif null, xmp empty
        const std::wstring root = f == ImageFormat::Jpeg ? L"/app1/ifd" : L"/ifd";
        for (int id : {271, 274, 305, 306}) CHECK(wic::read_text(p, root + L"/{ushort=" + std::to_wstring(id) + L"}") == std::nullopt);
        CHECK(wic::read_text(p, root + L"/exif/{ushort=40962}") == std::nullopt);   // PixelXDimension
        if (f == ImageFormat::Jpeg) {   // no XMP block at all (not only no title)
            const auto bytes = read_file(p);
            const std::string all(bytes.begin(), bytes.end());
            CHECK(!contains(all, "ns.adobe.com/xap"));
        } else {
            CHECK(wic::read_text(p, L"/ifd/{ushort=700}") == std::nullopt);   // XMLPacket
        }
        CHECK(wic::read_icc(p) == otaru::export_icc(ExportSpace::DisplayP3, s.icc_dir));
        CHECK_NEAR(dpi_of(p), 300.0, 0.1);
    }
}

void old_writers_same() {   // the thin writers keep what they wrote: the EXIF list with OTARU's four, ICC, pixels
    const auto rgb = gradient();
    const ExifTags exif = camera_exif();
    const fs::path j = fresh(".jpg"), t = fresh(".tif");
    otaru::write_jpeg8(j, rgb, kW, kH, 95, exif);
    otaru::write_tiff16(t, rgb, kW, kH, exif);
    for (const fs::path& p : {j, t}) {
        const std::wstring root = p == j ? L"/app1/ifd" : L"/ifd";
        auto text = [&](const wchar_t* q) { return wic::read_text(p, root + q); };
        CHECK(text(L"/{ushort=271}") == std::optional<std::wstring>(L"TESTMAKE"));
        CHECK(text(L"/{ushort=272}") == std::optional<std::wstring>(L"TESTMODEL"));
        CHECK(text(L"/exif/{ushort=36867}") == std::optional<std::wstring>(L"2026:11:14 10:20:30"));
        CHECK(text(L"/exif/{ushort=33434}") == std::optional<std::wstring>(L"1/60"));
        CHECK(text(L"/exif/{ushort=42034}") == std::optional<std::wstring>(L"24/1,70/1,28/10,28/10"));
        CHECK(text(L"/{ushort=274}") == std::optional<std::wstring>(L"1"));
        CHECK(text(L"/{ushort=305}") == std::optional<std::wstring>(L"OTARU"));
        CHECK(text(L"/exif/{ushort=40962}") == std::optional<std::wstring>(std::to_wstring(kW)));
        CHECK(text(L"/exif/{ushort=40963}") == std::optional<std::wstring>(std::to_wstring(kH)));
        const auto dt = text(L"/{ushort=306}");
        CHECK(dt && dt->size() == 19);
        for (const wchar_t* q : {L"/{ushort=315}", L"/{ushort=33432}", L"/{ushort=34853}", L"/exif/{ushort=42033}", L"/exif/{ushort=42037}", L"/gps/{ushort=2}"})
            CHECK(!text(q));
        CHECK(wic::read_icc(p) == otaru::icc_srgb_v2());
        CHECK(!wic::read_text(p, p == j ? L"/xmp/dc:title" : L"/ifd/xmp/dc:title"));
    }
    const auto tp = pixels16(t, kW, kH);
    size_t bad = 0;
    for (size_t i = 0; i < rgb.size(); ++i)
        if (tp[i] != code16(rgb[i])) ++bad;
    CHECK_EQ(bad, size_t(0));
    // write_jpeg8: the expected codes at quality 100 (4:4:4), within the codec's error
    const fs::path jq = fresh(".jpg");
    otaru::write_jpeg8(jq, rgb, kW, kH, 100, exif);
    const auto jp = pixels8(jq, kW, kH);
    int worst = 0;
    for (size_t i = 0; i < rgb.size(); i += 3)
        for (size_t c = 0; c < 3; ++c) worst = std::max(worst, std::abs(int(jp[i + 2 - c]) - int(code8(rgb[i + c]))));
    CHECK(worst <= 8);
}

void write_file_size_checked() {   // wic::write_file refuses bytes that do not fit the size and bits (a 16-bit buffer with bits left at 8 would scramble)
    const fs::path p = fresh(".tif");
    std::vector<uint16_t> px(size_t(kW) * kH * 3, 1000);
    wic::Options o;
    o.container = wic::Container::Tiff;   // bits 8: 3 bytes a pixel expected, 6 given
    CHECK(throws<std::invalid_argument>([&] { wic::write_file(p, px.data(), px.size() * 2, kW, kH, o); }));
    CHECK(!fs::exists(p) && !has_leftover(p));
    o.container = wic::Container::Png;
    o.bits = 16;
    CHECK(throws<std::invalid_argument>([&] { wic::write_file(p, px.data(), px.size() * 2 - 2, kW, kH, o); }));
    o.container = wic::Container::Jpeg;   // Jpeg ignores bits: always 3 bytes a pixel
    CHECK(throws<std::invalid_argument>([&] { wic::write_file(p, px.data(), px.size() * 2, kW, kH, o); }));
    const std::string big(otaru::kXmpMax + 1, 'x');
    std::vector<uint8_t> px8(size_t(kW) * kH * 3, 7);
    o.xmp = &big;
    CHECK(throws<std::invalid_argument>([&] { wic::write_file(p, px8.data(), px8.size(), kW, kH, o); }));
    CHECK(!fs::exists(p) && !has_leftover(p));
    o.xmp = nullptr;
    wic::write_file(p, px8.data(), px8.size(), kW, kH, o);   // the right size writes
    CHECK(fs::exists(p));
}

// ------------------------------------------------------------------------------------------------ files
void splice_fails_no_file() {
    const auto rgb = gradient();
    for (ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Png}) {
        WriteSpec s = spec(f);
        s.xmp = otaru::xmp_packet(sample_fields());
        const fs::path p = fresh(".x");
        wic::splice_fail_for_test();
        CHECK(throws<std::runtime_error>([&] { otaru::write_image(p, rgb, kW, kH, s); }));
        CHECK(!fs::exists(p));
        CHECK(!fs::exists(fs::path(p) += ".otaru-tmp"));
        CHECK(!fs::exists(fs::path(p) += ".otaru-tmp2"));
        otaru::write_image(p, rgb, kW, kH, s);   // the hook was once only; the same path writes now
        CHECK(fs::exists(p) && !has_leftover(p));
    }
}

void exists_refused() {
    const auto rgb = gradient();
    for (ImageFormat f : {ImageFormat::Jpeg, ImageFormat::Tiff, ImageFormat::Png}) {
        const fs::path p = fresh(".x");
        {
            std::ofstream o(p, std::ios::binary);
            o << "keep me";
        }
        const auto before = read_file(p);
        WriteSpec s = spec(f);
        s.xmp = otaru::xmp_packet(sample_fields());
        CHECK(throws<std::runtime_error>([&] { otaru::write_image(p, rgb, kW, kH, s); }));
        CHECK(read_file(p) == before);
        CHECK(!has_leftover(p));
    }
}

// ------------------------------------------------------------------------------------------------ perf
double ms_of(const std::function<void()>& f) {
    const auto t0 = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
double median3(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[1];
}

void perf() {   // R18: B1 write_jpeg8, I1 write_image JPEG + EXIF + XMP, B2 write_tiff16, I2 TIFF 16 + XMP, I2b TIFF 8, I3 PNG 8 / PNG 16 + XMP
    const int W = 6000, H = 4000;
    std::vector<float> rgb(size_t(W) * H * 3);
    for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = float((i * 2654435761u >> 8) & 0xFFFF) / 65535.0f * 0.9f + 0.05f * float(i % 3);
    const ExifTags exif = camera_exif();
    otaru::XmpFields fields = sample_fields();
    for (int i = 0; i < 150; ++i) fields.subject.push_back(L"keyword-number-" + std::to_wstring(i));
    const std::string xmp = otaru::xmp_packet(fields);
    std::printf("perf: xmp %zu bytes\n", xmp.size());
    const fs::path f = g_dir / "perf.out";
    auto run = [&](const std::function<void()>& w) {
        fs::remove(f);
        const double ms = ms_of(w);
        fs::remove(f);
        return ms;
    };
    auto b1 = [&] { otaru::write_jpeg8(f, rgb, W, H, 95, {}); };
    auto b2 = [&] { otaru::write_tiff16(f, rgb, W, H, {}); };
    auto i1 = [&] {
        WriteSpec s = spec(ImageFormat::Jpeg);
        s.exif = &exif, s.xmp = xmp;
        otaru::write_image(f, rgb, W, H, s);
    };
    auto i2 = [&] {
        WriteSpec s = spec(ImageFormat::Tiff, 16);
        s.exif = &exif, s.xmp = xmp;
        otaru::write_image(f, rgb, W, H, s);
    };
    auto i2b = [&] { otaru::write_image(f, rgb, W, H, spec(ImageFormat::Tiff, 8)); };
    auto png8 = [&] { otaru::write_image(f, rgb, W, H, spec(ImageFormat::Png, 8)); };
    auto png16 = [&] {
        WriteSpec s = spec(ImageFormat::Png, 16);
        s.xmp = xmp;
        otaru::write_image(f, rgb, W, H, s);
    };
    std::vector<double> vb1, vi1, vb2, vi2, vi2b, v8, v16;
    for (int r = 0; r < 3; ++r) {   // B I, I B, B I
        if (r % 2 == 0) vb1.push_back(run(b1)), vi1.push_back(run(i1)), vb2.push_back(run(b2)), vi2.push_back(run(i2));
        else vi1.push_back(run(i1)), vb1.push_back(run(b1)), vi2.push_back(run(i2)), vb2.push_back(run(b2));
        vi2b.push_back(run(i2b)), v8.push_back(run(png8)), v16.push_back(run(png16));
    }
    const double mb1 = median3(vb1), mi1 = median3(vi1), mb2 = median3(vb2), mi2 = median3(vi2);
    std::printf("perf: b1_ms=%.1f i1_ms=%.1f i1_over_b1=%.3f b2_ms=%.1f i2_ms=%.1f i2_over_b2=%.3f i2b_ms=%.1f png8_ms=%.1f png16_ms=%.1f\n", mb1,
                mi1, mi1 / mb1, mb2, mi2, mi2 / mb2, median3(vi2b), median3(v8), median3(v16));
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
#endif
    g_dir = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "otaru_export_formats";
    fs::remove_all(g_dir);
    fs::create_directories(g_dir);
    try {
        if (argc > 2 && std::string(argv[2]) == "--perf") {
            perf();
        } else {
            xmp_packet_text();
            xmp_escape();
            jpeg_xmp_read_back();
            tiff_xmp_read_back();
            png_xmp_read_back();
            tiff8_rounding();
            png8_rounding();
            png16_icc_dpi();
            tiff8_icc_dpi();
            prophoto_8bit_refused();
            invalid_args();
            gps_written();
            serials_written();
            artist_copyright_written();
            private_still_blocked();
            no_exif_block();
            old_writers_same();
            write_file_size_checked();
            splice_fails_no_file();
            exists_refused();
        }
    } catch (const std::exception& e) {
        std::cerr << "threw: " << e.what() << "\n";
        CHECK(false);
    }
    return check_result();
}
