// test_stage <stage> <case_dir>: one GPU stage (Pipeline::run_stage) against the spektrafilm taps of
// tools/oracle/dump_taps.py, with the case's pixel.json pixel size when the folder has one and, for develop,
// spektrafilm's recorded grain counts (grain_counts.npy, injected instead of the Philox draws) when it has those, for
// scan its recorded glare field (glare_field.npy).
// `test_stage compress <case_dir> --gamut cam16_classic`: the output gamut stage in cam16_classic against the folder's
// rgb_compressed_classic.npy (P10-R2, P10-R22); without --gamut the stage runs in the default oklch.
// Prints the max |d|, its (y, x, c) and both values for the stage output and each of the stage's sub-taps; fails
// above the stage's tolerance, a sub-tap above 3e-5 of its tap's max |ref| (develop's dir_corr, dir_corr_blur,
// cmy_pre_grain, and with the grain on grain_pre_usm and grain_usm when the folder has their .npy: above an absolute
// 3e-5), on a missing sub-tap, on any non-finite output, or on a Vulkan validation error.
// A BW case (P13-R8): a one-channel tap (H x W x 1: raw_*, log_e_film, cmy_*, dir_corr*, grain_*) goes into the stage
// repeated in the three lanes; a one-channel reference is compared with lane 0, and lanes 1 and 2 must equal lane 0 bit
// for bit (P13-R2). Its grain counts (H x W x 3 x 1) are repeated in the lanes the same way.
#include "check.hpp"
#include "grain_counts.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct StageTaps {
    std::string in, out;
    double tol;   // research G.3 E8 float32 max x ~10 (plan 2 Task 7)
    std::vector<std::string> sub;   // sub-taps of the stage (research B.1), in pipeline order; each within 3e-5 of its max |ref|
    std::vector<std::string> sub_abs = {};   // sub-taps (after those of sub) within an absolute 3e-5
    double sub_rel = 3e-5;   // tolerance of the sub-taps of `sub`, times their max |ref|
};

StageTaps stage_taps(otaru::Stage st, bool scan_film) {
    using otaru::Stage;
    switch (st) {
        case Stage::Expose:
            return {"rgb_pre", "log_e_film", 5e-5,
                    {"raw_film", "raw_boost", "raw_mist", "raw_lens", "raw_scatter", "raw_halation"}};
        case Stage::Develop:   // cmy_film with grain: research E.3 6.8e-6 x 10
            return {"log_e_film", "cmy_film", 7e-5, {}, {"dir_corr", "dir_corr_blur", "cmy_pre_grain"}};
        case Stage::PrintExpose: return {"cmy_film", "log_e_print", 5e-5, {"raw_print", "raw_print_mist"}};
        case Stage::PrintDevelop: return {"log_e_print", "cmy_print", 1.5e-4, {}};
        case Stage::Scan:   // XYZ sub-taps: research E.3 1e-7 x 10 of their max |ref|
            return {scan_film ? "cmy_film" : "cmy_print", "rgb_lin", 2e-5, {"xyz_pre_glare", "xyz_glare"}, {}, 1e-6};
        case Stage::Compress: return {"rgb_lin", "rgb_compressed", 3e-4, {}};
        case Stage::Encode: return {"rgb_compressed", "rgb_out", 1e-4, {}, {"rgb_scan_blur", "rgb_unsharp"}};
    }
    throw std::logic_error("unknown stage");
}

// An H x W x 1 tap (a BW film or print) repeated in OTARU's three lanes; an H x W x 3 tap as it is.
std::vector<float> lanes3(const otaru::NdArray& a) {
    const size_t nc = a.shape.back();
    std::vector<float> out(a.size() / nc * 3);
    for (size_t i = 0; i < out.size(); ++i) out[i] = float(a.data[i / 3 * nc + (nc == 3 ? i % 3 : 0)]);
    return out;
}

// Prints the max |d| of out (three lanes) against ref and checks it against tol (absolute), and that out is finite.
// A one-channel ref is compared with lane 0, and lanes 1 and 2 must equal lane 0 bit for bit.
void compare(const std::string& label, const std::vector<float>& out, const otaru::NdArray& ref, int w, double tol) {
    const size_t nc = ref.shape.back();
    CHECK(nc == 3 || nc == 1);
    CHECK_EQ(out.size(), ref.size() / nc * 3);
    if ((nc != 3 && nc != 1) || out.size() != ref.size() / nc * 3) return;
    double worst = -1;
    size_t at = 0, nonfinite = 0;
    for (size_t k = 0; k < ref.size(); ++k) {
        const float o = out[k / nc * 3 + k % nc];
        if (!std::isfinite(o)) ++nonfinite;
        const double d = std::abs(double(o) - ref.data[k]);
        if (!std::isnan(worst) && !(d <= worst)) {   // a NaN difference sticks as the worst
            worst = d;
            at = k;
        }
    }
    const size_t c = at % nc, x = at / nc % size_t(w), y = at / nc / size_t(w);
    std::printf("%s: max |d| = %.3e at (y, x, c) = (%zu, %zu, %zu) ours %.9g oracle %.17g (tol %.3e); non-finite "
                "outputs %zu\n",
                label.c_str(), worst, y, x, c, double(out[at / nc * 3 + at % nc]), ref.data[at], tol, nonfinite);
    CHECK_EQ(nonfinite, size_t(0));
    CHECK(worst <= tol);
    if (nc == 1) {   // P13-R2: the three lanes of a BW tap are one value
        size_t differ = 0;
        for (size_t p = 0; p < ref.size(); ++p) {
            const uint32_t l0 = std::bit_cast<uint32_t>(out[3 * p]);
            differ += l0 != std::bit_cast<uint32_t>(out[3 * p + 1]) || l0 != std::bit_cast<uint32_t>(out[3 * p + 2]);
        }
        std::printf("%s: lanes 1 and 2 == lane 0 bit for bit: %zu pixels differ\n", label.c_str(), differ);
        CHECK_EQ(differ, size_t(0));
    }
}

}  // namespace

int main(int argc, char** argv) {
    const bool classic = argc == 5 && std::string(argv[1]) == "compress" && std::string(argv[3]) == "--gamut" &&
                         std::string(argv[4]) == "cam16_classic";
    if (argc != 3 && !classic) {
        std::cerr << "usage: test_stage <stage> <case_dir> | test_stage compress <case_dir> --gamut cam16_classic\n";
        return 1;
    }
    const otaru::Stage st = otaru::stage_from_name(argv[1]);
    const fs::path dir = argv[2];
    const auto u8 = dir.filename().u8string();
    const std::string name(u8.begin(), u8.end());
    const auto settings = otaru::load_render_settings(dir / "settings.json");
    StageTaps t = stage_taps(st, settings.scan_film);
    if (classic) t.out = "rgb_compressed_classic";   // 28bf883's cam16ucs with 3bb2c2d's defaults (P10-R22, F4)
    const auto in = otaru::read_npy(dir / (t.in + ".npy"));
    const auto ref = otaru::read_npy(dir / (t.out + ".npy"));
    const auto channels_ok = [](const otaru::NdArray& a) {
        return a.shape.size() == 3 && (a.shape[2] == 3 || a.shape[2] == 1);
    };
    CHECK(channels_ok(in) && channels_ok(ref) && ref.shape[0] == in.shape[0] && ref.shape[1] == in.shape[1]);
    if (check_result() != 0) return check_result();
    const int h = int(in.shape[0]), w = int(in.shape[1]);
    const std::vector<float> in32 = lanes3(in);
    double px = 0;   // 0: the pipeline's own pixel size of the image
    if (fs::exists(dir / "pixel.json")) {
        std::ifstream f(dir / "pixel.json");
        px = nlohmann::json::parse(f).at("pixel_size_um").get<double>();
    }
    otaru::StochasticInjection inject;
    if (st == otaru::Stage::Develop && fs::exists(dir / "grain_counts.npy")) {   // uint16 H x W x 3 x C [y, x, l, c]
        inject.grain_counts = read_grain_counts(dir / "grain_counts.npy", in.shape[0], in.shape[1]);
        CHECK(!inject.grain_counts.empty());
    }
    if (st == otaru::Stage::Scan && fs::exists(dir / "glare_field.npy")) {   // float64 H x W, the lognormal field
        const auto g = otaru::read_npy(dir / "glare_field.npy");
        CHECK(g.shape == std::vector<size_t>({in.shape[0], in.shape[1]}));
        inject.glare_field.assign(g.data.begin(), g.data.end());
    }

    {
        otaru::gpu::Context ctx(true);
        {   // pipeline and its buffers are destroyed before the validation check
            const auto baked = otaru::load_baked(otaru::data_root());
            otaru::Pipeline pipe(ctx, baked);
            pipe.configure(settings);
            if (classic) pipe.set_output_gamut(otaru::OutputGamut::Cam16Classic);
            std::map<std::string, std::vector<float>> sub;
            const std::vector<float> out = pipe.run_stage(st, in32, w, h, px, &sub, &inject);
            const std::string head = name + " " + argv[1] + (classic ? " cam16_classic" : "") + " (" +
                                     std::to_string(w) + "x" + std::to_string(h) + ")" +
                                     (inject.grain_counts.empty() ? "" : " [grain counts injected]") +
                                     (inject.glare_field.empty() ? "" : " [glare field injected]");
            compare(head + " " + t.in + " -> " + t.out, out, ref, w, t.tol);
            if (st == otaru::Stage::Encode)   // the unsharp mask leaves negative values next to lights (research B.8)
                std::printf("%s: python rgb_out negative values %td\n", head.c_str(),
                            std::count_if(ref.data.begin(), ref.data.end(), [](double v) { return v < 0; }));
            std::vector<std::pair<std::string, bool>> subs;   // name, absolute tolerance
            for (const std::string& s : t.sub) subs.emplace_back(s, false);
            for (const std::string& s : t.sub_abs) subs.emplace_back(s, true);
            if (st == otaru::Stage::Develop)   // the grain's sub-taps (plan 10 task 6), asked only when the folder has them
                for (const char* s : {"grain_pre_usm", "grain_usm"}) {
                    if (fs::exists(dir / (std::string(s) + ".npy"))) subs.emplace_back(s, true);
                    else sub.erase(s);
                }
            for (const auto& [s, absolute] : subs) {
                const auto it = sub.find(s);
                CHECK(it != sub.end());
                if (it == sub.end()) {
                    std::printf("%s sub-tap %s: missing\n", head.c_str(), s.c_str());
                    continue;
                }
                const auto sref = otaru::read_npy(dir / (s + ".npy"));
                double peak = 0;
                for (double v : sref.data) peak = std::max(peak, std::abs(v));
                compare(head + " sub-tap " + s, it->second, sref, w, absolute ? 3e-5 : t.sub_rel * peak);
            }
            CHECK_EQ(sub.size(), subs.size());
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    }
    return check_result();
}
