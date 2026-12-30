// raw_finish (plan 37 task 2): OTARU's threaded scale_colors_loop, convert_to_rgb_loop and copy_mem_image (third_party/libraw-otaru)
// give the unmodified LibRaw's bytes at every thread count, in every orientation, 16-bit and 8-bit with auto brightness (the
// histogram), with three and with four colours. FNV-1a 64 of the output, recorded with the unmodified LibRaw a8f6488f.
// argv: <CC0 samples dir> [--record]
#include "check.hpp"

#include <libraw/libraw.h>
#include <omp.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {
struct Row { const char* mode; int flip; uint64_t hash; };
const char* const kFile = "Panasonic_DC-S5_32.RW2";
const Row kTable[] = {
    {"full", 0, 0x225F6DCDC50BD8EEull},
    {"full", 3, 0x675AAAF88CF0A03Aull},
    {"full", 5, 0x2AFD33E38D68741Eull},
    {"full", 6, 0xAA793328DBC0C242ull},
    {"half", 0, 0xEE4A0DBB2EA7372Cull},
    {"half", 3, 0xA633D8AFA3CAC1AEull},
    {"half", 5, 0x6D23A5B0B03965B4ull},
    {"half", 6, 0x584E1521E7BF02A6ull},
    {"four", 0, 0x92743A50AFF2C0E4ull},
    {"four", 3, 0x20D28C142CE7056Aull},
    {"four", 5, 0x76DB86A23E26DD76ull},
    {"four", 6, 0x0DCBEEE29BD79630ull},
};

uint64_t hash_of(const std::string& file, const std::string& mode, int flip, int threads) {
    omp_set_num_threads(threads);
    const auto lr = std::make_unique<LibRaw>();
    CHECK(lr->open_file(file.c_str()) == 0);
    auto& p = lr->imgdata.params;
    p.use_camera_wb = 1;
    p.user_flip = flip;
    const bool full = mode == "full";
    if (full) {   // decode_as_shot's settings
        p.output_color = 6;
        p.output_bps = 16;
        p.no_auto_bright = 1;
        p.gamm[0] = p.gamm[1] = 1.0;
    } else {   // decode_half's; "four": the two greens stay apart
        p.half_size = 1;
        p.four_color_rgb = mode == "four";
        p.output_bps = 8;
        p.gamm[0] = 1.0 / 2.4;
        p.gamm[1] = 12.92;
    }
    CHECK(lr->unpack() == 0);
    CHECK(lr->dcraw_process() == 0);
    int w = 0, h = 0, colors = 0, bps = 0;
    lr->get_mem_image_format(&w, &h, &colors, &bps);
    std::vector<uint8_t> out(size_t(w) * h * colors * (bps / 8));
    CHECK(lr->copy_mem_image(out.data(), w * colors * (bps / 8), full ? 0 : 1) == 0);
    uint64_t x = 1469598103934665603ull ^ uint64_t(w);
    for (const uint8_t b : out) x = (x ^ b) * 1099511628211ull;
    return x;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string file = std::string(argv[1]) + "/" + kFile;
    if (argc > 2) {
        for (const char* mode : {"full", "half", "four"})
            for (const int flip : {0, 3, 5, 6})
                std::printf("    {\"%s\", %d, 0x%016llXull},\n", mode, flip, static_cast<unsigned long long>(hash_of(file, mode, flip, 24)));
        return check_result();
    }
    CHECK(std::size(kTable) == 12);
    for (const Row& r : kTable)
        for (const int threads : {1, 3, 24}) {
            const bool same = hash_of(file, r.mode, r.flip, threads) == r.hash;
            if (!same) std::printf("%s flip %d threads %d differs\n", r.mode, r.flip, threads);
            CHECK(same);
        }
    return check_result();
}
