// raw_fuji (plan 17 task 4b): the open, thumbnail, header and as-shot checks of raw_samples for the seven public CC0 Fujifilm RAFs
// (raw.pixls.us, read-only, tests only, never in the repo): X-T1 uncompressed, X-T2 and X-T4 compressed, X-T4 lossless compressed,
// X-H2S, X-H2 40 MP and GFX 50S (Bayer). Every file is read twice, as a thumbnail worker does.
// argv: <fuji samples dir with manifest.json>
#include "check.hpp"
#include "preview_check.hpp"
#include "raw/raw_decode.hpp"

#include <libraw/libraw.h>
#include <nlohmann/json.hpp>
#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace fs = std::filesystem;
using namespace otaru::raw;

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const fs::path dir = argv[1];
    const ComApartment com;
    std::ifstream mf(dir / "manifest.json");
    const nlohmann::json manifest = nlohmann::json::parse(mf);
    CHECK(manifest.size() == 7);
    for (const auto& entry : manifest) {
        const std::string file = entry.at("file").get<std::string>();
        const fs::path p = dir / fs::path(std::u8string(file.begin(), file.end()));
        // open: read_info and read_header agree, and the make is Fujifilm
        const RawInfo ri = read_info(p);
        const RawHeader h = read_header(p);
        CHECK(ri.make == "Fujifilm" && h.info.make == ri.make && h.info.model == ri.model);
        CHECK(h.info.width == ri.width && h.info.height == ri.height && ri.width > 4000 && ri.height > 3000);
        // thumbnail: 404 on the long side, the RAW's shape within 1 px, opaque, not turned
        const Preview t = read_thumbnail(p, 404);
        const int pw = ri.width, ph = ri.height;
        CHECK(std::max(t.width, t.height) == 404 && t.flip == 0 && t.bgra.size() == size_t(t.width) * t.height * 4);
        CHECK(std::llabs(1LL * t.width * ph - 1LL * t.height * pw) <= std::max(pw, ph));
        bool opaque = true;
        for (size_t i = 3; i < t.bgra.size(); i += 4) opaque = opaque && t.bgra[i] == 255;
        CHECK(opaque);
        // as-shot: the light is finite, and by construction R = G = B through cam_xyz, cam_mul and rgb_cam (as raw_samples does)
        auto lr = std::make_unique<LibRaw>();
        CHECK(lr->open_file(p.c_str()) == LIBRAW_SUCCESS && lr->unpack() == LIBRAW_SUCCESS);
        const auto& c = lr->imgdata.color;
        const auto xy = as_shot_xy(c.cam_xyz, c.cam_mul, c.rgb_cam, c.pre_mul, false);
        CHECK(std::isfinite(xy[0]) && std::isfinite(xy[1]) && xy[1] > 0);
        const double XYZ[3] = {xy[0] / xy[1], 1.0, (1 - xy[0] - xy[1]) / xy[1]};
        double wb[3], rgb[3];
        for (int i = 0; i < 3; ++i)
            wb[i] = (c.cam_xyz[i][0] * XYZ[0] + c.cam_xyz[i][1] * XYZ[1] + c.cam_xyz[i][2] * XYZ[2]) * c.cam_mul[i];
        for (int i = 0; i < 3; ++i) rgb[i] = c.rgb_cam[i][0] * wb[0] + c.rgb_cam[i][1] * wb[1] + c.rgb_cam[i][2] * wb[2];
        const double err = rgb[1] > 0 ? std::max(std::abs(rgb[0] / rgb[1] - 1), std::abs(rgb[2] / rgb[1] - 1)) : INFINITY;
        lr.reset();
        const LinearImage img = decode_as_shot(p);
        CHECK(std::abs(img.as_shot_xy[0] - xy[0]) <= 1e-6 && std::abs(img.as_shot_xy[1] - xy[1]) <= 1e-6);
        std::printf("fuji %s %s %dx%d thumb %dx%d jpeg %dx%d as_shot_xy %.6f,%.6f neutral_err %.3g\n", file.c_str(), ri.model.c_str(), ri.width,
                    ri.height, t.width, t.height, t.jpeg_width, t.jpeg_height, xy[0], xy[1], err);
        CHECK(err <= 1e-6);
    }
    return check_result();
}
