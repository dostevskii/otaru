#include "export/image_writer_os.hpp"

#include <windows.h>
#include <wincodec.h>

#include <cstdio>
#include <cstring>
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

constexpr auto get = wic::exif_uint;

// `root` is "/app1/ifd" (JPEG) or "/ifd" (TIFF).
void write_exif(IWICMetadataQueryWriter* w, const wchar_t* root, const raw::ExifTags& tags, int width, int height,
                const Checker& check) {
    auto put = [&](bool ifd0, uint16_t id, PROPVARIANT& pv, bool gps = false) {
        wchar_t name[96];
        std::swprintf(name, 96, L"%ls%ls/{ushort=%u}", root, gps ? L"/gps" : ifd0 ? L"" : L"/exif", unsigned(id));
        check(w->SetMetadataByName(name, &pv), "SetMetadataByName");
    };
    for (const raw::ExifTag& t : wic::exif_to_write(tags, width, height)) {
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

}  // namespace

namespace wic {

void encode_file(const fs::path& file, const void* pixels, size_t bytes, int width, int height, const Options& options, const char* label) {
    const Checker check{label};
    ComInit com(check);
    encode(file, pixels, bytes, width, height, options, check);   // every WIC object is released before COM goes
}

void move_into_place(const fs::path& from, const fs::path& to, const char* label) {
    // No MOVEFILE_REPLACE_EXISTING: a destination created since the exists() check is never replaced.
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error(std::string(label) + " write failed: cannot move into place (error " + std::to_string(GetLastError()) + ")");
}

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

}  // namespace otaru
