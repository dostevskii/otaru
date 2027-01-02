#include "raw/raw_pictures.hpp"

#include "engine/paths.hpp"
#include "raw/image_decode.hpp"

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

// Not in MinGW-w64's wincodec.h; declared from the Windows SDK's wincodec.h (as docs/superpowers/research/
// 2026-11-14-m6-io-scripts/p02_m6io.cpp does).
MIDL_INTERFACE("3B16811B-6A43-4ec9-B713-3D5A0C13B940")
IWICBitmapSourceTransform : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* prc, UINT uiWidth, UINT uiHeight, WICPixelFormatGUID* pguidDstFormat,
                                                 WICBitmapTransformOptions dstTransform, UINT nStride, UINT cbBufferSize, BYTE* pbBuffer) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClosestSize(UINT* puiWidth, UINT* puiHeight) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClosestPixelFormat(WICPixelFormatGUID* pguidDstFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE DoesSupportTransform(WICBitmapTransformOptions dstTransform, BOOL* pfIsSupported) = 0;
};
__CRT_UUID_DECL(IWICBitmapSourceTransform, 0x3b16811b, 0x6a43, 0x4ec9, 0xb7, 0x13, 0x3d, 0x5a, 0x0c, 0x13, 0xb9, 0x40)

namespace otaru::raw {
namespace {

[[noreturn]] void fail(const std::filesystem::path& file, const std::string& what) { throw RawError(utf8_of(file.native()) + ": " + what); }

struct Release {
    void operator()(IUnknown* p) const { p->Release(); }
};
template <class T>
using Com = std::unique_ptr<T, Release>;

void hr_check(const std::filesystem::path& file, HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[48];
        std::snprintf(buf, sizeof buf, " (HRESULT 0x%08lX)", static_cast<unsigned long>(hr));
        fail(file, std::string("preview decode failed: ") + what + buf);
    }
}

struct ComInit {
    bool owned = false;
    explicit ComInit(const std::filesystem::path& file) {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr == RPC_E_CHANGED_MODE) return;  // the thread already has COM in another mode: use it as is
        hr_check(file, hr, "CoInitializeEx");
        owned = true;
    }
    ~ComInit() {
        if (owned) CoUninitialize();
    }
};

// WICBitmapInterpolationModeHighQualityCubic (Windows 10 and later); missing from MinGW-w64's wincodec.h.
constexpr auto kHighQualityCubic = WICBitmapInterpolationMode(4);

}  // namespace

Preview decode_jpeg(const std::filesystem::path& file, const void* data, size_t n, int long_side, int max_side,
                    const Cover* cover) {
    const auto hc = [&](HRESULT hr, const char* what) {
        if (data) hr_check(file, hr, what);
        else if (FAILED(hr)) throw RawError(hr_message(file, what, hr));
    };
    ComInit com(file);
    Com<IWICImagingFactory> factory;
    {
        IWICImagingFactory* f = nullptr;
        hc(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)), "WIC factory");
        factory.reset(f);
    }
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> decoder;
    if (data) {
        {
            IWICStream* s = nullptr;
            hc(factory->CreateStream(&s), "CreateStream");
            stream.reset(s);
        }
        hc(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(data)), DWORD(n)), "InitializeFromMemory");
        IWICBitmapDecoder* d = nullptr;
        hc(factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, &d),
                 "CreateDecoderFromStream");
        decoder.reset(d);
    } else {
        IWICBitmapDecoder* d = nullptr;
        hc(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d),
           "CreateDecoderFromFilename");
        decoder.reset(d);
    }
    Com<IWICBitmapFrameDecode> frame;
    {
        IWICBitmapFrameDecode* f = nullptr;
        hc(decoder->GetFrame(0, &f), "GetFrame");
        frame.reset(f);
    }
    IWICBitmapSource* src = frame.get();
    UINT w = 0, h = 0;
    hc(frame->GetSize(&w, &h), "GetSize");
    if (uint64_t(w) * h > kMaxJpegPixels || (max_side > 0 && std::max(w, h) > UINT(max_side)))
        fail(file, std::string(data ? "JPEG" : "image") + " too large: " + std::to_string(w) + "x" + std::to_string(h));
    UINT tw = w, th = h;   // the size returned
    Com<IWICBitmap> reduced;
    Com<IWICBitmapSourceTransform> st;   // the decoder's own DCT reduction; without it the scaler alone reduces the frame
    if (long_side > 0 && std::max(w, h) > UINT(long_side)) {
        const double r = double(long_side) / double(std::max(w, h));
        tw = std::max(1u, UINT(std::lround(w * r)));
        th = std::max(1u, UINT(std::lround(h * r)));
        IWICBitmapSourceTransform* t = nullptr;
        if (SUCCEEDED(frame->QueryInterface(IID_PPV_ARGS(&t)))) st.reset(t);
    }
    if (st) {
        UINT cw = tw, ch = th;
        hc(st->GetClosestSize(&cw, &ch), "GetClosestSize");
        for (int step = 0; step < 3 && (cw < tw || ch < th); ++step) {   // below the target: the next DCT step up
            cw = std::min(w, cw * 2), ch = std::min(h, ch * 2);
            hc(st->GetClosestSize(&cw, &ch), "GetClosestSize");
        }
        if (cw < tw || ch < th || cw > w || ch > h) cw = w, ch = h;   // never below the target nor above the frame
        WICPixelFormatGUID fmt{};
        hc(frame->GetPixelFormat(&fmt), "GetPixelFormat");
        hc(st->GetClosestPixelFormat(&fmt), "GetClosestPixelFormat");
        {
            IWICBitmap* b = nullptr;
            hc(factory->CreateBitmap(cw, ch, fmt, WICBitmapCacheOnLoad, &b), "CreateBitmap");
            reduced.reset(b);
        }
        {
            const WICRect all{0, 0, INT(cw), INT(ch)};
            IWICBitmapLock* l = nullptr;
            hc(reduced->Lock(&all, WICBitmapLockWrite, &l), "Lock");
            Com<IWICBitmapLock> lock(l);
            UINT stride = 0, size = 0;
            BYTE* px = nullptr;
            hc(lock->GetStride(&stride), "GetStride");
            hc(lock->GetDataPointer(&size, &px), "GetDataPointer");
            hc(st->CopyPixels(nullptr, cw, ch, &fmt, WICBitmapTransformRotate0, stride, size, px), "scaled CopyPixels");
        }
        src = reduced.get();
    }
    Com<IWICFormatConverter> conv;
    {
        IWICFormatConverter* c = nullptr;
        hc(factory->CreateFormatConverter(&c), "CreateFormatConverter");
        conv.reset(c);
    }
    hc(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom),
             "converter Initialize");
    src = conv.get();
    Com<IWICBitmapScaler> scaler;
    UINT sw = 0, sh = 0;
    hc(src->GetSize(&sw, &sh), "GetSize");
    if (sw != tw || sh != th) {
        IWICBitmapScaler* sc = nullptr;
        hc(factory->CreateBitmapScaler(&sc), "CreateBitmapScaler");
        scaler.reset(sc);
        hc(scaler->Initialize(src, tw, th, kHighQualityCubic), "scaler Initialize");
        src = scaler.get();
    }
    Preview p;
    p.jpeg_width = int(w);
    p.jpeg_height = int(h);
    w = tw, h = th;
    const JpegPlace pl = cover ? jpeg_place(cover->frame_w, cover->frame_h, cover->left, cover->top, cover->w, cover->h, int(w), int(h))
                               : JpegPlace{};
    if (pl.w > 0) {
        p.width = pl.w;
        p.height = pl.h;
        p.bgra.resize(size_t(pl.w) * size_t(pl.h) * 4);
        const size_t at = (size_t(pl.y) * size_t(pl.w) + size_t(pl.x)) * 4;
        hc(src->CopyPixels(nullptr, UINT(pl.w) * 4, UINT(p.bgra.size() - at), p.bgra.data() + at), "CopyPixels");
        fill_margins(p.bgra, pl, int(w), int(h));
        return p;
    }
    p.width = int(w);
    p.height = int(h);
    p.bgra.resize(size_t(w) * h * 4);
    hc(src->CopyPixels(nullptr, w * 4, UINT(p.bgra.size()), p.bgra.data()), "CopyPixels");
    return p;
}

std::vector<uint8_t> reduce_bgra(const std::filesystem::path& file, int w, int h, const std::function<void(uint8_t* dst, size_t stride)>& fill,
                                 int tw, int th) {
    ComInit com(file);
    Com<IWICImagingFactory> factory;
    {
        IWICImagingFactory* f = nullptr;
        hr_check(file, CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)), "WIC factory");
        factory.reset(f);
    }
    Com<IWICBitmap> bitmap;   // the same source CreateBitmapFromMemory made (32bppBGRA), filled in place instead of from a copy
    {
        IWICBitmap* b = nullptr;
        hr_check(file, factory->CreateBitmap(UINT(w), UINT(h), GUID_WICPixelFormat32bppBGRA, WICBitmapCacheOnLoad, &b), "CreateBitmap");
        bitmap.reset(b);
        const WICRect all{0, 0, INT(w), INT(h)};
        IWICBitmapLock* l = nullptr;
        hr_check(file, bitmap->Lock(&all, WICBitmapLockWrite, &l), "Lock");
        Com<IWICBitmapLock> lock(l);
        UINT stride = 0, size = 0;
        BYTE* px = nullptr;
        hr_check(file, lock->GetStride(&stride), "GetStride");
        hr_check(file, lock->GetDataPointer(&size, &px), "GetDataPointer");
        fill(px, stride);
    }
    Com<IWICBitmapScaler> scaler;
    {
        IWICBitmapScaler* s = nullptr;
        hr_check(file, factory->CreateBitmapScaler(&s), "CreateBitmapScaler");
        scaler.reset(s);
    }
    hr_check(file, scaler->Initialize(bitmap.get(), UINT(tw), UINT(th), kHighQualityCubic), "scaler Initialize");
    std::vector<uint8_t> out(size_t(tw) * size_t(th) * 4);
    hr_check(file, scaler->CopyPixels(nullptr, UINT(tw) * 4, UINT(out.size()), out.data()), "CopyPixels");
    return out;
}

ComApartment::ComApartment() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    owned_ = hr == S_OK || hr == S_FALSE;
}

ComApartment::~ComApartment() {
    if (owned_) CoUninitialize();
}

}  // namespace otaru::raw
