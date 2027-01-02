// test_bitexact [--record]: bit-exact guard of plan 5 (P5-R10). Deterministic synthetic scenes are rendered and blurred
// on the GPU; the FNV-1a 64 hash of the float bit patterns must equal the table below (recorded with the plan-4 engine
// before any plan-5 change; same GPU and driver only). --record prints the table instead of checking it.
// Tasks 7, 8 and 9 change results on purpose and re-record the affected rows; every other task keeps them.
// Plan 10: the stage row S/compress_cam16 (today's output gamut stage on gamut_probe, P10-R2, P10-R19) was recorded in
// task 1 before any engine change and never changes (task 7 on: cam16_classic); task 7 adds S/compress_oklch; new rows
// go after the blur rows (kExpected[0] is A/default); task 9 adds A/cam16_classic.
// plan 10 Task 9 re-recorded the render rows (28bf883); S/compress_cam16 is today's (3bb2c2d-era) output gamut stage, kept
// Plan 13: the colour rows are never re-recorded; the BW/ rows go at the end.
// Film-none plan task 2: the film rows are never re-recorded; the N/ (film None) rows go at the end.
// Plan 13b: every row above is never re-recorded; its new BW/ rows go at the end.
// Plan 15 task 4 (P15-R7): every row above is never re-recorded; the M/ rows (the light before the film) go at the end.
// Plan 35: M/border (plan 15 task 5) is gone with the engine's border pass; app/film_border draws borders around a render.
// Plan 23 task 4 (P23-R8, owner-approved): the mist FFT changed (shared memory, transposed); only the three mist rows
// (A/bpm05, A/enl_cinebloom, B/bpm05) were re-recorded, every other row is unchanged.
// Plan 23b (P23b-R6, owner-approved 2026-12-18): the mist spectra as one quadrant; only those three mist rows re-recorded.
// 2026-12-31 (owner-approved, spec item 149): expose.comp is `precise`, one rounding every time; the 22 rows with a film were re-recorded,
// every other row (blurs, stages, film None) is unchanged. The notes beside the rows tell when a row was made or changed before that.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/blur.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace otaru;

constexpr double kPx = 8.223684210526315;   // original pixel size: the IIR path

struct Preset {
    const char* name;
    RenderSettings s;
};

std::vector<Preset> presets() {
    std::vector<Preset> r;
    const auto add = [&](const char* name, auto&& edit) {
        RenderSettings s;
        s.auto_exposure = false;
        s.exposure_ev = 0.0;
        edit(s);
        r.push_back({name, s});
    };
    add("default", [](RenderSettings&) {});
    add("nostoch", [](RenderSettings& s) { s.stochastic_effects = false; });
    add("nospatial", [](RenderSettings& s) { s.spatial_effects = false; });
    add("bpm05", [](RenderSettings& s) { s.mist.active = true; s.mist.family = "black_pro_mist"; s.mist.strength = 0.5; });
    add("enl_cinebloom", [](RenderSettings& s) {
        s.enlarger_mist.active = true;
        s.enlarger_mist.family = "cinebloom";
        s.enlarger_mist.strength = 0.5;
    });
    add("boost", [](RenderSettings& s) { s.boost_ev = 1.0; });
    add("blurs", [](RenderSettings& s) { s.lens_blur_um = 20; s.scanner_lens_blur = 1.5; });
    add("velvia_scan", [](RenderSettings& s) { s.film = "fujifilm_velvia_100"; s.scan_film = true; });
    add("vision3_2383", [](RenderSettings& s) { s.film = "kodak_vision3_500t"; s.print = "kodak_2383"; });
    add("ev_plus", [](RenderSettings& s) { s.exposure_ev = 1.3; });
    return r;
}

using Hashes = std::vector<std::pair<std::string, uint64_t>>;

// A deterministic linear sRGB image for the output gamut stage alone: a hue x chroma x lightness sweep that reaches
// outside the sRGB cube (negative components, values above 1), the same bits every run. Eight lightness bands down the
// image (grey 0.01 * 2^band, 0.01 .. 1.28), in each band the chroma grows 0 .. 1.6 x grey down the rows, the hue turns
// once along x; colour = grey + chroma (cos h, sin h) on the opponent axes (1, -1/2, -1/2), (0, sqrt3/2, -sqrt3/2).
// Column 0 is exact black (0, 0, 0) and column 1 the exact neutral (grey, grey, grey) of the row's band, so the
// stage's guards are pinned too: J' <= EPSILON in the inverse (cam16.glsl:55) and a = b = 0 where t == 0 (:72).
std::vector<float> gamut_probe(int width, int height) {
    std::vector<float> v(size_t(width) * size_t(height) * 3);
    constexpr double kPi = 3.141592653589793, kS = 0.8660254037844386;
    for (int y = 0; y < height; ++y) {
        const double t = 8.0 * (y + 0.5) / height;
        const int band = int(t);
        const double grey = 0.01 * std::exp2(band), chroma = 1.6 * (t - band) * grey;
        for (int x = 0; x < width; ++x) {
            const double hue = 2 * kPi * (x + 0.5) / width;
            const double c = x <= 1 ? 0.0 : chroma, g = x == 0 ? 0.0 : grey;
            const double a = c * std::cos(hue), b = c * std::sin(hue);
            float* q = &v[(size_t(y) * size_t(width) + size_t(x)) * 3];
            q[0] = float(g + a);
            q[1] = float(g - 0.5 * a + kS * b);
            q[2] = float(g - 0.5 * a - kS * b);
        }
    }
    return v;
}

uint64_t render_hash(gpu::Context& ctx, const Baked& baked, const RenderSettings& s, const std::vector<float>& img, int w, int h) {
    Pipeline pipe(ctx, baked);
    pipe.configure(s);
    return fnv1a64(pipe.render(img, w, h, false, kPx).rgb_out);
}

Hashes compute(gpu::Context& ctx) {
    Hashes out;
    const Baked baked = load_baked(data_root());
    const auto ps = presets();
    const std::vector<float> a = scene(1024, 683), b = scene(517, 301);
    for (const auto& p : ps) out.push_back({std::string("A/") + p.name, render_hash(ctx, baked, p.s, a, 1024, 683)});
    for (const auto& p : ps)
        if (std::strcmp(p.name, "default") == 0 || std::strcmp(p.name, "bpm05") == 0)
            out.push_back({std::string("B/") + p.name, render_hash(ctx, baked, p.s, b, 517, 301)});

    // Blur: the scene at two sizes, six Gaussian sigma triples and one exponential.
    const std::pair<int, int> sizes[] = {{4256, 2848}, {1600, 1071}};
    const Vec3 sig[] = {{3.2, 3.2, 3.2}, {7.9, 7.9, 0}, {24.3, 40, 67.3}, {137, 137, 137}, {0.65, 0.65, 0.65}, {2, 0, 5}};
    for (const auto& [w, h] : sizes) {
        const std::vector<float> img = scene(w, h);
        const VkDeviceSize bytes = img.size() * sizeof(float);
        Blur blur(ctx);
        gpu::Buffer stage(ctx, bytes), in(ctx, bytes, gpu::Memory::Device), dst(ctx, bytes, gpu::Memory::Device);
        std::memcpy(stage.data(), img.data(), bytes);
        gpu::copy_buffer(ctx, stage, in, bytes);
        const auto run = [&](const std::string& name, auto&& f) {
            f();
            gpu::copy_buffer(ctx, dst, stage, bytes);
            const auto* p = static_cast<const float*>(stage.data());
            out.push_back({"blur " + std::to_string(w) + "x" + std::to_string(h) + " " + name, fnv1a64({p, img.size()})});
        };
        for (const Vec3& s : sig) {
            char n[96];
            std::snprintf(n, sizeof n, "gauss {%g,%g,%g}", s[0], s[1], s[2]);
            run(n, [&] { blur.gaussian(in, dst, w, h, s); });
        }
        run("exp {24.3,24.3,24.3}", [&] { blur.exponential(in, dst, w, h, {24.3, 24.3, 24.3}); });
    }

    // Stage rows (after the blur rows, F12): the output gamut stage alone on gamut_probe, RenderSettings{}, in the
    // two output gamuts (P10-R2): cam16_classic (task 1's row, today's stage bit for bit) and oklch (the default).
    {
        Pipeline pipe(ctx, baked);
        pipe.configure(RenderSettings{});
        const std::vector<float> probe = gamut_probe(1024, 683);
        pipe.set_output_gamut(OutputGamut::Cam16Classic);
        out.push_back({"S/compress_cam16", fnv1a64(pipe.run_stage(Stage::Compress, probe, 1024, 683))});
        pipe.set_output_gamut(OutputGamut::Oklch);
        out.push_back({"S/compress_oklch", fnv1a64(pipe.run_stage(Stage::Compress, probe, 1024, 683))});
    }
    // The whole new engine with the output gamut cam16_classic: A/default's settings and input (P10-R2, P10-R19).
    {
        Pipeline pipe(ctx, baked);
        pipe.configure(ps[0].s);
        pipe.set_output_gamut(OutputGamut::Cam16Classic);
        out.push_back({"A/cam16_classic", fnv1a64(pipe.render(a, 1024, 683, false, kPx).rgb_out)});
    }
    // Plan 13 (P13-R2, R3): the BW 3-lane path on input A, after every colour row.
    {
        RenderSettings s = ps[0].s;
        s.film = "kodak_doublex";
        s.print = "kodak_2302";
        out.push_back({"BW/doublex_2302", render_hash(ctx, baked, s, a, 1024, 683)});
        RenderSettings t = ps[0].s;
        t.film = "kodak_trix";
        t.scan_film = true;
        out.push_back({"BW/trix_scan", render_hash(ctx, baked, t, a, 1024, 683)});
        s.film_development_time = 12;
        s.print_development_time = 2;
        out.push_back({"BW/doublex_2302_t12_p2", render_hash(ctx, baked, s, a, 1024, 683)});
    }
    // Film-none plan task 2 (P-N6): the film None path (neutral.comp, encode, the edit layer) on input A, after every
    // film row.
    {
        RenderSettings s = ps[0].s;
        s.film = "";
        out.push_back({"N/default", render_hash(ctx, baked, s, a, 1024, 683)});
        s.edit.contrast = 50;
        out.push_back({"N/edit_contrast50", render_hash(ctx, baked, s, a, 1024, 683)});
    }
    // Plan 13b task 2 (P13b-R3, R5, R6): a Fotufilm film (data/fotufilm, four sub-layers merged to three) on input A.
    {
        RenderSettings s = ps[0].s;
        s.film = "ilford_hp5_plus";
        s.print = "kodak_2302";
        out.push_back({"BW/hp5_2302", render_hash(ctx, baked, s, a, 1024, 683)});
    }
    // Plan 13b task 3 (P13b-R7, R8): Multigrade IV RC through its refitted grades, grade 2 and grade 5, on input A.
    {
        RenderSettings s = ps[0].s;
        s.film = "kodak_tri_x_400";
        s.print = "ilford_multigrade_iv_rc";
        out.push_back({"BW/trix400_mgrc_g2", render_hash(ctx, baked, s, a, 1024, 683)});
        s.film = "ilford_hp5_plus";
        s.paper_grade = "5";
        out.push_back({"BW/hp5_mgrc_g5", render_hash(ctx, baked, s, a, 1024, 683)});
    }
    // Plan 15 task 4 (P15-R7): the light leak and the date stamp on input A. M/default: A/default's settings with the
    // marks' defaults and a stamp text the off stamp ignores (A/default's bits).
    {
        const auto marked = [&](const RenderSettings& s, const char* text) {
            Pipeline pipe(ctx, baked);
            pipe.set_stamp_text(text);
            pipe.configure(s);
            return fnv1a64(pipe.render(a, 1024, 683, false, kPx).rgb_out);
        };
        out.push_back({"M/default", marked(ps[0].s, "'26 11 29")});
        RenderSettings s = ps[0].s;
        s.marks.leak = {true, "bands", 1.5, 1.0, 7};
        out.push_back({"M/leak", marked(s, "")});
        RenderSettings t = ps[0].s;
        t.marks.stamp.active = true;
        out.push_back({"M/stamp", marked(t, "'26 11 29")});
    }
    return out;
}

struct Expected {
    const char* name;
    uint64_t hash;
};
constexpr Expected kExpected[] = {
    {"A/default", 0xd5eee392c05e669aull},
    {"A/nostoch", 0xce4c78214670f2eaull},
    {"A/nospatial", 0x1fd0a14fa8535304ull},
    {"A/bpm05", 0x38655d5cb21bc843ull},           // plan 23b task 1 (quadrant spectra, P23b-R6); was 0x903656bfe9507512
    {"A/enl_cinebloom", 0xcbd46bdfbd24ee20ull},   // plan 23b task 1; was 0x15ad036c2a1b8a49
    {"A/boost", 0xa58571c28ce08ca8ull},
    {"A/blurs", 0x8cac41a7c92b0ebbull},
    {"A/velvia_scan", 0xd5127fd8879c47beull},
    {"A/vision3_2383", 0x8521ebb26bfb2174ull},
    {"A/ev_plus", 0x3fac3ac87aefb215ull},
    {"B/default", 0x1ff1a857f61c0440ull},
    {"B/bpm05", 0xd2ba0d8499591635ull},           // plan 23b task 1; was 0xc4badb4505491363
    {"blur 4256x2848 gauss {3.2,3.2,3.2}", 0xd1b84e1384359263ull},
    {"blur 4256x2848 gauss {7.9,7.9,0}", 0x46eca02df59b3f81ull},
    {"blur 4256x2848 gauss {24.3,40,67.3}", 0x9cf347d430d0f219ull},
    {"blur 4256x2848 gauss {137,137,137}", 0xc542c222710e32ffull},
    {"blur 4256x2848 gauss {0.65,0.65,0.65}", 0x02f84e23951e3ffaull},
    {"blur 4256x2848 gauss {2,0,5}", 0x48b2d171af5e1c81ull},
    {"blur 4256x2848 exp {24.3,24.3,24.3}", 0xe2033ddc454299edull},
    {"blur 1600x1071 gauss {3.2,3.2,3.2}", 0xfe60f9a44feeac9aull},
    {"blur 1600x1071 gauss {7.9,7.9,0}", 0x0a4d16a4bc0b983eull},
    {"blur 1600x1071 gauss {24.3,40,67.3}", 0xe55b9d23cc6bc6ffull},
    {"blur 1600x1071 gauss {137,137,137}", 0xb4c6e7509d175967ull},
    {"blur 1600x1071 gauss {0.65,0.65,0.65}", 0xd82413540a1d8e94ull},
    {"blur 1600x1071 gauss {2,0,5}", 0x6b6d5678ad77b9bcull},
    {"blur 1600x1071 exp {24.3,24.3,24.3}", 0xaab5f878721b324bull},
    {"S/compress_cam16", 0xc5c030cba5148fbeull},   // plan 10 task 1, the 3bb2c2d engine; never re-recorded (P10-R19)
    {"S/compress_oklch", 0x42f2f6ccb08b9cc6ull},   // plan 10 task 7, the default output gamut (P10-R19)
    {"A/cam16_classic", 0x7205abd706049ce0ull},    // plan 10 task 9, the 28bf883 engine with the output gamut cam16_classic
    // Plan 13 task 2 (P13-R2, R3): the BW rows, first recorded here (provisional: task 3's oracle may re-record them).
    {"BW/doublex_2302", 0x0e82fe582812bcf5ull},         // first recorded in plan 13 task 2
    {"BW/trix_scan", 0x318d232677717f03ull},            // first recorded in plan 13 task 2
    {"BW/doublex_2302_t12_p2", 0x628c9cdc75a46718ull},  // first recorded in plan 13 task 2
    // Film-none plan task 2 (P-N6): the film None rows, first recorded here.
    {"N/default", 0x06fba429f5c614fdull},
    {"N/edit_contrast50", 0xfde332a1d24d7737ull},
    // Plan 13b (P13b-R3, R5, R6): the new B&W rows; no oracle, so the plan may re-record them with the cause.
    {"BW/hp5_2302", 0x67ff3e3b2d7d82ecull},   // first recorded in plan 13b task 2
    {"BW/trix400_mgrc_g2", 0x37852754997262a9ull},   // first recorded in plan 13b task 3
    {"BW/hp5_mgrc_g5", 0xc60c2cbe9994230aull},       // first recorded in plan 13b task 3
    // Plan 15 task 4 (P15-R7): the light before the film; M/default is A/default's hash, M/leak and M/stamp recorded once here.
    {"M/default", 0xd5eee392c05e669aull},
    {"M/leak", 0x26ebfed781a5a416ull},    // the leaks from real scans (spec item 133); before: plan 15 task 4
    {"M/stamp", 0x9255ff57577ae116ull},   // the four real cameras (spec item 132); before: plan 15 task 4
};

}  // namespace

int main(int argc, char** argv) {
    const bool record = argc > 1 && std::strcmp(argv[1], "--record") == 0;
    try {
        gpu::Context ctx(true);
        const Hashes got = compute(ctx);
        CHECK_EQ(ctx.validation_errors(), 0u);
        if (record) {
            for (const auto& [n, h] : got) std::printf("    {\"%s\", 0x%016llxull},\n", n.c_str(), static_cast<unsigned long long>(h));
            return 0;
        }
        CHECK_EQ(got.size(), std::size(kExpected));
        for (size_t i = 0; i < got.size() && i < std::size(kExpected); ++i) {
            CHECK_EQ(got[i].first, std::string(kExpected[i].name));
            if (got[i].second != kExpected[i].hash)
                std::cerr << "hash mismatch: " << got[i].first << " got 0x" << std::hex << got[i].second << " expected 0x"
                          << kExpected[i].hash << std::dec << "\n";
            CHECK(!kRecordedHere || got[i].second == kExpected[i].hash);
        }

        // Batching (P5-R2): a render is recorded as a whole and submitted when its result is read (boost reads its maximum
        // back mid-render, one more submit).
        {
            const Baked bk = load_baked(data_root());
            const std::vector<float> im = scene(1024, 683);
            const auto submits_of = [&](const char* name) {
                for (const auto& p : presets())
                    if (std::strcmp(p.name, name) == 0) {
                        Pipeline pipe(ctx, bk);
                        pipe.configure(p.s);
                        const uint64_t s0 = ctx.counters().submits;
                        pipe.render(im, 1024, 683, false, kPx);
                        return ctx.counters().submits - s0;
                    }
                return uint64_t(1000);
            };
            CHECK_EQ(submits_of("default"), uint64_t(1));
            CHECK(submits_of("boost") <= 2);
        }

        // set_input + render_gpu + read_output give the render() hash (A/default); a second render_gpu does too (the
        // input is not clobbered by expose).
        {
            const Baked bk = load_baked(data_root());
            const std::vector<float> im = scene(1024, 683);
            Pipeline pipe(ctx, bk);
            pipe.configure(presets()[0].s);
            pipe.set_input(im, 1024, 683);
            std::vector<float> out(im.size());
            for (int i = 0; i < 2; ++i) {
                pipe.render_gpu(kPx);
                pipe.read_output(out);
                CHECK_EQ(fnv1a64(out), kRecordedHere ? kExpected[0].hash : got[0].second);
            }
        }

        // Profiler: timestamps and scopes must not change a single bit; off by default, records only while on.
        CHECK(!ctx.profiling());
        const Baked baked = load_baked(data_root());
        const std::vector<float> img = scene(1024, 683);
        const RenderSettings def = presets()[0].s;
        ctx.set_profiling(true);
        CHECK(ctx.profiling());
        const uint64_t dispatches0 = ctx.counters().dispatches;
        const uint64_t hash_on = render_hash(ctx, baked, def, img, 1024, 683);
        CHECK(ctx.counters().dispatches > dispatches0);
        CHECK_EQ(hash_on, kRecordedHere ? kExpected[0].hash : got[0].second);
        const auto prof = ctx.take_profile();
        CHECK(!prof.empty());
        bool halation = false;
        for (const auto& r : prof) {
            CHECK(r.gpu_ms >= 0.0);
            CHECK(r.wall_ms >= 0.0);
            halation = halation || r.label.rfind("expose/halation", 0) == 0;
        }
        CHECK(halation);
        CHECK(ctx.take_profile().empty());   // take returns and clears
        ctx.set_profiling(false);
        render_hash(ctx, baked, def, img, 1024, 683);
        CHECK(ctx.take_profile().empty());
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
