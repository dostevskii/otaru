// raw_lens_samples (plan 20 task 2, P20-R3): the lens profile each CC0 sample carries, as `otaru-cli lens` found it (Task 2 Step 5, the
// plan's table "기본 그림이 바뀌는 사진"): the Sony A7 IV's own entries (distortion; its CA and vignetting are not verified, left out), none
// for the other brands of this plan's range. Plan 20b task 2: Olympus and Panasonic distortion (65 samples), the X-T5's distortion and
// vignetting (9 knots and the (0, 1) one); their CA is not verified. The picture-file samples have none. read_lens only, and one
// decode_as_shot (the Sony's).
// argv: <CC0 RAW samples dir> [<picture samples dir>]
#include "check.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

#include <cstdio>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using namespace otaru;
using namespace otaru::raw;

namespace {
struct Want {
    const char* file;
    const char* source;   // "sony", "dng", "olympus", "panasonic", "fujifilm" or "none"
    int distortion, red, blue, vignetting;   // knot counts, 0: none
};
// Task 2 Step 5 (otaru-cli lens, 2026-12-09, build/t20/lens-samples.txt). The Sony: 0x7037 16 knots; 0x7035 (32) and 0x7032 (16) are
// in the file but not verified (kSonyCaVerified, kSonyVignettingVerified). The two DNGs carry no opcode list at all.
constexpr Want kWant[] = {
    {"Sony_ILCE-7M4_14bit_32.ARW", "sony", 16, 0, 0, 0},
    {"Apple_iPhone_12_Pro_8bit_43.DNG", "none", 0, 0, 0, 0},
    {"Leica_M10-R_16bit_compressed_32.DNG", "none", 0, 0, 0, 0},
    {"Canon_EOS_6D_Mark_II_RAW_32.CR2", "none", 0, 0, 0, 0},
    {"Canon_EOS_R5_32.CR3", "none", 0, 0, 0, 0},
    {"Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", "fujifilm", 10, 0, 0, 10},
    {"Hasselblad_X1D_II_50C_16bit_43.3FR", "none", 0, 0, 0, 0},
    {"Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", "none", 0, 0, 0, 0},
    {"Nikon_Z_7_2_14bit_14bit_compressed_Lossy_type_2_32.NEF", "none", 0, 0, 0, 0},
    {"Olympus_E-M1MarkIII_16bit_43.ORF", "olympus", 65, 0, 0, 0},
    {"Panasonic_DC-S5_32.RW2", "panasonic", 65, 0, 0, 0},
    {"Pentax_K-1_Mark_II_14bit_32.PEF", "none", 0, 0, 0, 0},
};
int count(const std::optional<Radial>& r) { return r ? int(r->r.size()) : 0; }
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_raw_lens_samples <CC0 RAW samples dir> [<picture samples dir>]\n");
        return 2;
    }
    const fs::path dir = argv[1];
    for (const Want& w : kWant) {
        LensFileInfo f;
        try {
            f = read_lens(dir / w.file);
        } catch (const std::exception& e) {
            std::printf("%s: %s\n", w.file, e.what());
            CHECK(!"read_lens threw");
            continue;
        }
        const auto& p = f.profile;
        const char* names[] = {"sony", "dng", "olympus", "panasonic", "fujifilm"};   // LensSource's order
        const std::string src = !p ? "none" : names[int(p->source)];
        std::printf("%s: %s distortion %d ca %d %d vignetting %d\n", w.file, src.c_str(), p ? count(p->distortion) : 0,
                    p ? count(p->red) : 0, p ? count(p->blue) : 0, p ? count(p->vignetting) : 0);
        CHECK(src == w.source);
        if (!p) continue;
        CHECK(count(p->distortion) == w.distortion);
        CHECK(count(p->red) == w.red && count(p->blue) == w.blue && count(p->vignetting) == w.vignetting);
    }
    {   // the decode carries the same profile; the Sony's entries and the camera's own settings as read
        const LinearImage img = decode_as_shot(dir / kWant[0].file);
        const auto f = read_lens(dir / kWant[0].file);
        CHECK(img.lens && f.profile && *img.lens == *f.profile);
        CHECK(f.tags.sony_dist.size() == 17 && f.tags.sony_ca.size() == 33 && f.tags.sony_vig.size() == 17);
        CHECK(f.tags.sony_vig_set == 272 && f.tags.sony_ca_set == 1 && f.tags.sony_dist_set == 17);
        CHECK(f.profile && f.profile->centre == (Vec2{0.5, 0.5}) && !f.tangential);
    }
    if (argc > 2) {   // picture files: never a profile
        int n = 0;
        for (const auto& e : fs::directory_iterator(argv[2]))
            if (is_image_file(e.path())) {
                ++n;
                CHECK(read_lens(e.path()).profile == nullptr);
                CHECK(read_lens(e.path()).tags.sony_dist.empty());
            }
        std::printf("picture files: %d, none has a profile\n", n);
        CHECK(n >= 4);
        const fs::path jpg = fs::path(argv[2]) / "Samsung_GalaxyS9_orient6_CC0.jpg";
        if (fs::exists(jpg)) CHECK(decode_as_shot(jpg).lens == nullptr);
    }
    return check_result();
}
