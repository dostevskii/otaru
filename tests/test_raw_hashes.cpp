// raw_decode_hashes (plan 17 task 1, P17-R14): decode_as_shot of the 12 CC0 RAWs and the 4 FX3 photos (read-only) hashed with
// FNV-1a 64, against the table recorded BEFORE LibRaw got zlib and libjpeg-turbo. Nothing that opens today may change a bit.
// argv: <CC0 samples dir with manifest.json> <FX3 dir, or - for none> [--record]
// or:   --peak <raw> [--max-bytes-per-px B --slack-mib S] (plan 17c task 1): one decode_as_shot of <raw> in this fresh process; prints
// "decode_peak width=W height=H peak_mib=P bytes_per_px=Q", P = (PeakPagefileUsage after - PagefileUsage before) / MiB, Q = P * MiB / (W * H);
// with --max-bytes-per-px, exit 1 unless P <= B * W * H / MiB + S.
// --record prints the rows and compares nothing. The table was recorded with OMP_NUM_THREADS=1, when LibRaw's X-Trans demosaic (the
// Fujifilm X-T5) differed run to run on several threads; OTARU's LibRaw gives the one-thread bits on every count (plan 17 task 4c,
// raw_xtrans_threads), so the test runs on the default thread count.
#include "check.hpp"
#include "raw/raw_decode.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else   // a Mac's count of the memory a program holds, its "footprint", under Windows' names
#include <mach/mach.h>
struct PROCESS_MEMORY_COUNTERS {
    size_t cb;
    uint64_t PagefileUsage, PeakPagefileUsage;
};
static task_t GetCurrentProcess() { return mach_task_self(); }
static bool GetProcessMemoryInfo(task_t task, PROCESS_MEMORY_COUNTERS* c, size_t) {
    task_vm_info_data_t i{};
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(task, TASK_VM_INFO, task_info_t(&i), &n) != KERN_SUCCESS) return false;
    c->PagefileUsage = i.phys_footprint, c->PeakPagefileUsage = uint64_t(i.ledger_phys_footprint_peak);
    return true;
}
#endif

namespace fs = std::filesystem;
using namespace otaru::raw;

namespace {
struct Fnv {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    }
    template <class T>
    void value(T v) { bytes(&v, sizeof v); }
};

struct Row { const char* name; uint64_t rgb, xy_exif; };
// Recorded with --record on the branch before the LibRaw change (plan 17 task 1 step 1).
const Row kTable[] = {
    {"Canon_EOS_R5_32.CR3", 0x3DD6BF4020A30AF9ull, 0x01E52B9A41F97385ull},
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", 0x4E067B7D606FDBB9ull, 0xAA1E2D90D1C80164ull},
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", 0x2D3271A978CBA0B6ull, 0x97883E89147FF0E8ull},
    {"Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF", 0x5DC856150A36AAE6ull, 0x5C374A3DF016F3A6ull},
    {"Sony_ILCE-7M4_14bit_32.ARW", 0x01FBD5B147782529ull, 0x8EFCBDE698BE5C40ull},
    {"Panasonic_DC-S5_32.RW2", 0xC68C8C89685E813Cull, 0xBB0F61FE2CDF2572ull},
    {"Leica_M10-R_16bit_compressed_32.DNG", 0x50DD022FA64EBFE0ull, 0x5BDF38174277957Cull},
    {"Hasselblad_X1D_II_50C_16bit_43.3FR", 0xC854971B8B8ADADBull, 0xFF437961C3568C54ull},
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", 0x0FE814B3CFE8A301ull, 0x12CD13AC291FCF2Cull},
    {"Olympus_E-M1MarkIII_16bit_43.ORF", 0x340E2605A2545426ull, 0xFEB2C005EF4480B3ull},
    {"Pentax_K-1_Mark_II_14bit_32.PEF", 0x3371206C07B36DCEull, 0xDD15B6DEB0AD2C4Eull},
    {"Apple_iPhone_12_Pro_8bit_43.DNG", 0x1AFC1C52A91228E3ull, 0x0EDE31EF63CEDEA0ull},
    {"_DSC3615", 0xF77577D230D107EBull, 0x7483864C4C29BACFull},
    {"_DSC5615", 0xDEF16E0BF5CE8128ull, 0xDE86E2F624939F92ull},
    {"_DSC3772", 0xD0F47375C76C7E6Aull, 0x1664F9975DA901E5ull},
    {"_DSC7166", 0xC8D6EE3705A3B9EEull, 0xC1E646FDEB2B0A63ull},
};

// The embedded preview (read_preview) of each file: found or not, its size and flip, FNV-1a 64 of its pixels. USE_JPEG made LibRaw
// check embedded JPEGs with libjpeg-turbo, so the preview path is held to the pre-change build as well (fix round 1, I2).
struct Prev { const char* name; bool found; int w, h, flip; uint64_t px; };
// Recorded with the build before the LibRaw change (3dc6b5a), through this same test.
const Prev kPreview[] = {
    {"Canon_EOS_R5_32.CR3", true, 1620, 1080, 0, 0xDD366A108DF18B57ull},
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", true, 6240, 4160, 0, 0x778B95DC1F863D68ull},
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", true, 6048, 4024, 0, 0xEB8AEB0773D4A9AEull},
    {"Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF", true, 8256, 5504, 0, 0x2EADB69DDFA68091ull},
    {"Sony_ILCE-7M4_14bit_32.ARW", true, 7008, 4672, 0, 0xBA65F3E258F1BF4Aull},
    {"Panasonic_DC-S5_32.RW2", true, 1920, 1280, 0, 0xC4AFAF7F7D849955ull},
    {"Leica_M10-R_16bit_compressed_32.DNG", true, 7840, 5184, 0, 0x6227D80B73B8ED48ull},
    {"Hasselblad_X1D_II_50C_16bit_43.3FR", true, 4136, 3100, 0, 0x6551188E90A56928ull},
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", true, 4416, 2944, 0, 0x2610CE276EA6A76Cull},
    {"Olympus_E-M1MarkIII_16bit_43.ORF", true, 3200, 2400, 0, 0x7D4D6F2C860CB8F8ull},
    {"Pentax_K-1_Mark_II_14bit_32.PEF", true, 7360, 4912, 0, 0xDA419CD85780397Dull},
    {"Apple_iPhone_12_Pro_8bit_43.DNG", true, 4032, 3024, 6, 0xC5BEBC55C4B2D0C9ull},
    {"_DSC3615", true, 4240, 2832, 0, 0x584EBBD16139864Bull},
    {"_DSC5615", true, 4240, 2832, 5, 0x4F8FA73982FD9A11ull},
    {"_DSC3772", true, 4240, 2832, 5, 0xB6F0DDAE9FD42853ull},
    {"_DSC7166", true, 4240, 2832, 0, 0xB430459B1808EEECull},
};

// Plan 17d task 1: the 12 CC0 RAWs through decode_half, at long side 404 (the grid thumbnail) and 0 (the loupe fall-back): output size and
// FNV-1a 64 of width, height, jpeg_width, jpeg_height, bgra. Recorded on the code before plan 17d task 5 (the decode got lighter, not different).
// The Fujifilm X-T5 rows were recorded on one thread (OMP_NUM_THREADS=1, the same twice) by task 5: on several threads LibRaw's copy_bayer
// wrote the two raw rows of one half-size row from two threads, and an X-Trans 2x2 block holds one colour twice, so the later row won by
// timing. third_party/libraw-otaru/raw2image.cpp gives each half-size row to one thread, in order: the one-thread bits on every count.
struct HRow { const char* name; int long_side, w, h; uint64_t hash; };
const HRow kHalf[] = {
    {"Canon_EOS_R5_32.CR3", 404, 404, 269, 0xC952140A3F844EA5ull},
    {"Canon_EOS_R5_32.CR3", 0, 4096, 2732, 0x6AD2E279D8D267D1ull},
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", 404, 404, 270, 0x78438C7756A2820Bull},
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", 0, 3132, 2090, 0x3BE12E0D80401E92ull},
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", 404, 404, 269, 0xF65C08E5903D5ADEull},
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", 0, 3032, 2020, 0x32F5B3138ADE0432ull},
    {"Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF", 404, 404, 269, 0x3125F589844F49ECull},
    {"Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF", 0, 4144, 2760, 0x93596456E98D1605ull},
    {"Sony_ILCE-7M4_14bit_32.ARW", 404, 404, 269, 0x50C55863AF92CE39ull},
    {"Sony_ILCE-7M4_14bit_32.ARW", 0, 3514, 2344, 0xABA92B79CFB2FBC4ull},
    {"Panasonic_DC-S5_32.RW2", 404, 404, 269, 0xE5AE7DF11C5EDBE0ull},
    {"Panasonic_DC-S5_32.RW2", 0, 3012, 2008, 0xADC087D4353681D2ull},
    {"Leica_M10-R_16bit_compressed_32.DNG", 404, 404, 267, 0x161FBDAA8499A2D1ull},
    {"Leica_M10-R_16bit_compressed_32.DNG", 0, 3936, 2604, 0xD99856F4B4881955ull},
    {"Hasselblad_X1D_II_50C_16bit_43.3FR", 404, 404, 303, 0x466E135D8B7910D7ull},
    {"Hasselblad_X1D_II_50C_16bit_43.3FR", 0, 4139, 3104, 0xEF6F4F7CEB64120Bull},
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", 404, 404, 270, 0x04963606D6FDEFB3ull},
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", 0, 3876, 2589, 0x2DEDA5FB7D896A57ull},
    {"Olympus_E-M1MarkIII_16bit_43.ORF", 404, 404, 302, 0x81FC55FA2AA3F425ull},
    {"Olympus_E-M1MarkIII_16bit_43.ORF", 0, 2620, 1956, 0x6CDD92AE3400BC72ull},
    {"Pentax_K-1_Mark_II_14bit_32.PEF", 404, 404, 270, 0x141C764976435042ull},
    {"Pentax_K-1_Mark_II_14bit_32.PEF", 0, 3688, 2466, 0x8EB15857ABD0690Bull},
    {"Apple_iPhone_12_Pro_8bit_43.DNG", 404, 303, 404, 0x954B378472B217BFull},
    {"Apple_iPhone_12_Pro_8bit_43.DNG", 0, 3024, 4032, 0xD5A6479C8340C962ull},
};

uint64_t half_hash(const Preview& p) {
    Fnv h;
    h.value(p.width);
    h.value(p.height);
    h.value(p.jpeg_width);
    h.value(p.jpeg_height);
    h.bytes(p.bgra.data(), p.bgra.size());
    return h.h;
}

constexpr double kMiB = 1024.0 * 1024.0;
PROCESS_MEMORY_COUNTERS g_half_start{};
void half_stage(const char* name) {   // the decode_half hook: PagefileUsage now and the peak so far, both minus the start
    PROCESS_MEMORY_COUNTERS c{};
    c.cb = sizeof c;
    GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    std::printf("half_stage name=%s now_mib=%.1f peak_mib=%.1f\n", name, (double(c.PagefileUsage) - double(g_half_start.PagefileUsage)) / kMiB,
                (double(c.PeakPagefileUsage) - double(g_half_start.PagefileUsage)) / kMiB);
    std::fflush(stdout);
}
}  // namespace

// --half-peak <raw> [--long-side N (404)] [--max-mib M]
int half_peak_main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_raw_hashes --half-peak <raw> [--long-side N] [--max-mib M]\n");
        return 2;
    }
    int long_side = 404;
    double max_mib = -1;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--long-side") == 0) long_side = std::atoi(argv[i + 1]);
        else if (std::strcmp(argv[i], "--max-mib") == 0) max_mib = std::atof(argv[i + 1]);
    }
    g_half_start.cb = sizeof g_half_start;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &g_half_start, sizeof g_half_start)) return 2;
    decode_half_hook_for_test = half_stage;
    const Preview p = decode_half(argv[2], long_side);
    decode_half_hook_for_test = nullptr;
    PROCESS_MEMORY_COUNTERS after{};
    after.cb = sizeof after;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof after)) return 2;
    const double peak = (double(after.PeakPagefileUsage) - double(g_half_start.PagefileUsage)) / kMiB;
    std::printf("half_peak half=%dx%d peak_mib=%.1f fnv=0x%016llX\n", p.width, p.height, peak, static_cast<unsigned long long>(half_hash(p)));
    return max_mib >= 0 && peak > max_mib ? 1 : 0;
}

// --half-hashes <CC0 samples dir> [--record]
int half_hashes_main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_raw_hashes --half-hashes <samples dir> [--record]\n");
        return 2;
    }
    const bool record = argc > 3 && std::strcmp(argv[3], "--record") == 0;
    std::ifstream mf(fs::path(argv[2]) / "manifest.json");
    const nlohmann::json manifest = nlohmann::json::parse(mf);
    CHECK(manifest.size() == 12);
    size_t seen = 0;
    for (const auto& e : manifest) {
        const std::string f = e.at("file").get<std::string>();
        const fs::path path = fs::path(argv[2]) / fs::path(std::u8string(f.begin(), f.end()));
        for (const int side : {404, 0}) {
            const Preview p = decode_half(path, side);
            const uint64_t h = half_hash(p);
            std::printf("HROW {\"%s\", %d, %d, %d, 0x%016llXull},\n", f.c_str(), side, p.width, p.height, static_cast<unsigned long long>(h));
            std::fflush(stdout);
            if (record) continue;
            bool found = false;
            for (const HRow& r : kHalf)
                if (f == r.name && side == r.long_side) {
                    found = true;
                    ++seen;
                    CHECK(p.width == r.w && p.height == r.h && (h == r.hash || (side != 0 && !kRecordedHere)));   // a reduction is WIC's own
                }
            CHECK(found);
        }
    }
    if (!record) CHECK(seen == 24);
    return check_result();
}

int peak_main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_raw_hashes --peak <raw> [--max-bytes-per-px B --slack-mib S]\n");
        return 2;
    }
    double max_bpp = -1, slack = 0;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--max-bytes-per-px") == 0) max_bpp = std::atof(argv[i + 1]);
        else if (std::strcmp(argv[i], "--slack-mib") == 0) slack = std::atof(argv[i + 1]);
    }
    PROCESS_MEMORY_COUNTERS before{}, after{};
    before.cb = after.cb = sizeof before;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof before)) return 2;
    const LinearImage img = decode_as_shot(argv[2]);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof after)) return 2;
    const double peak = (double(after.PeakPagefileUsage) - double(before.PagefileUsage)) / kMiB;
    const double px = double(img.width) * double(img.height);
    std::printf("decode_peak width=%d height=%d peak_mib=%.1f bytes_per_px=%.2f\n", int(img.width), int(img.height), peak, peak * kMiB / px);
    return max_bpp >= 0 && peak > max_bpp * px / kMiB + slack ? 1 : 0;
}

// --new-cameras <dir> [--record]: the cameras LibRaw a8f6488f added (CC0, raw.pixls.us); LibRaw 0.22.3 opened neither Sony nor Nikon file,
// and gave the others other colours.
struct NewCamera { const char* name; int w, h; uint64_t rgb; };
const NewCamera kNewCameras[] = {
    {"Sony_A7V_compressed.ARW", 7028, 4688, 0xC4FBEC9A81A2AFDBull},
    {"Sony_A7V_hq.ARW", 7028, 4688, 0x51F86EC00083FA9Dull},
    {"Nikon_Z8_HE.NEF", 8280, 5520, 0xFB2A481137201F76ull},
    {"Nikon_Z8_HEstar.NEF", 8280, 5520, 0x8857C28482C2C172ull},
    {"Canon_R6III.CR3", 6986, 4664, 0x59F39838FCD5AA2Dull},
    {"Fuji_GFX100RF.RAF", 11662, 8746, 0x65867A58C48CEF53ull},
    {"Fuji_XE5.RAF", 7752, 5178, 0x4C3270649E4A8E54ull},
    {"Panasonic_S1II.RW2", 6008, 4008, 0x68F0A75B3C3FC0A6ull},
};
int new_cameras_main(int argc, char** argv) {
    if (argc < 3) return 2;
    const bool record = argc > 3 && std::strcmp(argv[3], "--record") == 0;
    for (const NewCamera& r : kNewCameras) {
        const LinearImage img = decode_as_shot(fs::path(argv[2]) / r.name);
        Fnv a;
        const std::vector<float> floats = aces_floats(img);
        a.bytes(floats.data(), floats.size() * sizeof(float));
        std::printf("    {\"%s\", %d, %d, 0x%016llXull},\n", r.name, int(img.width), int(img.height), static_cast<unsigned long long>(a.h));
        if (!record) CHECK(int(img.width) == r.w && int(img.height) == r.h && a.h == r.rgb);
    }
    return check_result();
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--new-cameras") == 0) return new_cameras_main(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "--peak") == 0) return peak_main(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "--half-peak") == 0) return half_peak_main(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "--half-hashes") == 0) return half_hashes_main(argc, argv);
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_raw_hashes <samples dir> <fx3 dir> [--record]\n");
        return 2;
    }
    const bool record = argc > 3 && std::strcmp(argv[3], "--record") == 0;
    std::vector<std::pair<std::string, fs::path>> files;
    std::ifstream mf(fs::path(argv[1]) / "manifest.json");
    const nlohmann::json manifest = nlohmann::json::parse(mf);
    CHECK(manifest.size() == 12);
    for (const auto& e : manifest) {
        const std::string f = e.at("file").get<std::string>();
        files.emplace_back(f, fs::path(argv[1]) / fs::path(std::u8string(f.begin(), f.end())));
    }
    for (const char* stem : {"_DSC3615", "_DSC5615", "_DSC3772", "_DSC7166"})
        if (std::strcmp(argv[2], "-") != 0) files.emplace_back(stem, fs::path(argv[2]) / (std::string(stem) + ".ARW"));

    size_t seen = 0;
    for (const auto& [name, path] : files) {
        const LinearImage img = decode_as_shot(path);
        Fnv a;
        a.value(img.width);
        a.value(img.height);
        const std::vector<float> floats = aces_floats(img);
        a.bytes(floats.data(), floats.size() * sizeof(float));
        Fnv b;
        b.value(img.as_shot_xy[0]);
        b.value(img.as_shot_xy[1]);
        for (const ExifTag& t : img.exif) {
            b.value(t.ifd0);
            b.value(t.id);
            b.value(t.type);
            b.value(t.count);
            b.value(t.little_endian);
            b.bytes(t.raw.data(), t.raw.size());
        }
        std::printf("ROW {\"%s\", 0x%016llXull, 0x%016llXull},\n", name.c_str(), static_cast<unsigned long long>(a.h),
                    static_cast<unsigned long long>(b.h));
        std::fflush(stdout);
        Prev pv{name.c_str(), false, 0, 0, 0, 0};
        try {
            const Preview p = read_preview(path);
            Fnv h;
            h.value(p.width);
            h.value(p.height);
            h.value(p.flip);
            h.value(p.jpeg_width);
            h.value(p.jpeg_height);
            h.bytes(p.bgra.data(), p.bgra.size());
            pv = {name.c_str(), true, p.width, p.height, p.flip, h.h};
        } catch (const RawError&) {
        }
        std::printf("PROW {\"%s\", %s, %d, %d, %d, 0x%016llXull},\n", name.c_str(), pv.found ? "true" : "false", pv.w, pv.h, pv.flip,
                    static_cast<unsigned long long>(pv.px));
        std::fflush(stdout);
        if (record) continue;
        bool pfound = false;
        for (const Prev& r : kPreview)
            if (name == r.name) {
                pfound = true;
                CHECK(pv.found == r.found && pv.w == r.w && pv.h == r.h && pv.flip == r.flip && pv.px == r.px);
            }
        CHECK(pfound);
        bool found = false;
        for (const Row& r : kTable)
            if (name == r.name) {
                found = true;
                ++seen;
                CHECK(a.h == r.rgb);
                CHECK(b.h == r.xy_exif);
            }
        CHECK(found);
    }
    if (!record) CHECK(seen == files.size());
    return check_result();
}
