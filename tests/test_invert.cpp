// test_invert (plan 29 task 4): the Paper "Invert" of a scanned negative (InvertConstants, scan_b.comp).
// invert_off_same: Invert off, on a print, or on a slide changes nothing (precompute_invert off, the same bits); the Scan stage on
//   the GPU is the CPU scan_rgb with Invert off and k ((rgb / base)^-g - 1) of it with Invert on.
// invert_neutral_base: the film base (cmy 0) comes out 0 in every channel on the GPU; a black photo renders black, a grey photo grey
//   (no orange base).
// invert_monotonic: a grey ramp renders brighter step by step in every channel.
// invert_all_stocks: every bundled negative in every baked output space: precompute_invert on, finite positive constants, the film's
//   0.184 grey 0.184 in every channel.
// slide_not_inverted: a slide scanned with invert set renders the bits of invert unset.
// --design <folder> <photo>: only writes 4_invert_negative.png (Portra 400 scanned, as before) and 4_invert_on.png (the Paper Invert) of
// the photo with the engine's defaults (auto exposure on) to the folder, for the design review.
// Oracle-free.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/precompute/printing.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/profile.hpp"
#include "engine/settings.hpp"
#include "export/png.hpp"
#include "raw/raw_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 64, kH = 8;

RenderSettings plain(const char* film, bool scan, bool invert) {
    RenderSettings s;
    s.film = film;
    s.scan_film = scan;
    s.invert = invert;
    s.auto_exposure = false;
    s.spatial_effects = false;
    s.stochastic_effects = false;
    s.grain_active = false;
    s.glare_active = false;
    s.halation_active = false;
    return s;
}

InvertConstants cpu_invert(const Baked& baked, const RenderSettings& s, ScanConstants* scan = nullptr) {
    const Digested d = digest(s, data_dir());
    const FilmingConstants f = precompute_filming(d, baked);
    ScanConstants sc = precompute_scanning(d, baked);
    const InvertConstants inv = precompute_invert(d, sc, precompute_develop(d), midgrey_raw(baked, f, 0.184));
    if (scan) *scan = sc;
    return inv;
}

Vec3 apply(const InvertConstants& inv, Vec3 rgb) {   // scan_b.comp's formula in double
    if (!inv.on) return rgb;
    for (size_t c = 0; c < 3; ++c) rgb[c] = inv.k[c] * (std::pow(std::max(rgb[c] / inv.base[c], inv.tmin[c]), -inv.g[c]) - 1);
    return rgb;
}

// The developed cmy of a uniform patch at raw (as precompute_invert's greys)
Vec3 developed(const DevelopConstants& dev, Vec3 raw) {
    Vec3 cmy;
    for (size_t c = 0; c < 3; ++c) {
        std::vector<double> col(dev.log_exposure.size());
        for (size_t i = 0; i < col.size(); ++i) col[i] = dev.dcn.at(i, c);
        cmy[c] = np_interp({std::log10(raw[c])}, dev.log_exposure.data, col)[0];
    }
    return cmy;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        gpu::Context ctx(true);
        const Baked baked = load_baked(data_root());
        if (argc == 4 && std::string(argv[1]) == "--design") {
            const raw::LinearImage img = raw::decode_as_shot(argv[3]);
            const std::vector<float> in = raw::aces_floats(img);
            for (bool invert : {false, true}) {
                RenderSettings s;
                s.scan_film = true;
                s.invert = invert;
                Pipeline p(ctx, baked);
                p.configure(s);
                const auto out = p.render(in, img.width, img.height, false, 0, nullptr, Vec2{img.as_shot_xy[0], img.as_shot_xy[1]}).rgb_out;
                const std::filesystem::path f = std::filesystem::path(argv[2]) / (invert ? "4_invert_on.png" : "4_invert_negative.png");
                write_png8(f, out, img.width, img.height);
                std::printf("wrote %s (%dx%d)\n", f.string().c_str(), img.width, img.height);
            }
            return 0;
        }
        const auto render = [&](const RenderSettings& s, const std::vector<float>& in) {
            Pipeline p(ctx, baked);
            p.configure(s);
            return p.render(in, kW, kH).rgb_out;
        };
        const std::vector<float> img = scene(kW, kH);

        std::printf("invert_off_same\n");
        {
            // a print and a slide with invert set: Invert stays off, the same bits as invert unset
            for (const auto& [film, scan] : {std::pair{"kodak_portra_400", false}, std::pair{"fujifilm_provia_100f", true}}) {
                CHECK(!cpu_invert(baked, plain(film, scan, true)).on);
                const uint64_t on = fnv1a64(render(plain(film, scan, true), img)), off = fnv1a64(render(plain(film, scan, false), img));
                std::printf("  %s scan %d: invert set %016llx unset %016llx\n", film, int(scan), (unsigned long long)on, (unsigned long long)off);
                CHECK(on == off);
            }
            CHECK(!cpu_invert(baked, plain("kodak_portra_400", true, false)).on);
            CHECK(cpu_invert(baked, plain("kodak_portra_400", true, true)).on);
            // the Scan stage on the GPU against the CPU: cmy from 0 (the base) to 3 in each channel, Invert off and on
            std::vector<float> cmy(size_t(kW) * kH * 3);
            for (size_t i = 0; i < cmy.size() / 3; ++i)
                for (size_t c = 0; c < 3; ++c) cmy[i * 3 + c] = float(3.0 * double(i) / double(cmy.size() / 3 - 1) * (0.9 + 0.1 * double(c)));
            for (bool invert : {false, true}) {
                const RenderSettings s = plain("kodak_portra_400", true, invert);
                ScanConstants sc;
                const InvertConstants inv = cpu_invert(baked, s, &sc);
                Pipeline p(ctx, baked);
                p.configure(s);
                const std::vector<float> gpu = p.run_stage(Stage::Scan, cmy, kW, kH);
                double worst = 0;
                for (size_t i = 0; i < cmy.size() / 3; ++i) {
                    const Vec3 want = apply(inv, scan_rgb(sc, {cmy[i * 3], cmy[i * 3 + 1], cmy[i * 3 + 2]}));
                    for (size_t c = 0; c < 3; ++c)
                        worst = std::max(worst, std::abs(double(gpu[i * 3 + c]) - want[c]) / std::max(std::abs(want[c]), 1e-3));
                }
                std::printf("  Scan stage invert %d: worst relative GPU-CPU %.2e\n", int(invert), worst);
                CHECK(worst <= 2e-3);
            }
        }

        std::printf("invert_neutral_base\n");
        {
            const RenderSettings s = plain("kodak_portra_400", true, true);
            ScanConstants sc;
            const InvertConstants inv = cpu_invert(baked, s, &sc);
            std::printf("  base %.5f %.5f %.5f  g %.4f %.4f %.4f  k %.5f %.5f %.5f  tmin %.3g %.3g %.3g\n", inv.base[0], inv.base[1], inv.base[2],
                        inv.g[0], inv.g[1], inv.g[2], inv.k[0], inv.k[1], inv.k[2], inv.tmin[0], inv.tmin[1], inv.tmin[2]);
            // the base on the GPU (float, its own scan of cmy 0): within 1e-5 of black in every channel
            {
                Pipeline p(ctx, baked);
                p.configure(s);
                const std::vector<float> z = p.run_stage(Stage::Scan, std::vector<float>(size_t(kW) * kH * 3, 0.f), kW, kH);
                double worst = 0;
                for (float v : z) worst = std::max(worst, std::abs(double(v)));
                std::printf("  GPU Scan stage of cmy 0: worst |v| %.2e\n", worst);
                CHECK(worst <= 1e-5);
            }
            // black and grey photos through the whole render: black stays black, grey has no colour cast
            const auto patch = [&](float v) {
                const std::vector<float> out = render(s, std::vector<float>(size_t(kW) * kH * 3, v));
                return Vec3{out[0], out[1], out[2]};
            };
            const Vec3 black = patch(0), grey = patch(0.18f);
            const auto spread = [](Vec3 v) { return std::max({v[0], v[1], v[2]}) - std::min({v[0], v[1], v[2]}); };
            const std::vector<float> neg = render(plain("kodak_portra_400", true, false), std::vector<float>(size_t(kW) * kH * 3, 0.18f));
            const Vec3 neg_grey{neg[0], neg[1], neg[2]};
            std::printf("  black %.4f %.4f %.4f  grey %.4f %.4f %.4f (spread %.4f)  negative scan grey %.4f %.4f %.4f (spread %.4f)\n", black[0],
                        black[1], black[2], grey[0], grey[1], grey[2], spread(grey), neg_grey[0], neg_grey[1], neg_grey[2], spread(neg_grey));
            for (double v : black) CHECK(v <= 0.02);
            CHECK(spread(grey) <= 0.05 && spread(grey) < spread(neg_grey));
            CHECK(grey[1] > 0.2 && grey[1] < 0.8);
        }

        std::printf("invert_monotonic\n");
        {
            std::vector<float> ramp(size_t(kW) * kH * 3);   // 0.18 * 2^-7 .. 0.18 * 2^5 across, the same in each row
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                    for (int c = 0; c < 3; ++c) ramp[(size_t(y) * kW + x) * 3 + c] = float(0.18 * std::exp2(-7.0 + 12.0 * x / (kW - 1)));
            const RenderSettings s = plain("kodak_portra_400", true, true);
            const std::vector<float> out = render(s, ramp);
            // below the output's white: the inverted highlights go past 1 into the output's compression, which moves them down by up to
            // 1.4e-4 near 1.0 (measured; under half an 8-bit step); the print stays below 1 on this ramp
            int bad = 0;
            for (int x = 1; x < kW; ++x)
                for (int c = 0; c < 3; ++c)
                    if (out[size_t(x - 1) * 3 + c] < 0.999f && out[size_t(x) * 3 + c] < out[size_t(x - 1) * 3 + c] - 1e-6f) {
                        std::printf("  down at x %d channel %d: %.6f -> %.6f\n", x, c, out[size_t(x - 1) * 3 + c], out[size_t(x) * 3 + c]);
                        ++bad;
                    }
            std::printf("  first %.4f %.4f %.4f  last %.4f %.4f %.4f  steps down below white %d\n", out[0], out[1], out[2], out[(kW - 1) * 3],
                        out[(kW - 1) * 3 + 1], out[(kW - 1) * 3 + 2], bad);
            CHECK(bad == 0 && out[(kW - 1) * 3 + 1] > out[1] + 0.5f);
            {   // the same count above white on the print (no Invert), for the record
                const std::vector<float> pr = render(plain("kodak_portra_400", false, false), ramp);
                int above = 0;
                for (int x = 1; x < kW; ++x)
                    for (int c = 0; c < 3; ++c) above += pr[size_t(x) * 3 + c] < pr[size_t(x - 1) * 3 + c] - 1e-6f;
                std::printf("  print ramp: last %.6f %.6f %.6f, steps down anywhere %d\n", pr[(kW - 1) * 3], pr[(kW - 1) * 3 + 1], pr[(kW - 1) * 3 + 2], above);
            }
            // the Scan stage itself: denser film (cmy 0 .. 2, the same in each channel) is brighter in every channel, no white limit
            // (past the film's D-max a channel stays at scan_b's floor tmin, far above white)
            std::vector<float> cmy(size_t(kW) * kH * 3);
            for (size_t i = 0; i < cmy.size(); ++i) cmy[i] = float(2.0 * double(i / 3 % kW) / (kW - 1));
            Pipeline p(ctx, baked);
            p.configure(s);
            const std::vector<float> sc = p.run_stage(Stage::Scan, cmy, kW, kH);
            const InvertConstants inv = cpu_invert(baked, s);
            int down = 0, flat = 0;   // strictly up, but flat at the floor k(tmin^-g - 1) (fix round 1, Minor 7)
            for (int x = 1; x < kW; ++x)
                for (int c = 0; c < 3; ++c) {
                    const double floor_out = inv.k[c] * (std::pow(inv.tmin[c], -inv.g[c]) - 1);
                    const float a = sc[size_t(x - 1) * 3 + c], b = sc[size_t(x) * 3 + c];
                    if (a == b && std::abs(b - floor_out) <= 1e-4 * floor_out) {
                        ++flat;
                        continue;
                    }
                    if (b <= a) {
                        std::printf("  not up at x %d channel %d: %.6g -> %.6g\n", x, c, sc[size_t(x - 1) * 3 + c], sc[size_t(x) * 3 + c]);
                        ++down;
                    }
                }
            std::printf("  Scan stage cmy 0..2: first %.5f  last %.3f %.3f %.3f  steps not up %d, flat at the D-max floor %d\n", sc[0], sc[(kW - 1) * 3],
                        sc[(kW - 1) * 3 + 1], sc[(kW - 1) * 3 + 2], down, flat);
            CHECK(down == 0);
        }

        std::printf("invert_all_stocks\n");   // fix round 1: every bundled negative in every baked output space (CPU only)
        {
            int films = 0, cases = 0, bad = 0, floor_fallback = 0;
            double worst_grey = 0;
            for (const ListedProfile& l : list_all_profiles(data_dir())) {
                const Profile prof = load_profile(l.dir, l.stock);
                if (prof.info.stage == "printing" || prof.info.type == "positive") continue;
                ++films;
                for (const auto& [space, tables] : baked.outputs) {
                    ++cases;
                    RenderSettings s = plain(l.stock.c_str(), true, true);
                    s.output_space = space;
                    try {
                        const Digested d = digest(s, data_dir());
                        const FilmingConstants f = precompute_filming(d, baked);
                        const ScanConstants sc = precompute_scanning(d, baked);
                        const DevelopConstants dev = precompute_develop(d);
                        const Vec3 raw = midgrey_raw(baked, f, 0.184);
                        const InvertConstants inv = precompute_invert(d, sc, dev, raw);
                        const double mean = (raw[0] + raw[1] + raw[2]) / 3;
                        const Vec3 grey = apply(inv, scan_rgb(sc, developed(dev, {raw[0] / mean, raw[1] / mean, raw[2] / mean})));
                        bool ok = inv.on;
                        for (size_t c = 0; c < 3; ++c) {
                            ok = ok && std::isfinite(inv.base[c]) && inv.base[c] > 0 && std::isfinite(inv.g[c]) && inv.g[c] > 0 &&
                                 std::isfinite(inv.k[c]) && inv.k[c] > 0 && std::isfinite(inv.tmin[c]) && inv.tmin[c] > 0 && inv.tmin[c] < 1;
                            worst_grey = std::max(worst_grey, std::abs(grey[c] - 0.184));
                            ok = ok && std::abs(grey[c] - 0.184) <= 1e-9;
                            floor_fallback += inv.tmin[c] == 1e-4;
                        }
                        if (!ok) {
                            ++bad;
                            std::printf("  BAD %s %s: base %g %g %g g %g %g %g k %g %g %g tmin %g %g %g grey %.9f %.9f %.9f\n", l.stock.c_str(),
                                        space.c_str(), inv.base[0], inv.base[1], inv.base[2], inv.g[0], inv.g[1], inv.g[2], inv.k[0], inv.k[1],
                                        inv.k[2], inv.tmin[0], inv.tmin[1], inv.tmin[2], grey[0], grey[1], grey[2]);
                        }
                    } catch (const std::exception& e) {
                        ++bad;
                        std::printf("  THROW %s %s: %s\n", l.stock.c_str(), space.c_str(), e.what());
                    }
                }
            }
            std::printf("  %d negative films x %zu output spaces = %d cases, bad %d, worst |grey - 0.184| %.2e, channels at the 1e-4 floor %d\n",
                        films, baked.outputs.size(), cases, bad, worst_grey, floor_fallback);
            CHECK(films > 50 && bad == 0);
        }

        std::printf("slide_not_inverted\n");
        {
            const std::vector<float> a = render(plain("fujifilm_provia_100f", true, true), img), b = render(plain("fujifilm_provia_100f", true, false), img);
            CHECK(fnv1a64(a) == fnv1a64(b));
            CHECK(fnv1a64(render(plain("kodak_portra_400", true, true), img)) != fnv1a64(render(plain("kodak_portra_400", true, false), img)));
        }
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << std::endl;
        return 1;
    }
    return check_result();
}
