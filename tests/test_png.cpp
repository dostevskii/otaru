// write_png8: clip(0,1)*255 truncated, read back through WIC; an existing path is refused and left alone.
#include "check.hpp"
#include "export/png.hpp"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#else
#include "picture_mac.hpp"
using UINT = unsigned;
#endif

#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

namespace fs = std::filesystem;

// Reads a PNG back as 24bpp RGB (R,G,B per pixel). The test owns its COM apartment.
static std::vector<uint8_t> read_rgb(const fs::path& p, UINT& w, UINT& h) {
    std::vector<uint8_t> rgb;
#ifdef _WIN32
    IWICImagingFactory* f = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* fr = nullptr;
    IWICFormatConverter* conv = nullptr;
    CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))));
    CHECK(SUCCEEDED(f->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)));
    CHECK(SUCCEEDED(dec->GetFrame(0, &fr)));
    CHECK(SUCCEEDED(fr->GetSize(&w, &h)));
    CHECK(SUCCEEDED(f->CreateFormatConverter(&conv)));
    CHECK(SUCCEEDED(conv->Initialize(fr, GUID_WICPixelFormat24bppRGB, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)));
    rgb.resize(size_t(w) * h * 3);
    CHECK(SUCCEEDED(conv->CopyPixels(nullptr, w * 3, UINT(rgb.size()), rgb.data())));
    for (IUnknown* o : {(IUnknown*)conv, (IUnknown*)fr, (IUnknown*)dec, (IUnknown*)f})
        if (o) o->Release();
#else
    const picture::Codes c = picture::read(p);
    CHECK_EQ(c.bits, 8);
    w = UINT(c.w), h = UINT(c.h);
    for (size_t i = 0; i < c.px.size(); i += 3) rgb.insert(rgb.end(), {c.px[i + 2], c.px[i + 1], c.px[i]});
#endif
    return rgb;
}

int main() {
#ifdef _WIN32
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));   // standalone: the writer must work inside and outside this
#endif
    const fs::path dir = fs::temp_directory_path() / u8"otaru png 한글";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path png = dir / u8"t 한글.png";

    // 2x2: pixel (0,0) = {-0.1, 0.5, 1.2}; the rest checks channel order and truncation.
    const std::vector<float> rgb = {-0.1f, 0.5f, 1.2f,   1.0f, 0.0f, 0.0f,   0.0f, 1.0f, 0.0f,   0.999f, 0.004f, 0.5019f};
    otaru::write_png8(png, rgb, 2, 2);
    UINT w = 0, h = 0;
    const auto px = read_rgb(png, w, h);
    CHECK_EQ(w, 2u);
    CHECK_EQ(h, 2u);
    const std::vector<uint8_t> want = {0, 127, 255,   255, 0, 0,   0, 255, 0,   254, 1, 127};
    CHECK(px == want);
    CHECK(!fs::exists(fs::path(png) += ".otaru-tmp"));

    // existing path: refused, content untouched
    const auto size_before = fs::file_size(png);
    bool threw = false;
    try {
        otaru::write_png8(png, rgb, 2, 2);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK_EQ(fs::file_size(png), size_before);

    // a failed write (missing folder) throws and leaves nothing behind
    threw = false;
    try {
        otaru::write_png8(dir / "no_such_folder" / "x.png", rgb, 2, 2);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(!fs::exists(dir / "no_such_folder" / "x.png"));
    CHECK(!fs::exists(dir / "no_such_folder" / "x.png.otaru-tmp"));

    // a pre-existing temp file is refused, not deleted, and the target is not created
    {
        const fs::path target = dir / "pre.png";
        const fs::path tmpf = fs::path(target) += ".otaru-tmp";
        { std::ofstream(tmpf, std::ios::binary) << "keep me"; }
        threw = false;
        try {
            otaru::write_png8(target, rgb, 2, 2);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(!fs::exists(target));
        CHECK_EQ(fs::file_size(tmpf), uintmax_t(7));
    }

    // bad size
    threw = false;
    try {
        otaru::write_png8(dir / "bad.png", std::vector<float>(5), 2, 2);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(!fs::exists(dir / "bad.png"));

#ifdef _WIN32
    CoUninitialize();
#endif
    fs::remove_all(dir);
    return check_result();
}
