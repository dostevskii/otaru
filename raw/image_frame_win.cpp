#include "raw/image_frame.hpp"

#include "raw/image_decode.hpp"

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <bit>
#include <cstdio>

namespace otaru::raw {
namespace {

struct Release {
    void operator()(IUnknown* p) const { p->Release(); }
};
template <class T>
using Com = std::unique_ptr<T, Release>;

void hc(const std::filesystem::path& file, HRESULT hr, const char* what) {
    if (FAILED(hr)) throw RawError(hr_message(file, what, hr));
}

struct FileSource : detail::ByteSource {
    HANDLE file = INVALID_HANDLE_VALUE;
    uint64_t n = 0;
    std::filesystem::path path;
    explicit FileSource(const std::filesystem::path& p) : path(p) {
        file = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) fail(p, "cannot open file (error " + std::to_string(GetLastError()) + ")");
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size)) fail(p, "read error");
        if (size.QuadPart == 0) fail(p, "empty file");
        n = uint64_t(size.QuadPart);
    }
    ~FileSource() override {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    FileSource(const FileSource&) = delete;
    FileSource& operator=(const FileSource&) = delete;
    uint64_t size() const override { return n; }
    void read(uint64_t offset, size_t length, uint8_t* out) const override {
        detail::g_file_bytes_read += length;
        for (size_t done = 0; done < length;) {
            const DWORD want = DWORD(std::min<size_t>(length - done, 1u << 30));
            OVERLAPPED ov{};
            const uint64_t at = offset + done;
            ov.Offset = DWORD(at & 0xFFFFFFFFu), ov.OffsetHigh = DWORD(at >> 32);
            DWORD got = 0;
            if (!ReadFile(file, out + done, want, &got, &ov) || got == 0) fail(path, "read error (the file changed or cannot be read)");
            done += got;
        }
    }
};

}  // namespace

std::unique_ptr<detail::ByteSource> open_source(const std::filesystem::path& file) { return std::make_unique<FileSource>(file); }

struct SystemFrame {
    ComApartment com;
    Com<IWICImagingFactory> factory;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    UINT width = 0, height = 0;
    GUID format{};  // the frame's own pixel format
};

void open_frame(const std::filesystem::path& file, Frame& out) {
    out.system = std::make_shared<SystemFrame>();
    SystemFrame& f = *out.system;
    {
        IWICImagingFactory* p = nullptr;
        hc(file, CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&p)), "WIC factory");
        f.factory.reset(p);
    }
    {
        IWICBitmapDecoder* p = nullptr;
        hc(file, f.factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &p),
           "CreateDecoderFromFilename");
        f.decoder.reset(p);
    }
    GUID container{};
    hc(file, f.decoder->GetContainerFormat(&container), "GetContainerFormat");
    const std::string e = lower_ext(file);
    const bool jpeg = e == ".jpg" || e == ".jpeg", tiff = e == ".tif" || e == ".tiff", png = e == ".png";
    const GUID& want = jpeg ? GUID_ContainerFormatJpeg : tiff ? GUID_ContainerFormatTiff : png ? GUID_ContainerFormatPng : GUID_ContainerFormatHeif;
    if (!IsEqualGUID(container, want))   // the extension decides (P17-R2); the decoder WIC picked is for something else
        fail(file, std::string("not a ") + (jpeg ? "JPEG" : tiff ? "TIFF" : png ? "PNG" : "HEIC") + " image (the content is another format)");
    {
        IWICBitmapFrameDecode* p = nullptr;
        hc(file, f.decoder->GetFrame(0, &p), "GetFrame");
        f.frame.reset(p);
    }
    hc(file, f.frame->GetSize(&f.width, &f.height), "GetSize");
    if (uint64_t(f.width) * f.height > kMaxJpegPixels) fail(file, "image too large: " + std::to_string(f.width) + "x" + std::to_string(f.height));
    WICPixelFormatGUID fmt{};
    hc(file, f.frame->GetPixelFormat(&fmt), "GetPixelFormat");
    f.format = fmt;
    for (const GUID* cmyk : {&GUID_WICPixelFormat32bppCMYK, &GUID_WICPixelFormat64bppCMYK, &GUID_WICPixelFormat40bppCMYKAlpha, &GUID_WICPixelFormat80bppCMYKAlpha})
        if (IsEqualGUID(fmt, *cmyk)) fail(file, "CMYK images are not supported");
    Com<IWICComponentInfo> info;
    {
        IWICComponentInfo* p = nullptr;
        hc(file, f.factory->CreateComponentInfo(fmt, &p), "CreateComponentInfo");
        info.reset(p);
    }
    Com<IWICPixelFormatInfo2> pf;
    {
        IWICPixelFormatInfo2* p = nullptr;
        hc(file, info->QueryInterface(IID_PPV_ARGS(&p)), "pixel format info");
        pf.reset(p);
    }
    WICPixelFormatNumericRepresentation rep{};
    hc(file, pf->GetNumericRepresentation(&rep), "GetNumericRepresentation");
    if (rep == WICPixelFormatNumericRepresentationFloat || rep == WICPixelFormatNumericRepresentationFixed)
        fail(file, "floating-point images are not supported");
    // bits per channel: the width of the first channel's mask (a 32bppBGR has 8 bits per channel, not 32 / 3)
    BYTE mask[16] = {};
    UINT got = 0;
    int bits = 0;
    if (SUCCEEDED(pf->GetChannelMask(0, sizeof mask, mask, &got)))
        for (UINT i = 0; i < std::min<UINT>(got, sizeof mask); ++i) bits += std::popcount(unsigned(mask[i]));
    if (bits == 0) {
        UINT bpp = 0, channels = 0;
        pf->GetBitsPerPixel(&bpp), pf->GetChannelCount(&channels);
        bits = channels ? int(bpp / channels) : 8;
    }
    out.bits = bits > 8 ? 16 : 8;
    out.width = f.width, out.height = f.height;
}

std::vector<uint8_t> frame_icc(const Frame& opened) {
    const SystemFrame& f = *opened.system;
    UINT n = 0;
    if (FAILED(f.frame->GetColorContexts(0, nullptr, &n)) || n == 0) return {};
    n = std::min<UINT>(n, 16);   // the first of them
    std::vector<Com<IWICColorContext>> own;
    std::vector<IWICColorContext*> list;
    for (UINT i = 0; i < n; ++i) {
        IWICColorContext* c = nullptr;
        if (FAILED(f.factory->CreateColorContext(&c))) return {};
        own.emplace_back(c);
        list.push_back(c);
    }
    UINT actual = 0;
    if (FAILED(f.frame->GetColorContexts(n, list.data(), &actual))) return {};
    for (UINT i = 0; i < std::min(n, actual); ++i) {
        WICColorContextType type{};
        UINT size = 0;
        if (FAILED(list[i]->GetType(&type)) || type != WICColorContextProfile || FAILED(list[i]->GetProfileBytes(0, nullptr, &size)) || size == 0)
            continue;
        std::vector<uint8_t> icc(size);
        if (SUCCEEDED(list[i]->GetProfileBytes(size, icc.data(), &size))) return icc;
    }
    return {};
}

void frame_codes(const std::filesystem::path& file, const Frame& opened, std::vector<uint8_t>& rgb8, std::vector<uint16_t>& rgb) {
    const SystemFrame& f = *opened.system;
    const size_t count = size_t(f.width) * f.height * 3;
    if (IsEqualGUID(f.format, GUID_WICPixelFormat16bppGray)) {
        // WIC's gray -> RGB converter is off by a code at small values (measured: 148 -> 147): the gray codes are copied as they are
        rgb.resize(count);
        std::vector<uint16_t> gray(size_t(f.width) * f.height);
        hc(file, f.frame->CopyPixels(nullptr, f.width * 2, UINT(gray.size() * 2), reinterpret_cast<BYTE*>(gray.data())), "CopyPixels");
        for (size_t i = 0; i < gray.size(); ++i) rgb[3 * i] = rgb[3 * i + 1] = rgb[3 * i + 2] = gray[i];
    } else {
        Com<IWICFormatConverter> conv;
        {
            IWICFormatConverter* p = nullptr;
            hc(file, f.factory->CreateFormatConverter(&p), "CreateFormatConverter");
            conv.reset(p);
        }
        // integer to integer: the codes keep their values (palette becomes the palette colour), alpha is dropped
        hc(file, conv->Initialize(f.frame.get(), opened.bits == 16 ? GUID_WICPixelFormat48bppRGB : GUID_WICPixelFormat24bppRGB,
                                  WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom), "converter Initialize");
        if (opened.bits == 16) {
            rgb.resize(count);
            hc(file, conv->CopyPixels(nullptr, f.width * 6, UINT(count * 2), reinterpret_cast<BYTE*>(rgb.data())), "CopyPixels");
        } else {
            rgb8.resize(count);
            hc(file, conv->CopyPixels(nullptr, f.width * 3, UINT(count), rgb8.data()), "CopyPixels");
        }
    }
}

std::string hr_message(const std::filesystem::path& file, const char* what, long hr) {
    const auto u = static_cast<unsigned long>(hr);
    const std::string e = lower_ext(file);
    if ((u == 0x88982F50ul || u == 0xC00D5212ul) && (e == ".heic" || e == ".heif"))
        return utf8_of(file.native()) + ": HEIC needs the HEIF Image Extensions and HEVC Video Extensions from the Microsoft Store";
    char buf[48];
    std::snprintf(buf, sizeof buf, " (HRESULT 0x%08lX)", u);
    return utf8_of(file.native()) + ": " + what + buf;
}

}  // namespace otaru::raw
