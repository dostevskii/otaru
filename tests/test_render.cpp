// test_render <case_dir> <out.npy>: Pipeline::render of the case's aces_in.npy (the case settings have AE off, so
// ae_ev = 0), with the case's pixel.json pixel size when the folder has one. Fails on any non-finite rgb_out or a
// Vulkan validation error, and writes rgb_out (float32 H x W x 3) for the oracle_compare_* step
// (tools/oracle/compare_rgb.py against the case's rgb_out.npy).
// The case's recorded random draws (grain_counts.npy, glare_field.npy) are injected, so a stochastic case compares
// deterministically.
// Also renders with keep_taps: the taps are named like the case's tap files, rgb_pre = float32(ProPhoto * 2^ev),
// and rgb_out is unchanged; and, where ae.json measured the case's own aces_in (synthetic cases), with auto_exposure
// on, AE off with exposure_ev + ae_ev gives exactly the same negative (every tap through cmy_film; a scan_film case:
// every tap and rgb_out) and, on the print route, another raw_print and an rgb_out at most 2e-3 away (P10-R17).
// test_render --ae <case_dir> (render_ae_<case>, plan 10 task 1): the oracle AE alone, so the render_* fixture and its
// oracle_compare_* do not wait for it: the case's ae.json must have measured its own aces_in, and with auto_exposure on
// ae_ev = ae.json ev (|d| <= 1e-9) and rgb_pre is scaled by 2^ae_ev (relative 1e-7).
#include "check.hpp"
#include "grain_counts.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/npy.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

static std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// max relative |d| of a result's rgb_pre tap against the case's rgb_pre * scale
static double pre_err(const otaru::Pipeline::Result& res, const otaru::NdArray& pre, double scale) {
    const auto it = res.taps.find("rgb_pre");
    if (it == res.taps.end() || it->second.size() != pre.data.size()) return INFINITY;
    double worst = 0;
    for (size_t k = 0; k < pre.data.size(); ++k) {
        const double ref = pre.data[k] * scale;
        worst = std::max(worst, std::abs(it->second[k] - ref) / std::max(std::abs(ref), 1e-30));
    }
    return worst;
}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: test_render <case_dir> <out.npy> | test_render --ae <case_dir>\n";
        return 1;
    }
    const bool ae_only = std::string(argv[1]) == "--ae";
    const fs::path dir = ae_only ? argv[2] : argv[1], out_path = ae_only ? "" : argv[2];
    const std::string name = u8(dir.filename());
    const auto settings = otaru::load_render_settings(dir / "settings.json");
    const auto in = otaru::read_npy(dir / "aces_in.npy");
    CHECK(in.shape.size() == 3 && in.shape[2] == 3);
    if (check_result() != 0) return check_result();
    const int h = int(in.shape[0]), w = int(in.shape[1]);
    const std::vector<float> aces(in.data.begin(), in.data.end());
    otaru::StochasticInjection inject;   // spektrafilm's recorded draws, when the case has any: a deterministic comparison
    if (fs::exists(dir / "grain_counts.npy")) {   // a BW film's one channel repeated in the three lanes (P13-R2)
        inject.grain_counts = read_grain_counts(dir / "grain_counts.npy", size_t(h), size_t(w));
        CHECK(!inject.grain_counts.empty());
    }
    if (fs::exists(dir / "glare_field.npy")) {
        const auto g = otaru::read_npy(dir / "glare_field.npy");
        inject.glare_field.assign(g.data.begin(), g.data.end());
    }
    double px = 0;   // 0: the pipeline's own pixel size of the image
    if (fs::exists(dir / "pixel.json")) {
        std::ifstream f(dir / "pixel.json");
        px = nlohmann::json::parse(f).at("pixel_size_um").get<double>();
    }

    if (ae_only) {   // render_ae_<case>: auto-exposure on must find ae.json's EV and scale rgb_pre by 2^ev
        otaru::gpu::Context ctx(true);
        {
            const auto baked = otaru::load_baked(otaru::data_root());
            otaru::Pipeline pipe(ctx, baked);
            std::ifstream f(dir / "ae.json");
            const auto ae = nlohmann::json::parse(f);
            const auto src = ae.at("source").get<std::string>();
            CHECK(fs::equivalent(fs::path(std::u8string(src.begin(), src.end())), dir / "aces_in.npy"));   // its own input
            auto s_ae = settings;
            s_ae.auto_exposure = true;
            pipe.configure(s_ae);
            const auto a = pipe.render(aces, w, h, true, px, &inject);
            const double ref = ae.at("ev").get<double>();
            const double ea = pre_err(a, otaru::read_npy(dir / "rgb_pre.npy"), std::exp2(ref));
            std::printf("%s: auto_exposure on: ae_ev ours %.17g oracle %.17g |d| = %.3e, rgb_pre max rel |d| = %.3e\n",
                        name.c_str(), a.ae_ev, ref, std::abs(a.ae_ev - ref), ea);
            CHECK(std::abs(a.ae_ev - ref) <= 1e-9);
            CHECK(ea <= 1e-7);
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
        return check_result();
    }

    {
        otaru::gpu::Context ctx(true);
        {   // pipeline and its buffers are destroyed before the validation check
            const auto baked = otaru::load_baked(otaru::data_root());
            otaru::Pipeline pipe(ctx, baked);
            pipe.configure(settings);
            const auto r = pipe.render(aces, w, h, false, px, &inject);
            CHECK_EQ(r.ae_ev, 0.0);
            CHECK(r.taps.empty());
            CHECK_EQ(r.rgb_out.size(), aces.size());
            const auto nonfinite = std::count_if(r.rgb_out.begin(), r.rgb_out.end(), [](float v) { return !std::isfinite(v); });
            std::printf("%s: render %dx%d, non-finite outputs %td -> %s\n", name.c_str(), w, h, nonfinite,
                        u8(out_path).c_str());
            CHECK_EQ(nonfinite, 0);
            fs::create_directories(out_path.parent_path());
            otaru::write_npy(out_path, {size_t(h), size_t(w), 3}, r.rgb_out);

            const auto t = pipe.render(aces, w, h, true, px, &inject);
            std::set<std::string> want, got;
            // Case-folder files that are not engine taps: grain_counts and glare_field are the injected random draws;
            // rgb_compressed_classic (synthetic folders, plan 10 P10-R22) is the cam16_classic reference of the output
            // gamut stage alone, checked only by test_stage compress --gamut, never a render tap.
            const std::set<std::string> not_engine_taps_yet = {"grain_counts", "glare_field", "rgb_compressed_classic"};
            for (const auto& e : fs::directory_iterator(dir))
                if (e.path().extension() == ".npy" && e.path().stem() != "aces_in" && !not_engine_taps_yet.count(u8(e.path().stem())))
                    want.insert(u8(e.path().stem()));
            for (const auto& [k, v] : t.taps) {
                got.insert(k);
                CHECK_EQ(v.size(), aces.size());
            }
            CHECK(got == want);
            CHECK(t.rgb_out == r.rgb_out);
            CHECK(t.taps.count("rgb_out") && t.taps.at("rgb_out") == r.rgb_out);
            const auto pre = otaru::read_npy(dir / "rgb_pre.npy");
            const double e = pre_err(t, pre, 1.0);
            std::printf("%s: keep_taps %zu taps, rgb_pre max rel |d| = %.3e\n", name.c_str(), got.size(), e);
            CHECK(e <= 1e-7);   // float32 rounding of the double ProPhoto value

            // Auto-exposure on (a synthetic case: its ae.json measured its own aces_in). The oracle EV and the rgb_pre
            // scale are render_ae_<case>'s (test_render --ae); here only the fold. Since 28bf883 (P10-R17) AE on also
            // scales the print-balance mid-grey (_midgray_autoexposure_scale, runtime/stages/filming.py:143-170), which
            // AE off does not, so the fold is narrowed (controller ruling 2026-11-20, plan 10 task 8): the negative is
            // the same bits (both compute the gain 2^(ae_ev + exposure_ev) as the same double), the print is not.
            std::ifstream f(dir / "ae.json");
            const auto ae = nlohmann::json::parse(f);
            const auto src = ae.at("source").get<std::string>();
            if (fs::equivalent(fs::path(std::u8string(src.begin(), src.end())), dir / "aces_in.npy")) {
                auto s_ae = settings;
                s_ae.auto_exposure = true;
                pipe.configure(s_ae);
                const auto a = pipe.render(aces, w, h, true, px, &inject);
                std::printf("%s: auto_exposure on: ae_ev ours %.17g\n", name.c_str(), a.ae_ev);

                auto s_fold = settings;
                s_fold.auto_exposure = false;
                s_fold.exposure_ev += a.ae_ev;
                pipe.configure(s_fold);
                const auto fold = pipe.render(aces, w, h, true, px, &inject);
                // 1. Every tap through cmy_film is identical; a scan_film case has no print, so every tap is. The
                // print side (after cmy_film) is listed, so a new tap is compared until it is listed here.
                static const std::set<std::string> print_side = {
                    "raw_print", "raw_print_mist", "log_e_print",   "cmy_print",   "xyz_pre_glare", "xyz_glare",
                    "rgb_lin",   "rgb_compressed", "rgb_scan_blur", "rgb_unsharp", "rgb_out"};
                CHECK(a.taps.count("cmy_film") == 1);
                std::set<std::string> a_names, fold_names;
                for (const auto& [k, v] : a.taps) a_names.insert(k);
                for (const auto& [k, v] : fold.taps) fold_names.insert(k);
                CHECK(a_names == fold_names);
                for (const auto& [k, v] : a.taps) {
                    if (!settings.scan_film && print_side.count(k)) continue;
                    const auto it = fold.taps.find(k);
                    const bool same = it != fold.taps.end() && it->second == v;
                    if (!same) std::printf("%s: AE fold: tap %s differs\n", name.c_str(), k.c_str());
                    CHECK(same);
                }
                // 2. The print route: the mid-grey scale enters the print exposure (f_mid), so raw_print differs (a
                // regression that drops the scale fails); rgb_out differs by at most 2e-3 (not twice: 0 .. 1.2e-3
                // measured). rgb_out alone can stay the same: portra400_endura_stochastic_synth1x7s2's grain negative is
                // so dense (cmy_film 16.9) that its print is paper white (raw_print ~1e-10). A wrong-sign mid-grey EV
                // stays inside 2e-3 (the scale is within ~1e-4 of 1): precompute_print's d_mid_ae (1e-12) catches it.
                double fd = 0;
                for (size_t k = 0; k < std::min(fold.rgb_out.size(), a.rgb_out.size()); ++k)
                    fd = std::max(fd, double(std::abs(fold.rgb_out[k] - a.rgb_out[k])));
                std::printf("%s: AE fold (AE off, exposure_ev + ae_ev): rgb_out max |d| = %.3e\n", name.c_str(), fd);
                if (settings.scan_film) {
                    CHECK(fold.rgb_out == a.rgb_out);
                } else {
                    CHECK(a.taps.count("raw_print") == 1 && fold.taps.count("raw_print") == 1 &&
                          a.taps.at("raw_print") != fold.taps.at("raw_print"));
                    // A camera filter (P13-R4) takes the mid-grey raw far from 1: the scale is then a real exposure
                    // shift of the print balance (filming.py:152-170@28bf883), not ~1e-4, so the 2e-3 bound is for no filter.
                    // The scaled balance itself is precompute_print's d_mid_ae golden.
                    if (settings.camera_filter == "none") CHECK(fd <= 2e-3);
                }
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    }
    return check_result();
}
