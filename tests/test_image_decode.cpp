// image_decode (plan 17 task 3, P17-R2..R10): JPEG, TIFF, PNG and HEIC through WIC. The files are made here (build/.../image_decode, names fixed:
// tasks 4-6 read them) with the exporter and with WIC directly; the public samples (S1..S4, tests only, never in the repo) are used when
// their folder is there.
// argv: <scratch dir> <image samples dir or -> <CC0 RAW samples dir or ->
#include "check.hpp"
#include "engine/geometry.hpp"
#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "export/image_writer.hpp"
#include "raw/image_decode.hpp"
#include "raw/image_exif_find.hpp"

#include <zlib.h>

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#else
#include "picture_mac.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace otaru;
using namespace otaru::raw;
using Bytes = std::vector<uint8_t>;

namespace {

Bytes slurp(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void spit(const fs::path& f, const Bytes& b) {
    std::ofstream out(f, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

template <class F>
std::string refused(F fn) {   // the RawError text, "" when nothing was thrown
    try {
        fn();
    } catch (const RawError& e) {
        return e.what();
    }
    return {};
}
bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// ---- the pictures ----------------------------------------------------------------------------------------------------------

constexpr int W = 64, H = 48;
std::vector<float> gradient(int w, int h) {   // B = 4x, G = 5y, R = 128, as 8-bit codes
    std::vector<float> v(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t(y) * w + x) * 3;
            v[i] = 128 / 255.0f, v[i + 1] = 5 * y / 255.0f, v[i + 2] = 4 * x / 255.0f;
        }
    return v;
}
std::vector<uint16_t> codes16(int w, int h) {   // 16-bit codes that are not 8-bit codes widened
    std::vector<uint16_t> v(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = (size_t(y) * w + x) * 3;
            v[i] = uint16_t(1000 + 997 * x + 3 * y), v[i + 1] = uint16_t(800 + 1203 * y + x), v[i + 2] = uint16_t(65535 - 41 * (x + y) * 7);
        }
    return v;
}
std::vector<float> to_float16(const std::vector<uint16_t>& c) {
    std::vector<float> f(c.size());
    for (size_t i = 0; i < c.size(); ++i) f[i] = c[i] / 65535.0f;
    return f;
}

// The JPEG with its EXIF Orientation SHORT set to v (the same bit stream otherwise).
Bytes with_orientation(Bytes b, int v) {
    for (size_t i = 2; i + 10 < b.size();) {
        const size_t len = size_t(b[i + 2]) << 8 | b[i + 3];
        if (b[i + 1] == 0xE1 && std::memcmp(&b[i + 4], "Exif\0\0", 6) == 0) {
            const size_t t = i + 10;
            const bool le = b[t] == 'I';
            auto u16 = [&](size_t o) { return le ? b[t + o] | b[t + o + 1] << 8 : b[t + o] << 8 | b[t + o + 1]; };
            const size_t ifd = size_t(le ? b[t + 4] | b[t + 5] << 8 : b[t + 6] << 8 | b[t + 7]);
            const size_t n = size_t(u16(ifd));
            for (size_t k = 0; k < n; ++k) {
                const size_t e = ifd + 2 + 12 * k;
                if (u16(e) != 0x0112) continue;
                b[t + e + 8] = uint8_t(le ? v : 0), b[t + e + 9] = uint8_t(le ? 0 : v);
                return b;
            }
        }
        i += 2 + len;
    }
    return {};
}

// ---- WIC, directly (the exporter writes none of these) ----------------------------------------------------------------------

#ifdef _WIN32
struct Rel {
    void operator()(IUnknown* p) const { p->Release(); }
};
template <class T>
using Ptr = std::unique_ptr<T, Rel>;

// One frame written with the encoder of `container`; false when the encoder does not take `fmt` as it is.
bool wic_write(const fs::path& path, const GUID& container, const GUID& fmt, int w, int h, UINT stride, const Bytes& px,
               const std::vector<WICColor>* palette = nullptr, const Bytes* icc = nullptr) {
    fs::remove(path);
    IWICImagingFactory* f = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    Ptr<IWICImagingFactory> factory(f);
    IWICStream* s = nullptr;
    if (FAILED(factory->CreateStream(&s))) return false;
    Ptr<IWICStream> stream(s);
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    IWICBitmapEncoder* e = nullptr;
    if (FAILED(factory->CreateEncoder(container, nullptr, &e))) return false;
    Ptr<IWICBitmapEncoder> enc(e);
    if (FAILED(enc->Initialize(stream.get(), WICBitmapEncoderNoCache))) return false;
    IWICBitmapFrameEncode* fr = nullptr;
    IPropertyBag2* bag = nullptr;
    if (FAILED(enc->CreateNewFrame(&fr, &bag))) return false;
    Ptr<IWICBitmapFrameEncode> frame(fr);
    Ptr<IPropertyBag2> props(bag);
    bool ok = SUCCEEDED(frame->Initialize(props.get())) && SUCCEEDED(frame->SetSize(UINT(w), UINT(h)));
    WICPixelFormatGUID got = fmt;
    ok = ok && SUCCEEDED(frame->SetPixelFormat(&got)) && IsEqualGUID(got, fmt);
    if (ok && palette) {
        IWICPalette* p = nullptr;
        ok = SUCCEEDED(factory->CreatePalette(&p));
        Ptr<IWICPalette> pal(p);
        ok = ok && SUCCEEDED(pal->InitializeCustom(const_cast<WICColor*>(palette->data()), UINT(palette->size()))) && SUCCEEDED(frame->SetPalette(pal.get()));
    }
    if (ok && icc) {
        IWICColorContext* c = nullptr;
        ok = SUCCEEDED(factory->CreateColorContext(&c));
        Ptr<IWICColorContext> ctx(c);
        ok = ok && SUCCEEDED(ctx->InitializeFromMemory(icc->data(), UINT(icc->size())));
        IWICColorContext* list[] = {ctx.get()};
        ok = ok && SUCCEEDED(frame->SetColorContexts(1, list));
    }
    ok = ok && SUCCEEDED(frame->WritePixels(UINT(h), stride, UINT(px.size()), const_cast<BYTE*>(px.data()))) && SUCCEEDED(frame->Commit()) &&
         SUCCEEDED(enc->Commit());
    frame.reset(), props.reset(), enc.reset(), stream.reset();   // the file is closed before it can be removed
    std::error_code ec;
    if (!ok) fs::remove(path, ec);
    return ok;
}
#else   // the same files made by ImageIO, under WIC's names
using UINT = unsigned;
using WICColor = uint32_t;
struct Format {
    size_t bits, channels;
    uint32_t info;
};
constexpr Format GUID_WICPixelFormat16bppGray{16, 1, uint32_t(kCGImageAlphaNone) | uint32_t(kCGImageByteOrder16Little)}, GUID_WICPixelFormat8bppGray{8, 1, kCGImageAlphaNone},
    GUID_WICPixelFormat64bppRGBA{16, 4, uint32_t(kCGImageAlphaLast) | uint32_t(kCGImageByteOrder16Little)}, GUID_WICPixelFormat8bppIndexed{8, 1, kCGImageAlphaNone},
    GUID_WICPixelFormat32bppBGRA{8, 4, uint32_t(kCGImageAlphaFirst) | uint32_t(kCGImageByteOrder32Little)}, GUID_WICPixelFormat24bppBGR{8, 3, kCGImageAlphaNone},
    GUID_WICPixelFormat32bppCMYK{8, 4, kCGImageAlphaNone};
const CFStringRef GUID_ContainerFormatPng = CFSTR("public.png"), GUID_ContainerFormatJpeg = CFSTR("public.jpeg"), GUID_ContainerFormatHeif = CFSTR("public.heic");
bool wic_write(const fs::path& path, CFStringRef container, const Format& f, int w, int h, UINT stride, Bytes px, const std::vector<WICColor>* palette = nullptr) {
    fs::remove(path);
    if (f.channels == 3)
        for (size_t i = 0; i + 2 < px.size(); i += 3) std::swap(px[i], px[i + 2]);   // CoreGraphics has no B G R
    return picture::write(path, container, w, h, f.bits, f.channels, stride, CGBitmapInfo(f.info), px, palette);
}
#endif

// A TIFF block (II, little endian) with Orientation `orientation`, ISO 400 and a DateTimeOriginal, as the payload of a PNG eXIf chunk.
Bytes exif_block(int orientation) {
    Bytes b = {'I', 'I', 42, 0, 8, 0, 0, 0};
    auto put16 = [&](uint32_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); };
    auto put32 = [&](uint32_t v) { put16(v & 0xFFFF), put16(v >> 16); };
    put16(2);   // IFD0: Orientation, ExifIFD
    put16(0x0112), put16(3), put32(1), put16(uint32_t(orientation)), put16(0);
    put16(0x8769), put16(4), put32(1), put32(8 + 2 + 24 + 4);
    put32(0);
    put16(2);   // Exif IFD: ISOSpeedRatings, DateTimeOriginal (at 8 + 2 + 24 + 4 + 2 + 24 + 4)
    put16(0x8827), put16(3), put32(1), put16(400), put16(0);
    put16(0x9003), put16(2), put32(20), put32(8 + 2 + 24 + 4 + 2 + 24 + 4);
    put32(0);
    for (char c : std::string("2026:12:05 10:00:00")) b.push_back(uint8_t(c));
    b.push_back(0);
    return b;
}
// The PNG with an eXIf chunk after its IHDR.
Bytes png_with_exif(const Bytes& png, const Bytes& block) {
    Bytes chunk(4, 0);
    for (int i = 0; i < 4; ++i) chunk[size_t(i)] = uint8_t(block.size() >> (24 - 8 * i));
    for (char c : std::string("eXIf")) chunk.push_back(uint8_t(c));
    chunk.insert(chunk.end(), block.begin(), block.end());
    const uLong crc = crc32(crc32(0, nullptr, 0), chunk.data() + 4, uInt(chunk.size() - 4));
    for (int i = 0; i < 4; ++i) chunk.push_back(uint8_t(crc >> (24 - 8 * i)));
    Bytes out(png.begin(), png.begin() + 8 + 25);   // signature + IHDR (4 + 4 + 13 + 4)
    out.insert(out.end(), chunk.begin(), chunk.end());
    out.insert(out.end(), png.begin() + 8 + 25, png.end());
    return out;
}

// ---- the block finders on bad bytes (raw/image_exif_find.hpp) --------------------------------------------------------------------

struct MemSource : detail::ByteSource {
    const Bytes& b;
    mutable int oob = 0;   // requests for bytes outside the data
    explicit MemSource(const Bytes& bytes) : b(bytes) {}
    uint64_t size() const override { return b.size(); }
    void read(uint64_t off, size_t len, uint8_t* out) const override {
        if (off > b.size() || len > b.size() - off) {
            ++oob;
            throw RawError("test: read outside the data");
        }
        if (len) std::memcpy(out, b.data() + off, len);
    }
};
using Finder = detail::ByteVec (*)(const detail::ByteSource&);
// true when the finder neither threw nor asked for a byte outside the data
bool survives(Finder f, const Bytes& data) {
    MemSource s(data);
    try {
        f(s);
    } catch (...) {
        return false;
    }
    return s.oob == 0;
}
// `good` gives a block; cut at many offsets, and with single bytes of its first 400 set to 0, 0x7F and 0xFF (lengths, counts, offsets): never a throw, never a read outside
int fuzz(Finder f, const Bytes& good) {
    int bad = 0, runs = 0;
    for (size_t n = 0; n <= good.size(); n += n < 700 ? 1 : std::max<size_t>(1, good.size() / 40)) {
        ++runs;
        bad += !survives(f, Bytes(good.begin(), good.begin() + long(n)));
    }
    for (size_t i = 0; i < std::min<size_t>(good.size(), 400); ++i)
        for (uint8_t v : {uint8_t(0), uint8_t(0x7F), uint8_t(0xFF)}) {
            Bytes b = good;
            b[i] = v;
            ++runs;
            bad += !survives(f, b);
        }
    std::printf("  %d corrupt inputs, %d bad\n", runs, bad);
    return bad;
}

Bytes be_bytes(uint64_t v, int w) {
    Bytes b;
    for (int i = w - 1; i >= 0; --i) b.push_back(uint8_t(v >> (8 * i)));
    return b;
}
Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes r;
    for (const Bytes& p : parts) r.insert(r.end(), p.begin(), p.end());
    return r;
}
Bytes box(const char* type, const Bytes& payload) {
    return cat({be_bytes(8 + payload.size(), 4), Bytes(type, type + 4), payload});
}
Bytes heic_ftyp() { return box("ftyp", Bytes{'h', 'e', 'i', 'c', 0, 0, 0, 0, 'm', 'i', 'f', '1'}); }
// ftyp + meta{iinf (one Exif item), iloc} + mdat{lead 0, tiff}: a HEIC for the finder only (no picture). The iloc has a first item
// (id 1) and then the Exif item (id `exif_id`).
Bytes heic_with_exif(const Bytes& tiff, int iloc_ver, int iinf_ver, int infe_ver, uint32_t exif_id) {
    const Bytes infe = box("infe", cat({Bytes{uint8_t(infe_ver), 0, 0, 0}, be_bytes(exif_id, infe_ver == 2 ? 2 : 4), Bytes{0, 0}, Bytes{'E', 'x', 'i', 'f', 0}}));
    const Bytes iinf = box("iinf", cat({Bytes{uint8_t(iinf_ver), 0, 0, 0}, iinf_ver == 0 ? be_bytes(1, 2) : be_bytes(1, 4), infe}));
    auto iloc_for = [&](uint32_t offset) {
        auto item = [&](uint32_t id, uint32_t off, uint32_t len) {
            return cat({be_bytes(id, iloc_ver < 2 ? 2 : 4), iloc_ver >= 1 ? be_bytes(0, 2) : Bytes{}, be_bytes(0, 2), be_bytes(1, 2), be_bytes(off, 4), be_bytes(len, 4)});
        };
        return box("iloc", cat({Bytes{uint8_t(iloc_ver), 0, 0, 0, 0x44, 0}, iloc_ver < 2 ? be_bytes(2, 2) : be_bytes(2, 4), item(1, 0, 10),
                                item(exif_id, offset, uint32_t(4 + tiff.size()))}));
    };
    const size_t head = heic_ftyp().size() + box("meta", cat({Bytes{0, 0, 0, 0}, iinf, iloc_for(0)})).size() + 8;
    return cat({heic_ftyp(), box("meta", cat({Bytes{0, 0, 0, 0}, iinf, iloc_for(uint32_t(head))})), box("mdat", cat({Bytes{0, 0, 0, 0}, tiff}))});
}
// ftyp + meta{iinf (Exif id 1), iloc with the given payload after its version byte and flags}
Bytes heic_with_iloc(const Bytes& iloc_after_flags, int iloc_ver) {
    const Bytes infe = box("infe", cat({Bytes{2, 0, 0, 0}, be_bytes(1, 2), Bytes{0, 0}, Bytes{'E', 'x', 'i', 'f', 0}}));
    const Bytes iinf = box("iinf", cat({Bytes{0, 0, 0, 0}, be_bytes(1, 2), infe}));
    return cat({heic_ftyp(), box("meta", cat({Bytes{0, 0, 0, 0}, iinf, box("iloc", cat({Bytes{uint8_t(iloc_ver), 0, 0, 0}, iloc_after_flags}))}))});
}

// The TIFF file with its IFD0 Orientation SHORT set to v.
Bytes tiff_with_orientation(Bytes b, int v) {
    const bool le = b[0] == 'I';
    auto u16 = [&](size_t o) { return le ? b[o] | b[o + 1] << 8 : b[o] << 8 | b[o + 1]; };
    const size_t ifd = size_t(le ? b[4] | b[5] << 8 | b[6] << 16 | b[7] << 24 : b[4] << 24 | b[5] << 16 | b[6] << 8 | b[7]);
    for (size_t k = 0, n = size_t(u16(ifd)); k < n; ++k) {
        const size_t e = ifd + 2 + 12 * k;
        if (u16(e) == 0x0112) {
            b[e + 8] = uint8_t(le ? v : 0), b[e + 9] = uint8_t(le ? 0 : v);
            return b;
        }
    }
    return {};
}

// A HEIC (S3) with an Exif item added: an infe in iinf, an item in iloc, the data in a new mdat at the end; every iloc offset moved by
// what was inserted. {} when the file's iloc is not in a shape this handles (offset and length 4 bytes, version 0..2, base 0 or 4 bytes).
Bytes splice_exif(Bytes d, const Bytes& tiff) {
    struct Bx { size_t at = 0, data = 0, end = 0; };
    auto u32 = [&](size_t o) { return size_t(d[o]) << 24 | size_t(d[o + 1]) << 16 | size_t(d[o + 2]) << 8 | d[o + 3]; };
    auto put32 = [&](size_t o, size_t v) { for (int i = 0; i < 4; ++i) d[o + size_t(i)] = uint8_t(v >> (24 - 8 * i)); };
    auto child = [&](size_t lo, size_t hi, const char* t, Bx& o) {
        for (size_t at = lo; at + 8 <= hi;) {
            const size_t size = u32(at);
            if (size < 8 || at + size > hi) return false;
            if (std::memcmp(&d[at + 4], t, 4) == 0) return o = {at, at + 8, at + size}, true;
            at += size;
        }
        return false;
    };
    const size_t original = d.size();
    Bx meta, iinf, iloc;
    if (!child(0, d.size(), "meta", meta) || !child(meta.data + 4, meta.end, "iinf", iinf) || !child(meta.data + 4, meta.end, "iloc", iloc)) return {};
    const int ver = d[iloc.data];
    const int osz = d[iloc.data + 4] >> 4, lsz = d[iloc.data + 4] & 15, bsz = d[iloc.data + 5] >> 4, isz = ver >= 1 ? d[iloc.data + 5] & 15 : 0;
    if (ver > 2 || osz != 4 || lsz != 4 || (bsz != 0 && bsz != 4) || isz != 0) return {};
    const size_t count_at = iloc.data + 6, id_size = ver < 2 ? 2 : 4;
    const size_t items = ver < 2 ? size_t(d[count_at]) << 8 | d[count_at + 1] : u32(count_at);
    const Bytes infe = box("infe", cat({Bytes{2, 0, 0, 0}, be_bytes(60000, 2), Bytes{0, 0}, Bytes{'E', 'x', 'i', 'f', 0}}));
    const size_t item_size = id_size + (ver >= 1 ? 2 : 0) + 2 + size_t(bsz) + 2 + 8;
    const size_t delta = infe.size() + item_size;
    // move the existing offsets
    size_t p = count_at + (ver < 2 ? 2 : 4);
    for (size_t k = 0; k < items; ++k) {
        const size_t method = ver >= 1 ? (size_t(d[p + id_size]) << 8 | d[p + id_size + 1]) & 15 : 0;
        p += id_size + (ver >= 1 ? 2 : 0) + 2;   // id, method, data reference
        const size_t base_at = p;
        p += size_t(bsz);
        const size_t extents = size_t(d[p]) << 8 | d[p + 1];
        p += 2;
        if (method == 0 && bsz == 4) put32(base_at, u32(base_at) + delta);
        for (size_t x = 0; x < extents; ++x, p += 8)
            if (method == 0 && bsz == 0) put32(p, u32(p) + delta);
    }
    // the new item
    const size_t data_at = original + delta + 8;   // after the new mdat's header
    Bytes item = cat({be_bytes(60000, id_size), ver >= 1 ? be_bytes(0, 2) : Bytes{}, be_bytes(0, 2), bsz ? be_bytes(0, 4) : Bytes{}, be_bytes(1, 2), be_bytes(data_at, 4), be_bytes(4 + tiff.size(), 4)});
    // counts and box sizes (all before the insertion points), then the insertions, the later one first
    if (ver < 2) d[count_at] = uint8_t((items + 1) >> 8), d[count_at + 1] = uint8_t(items + 1);
    else put32(count_at, items + 1);
    const size_t iinf_count_at = iinf.data + 4;
    if (d[iinf.data] == 0) d[iinf_count_at + 1] = uint8_t(d[iinf_count_at + 1] + 1);
    else put32(iinf_count_at, u32(iinf_count_at) + 1);
    put32(meta.at, u32(meta.at) + delta);
    put32(iinf.at, u32(iinf.at) + infe.size());
    put32(iloc.at, u32(iloc.at) + item.size());
    if (iinf.end > iloc.end) {
        d.insert(d.begin() + long(iinf.end), infe.begin(), infe.end());
        d.insert(d.begin() + long(iloc.end), item.begin(), item.end());
    } else {
        d.insert(d.begin() + long(iloc.end), item.begin(), item.end());
        d.insert(d.begin() + long(iinf.end), infe.begin(), infe.end());
    }
    const Bytes mdat = box("mdat", cat({Bytes{0, 0, 0, 0}, tiff}));
    d.insert(d.end(), mdat.begin(), mdat.end());
    return d;
}

struct Fnv {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    }
    template <class T>
    void value(T v) { bytes(&v, sizeof v); }
};

// The profile's description (a 'desc' or 'mluc' tag), for the printout only; "" when there is none.
std::string icc_description(const Bytes& icc) {
    auto be = [&](size_t o) { return o + 4 <= icc.size() ? uint32_t(icc[o] << 24 | icc[o + 1] << 16 | icc[o + 2] << 8 | icc[o + 3]) : 0u; };
    const uint32_t n = be(128);
    for (uint32_t i = 0; i < n && 132 + 12 * size_t(i) + 12 <= icc.size(); ++i) {
        const size_t e = 132 + 12 * size_t(i);
        if (std::memcmp(&icc[e], "desc", 4) != 0) continue;
        const size_t off = be(e + 4);
        std::string s;
        if (off + 12 > icc.size()) return {};
        if (std::memcmp(&icc[off], "desc", 4) == 0) {
            for (size_t k = 0; k + 1 < be(off + 8) && off + 12 + k < icc.size(); ++k) s += char(icc[off + 12 + k]);
        } else if (std::memcmp(&icc[off], "mluc", 4) == 0) {
            const size_t len = be(off + 20), at = off + be(off + 24);
            for (size_t k = 0; k + 1 < len && at + k + 1 < icc.size(); k += 2) s += char(icc[at + k + 1]);
        }
        return s;
    }
    return {};
}

double srgb_eotf(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }

// The value bytes in little-endian order (the exporter writes big-endian JPEGs; the value is what has to be the same).
Bytes little(const ExifTag& t) {
    Bytes v = t.raw;
    const size_t unit = t.type == 3 || t.type == 8 ? 2 : t.type == 4 || t.type == 9 || t.type == 5 || t.type == 10 ? 4 : 1;
    if (!t.little_endian && unit > 1)
        for (size_t i = 0; i + unit <= v.size(); i += unit) std::reverse(v.begin() + long(i), v.begin() + long(i + unit));
    return v;
}
bool same_tag(const ExifTag& a, const ExifTag& b) {
    return a.ifd0 == b.ifd0 && a.id == b.id && a.type == b.type && a.count == b.count && little(a) == little(b);
}
bool has_tag(const ExifTags& t, bool ifd0, uint16_t id) {
    for (const ExifTag& x : t)
        if (x.ifd0 == ifd0 && x.id == id) return true;
    return false;
}

// Plan 17d task 1: --make-big <dir> writes j1..j3.jpg (6000x4000, 24bpp BGR, quality 90) and t1..t3.tif (8192x6144, 48bpp RGB) when
// absent: smooth ramps (no flat areas, no noise), file k offset by k so the files differ.
int make_big_main(const fs::path& dir) {
    fs::create_directories(dir);
    for (int k = 1; k <= 3; ++k) {
        const fs::path j = dir / ("j" + std::to_string(k) + ".jpg");
        if (!fs::exists(j)) {
            const int w = 6000, h = 4000;
            Bytes bgr(size_t(w) * h * 3);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    uint8_t* p = &bgr[(size_t(y) * w + x) * 3];
                    p[0] = uint8_t(x * 170 / w + 12 * k);
                    p[1] = uint8_t(y * 170 / h + 12 * k);
                    p[2] = uint8_t((x * 85 / w + y * 85 / h) + 12 * k);
                }
            wic::write_file(j, bgr.data(), bgr.size(), w, h, {wic::Container::Jpeg, 90});
        }
        const fs::path t = dir / ("t" + std::to_string(k) + ".tif");
        if (!fs::exists(t)) {
            const int w = 8192, h = 6144;
            std::vector<uint16_t> rgb(size_t(w) * h * 3);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    uint16_t* p = &rgb[(size_t(y) * w + x) * 3];
                    p[0] = uint16_t(x * 40000 / w + 3000 * k);
                    p[1] = uint16_t(y * 40000 / h + 3000 * k);
                    p[2] = uint16_t((x * 10000 / w + y * 10000 / h) + 3000 * k);
                }
            wic::write_file(t, rgb.data(), rgb.size() * 2, w, h, {wic::Container::Tiff, 95, nullptr, nullptr, 0, 16});   // plan 30 task 2
        }
    }
    std::printf("make-big: %s ok\n", dir.string().c_str());
    return 0;
}

// --bench <picture>: decode_image_codes once, then 5 timed runs each, the median in ms.
template <class F>
double median_ms(F fn) {
    std::vector<double> t;
    for (int i = 0; i < 5; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        t.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(t.begin(), t.end());
    return t[2];
}

int bench_main(const fs::path& file) {
    const ComApartment com;
    const ImageCodes c = decode_image_codes(file);
    const InputTransform t = input_transform(c.icc, c.bits, c.exif.colour_space, c.exif.interop_r03);
    std::vector<float> floats;
    const double to_aces_ms = median_ms([&] { floats = to_aces(c.rgb, t); });
    Geometry g;
    g.angle = 7.3;
    size_t sink = 0;
    const double geometry_float_ms = median_ms([&] { sink += apply_geometry<float>(floats, c.width, c.height, 3, g).size(); });
    // plan 17d task 2: the same from the codes as the app keeps them (uint8_t for 8 bit, P17d-R3): every core into one buffer
    // (set_input_fill's work without the GPU), and the bilinear reading picture_value
    const std::vector<uint8_t> c8 = c.bits == 8 ? std::vector<uint8_t>(c.rgb.begin(), c.rgb.end()) : std::vector<uint8_t>();
    const size_t px = size_t(c.width) * size_t(c.height);
    std::vector<float> into(px * 3);
    const double to_aces_into_ms = median_ms([&] {
        if (c.bits == 8) to_aces_into(std::span<const uint8_t>(c8), t, 0, px, into.data(), 0);
        else to_aces_into(std::span<const uint16_t>(c.rgb), t, 0, px, into.data(), 0);
    });
    const double geometry_samples_ms = median_ms([&] {
        sink += c.bits == 8 ? apply_geometry_samples(Samples<uint8_t>{c8, &t}, c.width, c.height, g).size()
                            : apply_geometry_samples(Samples<uint16_t>{c.rgb, &t}, c.width, c.height, g).size();
    });
    const bool same = into.size() == floats.size() && std::memcmp(into.data(), floats.data(), into.size() * sizeof(float)) == 0;
    std::printf("bench to_aces_ms=%.1f geometry_float_ms=%.1f to_aces_into_ms=%.1f geometry_samples_ms=%.1f same=%d (%dx%d bits=%d, %zu)\n",
                to_aces_ms, geometry_float_ms, to_aces_into_ms, geometry_samples_ms, int(same), c.width, c.height, c.bits, sink);
    return same ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--make-big") == 0) return make_big_main(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--bench") == 0) return bench_main(argv[2]);
    if (argc < 4) {
        std::fprintf(stderr, "usage: test_image_decode <scratch dir> <image samples dir|-> <CC0 RAW samples dir|->\n");
        return 2;
    }
    const fs::path out = argv[1];
    const fs::path samples = std::string(argv[2]) == "-" ? fs::path() : fs::path(argv[2]);
    const fs::path cc0 = std::string(argv[3]) == "-" ? fs::path() : fs::path(argv[3]);
    fs::create_directories(out);
    const fs::path icc_dir = data_dir() / "icc";
    const ComApartment com;
    const fs::path sony = cc0 / "Sony_ILCE-7M4_14bit_32.ARW";
    const bool have_sony = !cc0.empty() && fs::exists(sony);
    std::printf("image samples: %s, CC0 RAWs: %s\n", samples.empty() ? "absent" : "present", have_sony ? "present" : "absent");

    // ---- dispatch (P17-R2) ---------------------------------------------------------------------------------------------------
    for (const char* n : {"a.JPG", "b.tiff", "c.Heif", "d.jpeg", "e.TIF", "f.png", "g.HEIC", "h.PnG"}) CHECK(is_image_file(n));
    for (const char* n : {"d.dng", "e.ARW", "f.jpg.arw", "g", "h.jpg.", ".jpg", "i.jpgx", "j.cr3"}) CHECK(!is_image_file(n));
    Fnv sony_hash;
    ExifTags sony_exif;
    if (have_sony) {
        const RawInfo si = read_info(sony);
        CHECK_EQ(si.make, std::string("Sony"));
        // the RAW path is untouched: the same decode, bit for bit, as plan 17 task 1 recorded (raw_decode_hashes)
        const LinearImage s = decode_as_shot(sony);
        sony_hash.value(s.width);
        sony_hash.value(s.height);
        const std::vector<float> sony_floats = aces_floats(s);
        sony_hash.bytes(sony_floats.data(), sony_floats.size() * sizeof(float));
        CHECK(sony_hash.h == 0x01FBD5B147782529ull);
        sony_exif = s.exif;
    }

    // ---- jpeg_orientations (P17-R5) ------------------------------------------------------------------------------------------
    const auto grad = gradient(W, H);
    const fs::path o_src = out / "o1_8.jpg";
    fs::remove(o_src);
    write_jpeg8(o_src, grad, W, H, 100, {});
    const Bytes jpeg1 = slurp(o_src);
    CHECK(!jpeg1.empty());
    for (int o = 2; o <= 8; ++o) {
        const fs::path p = out / ("o" + std::to_string(o) + "_8.jpg");
        spit(p, with_orientation(jpeg1, o));
    }
    {
        const ImageCodes c1 = decode_image_codes(o_src);
        CHECK(c1.width == W && c1.height == H && c1.bits == 8 && c1.flip == 0 && c1.exif.orientation == 1);
        double dev = 0;   // the JPEG at quality 100 is near the gradient
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const size_t i = (size_t(y) * W + x) * 3;
                dev = std::max({dev, std::abs(double(c1.rgb[i]) - 128), std::abs(double(c1.rgb[i + 1]) - 5 * y), std::abs(double(c1.rgb[i + 2]) - 4 * x)});
            }
        std::printf("jpeg q100 vs gradient: max deviation %.0f codes\n", dev);
        CHECK(dev <= 6);
        const Preview t1 = read_thumbnail(o_src, 32);
        const Preview p1 = read_preview(o_src);
        for (int o = 1; o <= 8; ++o) {
            const fs::path p = out / ("o" + std::to_string(o) + "_8.jpg");
            const int flip = flip_from_orientation(o);
            const bool swap = (flip & 4) != 0;
            const ImageCodes c = decode_image_codes(p);
            CHECK(c.bits == 8 && c.flip == flip && c.exif.orientation == o);
            CHECK_EQ(c.width, swap ? H : W);
            CHECK_EQ(c.height, swap ? W : H);
            CHECK(c.rgb == flip_pixels(c1.rgb, W, H, 3, flip));   // exactly that turn of the same bit stream
            const RawInfo info = read_info(p);
            CHECK(info.width == c.width && info.height == c.height && info.flip == flip);
            const Preview t = read_thumbnail(p, 32);
            CHECK(t.flip == 0 && t.width == (swap ? 24 : 32) && t.height == (swap ? 32 : 24));
            const Preview wide = read_thumbnail(p, 32, true);   // the upright portrait 32 wide, the landscape as before
            CHECK(wide.width == 32 && wide.height == (swap ? 43 : 24) && (swap || wide.bgra == t.bgra));
            Preview t_turned = t1;
            t_turned.flip = flip;
            CHECK(t.bgra == upright(t_turned).bgra);
            const Preview pv = read_preview(p);
            CHECK(pv.width == W && pv.height == H && pv.flip == flip && pv.bgra == p1.bgra);
            const LinearImage lin = decode_as_shot(p);
            CHECK(lin.width == c.width && lin.height == c.height && !has_tag(lin.exif, true, 0x0112));
            if (o == 6) {
                const RawHeader hd = read_header(p);
                CHECK(hd.info.flip == 6 && !has_tag(hd.exif, true, 0x0112));
            }
        }
    }

    // ---- tiff16_precision (P17-R4) -------------------------------------------------------------------------------------------
    {
        const int ks[] = {1000, 1001, 30000, 30001, 65535};
        float lin1000 = 0, lin1001 = 0;
        const InputTransform bare = input_transform({}, 16, 0, false);   // the file's sRGB: no profile
        for (int k : ks) {
            const fs::path p = out / ("k" + std::to_string(k) + ".tif");
            fs::remove(p);
            write_tiff16(p, std::vector<float>(4 * 4 * 3, k / 65535.0f), 4, 4, {});
            const ImageCodes c = decode_image_codes(p);
            CHECK(c.bits == 16 && c.width == 4 && c.height == 4);
            bool exact = true;
            for (uint16_t v : c.rgb) exact = exact && v == k;
            CHECK(exact);
            // no profile: the built-in sRGB curve, to 1e-7 of the EOTF (a TIFF made without a profile)
            for (int ch = 0; ch < 3; ++ch) CHECK_NEAR(double(bare.lut[size_t(ch)][size_t(k)]), srgb_eotf(k / 65535.0), 1e-7);
            const fs::path q = out / ("k" + std::to_string(k) + "_bare.tif");
            Bytes px(4 * 4 * 3 * 2);
            for (size_t i = 0; i < px.size(); i += 2) px[i] = uint8_t(k & 255), px[i + 1] = uint8_t(k >> 8);
            fs::remove(q);
            wic::write_file(q, px.data(), px.size(), 4, 4, {wic::Container::Tiff, 95, nullptr, nullptr, 0, 16});   // plan 30 task 2: bits is heard by Tiff now
            const LinearImage lin = linear_from_codes(q, decode_image_codes(q));   // the file's colours alone
            CHECK(lin.width == 4 && lin.height == 4);
            const std::vector<float> lf = aces_floats(lin);
            CHECK_NEAR(double(lf[1]), double(to_aces(std::vector<uint16_t>(4 * 4 * 3, uint16_t(k)), bare)[1]), 1e-7);   // the decode is the matrix of the table
            CHECK_NEAR(double(lf[1]), srgb_eotf(k / 65535.0), 2e-5);   // ACES2065-1 of a neutral: the matrix keeps grey (to its own rounding)
            if (k == 1000) lin1000 = lf[1];
            if (k == 1001) lin1001 = lf[1];
            fs::remove(q);
        }
        CHECK(lin1001 > lin1000);   // not cut to 8 bits
    }

    // ---- icc_spaces (P17-R3) --------------------------------------------------------------------------------------------------
    const auto c16 = codes16(W, H);
    for (const auto& [name, space] : {std::pair{"p3_16.tif", ExportSpace::DisplayP3}, {"adobe_16.tif", ExportSpace::AdobeRGB},
                                      {"prophoto_16.tif", ExportSpace::ProPhotoRGB}}) {
        const fs::path p = out / name;
        fs::remove(p);
        write_tiff16(p, to_float16(c16), W, H, {}, space, icc_dir);
        const ImageCodes c = decode_image_codes(p);
        CHECK(c.bits == 16 && c.rgb == c16);
        CHECK(c.icc == export_icc(space, icc_dir));
        const LinearImage lin = decode_image(p);
        InputTransform t = input_transform(c.icc, 16, c.exif.colour_space, c.exif.interop_r03);
        CHECK(undo_tone(t) && lin.toned);
        CHECK(aces_floats(lin) == to_aces(c.rgb, t));
        CHECK(lin.as_shot_xy == t.white_xy);
    }
    {   // the same picture in Adobe RGB as an 8-bit JPEG (Clay ICC)
        const fs::path p = out / "clay_8.jpg";
        fs::remove(p);
        write_jpeg8(p, grad, W, H, 100, {}, ExportSpace::AdobeRGB, icc_dir);
        const ImageCodes c = decode_image_codes(p);
        CHECK(c.bits == 8 && c.icc == export_icc(ExportSpace::AdobeRGB, icc_dir));
    }

    // ---- png16_icc ---------------------------------------------------------------------------------------------------------------
    {
        const fs::path p = out / "png16_p3.png";
        fs::remove(p);
        const auto icc = export_icc(ExportSpace::DisplayP3, icc_dir);
        wic::write_file(p, c16.data(), c16.size() * 2, W, H, {wic::Container::Png, 95, &icc, nullptr, 0, 16});
        const ImageCodes c = decode_image_codes(p);
        CHECK(c.bits == 16 && c.rgb == c16 && c.icc == icc);
        // the same picture as an 8-bit PNG without a profile: 8 bits, the built-in sRGB
        Bytes bgr(size_t(W) * H * 3);
        for (size_t i = 0; i < bgr.size(); i += 3) bgr[i] = uint8_t(c16[i + 2] >> 8), bgr[i + 1] = uint8_t(c16[i + 1] >> 8), bgr[i + 2] = uint8_t(c16[i] >> 8);
        const fs::path p8 = out / "png8_plain.png";
        fs::remove(p8);
        wic::write_file(p8, bgr.data(), bgr.size(), W, H, {});
        const ImageCodes c8 = decode_image_codes(p8);
        CHECK(c8.bits == 8 && c8.rgb.size() == c16.size());
        for (size_t i = 0; i < bgr.size(); i += 3) CHECK(c8.rgb[i] == bgr[i + 2] && c8.rgb[i + 1] == bgr[i + 1] && c8.rgb[i + 2] == bgr[i]);
        std::printf("8-bit PNG without a profile: icc %zu bytes\n", c8.icc.size());
        InputTransform t8 = input_transform(c8.icc, 8, 0, false);
        CHECK(aces_floats(linear_from_codes(p8, c8)) == to_aces(c8.rgb, t8) && !linear_from_codes(p8, c8).toned);
        undo_tone(t8);
        CHECK(aces_floats(decode_image(p8)) == to_aces(c8.rgb, t8));
    }

    // ---- png_kinds -----------------------------------------------------------------------------------------------------------------
    {
        Bytes g16(size_t(W) * H * 2);
        for (size_t i = 0; i < size_t(W) * H; ++i) g16[2 * i] = uint8_t(i * 37), g16[2 * i + 1] = uint8_t(i / 5);
        const fs::path pg = out / "gray16.png";
        CHECK(wic_write(pg, GUID_ContainerFormatPng, GUID_WICPixelFormat16bppGray, W, H, W * 2, g16));
        const ImageCodes cg = decode_image_codes(pg);
        CHECK(cg.bits == 16);
        bool gray_ok = cg.rgb.size() == size_t(W) * H * 3;
        for (size_t i = 0; gray_ok && i < size_t(W) * H; ++i) {
            const uint16_t v = uint16_t(g16[2 * i] | g16[2 * i + 1] << 8);
            gray_ok = cg.rgb[3 * i] == v && cg.rgb[3 * i + 1] == v && cg.rgb[3 * i + 2] == v;
        }
        for (size_t i = 0; !gray_ok && i < size_t(W) * H; ++i) {
            const uint16_t v = uint16_t(g16[2 * i] | g16[2 * i + 1] << 8);
            if (cg.rgb[3 * i] != v || cg.rgb[3 * i + 1] != v || cg.rgb[3 * i + 2] != v) {
                std::printf("gray16: pixel %zu is %u %u %u, written %u\n", i, cg.rgb[3 * i], cg.rgb[3 * i + 1], cg.rgb[3 * i + 2], unsigned(v));
                break;
            }
        }
        CHECK(gray_ok);
        {   // 8-bit gray, and 16-bit RGBA (alpha dropped): the codes as stored
            Bytes g8(size_t(W) * H), rgba16(size_t(W) * H * 8);
            for (size_t i = 0; i < g8.size(); ++i) g8[i] = uint8_t(i * 29);
            for (size_t i = 0; i < size_t(W) * H; ++i) {
                const uint16_t v[4] = {uint16_t(i * 41 + 3), uint16_t(i * 13 + 70), uint16_t(60000 - i * 7), uint16_t(1000 + i)};
                std::memcpy(&rgba16[8 * i], v, 8);
            }
            const fs::path p8 = out / "gray8.png", p16 = out / "rgba16.png";
            CHECK(wic_write(p8, GUID_ContainerFormatPng, GUID_WICPixelFormat8bppGray, W, H, W, g8));
            CHECK(wic_write(p16, GUID_ContainerFormatPng, GUID_WICPixelFormat64bppRGBA, W, H, W * 8, rgba16));
            const ImageCodes c8 = decode_image_codes(p8), c16 = decode_image_codes(p16);
            CHECK(c8.bits == 8 && c16.bits == 16);
            bool ok8 = c8.rgb.size() == g8.size() * 3, ok16 = c16.rgb.size() == size_t(W) * H * 3;
            for (size_t i = 0; ok8 && i < g8.size(); ++i) ok8 = c8.rgb[3 * i] == g8[i] && c8.rgb[3 * i + 1] == g8[i] && c8.rgb[3 * i + 2] == g8[i];
            for (size_t i = 0; ok16 && i < size_t(W) * H; ++i) {
                uint16_t v[4];
                std::memcpy(v, &rgba16[8 * i], 8);
                ok16 = c16.rgb[3 * i] == v[0] && c16.rgb[3 * i + 1] == v[1] && c16.rgb[3 * i + 2] == v[2];
            }
            CHECK(ok8);
            CHECK(ok16);
        }
        // 8-bit palette
        std::vector<WICColor> pal = {0xFF102030, 0xFFA0B0C0, 0xFF00FF40, 0xFFFF0000};
        Bytes idx(size_t(W) * H);
        for (size_t i = 0; i < idx.size(); ++i) idx[i] = uint8_t((i / 7) % 4);
        const fs::path pp = out / "palette8.png";
        const bool wrote = wic_write(pp, GUID_ContainerFormatPng, GUID_WICPixelFormat8bppIndexed, W, H, W, idx, &pal);
        CHECK(wrote);
        if (wrote) {
            const ImageCodes cp = decode_image_codes(pp);
            CHECK(cp.bits == 8);
            bool ok = cp.rgb.size() == idx.size() * 3;
            for (size_t i = 0; ok && i < idx.size(); ++i) {
                const WICColor c = pal[idx[i]];
                ok = cp.rgb[3 * i] == ((c >> 16) & 255) && cp.rgb[3 * i + 1] == ((c >> 8) & 255) && cp.rgb[3 * i + 2] == (c & 255);
            }
            CHECK(ok);
        }
        // alpha: the colours as stored, the same as the opaque picture
        Bytes bgra(size_t(W) * H * 4), bgr(size_t(W) * H * 3);
        for (size_t i = 0; i < size_t(W) * H; ++i) {
            const uint8_t b = uint8_t(i * 3), g = uint8_t(i * 5), r = uint8_t(i * 7);
            bgra[4 * i] = b, bgra[4 * i + 1] = g, bgra[4 * i + 2] = r, bgra[4 * i + 3] = uint8_t(40 + i % 200);
            bgr[3 * i] = b, bgr[3 * i + 1] = g, bgr[3 * i + 2] = r;
        }
        const fs::path pa = out / "alpha8.png", po = out / "opaque8.png";
        CHECK(wic_write(pa, GUID_ContainerFormatPng, GUID_WICPixelFormat32bppBGRA, W, H, W * 4, bgra));
        CHECK(wic_write(po, GUID_ContainerFormatPng, GUID_WICPixelFormat24bppBGR, W, H, W * 3, bgr));
        CHECK(aces_floats(decode_image(pa)) == aces_floats(decode_image(po)));
        const Preview tp = read_thumbnail(pa, 32);
        CHECK(tp.width == 32 && tp.bgra[3] == 255);
        // eXIf: Orientation 6 is applied and the allow-listed tags are read
        const fs::path px = out / "exif6.png";
        spit(px, png_with_exif(slurp(po), exif_block(6)));
        const ImageCodes cx = decode_image_codes(px);
        CHECK(cx.exif.orientation == 6 && cx.flip == 6 && cx.width == H && cx.height == W);
        CHECK(cx.rgb == flip_pixels(decode_image_codes(po).rgb, W, H, 3, 6));
        const RawHeader hx = read_header(px);
        CHECK(has_tag(hx.exif, false, 0x8827) && has_tag(hx.exif, false, 0x9003) && hx.info.flip == 6);
        CHECK(decode_as_shot(px).flip == 6);   // the date stamp's turn
    }

    // ---- codes_kept (plan 17d task 4, P17d-R6, R7): decode_image keeps the file's own codes - 8-bit as codes8, 16-bit as codes - and
    // its transform, no floats; the floats through them are the floats of plan 17c's decode, bit for bit; read_info's sample_bytes -----------
    for (const char* name : {"o6_8.jpg", "clay_8.jpg", "p3_16.tif", "png8_plain.png", "gray16.png"}) {
        const fs::path p = out / name;
        const ImageCodes c = decode_image_codes(p);
        const LinearImage lin = decode_image(p);
        const bool eight = c.bits == 8;
        CHECK(c.rgb8.empty() && lin.rgb.empty() && lin.picture != nullptr && lin.width == c.width && lin.height == c.height);
        if (eight) CHECK(lin.codes.empty() && std::equal(lin.codes8.begin(), lin.codes8.end(), c.rgb.begin(), c.rgb.end()));
        else CHECK(lin.codes8.empty() && lin.codes == c.rgb);
        CHECK_EQ(lin.pixel_bytes(), size_t(c.width) * size_t(c.height) * 3 * (eight ? 1 : 2));
        InputTransform t = input_transform(c.icc, c.bits, c.exif.colour_space, c.exif.interop_r03);
        CHECK(undo_tone(t) && lin.toned);
        const std::vector<float> want = to_aces(c.rgb, t), got = aces_floats(lin);
        CHECK(got.size() == want.size() && std::memcmp(got.data(), want.data(), want.size() * sizeof(float)) == 0);
        CHECK(lin.as_shot_xy == t.white_xy);
        CHECK(read_as_shot_xy(p) == lin.as_shot_xy);   // plan 29 task 1: the same white without the pixels
        const LinearImage cli = linear_from_codes(p, c);   // otaru-cli's way: the same shape, the codes copied
        CHECK(cli.codes8 == lin.codes8 && cli.codes == lin.codes && cli.rgb.empty() && cli.picture != nullptr);
        CHECK_EQ(read_info(p).sample_bytes, eight ? 1 : 2);
        std::printf("codes_kept %s: %dx%d %d-bit, %zu bytes held\n", name, lin.width, lin.height, c.bits, lin.pixel_bytes());
    }
    if (have_sony) CHECK_EQ(read_info(sony).sample_bytes, 2);

    // ---- exif_like_raw: what the exporter writes, read back as the RAW's tags --------------------------------------------------------
    if (have_sony) {
        const auto rgb = gradient(W, H);
        for (const char* name : {"sony_exif.jpg", "sony_exif.tif"}) {
            const fs::path p = out / name;
            fs::remove(p);
            if (std::string(name).ends_with(".jpg")) write_jpeg8(p, rgb, W, H, 95, sony_exif);
            else write_tiff16(p, rgb, W, H, sony_exif);
            const LinearImage back = decode_as_shot(p);
            bool same = back.exif.size() == sony_exif.size();
            for (size_t i = 0; same && i < back.exif.size(); ++i) same = same_tag(back.exif[i], sony_exif[i]);
            if (!same) {
                std::printf("%s: %zu tags back, %zu written\n", name, back.exif.size(), sony_exif.size());
                for (const ExifTag& t : sony_exif) {
                    bool found = false;
                    for (const ExifTag& b : back.exif) found = found || same_tag(b, t);
                    if (!found) std::printf("  lost: ifd0=%d 0x%04X type %u count %u\n", t.ifd0, t.id, t.type, t.count);
                }
            }
            CHECK(same);
        }
    }

    // ---- refusals (P17-R3, R4) ----------------------------------------------------------------------------------------------------------
    {
        const Bytes rgb8(size_t(W) * H * 3, 77);
        // CMYK JPEG
        const fs::path cmyk = out / "cmyk.jpg";
        Bytes cm(size_t(W) * H * 4, 90);
        const bool cmyk_ok = wic_write(cmyk, GUID_ContainerFormatJpeg, GUID_WICPixelFormat32bppCMYK, W, H, W * 4, cm);
        std::printf("CMYK JPEG written by WIC: %s\n", cmyk_ok ? "yes" : "NO");
        CHECK(cmyk_ok);
        if (cmyk_ok) {
            for (const auto& fn : {std::function<void()>([&] { decode_image_codes(cmyk); }), std::function<void()>([&] { read_info(cmyk); }),
                                   std::function<void()>([&] { read_thumbnail(cmyk, 32); }), std::function<void()>([&] { decode_as_shot(cmyk); })}) {
                const std::string m = refused(fn);
                CHECK(has(m, "CMYK") && has(m, "cmyk.jpg"));
            }
        }
        // a 32-bit floating point RGB TIFF (WIC's encoder takes no float format here: the file is made by hand, little endian)
        const fs::path fl = out / "float.tif";
        {
            Bytes t = {'I', 'I', 42, 0, 8, 0, 0, 0};
            auto p16 = [&](uint32_t v) { t.push_back(uint8_t(v)), t.push_back(uint8_t(v >> 8)); };
            auto p32 = [&](uint32_t v) { p16(v & 0xFFFF), p16(v >> 16); };
            const uint32_t data = 8 + 2 + 10 * 12 + 4 + 12, bytes = W * H * 12;
            p16(10);
            auto entry = [&](uint32_t tag, uint32_t type, uint32_t count, uint32_t value) { p16(tag), p16(type), p32(count), type == 3 && count == 1 ? (p16(value), p16(0)) : p32(value); };
            entry(256, 4, 1, W), entry(257, 4, 1, H), entry(258, 3, 3, 8 + 2 + 10 * 12 + 4), entry(259, 3, 1, 1), entry(262, 3, 1, 2);
            entry(273, 4, 1, data), entry(277, 3, 1, 3), entry(278, 4, 1, H), entry(279, 4, 1, bytes), entry(339, 3, 3, 8 + 2 + 10 * 12 + 4 + 6);
            p32(0);
            for (int i = 0; i < 3; ++i) p16(32);
            for (int i = 0; i < 3; ++i) p16(3);
            for (size_t i = 0; i < size_t(W) * H * 3; ++i) {
                const float v = 0.5f;
                uint32_t u;
                std::memcpy(&u, &v, 4);
                p32(u);
            }
            spit(fl, t);
        }
        for (const auto& fn : {std::function<void()>([&] { decode_image_codes(fl); }), std::function<void()>([&] { read_info(fl); }),
                               std::function<void()>([&] { read_thumbnail(fl, 32); })}) {
            const std::string m = refused(fn);
            std::printf("float TIFF: %s\n", m.c_str());
            CHECK(has(m, "floating-point"));
        }
        // the first half of a JPEG: a decoder's HRESULT
        const fs::path half = out / "half.jpg";
        spit(half, Bytes(jpeg1.begin(), jpeg1.begin() + long(jpeg1.size() / 2)));
        {
#ifdef _WIN32
            const char* says = "HRESULT";
#else
            const char* says = "half.jpg: ";   // and what libjpeg says
#endif
            const std::string m = refused([&] { decode_image_codes(half); });
            std::printf("half JPEG: %s\n", m.c_str());
            CHECK(has(m, says) && has(m, "half.jpg"));
            CHECK(has(refused([&] { read_thumbnail(half, 32); }), says));
        }
        // a zero-byte .heic
        const fs::path zero = out / "zero.heic";
        spit(zero, {});
        for (const auto& fn : {std::function<void()>([&] { decode_image_codes(zero); }), std::function<void()>([&] { read_info(zero); }),
                               std::function<void()>([&] { read_thumbnail(zero, 32); })})
            CHECK(!refused(fn).empty());
        // a RAW named .jpg
        if (have_sony) {
            const fs::path arw = out / "sony_as.jpg";
            fs::copy_file(sony, arw, fs::copy_options::overwrite_existing);
            for (const auto& fn : {std::function<void()>([&] { decode_image_codes(arw); }), std::function<void()>([&] { read_info(arw); }),
                                   std::function<void()>([&] { read_thumbnail(arw, 32); })}) {
                const std::string m = refused(fn);
                std::printf("a RAW named .jpg: %s\n", m.c_str());
                CHECK(!m.empty() && has(m, "sony_as.jpg"));
            }
            fs::remove(arw);
        }
        // a JPEG whose frame header says 20000x20000
        Bytes big = jpeg1;
        bool patched = false;
        for (size_t i = 2; i + 9 < big.size(); ++i)
            if (big[i] == 0xFF && big[i + 1] == 0xC0 && big[i + 4] == 8 && big[i + 5] == 0 && big[i + 6] == H && big[i + 7] == 0 && big[i + 8] == W) {
                big[i + 5] = 20000 >> 8, big[i + 6] = 20000 & 255, big[i + 7] = 20000 >> 8, big[i + 8] = 20000 & 255;
                patched = true;
                break;
            }
        CHECK(patched);
        const fs::path bigp = out / "huge.jpg";
        spit(bigp, big);
        for (const auto& fn : {std::function<void()>([&] { decode_image_codes(bigp); }), std::function<void()>([&] { read_info(bigp); }),
                               std::function<void()>([&] { read_thumbnail(bigp, 32); }), std::function<void()>([&] { read_preview(bigp); })})
            CHECK(has(refused(fn), "too large"));
        // TIFF, PNG and HEIC have no preview
        CHECK(has(refused([&] { read_preview(out / "k1000.tif"); }), "no preview"));
        CHECK(has(refused([&] { read_preview(out / "png16_p3.png"); }), "no preview"));
    }

    // ---- the block finders: a good block, then bad bytes (fix round 1, I1-I3) ----------------------------------------------------------------
    {
        const Bytes tiff = exif_block(6);
        const ExifBlock want = parse_exif(tiff);
        CHECK(want.orientation == 6 && want.tags.size() == 2);
        // JPEG: the real file (EXIF from WIC), PNG: the chunk
        const Bytes jpg = slurp(out / "o6_8.jpg");
        Bytes png;
        {
            const Bytes plain = slurp(out / "opaque8.png");
            png = png_with_exif(plain, tiff);
        }
        MemSource js(jpg), ps(png);
        CHECK(parse_exif(detail::jpeg_exif_block(js)).orientation == 6);
        CHECK(parse_exif(detail::png_exif_block(ps)).orientation == 6);
        std::printf("fuzz JPEG:\n");
        CHECK_EQ(fuzz(detail::jpeg_exif_block, jpg), 0);
        std::printf("fuzz PNG:\n");
        CHECK_EQ(fuzz(detail::png_exif_block, png), 0);
        // HEIC: every shape of the iinf / infe / iloc versions, the success path (the EXIF comes back)
        int shapes = 0;
        for (int iloc_ver = 0; iloc_ver <= 2; ++iloc_ver)
            for (int iinf_ver = 0; iinf_ver <= 1; ++iinf_ver)
                for (int infe_ver = 2; infe_ver <= 3; ++infe_ver) {
                    if (infe_ver == 3 && iloc_ver < 2) continue;   // an id above 16 bits needs the 4-byte ids of iloc version 2
                    const Bytes shaped = heic_with_exif(tiff, iloc_ver, iinf_ver, infe_ver, infe_ver == 2 ? 20004 : 70000);
                    MemSource hs(shaped);
                    const ExifBlock got = parse_exif(detail::heic_exif_block(hs));
                    const bool ok = got.orientation == 6 && got.tags.size() == 2 && hs.oob == 0;
                    if (!ok) std::printf("HEIC iloc v%d iinf v%d infe v%d: the EXIF did not come back\n", iloc_ver, iinf_ver, infe_ver);
                    CHECK(ok);
                    ++shapes;
                }
        std::printf("HEIC shapes with the EXIF back: %d\n", shapes);
        const Bytes heic = heic_with_exif(tiff, 1, 0, 2, 20004);
        std::printf("fuzz HEIC:\n");
        CHECK_EQ(fuzz(detail::heic_exif_block, heic), 0);
        const Bytes heic2 = heic_with_exif(tiff, 2, 1, 3, 70000);
        CHECK_EQ(fuzz(detail::heic_exif_block, heic2), 0);
        // I2: counts that cannot fit, and zero-size extents, finish at once and give no block
        struct Crafted { const char* what; Bytes data; };
        Bytes many_zero = Bytes{0x00, 0x00};   // iloc v0, every size field 0
        many_zero = cat({many_zero, be_bytes(100000, 2)});
        for (int k = 0; k < 100000; ++k) many_zero.insert(many_zero.end(), {0, 1, 0, 0, 0xFF, 0xFF});   // 6 bytes per item: id, dref, 65535 extents
        const Crafted crafted[] = {
            {"100000 items of 65535 zero-size extents", heic_with_iloc(many_zero, 0)},
            {"4 billion items", heic_with_iloc(cat({Bytes{0x44, 0x00}, be_bytes(0xFFFFFFFFull, 4)}), 2)},
            {"one item of 65535 extents that are not there", heic_with_iloc(cat({Bytes{0x44, 0x00}, be_bytes(1, 2), be_bytes(1, 2), be_bytes(0, 2), be_bytes(0xFFFF, 2)}), 0)},
            {"sizes of 15 bytes", heic_with_iloc(cat({Bytes{0xFF, 0xF0}, be_bytes(1, 2), be_bytes(1, 2), be_bytes(0, 2), be_bytes(1, 2)}), 0)},
        };
        for (const Crafted& c : crafted) {
            const auto t0 = std::chrono::steady_clock::now();
            MemSource cs(c.data);
            detail::ByteVec r;
            bool threw = false;
            try {
                r = detail::heic_exif_block(cs);
            } catch (...) {
                threw = true;
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::printf("crafted HEIC (%s): %zu bytes, block %zu bytes, %.1f ms\n", c.what, c.data.size(), r.size(), ms);
            CHECK(!threw && r.empty() && cs.oob == 0 && ms < 2000);
        }
        // the whole path: read_header on a file of the crafted kind (a RawError or no EXIF, never a hang) is the same finder; nothing more to run
    }

    // ---- TIFF orientation (M1) and a 200 MB TIFF ----------------------------------------------------------------------------------
    {
        const Bytes base = slurp(out / "p3_16.tif");
        const ImageCodes c1 = decode_image_codes(out / "p3_16.tif");
        const fs::path t6 = out / "p3_o6.tif";
        spit(t6, tiff_with_orientation(base, 6));
        const ImageCodes c6 = decode_image_codes(t6);
        CHECK(c6.exif.orientation == 6 && c6.flip == 6 && c6.width == H && c6.height == W);
        CHECK(c6.rgb == flip_pixels(c1.rgb, W, H, 3, 6));   // the TIFF is turned once: WIC does not turn it
        // a 200 MB TIFF (padded with zeros after the last IFD): the EXIF comes from the file, and its header reads under 1 MB of it (final review I1)
        const fs::path big = out / "p3_o6_big.tif";
        {
            Bytes padded = tiff_with_orientation(base, 6);
            std::ofstream f(big, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(padded.data()), std::streamsize(padded.size()));
            const Bytes zeros(1 << 20, 0);
            for (uint64_t written = 0; written < (200ull << 20); written += zeros.size()) f.write(reinterpret_cast<const char*>(zeros.data()), std::streamsize(zeros.size()));
        }
        const uint64_t before = detail::g_file_bytes_read;
        const RawHeader hb = read_header(big);
        const uint64_t header_bytes = detail::g_file_bytes_read - before;
        std::printf("200 MB TIFF: read_header read %llu bytes, flip %d\n", (unsigned long long)header_bytes, hb.info.flip);
        CHECK(header_bytes < (1u << 20) && hb.info.flip == 6 && hb.info.width == H && hb.exif.empty());
        const ImageCodes cb = decode_image_codes(big);
        CHECK(cb.exif.orientation == 6 && cb.flip == 6 && cb.rgb == c6.rgb);
        std::error_code ec;
        fs::remove(big, ec);
    }

    // ---- heic (P17-R10) ----------------------------------------------------------------------------------------------------------------
    {
#ifdef _WIN32
        const char* store = "HEIC needs the HEIF Image Extensions and HEVC Video Extensions from the Microsoft Store";
        CHECK(has(hr_message("a.heic", "x", long(0x88982F50)), store));
        CHECK(has(hr_message("a.HEIF", "x", long(0xC00D5212)), store));
        CHECK(!has(hr_message("a.jpg", "x", long(0x88982F50)), store) && has(hr_message("a.jpg", "x", long(0x88982F50)), "HRESULT 0x88982F50"));
        CHECK(!has(hr_message("a.heic", "x", long(0x80070002)), store) && has(hr_message("a.heic", "x", long(0x80070002)), "(HRESULT 0x80070002)"));
        CHECK(has(hr_message("dir/a.heic", "x", long(0x80070002)), "a.heic"));
        // the decoder of this PC, and an encoder when there is one
        IWICImagingFactory* f = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) {
            Ptr<IWICImagingFactory> factory(f);
            IWICBitmapEncoder* e = nullptr;
            const HRESULT hr = factory->CreateEncoder(GUID_ContainerFormatHeif, nullptr, &e);
            if (SUCCEEDED(hr)) {
                Ptr<IWICBitmapEncoder> enc(e);
#else
        {   // a Mac has the decoder and the encoder
            if (const long hr = 0; hr == 0) {
#endif
                Bytes bgr(size_t(W) * H * 3);
                for (int y = 0; y < H; ++y)
                    for (int x = 0; x < W; ++x) {
                        const size_t i = (size_t(y) * W + x) * 3;
                        bgr[i] = uint8_t(4 * x), bgr[i + 1] = uint8_t(5 * y), bgr[i + 2] = 128;
                    }
                const fs::path hp = out / "gradient.heic";
                Bytes bgra(size_t(W) * H * 4, 255);
                for (size_t i = 0; i < size_t(W) * H; ++i) std::memcpy(&bgra[4 * i], &bgr[3 * i], 3);
                const bool wrote = wic_write(hp, GUID_ContainerFormatHeif, GUID_WICPixelFormat24bppBGR, W, H, W * 3, bgr) ||
                                   wic_write(hp, GUID_ContainerFormatHeif, GUID_WICPixelFormat32bppBGRA, W, H, W * 4, bgra);
                std::printf("HEIF encoder: %s\n", wrote ? "wrote a HEIC" : "present but did not write");
                if (wrote) {
                    const ImageCodes c = decode_image_codes(hp);
                    CHECK(c.width == W && c.height == H);
                    double sum = 0;
                    for (size_t i = 0; i < size_t(W) * H; ++i)
                        sum += std::abs(double(c.rgb[3 * i]) - bgr[3 * i + 2]) + std::abs(double(c.rgb[3 * i + 1]) - bgr[3 * i + 1]) + std::abs(double(c.rgb[3 * i + 2]) - bgr[3 * i]);
                    std::printf("HEIC round trip: mean |diff| %.2f codes\n", sum / (double(W) * H * 3));
                    CHECK(sum / (double(W) * H * 3) <= 3.0);
                }
            } else {
                std::printf("no HEIF encoder on this PC (0x%08lX)\n", static_cast<unsigned long>(hr));
            }
        }
    }

    // ---- the public samples (tests only) -------------------------------------------------------------------------------------------------
    if (!samples.empty()) {
        const fs::path s1 = samples / "Samsung_GalaxyS9_orient6_CC0.jpg", s2 = samples / "Nikon_D90_16bit_CC-BY-3.0.tif",
                       s3 = samples / "libheif_example.heic", s4 = samples / "Samsung_S21Ultra_orient8_CC-BY-SA-4.0.jpg";
        if (fs::exists(s1)) {
            const RawHeader h = read_header(s1);
            std::printf("S1: %dx%d flip %d make '%s' model '%s', %zu tags\n", h.info.width, h.info.height, h.info.flip, h.info.make.c_str(), h.info.model.c_str(), h.exif.size());
            CHECK(h.info.width == 3024 && h.info.height == 4032 && h.info.flip == 6);
            CHECK(has_tag(h.exif, false, 0x9003));
            // the eight orientations of the real JPEG
            const Bytes src = slurp(s1);
            const fs::path o1 = out / "s1_o1.jpg";
            spit(o1, with_orientation(src, 1));
            const ImageCodes c1 = decode_image_codes(o1);
            for (int o = 1; o <= 8; ++o) {
                const fs::path p = out / ("s1_o" + std::to_string(o) + ".jpg");
                if (o > 1) spit(p, with_orientation(src, o));
                const ImageCodes c = decode_image_codes(p);
                CHECK(c.exif.orientation == o && c.flip == flip_from_orientation(o));
                CHECK(c.rgb == flip_pixels(c1.rgb, c1.width, c1.height, 3, flip_from_orientation(o)));
                CHECK(c.width == (c.flip & 4 ? c1.height : c1.width));
            }
            for (int o = 1; o <= 8; ++o) fs::remove(out / ("s1_o" + std::to_string(o) + ".jpg"));
        } else {
            std::printf("S1 absent\n");
        }
        if (fs::exists(s4)) {
            const RawInfo i = read_info(s4);
            std::printf("S4: %dx%d flip %d\n", i.width, i.height, i.flip);
            CHECK(i.flip == 5 && i.width < i.height);
        } else {
            std::printf("S4 absent\n");
        }
        if (fs::exists(s2)) {
            const ImageCodes c = decode_image_codes(s2);
            std::printf("S2: %dx%d bits %d, icc %zu bytes '%s', %zu EXIF tags\n", c.width, c.height, c.bits, c.icc.size(), icc_description(c.icc).c_str(), c.exif.tags.size());
            CHECK(c.bits == 16 && c.width == 4288 && c.height == 2848 && !c.icc.empty());
            const LinearImage lin = decode_image(s2);
            CHECK(lin.width == 4288 && lin.height == 2848);
            std::printf("S2 white xy %.4f %.4f\n", lin.as_shot_xy[0], lin.as_shot_xy[1]);
        } else {
            std::printf("S2 absent\n");
        }
        if (fs::exists(s3)) {
            const Bytes b = slurp(s3);
            int iw = 0, ih = 0;
            for (size_t i = 4; i + 16 < std::min<size_t>(b.size(), 4096); ++i)
                if (std::memcmp(&b[i], "ispe", 4) == 0) {
                    auto be = [&](size_t o) { return int(b[i + o] << 24 | b[i + o + 1] << 16 | b[i + o + 2] << 8 | b[i + o + 3]); };
                    iw = be(8), ih = be(12);
                    break;
                }
            std::string m;
            ImageCodes c;
            try {
                c = decode_image_codes(s3);
            } catch (const RawError& e) {
                m = e.what();
            }
            if (!m.empty()) {
                std::printf("S3 HEIC: refused: %s\n", m.c_str());
                CHECK(has(m, "Microsoft Store"));   // this PC has no decoder: the sentence of P17-R10
            } else {
                double sum = 0;
                for (uint16_t v : c.rgb) sum += v;
                const double mean = sum / double(c.rgb.size()) / 255.0;
                std::printf("S3 HEIC: decoded %dx%d (ispe %dx%d), bits %d, flip %d, mean %.3f, icc %zu bytes\n", c.width, c.height, iw, ih, c.bits, c.flip, mean, c.icc.size());
                CHECK(c.width == iw && c.height == ih && c.flip == 0 && mean > 0.02 && mean < 0.98);
                const Preview t = read_thumbnail(s3, 256);
                CHECK(t.flip == 0 && std::max(t.width, t.height) == 256);
                // S3 with an Exif item spliced in (a new file in the scratch folder): the iinf / infe / iloc success path, and the picture still decodes
                const Bytes tiff = exif_block(6);
                const Bytes spliced = splice_exif(b, tiff);
                CHECK(!spliced.empty());
                if (!spliced.empty()) {
                    const fs::path sp = out / "s3_exif.heic";
                    spit(sp, spliced);
                    const RawHeader h = read_header(sp);
                    std::printf("S3 with an Exif item: %zu tags, flip %d\n", h.exif.size(), h.info.flip);
                    CHECK(has_tag(h.exif, false, 0x8827) && has_tag(h.exif, false, 0x9003));
                    CHECK(h.info.flip == 0 && h.info.width == iw && h.info.height == ih);   // a HEIC is turned by irot, not by the EXIF Orientation
                    CHECK(decode_image_codes(sp).rgb == c.rgb);   // the iloc offsets moved right
                }
            }
        } else {
            std::printf("S3 absent\n");
        }
    }
    return check_result();
}
