// raw_samples: read_thumbnail on the CC0 RAWs of many brands (raw.pixls.us, read-only), read_jpeg on a written JPEG, and
// as_shot_xy (alone and in two decodes).
// argv: <samples dir with manifest.json> <output dir under the build tree>
#include "check.hpp"
#include "export/image_writer.hpp"
#include "preview_check.hpp"
#include "raw/raw_decode.hpp"

#include <libraw/libraw.h>
#include <nlohmann/json.hpp>
#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace otaru::raw;

// Mean |difference| over B, G, R of a BGRA preview and a tightly packed BGR image of the same size.
static double mean_abs_diff(const Preview& a, const std::vector<uint8_t>& bgr) {
    double s = 0;
    for (size_t i = 0, n = size_t(a.width) * a.height; i < n; ++i)
        for (int c = 0; c < 3; ++c) s += std::abs(int(a.bgra[i * 4 + c]) - int(bgr[i * 3 + c]));
    return s / (double(a.width) * a.height * 3);
}

// A copy of `from` at `to` with its bytes changed by patch(bytes); false (and no copy) when patch finds nothing.
template <class F>
static bool craft(const fs::path& from, const fs::path& to, F patch) {
    std::ifstream in(from, std::ios::binary);
    std::string b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!patch(b)) return false;
    std::ofstream(to, std::ios::binary).write(b.data(), std::streamsize(b.size()));
    return true;
}

// The baseline frame header (SOF0) of an 8-bit, 3-component JPEG of w x h, as it sits in the file.
static std::string sof0(int w, int h) {
    return std::string("\xFF\xC0\x00\x11\x08", 5) + char(h >> 8) + char(h & 255) + char(w >> 8) + char(w & 255);
}

// Replaces the one SOF0 of a w x h JPEG in b by one of nw x nh; false unless there is exactly one.
static bool resize_sof0(std::string& b, int w, int h, int nw, int nh) {
    const size_t i = b.find(sof0(w, h));
    if (i == std::string::npos || b.find(sof0(w, h), i + 1) != std::string::npos) return false;
    b.replace(i, 9, sof0(nw, nh));
    return true;
}

// True when fn throws RawError whose text says "too large" (the size cap, not some later decode failure).
template <class F>
static bool too_large(F fn) {
    try {
        fn();
    } catch (const RawError& e) {
        std::printf("  RawError: %s\n", e.what());
        return std::string(e.what()).find("too large") != std::string::npos;
    }
    return false;
}

// The embedded JPEG read_thumbnail(404) must use per sample (LibRaw's lists, 2026-11-18): the smallest that covers 404
// with the RAW's shape (aspect within 0.3 %), or for `fallback` (none does) the largest. box_limit: the thumbnail
// against the same JPEG decoded whole and box-averaged (B, G, R mean |diff|) may be at most 1.5 x the value measured
// 2026-11-18 with HighQualityCubic (the DCT reduction is sharper than a box, so it depends on the picture's detail;
// nearest-neighbour measured 2.1-6.5 x higher wherever the cubic step runs; Sony is exactly 1/4, no cubic step).
struct Pick {
    const char* file;
    int w, h;
    bool fallback;
    double box_limit;
};
constexpr Pick kPicks[] = {
    {"Canon_EOS_R5_32.CR3", 1620, 1080, false, 2.6},                                    // 1.673
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", 6240, 4160, false, 3.8},                        // 2.495
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", 1620, 1080, false, 11.3},    // 7.497; not 640x424: +0.56 %
    {"Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF", 1620, 1080, false, 2.0}, // 1.303; not 640x424: +0.53 %
    {"Sony_ILCE-7M4_14bit_32.ARW", 1616, 1080, false, 3.7},                             // 2.436; -0.19 %
    {"Panasonic_DC-S5_32.RW2", 1920, 1280, false, 0.9},                                 // 0.590
    {"Leica_M10-R_16bit_compressed_32.DNG", 7840, 5184, false, 4.8},                    // 3.195; not 1440x960: -0.76 %
    {"Hasselblad_X1D_II_50C_16bit_43.3FR", 2048, 1536, false, 1.8},                     // 1.175
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", 4416, 2944, false, 2.4},            // 1.582
    {"Olympus_E-M1MarkIII_16bit_43.ORF", 3200, 2400, true, 1.1},                        // 0.691; its only JPEG: -0.46 %
    {"Pentax_K-1_Mark_II_14bit_32.PEF", 7360, 4912, false, 3.6},                        // 2.375
    {"Apple_iPhone_12_Pro_8bit_43.DNG", 4032, 3024, false, 5.0},                        // 3.312
};

// x = inv(m) * b by Cramer's rule; false when m is singular.
static bool solve3(const double m[3][3], const double b[3], double x[3]) {
    const auto det = [](const double a[3][3]) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
               a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double d = det(m);
    if (d == 0 || !std::isfinite(d)) return false;
    for (int k = 0; k < 3; ++k) {
        double a[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) a[i][j] = j == k ? b[i] : m[i][j];
        x[k] = det(a) / d;
    }
    return true;
}

// The colour matrix LibRaw 0.22.0 takes from a DNG's own tags (identify_process_dng_fields, identify.cpp:1343-1418),
// read from its per-IFD fields: AB * CC * CM, CM the ColorMatrix of the first of the two illuminants that is D65, else
// the first that is Daylight, D55, D75, D50 or Flash; CameraCalibration and AnalogBalance only when they come from the
// IFD that CM comes from. false when LibRaw takes none (then rgb_cam is not from the tags). Never made: deriving only
// lets it name LibRaw's protected fields (&DngTags::x points into any LibRaw); a DngTags object would pull LibRaw's
// placeholder objects into the link (multiple definitions).
struct DngTags : LibRaw {
    static bool matrix(const LibRaw& lr, double out[3][3]) {
        const auto& tiff_ifd = lr.*(&DngTags::tiff_ifd);
        const auto& internal = lr.*(&DngTags::libraw_internal_data);
        const auto& imgdata = lr.imgdata;
        const int n = int(internal.identify_data.tiff_nifds);
        int iifd = -1;   // LibRaw's find_ifd_by_offset(data_offset) (declared only inside LibRaw's own build)
        for (int i = 0; i < n && i < LIBRAW_IFD_MAXCOUNT && iifd < 0; ++i)
            if (tiff_ifd[i].offset == internal.unpacker_data.data_offset) iifd = i;
        if (!imgdata.idata.dng_version || imgdata.idata.colors != 3 || iifd < 0 || iifd >= n ||
            (imgdata.rawparams.options & LIBRAW_RAWOPTIONS_DONT_CHECK_DNG_ILLUMINANT))
            return false;
        const auto color = [&](int s, unsigned bit) {   // LibRaw's IFDCOLORINDEX
            return (tiff_ifd[iifd].dng_color[s].parsedfields & bit) ? iifd : (tiff_ifd[0].dng_color[s].parsedfields & bit) ? 0 : -1;
        };
        const int sidx = color(0, LIBRAW_DNGFM_ILLUMINANT);
        if (sidx < 0 || sidx != color(1, LIBRAW_DNGFM_ILLUMINANT) || sidx != color(0, LIBRAW_DNGFM_COLORMATRIX) ||
            sidx != color(1, LIBRAW_DNGFM_COLORMATRIX))
            return false;
        const auto& dc = tiff_ifd[sidx].dng_color;
        if (dc[0].illuminant == 0 || dc[1].illuminant == 0) return false;
        int k = -1;
        for (int i = 0; i < 2 && k < 0; ++i)
            if (dc[i].illuminant == LIBRAW_WBI_D65) k = i;
        for (int i = 0; i < 2 && k < 0; ++i)
            for (const int ill : {LIBRAW_WBI_Daylight, LIBRAW_WBI_D55, LIBRAW_WBI_D75, LIBRAW_WBI_D50, LIBRAW_WBI_Flash})
                if (dc[i].illuminant == ill) k = i;
        if (k < 0) return false;
        double cc[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        if (color(k, LIBRAW_DNGFM_CALIBRATION) == sidx)
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) cc[i][j] = dc[k].calibration[i][j];
        const int ab = (tiff_ifd[iifd].dng_levels.parsedfields & LIBRAW_DNGFM_ANALOGBALANCE) ? iifd   // IFDLEVELINDEX
                       : (tiff_ifd[0].dng_levels.parsedfields & LIBRAW_DNGFM_ANALOGBALANCE)  ? 0
                                                                                              : -1;
        if (ab == sidx)
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) cc[i][j] *= tiff_ifd[sidx].dng_levels.analogbalance[i];
        std::printf("  DNG matrix: illuminant %d (of %d, %d), CameraCalibration %s, AnalogBalance %s\n", dc[k].illuminant,
                    dc[0].illuminant, dc[1].illuminant, color(k, LIBRAW_DNGFM_CALIBRATION) == sidx ? "yes" : "no",
                    ab == sidx ? "yes" : "no");
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                out[i][j] = cc[i][0] * dc[k].colormatrix[0][j] + cc[i][1] * dc[k].colormatrix[1][j] + cc[i][2] * dc[k].colormatrix[2][j];
        return true;
    }
};

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_raw_samples <samples dir> <output dir>\n");
        return 2;
    }
    const fs::path dir = argv[1], out = argv[2];

#ifdef _WIN32
    // ComApartment holds an STA on this thread for its lifetime (another mode is refused meanwhile) and releases it;
    // on a thread that already has the MTA it leaves that alone.
    {
        const ComApartment sta;
        CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == RPC_E_CHANGED_MODE);
    }
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_OK);
    { const ComApartment other; }
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_FALSE);   // the MTA is still there: two references
    CoUninitialize();
    CoUninitialize();
#endif

    const ComApartment com;   // the samples below run as a thumbnail worker does
    std::ifstream mf(dir / "manifest.json");
    const nlohmann::json manifest = nlohmann::json::parse(mf);
    CHECK(manifest.size() == 12);
    for (const auto& entry : manifest) {
        const std::string file = entry.at("file").get<std::string>();
        const fs::path p = dir / fs::path(std::u8string(file.begin(), file.end()));
        Preview pv;
        try {
            pv = read_preview(p);
        } catch (const RawError& e) {
            // No embedded JPEG: the thumbnail comes from LibRaw's half-size decode (plan 17 task 1, P17-R9)
            const Preview h = read_thumbnail(p, 404);
            CHECK(std::max(h.width, h.height) == 404 && h.flip == 0 && h.bgra.size() == size_t(h.width) * h.height * 4);
            std::printf("sample %s none: %s (thumb %dx%d from the half-size decode)\n", file.c_str(), e.what(), h.width, h.height);
            continue;
        }
        const int pw = (pv.flip & 4) ? pv.height : pv.width, ph = (pv.flip & 4) ? pv.width : pv.height;
        const auto t0 = std::chrono::steady_clock::now();
        const Preview t = read_thumbnail(p, 404);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        CHECK(std::max(t.width, t.height) == std::min(404, std::max(pw, ph)));
        CHECK(std::abs(t.width * ph - t.height * pw) <= std::max(pw, ph));   // same shape, within 1 px
        CHECK(t.flip == 0 && t.bgra.size() == size_t(t.width) * t.height * 4);
        bool opaque = true;
        for (size_t i = 3; i < t.bgra.size(); i += 4) opaque = opaque && t.bgra[i] == 255;
        CHECK(opaque);
        // Which JPEG was used, and the thumbnail's shape against the RAW's (upright): within 1 px as above, unless the
        // JPEG is the fallback, whose offset is only printed. shape_px: the offset along the thumbnail's long side.
        const Pick* pick = nullptr;
        for (const Pick& k : kPicks)
            if (file == k.file) pick = &k;
        CHECK(pick && t.jpeg_width == pick->w && t.jpeg_height == pick->h);
        const RawInfo ri = read_info(p);
        const long long e = std::llabs(1LL * t.width * ri.height - 1LL * t.height * ri.width);
        if (pick && !pick->fallback) CHECK(e <= std::max(ri.width, ri.height));
        // Quality: against the same JPEG decoded whole (its own long side: nothing to reduce), box-averaged.
        const Preview whole = read_thumbnail(p, std::max(t.jpeg_width, t.jpeg_height));
        CHECK(whole.jpeg_width == t.jpeg_width && whole.jpeg_height == t.jpeg_height);
        const double q = box_diff(t, whole);
        CHECK(pick && q <= pick->box_limit);
        // A turned sample (the iPhone, flip 6): read_preview turned by the test's own code, against the same limit.
        if (pv.flip != 0) CHECK(pick && box_diff(t, turn_by_hand(pv)) <= pick->box_limit);
        std::printf("sample %s thumb=%dx%d ms=%.1f jpeg=%dx%d%s raw=%dx%d shape_px=%.2f box_diff=%.3f (largest %dx%d flip=%d) as_shot_aspect=%.4f\n",
                    file.c_str(), t.width, t.height, ms, t.jpeg_width, t.jpeg_height, pick && pick->fallback ? " fallback" : "",
                    ri.width, ri.height, double(e) / std::min(ri.width, ri.height), q, pv.width, pv.height, pv.flip, ri.as_shot_aspect);
    }

    // Task 9b: as_shot_xy is never NaN. LibRaw's table has no matrix for the iPhone 12 Pro (cam_xyz all zero; its DNG
    // ColorMatrix went only into rgb_cam), so its light comes from rgb_cam and the daylight multipliers (LibRaw 0.22.0's
    // values for the CC0 DNG); without those, or without positive multipliers, D65. Expected: the DNG's own
    // inv(ColorMatrix2 (D65)) * AsShotNeutral and, for the A7M4, inv(cam_xyz) * (1 / cam_mul), both by numpy.
    {
        const float zero_xyz[4][3] = {}, zero_rgb[3][4] = {}, zero4[4] = {};
        const float sony_xyz[4][3] = {{0.746f, -0.2365f, -0.0588f}, {-0.5687f, 1.3442f, 0.2474f}, {-0.0624f, 0.1156f, 0.6584f}};
        const float minus_one[4][3] = {{-1, 0, 0}, {0, -1, 0}, {0, 0, -1}};   // invertible, but the light's XYZ sums below 0
        const float rgb_cam[3][4] = {
            {1.38427f, -0.326657f, -0.0576142f, 0}, {-0.184706f, 1.38947f, -0.204761f, 0}, {0.0330952f, -0.607589f, 1.57449f, 0}};
        const float daylight[4] = {2.44152f, 0.995024f, 1.65834f, 0}, mul[4] = {2.22729f, 1, 1.84888f, 0};
        const float sony_mul[4] = {2429, 1024, 1783, 1024};
        const float sony_rgb[3][4] = {
            {1.63606f, -0.448619f, -0.187443f, 0}, {-0.115165f, 1.48897f, -0.373806f, 0}, {-0.00474023f, -0.323601f, 1.32834f, 0}};
        const float sony_day[4] = {2.44782f, 0.931928f, 1.29337f, 0};
        // Task 9c: the Leica M10-R DNG - LibRaw's table fills cam_xyz, but the decode's rgb_cam is the DNG's ColorMatrix2
        const float leica_xyz[4][3] = {{0.909f, -0.3342f, -0.074f}, {-0.4006f, 1.3456f, 0.0493f}, {-0.0569f, 0.2266f, 0.6871f}};
        const float leica_rgb[3][4] = {
            {1.67999f, -0.54691f, -0.13308f, 0}, {-0.124434f, 1.55174f, -0.427309f, 0}, {0.0353031f, -0.747462f, 1.71216f, 0}};
        const float leica_day[4] = {3.54521f, 0.947539f, 1.35644f, 0}, leica_mul[4] = {3.23828f, 1, 1.53906f, 0};
        const auto xy_near = [](std::array<double, 2> a, double x, double y, double e) {   // not "near": a windows.h macro
            std::printf("  as_shot_xy %.9f %.9f (want %.7f %.7f)\n", a[0], a[1], x, y);
            return std::abs(a[0] - x) <= e && std::abs(a[1] - y) <= e;
        };
        const auto d65 = [&](std::array<double, 2> a) { return xy_near(a, 0.3127, 0.3290, 1e-4); };
        CHECK(xy_near(as_shot_xy(sony_xyz, sony_mul, sony_rgb, sony_day, false), 0.34584365, 0.36592848, 6e-6));
        CHECK(xy_near(as_shot_xy(zero_xyz, mul, rgb_cam, daylight, true), 0.3332439, 0.34584933, 2e-5));
        CHECK(xy_near(as_shot_xy(leica_xyz, leica_mul, leica_rgb, leica_day, true), 0.33836896, 0.34213444, 2e-5));
        // Task 9c review: the matrix by dng_version - the same Leica numbers as a non-DNG take cam_xyz first
        CHECK(xy_near(as_shot_xy(leica_xyz, leica_mul, leica_rgb, leica_day, false), 0.311891, 0.394693, 2e-5));
        // and a DNG whose rgb_cam gives none falls back to cam_xyz (the second branch)
        CHECK(xy_near(as_shot_xy(sony_xyz, sony_mul, zero_rgb, sony_day, true), 0.34584365, 0.36592848, 6e-6));
        CHECK(d65(as_shot_xy(zero_xyz, mul, zero_rgb, daylight, true)));
        CHECK(d65(as_shot_xy(zero_xyz, mul, rgb_cam, zero4, true)));
        CHECK(d65(as_shot_xy(minus_one, mul, zero_rgb, daylight, false)));
        CHECK(d65(as_shot_xy(sony_xyz, zero4, rgb_cam, daylight, false)));
        CHECK(d65(as_shot_xy(zero_xyz, zero4, zero_rgb, zero4, true)));
        // x + y < 1: this cam_xyz turns the light into XYZ (1, 1, -0.5), x = y = 0.667 but z < 0; no rgb_cam: D65
        const float minus_z[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}}, xy_mul[4] = {1, 1, 2, 0};
        CHECK(d65(as_shot_xy(minus_z, xy_mul, zero_rgb, daylight, false)));
        // The decodes: the CC0 A7M4 (LibRaw's table matrix) and the CC0 iPhone DNG (none), finite and as above.
        // Plan 17b review (I1): LibRaw's raw data is freed before the codes are in the output (decode_widen_hook_for_test)
        static int widen_calls = 0, raw_held = 0;
        decode_widen_hook_for_test = [](bool held) {
            ++widen_calls;
            raw_held += held ? 1 : 0;
        };
        const LinearImage sony = decode_as_shot(dir / "Sony_ILCE-7M4_14bit_32.ARW");
        decode_widen_hook_for_test = nullptr;
        std::printf("raw_samples: decode widen calls %d, raw data held at the widen %d\n", widen_calls, raw_held);
        CHECK(widen_calls == 1 && raw_held == 0);
        // plan 17c task 4: a RAW's decode holds the codes only (P17c-R3, R6)
        CHECK(sony.codes.size() == size_t(sony.width) * size_t(sony.height) * 3 && sony.rgb.empty());
        CHECK(xy_near(sony.as_shot_xy, 0.34584365, 0.36592848, 6e-6));
        const LinearImage iphone = decode_as_shot(dir / "Apple_iPhone_12_Pro_8bit_43.DNG");
        CHECK(std::isfinite(iphone.as_shot_xy[0]) && std::isfinite(iphone.as_shot_xy[1]));
        CHECK(xy_near(iphone.as_shot_xy, 0.3332439, 0.34584933, 2e-5));
        const LinearImage leica = decode_as_shot(dir / "Leica_M10-R_16bit_compressed_32.DNG");
        CHECK(xy_near(leica.as_shot_xy, 0.33836896, 0.34213444, 2e-5));

        // Task 9c review: no camera multipliers. A copy of the iPhone DNG whose AsShotNeutral entry has an unknown tag
        // number: LibRaw has no cam_mul and auto-white-balances (scale_colors), so as_shot_xy is the light of the
        // multipliers it applied (pre_mul after processing, here by LibRaw with decode_as_shot's settings), not D65.
        const fs::path no_wb = out / "iphone_no_asshotneutral.DNG";
        fs::create_directories(out);
        fs::remove(no_wb);
        CHECK(craft(dir / "Apple_iPhone_12_Pro_8bit_43.DNG", no_wb, [](std::string& b) {
            const std::string entry("\xC6\x28\x00\x05\x00\x00\x00\x03", 8);   // big-endian: AsShotNeutral, RATIONAL, 3
            const size_t i = b.find(entry);
            if (i == std::string::npos || b.find(entry, i + 1) != std::string::npos) return false;
            b[i] = '\xFF', b[i + 1] = '\xF0';
            return true;
        }));
        auto lr = std::make_unique<LibRaw>();
        CHECK(lr->open_file(no_wb.c_str()) == LIBRAW_SUCCESS);
        auto& prm = lr->imgdata.params;
        prm.output_color = 6, prm.output_bps = 16, prm.no_auto_bright = 1, prm.gamm[0] = prm.gamm[1] = 1.0, prm.use_camera_wb = 1;
        CHECK(lr->unpack() == LIBRAW_SUCCESS);
        const auto& c = lr->imgdata.color;
        std::printf("  no AsShotNeutral: cam_mul[0] %g\n", c.cam_mul[0]);
        CHECK(c.cam_mul[0] <= 0.00001f);   // LibRaw's own test for "no camera multipliers"
        float day[4];
        std::memcpy(day, c.pre_mul, sizeof day);
        CHECK(lr->dcraw_process() == LIBRAW_SUCCESS);
        const std::array<double, 2> auto_xy = as_shot_xy(c.cam_xyz, c.pre_mul, c.rgb_cam, day, true);
        const LinearImage auto_wb = decode_as_shot(no_wb);
        CHECK(xy_near(auto_wb.as_shot_xy, auto_xy[0], auto_xy[1], 1e-12));
        CHECK(std::abs(auto_wb.as_shot_xy[0] - 0.3127) + std::abs(auto_wb.as_shot_xy[1] - 0.3290) > 1e-3);   // not D65
        lr.reset();
        fs::remove(no_wb);
    }

    // Task 9c review, every CC0 sample. A DNG, against its tags: as_shot_xy is xy of inv(AB * CC * CM) * AsShotNeutral, CM
    // the ColorMatrix LibRaw takes (DngTags) - within kTags (measured 2026-11-21: Leica M10-R 1.01e-8 (D65, with its
    // CameraCalibration), iPhone 12 Pro 9.4e-9 (D65); float rounding). Any
    // other file: a consistency check only, NOT proof - its rgb_cam is made from cam_xyz, so the camera's response to
    // as_shot_xy under cam_xyz, multiplied by cam_mul and turned into linear sRGB by rgb_cam, is R = G = B by construction
    // (it reduces to rgb_cam * 1 = 1): max(|R/G - 1|, |B/G - 1|) <= kNeutral. A missing or zero reference fails, never NaN.
    {
        constexpr double kTags = 1e-7, kNeutral = 1e-6;
        for (const auto& entry : manifest) {
            const std::string file = entry.at("file").get<std::string>();
            const fs::path p = dir / fs::path(std::u8string(file.begin(), file.end()));
            auto lr = std::make_unique<LibRaw>();
            CHECK(lr->open_file(p.c_str()) == LIBRAW_SUCCESS && lr->unpack() == LIBRAW_SUCCESS);
            const auto& c = lr->imgdata.color;
            const bool dng = lr->imgdata.idata.dng_version != 0;
            const std::array<double, 2> xy = as_shot_xy(c.cam_xyz, c.cam_mul, c.rgb_cam, c.pre_mul, dng);   // pre_mul: before processing
            if (dng) {
                double m[3][3], XYZ[3] = {};
                const double asn[3] = {c.dng_levels.asshotneutral[0], c.dng_levels.asshotneutral[1], c.dng_levels.asshotneutral[2]};
                const bool has = DngTags::matrix(*lr, m) && solve3(m, asn, XYZ) && XYZ[0] + XYZ[1] + XYZ[2] > 0;
                const double s = has ? XYZ[0] + XYZ[1] + XYZ[2] : 1, rx = XYZ[0] / s, ry = XYZ[1] / s;
                const double d = has ? std::max(std::abs(xy[0] - rx), std::abs(xy[1] - ry)) : INFINITY;
                std::printf("tags %s xy=%.9f,%.9f ref=%.9f,%.9f d=%.3g\n", file.c_str(), xy[0], xy[1], has ? rx : 0.0, has ? ry : 0.0, d);
                CHECK(d <= kTags);
                continue;
            }
            const double XYZ[3] = {xy[0] / xy[1], 1.0, (1 - xy[0] - xy[1]) / xy[1]};   // xy[1] > 0 (as_shot_xy)
            double wb[3], rgb[3];
            for (int i = 0; i < 3; ++i)
                wb[i] = (c.cam_xyz[i][0] * XYZ[0] + c.cam_xyz[i][1] * XYZ[1] + c.cam_xyz[i][2] * XYZ[2]) * c.cam_mul[i];
            for (int i = 0; i < 3; ++i) rgb[i] = c.rgb_cam[i][0] * wb[0] + c.rgb_cam[i][1] * wb[1] + c.rgb_cam[i][2] * wb[2];
            const double err = rgb[1] > 0 ? std::max(std::abs(rgb[0] / rgb[1] - 1), std::abs(rgb[2] / rgb[1] - 1)) : INFINITY;
            std::printf("consistency %s xy=%.9f,%.9f err=%.3g\n", file.c_str(), xy[0], xy[1], err);
            CHECK(err <= kNeutral);
        }
    }

    // read_jpeg: a 64x48 gradient (B = 4x, G = 5y, R = 128) written by WIC at quality 95 reads back as written.
    fs::create_directories(out);
    const fs::path jpg = out / "gradient.jpg";
    fs::remove(jpg);
    std::vector<uint8_t> grad(64 * 48 * 3);
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 64; ++x) {
            uint8_t* px = &grad[(size_t(y) * 64 + x) * 3];
            px[0] = uint8_t(4 * x), px[1] = uint8_t(5 * y), px[2] = 128;
        }
    otaru::wic::Options o;
    o.container = otaru::wic::Container::Jpeg;
    o.quality = 95;
    otaru::wic::write_file(jpg, grad.data(), grad.size(), 64, 48, o);
    const Preview j = read_jpeg(jpg);
    const double d = j.width == 64 && j.height == 48 ? mean_abs_diff(j, grad) : 1e9;
    std::printf("read_jpeg %dx%d flip=%d mean_abs_diff=%.3f\n", j.width, j.height, j.flip, d);
    CHECK(j.width == 64 && j.height == 48 && j.flip == 0 && d <= 2.0);   // 2.0 is an estimate (F29)
    fs::remove(jpg);

    bool threw = false;
    try {
        read_jpeg(out / "no_such_file.jpg");
    } catch (const RawError&) {
        threw = true;
    }
    CHECK(threw);

    // Crafted files (copies under the build tree, deleted by name). The real JPEG size is checked before any pixels are
    // decoded: a frame header far larger than the file says is refused. 1) read_jpeg: the gradient's header says
    // 15000x15000 (225 MP, over 200 MP).
    const fs::path big_jpg = out / "gradient_15000.jpg";
    fs::remove(big_jpg);
    otaru::wic::write_file(jpg, grad.data(), grad.size(), 64, 48, o);
    CHECK(craft(jpg, big_jpg, [](std::string& b) { return resize_sof0(b, 64, 48, 15000, 15000); }));
    CHECK(too_large([&] { read_jpeg(big_jpg); }));
    fs::remove(jpg);
    fs::remove(big_jpg);
    // 2) In a RAW: the Olympus' only JPEG says 12000x9000 (108 MP, but over twice the RAW's 5240): read_preview and
    // read_thumbnail both refuse it.
    const fs::path big_raw = out / "olympus_jpeg_12000.ORF";
    fs::remove(big_raw);
    CHECK(craft(dir / "Olympus_E-M1MarkIII_16bit_43.ORF", big_raw, [](std::string& b) { return resize_sof0(b, 3200, 2400, 12000, 9000); }));
    // read_preview does not refuse it either (fix round 1, I2): the JPEG is there but cannot be used, so the loupe gets the half-size decode
    const Preview hp = read_preview(big_raw);
    CHECK(hp.flip == 0 && hp.width == hp.jpeg_width && hp.width > 2000 && hp.width < 12000);
    // read_thumbnail no longer refuses it: with no JPEG it can use, the thumbnail is the half-size decode of the RAW (P17-R9)
    const Preview hs = read_thumbnail(big_raw, 404);
    std::printf("Olympus with an oversize JPEG: thumb %dx%d from the half-size decode %dx%d\n", hs.width, hs.height, hs.jpeg_width, hs.jpeg_height);
    CHECK(hs.width == 404 && hs.height == 302 && hs.flip == 0 && hs.jpeg_width > 2000 && hs.jpeg_width < 12000);
    fs::remove(big_raw);
    // 2b) The Olympus' only JPEG is corrupt (its frame header says 9 components, the segment length 3): LibRaw's libjpeg refuses it, so
    // the loupe gets the half-size decode, never nothing (the plain thumbnail too)
    const fs::path bad_jpg = out / "olympus_bad_jpeg.ORF";
    fs::remove(bad_jpg);
    CHECK(craft(dir / "Olympus_E-M1MarkIII_16bit_43.ORF", bad_jpg, [](std::string& b) {
        const size_t i = b.find(sof0(3200, 2400));
        if (i == std::string::npos) return false;
        b[i + 9] = 9;
        return true;
    }));
    const Preview bp = read_preview(bad_jpg);
    std::printf("Olympus with a corrupt JPEG: preview %dx%d flip %d from the half-size decode\n", bp.width, bp.height, bp.flip);
    CHECK(bp.flip == 0 && bp.width == 2620 && bp.height == 1956 && bp.bgra.size() == size_t(bp.width) * bp.height * 4);
    const Preview bt = read_thumbnail(bad_jpg, 404);
    CHECK(bt.width == 404 && bt.height == 302);
    fs::remove(bad_jpg);
    // 3) The chosen smaller JPEG cannot be decoded (Sony's 1616x1080 with a Huffman table index of 7; LibRaw still lists
    // it): read_thumbnail uses the largest instead, as the loupe does.
    const fs::path bad_small = out / "sony_bad_small_jpeg.ARW";
    fs::remove(bad_small);
    CHECK(craft(dir / "Sony_ILCE-7M4_14bit_32.ARW", bad_small, [](std::string& b) {
        const size_t sof = b.find(sof0(1616, 1080));
        const size_t soi = sof == std::string::npos ? sof : b.rfind(std::string("\xFF\xD8\xFF"), sof);
        const size_t dht = soi == std::string::npos ? soi : b.find(std::string("\xFF\xC4"), soi);
        if (dht == std::string::npos || dht > sof) return false;
        b[dht + 4] = 0x17;   // table class 1, index 7: libjpeg allows 0-3
        return true;
    }));
    // thumb_needs_raw (P17-R9): the chosen JPEG's long side against min(n, 512) / 2; none (-1) always needs the RAW
    CHECK(thumb_needs_raw(-1, 404));
    CHECK(thumb_needs_raw(100, 404));
    CHECK(thumb_needs_raw(201, 404));
    CHECK(!thumb_needs_raw(202, 404));
    CHECK(thumb_needs_raw(255, 1024));
    CHECK(!thumb_needs_raw(256, 1024));
    const Preview r = read_thumbnail(bad_small, 404);
    std::printf("bad small JPEG: thumb %dx%d from jpeg %dx%d\n", r.width, r.height, r.jpeg_width, r.jpeg_height);
    CHECK(r.jpeg_width == 7008 && r.jpeg_height == 4672 && r.width == 404 && r.height == 269);
    fs::remove(bad_small);
    return check_result();
}
