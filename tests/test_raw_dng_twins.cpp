// raw_dng_twins (plan 17 task 1): synthetic DNGs made by tools/oracle/make_test_dng.py from a CC0 Sony ARW.
//  - a deflate DNG (32-bit float, TIFF predictor 3: the one deflate form LibRaw 0.22.0 opens) decodes bit-for-bit like its
//    uncompressed float twin (LibRaw with zlib); an integer deflate DNG is refused with a RawError, not opened,
//  - a lossy-JPEG DNG decodes within the JPEG's own error of its uncompressed twin (LibRaw with libjpeg),
//  - a RAW with no embedded JPEG has no preview, and its thumbnail is LibRaw's half-size decode (P17-R9),
//  - plan 20 task 2: linear_opcodes*.dng's OpcodeList3 is read back into the file's LensProfile, its centre turned upright; the
//    Sony-made twin (Make "SONY", no Sony entries) reads it too (task 2 review).
// argv: <folder with cfa_plain.dng, cfa_deflate_int.dng, cfa_float.dng, cfa_deflate.dng, linear_jpeg.dng, linear_plain.dng,
//        linear_opcodes.dng, linear_opcodes_rot.dng, linear_opcodes_sony.dng, linear_opcodes2.dng>
#include "check.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace otaru::raw;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_raw_dng_twins <twins dir>\n");
        return 2;
    }
    const fs::path dir = argv[1];

    const LinearImage plain = decode_as_shot(dir / "cfa_plain.dng");
    CHECK(plain.width == 1024 && plain.height == 768);
    const LinearImage flt = decode_as_shot(dir / "cfa_float.dng");
    const LinearImage deflated = decode_as_shot(dir / "cfa_deflate.dng");
    CHECK(flt.width == 1024 && flt.height == 768);
    CHECK(deflated.width == flt.width && deflated.height == flt.height);
    const std::vector<float> fltf = aces_floats(flt), deflatedf = aces_floats(deflated);
    CHECK(deflatedf.size() == fltf.size() &&
          std::memcmp(deflatedf.data(), fltf.data(), fltf.size() * sizeof(float)) == 0);
    CHECK(deflated.as_shot_xy == flt.as_shot_xy);
    bool int_refused = false;
    try {
        decode_as_shot(dir / "cfa_deflate_int.dng");
    } catch (const RawError&) {
        int_refused = true;
    }
    CHECK(int_refused);

    const LinearImage lossy = decode_as_shot(dir / "linear_jpeg.dng");
    const LinearImage lossless = decode_as_shot(dir / "linear_plain.dng");
    CHECK(lossy.width == 512 && lossy.height == 384 && lossy.width == lossless.width && lossy.height == lossless.height);
    const std::vector<float> lossyf = aces_floats(lossy), losslessf = aces_floats(lossless);
    CHECK(lossyf.size() == losslessf.size());
    if (lossyf.size() == losslessf.size()) {
        double max_d = 0, sum = 0;
        for (size_t i = 0; i < lossyf.size(); ++i) {
            const double d = std::abs(double(lossyf[i]) - double(losslessf[i]));
            max_d = std::max(max_d, d);
            sum += d;
        }
        const double mean = sum / double(lossyf.size());
        std::printf("linear_jpeg vs linear_plain: max |d| = %.6f, mean |d| = %.3e\n", max_d, mean);
        CHECK(max_d <= 0.004);
        CHECK(mean <= 1e-4);
    }

    bool threw = false;
    try {
        read_preview(dir / "cfa_plain.dng");
    } catch (const RawError& e) {
        std::printf("read_preview: %s\n", e.what());
        threw = std::string(e.what()).find("no JPEG thumbnail") != std::string::npos;
    }
    CHECK(threw);

    const Preview t = read_thumbnail(dir / "cfa_plain.dng", 404);
    CHECK(std::max(t.width, t.height) == 404);
    CHECK(std::abs(t.width * 768 - t.height * 1024) <= 1024);   // 1024:768 within 1 px
    CHECK(t.flip == 0 && t.bgra.size() == size_t(t.width) * t.height * 4);
    double mean[3] = {0, 0, 0};
    for (size_t i = 0, n = size_t(t.width) * t.height; i < n; ++i)
        for (int c = 0; c < 3; ++c) mean[c] += t.bgra[i * 4 + c];
    for (double& m : mean) m /= double(size_t(t.width) * t.height);
    std::printf("thumbnail %dx%d, mean B G R = %.1f %.1f %.1f\n", t.width, t.height, mean[0], mean[1], mean[2]);
    CHECK(mean[0] > 10 && mean[1] > 10 && mean[2] > 10);

    // Plan 20 task 2 (P20-R3, P20-R5): linear_opcodes.dng's OpcodeList3 (make_test_dng.py's WARP_PLANES, VIGNETTE_K, CX, CY) read back;
    // the other twins have none
    const auto poly = [](double kr0, double r) { return kr0 - 0.03 * r * r; };
    const auto check_opcodes = [&](const std::shared_ptr<const otaru::LensProfile>& p, double ux, double uy, const char* what) {
        CHECK(p && p->distortion && p->red && p->blue && p->vignetting);
        if (!(p && p->distortion && p->red && p->blue && p->vignetting)) return;
        CHECK(p->source == otaru::LensSource::DngOpcodes);
        CHECK(p->gain_at_source);   // FixVignetteRadial comes first
        CHECK_NEAR(p->centre[0], ux, 1e-12);
        CHECK_NEAR(p->centre[1], uy, 1e-12);
        double worst = 0;
        for (double r : p->distortion->r) {
            worst = std::max(worst, std::abs(p->distortion->at(r) - poly(1.0, r)));
            worst = std::max(worst, std::abs(p->red->at(r) - poly(1.0004, r) / poly(1.0, r)));
            worst = std::max(worst, std::abs(p->blue->at(r) - poly(0.9996, r) / poly(1.0, r)));
            worst = std::max(worst, std::abs(p->vignetting->at(r) - (1 + 0.3 * r * r)));
        }
        std::printf("%s: centre %.6f %.6f, max |read - written model| at the knots = %.3e\n", what, p->centre[0], p->centre[1], worst);
        CHECK(worst <= 1e-12);
    };
    const LensFileInfo op = read_lens(dir / "linear_opcodes.dng");
    check_opcodes(op.profile, 0.48, 0.52, "linear_opcodes.dng");
    CHECK(!op.tangential);
    const LensFileInfo rot = read_lens(dir / "linear_opcodes_rot.dng");
    check_opcodes(rot.profile, 1 - 0.52, 0.48, "linear_opcodes_rot.dng");   // flip 6: (1 - cy, cx)
    CHECK(read_info(dir / "linear_opcodes_rot.dng").flip == 6);
    const LinearImage opd = decode_as_shot(dir / "linear_opcodes.dng");
    CHECK(opd.lens && op.profile && *opd.lens == *op.profile);
    // reading only: the pixels are linear_plain.dng's
    CHECK(opd.width == lossless.width && opd.height == lossless.height && opd.codes == lossless.codes);
    const LinearImage rotd = decode_as_shot(dir / "linear_opcodes_rot.dng");
    CHECK(rotd.lens && rot.profile && *rotd.lens == *rot.profile);
    // plan 20 task 2 review: a Sony-made DNG (Make "SONY", no Sony entries) still reads its OpcodeList3
    const LensFileInfo sony = read_lens(dir / "linear_opcodes_sony.dng");
    check_opcodes(sony.profile, 0.48, 0.52, "linear_opcodes_sony.dng");
    const LinearImage sonyd = decode_as_shot(dir / "linear_opcodes_sony.dng");
    CHECK(sonyd.lens && sony.profile && *sonyd.lens == *sony.profile);
    // plan 20b (P20b-R7) dng_list2_vignette: linear_opcodes2.dng's OpcodeList2 (make_test_dng.py's VIGNETTE2_K at CX2, CY2, then a
    // GainMap; no List 3): the vignetting alone, at the source radius; the GainMap is reported, not applied. The file has no ActiveArea
    // and no DefaultCrop, so List 2's frame is List 3's and the decode's (LibRaw does not crop to DefaultCrop): the centre is not moved.
    const LensFileInfo op2 = read_lens(dir / "linear_opcodes2.dng");
    CHECK(op2.profile && op2.profile->vignetting && !op2.profile->distortion && !op2.profile->red && !op2.profile->blue);
    if (op2.profile && op2.profile->vignetting) {
        CHECK(op2.profile->source == otaru::LensSource::DngOpcodes && op2.profile->gain_at_source);
        CHECK_NEAR(op2.profile->centre[0], 0.47, 1e-12);
        CHECK_NEAR(op2.profile->centre[1], 0.51, 1e-12);
        double worst = 0;
        for (double r : op2.profile->vignetting->r)
            worst = std::max(worst, std::abs(op2.profile->vignetting->at(r) - (1 + 0.2 * r * r + 0.05 * r * r * r * r)));
        std::printf("linear_opcodes2.dng: max |read - written gain| at the knots = %.3e\n", worst);
        CHECK(worst <= 1e-12);
    }
    CHECK((op2.ignored == std::vector<std::string>{"list 2 id 9 (GainMap)"}));
    const LinearImage op2d = decode_as_shot(dir / "linear_opcodes2.dng");
    CHECK(op2d.lens && op2.profile && *op2d.lens == *op2.profile && op2d.codes == lossless.codes);
    CHECK(op.ignored.empty());   // linear_opcodes.dng (List 3) as in plan 20: nothing ignored
    for (const char* f : {"cfa_plain.dng", "cfa_float.dng", "cfa_deflate.dng", "linear_jpeg.dng", "linear_plain.dng"})
        CHECK(read_lens(dir / f).profile == nullptr);
    CHECK(plain.lens == nullptr && flt.lens == nullptr && deflated.lens == nullptr && lossy.lens == nullptr && lossless.lens == nullptr);
    return check_result();
}
