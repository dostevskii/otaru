#include "raw/raw_decode.hpp"

#include "engine/paths.hpp"
#include "raw/image_decode.hpp"
#include "raw/image_meta.hpp"
#include "raw/lens_read.hpp"
#include "engine/code_value.hpp"

#include <libraw/libraw.h>

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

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

// path::string() goes through the ANSI code page and can throw for other characters.

[[noreturn]] void fail(const std::filesystem::path& file, const std::string& what, int code = 0) {
    std::string msg = utf8_of(file.native()) + ": " + what;
    if (code != 0) msg += std::string(": ") + libraw_strerror(code);
    throw RawError(msg);
}

void check(const std::filesystem::path& file, const char* step, int code) {
    if (code != LIBRAW_SUCCESS) fail(file, step, code);
}

// The whole file in memory (read_jpeg).
std::vector<char> read_file(const std::filesystem::path& file) {
    std::ifstream f(file, std::ios::binary);
    if (!f) fail(file, "cannot open file");
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    f.seekg(0, std::ios::beg);
    if (!f || size < 0) fail(file, "read error");
    if (size == 0) fail(file, "empty file");
    std::vector<char> buf(static_cast<size_t>(size));
    f.read(buf.data(), size);
    if (!f) fail(file, "read error");
    return buf;
}

// What one LibRaw open captures through exif_cb; either may be null (not captured).
struct Capture {
    ExifTags* exif;
    LensTags* lens;   // plan 20 (P20-R3)
    ExifTags* held = nullptr;   // P30-R10: the GPS IFD and the two serial numbers; only decode_as_shot asks for them
};

// Plan 20 (P20-R3): Sony's lens entries of any TIFF IFD (the raw SubIFD): 0x7031..0x7037 but 0x7033, SHORT or SSHORT, at most 4096
// bytes, the first of each; the values read as int16 in the file's order (ord).
void lens_cb(LensTags& t, uint16_t id, int type, int len, unsigned int ord, void* ifp) {
    std::vector<int16_t>* arr = id == 0x7032 ? &t.sony_vig : id == 0x7035 ? &t.sony_ca : id == 0x7037 ? &t.sony_dist : nullptr;
    std::optional<int>* set = id == 0x7031 ? &t.sony_vig_set : id == 0x7034 ? &t.sony_ca_set : id == 0x7036 ? &t.sony_dist_set : nullptr;
    if (!arr && !set) return;
    if ((type != 3 && type != 8) || len <= 0 || size_t(len) * 2 > 4096) return;
    if ((arr && !arr->empty()) || (set && set->has_value())) return;   // first occurrence wins
    std::vector<uint8_t> b(size_t(len) * 2);
    if (static_cast<LibRaw_abstract_datastream*>(ifp)->read(b.data(), 1, b.size()) != int(b.size())) return;
    std::vector<int16_t> v(b.size() / 2);
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = int16_t(ord == 0x4949 ? b[2 * i] | b[2 * i + 1] << 8 : b[2 * i] << 8 | b[2 * i + 1]);
    if (arr) *arr = std::move(v);
    else *set = type == 3 ? int(uint16_t(v[0])) : int(v[0]);
}

// Plan 20b (P20b-R4..R6): the other makers' lens entries, Sony's rules (the type and the count as the maker writes them, at most 4096
// bytes, the first of each): exif_cb's Panasonic 0x0119 (0x30119: 32 bytes of int16, or 16 SHORT/SSHORT) and FujiIFD 0xF00B, 0xF00F,
// 0xF010 (SRATIONAL, any TIFF IFD), makernotes_cb's Olympus ImageProcessing 0x150A (4 FLOAT) and 0x150C (6 FLOAT). makernote: the
// entry came through makernotes_cb. True when the entry is one of these (taken or not).
bool lens_tag(LensTags& t, int tag, int type, int len, unsigned int ord, void* ifp, bool makernote) {
    const bool olympus = makernote && (tag == 0x2040150A || tag == 0x2040150C);
    const bool pana = !makernote && tag == 0x30119;
    const bool fuji = !makernote && (tag >> 20) >= 1 && ((tag & 0xFFFF) == 0xF00B || (tag & 0xFFFF) == 0xF00F || (tag & 0xFFFF) == 0xF010);
    if (!olympus && !pana && !fuji) return false;
    auto& s = *static_cast<LibRaw_abstract_datastream*>(ifp);
    const auto bytes = [&](size_t n, std::vector<uint8_t>& b) {
        b.resize(n);
        return n > 0 && n <= 4096 && s.read(b.data(), 1, int(n)) == int(n);
    };
    const auto u32 = [&](const uint8_t* p) {
        return ord == 0x4949 ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                             : uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
    };
    std::vector<uint8_t> b;
    if (olympus) {
        auto& out = tag == 0x2040150A ? t.olympus_dist : t.olympus_ca;
        if (type != 11 || len != (tag == 0x2040150A ? 4 : 6) || !out.empty() || !bytes(size_t(len) * 4, b)) return true;
        for (int i = 0; i < len; ++i) out.push_back(std::bit_cast<float>(u32(&b[size_t(i) * 4])));
    } else if (pana) {
        if (!t.pana_dist.empty() || !((type == 7 && len == 32) || ((type == 3 || type == 8) && len == 16)) || !bytes(32, b)) return true;
        for (size_t i = 0; i < 16; ++i)
            t.pana_dist.push_back(int16_t(ord == 0x4949 ? b[2 * i] | b[2 * i + 1] << 8 : b[2 * i] << 8 | b[2 * i + 1]));
    } else {
        auto& out = (tag & 0xFFFF) == 0xF00B ? t.fuji_dist : (tag & 0xFFFF) == 0xF00F ? t.fuji_ca : t.fuji_vig;
        if (type != 10 || len <= 0 || size_t(len) * 8 > 4096 || !out.empty() || !bytes(size_t(len) * 8, b)) return true;
        for (int i = 0; i < len; ++i) {
            const int32_t num = int32_t(u32(&b[size_t(i) * 8])), den = int32_t(u32(&b[size_t(i) * 8 + 4]));
            out.push_back(den == 0 ? std::numeric_limits<double>::quiet_NaN() : double(num) / den);
        }
    }
    return true;
}

// LibRaw makernotes parser callback (plan 20b): the Olympus entries only
void makernotes_cb(void* ctx, int tag, int type, int len, unsigned int ord, void* ifp, INT64) {
    const Capture& cap = *static_cast<Capture*>(ctx);
    if (cap.lens) lens_tag(*cap.lens, tag, type, len, ord, ifp, true);
}

// LibRaw exif parser callback: tag | ((ifd + 1) << 20) for TIFF IFDs, the plain tag for the EXIF IFD.
// The allow-list, type_size and sort_by_allow_list are in raw/image_meta (plan 17 task 2), shared with parse_exif.
void exif_cb(void* ctx, int tag, int type, int len, unsigned int ord, void* ifp, INT64) {
    const Capture& cap = *static_cast<Capture*>(ctx);
    if (cap.lens && (tag >> 20) >= 1 && (tag & 0xFFFF) >= 0x7031 && (tag & 0xFFFF) <= 0x7037) {
        lens_cb(*cap.lens, uint16_t(tag & 0xFFFF), type, len, ord, ifp);
        return;   // none of these is on the EXIF allow-list
    }
    if (cap.lens && lens_tag(*cap.lens, tag, type, len, ord, ifp, false)) return;   // nor these
    const bool gps = (tag & ~0xFFFF) == 0x50000;   // LibRaw: the GPS IFD's entries come as tag | 0x50000
    const bool ifd0 = (tag >> 20) == 1;
    if (!ifd0 && !gps && (tag & ~0xFFFF) != 0) return;
    const uint16_t id = uint16_t(tag & 0xFFFF);
    // P30-R10: the GPS IFD and the two serial numbers go to their own list, never to the allow-listed one
    const bool to_held = gps || held_tag(ifd0, id);
    ExifTags* target = to_held ? cap.held : (exif_allowed(ifd0, id) ? cap.exif : nullptr);
    if (!target) return;
    auto& tags = *target;
    for (const ExifTag& t : tags)
        if (t.gps == gps && t.ifd0 == ifd0 && t.id == id) return;  // first occurrence wins
    const size_t n = size_t(len) * type_size(type);
    if (len < 0 || n > 4096) return;
    ExifTag t;
    t.gps = gps;
    t.ifd0 = ifd0;
    t.id = id;
    t.type = uint16_t(type);
    t.count = uint32_t(len);
    t.little_endian = ord == 0x4949;
    t.raw.resize(n);
    if (static_cast<LibRaw_abstract_datastream*>(ifp)->read(t.raw.data(), 1, n) != int(n)) return;
    tags.push_back(std::move(t));
}

// cap: what exif_cb captures (it must outlive the LibRaw); null: nothing
std::unique_ptr<LibRaw> open_raw(const std::filesystem::path& file, Capture* cap) {
    auto lr = std::make_unique<LibRaw>();  // heap: LibRaw is ~1 MB (doc/API-notes.html, "Stack Usage")
    if (cap) lr->set_exifparser_handler(exif_cb, cap);
    if (cap && cap->lens) lr->set_makernotes_handler(makernotes_cb, cap);   // plan 20b: Olympus's lens entries
    check(file, "open", lr->open_file(file.c_str()));
    return lr;
}

// Plan 17b (owner 2026-12-06: the decode's memory): frees the unpacked raw data once dcraw_process has copied it into image
// (raw2image_ex, its first step). Nothing after that reads it (only a second dcraw_process or raw2image would, and the decode
// calls neither); recycle() then finds nothing to free. LibRaw::free (its own memory manager, which allocated it) is protected:
// named through a class that is never made. A LibRaw subclass object would emit a vtable, and the linker could then take
// LibRaw's virtual placeholders (src/*/*_ph.cpp, no-op copy_bayer, dcraw_process ...) from the archive.
void free_raw(LibRaw& lr) {
    struct Access : LibRaw {
        using LibRaw::free;
    };
    auto& r = lr.imgdata.rawdata;
    (lr.*&Access::free)(r.raw_alloc);
    r.raw_alloc = nullptr;
    r.raw_image = nullptr;   // all of these pointed into raw_alloc
    r.color4_image = nullptr;
    r.color3_image = nullptr;
    r.float_image = nullptr;
    r.float3_image = nullptr;
    r.float4_image = nullptr;
}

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

// A file can declare a small JPEG and hold a huge one (a decompression bomb): the JPEG's real size is checked before any
// pixels are decoded. At most this many pixels, and inside a RAW a long side at most twice the RAW's.
// (kMaxJpegPixels is in raw_decode.hpp)

// JPEG bytes -> 32bppBGRA, copied out, NOT rotated (WIC's rotator on a frame takes 60 s). max_side > 0: a longer side
// is refused, as is a JPEG over kMaxJpegPixels (RawError "JPEG too large"). long_side > 0 reduces the image so its long
// side is at most long_side: the decoder's own DCT scaling to the smallest size it gives that is not below the target,
// then HighQualityCubic to exactly the target when that is still larger.
// data == nullptr (plan 17 task 3): the image file itself, through WIC's file decoder (any format; the size cap says "image too
// large", a failed call is image_decode's hr_message).
// cover (plan 22d, F1): the camera crop the JPEG covers (frame_w x frame_h, left, top, w x h): its pixels are written straight into a
// picture of the frame's shape at jpeg_place's offset (no copy), the margins filled after
struct Cover {
    int frame_w = 0, frame_h = 0, left = 0, top = 0, w = 0, h = 0;
};
Preview decode_jpeg(const std::filesystem::path& file, const void* data, size_t n, int long_side = 0, int max_side = 0,
                    const Cover* cover = nullptr) {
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

}  // namespace

void lens_cb_for_test(LensTags& t, uint16_t id, int type, int len, unsigned int ord, std::span<const uint8_t> stream) {
    LibRaw_buffer_datastream ds(stream.data(), stream.size());
    lens_cb(t, id, type, len, ord, &ds);
}

void lens_tag_for_test(LensTags& t, int tag, int type, int len, unsigned int ord, std::span<const uint8_t> stream, bool makernote) {
    LibRaw_buffer_datastream ds(stream.data(), stream.size());
    Capture cap{nullptr, &t};
    if (makernote) makernotes_cb(&cap, tag, type, len, ord, &ds, 0);
    else exif_cb(&cap, tag, type, len, ord, &ds, 0);
}

CapturedEntry exif_entry_for_test(int tag, int type, int count, std::span<const uint8_t> value, bool little_endian) {
    LibRaw_buffer_datastream ds(value.data(), value.size());
    CapturedEntry out;
    Capture cap{&out.exif, nullptr, &out.held};
    exif_cb(&cap, tag, type, count, little_endian ? 0x4949u : 0x4D4Du, &ds, 0);
    return out;
}

// Upright by the LibRaw flip, as LibRaw's flip_index: 4 swaps the axes, then 2 mirrors the rows, 1 the columns.
Preview upright(Preview s) {
    const int f = s.flip;
    s.flip = 0;
    if ((f & 7) == 0) return s;
    Preview d;
    d.jpeg_width = s.jpeg_width, d.jpeg_height = s.jpeg_height;
    d.width = (f & 4) ? s.height : s.width;
    d.height = (f & 4) ? s.width : s.height;
    d.bgra = flip_pixels(s.bgra, s.width, s.height, 4, f);
    return d;
}

JpegPlace jpeg_place(int frame_w, int frame_h, int left, int top, int cw, int ch, int jw, int jh) {
    // The RAW is untrusted: all sums in int64, and only a small inset is placed (every camera measured in plan 22d
    // covers >= 98 % of each side), so a crafted tiny crop on a huge frame cannot blow the padded size up.
    const int64_t fw = frame_w, fh = frame_h, l = left, t = top, w = cw, h = ch, iw = jw, ih = jh;
    if (w <= 0 || h <= 0 || iw <= 0 || ih <= 0 || l < 0 || t < 0 || l + w > fw || t + h > fh) return {};
    if (w == fw && h == fh) return {};
    if (fw * 10 > w * 11 || fh * 10 > h * 11) return {};   // margins over 10 % of the crop: not an inset, as today
    if (std::abs((double(iw) / ih) / (double(w) / h) - 1) > 0.005) return {};
    const int64_t pw = std::llround(double(iw) * fw / w), ph = std::llround(double(ih) * fh / h);
    if (pw <= 0 || ph <= 0 || uint64_t(pw) * uint64_t(ph) > kMaxJpegPixels) return {};
    JpegPlace p{int(pw), int(ph), int(std::llround(double(l) * iw / w)), int(std::llround(double(t) * ih / h))};
    if (int64_t(p.x) + iw > pw || int64_t(p.y) + ih > ph) return {};   // rounding past the frame's side (never seen): as today
    return p;
}

void fill_margins(std::vector<uint8_t>& bgra, const JpegPlace& pl, int jw, int jh) {
    const size_t row = size_t(pl.w) * 4;
    for (int y = pl.y; y < pl.y + jh; ++y) {
        uint8_t* r = bgra.data() + size_t(y) * row;
        for (int x = 0; x < pl.x; ++x) std::memcpy(r + size_t(x) * 4, r + size_t(pl.x) * 4, 4);
        for (int x = pl.x + jw; x < pl.w; ++x) std::memcpy(r + size_t(x) * 4, r + size_t(pl.x + jw - 1) * 4, 4);
    }
    for (int y = 0; y < pl.y; ++y) std::memcpy(bgra.data() + size_t(y) * row, bgra.data() + size_t(pl.y) * row, row);
    for (int y = pl.y + jh; y < pl.h; ++y) std::memcpy(bgra.data() + size_t(y) * row, bgra.data() + size_t(pl.y + jh - 1) * row, row);
}

namespace {

// A smaller embedded JPEG stands in for the RAW only when its shape is the RAW's within this (about 1 px at 404). The
// CC0 samples need 0.19 % < tolerance < 0.53 %: Sony's 1616x1080 is -0.19 % from its RAW; Nikon's 640x424 (+0.53 %,
// +0.56 %) and Leica's 1440x960 (-0.76 %) are cut differently and must not be used.
constexpr double kShapeTolerance = 0.003;

// Which embedded JPEG to decode: its index in thumbs_list, -1 when there is none. min_long_side 0: the largest.
// Otherwise the smallest whose long side is at least min_long_side and whose shape is the RAW's, else the largest.
// (Both the list sizes and the RAW sizes are before the flip.)
int pick_jpeg(const LibRaw& lr, int min_long_side) {
    const auto& list = lr.imgdata.thumbs_list;
    const double raw_aspect = double(lr.imgdata.sizes.width) / lr.imgdata.sizes.height;
    auto area = [&](int i) { return unsigned(list.thumblist[i].twidth) * list.thumblist[i].theight; };
    auto fits = [&](int i) {
        const auto& t = list.thumblist[i];
        return min_long_side > 0 && std::max(t.twidth, t.theight) >= min_long_side &&
               std::abs(double(t.twidth) / t.theight / raw_aspect - 1.0) <= kShapeTolerance;
    };
    int largest = -1, best = -1;
    for (int i = 0; i < list.thumbcount; ++i) {
        // a RAW with no preview still lists one empty JPEG (0 x 0, length 0)
        if (list.thumblist[i].tformat != LIBRAW_INTERNAL_THUMBNAIL_JPEG || list.thumblist[i].tlength == 0) continue;
        if (largest < 0 || area(i) > area(largest)) largest = i;
        if (fits(i) && (best < 0 || area(i) < area(best))) best = i;
    }
    return best >= 0 ? best : largest;
}

// The embedded JPEG `index` (pick_jpeg) decoded by decode_jpeg, its long side at most twice the RAW's; flip = the RAW's.
// RawError when it is missing or cannot be decoded.
// place (plan 22d, F1): put on the frame it covers (raw_inset_crops[0] less the margins, before the flip; jpeg_place decides)
Preview decode_embedded(LibRaw& lr, const std::filesystem::path& file, int index, int long_side, bool place = false) {
    if (index < 0) fail(file, "no JPEG thumbnail");
    check(file, "unpack_thumb", lr.unpack_thumb_ex(index));
    const auto& th = lr.imgdata.thumbnail;
    if (th.tformat != LIBRAW_THUMBNAIL_JPEG || !th.thumb || th.tlength == 0) fail(file, "no JPEG thumbnail");
    const auto& sz = lr.imgdata.sizes;
    const auto& c = sz.raw_inset_crops[0];
    const bool known = c.cleft != 0xffff && c.ctop != 0xffff;
    const Cover cover{int(sz.width), int(sz.height), c.cleft - sz.left_margin, c.ctop - sz.top_margin, c.cwidth, c.cheight};
    Preview p = decode_jpeg(file, th.thumb, th.tlength, long_side, 2 * std::max(int(sz.width), int(sz.height)),
                            place && known ? &cover : nullptr);
    p.flip = sz.flip;
    return p;
}

}  // namespace

std::array<double, 2> as_shot_xy(const float cam_xyz[4][3], const float mul[4], const float rgb_cam[3][4], const float daylight[4],
                                 bool dng) {
    const auto& srgb = LibRaw_constants::xyz_rgb;   // linear sRGB -> XYZ: LibRaw's intermediate space (rgb_cam's), white D65
    const auto xy_of = [](const double xyz[3]) -> std::optional<std::array<double, 2>> {
        const double s = xyz[0] + xyz[1] + xyz[2];
        const double x = xyz[0] / s, y = xyz[1] / s;
        if (!(s > 0 && x > 0 && y > 0 && x + y < 1)) return std::nullopt;   // NaN fails here too
        return std::array<double, 2>{x, y};
    };
    double d65[3];
    for (int i = 0; i < 3; ++i) d65[i] = srgb[i][0] + srgb[i][1] + srgb[i][2];
    if (!(mul[0] > 0 && mul[1] > 0 && mul[2] > 0)) return *xy_of(d65);
    const double g = mul[1];
    const double v[3] = {g / mul[0], 1.0, g / mul[2]};   // the camera's response to the as-shot light
    const auto invert = [](const double m[3][3], double inv[3][3]) {   // false when singular
        const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                           m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        if (det == 0) return false;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                const int r0 = (j + 1) % 3, r1 = (j + 2) % 3, c0 = (i + 1) % 3, c1 = (i + 2) % 3;
                inv[i][j] = (m[r0][c0] * m[r1][c1] - m[r0][c1] * m[r1][c0]) / det;
            }
        return true;
    };
    double m[3][3], inv[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m[i][j] = cam_xyz[i][j];
    const bool has_xyz = invert(m, inv);
    const auto from_cam_xyz = [&]() -> std::optional<std::array<double, 2>> {   // inv(cam_xyz) * (1 / mul)
        if (!has_xyz) return std::nullopt;
        double xyz[3];
        for (int i = 0; i < 3; ++i) xyz[i] = inv[i][0] * v[0] + inv[i][1] * v[1] + inv[i][2] * v[2];
        return xy_of(xyz);
    };
    // The decode renders with rgb_cam, and the daylight multipliers' neutral as D65: the as-shot light is
    // sRGB->XYZ * rgb_cam * (daylight / mul)
    const auto from_rgb_cam = [&]() -> std::optional<std::array<double, 2>> {
        if (!(daylight[0] > 0 && daylight[1] > 0 && daylight[2] > 0)) return std::nullopt;
        double rgb[3], xyz[3];
        for (int i = 0; i < 3; ++i) rgb[i] = rgb_cam[i][0] * daylight[0] * v[0] + rgb_cam[i][1] * daylight[1] * v[1] +
                                             rgb_cam[i][2] * daylight[2] * v[2];
        for (int i = 0; i < 3; ++i) xyz[i] = srgb[i][0] * rgb[0] + srgb[i][1] * rgb[1] + srgb[i][2] * rgb[2];
        return xy_of(xyz);
    };
    // A DNG's own ColorMatrix goes into rgb_cam alone (LibRaw's table may still fill cam_xyz: the Leica M10-R); any other
    // file's rgb_cam is made from cam_xyz (cam_xyz_coeff), the same light, so cam_xyz first as before Task 9c.
    if (const auto xy = dng ? from_rgb_cam() : from_cam_xyz()) return *xy;
    if (const auto xy = dng ? from_cam_xyz() : from_rgb_cam()) return *xy;
    return *xy_of(d65);
}

std::string libraw_version() { return LibRaw::version(); }

namespace {
RawInfo info_of(LibRaw& lr) {
    RawInfo info;
    info.make = lr.imgdata.idata.make;
    info.model = lr.imgdata.idata.model;
    info.width = lr.imgdata.sizes.width;
    info.height = lr.imgdata.sizes.height;
    info.flip = lr.imgdata.sizes.flip;
    if (info.flip & 4) std::swap(info.width, info.height);
    const auto& sz = lr.imgdata.sizes;
    double a = sz.raw_aspect >= 99 ? sz.raw_aspect / 1000.0 : 0;   // below 99 is an enum (1 = "other aspect"), not a ratio (final review F4)
    if (a <= 0 && sz.raw_inset_crops[0].cwidth > 0 && sz.raw_inset_crops[0].cheight > 0)
        a = double(sz.raw_inset_crops[0].cwidth) / sz.raw_inset_crops[0].cheight;
    info.as_shot_aspect = a > 0 ? std::max(a, 1 / a) : 0;
    info.xtrans = lr.imgdata.idata.filters == 9;
    return info;
}
}  // namespace

// A RAW without a usable embedded JPEG (P17-R9): LibRaw's half-size decode, sRGB 8 bit with the camera's white balance, reduced to
// long side `long_side` (HighQualityCubic, never enlarged). dcraw_process has turned it upright: flip 0.
Preview decode_half(const std::filesystem::path& file, int long_side) {
    auto lr = open_raw(file, nullptr);
    auto& p = lr->imgdata.params;
    p.half_size = 1;
    p.output_color = 1;
    p.output_bps = 8;
    p.gamm[0] = 1.0 / 2.4;
    p.gamm[1] = 12.92;
    p.use_camera_wb = 1;
    check(file, "unpack", lr->unpack());
    if (decode_half_hook_for_test) decode_half_hook_for_test("unpacked");
    check(file, "process", lr->dcraw_process());
    if (decode_half_hook_for_test) decode_half_hook_for_test("processed");
    // Plan 17d (P17d-R8): the peak is dcraw_process (the raw data, 2 bytes a RAW pixel, beside image, 8 bytes a half-size pixel); after it
    // each copy is freed as soon as the next one is made, so nothing later comes near it (51 MP: 337.5 -> about 202 MiB). The raw data
    // first (not read after dcraw_process, as in decode_as_shot), then LibRaw's image once its codes are copied out.
    free_raw(*lr);
    int iw = 0, ih = 0, colors = 0, bps = 0;
    lr->get_mem_image_format(&iw, &ih, &colors, &bps);
    if (iw <= 0 || ih <= 0 || colors != 3 || bps != 8) fail(file, "unexpected processed image format");
    const UINT w = UINT(iw), h = UINT(ih);
    // copy_mem_image (what dcraw_make_mem_image calls, without its own copy) writes the same 8-bit codes, here B, G, R
    std::vector<uint8_t> bgr(size_t(w) * h * 3);
    check(file, "copy_mem_image", lr->copy_mem_image(bgr.data(), int(w * 3), 1));
    if (decode_half_hook_for_test) decode_half_hook_for_test("copied");
    lr.reset();
    if (decode_half_hook_for_test) decode_half_hook_for_test("freed");
    const auto widen = [&](uint8_t* dst, size_t stride) {   // BGR -> BGRA, A = 255
        for (size_t y = 0; y < h; ++y) {
            const uint8_t* s = bgr.data() + y * w * 3;
            uint8_t* d = dst + y * stride;
            for (size_t x = 0; x < w; ++x, s += 3, d += 4) d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = 255;
        }
    };
    Preview out;
    out.jpeg_width = int(w);
    out.jpeg_height = int(h);
    out.width = int(w);
    out.height = int(h);
    if (long_side <= 0 || std::max(w, h) <= UINT(long_side)) {
        out.bgra.resize(size_t(w) * h * 4);
        widen(out.bgra.data(), size_t(w) * 4);
        if (decode_half_hook_for_test) decode_half_hook_for_test("done");
        return out;
    }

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
        hr_check(file, factory->CreateBitmap(w, h, GUID_WICPixelFormat32bppBGRA, WICBitmapCacheOnLoad, &b), "CreateBitmap");
        bitmap.reset(b);
        const WICRect all{0, 0, INT(w), INT(h)};
        IWICBitmapLock* l = nullptr;
        hr_check(file, bitmap->Lock(&all, WICBitmapLockWrite, &l), "Lock");
        Com<IWICBitmapLock> lock(l);
        UINT stride = 0, size = 0;
        BYTE* px = nullptr;
        hr_check(file, lock->GetStride(&stride), "GetStride");
        hr_check(file, lock->GetDataPointer(&size, &px), "GetDataPointer");
        widen(px, stride);
    }
    std::vector<uint8_t>().swap(bgr);
    const double r = double(long_side) / double(std::max(w, h));
    const UINT tw = std::max(1u, UINT(std::lround(w * r))), th = std::max(1u, UINT(std::lround(h * r)));
    Com<IWICBitmapScaler> scaler;
    {
        IWICBitmapScaler* s = nullptr;
        hr_check(file, factory->CreateBitmapScaler(&s), "CreateBitmapScaler");
        scaler.reset(s);
    }
    hr_check(file, scaler->Initialize(bitmap.get(), tw, th, kHighQualityCubic), "scaler Initialize");
    out.width = int(tw);
    out.height = int(th);
    out.bgra.assign(size_t(tw) * th * 4, 0);
    hr_check(file, scaler->CopyPixels(nullptr, tw * 4, UINT(out.bgra.size()), out.bgra.data()), "CopyPixels");
    if (decode_half_hook_for_test) decode_half_hook_for_test("done");
    return out;
}

bool thumb_needs_raw(int jpeg_long, int n) { return jpeg_long < 0 || jpeg_long < std::min(n, 512) / 2.0; }

bool is_image_file(const std::filesystem::path& file) {
    std::string e = utf8_of(file.extension().native());
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == ".jpg" || e == ".jpeg" || e == ".tif" || e == ".tiff" || e == ".png" || e == ".heic" || e == ".heif";
}

Preview decode_image_reduced(const std::filesystem::path& file, int long_side) {
    Preview p = decode_jpeg(file, nullptr, 0, long_side, 0);
    for (size_t i = 3; i < p.bgra.size(); i += 4) p.bgra[i] = 255;   // a PNG's alpha is not used (P17-R3)
    return p;
}

RawInfo read_info(const std::filesystem::path& file) {
    if (is_image_file(file)) return read_image_header(file).info;
    auto lr = open_raw(file, nullptr);
    return info_of(*lr);
}

RawHeader read_header(const std::filesystem::path& file) {
    if (is_image_file(file)) return read_image_header(file);
    ExifTags exif;
    Capture cap{&exif, nullptr};
    auto lr = open_raw(file, &cap);
    sort_by_allow_list(exif);
    return {info_of(*lr), std::move(exif)};
}

std::array<double, 2> read_as_shot_xy(const std::filesystem::path& file) {
    if (is_image_file(file)) return read_image_white(file);
    auto lr = open_raw(file, nullptr);
    const auto& c = lr->imgdata.color;
    // decode_as_shot's inputs before its unpack: pre_mul is the daylight multipliers there; mul is cam_mul when the camera gave it
    const float* mul = c.cam_mul[0] > 0.00001f ? c.cam_mul : c.pre_mul;
    return as_shot_xy(c.cam_xyz, mul, c.rgb_cam, c.pre_mul, lr->imgdata.idata.dng_version != 0);
}

namespace {
// Plan 20 (P20-R3): the opened file's own lens profile: Sony's entries when the Make starts with "SONY" and they give one, else a
// DNG's opcode lists (the raw IFD's, as LibRaw chose them; a Sony-made DNG too), turned upright by LibRaw's flip. Plan 20b (P20b-R4..R7):
// else, by the Make (LibRaw's idata.make), Olympus / OM Digital, Panasonic or Fujifilm entries. Null when none gives one. Never throws.
// ignored: the DNG opcodes present and not applied (null: not wanted).
std::shared_ptr<const LensProfile> lens_of(const LibRaw& lr, const LensTags& tags, bool& tangential, std::vector<std::string>* ignored) {
    tangential = false;
    std::string make = lr.imgdata.idata.make;
    for (char& ch : make) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    const auto starts = [&](const char* m) { return make.rfind(m, 0) == 0; };
    const auto& sz = lr.imgdata.sizes;
    if (starts("SONY"))
        if (auto p = sony_profile(tags)) return p;
    if (lr.imgdata.idata.dng_version != 0) {
        const auto list = [&](int i) {
            const auto& op = lr.imgdata.color.dng_levels.rawopcodes[i];
            return op.data ? std::span<const uint8_t>(static_cast<const uint8_t*>(op.data), op.len) : std::span<const uint8_t>{};
        };
        std::vector<std::string> ign;
        auto p = dng_profile(list(0), list(1), list(2), sz.flip, tangential, ign);
        if (ignored) *ignored = std::move(ign);
        return p;
    }
    std::optional<LensProfile> p;
    if (starts("OLYMPUS") || starts("OM DIGITAL")) {
        const auto& c = sz.raw_inset_crops[0];   // LibRaw's raw coordinates: less the margins for the frame's
        const CropRect crop = c.cleft == 0xffff || c.ctop == 0xffff ? CropRect{}
                                                                     : CropRect{c.cleft - sz.left_margin, c.ctop - sz.top_margin, c.cwidth, c.cheight};
        p = olympus_profile(tags, crop, sz.width, sz.height, sz.flip);
    } else if (starts("PANASONIC")) {
        p = panasonic_profile(tags, sz.flip);
    } else if (starts("FUJIFILM")) {
        p = fuji_profile(tags, lr.imgdata.makernotes.fuji.CropMode, sz.flip);
    }
    if (!p) return nullptr;
    return std::make_shared<const LensProfile>(std::move(*p));
}
}  // namespace

LensFileInfo read_lens(const std::filesystem::path& file) {
    LensFileInfo r;
    if (is_image_file(file)) return r;
    Capture cap{nullptr, &r.tags};
    auto lr = open_raw(file, &cap);
    r.profile = lens_of(*lr, r.tags, r.tangential, &r.ignored);
    return r;
}

std::vector<float> aces_floats(const LinearImage& img) {
    if (!img.rgb.empty()) return img.rgb;
    std::vector<float> out(img.codes.size() + img.codes8.size());
    if (img.picture) {
        if (!img.codes8.empty()) to_aces_into<uint8_t>(img.codes8, *img.picture, 0, out.size() / 3, out.data());
        else to_aces_into<uint16_t>(img.codes, *img.picture, 0, out.size() / 3, out.data());
    } else {
        for (size_t i = 0; i < img.codes.size(); ++i) out[i] = code_value(img.codes[i]);
        for (size_t i = 0; i < img.codes8.size(); ++i) out[i] = float(img.codes8[i]);   // no picture: as it is (Samples<uint8_t>)
    }
    return out;
}

LinearImage decode_as_shot(const std::filesystem::path& file) {
    if (is_image_file(file)) return decode_image(file);
    ExifTags exif, held;
    LensTags lens_tags;
    Capture cap{&exif, &lens_tags, &held};
    auto lr = open_raw(file, &cap);
    bool tangential = false;
    std::shared_ptr<const LensProfile> lens = lens_of(*lr, lens_tags, tangential, nullptr);   // plan 20: read only, the pixels are not touched
    auto& p = lr->imgdata.params;
    p.output_color = 6;  // ACES2065-1
    p.output_bps = 16;
    p.no_auto_bright = 1;
    p.gamm[0] = p.gamm[1] = 1.0;
    p.use_camera_wb = 1;   // after open_raw: set before it, Olympus/Pentax makernote cmatrix would replace rgb_cam (identify.cpp:1193)
    check(file, "unpack", lr->unpack());
    float daylight[4];   // processing replaces pre_mul by the as-shot multipliers
    std::memcpy(daylight, lr->imgdata.color.pre_mul, sizeof daylight);
    check(file, "process", lr->dcraw_process());
    free_raw(*lr);   // plan 17b: 2 bytes a pixel, not needed beside image (8) and codes (6) below

    int width = 0, height = 0, colors = 0, bps = 0;
    lr->get_mem_image_format(&width, &height, &colors, &bps);
    if (width <= 0 || height <= 0 || colors != 3 || bps != 16) fail(file, "unexpected processed image format");
    LinearImage out;
    out.width = width;
    out.height = height;
    const auto& c = lr->imgdata.color;
    // No camera multipliers (LibRaw's own test in scale_colors): LibRaw auto-white-balanced, and pre_mul now holds
    // the multipliers it applied
    const float* mul = c.cam_mul[0] > 0.00001f ? c.cam_mul : c.pre_mul;
    out.as_shot_xy = as_shot_xy(c.cam_xyz, mul, c.rgb_cam, daylight, lr->imgdata.idata.dng_version != 0);
    sort_by_allow_list(exif);
    out.exif = std::move(exif);
    out.flip = lr->imgdata.sizes.flip;
    out.held = std::move(held);
    out.lens = std::move(lens);
    // Plan 17c (P17c-R6): copy_mem_image (what dcraw_make_mem_image calls, without its own 6 bytes a pixel) writes LibRaw's
    // 16-bit codes (its output curve and flip) straight into codes; they stay codes, the peak is image (8) + codes (6)
    out.codes.resize(size_t(width) * size_t(height) * 3);
    check(file, "copy_mem_image", lr->copy_mem_image(out.codes.data(), width * 3 * 2, 0));
    if (decode_widen_hook_for_test) decode_widen_hook_for_test(lr->imgdata.rawdata.raw_alloc != nullptr);
    return out;
}

namespace {
// read_preview, and (lens set, plan 22d) read_preview_placed
Preview preview_of(const std::filesystem::path& file, LensFileInfo* lens) {
    if (is_image_file(file)) return read_image_preview(file);
    Capture cap{nullptr, lens ? &lens->tags : nullptr};
    auto lr = open_raw(file, lens ? &cap : nullptr);
    if (lens) lens->profile = lens_of(*lr, lens->tags, lens->tangential, nullptr);
    const int index = pick_jpeg(*lr, 0);
    // plan 22d fix: F1 only where it measured better (Sony, Panasonic); Olympus and Fujifilm JPEGs keep the stretch
    const unsigned maker = lr->imgdata.idata.maker_index;
    const bool place = lens && (maker == LIBRAW_CAMERAMAKER_Sony || maker == LIBRAW_CAMERAMAKER_Panasonic);
    try {
        return decode_embedded(*lr, file, index, 0, place);
    } catch (const RawError&) {
        if (index < 0) throw;   // no JPEG at all: no preview (the loader goes on without one)
    }
    // The JPEG is there but LibRaw (libjpeg) or WIC refuses it: the loupe shows LibRaw's half-size decode, as the thumbnail does
    lr.reset();
    return decode_half(file, 0);
}
}  // namespace

Preview read_preview(const std::filesystem::path& file) { return preview_of(file, nullptr); }

Preview read_preview_placed(const std::filesystem::path& file, LensFileInfo& lens) {
    lens = {};
    return preview_of(file, &lens);
}

bool jpeg_uncorrected(const LensFileInfo& f) {
    return f.profile && f.profile->source == LensSource::SonyEmbedded && f.profile->distortion && f.tags.sony_dist_set == 0;
}

int portrait_long_side(int w, int h, int side) {
    return h <= w || w <= 0 ? side : int(std::lround(side * std::min(double(h) / w, 2.5)));
}

Preview read_thumbnail(const std::filesystem::path& file, int long_side, bool portrait_wide) {
    if (is_image_file(file)) return read_image_thumbnail(file, long_side, portrait_wide);
    auto lr = open_raw(file, nullptr);
    if (portrait_wide) {
        const auto& s = lr->imgdata.sizes;   // before the flip
        long_side = s.flip & 4 ? portrait_long_side(s.height, s.width, long_side) : portrait_long_side(s.width, s.height, long_side);
    }
    const int chosen = pick_jpeg(*lr, long_side), largest = pick_jpeg(*lr, 0);
    const auto& list = lr->imgdata.thumbs_list;
    // A listed size of 0 is "unknown" (some parsers leave it): the JPEG's own size decides in decode_embedded, not thumb_needs_raw
    const int listed = chosen < 0 ? -1 : std::max(list.thumblist[chosen].twidth, list.thumblist[chosen].theight);
    if (listed == 0 || !thumb_needs_raw(listed, long_side)) {
        try {
            return upright(decode_embedded(*lr, file, chosen, long_side));
        } catch (const RawError&) {
            if (chosen != largest) {   // the smaller JPEG is broken: the grid shows what the loupe shows
                try {
                    return upright(decode_embedded(*lr, file, largest, long_side));
                } catch (const RawError&) {
                }
            }
        }
    }
    lr.reset();
    return decode_half(file, long_side);
}

Preview read_jpeg(const std::filesystem::path& file) {
    const auto buf = read_file(file);
    return decode_jpeg(file, buf.data(), buf.size());
}

ComApartment::ComApartment() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    owned_ = hr == S_OK || hr == S_FALSE;
}

ComApartment::~ComApartment() {
    if (owned_) CoUninitialize();
}

}  // namespace otaru::raw
