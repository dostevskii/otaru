// test_export_spaces <out_dir> (P10-R23, P10-R24): one scene inside the sRGB gamut (a low-saturation 8x8 chart over 16
// grey steps, 512x341, defined in linear sRGB and converted to ACES2065-1), so that no space's output gamut compression
// reaches it, rendered with RenderSettings{} minus auto exposure, stochastic and spatial effects in each export colour
// space and written as TIFF 16-bit (all four) and JPEG quality 100 (sRGB, Display P3, Adobe RGB) into out_dir. Each file
// is read back with WIC, decode only (lossless: converted to 48bppRGB): its one embedded profile must be
// export_icc(its space); the profile is written as <file>.icc and the pixels, in the file's own encoding, as
// <file>_raw.npy (float32 code / 65535, H x W x 3), e.g. p3_tif.icc and p3_tif_raw.npy. No colour conversion here:
// export_spaces_compare_* convert each file through its own profile with exact ICC maths (tools/oracle/icc_decode.py)
// and judge it against the sRGB TIFF (tools/oracle/compare_rgb.py; controller ruling 2026-11-20: WIC's colour transform
// measured wrong on dark saturated colours). A ProPhoto RGB JPEG is refused (std::invalid_argument, no file). Every
// render must be finite and each space's differ from sRGB's (the encoding really follows the space).
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "export/icc.hpp"
#include "export/image_writer.hpp"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#else
#include "picture_mac.hpp"
#endif

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <numbers>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using otaru::ExportSpace;

namespace {

constexpr int W = 512, H = 341;

std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// The scene in ACES2065-1: linear sRGB patches (grey base 0.05 .. 0.55, +-25 % around it along a hue that turns per
// row and column) over 16 log-spaced grey steps 0.01 .. 0.9, through sRGB -> XYZ -> CAT02 (D65 -> ACES white) -> ACES.
std::vector<float> scene(const otaru::Baked& b) {
    const auto& srgb = b.outputs.at("sRGB").space;
    const otaru::Mat3 to_aces =
        b.aces.xyz_to_rgb *
        otaru::von_kries(b.cat02, otaru::xy_to_XYZ(srgb.whitepoint), otaru::xy_to_XYZ(b.aces.whitepoint)) *
        srgb.rgb_to_xyz;
    std::vector<float> aces(size_t(W) * H * 3);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            otaru::Vec3 lin;
            if (y < 256) {   // 8x8 patches, 64 x 32 px
                const int i = y / 32, j = x / 64;
                const double base = 0.05 + 0.5 * j / 7.0, h = 2 * std::numbers::pi * i / 8 + 0.4 * j;
                for (int c = 0; c < 3; ++c) lin[c] = base * (1 + 0.25 * std::cos(h - c * 2 * std::numbers::pi / 3));
            } else {   // 16 grey steps, 32 px wide
                const double g = 0.01 * std::pow(90.0, (x / 32) / 15.0);
                lin = {g, g, g};
            }
            const otaru::Vec3 a = to_aces * lin;
            for (int c = 0; c < 3; ++c) aces[(size_t(y) * W + x) * 3 + c] = float(a[c]);
        }
    return aces;
}

#ifdef _WIN32
template <class T>
struct Rel {
    T* p = nullptr;
    ~Rel() {
        if (p) p->Release();
    }
    T** operator&() { return &p; }
    T* operator->() { return p; }
};

// The file read back: its one embedded profile's bytes, and its pixels as decoded, in the file's own encoding (WIC's
// lossless format conversion to 48bppRGB: 8-bit codes become code x 257), as code / 65535. On a failure, the step that
// failed and its HRESULT are printed.
bool read_back(const fs::path& file, std::vector<uint8_t>& icc, std::vector<float>& raw) {
    Rel<IWICImagingFactory> f;
    Rel<IWICBitmapDecoder> dec;
    Rel<IWICBitmapFrameDecode> fr;
    Rel<IWICColorContext> src;
    Rel<IWICFormatConverter> conv;
    UINT n = 0, w = 0, h = 0, len = 0;
    const auto ok = [&](HRESULT hr, const char* what) {
        if (FAILED(hr)) std::printf("%s: %s failed (HRESULT 0x%08lX)\n", u8(file.filename()).c_str(), what, (unsigned long)hr);
        return SUCCEEDED(hr);
    };
    if (!ok(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f.p)), "factory") ||
        !ok(f->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec), "open") ||
        !ok(dec->GetFrame(0, &fr), "GetFrame") || !ok(fr->GetSize(&w, &h), "GetSize") || w != UINT(W) || h != UINT(H) ||
        !ok(fr->GetColorContexts(0, nullptr, &n), "GetColorContexts") || n != 1 || !ok(f->CreateColorContext(&src), "context"))
        return false;
    IWICColorContext* list[1] = {src.p};
    if (!ok(fr->GetColorContexts(1, list, &n), "GetColorContexts") || !ok(src->GetProfileBytes(0, nullptr, &len), "profile"))
        return false;
    icc.resize(len);
    if (!ok(src->GetProfileBytes(len, icc.data(), &len), "profile")) return false;
    if (!ok(f->CreateFormatConverter(&conv), "CreateFormatConverter") ||
        !ok(conv->Initialize(fr.p, GUID_WICPixelFormat48bppRGB, WICBitmapDitherTypeNone, nullptr, 0,
                             WICBitmapPaletteTypeCustom), "to 48bppRGB"))
        return false;
    std::vector<uint16_t> px(size_t(W) * H * 3);   // R G B
    if (!ok(conv->CopyPixels(nullptr, UINT(W) * 6, UINT(px.size() * 2), reinterpret_cast<BYTE*>(px.data())), "CopyPixels"))
        return false;
    raw.resize(px.size());
    for (size_t i = 0; i < px.size(); ++i) raw[i] = float(px[i] / 65535.0);
    return true;
}
#else
bool read_back(const fs::path& file, std::vector<uint8_t>& icc, std::vector<float>& raw) {   // the same from ImageIO
    const picture::Codes c = picture::read(file);
    icc = otaru::wic::read_icc(file);
    if (c.w != W || c.h != H || icc.empty()) return false;
    raw.resize(size_t(W) * H * 3);
    for (size_t i = 0; i < raw.size(); ++i)   // 8 bits: B G R
        raw[i] = float(c.bits == 8 ? c.px[i / 3 * 3 + 2 - i % 3] / 255.0 : (c.px[2 * i] | c.px[2 * i + 1] << 8) / 65535.0);
    return true;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: test_export_spaces <out_dir>\n");
        return 1;
    }
    const fs::path dir = argv[1];
    fs::remove_all(dir);
    fs::create_directories(dir);
#ifdef _WIN32
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
#endif
    const fs::path icc_dir = otaru::data_dir() / "icc";
    const auto baked = otaru::load_baked(otaru::data_root());
    const std::vector<float> aces = scene(baked);

    const struct {
        ExportSpace space;
        const char* stem;
    } spaces[] = {{ExportSpace::sRGB, "srgb"},
                  {ExportSpace::DisplayP3, "p3"},
                  {ExportSpace::AdobeRGB, "adobergb"},
                  {ExportSpace::ProPhotoRGB, "prophoto"}};
    std::map<ExportSpace, std::vector<float>> out;
    {
        otaru::gpu::Context ctx(true);
        {   // the pipeline and its buffers go before the validation check
            otaru::Pipeline pipe(ctx, baked);
            for (const auto& sp : spaces) {
                otaru::RenderSettings s;
                s.auto_exposure = false;
                s.stochastic_effects = false;
                s.spatial_effects = false;
                s.output_space = std::string(otaru::colour_name(sp.space));
                pipe.configure(s);
                out[sp.space] = pipe.render(aces, W, H).rgb_out;
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    }

    const otaru::raw::ExifTags exif;
    for (const auto& sp : spaces) {
        const std::vector<float>& rgb = out[sp.space];
        size_t nonfinite = 0;
        for (float v : rgb) nonfinite += !std::isfinite(v);
        std::printf("%s: render non-finite %zu%s\n", sp.stem, nonfinite,
                    sp.space == ExportSpace::sRGB ? "" : rgb != out[ExportSpace::sRGB] ? ", differs from sRGB" : ", SAME as sRGB");
        CHECK_EQ(nonfinite, size_t(0));
        if (sp.space != ExportSpace::sRGB) CHECK(rgb != out[ExportSpace::sRGB]);
        const std::vector<uint8_t> want = otaru::export_icc(sp.space, icc_dir);
        for (const bool tiff : {true, false}) {
            const fs::path file = dir / (std::string(sp.stem) + (tiff ? ".tif" : ".jpg"));
            if (!tiff && sp.space == ExportSpace::ProPhotoRGB) {   // 16-bit only: refused, nothing written
                bool refused = false;
                try {
                    otaru::write_jpeg8(file, rgb, W, H, 100, exif, sp.space, icc_dir);
                } catch (const std::invalid_argument&) {
                    refused = true;
                }
                std::printf("%s: JPEG refused %d, file %d\n", sp.stem, int(refused), int(fs::exists(file)));
                CHECK(refused && !fs::exists(file) && !fs::exists(fs::path(file) += ".otaru-tmp"));
                continue;
            }
            if (tiff) otaru::write_tiff16(file, rgb, W, H, exif, sp.space, icc_dir);
            else otaru::write_jpeg8(file, rgb, W, H, 100, exif, sp.space, icc_dir);
            std::vector<uint8_t> icc;
            std::vector<float> raw;
            const bool read = read_back(file, icc, raw);
            std::printf("%s: read back %d, profile %zu bytes, equal export_icc %d\n", u8(file.filename()).c_str(),
                        int(read), icc.size(), int(icc == want));
            CHECK(read);
            CHECK(icc == want);
            if (!read) continue;
            const std::string name = std::string(sp.stem) + (tiff ? "_tif" : "_jpg");   // p3_tif.icc, p3_tif_raw.npy
            otaru::write_npy(dir / (name + "_raw.npy"), {size_t(H), size_t(W), 3}, raw);
            std::ofstream(dir / (name + ".icc"), std::ios::binary)
                .write(reinterpret_cast<const char*>(icc.data()), std::streamsize(icc.size()));
        }
    }
#ifdef _WIN32
    CoUninitialize();
#endif
    return check_result();
}
