#include "export/image_writer.hpp"

#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "export/xmp.hpp"

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace otaru {
namespace {

struct Release {
    void operator()(IUnknown* p) const { p->Release(); }
};
template <class T>
using Com = std::unique_ptr<T, Release>;

struct Checker {
    const char* label;
    void operator()(HRESULT hr, const char* what) const {
        if (FAILED(hr)) {
            char buf[64];
            std::snprintf(buf, sizeof buf, " (HRESULT 0x%08lX)", static_cast<unsigned long>(hr));
            throw std::runtime_error(std::string(label) + " write failed: " + what + buf);
        }
    }
};

struct ComInit {
    bool owned = false;
    explicit ComInit(const Checker& check) {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr == RPC_E_CHANGED_MODE) return;   // the thread already has COM in another mode: use it as is
        check(hr, "CoInitializeEx");
        owned = true;
    }
    ~ComInit() {
        if (owned) CoUninitialize();
    }
};

uint32_t get(const raw::ExifTag& t, size_t off, size_t bytes) {
    uint32_t v = 0;
    for (size_t i = 0; i < bytes; ++i) v |= uint32_t(t.raw[off + i]) << (8 * (t.little_endian ? i : bytes - 1 - i));
    return v;
}

// Never written, even when the caller passes them (Global Constraints, privacy: the original's GPS pointer, unique id, owner name,
// MakerNote). Artist, Copyright and the two serial numbers are written when the caller passes them (P30-R11; what to pass is export_meta's
// decision, plan 30 task 3). GPS values come only as `gps` entries, which go to the GPS IFD and are not checked against this list.
struct PrivateTag {
    bool ifd0;
    uint16_t id;
};
constexpr PrivateTag kPrivateTags[] = {{true, 0x8825},    // GPSInfo
                                       {false, 0xA420},   // ImageUniqueID
                                       {false, 0xA430},   // CameraOwnerName
                                       {false, 0x927C}};  // MakerNote

// `root` is "/app1/ifd" (JPEG) or "/ifd" (TIFF).
void write_exif(IWICMetadataQueryWriter* w, const wchar_t* root, const raw::ExifTags& tags, int width, int height,
                const Checker& check) {
    auto put = [&](bool ifd0, uint16_t id, PROPVARIANT& pv, bool gps = false) {
        wchar_t name[96];
        std::swprintf(name, 96, L"%ls%ls/{ushort=%u}", root, gps ? L"/gps" : ifd0 ? L"" : L"/exif", unsigned(id));
        check(w->SetMetadataByName(name, &pv), "SetMetadataByName");
    };
    for (const raw::ExifTag& t : tags) {
        if (!t.gps && std::any_of(std::begin(kPrivateTags), std::end(kPrivateTags),
                                  [&](const PrivateTag& p) { return p.ifd0 == t.ifd0 && p.id == t.id; }))
            continue;
        size_t unit = 0;   // bytes per value
        switch (t.type) {
        case 1:
            if (!t.gps) continue;   // BYTE: GPSVersionID, GPSAltitudeRef only
            unit = 1;
            break;
        case 2: unit = 1; break;
        case 3: unit = 2; break;
        case 4: unit = 4; break;
        case 5: case 10: unit = 8; break;
        default: continue;   // not one of the whitelist's types
        }
        if (t.count == 0 || t.raw.size() < size_t(t.count) * unit) continue;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        std::string str;
        std::vector<USHORT> u16;
        std::vector<ULARGE_INTEGER> u64;
        std::vector<LARGE_INTEGER> i64;
        std::vector<BYTE> u8v;
        const bool vec = t.count > 1;
        if (t.type == 1) {
            u8v.assign(t.raw.begin(), t.raw.begin() + t.count);
            if (vec) pv.vt = VT_VECTOR | VT_UI1, pv.caub.cElems = ULONG(u8v.size()), pv.caub.pElems = u8v.data();
            else pv.vt = VT_UI1, pv.bVal = u8v[0];
        } else if (t.type == 2) {
            str.assign(reinterpret_cast<const char*>(t.raw.data()), strnlen(reinterpret_cast<const char*>(t.raw.data()), t.raw.size()));
            pv.vt = VT_LPSTR, pv.pszVal = str.data();
        } else if (t.type == 3) {
            for (uint32_t i = 0; i < t.count; ++i) u16.push_back(USHORT(get(t, 2 * i, 2)));
            if (vec) pv.vt = VT_VECTOR | VT_UI2, pv.caui.cElems = ULONG(u16.size()), pv.caui.pElems = u16.data();
            else pv.vt = VT_UI2, pv.uiVal = u16[0];
        } else if (t.type == 4) {
            if (vec) continue;   // no whitelist tag is a LONG array
            pv.vt = VT_UI4, pv.ulVal = get(t, 0, 4);
        } else if (t.type == 5) {   // WIC RATIONAL: low dword numerator, high dword denominator
            for (uint32_t i = 0; i < t.count; ++i) {
                ULARGE_INTEGER v;
                v.LowPart = get(t, 8 * i, 4), v.HighPart = get(t, 8 * i + 4, 4);
                u64.push_back(v);
            }
            if (vec) pv.vt = VT_VECTOR | VT_UI8, pv.cauh.cElems = ULONG(u64.size()), pv.cauh.pElems = u64.data();
            else pv.vt = VT_UI8, pv.uhVal = u64[0];
        } else {   // 10, SRATIONAL
            for (uint32_t i = 0; i < t.count; ++i) {
                LARGE_INTEGER v;
                v.LowPart = get(t, 8 * i, 4), v.HighPart = LONG(get(t, 8 * i + 4, 4));
                i64.push_back(v);
            }
            if (vec) pv.vt = VT_VECTOR | VT_I8, pv.cah.cElems = ULONG(i64.size()), pv.cah.pElems = i64.data();
            else pv.vt = VT_I8, pv.hVal = i64[0];
        }
        put(t.ifd0, t.id, pv, t.gps);
    }
    // written by OTARU: the pixels are rotated, in the export's colour space, and have its own size and software
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_UI2, pv.uiVal = 1;
    put(true, 0x0112, pv);   // Orientation
    std::string sw = "OTARU";
    pv.vt = VT_LPSTR, pv.pszVal = sw.data();
    put(true, 0x0131, pv);   // Software
    char now[20];
    const std::time_t tt = std::time(nullptr);
    std::strftime(now, sizeof now, "%Y:%m:%d %H:%M:%S", std::localtime(&tt));
    pv.vt = VT_LPSTR, pv.pszVal = now;
    put(true, 0x0132, pv);   // DateTime (file change)
    pv.vt = VT_UI4, pv.ulVal = ULONG(width);
    put(false, 0xA002, pv);  // PixelXDimension
    pv.ulVal = ULONG(height);
    put(false, 0xA003, pv);  // PixelYDimension
}

void encode(const fs::path& file, const void* pixels, size_t bytes, int width, int height, const wic::Options& o,
            const Checker& check) {
    using wic::Container;
    Com<IWICImagingFactory> factory;
    {
        IWICImagingFactory* f = nullptr;
        check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)), "WIC factory");
        factory.reset(f);
    }
    Com<IWICStream> stream;
    {
        IWICStream* s = nullptr;
        check(factory->CreateStream(&s), "CreateStream");
        stream.reset(s);
    }
    check(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE), "open output file");
    Com<IWICBitmapEncoder> encoder;
    {
        const GUID& cf = o.container == Container::Png    ? GUID_ContainerFormatPng
                         : o.container == Container::Jpeg ? GUID_ContainerFormatJpeg
                                                          : GUID_ContainerFormatTiff;
        IWICBitmapEncoder* e = nullptr;
        check(factory->CreateEncoder(cf, nullptr, &e), "CreateEncoder");
        encoder.reset(e);
    }
    check(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache), "encoder Initialize");
    Com<IWICBitmapFrameEncode> frame;
    Com<IPropertyBag2> props;
    {
        IWICBitmapFrameEncode* f = nullptr;
        IPropertyBag2* b = nullptr;
        check(encoder->CreateNewFrame(&f, &b), "CreateNewFrame");
        frame.reset(f);
        props.reset(b);
    }
    auto set_prop = [&](const wchar_t* name, VARIANT v) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(name);
        check(props->Write(1, &opt, &v), "property bag Write");
    };
    VARIANT v;
    VariantInit(&v);
    if (o.container == Container::Jpeg) {
        v.vt = VT_R4, v.fltVal = float(o.quality) / 100.0f;
        set_prop(L"ImageQuality", v);
        v.vt = VT_UI1, v.bVal = BYTE(WICJpegYCrCbSubsampling444);
        set_prop(L"JpegYCrCbSubsampling", v);
    } else if (o.container == Container::Tiff) {
        v.vt = VT_UI1, v.bVal = BYTE(WICTiffCompressionNone);
        set_prop(L"TiffCompressionMethod", v);
    }
    check(frame->Initialize(props.get()), "frame Initialize");
    check(frame->SetSize(UINT(width), UINT(height)), "SetSize");
    const bool wide = o.container != Container::Jpeg && o.bits == 16;   // 48bpp RGB (Tiff, Png 16 bits); the rest 24bpp BGR
    const GUID want = wide ? GUID_WICPixelFormat48bppRGB : GUID_WICPixelFormat24bppBGR;
    WICPixelFormatGUID fmt = want;
    check(frame->SetPixelFormat(&fmt), "SetPixelFormat");
    if (!IsEqualGUID(fmt, want))
        throw std::runtime_error(std::string(check.label) + " write failed: encoder rejected the pixel format");
    if (o.dpi > 0) check(frame->SetResolution(o.dpi, o.dpi), "SetResolution");
    if (o.icc) {
        IWICColorContext* c = nullptr;
        check(factory->CreateColorContext(&c), "CreateColorContext");
        Com<IWICColorContext> ctx(c);
        check(ctx->InitializeFromMemory(o.icc->data(), UINT(o.icc->size())), "ColorContext InitializeFromMemory");
        IWICColorContext* list[] = {ctx.get()};
        check(frame->SetColorContexts(1, list), "SetColorContexts");
    }
    const bool tiff_xmp = o.container == Container::Tiff && o.xmp && !o.xmp->empty();   // tag 700 (XMLPacket); Jpeg and Png: spliced after
    if ((o.exif && o.container != Container::Png) || tiff_xmp) {
        IWICMetadataQueryWriter* q = nullptr;
        check(frame->GetMetadataQueryWriter(&q), "GetMetadataQueryWriter");
        Com<IWICMetadataQueryWriter> qw(q);
        if (o.exif && o.container != Container::Png)
            write_exif(qw.get(), o.container == Container::Tiff ? L"/ifd" : L"/app1/ifd", *o.exif, width, height, check);
        if (tiff_xmp) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            pv.vt = VT_VECTOR | VT_UI1, pv.caub.cElems = ULONG(o.xmp->size());
            pv.caub.pElems = reinterpret_cast<UCHAR*>(const_cast<char*>(o.xmp->data()));
            check(qw->SetMetadataByName(L"/ifd/{ushort=700}", &pv), "SetMetadataByName XMLPacket");
        }
    }
    check(frame->WritePixels(UINT(height), UINT(width) * (wide ? 6u : 3u), UINT(bytes), static_cast<BYTE*>(const_cast<void*>(pixels))), "WritePixels");
    check(frame->Commit(), "frame Commit");
    check(encoder->Commit(), "encoder Commit");
}

void check_args(const char* who, std::span<const float> rgb, int width, int height) {
    if (width <= 0 || height <= 0 || rgb.size() != size_t(width) * size_t(height) * 3)
        throw std::invalid_argument(std::string(who) + ": bad size");
}

// clip to 0..1 (NaN -> 0). Callers scale in double and add 0.5: round to nearest, exact ties up.
inline double clip01(float v) { return v > 0.0f ? std::min(double(v), 1.0) : 0.0; }

// ---- XMP splice (JPEG APP1, PNG iTXt): the file WIC wrote is copied, a megabyte at a time, into a second file with the packet put in.
std::atomic<bool> g_splice_fail{false};   // wic::splice_fail_for_test

uint32_t crc32(const std::string& s) {   // PNG's CRC-32 (0xEDB88320), bit by bit: one chunk of a few KB
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : s) {
        c ^= b;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}
void be32(std::string& s, uint32_t v) {
    for (int sh = 24; sh >= 0; sh -= 8) s += char(uint8_t(v >> sh));
}

// The bytes to put in and where: JPEG, after SOI and every APPn segment; PNG, after the signature and IHDR.
struct Splice {
    std::string piece;
    uint64_t at = 0;
};
Splice splice_for(const fs::path& file, wic::Container c, const std::string& xmp, const Checker& check) {
    std::ifstream in(file, std::ios::binary);
    auto at = [&](uint64_t pos, size_t n) {
        std::string b(n, '\0');
        in.clear();
        in.seekg(std::streamoff(pos));
        in.read(b.data(), std::streamsize(n));
        if (size_t(in.gcount()) != n) throw std::runtime_error(std::string(check.label) + " write failed: the picture is shorter than its header");
        return b;
    };
    Splice s;
    if (c == wic::Container::Jpeg) {
        std::string soi = at(0, 2);
        if (soi != "\xFF\xD8") throw std::runtime_error("JPEG write failed: no SOI");
        s.at = 2;
        for (;;) {
            const std::string h = at(s.at, 4);
            if (uint8_t(h[0]) != 0xFF || uint8_t(h[1]) < 0xE0 || uint8_t(h[1]) > 0xEF) break;
            s.at += 2 + (uint64_t(uint8_t(h[2])) << 8 | uint8_t(h[3]));
        }
        std::string id = "http://ns.adobe.com/xap/1.0/";
        id += '\0';
        const size_t len = 2 + id.size() + xmp.size();   // the length field counts itself
        s.piece = "\xFF\xE1";
        s.piece += char(uint8_t(len >> 8));
        s.piece += char(uint8_t(len));
        s.piece += id + xmp;
    } else {
        if (at(0, 8) != std::string("\x89PNG\r\n\x1A\n", 8) || at(12, 4) != "IHDR") throw std::runtime_error("PNG write failed: no IHDR");
        s.at = 8 + 12 + 13;   // signature, then IHDR: length, type, 13 bytes, CRC
        std::string chunk = "iTXt";
        chunk += "XML:com.adobe.xmp";
        chunk += std::string(5, '\0');   // keyword end, not compressed, method, language tag (empty), translated keyword (empty)
        chunk += xmp;
        be32(s.piece, uint32_t(chunk.size() - 4));
        s.piece += chunk;
        be32(s.piece, crc32(chunk));
    }
    return s;
}

void copy_with(const fs::path& from, const fs::path& to, const Splice& s, const Checker& check) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) throw std::runtime_error(std::string(check.label) + " write failed: cannot open the XMP copy");
    std::vector<char> buf(size_t(1) << 20);
    auto copy = [&](uint64_t limit) {   // up to `limit` bytes, or to the end
        while (limit > 0 && in) {
            in.read(buf.data(), std::streamsize(std::min<uint64_t>(buf.size(), limit)));
            const auto n = in.gcount();
            out.write(buf.data(), n);
            limit -= uint64_t(n);
        }
    };
    copy(s.at);
    out.write(s.piece.data(), std::streamsize(s.piece.size()));
    if (g_splice_fail.exchange(false)) throw std::runtime_error(std::string(check.label) + " write failed: XMP splice (test hook)");
    copy(~uint64_t(0));
    out.flush();
    if (!out || in.bad()) throw std::runtime_error(std::string(check.label) + " write failed: XMP copy");
}

}  // namespace

namespace wic {

void require_absent(const fs::path& path) {
    if (fs::exists(path)) throw std::runtime_error("refusing to overwrite " + utf8_of(path.native()));
}

void write_file(const fs::path& path, const void* pixels, size_t bytes, int width, int height, const Options& options) {
    const Checker check{options.container == Container::Png ? "PNG" : options.container == Container::Jpeg ? "JPEG" : "TIFF"};
    const bool wide = options.container != Container::Jpeg && options.bits == 16;
    if (width <= 0 || height <= 0 || bytes != size_t(width) * size_t(height) * (wide ? 6 : 3))
        throw std::invalid_argument("write_file: the pixel bytes do not match the size and bits");
    if (options.xmp && options.xmp->size() > kXmpMax) throw std::invalid_argument("write_file: the XMP packet is over kXmpMax");
    fs::path tmp = path, tmp2 = path;
    tmp += ".otaru-tmp";
    tmp2 += ".otaru-tmp2";
    const bool splice = options.xmp && !options.xmp->empty() && options.container != Container::Tiff;   // Tiff: tag 700, inside encode
    if (fs::exists(tmp)) throw std::runtime_error("refusing to use existing temp file " + utf8_of(tmp.native()));
    if (splice && fs::exists(tmp2)) throw std::runtime_error("refusing to use existing temp file " + utf8_of(tmp2.native()));
    try {
        {
            ComInit com(check);
            encode(tmp, pixels, bytes, width, height, options, check);   // every WIC object is released before COM goes
        }
        const fs::path* ready = &tmp;
        if (splice) {
            copy_with(tmp, tmp2, splice_for(tmp, options.container, *options.xmp, check), check);
            fs::remove(tmp);
            ready = &tmp2;
        }
        // No MOVEFILE_REPLACE_EXISTING: a destination created since the exists() check is never replaced.
        if (!MoveFileExW(ready->c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error(std::string(check.label) + " write failed: cannot move into place (error " +
                                     std::to_string(GetLastError()) + ")");
    } catch (...) {
        std::error_code ec;
        fs::remove(tmp, ec);
        if (splice) fs::remove(tmp2, ec);   // not a file of someone else's that happens to have this name
        throw;
    }
}

void splice_fail_for_test() { g_splice_fail = true; }

namespace {

std::wstring widen(const char* s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

// The first item of a container (rdf:Alt / Bag / Seq: VT_UNKNOWN) or the value itself; nullopt for a type the tests do not use.
std::optional<std::wstring> text_of(const PROPVARIANT& pv) {
    auto join = [](auto count, auto at) {
        std::wstring s;
        for (decltype(count) i = 0; i < count; ++i) s += (i ? L"," : L"") + at(i);
        return s;
    };
    auto rat = [](const ULARGE_INTEGER& u) { return std::to_wstring(u.LowPart) + L"/" + std::to_wstring(u.HighPart); };
    auto srat = [](const LARGE_INTEGER& v) { return std::to_wstring(LONG(v.LowPart)) + L"/" + std::to_wstring(LONG(v.HighPart)); };
    switch (pv.vt) {
    case VT_LPWSTR: return std::wstring(pv.pwszVal);
    case VT_BSTR: return std::wstring(pv.bstrVal ? pv.bstrVal : L"");
    case VT_LPSTR: return widen(pv.pszVal);
    case VT_UI1: return std::to_wstring(pv.bVal);
    case VT_UI2: return std::to_wstring(pv.uiVal);
    case VT_UI4: return std::to_wstring(pv.ulVal);
    case VT_UI8: return rat(pv.uhVal);
    case VT_I8: return srat(pv.hVal);
    case VT_VECTOR | VT_UI1: return join(pv.caub.cElems, [&](ULONG i) { return std::to_wstring(pv.caub.pElems[i]); });
    case VT_VECTOR | VT_UI2: return join(pv.caui.cElems, [&](ULONG i) { return std::to_wstring(pv.caui.pElems[i]); });
    case VT_VECTOR | VT_UI8: return join(pv.cauh.cElems, [&](ULONG i) { return rat(pv.cauh.pElems[i]); });
    case VT_VECTOR | VT_I8: return join(pv.cah.cElems, [&](ULONG i) { return srat(pv.cah.pElems[i]); });
    case VT_UNKNOWN: {
        IWICMetadataQueryReader* r = nullptr;
        if (!pv.punkVal || FAILED(pv.punkVal->QueryInterface(IID_PPV_ARGS(&r)))) return std::nullopt;
        Com<IWICMetadataQueryReader> reader(r);
        PROPVARIANT item;
        PropVariantInit(&item);
        std::optional<std::wstring> out;
        if (SUCCEEDED(reader->GetMetadataByName(L"/{ushort=0}", &item))) out = text_of(item);
        PropVariantClear(&item);
        return out;
    }
    default: return std::nullopt;
    }
}

struct Reader {   // a file's first frame and its metadata query reader, for the tests' read-backs
    ComInit com{Checker{"read"}};
    Com<IWICImagingFactory> factory;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICMetadataQueryReader> query;
    explicit Reader(const fs::path& file) {
        const Checker check{"read"};
        IWICImagingFactory* f = nullptr;
        check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)), "WIC factory");
        factory.reset(f);
        IWICBitmapDecoder* d = nullptr;
        check(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d), "decoder");
        Com<IWICBitmapDecoder> dec(d);
        IWICBitmapFrameDecode* fr = nullptr;
        check(dec->GetFrame(0, &fr), "GetFrame");
        frame.reset(fr);
        IWICMetadataQueryReader* q = nullptr;
        if (SUCCEEDED(frame->GetMetadataQueryReader(&q))) query.reset(q);
    }
};   // members go in reverse order: the WIC objects before COM

}  // namespace

std::optional<std::wstring> read_text(const fs::path& file, std::wstring_view query) {
    Reader r(file);
    if (!r.query) return std::nullopt;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::optional<std::wstring> out;
    if (SUCCEEDED(r.query->GetMetadataByName(std::wstring(query).c_str(), &pv))) out = text_of(pv);
    PropVariantClear(&pv);
    return out;
}

std::vector<std::wstring> read_list(const fs::path& file, std::wstring_view query) {
    Reader r(file);
    std::vector<std::wstring> out;
    if (!r.query) return out;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(r.query->GetMetadataByName(std::wstring(query).c_str(), &pv)) && pv.vt == VT_UNKNOWN && pv.punkVal) {
        IWICMetadataQueryReader* c = nullptr;
        if (SUCCEEDED(pv.punkVal->QueryInterface(IID_PPV_ARGS(&c)))) {
            Com<IWICMetadataQueryReader> items(c);
            for (unsigned i = 0;; ++i) {
                PROPVARIANT item;
                PropVariantInit(&item);
                const std::wstring q = L"/{ushort=" + std::to_wstring(i) + L"}";
                const bool got = SUCCEEDED(items->GetMetadataByName(q.c_str(), &item));
                if (got)
                    if (auto t = text_of(item)) out.push_back(*t);
                PropVariantClear(&item);
                if (!got) break;
            }
        }
    }
    PropVariantClear(&pv);
    return out;
}

std::vector<uint8_t> read_icc(const fs::path& file) {
    Reader r(file);
    UINT n = 0;
    if (FAILED(r.frame->GetColorContexts(0, nullptr, &n)) || n == 0) return {};
    IWICColorContext* c = nullptr;
    if (FAILED(r.factory->CreateColorContext(&c))) return {};
    Com<IWICColorContext> ctx(c);
    IWICColorContext* list[] = {ctx.get()};
    UINT got = 0, len = 0;
    if (FAILED(r.frame->GetColorContexts(1, list, &got)) || FAILED(ctx->GetProfileBytes(0, nullptr, &len))) return {};
    std::vector<uint8_t> bytes(len);
    if (FAILED(ctx->GetProfileBytes(len, bytes.data(), &len))) return {};
    bytes.resize(len);
    return bytes;
}

}  // namespace wic

void write_image(const fs::path& path, std::span<const float> rgb, int width, int height, const WriteSpec& spec) {
    check_args("write_image", rgb, width, height);
    const bool jpeg = spec.format == ImageFormat::Jpeg;
    if (spec.bits != 8 && (jpeg || spec.bits != 16)) throw std::invalid_argument("write_image: bits must be 8 (JPEG) or 8 | 16 (TIFF, PNG)");
    if (jpeg && (spec.quality < 1 || spec.quality > 100)) throw std::invalid_argument("write_image: quality must be 1..100");
    if (spec.space == ExportSpace::ProPhotoRGB && spec.bits != 16)   // 16-bit only (spec 13 "Export", P10-R23, P30-R7)
        throw std::invalid_argument("write_image: ProPhoto RGB needs a 16-bit file");
    if (spec.xmp.size() > kXmpMax) throw std::invalid_argument("write_image: the XMP packet is over kXmpMax");
    wic::require_absent(path);
    const auto icc = export_icc(spec.space, spec.icc_dir);
    wic::Options o;
    o.container = jpeg ? wic::Container::Jpeg : spec.format == ImageFormat::Tiff ? wic::Container::Tiff : wic::Container::Png;
    o.quality = spec.quality, o.icc = &icc, o.exif = spec.exif, o.dpi = spec.dpi, o.bits = spec.bits, o.xmp = &spec.xmp;
    if (spec.bits == 16) {
        std::vector<uint16_t> px(rgb.size());
        for (size_t i = 0; i < rgb.size(); ++i) px[i] = uint16_t(clip01(rgb[i]) * 65535.0 + 0.5);
        wic::write_file(path, px.data(), px.size() * sizeof(uint16_t), width, height, o);
    } else {
        std::vector<uint8_t> bgr(rgb.size());
        for (size_t i = 0; i < rgb.size(); i += 3)
            for (size_t c = 0; c < 3; ++c) bgr[i + 2 - c] = uint8_t(clip01(rgb[i + c]) * 255.0 + 0.5);
        wic::write_file(path, bgr.data(), bgr.size(), width, height, o);
    }
}

void write_jpeg8(const fs::path& path, std::span<const float> rgb, int width, int height, int quality,
                 const raw::ExifTags& exif, ExportSpace space, const fs::path& icc_dir, int dpi) {
    WriteSpec s;
    s.format = ImageFormat::Jpeg, s.quality = quality, s.space = space, s.icc_dir = icc_dir, s.dpi = dpi, s.exif = &exif;
    write_image(path, rgb, width, height, s);
}

void write_tiff16(const fs::path& path, std::span<const float> rgb, int width, int height, const raw::ExifTags& exif,
                  ExportSpace space, const fs::path& icc_dir, int dpi) {
    WriteSpec s;
    s.format = ImageFormat::Tiff, s.bits = 16, s.space = space, s.icc_dir = icc_dir, s.dpi = dpi, s.exif = &exif;
    write_image(path, rgb, width, height, s);
}

}  // namespace otaru
